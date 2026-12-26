// server.cpp — see server.hpp.
#include "server.hpp"
#include "agentd.hpp"
#include "api_v2.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <mutex>
#include <set>
#include <thread>

#include "../core/accept_health.hpp"
#include "../core/automation.hpp"
#include "../core/catalog.hpp"
#include "../core/console_ctl.hpp"
#include "../core/engine.hpp"
#include "../core/http.hpp"
#include "../core/lang.hpp"
#include "../core/nxsh_git.hpp"
#include "../core/permission.hpp"
#include "../core/pty.hpp"
#include "../core/report.hpp"
#include "../core/runner.hpp"
#include "../core/updater.hpp"
#include "../core/variant.hpp"
#include "../ui/qrcodegen.hpp"
#include "../core/util.hpp"
#include "../core/vfs.hpp"
#include "../platform/platform.hpp"

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

namespace oc {

namespace webui {
const unsigned char* data();
size_t size();
bool gzipped();
}  // namespace webui

using Lock = std::lock_guard<std::mutex>;

namespace {

struct Request {
    std::string method, path, query, body;
    std::vector<std::pair<std::string, std::string>> headers;
    std::string header(const std::string& name) const {
        for (const auto& h : headers)
            if (to_lower(h.first) == to_lower(name)) return h.second;
        return "";
    }
    std::string param(const std::string& name) const {
        for (const auto& kv : split(query, '&', false)) {
            size_t eq = kv.find('=');
            std::string k = kv.substr(0, eq);
            if (k != name) continue;
            std::string v = eq == std::string::npos ? "" : kv.substr(eq + 1);
            std::string out;
            for (size_t i = 0; i < v.size(); i++) {
                if (v[i] == '%' && i + 2 < v.size()) { out += (char)strtol(v.substr(i + 1, 2).c_str(), nullptr, 16); i += 2; }
                else if (v[i] == '+') out += ' ';
                else out += v[i];
            }
            return out;
        }
        return "";
    }
};

bool send_all(int fd, const char* data, size_t len) {
    while (len > 0) {
        ssize_t n = send(fd, data, len, MSG_NOSIGNAL);
        if (n <= 0) {
            if (n < 0 && (errno == EINTR || errno == EAGAIN)) { std::this_thread::sleep_for(std::chrono::milliseconds(2)); continue; }
            return false;
        }
        data += n;
        len -= (size_t)n;
    }
    return true;
}

bool send_str(int fd, const std::string& s) { return send_all(fd, s.data(), s.size()); }

const char* status_text(int code) {
    switch (code) {
        case 200: return "OK";
        case 204: return "No Content";
        case 302: return "Found";
        case 400: return "Bad Request";
        case 401: return "Unauthorized";
        case 403: return "Forbidden";
        case 404: return "Not Found";
        case 409: return "Conflict";
        case 413: return "Payload Too Large";
        case 500: return "Internal Server Error";
        case 502: return "Bad Gateway";
        default: return "OK";
    }
}

void respond(int fd, int code, const std::string& body, const std::string& type = "application/json", const std::string& extra = "") {
    std::string h = "HTTP/1.1 " + std::to_string(code) + " " + status_text(code) + "\r\n";
    h += "Content-Type: " + type + "\r\n";
    h += "Content-Length: " + std::to_string(body.size()) + "\r\n";
    h += "Access-Control-Allow-Origin: *\r\nAccess-Control-Allow-Headers: *\r\nAccess-Control-Allow-Methods: GET, POST, PUT, PATCH, DELETE, OPTIONS\r\n";
    if (extra.find("Cache-Control:") == std::string::npos) h += "Cache-Control: no-store\r\n";
    h += "Connection: close\r\n" + extra + "\r\n";
    send_str(fd, h);
    if (!body.empty()) send_str(fd, body);
}

void json(int fd, const Json& j, int code = 200) { respond(fd, code, j.dump()); }

#ifndef OCNX_AGENTD
// The report for help, made afresh and sent as a download.
void send_report(int fd, Engine& e, const std::string& by) {
    std::string data;
    report::Result r = report::make(e, by, &data);
    if (!r.ok) {
        json(fd, Json::object().set("error", r.error), 500);
        return;
    }
    int64_t now = (int64_t)time(nullptr);
    respond(fd, 200, data, "application/zip",
            "Content-Disposition: attachment; filename=\"" + report::download_name(now > 946684800 ? now : 0) + "\"\r\n");
}
#endif

// The picture type of a file's bytes, or "" when it isn't one.
std::string image_type(const std::string& d) {
    const unsigned char* b = (const unsigned char*)d.data();
    if (d.size() > 8 && b[0] == 0x89 && d.compare(1, 3, "PNG") == 0) return "image/png";
    if (d.size() > 3 && b[0] == 0xFF && b[1] == 0xD8) return "image/jpeg";
    if (d.size() > 12 && d.compare(0, 4, "RIFF") == 0 && d.compare(8, 4, "WEBP") == 0) return "image/webp";
    if (d.size() > 6 && d.compare(0, 4, "GIF8") == 0) return "image/gif";
    if (d.size() > 2 && d.compare(0, 2, "BM") == 0) return "image/bmp";
    return "";
}
void error(int fd, int code, const std::string& msg) { json(fd, Json::object().set("error", msg), code); }

// Waits up to ms for fd to have something to read. On the console each
// poll() holds one of the app's few sessions to the network service for as
// long as it waits, so a browser's idle connections kept every other socket
// call in the app waiting (the sysmodule looked as if it wasn't answering):
// wait in short steps instead.
bool wait_readable(int fd, int ms) {
    for (int waited = 0; waited < ms; waited += 100) {
        struct pollfd p{fd, POLLIN, 0};
        int r = poll(&p, 1, std::min(100, ms - waited));
        if (r != 0) return r > 0;
    }
    return false;
}

bool read_request(int fd, Request& req) {
    std::string buf;
    char tmp[8192];
    size_t header_end = std::string::npos;
    while (header_end == std::string::npos) {
        if (!wait_readable(fd, 15000)) return false;
        ssize_t n = recv(fd, tmp, sizeof tmp, 0);
        if (n <= 0) return false;
        buf.append(tmp, (size_t)n);
        header_end = buf.find("\r\n\r\n");
        if (buf.size() > 64 * 1024 && header_end == std::string::npos) return false;
    }
    std::string head = buf.substr(0, header_end);
    req.body = buf.substr(header_end + 4);
    auto lines = split(head, '\n');
    if (lines.empty()) return false;
    auto first = split(trim(lines[0]), ' ', false);
    if (first.size() < 2) return false;
    req.method = first[0];
    std::string target = first[1];
    size_t q = target.find('?');
    req.path = q == std::string::npos ? target : target.substr(0, q);
    req.query = q == std::string::npos ? "" : target.substr(q + 1);
    for (size_t i = 1; i < lines.size(); i++) {
        std::string l = trim(lines[i]);
        size_t c = l.find(':');
        if (c == std::string::npos) continue;
        req.headers.push_back({trim(l.substr(0, c)), trim(l.substr(c + 1))});
    }
    size_t len = (size_t)atoll(req.header("Content-Length").c_str());
    if (len > 64u * 1024 * 1024) return false;
    while (req.body.size() < len) {
        if (!wait_readable(fd, 30000)) return false;
        ssize_t n = recv(fd, tmp, sizeof tmp, 0);
        if (n <= 0) return false;
        req.body.append(tmp, (size_t)n);
    }
    if (req.body.size() > len) req.body.resize(len);
    return true;
}

// ─── WebSocket (RFC 6455), the server's side: enough for a terminal ─────────

bool ws_handshake(int fd, const Request& req) {
    std::string key = req.header("Sec-WebSocket-Key");
    if (to_lower(req.header("Upgrade")) != "websocket" || key.empty()) return false;
    std::string hex = sha1_hex(key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"), raw;
    for (size_t i = 0; i + 1 < hex.size(); i += 2) raw += (char)strtol(hex.substr(i, 2).c_str(), nullptr, 16);
    return send_str(fd, "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                        "Sec-WebSocket-Accept: " + base64_encode(raw) + "\r\n\r\n");
}

std::string ws_frame(int op, const std::string& payload) {
    std::string f(1, (char)(0x80 | op));
    size_t n = payload.size();
    if (n < 126) {
        f += (char)n;
    } else if (n < 65536) {
        f += (char)126;
        f += (char)(n >> 8);
        f += (char)(n & 255);
    } else {
        f += (char)127;
        for (int i = 7; i >= 0; i--) f += (char)((n >> (8 * i)) & 255);
    }
    return f + payload;
}

// One frame from the start of buf (a client's frames are masked): the bytes
// it took, 0 when more must come, -1 when it is not a frame.
long ws_parse(const std::string& buf, int& op, bool& fin, std::string& payload) {
    if (buf.size() < 2) return 0;
    unsigned char b0 = buf[0], b1 = buf[1];
    fin = b0 & 0x80;
    op = b0 & 0x0f;
    if (!(b1 & 0x80)) return -1;
    uint64_t n = b1 & 0x7f;
    size_t at = 2;
    if (n == 126 || n == 127) {
        size_t len = n == 126 ? 2 : 8;
        if (buf.size() < at + len) return 0;
        n = 0;
        for (size_t i = 0; i < len; i++) n = (n << 8) | (unsigned char)buf[at + i];
        at += len;
    }
    if (n > (16u << 20)) return -1;
    if (buf.size() < at + 4 + n) return 0;
    const char* mask = buf.data() + at;
    at += 4;
    payload.assign(buf, at, (size_t)n);
    for (size_t i = 0; i < payload.size(); i++) payload[i] ^= mask[i & 3];
    return (long)(at + n);
}

// Where a UTF-8 text may be cut into WebSocket messages: before a character.
size_t utf8_cut(const std::string& s, size_t at) {
    if (at >= s.size()) return s.size();
    while (at > 0 && ((unsigned char)s[at] & 0xc0) == 0x80) at--;
    return at;
}

Json session_json(Engine& e, const std::string& id, bool messages) {
    Json j;
    e.with_session(id, [&](const SessionInfo& s) {
        j = s.to_json(messages);
        j["busy"] = false;
    });
    if (!j.is_null()) {
        j["busy"] = e.busy(id);
        j["activity"] = e.activity(id);
    }
    return j;
}

Json messages_json(Engine& e, const std::string& id) {
    Json arr = Json::array();
    e.with_session(id, [&](const SessionInfo& s) {
        for (const auto& m : s.messages) {
            Json info = m.to_json();
            Json parts = info["parts"];
            info.erase("parts");
            info["sessionID"] = s.id;
            Json item = Json::object();
            item["info"] = info;
            item["parts"] = parts;
            arr.push_back(item);
        }
    });
    return arr;
}

// The last `limit` messages in short, for the in-game overlay (a few MB of
// memory): role, text (its last 1500 bytes), its thinking (the last 1200),
// the tools' titles (the last 60 of a message) and errors; fewer messages
// than `limit` when they would come to more than about 200 KB.
Json brief_json(Engine& e, const std::string& id, size_t limit) {
    Json arr = Json::array();
    e.with_session(id, [&](const SessionInfo& s) {
        std::vector<const MessageInfo*> shown;
        for (const auto& m : s.messages)
            if (!m.synthetic) shown.push_back(&m);
        size_t from = shown.size();
        for (size_t size = 0; from > 0 && shown.size() - from < limit; from--) {
            size_t tools = 0;
            for (const auto& p : shown[from - 1]->parts) tools += p.type == "tool";
            size += 3200 + std::min<size_t>(tools, 60) * 180;
            if (size > 200 * 1024 && from < shown.size()) break;
        }
        for (size_t i = from; i < shown.size(); i++) {
            const MessageInfo& m = *shown[i];
            size_t skip_tools = 0;
            for (const auto& p : m.parts) skip_tools += p.type == "tool" && !p.synthetic;
            skip_tools = skip_tools > 60 ? skip_tools - 60 : 0;
            std::string text, thinking;
            Json tools = Json::array();
            bool thinking_live = false;
            int64_t thought_ms = 0;
            for (const auto& p : m.parts) {
                if (p.synthetic) continue;
                thinking_live = false;   // only the last part can be thinking now
                if (p.type == "text" && !p.text.empty()) text += (text.empty() ? "" : "\n\n") + p.text;
                else if (p.type == "reasoning" && !p.text.empty()) {
                    thinking += (thinking.empty() ? "" : "\n\n") + p.text;
                    if (p.time_start && p.time_end > p.time_start) thought_ms += p.time_end - p.time_start;
                    thinking_live = !p.time_end && !m.completed;
                    if (thinking_live && p.time_start) thought_ms += std::max<int64_t>(0, now_ms() - p.time_start);
                } else if (p.type == "tool") {
                    if (skip_tools) { skip_tools--; continue; }
                    Json t = Json::object();
                    t["title"] = utf8_truncate(p.state.title.empty() ? p.tool : p.state.title, 120);
                    t["status"] = p.state.status;
                    tools.push_back(t);
                }
            }
            auto keep_end = [](std::string& t, size_t n) {
                if (t.size() <= n) return;
                size_t cut = t.size() - n;
                while (cut < t.size() && ((unsigned char)t[cut] & 0xC0) == 0x80) cut++;
                t = "…" + t.substr(cut);
            };
            keep_end(text, 1500);
            keep_end(thinking, 1200);
            Json j = Json::object();
            j["id"] = m.id;
            j["role"] = m.role;
            j["text"] = text;
            j["tools"] = tools;
            // Its thinking (the end of it), whether it's thinking now, and
            // for how long it thought.
            if (!thinking.empty()) {
                j["thinking"] = thinking;
                if (thinking_live) j["thinking_live"] = true;
                if (thought_ms > 0) j["thought_ms"] = (double)thought_ms;
            }
            if (!m.error.empty()) j["error"] = utf8_truncate(m.error, 300);
            j["done"] = m.role == "user" || m.completed > 0;
            arr.push_back(j);
        }
    });
    return arr;
}

// "provider/model" from either a string or {providerID, modelID}.
std::string model_ref(const Json& j) {
    if (j.is_string()) return j.str();
    if (j.is_object() && j.has("providerID")) return j["providerID"].str() + "/" + j["modelID"].str();
    return "";
}

PromptInput prompt_from(const std::string& sid, const Json& body) {
    PromptInput in;
    in.session_id = sid;
    in.agent = body["agent"].str();
    in.model = model_ref(body["model"]);
    in.variant = body["variant"].str();   // OpenCode's prompt body carries the model variant
    if (body["text"].is_string()) in.text = body["text"].str();
    for (const auto& p : body["parts"].elements()) {
        std::string type = p["type"].str();
        if (type == "text") {
            if (!in.text.empty()) in.text += "\n";
            in.text += p["text"].str();
        } else if (type == "file") {
            Part f;
            f.type = "file";
            f.mime = p["mime"].str();
            f.path = p["filename"].str(p["path"].str());
            std::string url = p["url"].str();
            if (starts_with(url, "data:")) {
                size_t comma = url.find(',');
                if (comma != std::string::npos) f.data = url.substr(comma + 1);
            } else f.data = p["data"].str();
            in.files.push_back(f);
        }
    }
    return in;
}

}  // namespace

// ─── MCP servers (the Extensions page) ───────────────────────────────────────

// Shown in place of header, environment and OAuth secrets; sent back
// unchanged, it keeps the value already saved.
static const char kSecret[] = "\u2022\u2022\u2022\u2022\u2022\u2022\u2022\u2022";

static bool is_reference(const std::string& v) {   // "{env:X}" or "{file:X}" alone
    return (starts_with(v, "{env:") || starts_with(v, "{file:")) && v.find('}') == v.size() - 1;
}

static Json redact_mcp(Json j) {
    if (!j.is_object()) return j;
    for (const char* k : {"headers", "environment", "env"}) {
        Json* o = j.find(k);
        if (!o || !o->is_object()) continue;
        for (auto& kv : o->items())
            if (kv.second.is_string() && !is_reference(kv.second.str())) kv.second = Json(kSecret);
    }
    Json* oa = j.find("oauth");
    Json* cs = oa && oa->is_object() ? oa->find("clientSecret") : nullptr;
    if (cs && cs->is_string() && !is_reference(cs->str())) *cs = Json(kSecret);
    return j;
}

static void restore_secrets(Json& j, const Json& old) {
    for (const char* k : {"headers", "environment", "env"}) {
        Json* o = j.find(k);
        if (!o || !o->is_object()) continue;
        std::vector<std::string> keys;
        for (const auto& kv : o->items())
            if (kv.second.is_string() && kv.second.str() == kSecret) keys.push_back(kv.first);
        for (const auto& key : keys) {
            const Json* was = old.find(k) ? old.find(k)->find(key) : nullptr;
            if (was && was->is_string()) (*o)[key] = *was;
            else o->erase(key);
        }
    }
    Json* oa = j.find("oauth");
    Json* cs = oa && oa->is_object() ? oa->find("clientSecret") : nullptr;
    if (cs && cs->is_string() && cs->str() == kSecret) {
        const Json* was = old.find("oauth") ? old.find("oauth")->find("clientSecret") : nullptr;
        if (was && was->is_string()) *cs = *was;
        else oa->erase("clientSecret");
    }
}

static bool mcp_name_ok(const std::string& n) {
    if (n.empty() || n.size() > 64) return false;
    for (char ch : n)
        if (!isalnum((unsigned char)ch) && ch != '_' && ch != '-') return false;
    return true;
}

// Every server: its status, tools, the file its entry comes from and that
// entry as written (secrets hidden). editable: it is in opencodenx.json.
static Json mcp_list(Engine& e) {
    std::map<std::string, std::string> origins;
    Config::load_mcp(e.data_dir(), e.project_dir(), &origins);
    const std::string global = e.config().config_path();
    auto tools = e.mcp().tools();
    std::map<std::string, Json> files;
    Json out = Json::object();
    for (const auto& st : e.mcp().status()) {
        Json j = st.to_json();
        Json tl = Json::array();
        for (const auto& t : tools) {
            if (t.server != st.name) continue;
            Json x = Json::object();
            x["id"] = t.id;
            x["name"] = t.name;
            x["description"] = t.description;
            tl.push_back(x);
        }
        j["toolList"] = tl;
        auto it = origins.find(st.name);
        std::string src = it == origins.end() ? "" : it->second;
        j["source"] = src;
        j["editable"] = !src.empty() && src == global;
        if (!src.empty()) {
            if (!files.count(src)) {
                Json f;
                Config::read_config_file(src, f);
                files[src] = f;
            }
            const Json* m = files[src].find("mcp");
            const Json* c = m ? m->find(st.name) : nullptr;
            if (c) j["config"] = redact_mcp(*c);
        }
        out[st.name] = j;
    }
    return out;
}

Server::~Server() { stop(); }

// ─── Pairing ─────────────────────────────────────────────────────────────────

static std::string clean_code(const std::string& s) {
    std::string out;
    for (char ch : s)
        if (isalnum((unsigned char)ch)) out += (char)toupper((unsigned char)ch);
    return out;
}

bool Server::auth_required() const { return !password_.empty() || engine_.config().server_pairing; }

std::string Server::pairing_code() {
    Lock lk(pair_mu_);
    if (pair_code_.empty() || now_ms() - pair_code_ms_ > 10 * 60 * 1000) {
        static const char* kAlpha = "23456789ABCDEFGHJKLMNPQRSTUVWXYZ";   // no 0/O, 1/I
        unsigned char b[8];
        platform::random_bytes(b, sizeof b);
        pair_code_.clear();
        for (int i = 0; i < 8; i++) {
            if (i == 4) pair_code_ += '-';
            pair_code_ += kAlpha[b[i] % 32];
        }
        pair_code_ms_ = now_ms();
        pair_failures_ = 0;
    }
    return pair_code_;
}

void Server::renew_pairing_code() {
    {
        Lock lk(pair_mu_);
        pair_code_.clear();
    }
    pairing_code();
}

// With sign-in on, OpenCode's own pairing link (what `opencode pair`
// prints): OpenCode's phone app takes it pasted, and a phone's browser
// opening it is sent on to the WebUI, signed in (the /auth/connect route;
// extra rides along in the query and comes back in the WebUI's #).
std::string Server::pair_url(const std::string& extra) {
    std::string base = url();
    if (!auth_required()) return base + (extra.empty() ? "" : "#" + extra);
    if (!base.empty() && base.back() == '/') base.pop_back();
    std::string code = pairing_code();   // "7KQ4-M2XD": OpenCode's links take letters, digits, - and _
    return base + "/auth/connect/" + code + (extra.empty() ? "" : "?" + extra);
}

// `opencode pair` and OpenCode Desktop put this in their QR codes, not the
// link: the same code, with every address the server has.
std::string Server::app_pair_payload() {
    std::string base = url();
    if (!base.empty() && base.back() == '/') base.pop_back();
    Json urls = Json::array();
    urls.push_back(base);
    return Json::object().set("code", pairing_code()).set("urls", urls).dump();
}

// OpenCode's V2 event stream: the engine's events, translated for this
// connection (apiv2::Stream keeps what it has told it), with a comment
// every 15 s as OpenCode's server sends.
void Server::api_events(int fd, const std::string& query) {
    Engine& e = engine_;
    apiv2::Stream st(e);
    for (const auto& kv : split(query, '&', false)) {
        size_t eq = kv.find('=');
        if (eq == std::string::npos || kv.substr(0, eq) != "types") continue;
        apiv2::Query one = apiv2::parse_query(kv);
        for (const auto& t : split(one.get("types"), ',', false))
            if (!t.empty()) st.types.insert(t);
    }
    std::mutex qm;
    std::condition_variable qcv;
    std::deque<Event> q;
    bool overflow = false;
    int sub = e.subscribe([&](const Event& ev) {
        std::lock_guard<std::mutex> g(qm);
        if (ev.type == "message.part.delta" && !q.empty() && q.back().type == ev.type) {
            Json& last = q.back().properties;
            const Json& now = ev.properties;
            if (last["partID"].str() == now["partID"].str() && last["field"].str() == now["field"].str()) {
                last["delta"] = last["delta"].str() + now["delta"].str();
                return;
            }
        }
        if (q.size() > 5000) { overflow = true; return; }
        q.push_back(ev);
        qcv.notify_one();
    });
    std::string h = "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nCache-Control: no-cache, no-transform\r\n"
                    "Connection: keep-alive\r\nAccess-Control-Allow-Origin: *\r\nX-Accel-Buffering: no\r\n"
                    "X-Content-Type-Options: nosniff\r\n\r\n";
    Json hello = st.connected();
    hello["data"]["stream"] = hello["id"].str();
    bool ok = send_str(fd, h) && send_str(fd, "data: " + hello.dump() + "\n\n");
    auto last_beat = std::chrono::steady_clock::now();
    std::vector<Json> evs;
    while (ok && running_) {
        std::deque<Event> batch;
        {
            std::unique_lock<std::mutex> lk(qm);
            qcv.wait_for(lk, std::chrono::milliseconds(500), [&] { return !q.empty(); });
            if (!q.empty() && q.back().type == "message.part.delta") {
                lk.unlock();
                std::this_thread::sleep_for(std::chrono::milliseconds(30));
                lk.lock();
            }
            batch.swap(q);
            if (overflow) { ok = false; break; }
        }
        std::string out;
        for (const auto& ev : batch) {
            evs.clear();
            st.translate(ev, evs);
            for (const auto& j : evs) out += "data: " + j.dump() + "\n\n";
        }
        if (!out.empty()) ok = send_str(fd, out);
        if (ok && std::chrono::steady_clock::now() - last_beat > std::chrono::seconds(15)) {
            ok = send_str(fd, ": heartbeat\n\n");
            last_beat = std::chrono::steady_clock::now();
        }
        struct pollfd p{fd, POLLIN, 0};
        if (ok && poll(&p, 1, 0) > 0) {
            char c;
            if (recv(fd, &c, 1, MSG_DONTWAIT) <= 0) ok = false;
        }
    }
    e.unsubscribe(sub);
}

std::string Server::report_link() {
    std::lock_guard<std::mutex> g(report_mu_);
    report_key_ = platform::random_hex(16);
    report_key_until_ = platform::uptime_ms() + 15 * 60 * 1000;
    return url() + "report.zip?key=" + report_key_;
}

void Server::load_devices() {
    if (devices_loaded_) return;
    devices_loaded_ = true;
    std::string data;
    if (!vfs::read_file(engine_.config().data_dir + "/devices.json", data)) return;
    Json j = Json::parse_or(data, Json::array());
    for (const auto& d : j.elements()) {
        PairedDevice p;
        p.id = d["id"].str();
        p.name = d["name"].str();
        p.token_hash = d["token_sha256"].str();
        p.created = d["created"].integer();
        p.last_seen = d["last_seen"].integer();
        if (!p.id.empty() && p.token_hash.size() == 64) devices_.push_back(p);
    }
}

void Server::save_devices() {
    Json arr = Json::array();
    for (const auto& d : devices_) {
        Json j = Json::object();
        j["id"] = d.id;
        j["name"] = d.name;
        j["token_sha256"] = d.token_hash;
        j["created"] = (double)d.created;
        j["last_seen"] = (double)d.last_seen;
        arr.push_back(j);
    }
    vfs::write_file_atomic(engine_.config().data_dir + "/devices.json", arr.dump(2) + "\n");
    devices_saved_ms_ = now_ms();
}

std::string Server::pair(const std::string& code, const std::string& device_name) {
    pairing_code();   // renews an expired code
    Lock lk(pair_mu_);
    if (clean_code(code).size() != 8 || clean_code(code) != clean_code(pair_code_)) {
        // A moving target: after a few wrong guesses the code changes.
        if (++pair_failures_ >= 5) pair_code_.clear();
        return "";
    }
    std::string token = add_device(device_name);
    pair_code_.clear();   // one use
    return token;
}

std::string Server::add_device(const std::string& device_name) {
    load_devices();
    PairedDevice d;
    d.id = new_id("dev");
    d.name = device_name.empty() ? "Browser" : utf8_truncate(device_name, 60);
    std::string token = platform::random_hex(24);
    d.token_hash = sha256_hex(token);
    d.created = d.last_seen = now_ms();
    devices_.push_back(d);
    save_devices();
    return token;
}

// A request lasts two minutes; an answered one is kept a minute more for the
// browser to collect.
static void prune_asks(std::vector<Server::Ask>& asks) {
    int64_t t = now_ms();
    asks.erase(std::remove_if(asks.begin(), asks.end(), [&](const Server::Ask& a) {
        return t - a.created > (a.state == 0 ? 120 : 180) * 1000;
    }), asks.end());
}

std::string Server::ask(const std::string& name, const std::string& ip, std::string* err) {
    Lock lk(pair_mu_);
    prune_asks(asks_);
    int waiting = 0;
    for (const auto& a : asks_) waiting += a.state == 0;
    if (waiting >= 3) {
        if (err) *err = "the console already has requests waiting: answer them first";
        return "";
    }
    Ask a;
    a.id = platform::random_hex(16);
    a.name = name.empty() ? "Browser" : utf8_truncate(name, 60);
    a.ip = ip;
    a.created = now_ms();
    asks_.push_back(a);
    return a.id;
}

Json Server::ask_state(const std::string& id) {
    Lock lk(pair_mu_);
    prune_asks(asks_);
    for (auto& a : asks_) {
        if (a.id != id) continue;
        Json j = Json::object().set("state", a.state == 1 ? "allowed" : a.state == 2 ? "denied" : "waiting");
        if (a.state == 1 && !a.token.empty()) {
            j["token"] = a.token;
            a.token.clear();   // collected once
        }
        return j;
    }
    return Json::object().set("state", "expired");
}

bool Server::next_ask(Ask& out) {
    Lock lk(pair_mu_);
    prune_asks(asks_);
    for (auto& a : asks_)
        if (a.state == 0 && !a.shown) {
            a.shown = true;
            out = a;
            return true;
        }
    return false;
}

bool Server::ask_waiting(const std::string& id) {
    Lock lk(pair_mu_);
    prune_asks(asks_);
    for (const auto& a : asks_)
        if (a.id == id) return a.state == 0;
    return false;
}

void Server::answer_ask(const std::string& id, bool allow) {
    Lock lk(pair_mu_);
    for (auto& a : asks_) {
        if (a.id != id || a.state != 0) continue;
        a.state = allow ? 1 : 2;
        if (allow) a.token = add_device(a.name);
    }
}

std::vector<PairedDevice> Server::devices() {
    Lock lk(pair_mu_);
    load_devices();
    return devices_;
}

bool Server::remove_device(const std::string& id) {
    Lock lk(pair_mu_);
    load_devices();
    size_t n = devices_.size();
    devices_.erase(std::remove_if(devices_.begin(), devices_.end(), [&](const PairedDevice& d) { return d.id == id; }), devices_.end());
    if (devices_.size() == n) return false;
    save_devices();
    return true;
}

Json Server::pair_runner(const Json& body, std::string* err) {
    pairing_code();   // renews an expired code
    Lock lk(pair_mu_);
    Json reply = runner::hub().pair(body, pair_code_, err);
    if (reply.is_null()) {
        if (++pair_failures_ >= 5) pair_code_.clear();
        return reply;
    }
    pair_code_.clear();   // one use
    return reply;
}

bool Server::token_valid(const std::string& token) {
    if (token.size() != 48) return false;
    if (!overlay_token_.empty() && token == overlay_token_) return true;
    std::string h = sha256_hex(token);
    Lock lk(pair_mu_);
    load_devices();
    for (auto& d : devices_)
        if (d.token_hash == h) {
            d.last_seen = now_ms();
            if (now_ms() - devices_saved_ms_ > 10 * 60 * 1000) save_devices();
            return true;
        }
    return false;
}

std::string Server::url() const { return "http://" + platform::local_ip() + ":" + std::to_string(port_) + "/"; }

// agentd.log, and the app's server.log (here: the app's build leaves
// agentd.cpp out).
void agentd::log_line(const std::string& path, const std::string& line) {
    vfs::mkdirs(vfs::dirname(path));
    std::string real = vfs::real(path);
    if (vfs::stat(path).size > 64 * 1024) {
        vfs::remove_file(path + ".1");   // the SD card won't rename onto a file
        vfs::rename(path, path + ".1");
    }
    if (FILE* f = fopen(real.c_str(), "ab")) {
        fprintf(f, "%s  %s\n", local_time_string(now_ms()).c_str(), line.c_str());
        fclose(f);
    }
}

namespace {
// A listening socket on the port, or -1.
int listen_on(int port) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons((uint16_t)port);
    if (bind(fd, (struct sockaddr*)&addr, sizeof addr) == 0 && listen(fd, 16) == 0) return fd;
    close(fd);
    return -1;
}
}  // namespace

bool Server::start(int port, const std::string& password, std::string* err) {
    if (running_) return true;
    password_ = password;
    wanted_port_ = port;
    listen_fd_ = listen_on(port);
    // The sysmodule answers on this port while the app is closed: it lets go
    // when asked.
    if (listen_fd_ < 0 && console::release_web(engine_, agentd_))
        for (int i = 0; i < 30 && listen_fd_ < 0; i++) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            listen_fd_ = listen_on(port);
        }
    // The chat agent may hold it with no sysmodule to stop it (the sysmodule
    // stopped meanwhile): the app tells the agent to go itself.
    if (listen_fd_ < 0 && !agentd_ && platform::is_switch() && console::stop_agent(engine_))
        for (int i = 0; i < 30 && listen_fd_ < 0; i++) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            listen_fd_ = listen_on(port);
        }
    // Still taken (something else has it, or the sysmodule didn't let go):
    // the next free port, skipping the sysmodule's own. The sysmodule's page
    // on the usual port sends browsers to this one.
    int used = port;
    for (int p = port + 1; listen_fd_ < 0 && p < port + 40 && p < 65536; p++) {
        if (p == console::kPort) continue;
        listen_fd_ = listen_on(p);
        if (listen_fd_ >= 0) used = p;
    }
    if (listen_fd_ < 0) {
        if (err) *err = "port " + std::to_string(port) + " and the 39 after it are taken";
        return false;
    }
    port = used;
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons((uint16_t)wanted_port_);
    port_ = port;
    // PCs running `opencodenx runner` find the console by asking on the network.
    udp_fd_ = socket(AF_INET, SOCK_DGRAM, 0);
    if (udp_fd_ >= 0 && bind(udp_fd_, (struct sockaddr*)&addr, sizeof addr) < 0) {
        close(udp_fd_);
        udp_fd_ = -1;
    }
    running_ = true;
    accepting_ = true;
    int lfd = listen_fd_;
    // Never run inline (it would never return): without a thread for the
    // port, the server doesn't start.
    if (!platform::try_spawn_thread([this, lfd] { accept_loop(lfd); }, 128 * 1024)) {
        running_ = false;
        accepting_ = false;
        close(listen_fd_);
        listen_fd_ = -1;
        if (udp_fd_ >= 0) {
            close(udp_fd_);
            udp_fd_ = -1;
        }
        if (err) *err = "no thread for the port (the console is short of threads)";
        return false;
    }
    overlay_token_ = platform::random_hex(24);
    // OpenCode plugins' client reaches the server here, with that token.
    engine_.set_local_server("http://127.0.0.1:" + std::to_string(port_), overlay_token_);
    if (!agentd_) {
        announcing_ = true;
        platform::spawn_thread([this] { announce_loop(); }, 128 * 1024);
    }
    return true;
}

// With console control, tells ocnxd every minute where this server is and
// with which token, so the in-game overlay can chat with this agent; and
// that it's gone when the server stops.
void Server::announce_loop() {
    while (running_) {
        announce_tick();
        for (int i = 0; i < 10 && running_; i++) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    announce_gone(announce_said_);
    announcing_ = false;
}

void Server::announce_tick() {
    if (!running_) return;
    if (!announce_reclaim_) announce_reclaim_ = now_ms() + 5000;
    // On another port because the usual one was taken (by an older
    // sysmodule that held it, or another program): tried again, and the
    // server moves back to the usual port when it's free.
    if (now_ms() >= announce_reclaim_ && port_ != wanted_port_ && swap_fd_.load() < 0) {
        announce_reclaim_ = now_ms() + 15000;
        int fd = listen_on(wanted_port_);
        if (fd < 0 && console::release_web(engine_, agentd_))
            for (int i = 0; i < 30 && fd < 0 && running_; i++) {
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
                fd = listen_on(wanted_port_);
            }
        if (fd >= 0) {
            swap_fd_ = fd;
            announce_next_ = now_ms() + 500;   // tell the sysmodule the new address
        }
    }
    if (now_ms() < announce_next_) return;
    announce_next_ = now_ms() + 60 * 1000;
    console::Target t;
    std::string err;
    if (!console::target(engine_, t, err)) return;
    Json b = Json::object();
    b["url"] = t.local ? "http://127.0.0.1:" + std::to_string(port_) + "/" : url();
    b["token"] = overlay_token_;
    b["name"] = platform::name();
    // Which one it is, its process (the overlay can have the sysmodule
    // close it when it's paused and holds the port), and whether it pauses
    // behind the HOME menu.
    b["kind"] = agentd_ ? "chat" : "app";
    if (uint64_t pid = platform::process_id()) b["pid"] = (double)pid;
    if (platform::pauses_in_background()) b["pauses"] = true;
    if (console::call(t, "POST", "/v1/agent", b.dump(), 3).ok()) announce_said_ = t.base;
}

void Server::announce_gone(const std::string& said) {
    if (said.empty()) return;
    console::Target t;
    std::string err;
    if (console::target(engine_, t, err) && t.base == said) {
        Json b = Json::object();
        b["url"] = t.local ? "http://127.0.0.1:" + std::to_string(port_) + "/" : url();
        b["gone"] = true;
        console::call(t, "POST", "/v1/agent", b.dump(), 2);
    }
}

// Waits for the accept thread and the connections: on the console, a thread
// still running when the app closes its services crashes it on the way out.
void Server::stop(bool give_back) {
    if (!running_) return;
    running_ = false;
    for (int i = 0; i < 100 && accepting_.load(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(20));
    if (listen_fd_ >= 0) {
        shutdown(listen_fd_, SHUT_RDWR);
        close(listen_fd_);
        listen_fd_ = -1;
    }
    if (int sfd = swap_fd_.exchange(-1); sfd >= 0) close(sfd);
    if (udp_fd_ >= 0) {
        close(udp_fd_);
        udp_fd_ = -1;
    }
    if (agentd_) announce_gone(announce_said_);   // its main loop told it
    if (give_back) console::return_web(engine_);   // the sysmodule answers on the port from now
    runner::hub().drop();
    for (int i = 0; i < 150 && connections_.load() > 0; i++) std::this_thread::sleep_for(std::chrono::milliseconds(20));
    for (int i = 0; i < 300 && announcing_.load(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(20));
}

void Server::accept_loop(int lfd) {
    // Connections wait here, without a thread, until their request starts
    // (browsers open some ahead and leave them idle), and while every
    // thread is busy (then they get one when a request ends).
    struct Waiting {
        int fd;
        int64_t since;
        bool ready;   // its request has started
    };
    std::vector<Waiting> waiting;
    // Threads answering requests. The chat agent's come out of what every
    // system program shares: a few, and the rest wait their turn here.
    const int limit = agentd_ ? 3 : 12;
    std::vector<pollfd> p;
    // The port stops working when the console's network goes down or comes
    // back (accept_health.hpp): then it is opened again, at reopen_at.
    AcceptHealth health;
    int64_t reopen_at = 0;
    int reopen_errno = 0;
    auto say = [this](const std::string& line) {
        if (note) note(line);
    };
    while (running_) {
        int nfd = swap_fd_.exchange(-1);
        if (nfd >= 0) {
            // Back on the wanted port.
            if (lfd >= 0) {
                shutdown(lfd, SHUT_RDWR);
                close(lfd);
            }
            lfd = nfd;
            listen_fd_ = nfd;
            port_ = wanted_port_;
            engine_.set_local_server("http://127.0.0.1:" + std::to_string(port_), overlay_token_);
            health = AcceptHealth();
        }
        if (lfd < 0 && now_ms() >= reopen_at) {
            int fd = listen_on(port_);
            if (fd >= 0) {
                lfd = fd;
                listen_fd_ = fd;
                reopen_errno = 0;
                say("port " + std::to_string(port_) + ": open again");
            } else {
                int e = errno, delay = health.reopen_delay_ms();
                if (e != reopen_errno)
                    say("port " + std::to_string(port_) + ": can't open it again (" + strerror(e) + "), trying again in " +
                        std::to_string(delay ? delay / 1000 : 1) + " s and later");
                reopen_errno = e;
                reopen_at = now_ms() + (delay ? delay : 1000);
            }
        }
        p.clear();
        p.push_back({lfd, POLLIN, 0});
        p.push_back({udp_fd_, POLLIN, 0});
        size_t base = p.size();
        for (const auto& w : waiting) p.push_back({w.ready ? -1 : w.fd, POLLIN, 0});
        int pr = poll(p.data(), p.size(), 100);
        if (!running_) break;
        int64_t now = now_ms();
        std::vector<Waiting> keep;
        for (size_t i = 0; i < waiting.size(); i++) {
            Waiting w = waiting[i];
            short ev = pr > 0 && !w.ready ? p[base + i].revents : 0;
            if (ev & POLLIN) w.ready = true;
            else if (ev & (POLLHUP | POLLERR | POLLNVAL)) { close(w.fd); continue; }
            if (w.ready && connections_.load() < limit) {
                connections_++;
                int fd = w.fd;
                // Never answered here when no thread can be made (short of
                // memory): a slow request would stop every connection. It
                // waits its turn instead, and gets "busy" after 30 s.
                if (platform::try_spawn_thread([this, fd] {
                        handle(fd);
                        close(fd);
                        connections_--;
                    }, 256 * 1024))
                    continue;
                connections_--;
                if (!no_thread_said_) say("port " + std::to_string(port_) + ": no thread for a request (short of memory?): it waits");
                no_thread_said_ = true;
            }
            if (!w.ready && now - w.since > 15000) { close(w.fd); continue; }   // never sent a request
            if (w.ready && now - w.since > 30000) {   // waited its turn too long
                respond(w.fd, 503, "{\"error\":\"busy: " + std::to_string(limit) + " requests are being answered; try again\"}");
                close(w.fd);
                continue;
            }
            keep.push_back(w);
        }
        waiting.swap(keep);
        if (pr <= 0) continue;
        if (udp_fd_ >= 0 && (p[1].revents & POLLIN)) {
            char msg[64];
            struct sockaddr_in from;
            socklen_t flen = sizeof from;
            ssize_t n = recvfrom(udp_fd_, msg, sizeof msg - 1, 0, (struct sockaddr*)&from, &flen);
            if (n > 0 && std::string(msg, (size_t)n) == "OpenCodeNX discover 1") {
                std::string a = "OpenCodeNX console 1 " + std::to_string(port_) + " " + runner::hub().console_id() + " " + platform::name();
                sendto(udp_fd_, a.data(), a.size(), 0, (struct sockaddr*)&from, flen);
            }
        }
        if (lfd < 0 || !(p[0].revents & POLLIN)) continue;
        int fd;
        if (int n = test_fail_accepts.load(); n != 0) {
            if (n > 0) test_fail_accepts--;
            errno = test_accept_errno.load();
            fd = -1;
        } else {
            fd = accept(lfd, nullptr, nullptr);
        }
        if (fd < 0) {
            int e = errno;
            AcceptHealth::Act act = health.fail(e);
            if (act == AcceptHealth::kWait) {
                if (health.fails == 1 || health.fails == 10 || health.fails == 100 || health.fails % 1000 == 0)
                    say("port " + std::to_string(port_) + ": couldn't accept a connection (" + strerror(e) + "), " +
                        std::to_string(health.fails) + " in a row: out of sockets, it waits");
                std::this_thread::sleep_for(std::chrono::milliseconds(50));   // it waits in the backlog
            }
            if (act != AcceptHealth::kReopen) continue;
            // Every accept() fails: the socket was aborted. Made again.
            int fails = health.fails, delay = health.reopen_delay_ms();
            say("port " + std::to_string(port_) + ": every connection fails (" + strerror(e) + ", " + std::to_string(fails) +
                " in a row; the network went down or came back?), so it is opened again" +
                (delay ? " in " + std::to_string(delay / 1000) + " s" : ""));
            shutdown(lfd, SHUT_RDWR);
            close(lfd);
            lfd = -1;
            listen_fd_ = -1;
            reopen_at = now_ms() + delay;
            continue;
        }
        if (uint64_t failed = health.accepted())
            say("port " + std::to_string(port_) + ": connections come in again (" + std::to_string(failed) + " had failed)");
        if (waiting.size() >= 48) {   // the oldest idle one makes room
            auto it = std::find_if(waiting.begin(), waiting.end(), [](const Waiting& w) { return !w.ready; });
            if (it == waiting.end()) {
                respond(fd, 503, "{\"error\":\"busy; try again\"}");
                close(fd);
                continue;
            }
            close(it->fd);
            waiting.erase(it);
        }
        waiting.push_back({fd, now_ms(), false});
    }
    for (const auto& w : waiting) close(w.fd);
    accepting_ = false;
}

void Server::handle(int fd) {
    Request req;
    if (!read_request(fd, req)) return;
    last_request_ms_ = now_ms();
    if (req.method == "OPTIONS") { respond(fd, 204, ""); return; }
    if (req.method != "GET" && req.method != "HEAD") last_action_ms_ = now_ms();
    Engine& e = engine_;
    const std::string& m = req.method;
    auto parts = split(req.path, '/', false);
    const Json body = req.body.empty() ? Json::object() : Json::parse_or(req.body, Json::object());

    // ── Open to everyone: the WebUI page (it holds nothing) and pairing ──
    if (m == "GET" && (req.path == "/" || req.path == "/index.html")) {
        std::string data((const char*)webui::data(), webui::size());
        respond(fd, 200, data, "text/html; charset=utf-8", webui::gzipped() ? "Content-Encoding: gzip\r\n" : "");
        return;
    }
    // The page's texts in the menus' language (Settings › Language).
    if (m == "GET" && req.path == "/lang.js") {
        std::string code = lang::resolve(e.config().menu_language);
        Json texts = Json::object();
        for (const auto& line : split(lang::table(code, 'w'), '\n', false)) {
            size_t tab = line.find('\t');
            if (tab != std::string::npos) texts[line.substr(0, tab)] = line.substr(tab + 1);
        }
        Json j = Json::object();
        j["code"] = code;
        j["texts"] = texts;
        respond(fd, 200, "window.OC_LANG = " + j.dump() + ";\n", "text/javascript; charset=utf-8");
        return;
    }
    // The page's fonts and their licences, and the code it loads when it
    // needs it (the terminal), from the app's bundle (romfs:/web). The NRO
    // carries that code gzipped (name.gz), and it goes out as it is.
    if (m == "GET" && parts.size() == 2 && parts[0] == "assets") {
        const std::string& name = parts[1];
        bool ok = !name.empty() && name.size() < 64 && name[0] != '.' &&
                  std::all_of(name.begin(), name.end(), [](char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '-'; });
        std::string data;
        bool js = ends_with(name, ".js"), gz = false;
        if (ok && js && vfs::read_file("romfs:/web/" + name + ".gz", data, 4u << 20)) gz = true;
        else if (!ok || !vfs::read_file("romfs:/web/" + name, data, 4u << 20)) { error(fd, 404, "not found"); return; }
        std::string type = ends_with(name, ".woff2") ? "font/woff2" : ends_with(name, ".txt") ? "text/plain; charset=utf-8"
                         : js ? "text/javascript; charset=utf-8" : "application/octet-stream";
        // The code changes with the app, the fonts don't.
        std::string headers = js ? "Cache-Control: no-cache\r\n" : "Cache-Control: public, max-age=604800\r\n";
        if (gz) headers += "Content-Encoding: gzip\r\n";
        respond(fd, 200, data, type, headers);
        return;
    }
    if (m == "POST" && req.path == "/pair") {
        std::string token = pair(body["code"].str(), body["name"].str());
        if (token.empty()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(400));
            error(fd, 403, "That code is not valid any more. Scan the QR code again, or open Settings › Phone & PC on the console.");
            return;
        }
        json(fd, Json::object().set("token", token));
        return;
    }
    if (m == "GET" && req.path == "/pair") {
        json(fd, Json::object().set("required", auth_required()).set("password", !password_.empty()).set("ask", true));
        return;
    }
    // OpenCode's phone app: it scanned {"code", "urls"} (Phone & PC, "OpenCode
    // app") and trades the code for a token it sends as Basic auth's password.
    if (m == "GET" && starts_with(req.path, "/auth/connect/")) {
        std::string code = req.path.substr(14), dec;
        for (size_t i = 0; i < code.size(); i++) {
            if (code[i] == '%' && i + 2 < code.size()) { dec += (char)strtol(code.substr(i + 1, 2).c_str(), nullptr, 16); i += 2; }
            else dec += code[i];
        }
        // A browser that opened the link (OpenCode's own pairing link) goes on
        // to the WebUI, which signs itself in with the code; an app asking
        // for JSON gets its token.
        std::string accept = req.header("accept");
        if (!contains(accept, "json") && contains(accept, "text/html")) {
            std::string c, more;
            for (char ch : dec)
                if (isalnum((unsigned char)ch)) c += (char)toupper((unsigned char)ch);
            // What the console's link carries besides the code (connect=...,
            // signin=...): letters, digits and = & _ - . only, for the WebUI.
            for (char ch : req.query)
                if (isalnum((unsigned char)ch) || strchr("=&_-.", ch)) more += ch;
            respond(fd, 302, "", "text/plain",
                    "Location: /#pair=" + c.substr(0, 16) + (more.empty() ? "" : "&" + more.substr(0, 200)) + "\r\n");
            return;
        }
        std::string token = pair(dec, "OpenCode app");
        if (token.empty()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(400));
            json(fd, Json::object().set("_tag", "UnauthorizedError")
                         .set("message", "That code is not valid any more: open Phone & PC on the console and scan its OpenCode app code again."), 401);
            return;
        }
        json(fd, Json::object().set("token", token));
        return;
    }
    // The sysmodule tells the headless agent to go: idle, or the app opening.
    if (agentd_ && m == "POST" && req.path == "/agentd/quit") {
        std::string tok = console::control_token(e);
        std::string given = req.header("authorization");
        if (tok.empty() || given != "Bearer " + tok) { error(fd, 401, "the sysmodule's key is needed"); return; }
        quit_ = body["give_back"].boolean(true) ? 1 : 2;
        json(fd, Json::object().set("ok", true));
        return;
    }
    // A browser asks the console to let it in; someone at the console allows it.
    if (agentd_ && req.path == "/pair/ask") {
        error(fd, 503, "OpenCodeNX is closed on the console: open it there to allow this browser");
        return;
    }
    if (m == "POST" && req.path == "/pair/ask") {
        std::string ip;
        struct sockaddr_in peer;
        socklen_t plen = sizeof peer;
        if (getpeername(fd, (struct sockaddr*)&peer, &plen) == 0) {
            char b[INET_ADDRSTRLEN] = {0};
            inet_ntop(AF_INET, &peer.sin_addr, b, sizeof b);
            ip = b;
        }
        std::string err;
        std::string id = ask(body["name"].str(), ip, &err);
        if (id.empty()) { error(fd, 429, err); return; }
        json(fd, Json::object().set("id", id));
        return;
    }
    if (m == "GET" && req.path == "/pair/ask") {
        json(fd, ask_state(req.param("id")));
        return;
    }
    // ── A paired PC (core/runner.hpp): it pairs with the code, then its
    // frames are sealed with the key that gave it ──
    if (m == "POST" && req.path == "/runner/pair") {
        std::string err;
        Json reply = pair_runner(body, &err);
        if (reply.is_null()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(400));
            error(fd, 403, err);
            return;
        }
        json(fd, reply);
        return;
    }
    if (m == "GET" && req.path == "/runner/connect") {
        std::string id = req.param("id"), pc_nonce = req.param("nonce"), key = runner::hub().key_of(id);
        if (key.empty() || pc_nonce.size() != 32 || to_lower(req.header("Upgrade")) != "opencodenx-runner") {
            error(fd, 403, "This PC isn't paired with the console any more. Run `opencodenx runner CODE` with the code in Settings › Phone & PC.");
            return;
        }
        std::string nonce = platform::random_hex(16);
        if (!send_str(fd, "HTTP/1.1 101 Switching Protocols\r\nUpgrade: opencodenx-runner\r\nConnection: Upgrade\r\nX-Runner-Nonce: " + nonce + "\r\n\r\n")) return;
        runner::hub().serve(fd, id, runner::session_key(key, pc_nonce, nonce));
        return;
    }
#ifndef OCNX_AGENTD
    // The report for help, for the phone that scanned the app's QR code.
    if (m == "GET" && req.path == "/report.zip" && !req.param("key").empty()) {
        bool good;
        {
            std::lock_guard<std::mutex> g(report_mu_);
            good = !report_key_.empty() && req.param("key") == report_key_ && platform::uptime_ms() < report_key_until_;
        }
        if (!good) { error(fd, 403, "This link is old: open + \u203a Report for help on the console again."); return; }
        send_report(fd, e, "a phone (the app's QR code)");
        return;
    }
#endif
    if (auth_required()) {
        std::string auth = req.header("Authorization"), secret;
        if (starts_with(auth, "Basic ")) {
            std::string dec = base64_decode(auth.substr(6));
            size_t colon = dec.find(':');
            secret = colon == std::string::npos ? dec : dec.substr(colon + 1);
        } else if (starts_with(auth, "Bearer ")) secret = auth.substr(7);
        else if (!req.param("auth_token").empty()) {   // OpenCode's: base64 of "opencode:<token>"
            std::string dec = base64_decode(req.param("auth_token"));
            size_t colon = dec.find(':');
            secret = colon == std::string::npos ? dec : dec.substr(colon + 1);
        } else secret = req.param("password");
        bool ok = (!password_.empty() && secret == password_) || token_valid(secret);
        if (!ok) {
            std::string why = password_.empty() ? "sign in by scanning the QR code on the console" : "password required";
            if (starts_with(req.path, "/api/")) json(fd, Json::object().set("_tag", "UnauthorizedError").set("message", why), 401);
            else error(fd, 401, why);
            return;
        }
    }

#ifndef OCNX_AGENTD
    if (m == "GET" && req.path == "/report.zip") { send_report(fd, e, "the WebUI"); return; }
#endif

    // ── OpenCode's newer API (/api/...), for OpenCode's phone app ──
    if (starts_with(req.path, "/api/")) {
        if (m == "GET" && req.path == "/api/event") { api_events(fd, req.query); return; }
        if (m == "POST" && req.path == "/api/pair") {
            std::string code = pairing_code();
            int64_t left;
            {
                Lock lk(pair_mu_);
                left = std::max<int64_t>(0, (pair_code_ms_ + 10 * 60 * 1000 - now_ms()) / 1000);
            }
            json(fd, Json::object().set("code", code).set("expires_in", (double)left));
            return;
        }
        apiv2::Reply r;
        std::string base = url();
        if (!base.empty() && base.back() == '/') base.pop_back();
        if (apiv2::route(e, m, req.path, apiv2::parse_query(req.query), body, {base}, r)) {
            respond(fd, r.status, r.body);
            return;
        }
        // Noted once each: the phone app only shows "HTTP 404".
        if (note) {
            std::string what = m;
            for (size_t i = 0; i < parts.size(); i++) {
                size_t us = parts[i].find('_');
                what += (i ? "/" : " /") + (us != std::string::npos && us <= 4 ? parts[i].substr(0, us) + "_…" : utf8_truncate(parts[i], 60));
            }
            static std::mutex mu;
            static std::set<std::string> seen;
            Lock lk(mu);
            if (seen.size() < 60 && seen.insert(what).second) note("OpenCode's app asked for a route that isn't here: " + what);
        }
        json(fd, Json::object().set("_tag", "NotFoundError").set("message", "No such route: " + m + " " + req.path), 404);
        return;
    }

    // ── Updates (the console installs them when the app closes) ──
    if (m == "GET" && req.path == "/update") { json(fd, updater::status_json()); return; }
    if (m == "POST" && req.path == "/update/check") { updater::start_check(); json(fd, updater::status_json()); return; }
    if (m == "POST" && req.path == "/update/download") { updater::start_download(); json(fd, updater::status_json()); return; }
    if (m == "POST" && req.path == "/update/test") { updater::start_test(); json(fd, updater::status_json()); return; }

    // ── Paired PCs (`opencodenx runner`) ──
    if (m == "GET" && req.path == "/runner") {
        Json arr = Json::array();
        for (const auto& p : runner::hub().list()) {
            Json j = Json::object();
            j["id"] = p.id;
            j["name"] = p.name;
            j["connected"] = p.connected;
            j["os"] = p.os;
            j["host"] = p.host;
            j["workspace"] = p.workspace;
            j["tools"] = p.tools.is_object() ? p.tools : Json::object();
            j["created"] = (double)p.created;
            j["last_seen"] = (double)p.last_seen;
            arr.push_back(j);
        }
        json(fd, arr);
        return;
    }
    if (m == "DELETE" && parts.size() == 2 && parts[0] == "runner") {
        if (!runner::hub().remove(parts[1])) { error(fd, 404, "no such PC"); return; }
        json(fd, Json(true));
        return;
    }

    // ── MCP servers (Settings, Extensions) ──
    if (m == "GET" && req.path == "/mcp") { json(fd, mcp_list(e)); return; }
    // OpenCode plugins: what loaded, their tools and hooks (plugins.cpp).
    if (m == "GET" && req.path == "/plugin") { json(fd, e.plugin_status()); return; }
    // The config's references: folders and Git repositories (references.cpp).
    if (m == "GET" && req.path == "/reference") { json(fd, e.reference_list()); return; }
    // OpenCode's TUI toasts and log lines, as plugins send them.
    if (m == "POST" && req.path == "/tui/show-toast") {
        Json b = Json::parse_or(req.body);
        Json t = Json::object();
        t["title"] = b["title"].str();
        t["message"] = b["message"].str();
        t["variant"] = b["variant"].str("info");
        e.emit("tui.toast.show", t);
        json(fd, Json(true));
        return;
    }
    if (m == "POST" && req.path == "/log") {
        Json b = Json::parse_or(req.body);
        std::string line = iso_time(now_ms()) + " " + b["level"].str("info") + " " + b["service"].str("plugin") + ": " + b["message"].str();
        if (b["extra"].is_object() && b["extra"].size() > 0) line += " " + b["extra"].dump();
        vfs::mkdirs(e.data_dir() + "/logs");
        vfs::write_file(e.data_dir() + "/logs/plugins.log", line + "\n", true);
        json(fd, Json(true));
        return;
    }
    if ((m == "POST" && req.path == "/mcp") || (m == "PATCH" && parts.size() == 2 && parts[0] == "mcp")) {
        std::string name = m == "POST" ? trim(body["name"].str()) : parts[1];
        if (!mcp_name_ok(name)) { error(fd, 400, "a server's name is letters, digits, _ and - (up to 64)"); return; }
        Config& c = e.config();
        Json file;
        Config::read_config_file(c.config_path(), file);
        const Json* mm = file.find("mcp");
        const Json* old = mm ? mm->find(name) : nullptr;
        Json entry;
        if (m == "POST") {
            entry = body["config"];
            if (old) restore_secrets(entry, *old);
        } else {
            if (!old) {
                std::map<std::string, std::string> origins;
                Config::load_mcp(e.data_dir(), e.project_dir(), &origins);
                auto it = origins.find(name);
                if (it == origins.end()) error(fd, 404, "no MCP server named " + name);
                else error(fd, 409, name + " is set in " + it->second + "; change it there");
                return;
            }
            entry = *old;
            if (body["enabled"].is_bool()) entry["enabled"] = body["enabled"];
        }
        mcp::ServerConfig sc;
        std::string err;
        if (!mcp::ServerConfig::from_json(name, entry, sc, &err)) { error(fd, 400, err); return; }
        if (!c.save_config_value("mcp." + name, entry, &err)) { error(fd, 500, err); return; }
        e.reload_mcp();
        Json all = mcp_list(e);
        json(fd, all[name]);
        return;
    }
    if (m == "DELETE" && parts.size() == 2 && parts[0] == "mcp") {
        std::string err;
        if (!mcp_name_ok(parts[1]) || !e.config().remove_config_value("mcp." + parts[1], &err)) {
            if (!err.empty()) { error(fd, 500, err); return; }
            std::map<std::string, std::string> origins;
            Config::load_mcp(e.data_dir(), e.project_dir(), &origins);
            auto it = origins.find(parts[1]);
            if (it == origins.end()) error(fd, 404, "no MCP server named " + parts[1]);
            else error(fd, 409, parts[1] + " is set in " + it->second + "; remove it there");
            return;
        }
        e.reload_mcp();
        json(fd, Json(true));
        return;
    }
    if (m == "POST" && parts.size() == 3 && parts[0] == "mcp" && (parts[2] == "connect" || parts[2] == "disconnect")) {
        bool ok = parts[2] == "connect" ? e.mcp().connect(parts[1]) : e.mcp().disconnect(parts[1]);
        if (!ok) { error(fd, 404, "no MCP server named " + parts[1]); return; }
        Json all = mcp_list(e);
        json(fd, all[parts[1]]);
        return;
    }

    // ── Background tasks (the Tasks panel) ──
    if (m == "GET" && req.path == "/task") {
        Json arr = Json::array();
        for (const auto& t : e.tasks(req.param("sessionID"))) arr.push_back(t.to_json());
        json(fd, arr);
        return;
    }
    if (parts.size() >= 2 && parts.size() <= 3 && parts[0] == "task") {
        Engine::BgTask t;
        if (!e.task(parts[1], t)) { error(fd, 404, "no task " + parts[1]); return; }
        if (m == "GET" && parts.size() == 2) { json(fd, t.to_json()); return; }
        if (m == "POST" && parts.size() == 3 && parts[2] == "cancel") {
            e.cancel_task(parts[1]);   // an ended task stays as it was
            e.wait_task(parts[1], 2000);
            e.task(parts[1], t);
            json(fd, t.to_json());
            return;
        }
        if (m == "GET" && parts.size() == 3 && parts[2] == "log") {
            // A shell job's output from ?offset= on (at most 256 KB), with
            // its whole size in X-Log-Size so the page can ask for the rest.
            if (t.log.empty()) { error(fd, 404, "a subagent's work is in its session, " + t.child_session); return; }
            uint64_t size = vfs::stat(t.log).size;
            uint64_t from = std::min<uint64_t>((uint64_t)std::max<int64_t>(0, atoll(req.param("offset").c_str())), size);
            std::string part;
            if (FILE* f = fopen(vfs::real(t.log).c_str(), "rb")) {
                part.resize((size_t)std::min<uint64_t>(size - from, 256 * 1024));
                if (fseek(f, (long)from, SEEK_SET) != 0) part.clear();
                else part.resize(fread(&part[0], 1, part.size(), f));
                fclose(f);
            }
            respond(fd, 200, part, "text/plain; charset=utf-8",
                    "X-Log-Size: " + std::to_string(size) + "\r\nAccess-Control-Expose-Headers: X-Log-Size\r\n");
            return;
        }
        error(fd, 405, "use GET /task/ID, GET /task/ID/log or POST /task/ID/cancel");
        return;
    }

    // ── Console control (ocnxd): its settings, and the page's way to it ──
    if (m == "GET" && req.path == "/console/state") {
        json(fd, console::state(e));
        return;
    }
    if (m == "POST" && (req.path == "/console/enable" || req.path == "/console/disable")) {
        std::string err;
        Json in = Json::parse_or(req.body, Json::object());
        bool ok = req.path == "/console/enable" ? console::enable(e, in["lan"].boolean(false), err) : console::disable(e, err);
        Json st = console::state(e);
        if (!ok) st["error"] = err;
        json(fd, st);
        return;
    }
    if (parts.size() >= 3 && parts[0] == "console" && parts[1] == "v1") {
        // The page's controller and pictures go through here, so the page
        // never holds ocnxd's token.
        console::Target t;
        std::string err;
        if (!console::target(e, t, err)) { error(fd, 409, err); return; }
        if (m == "GET" && req.path == "/console/v1/live" &&
            to_lower(req.header("Upgrade")) == "websocket" && !req.header("Sec-WebSocket-Key").empty()) {
            // The live controller: the browser's WebSocket goes
            // through to ocnxd as it is (its answer included), both ways,
            // until either side closes.
            std::string q;
            for (const auto& kv : split(req.query, '&'))
                if (!starts_with(kv, "password=") && !starts_with(kv, "token=") && !kv.empty()) q += (q.empty() ? "?" : "&") + kv;
            int up = console::open_websocket(t, req.path.substr(8) + q, req.header("Sec-WebSocket-Key"), err);
            if (up < 0) { error(fd, 502, err); return; }
            char buf[16384];
            while (running_) {
                struct pollfd p[2] = {{fd, POLLIN, 0}, {up, POLLIN, 0}};
                int r = poll(p, 2, 200);
                if (r < 0) break;
                if (r == 0) continue;
                bool done = false;
                for (int k = 0; k < 2 && !done; k++) {
                    if (!(p[k].revents & (POLLIN | POLLHUP | POLLERR))) continue;
                    ssize_t n = recv(p[k].fd, buf, sizeof buf, 0);
                    done = n <= 0 || !send_all(p[1 - k].fd, buf, (size_t)n);
                }
                if (done) break;
            }
            close(up);
            return;
        }
        std::string path = req.path.substr(8) + (req.query.empty() ? "" : "?" + req.query);
        console::Reply r = console::call(t, m, path, req.body, 180);
        if (!r.error.empty()) { error(fd, 502, r.error); return; }
        respond(fd, (int)r.status, r.body, r.type.empty() ? "application/json" : r.type, "Cache-Control: no-store\r\n");
        return;
    }

    // ── Paired devices ──
    if (m == "GET" && req.path == "/pair/devices") {
        Json arr = Json::array();
        for (const auto& d : devices()) {
            Json j = Json::object();
            j["id"] = d.id;
            j["name"] = d.name;
            j["created"] = (double)d.created;
            j["last_seen"] = (double)d.last_seen;
            arr.push_back(j);
        }
        json(fd, arr);
        return;
    }
    // The link OpenCode's phone app takes pasted, for the WebUI to show.
    if (m == "GET" && req.path == "/pair/link") {
        json(fd, Json::object().set("link", pair_url()).set("code", pairing_code()));
        return;
    }
    // The QR code OpenCode's phone app scans, for the WebUI to show.
    if (m == "GET" && req.path == "/pair/app.svg") {
        std::string svg;
        try {
            auto q = qrcodegen::QrCode::encodeText(app_pair_payload().c_str(), qrcodegen::QrCode::Ecc::MEDIUM);
            int n = q.getSize(), b = 2;
            std::string d;
            for (int y = 0; y < n; y++)
                for (int x = 0; x < n; x++)
                    if (q.getModule(x, y)) d += "M" + std::to_string(x + b) + " " + std::to_string(y + b) + "h1v1h-1z";
            std::string w = std::to_string(n + 2 * b);
            svg = "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 " + w + " " + w + "\" shape-rendering=\"crispEdges\">"
                  "<rect width=\"" + w + "\" height=\"" + w + "\" fill=\"#fff\"/><path d=\"" + d + "\" fill=\"#000\"/></svg>";
        } catch (const std::exception&) {}
        if (svg.empty()) respond(fd, 500, "{\"error\":\"no QR code\"}", "application/json");
        else respond(fd, 200, svg, "image/svg+xml", "Cache-Control: no-store\r\n");
        return;
    }
    if (m == "DELETE" && parts.size() == 3 && parts[0] == "pair" && parts[1] == "devices") {
        json(fd, Json(remove_device(parts[2])));
        return;
    }

    // ── Sign in with OpenRouter (OAuth PKCE). The verifier stays here; the
    // phone only carries the code back. ──
    if (m == "POST" && req.path == "/oauth/openrouter/start") {
        std::string verifier = platform::random_hex(32), state = platform::random_hex(12);
        std::string hex = sha256_hex(verifier), raw;
        for (size_t i = 0; i + 1 < hex.size(); i += 2) raw += (char)strtol(hex.substr(i, 2).c_str(), nullptr, 16);
        std::string challenge = base64_encode(raw);
        for (auto& ch : challenge) ch = ch == '+' ? '-' : ch == '/' ? '_' : ch;
        while (!challenge.empty() && challenge.back() == '=') challenge.pop_back();
        {
            Lock lk(pair_mu_);
            for (auto it = oauth_.begin(); it != oauth_.end();)
                it = now_ms() - it->second.second > 20 * 60 * 1000 ? oauth_.erase(it) : std::next(it);
            oauth_[state] = {verifier, now_ms()};
        }
        std::string host = req.header("Host");
        std::string back = body["return_url"].str(host.empty() ? url() : "http://" + host + "/");
        std::string q = "code_challenge=" + challenge + "&code_challenge_method=S256&key_label=" + http::url_encode("OpenCodeNX (Switch)");
        Json j = Json::object();
        j["url"] = "https://openrouter.ai/auth?callback_url=" + http::url_encode(back) + "&" + q + "&state=" + state;
        j["headless_url"] = "https://openrouter.ai/auth?" + q;
        j["state"] = state;
        json(fd, j);
        return;
    }
    if (m == "POST" && req.path == "/oauth/openrouter/finish") {
        std::string verifier, state = body["state"].str();
        {
            Lock lk(pair_mu_);
            auto it = oauth_.find(state);
            if (it != oauth_.end()) verifier = it->second.first;
        }
        if (verifier.empty()) { error(fd, 400, "This sign-in has expired. Start it again."); return; }
        http::Request hr;
        hr.method = "POST";
        hr.url = "https://openrouter.ai/api/v1/auth/keys";
        hr.headers = {{"Content-Type", "application/json"}};
        hr.body = Json::object().set("code", trim(body["code"].str())).set("code_verifier", verifier).set("code_challenge_method", "S256").dump();
        hr.timeout_sec = 30;
        http::Response res = http::perform(hr);
        Json rj = Json::parse_or(res.body, Json::object());
        std::string key = rj["key"].str();
        if (!res.ok() || key.empty()) {
            std::string why = rj["error"]["message"].str(rj["error"].str(res.error.empty() ? "HTTP " + std::to_string(res.status) : res.error));
            error(fd, 502, "OpenRouter did not give a key: " + why);
            return;
        }
        {
            Lock lk(pair_mu_);
            oauth_.erase(state);   // used (a mistyped code can be tried again)
        }
        std::string err;
        if (!e.config().set_api_key("openrouter", key, &err)) { error(fd, 500, err); return; }
        e.emit("provider.connected", Json::object().set("providerID", "openrouter"));
        json(fd, Json::object().set("ok", true).set("providerID", "openrouter"));
        return;
    }

    // ── Events (SSE) ──
    if (m == "GET" && (req.path == "/event" || req.path == "/global/event")) {
        std::mutex qm;
        std::condition_variable qcv;
        std::deque<Event> q;
        bool overflow = false;
        // Called on the engine's threads (some with its lock held): keep it
        // short. Streaming pieces of the same part are merged into one event;
        // the JSON is written on this connection's thread.
        int sub = e.subscribe([&](const Event& ev) {
            std::lock_guard<std::mutex> g(qm);
            if (ev.type == "message.part.delta" && !q.empty() && q.back().type == ev.type) {
                Json& last = q.back().properties;
                const Json& now = ev.properties;
                if (last["partID"].str() == now["partID"].str() && last["field"].str() == now["field"].str()) {
                    last["delta"] = last["delta"].str() + now["delta"].str();
                    return;
                }
            }
            if (q.size() > 5000) { overflow = true; return; }
            q.push_back(ev);
            qcv.notify_one();
        });
        std::string h = "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nCache-Control: no-cache\r\nConnection: keep-alive\r\n"
                        "Access-Control-Allow-Origin: *\r\nX-Accel-Buffering: no\r\n\r\n";
        bool ok = send_str(fd, h) && send_str(fd, "data: {\"type\":\"server.connected\",\"properties\":{\"time\":" + std::to_string(now_ms()) + "}}\n\n");
        auto last_beat = std::chrono::steady_clock::now();
        while (ok && running_) {
            std::deque<Event> batch;
            {
                std::unique_lock<std::mutex> lk(qm);
                qcv.wait_for(lk, std::chrono::milliseconds(500), [&] { return !q.empty(); });
                if (!q.empty() && q.back().type == "message.part.delta") {
                    // Streaming: gather about 30 ms of it into one write.
                    lk.unlock();
                    std::this_thread::sleep_for(std::chrono::milliseconds(30));
                    lk.lock();
                }
                batch.swap(q);
                if (overflow) { ok = false; break; }
            }
            std::string out;
            for (const auto& ev : batch) out += "data: " + ev.to_json().dump() + "\n\n";
            if (!out.empty()) ok = send_str(fd, out);
            // A heartbeat the page sees (an SSE comment never reaches it): a
            // page that hears nothing for a while knows the stream died and
            // reconnects, and the busy sessions let it catch up on a turn
            // whose events it missed.
            if (ok && std::chrono::steady_clock::now() - last_beat > std::chrono::seconds(10)) {
                Json busy = Json::array();
                for (const auto& id : e.busy_ids()) busy.push_back(id);
                Json hb = Json::object().set("type", "server.heartbeat")
                              .set("properties", Json::object().set("time", (int64_t)now_ms()).set("busy", busy));
                ok = send_str(fd, "data: " + hb.dump() + "\n\n");
                last_beat = std::chrono::steady_clock::now();
            }
            // Detect a closed client.
            struct pollfd p{fd, POLLIN, 0};
            if (ok && poll(&p, 1, 0) > 0) {
                char c;
                if (recv(fd, &c, 1, MSG_DONTWAIT) <= 0) ok = false;
            }
        }
        e.unsubscribe(sub);
        return;
    }

    // ── Terminals (OpenCode's /pty): nxsh's interactive shell, one per terminal ──
    if (!parts.empty() && parts[0] == "pty") {
        pty::Manager& pm = e.terminals();
        pty::Info info;
        if (parts.size() == 1 && m == "GET") {
            Json arr = Json::array();
            for (auto& t : pm.list()) arr.push_back(t.to_json());
            json(fd, arr);
            return;
        }
        if (parts.size() == 1 && m == "POST") {
            json(fd, pm.create(body).to_json());
            return;
        }
        if (parts.size() == 2 && m == "GET") {
            if (!pm.get(parts[1], info)) { error(fd, 404, "Session not found"); return; }
            json(fd, info.to_json());
            return;
        }
        if (parts.size() == 2 && m == "PUT") {
            if (!pm.update(parts[1], body, info)) { error(fd, 404, "Session not found"); return; }
            json(fd, info.to_json());
            return;
        }
        if (parts.size() == 2 && m == "DELETE") {
            if (!pm.remove(parts[1])) { error(fd, 404, "Session not found"); return; }
            json(fd, Json(true));
            return;
        }
        if (parts.size() == 3 && parts[2] == "connect" && m == "GET") {
            // The keys come in as messages and what the terminal prints goes
            // out as text messages, starting with what it printed before.
            struct Out {
                std::mutex m;
                std::string text;
                bool closed = false;
            };
            auto out = std::make_shared<Out>();
            std::string backlog;
            const std::string id = parts[1];
            int conn = pm.connect(
                id,
                [out](const std::string& s) {
                    std::lock_guard<std::mutex> g(out->m);
                    if (out->text.size() < (8u << 20)) out->text += s;
                },
                [out] {
                    std::lock_guard<std::mutex> g(out->m);
                    out->closed = true;
                },
                &backlog);
            if (!conn) { error(fd, 404, "Session not found"); return; }
            if (!ws_handshake(fd, req)) {
                pm.disconnect(id, conn);
                error(fd, 400, "expected a WebSocket");
                return;
            }
            bool ok = true;
            auto send_text = [&](const std::string& t) {
                for (size_t i = 0; ok && i < t.size();) {
                    size_t e2 = utf8_cut(t, i + 65536);
                    if (e2 <= i) e2 = std::min(t.size(), i + 65536);
                    ok = send_str(fd, ws_frame(1, t.substr(i, e2 - i)));
                    i = e2;
                }
            };
            send_text(backlog);
            std::string in, msg;
            char tmp[8192];
            while (ok && running_) {
                std::string text;
                bool closed;
                {
                    std::lock_guard<std::mutex> g(out->m);
                    text.swap(out->text);
                    closed = out->closed;
                }
                if (!text.empty()) send_text(text);
                if (closed) {
                    send_str(fd, ws_frame(8, std::string("\x03\xe8", 2)));
                    break;
                }
                struct pollfd p{fd, POLLIN, 0};
                int r = poll(&p, 1, text.empty() ? 15 : 0);
                if (r < 0) break;
                if (r == 0) continue;
                ssize_t n = recv(fd, tmp, sizeof tmp, 0);
                if (n <= 0) break;
                in.append(tmp, (size_t)n);
                for (;;) {
                    int op = 0;
                    bool fin = false;
                    std::string payload;
                    long used = ws_parse(in, op, fin, payload);
                    if (used < 0) { ok = false; break; }
                    if (used == 0) break;
                    in.erase(0, (size_t)used);
                    if (op == 8) {
                        send_str(fd, ws_frame(8, payload.substr(0, 2)));
                        ok = false;
                        break;
                    }
                    if (op == 9) { ok = send_str(fd, ws_frame(10, payload)); continue; }
                    if (op == 10) continue;
                    msg += payload;
                    if (fin) {
                        pm.input(id, msg);
                        msg.clear();
                    }
                }
            }
            pm.disconnect(id, conn);
            return;
        }
        error(fd, 404, "not found");
        return;
    }

    // ── App / config ──
    if (m == "GET" && (req.path == "/app" || req.path == "/global/health")) {
        Json j = Json::object();
        j["name"] = "OpenCodeNX";
        j["version"] = APP_VERSION;
        j["healthy"] = true;
        j["platform"] = platform::name();
        j["url"] = url();
        j["data_dir"] = e.data_dir();
        if (agentd_) j["agentd"] = true;   // the app is closed: the sysmodule runs the chat
        json(fd, j);
        return;
    }
    if (m == "GET" && req.path == "/config") {
        Json j = e.config().raw;
        if (j.is_object()) {   // these may hold keys; /mcp shows MCP servers without them
            j.erase("provider");
            j.erase("mcp");
        }
        j["model"] = e.config().effective_model();
        j["small_model"] = e.config().effective_small_model();
        j["default_agent"] = e.config().default_agent;
        j["theme"] = e.config().theme;
        j["auto_approve"] = e.config().auto_approve;
        j["expert_mode"] = e.config().expert_mode;
        j["show_thinking"] = e.config().show_thinking;
        j["show_details"] = e.config().show_details;
        j["followup"] = e.config().followup;
        j["language"] = e.config().language;
        j["menu_language"] = e.config().menu_language;
        Json langs = Json::array();
        for (const auto& l : lang::choices()) {
            Json one = Json::array();
            one.push_back(l.code);
            one.push_back(l.name);
            langs.push_back(one);
        }
        j["menu_languages"] = langs;
        Json rm = Json::array();
        for (const auto& r : e.config().recent_models) rm.push_back(r);
        j["recent_models"] = rm;
        for (const auto* l : {&e.config().favorite_models, &e.config().pinned_sessions}) {
            Json a = Json::array();
            for (const auto& r : *l) a.push_back(r);
            j[l == &e.config().favorite_models ? "favorite_models" : "pinned_sessions"] = a;
        }
        Json mv = Json::object();
        for (const auto& v : e.config().model_variants) mv[v.first] = v.second;
        j["model_variants"] = mv;
        json(fd, j);
        return;
    }
    // UI settings shared with the console (state.json): default model, theme, toggles.
    if ((m == "PATCH" || m == "POST") && req.path == "/config") {
        Config& c = e.config();
        std::string mr = model_ref(body["model"]);
        if (!mr.empty()) {
            const ProviderInfo* p = nullptr;
            ModelInfo mi;
            if (!c.resolve_model(mr, p, mi)) { error(fd, 400, "unknown model " + mr); return; }
            c.remember_model(mr);
        }
        if (body["theme"].is_string()) c.theme = body["theme"].str();
        if (body["auto_approve"].is_bool()) c.auto_approve = body["auto_approve"].boolean();
        if (body["expert_mode"].is_bool()) c.expert_mode = body["expert_mode"].boolean();
        if (body["show_thinking"].is_bool()) c.show_thinking = body["show_thinking"].boolean();
        if (body["show_details"].is_bool()) c.show_details = body["show_details"].boolean();
        for (auto* l : {&c.favorite_models, &c.pinned_sessions}) {
            const Json& a = body[l == &c.favorite_models ? "favorite_models" : "pinned_sessions"];
            if (!a.is_array()) continue;
            l->clear();
            for (const auto& r : a.elements())
                if (r.is_string() && l->size() < 200 && std::find(l->begin(), l->end(), r.str()) == l->end()) l->push_back(r.str());
        }
        if (body["followup"].is_string()) c.followup = body["followup"].str() == "steer" ? "steer" : "queue";
        if (body["language"].is_string()) c.language = utf8_truncate(trim(body["language"].str()), 40);
        bool menus = false;
        if (body["menu_language"].is_string()) {
            std::string code = body["menu_language"].str();
            const auto& known = lang::choices();
            if (!code.empty() && std::none_of(known.begin(), known.end(), [&](const lang::Choice& l) { return code == l.code; })) {
                error(fd, 400, "unknown menu language " + utf8_truncate(code, 20));
                return;
            }
            menus = code != c.menu_language;
            c.menu_language = code;
        }
        std::string err;
        if (!c.save_state(&err)) { error(fd, 500, err); return; }
        if (menus) {
            console::share_language(e);
            lang::changes++;
        }
        Json j = Json::object();
        j["model"] = c.effective_model();
        j["theme"] = c.theme;
        j["auto_approve"] = c.auto_approve;
        j["expert_mode"] = c.expert_mode;
        j["show_thinking"] = c.show_thinking;
        j["show_details"] = c.show_details;
        j["followup"] = c.followup;
        j["language"] = c.language;
        j["menu_language"] = c.menu_language;
        json(fd, j);
        return;
    }
    // Model variants (/effort): what the session's model offers and the one
    // picked for it. POST {session, variant} picks one ("" or "default": the
    // model's default); it is remembered per model, as in the console app.
    if (req.path == "/variant" && (m == "GET" || m == "POST")) {
        std::string sid = m == "GET" ? req.param("session") : body["session"].str(body["sessionID"].str());
        if (!sid.empty() && !e.has_session(sid)) { error(fd, 404, "no such session"); return; }
        if (m == "POST") {
            std::string err;
            if (!e.set_session_variant(sid, body["variant"].str(), &err)) { error(fd, 400, err); return; }
        }
        Engine::VariantState st = e.session_variants(sid);
        Json j = Json::object();
        j["model"] = st.model;
        {   // its name and provider's, as the overlay shows them
            const ProviderInfo* p = nullptr;
            ModelInfo mi;
            if (!st.model.empty() && e.config().resolve_model(st.model, p, mi)) {
                j["name"] = mi.name.empty() ? mi.id : mi.name;
                j["provider"] = p->name;
            }
        }
        j["reasoning"] = st.reasoning;
        Json ids = Json::array();
        for (const auto& v : st.ids) ids.push_back(v);
        j["variants"] = ids;
        j["current"] = st.current;
        json(fd, j);
        return;
    }
    // The in-game overlay's model picker: the models that work now, small
    // enough for the overlay's memory. Favorites, recent ones, the free ones, then each
    // connected provider's; a provider with many models comes as a row
    // ({id, title, count}) whose models ?provider=ID gives. Picking one is
    // PATCH /session/ID {model} (or PATCH /config for new sessions).
    if (m == "GET" && req.path == "/model/choices") {
        std::string sid = req.param("session"), only = req.param("provider");
        if (!sid.empty() && !e.has_session(sid)) { error(fd, 404, "no such session"); return; }
        const Config& cfg = e.config();
        constexpr size_t kInline = 12, kMax = 1000;
        Engine::VariantState st = e.session_variants(sid);
        Json j = Json::object();
        j["current"] = st.model;
        const ProviderInfo* cp = nullptr;
        ModelInfo cm;
        if (!st.model.empty() && cfg.resolve_model(st.model, cp, cm)) {
            j["name"] = cm.name.empty() ? cm.id : cm.name;
            j["provider"] = cp->name;
        }
        auto tokens = [](int64_t n) {
            if (n <= 0) return std::string();
            if (n >= 1000000) return std::to_string(n / 1000000) + (n % 1000000 >= 100000 ? "." + std::to_string(n % 1000000 / 100000) : "") + "M";
            return std::to_string(n / 1000) + "K";
        };
        auto entry = [&](const ProviderInfo& p, const ModelInfo& mi, const std::string& detail) {
            Json x = Json::object();
            x["ref"] = p.id + "/" + mi.id;
            x["name"] = mi.name.empty() ? mi.id : mi.name;
            std::string d = detail;
            if (d.empty()) {
                d = tokens(mi.context);
                if (mi.reasoning) d += std::string(d.empty() ? "" : " \xC2\xB7 ") + "reasoning";
                if (mi.images) d += std::string(d.empty() ? "" : " \xC2\xB7 ") + "vision";
            }
            x["detail"] = d;
            if (mi.free) x["free"] = true;
            return x;
        };
        auto works = [&](const ProviderInfo& p, const ModelInfo& mi) {
            return cfg.listed(mi) && mi.api != "none" && p.usable(mi);
        };
        // Connected, as the app's picker has it, and providers set up in
        // opencodenx.json (a local server needs no key).
        auto connected = [](const ProviderInfo& p) {
            return p.supported() && p.has_key() && (p.needs_key || !p.builtin || p.id == "ollama" || p.id == "lmstudio");
        };
        Json groups = Json::array();
        if (!only.empty()) {
            const ProviderInfo* p = nullptr;
            for (const auto& x : cfg.providers)
                if (x.id == only) p = &x;
            if (!p) { error(fd, 404, "unknown provider " + only); return; }
            Json g = Json::object(), ms = Json::array();
            g["title"] = p->name;
            size_t more = 0;
            for (const auto& mi : p->models) {
                if (!works(*p, mi)) continue;
                if (ms.size() < kMax) ms.push_back(entry(*p, mi, ""));
                else more++;
            }
            g["models"] = ms;
            if (more) g["more"] = (double)more;
            groups.push_back(g);
        } else {
            std::set<std::string> free_shown;
            Json favorite = Json::array(), recent = Json::array();
            for (size_t i = 0; i < cfg.favorite_models.size() && favorite.size() < 30; i++) {
                const ProviderInfo* p = nullptr;
                ModelInfo mi;
                if (cfg.resolve_model(cfg.favorite_models[i], p, mi) && works(*p, mi)) favorite.push_back(entry(*p, mi, p->name));
            }
            if (favorite.size()) groups.push_back(Json::object().set("title", "Favorites").set("models", favorite));
            for (size_t i = 0; i < cfg.recent_models.size() && recent.size() < 5; i++) {
                const ProviderInfo* p = nullptr;
                ModelInfo mi;
                if (std::count(cfg.favorite_models.begin(), cfg.favorite_models.end(), cfg.recent_models[i])) continue;
                if (cfg.resolve_model(cfg.recent_models[i], p, mi) && works(*p, mi)) recent.push_back(entry(*p, mi, p->name));
            }
            if (recent.size()) groups.push_back(Json::object().set("title", "Recent").set("models", recent));
            // Free models first, as OpenCode shows them: they work without a key.
            for (const auto& p : cfg.providers) {
                if (!p.keyless || !p.supported()) continue;
                Json ms = Json::array();
                for (const auto& mi : p.models)
                    if (mi.free && works(p, mi) && ms.size() < kMax) ms.push_back(entry(p, mi, ""));
                if (!ms.size()) continue;
                free_shown.insert(p.id);
                groups.push_back(Json::object().set("title", "Free \xC2\xB7 " + p.name).set("models", ms));
            }
            for (const auto& p : cfg.providers) {
                if (!connected(p)) continue;
                size_t n = 0;
                for (const auto& mi : p.models)
                    if (works(p, mi) && !(mi.free && free_shown.count(p.id))) n++;
                if (!n) continue;
                Json g = Json::object();
                g["title"] = p.name;
                if (n > kInline) {
                    g["id"] = p.id;
                    g["count"] = (double)n;
                } else {
                    Json ms = Json::array();
                    for (const auto& mi : p.models)
                        if (works(p, mi) && !(mi.free && free_shown.count(p.id))) ms.push_back(entry(p, mi, ""));
                    g["models"] = ms;
                }
                groups.push_back(g);
            }
        }
        j["groups"] = groups;
        json(fd, j);
        return;
    }
    // Downloads models.dev and OpenCode Zen's list now.
    if (m == "POST" && req.path == "/provider/refresh") {
        e.start_catalog_refresh(true);
        json(fd, Json(true));
        return;
    }
    if (m == "GET" && (req.path == "/config/providers" || req.path == "/provider" ||
                       (parts.size() == 2 && parts[0] == "provider"))) {
        // With the full catalog there are 300+ providers and ~9,000 models:
        // the list carries models only for providers you can use now and
        // the presets; GET /provider/<id> (or ?all=1) gives the rest.
        bool all_models = req.param("all") == "1";
        std::string only = parts.size() == 2 && parts[0] == "provider" ? parts[1] : "";
        auto model_json = [](const ProviderInfo& p, const ModelInfo& mi) {
            Json mj = Json::object();
            mj["id"] = mi.id;
            mj["name"] = mi.name;
            mj["context"] = (double)mi.context;
            mj["output"] = (double)mi.output;
            mj["reasoning"] = mi.reasoning;
            mj["images"] = mi.images;
            mj["tools"] = mi.tools;
            mj["free"] = mi.free;
            if (!mi.status.empty()) mj["status"] = mi.status;
            if (mi.api == "none") mj["supported"] = false;
            if (mi.cost_input > 0 || mi.cost_output > 0) {
                mj["cost"]["input"] = mi.cost_input;
                mj["cost"]["output"] = mi.cost_output;
            }
            // What /effort offers, keyed like OpenCode's model.variants.
            std::vector<Variant> vs = model_variants(p, mi);
            if (!vs.empty()) {
                Json vj = Json::object();
                for (const auto& v : vs) {
                    Json x = Json::object();
                    if (!v.effort.empty()) x["reasoningEffort"] = v.effort;
                    if (!v.thinking.empty()) x["thinking"]["type"] = v.thinking;
                    if (v.budget > 0) x["thinking"]["budgetTokens"] = v.budget;
                    vj[v.id] = x;
                }
                mj["variants"] = vj;
            }
            return mj;
        };
        Json all = Json::array();
        Json connected = Json::array();
        for (const auto& p : e.config().providers) {
            if (!only.empty() && p.id != only) continue;
            Json pj = Json::object();
            pj["id"] = p.id;
            pj["name"] = p.name;
            pj["api"] = p.api;
            pj["supported"] = p.supported();
            pj["connected"] = p.has_key();
            pj["keyless"] = p.keyless;
            pj["needs_key"] = p.needs_key;
            pj["preset"] = p.preset;
            pj["key_url"] = p.key_url;
            if (!p.doc.empty()) pj["doc"] = p.doc;
            if (!p.env.empty()) pj["env"] = p.env;
            pj["claude_login"] = p.claude_login;
            pj["auth"] = p.has_oauth() ? "oauth" : (!p.api_key.empty() ? "api" : "");
            size_t free = 0, listed = 0;
            for (const auto& mi : p.models) {
                if (!e.config().listed(mi)) continue;
                listed++;
                if (mi.free) free++;
            }
            pj["model_count"] = (double)listed;
            pj["free_count"] = (double)free;
            bool usable = p.supported() && ((p.has_key() && p.needs_key) || p.keyless || !p.needs_key);
            if (p.supported() && p.has_key() && p.needs_key) connected.push_back(p.id);
            if (all_models || !only.empty() || usable) {
                Json models = Json::object();
                for (const auto& mi : p.models)
                    if (e.config().listed(mi)) models[mi.id] = model_json(p, mi);
                pj["models"] = models;
            }
            all.push_back(pj);
        }
        if (!only.empty()) {
            if (all.empty()) error(fd, 404, "unknown provider " + only);
            else json(fd, all[0]);
            return;
        }
        Json j = Json::object();
        j["providers"] = all;
        j["connected"] = connected;
        j["default"] = e.config().effective_model();
        if (e.config().catalog) {
            j["catalog"]["updated"] = (double)e.config().catalog->updated_ms;
            j["catalog"]["zen_updated"] = (double)e.config().catalog->zen_ms;
        }
        j["catalog"]["refreshing"] = e.catalog_refreshing();
        json(fd, j);
        return;
    }
    if (parts.size() == 2 && parts[0] == "auth" && (m == "PUT" || m == "POST")) {
        std::string key = body["key"].str(body["api_key"].str());
        std::string err;
        if (key.empty() || !e.config().set_api_key(parts[1], key, &err)) { error(fd, 400, err.empty() ? "key is required" : err); return; }
        json(fd, Json(true));
        return;
    }
    if (parts.size() == 2 && parts[0] == "auth" && m == "DELETE") {
        json(fd, Json(e.config().remove_api_key(parts[1])));
        return;
    }
    // Claude.ai login (OAuth): start returns the authorization URL, complete
    // exchanges the code the user pastes and stores the credential.
    if (parts.size() == 3 && parts[0] == "auth" && parts[2] == "claude" && m == "POST") {
        if (!e.config().provider(parts[1]) || !e.config().provider(parts[1])->claude_login) {
            error(fd, 400, "this provider does not offer a claude.ai login");
            return;
        }
        claude::LoginStart start;
        {
            std::lock_guard<std::mutex> g(login_mu_);
            auto it = pending_login_.find(parts[1]);
            // Reuse a login still in flight: a fresh start would invalidate
            // the code the user is about to paste from the open browser tab.
            if (it != pending_login_.end() && it->second.second > now_ms() - 15 * 60 * 1000) {
                start = it->second.first;
            } else {
                start = claude::begin_login();
                pending_login_[parts[1]] = {start, now_ms()};
            }
        }
        Json j = Json::object();
        j["url"] = start.url;
        j["state"] = start.state;
        json(fd, j);
        return;
    }
    if (parts.size() == 4 && parts[0] == "auth" && parts[2] == "claude" && parts[3] == "complete" && m == "POST") {
        claude::LoginStart start;
        {
            std::lock_guard<std::mutex> g(login_mu_);
            auto it = pending_login_.find(parts[1]);
            if (it == pending_login_.end()) { error(fd, 400, "no login in progress — start one first"); return; }
            start = it->second.first;
            pending_login_.erase(it);
        }
        claude::Tokens t;
        std::string err;
        if (!claude::complete_login(start, body["code"].str(), t, &err)) { error(fd, 400, err); return; }
        if (!e.config().set_oauth(parts[1], t.access, t.refresh, t.expires_at, &err)) { error(fd, 500, err); return; }
        Json j = Json::object();
        j["ok"] = true;
        j["expires"] = (double)t.expires_at;
        json(fd, j);
        return;
    }
    if (m == "GET" && req.path == "/agent") {
        Json arr = Json::array();
        for (const auto& a : e.agents().all()) {
            if (a.hidden || a.disabled) continue;
            Json j = Json::object();
            j["name"] = a.name;
            j["description"] = a.description;
            j["mode"] = a.mode;
            j["color"] = a.color;
            j["model"] = a.model;
            arr.push_back(j);
        }
        json(fd, arr);
        return;
    }
    if (m == "GET" && req.path == "/stats") {   // the days' answers from ?from= on, for /stats
        SessionStore::Stats s = e.stats(atoll(apiv2::parse_query(req.query).get("from").c_str()));
        Json days = Json::object();
        for (const auto& d : s.days) days[std::to_string(d.first)] = d.second;
        json(fd, Json::object().set("days", days).set("tokens", s.tokens).set("cost", s.cost).set("sessions", s.sessions)
                     .set("active_days", s.active_days).set("streak", s.streak));
        return;
    }
    if (m == "POST" && req.path == "/reload") {
        e.reload();
        json(fd, Json(true));
        return;
    }
    if (m == "GET" && req.path == "/skill") {
        Json arr = Json::array();
        for (const auto& sk : e.skills()) {
            Json j = Json::object();
            j["name"] = sk.name;
            j["description"] = sk.description;
            j["location"] = sk.path;
            arr.push_back(j);
        }
        json(fd, arr);
        return;
    }
    if (m == "GET" && req.path == "/command") {
        Json arr = Json::array();
        for (const auto& c : e.commands()) {
            Json j = Json::object();
            j["name"] = c.name;
            j["description"] = c.description;
            j["agent"] = c.agent;
            arr.push_back(j);
        }
        json(fd, arr);
        return;
    }

    // ── Permissions / questions ──
    if (m == "GET" && req.path == "/permission") {
        // ?brief=1 leaves out the metadata (an edit's whole diff), for the
        // in-game overlay.
        bool brief = req.param("brief") == "1";
        Json arr = Json::array();
        for (const auto& p : e.pending_permissions()) {
            Json j = p.to_json();
            if (brief) j.erase("metadata");
            arr.push_back(j);
        }
        json(fd, arr);
        return;
    }
    if (m == "POST" && parts.size() == 3 && parts[0] == "permission" && parts[2] == "reply") {
        bool ok = e.reply_permission(parts[1], body["reply"].str(body["response"].str("once")), body["message"].str());
        if (!ok) { error(fd, 404, "no such permission request"); return; }
        json(fd, Json(true));
        return;
    }
    if (m == "POST" && parts.size() == 4 && parts[0] == "session" && parts[2] == "permissions") {
        bool ok = e.reply_permission(parts[3], body["response"].str(body["reply"].str("once")), body["message"].str());
        if (!ok) { error(fd, 404, "no such permission request"); return; }
        json(fd, Json(true));
        return;
    }
    if (m == "GET" && req.path == "/question") {
        Json arr = Json::array();
        for (const auto& q : e.pending_questions()) arr.push_back(q.to_json());
        json(fd, arr);
        return;
    }
    if (m == "POST" && parts.size() == 3 && parts[0] == "question") {
        bool ok = parts[2] == "reject" ? e.reject_question(parts[1]) : e.reply_question(parts[1], body["answers"]);
        if (!ok) { error(fd, 404, "no such question"); return; }
        json(fd, Json(true));
        return;
    }

    // ── Automations (OpenCode's Automations page) ──
    if (!parts.empty() && parts[0] == "automation") {
        Automations& au = e.automations();
        if (parts.size() == 1 && m == "GET") {
            Json arr = Json::array();
            for (const auto& a : au.list()) {
                Json j = a.to_json();
                j["describe"] = a.schedule.describe();
                arr.push_back(j);
            }
            json(fd, arr);
            return;
        }
        std::string err;
        Automation a;
        auto reply = [&](const Automation& x) { Json j = x.to_json(); j["describe"] = x.schedule.describe(); json(fd, j); };
        if (parts.size() == 1 && m == "POST") {
            if (!au.create(body, a, &err, now_ms())) { error(fd, 400, err); return; }
            reply(a);
            return;
        }
        if (parts.size() == 2 && m == "GET") {
            if (!au.get(parts[1], a)) { error(fd, 404, "no such automation"); return; }
            reply(a);
            return;
        }
        if (parts.size() == 2 && (m == "PATCH" || m == "PUT")) {
            if (!au.update(parts[1], body, a, &err, now_ms())) { error(fd, au.get(parts[1], a) ? 400 : 404, err); return; }
            reply(a);
            return;
        }
        if (parts.size() == 2 && m == "DELETE") {
            if (!au.remove(parts[1])) { error(fd, 404, "no such automation"); return; }
            json(fd, Json(true));
            return;
        }
        if (parts.size() == 3 && parts[2] == "run" && m == "POST") {
            std::string sid;
            if (!au.run_now(parts[1], &sid, &err, now_ms())) { error(fd, au.get(parts[1], a) ? 409 : 404, err); return; }
            json(fd, Json::object().set("sessionID", sid));
            return;
        }
        error(fd, 404, "no route for " + m + " " + req.path);
        return;
    }

    // ── Files ──
    if (parts.size() >= 1 && parts[0] == "file") {
        std::string path = vfs::normalize("/", req.param("path"));
        // The SD card's root and the folder the app keeps its data in stay where they are.
        auto holds_app = [&](const std::string& p) {
            const std::string& dd = e.data_dir();
            return p == "/" || p == dd || dd.compare(0, p.size() + 1, p + "/") == 0;
        };
        if (m == "GET" && parts.size() == 1) {
            std::string data;
            vfs::Stat st = vfs::stat(path);
            if (!st.exists || st.is_dir) { error(fd, 404, "not found"); return; }
            if (st.size > 32u * 1024 * 1024 || !vfs::read_file(path, data)) { error(fd, 413, "too large"); return; }
            // A read-only place (a game's romfs, PRODINFOF...) says so, with the reason.
            std::string why, extra;
            if (!vfs::writable(path, &why)) {
                for (char& c : why)
                    if (c == '\r' || c == '\n' || (unsigned char)c >= 0x80) c = ' ';
                extra = "X-Read-Only: " + why + "\r\n";
            }
            std::string type = image_type(data);
            respond(fd, 200, data, !type.empty() ? type : vfs::looks_binary(data) ? "application/octet-stream" : "text/plain; charset=utf-8", extra);
            return;
        }
        if (m == "GET" && parts.size() == 2 && parts[1] == "list") {
            std::vector<vfs::Entry> entries;
            std::string err;
            if (!vfs::list_dir(path, entries, &err)) { error(fd, 404, err); return; }
            // What the work tree's .gitignore leaves out, as OpenCode's list says.
            std::vector<std::string> paths;
            for (const auto& en : entries) paths.push_back(vfs::join(path, en.name));
            std::vector<bool> ign = nxsh::git::ignored_paths(paths);
            Json arr = Json::array();
            for (size_t i = 0; i < entries.size(); i++) {
                const auto& en = entries[i];
                Json j = Json::object();
                j["name"] = en.name;
                j["path"] = paths[i];
                j["type"] = en.is_dir ? "directory" : "file";
                j["size"] = (double)en.size;
                j["mtime"] = (double)en.mtime;
                j["ignored"] = (bool)ign[i];
                arr.push_back(j);
            }
            json(fd, arr);
            return;
        }
        if (m == "GET" && parts.size() == 2 && parts[1] == "status") {
            // The files of the folder's git work tree that differ from the
            // last commit, as OpenCode's /file/status: empty outside one.
            std::vector<nxsh::git::WorkFile> files;
            Json arr = Json::array();
            if (nxsh::git::work_status(path, files))
                for (const auto& f : files) {
                    Json j = Json::object();
                    j["path"] = f.path;
                    j["added"] = (double)f.added;
                    j["removed"] = (double)f.removed;
                    j["status"] = f.status == 'A' ? "added" : f.status == 'D' ? "deleted" : "modified";
                    arr.push_back(j);
                }
            json(fd, arr);
            return;
        }
        if ((m == "PUT" || m == "POST") && parts.size() == 1) {
            // Saved from the WebUI's editor or uploaded. System data keeps a copy.
            std::string err, backup;
            if (path == "/" || vfs::is_dir(path)) { error(fd, 409, path + " is a folder"); return; }
            if (is_system_path(path) && vfs::is_file(path)) backup = e.backup_file(path);
            if (!vfs::mkdirs(vfs::dirname(path), &err) || !vfs::write_file_atomic(path, req.body, &err)) { error(fd, 500, err); return; }
            e.emit("file.edited", Json::object().set("file", path));
            Json r = Json::object().set("path", path).set("size", (double)req.body.size());
            if (!backup.empty()) r["backup"] = backup;
            json(fd, r);
            return;
        }
        if (m == "DELETE" && parts.size() == 1) {
            vfs::Stat st = vfs::stat(path);
            if (!st.exists) { error(fd, 404, "not found"); return; }
            if (holds_app(path)) { error(fd, 400, "won't delete " + path); return; }
            std::string err;
            if (!st.is_dir && is_system_path(path)) e.backup_file(path);
            bool ok = st.is_dir ? vfs::remove_tree(path, &err) : vfs::remove_file(path, &err);
            if (!ok) { error(fd, 500, err); return; }
            e.emit("file.edited", Json::object().set("file", path));
            json(fd, Json::object().set("path", path));
            return;
        }
        if (m == "POST" && parts.size() == 2 && parts[1] == "mkdir") {
            std::string err;
            if (vfs::exists(path)) { error(fd, 409, path + " already exists"); return; }
            if (!vfs::mkdirs(path, &err)) { error(fd, 500, err); return; }
            json(fd, Json::object().set("path", path));
            return;
        }
        if (m == "POST" && parts.size() == 2 && parts[1] == "move") {
            Json body = Json::parse_or(req.body, Json::object());
            std::string from = vfs::normalize("/", body["from"].str()), to = vfs::normalize("/", body["to"].str());
            std::string err;
            if (!vfs::exists(from)) { error(fd, 404, "not found: " + from); return; }
            if (holds_app(from)) { error(fd, 400, "won't move " + from); return; }
            if (to == from || to.compare(0, from.size() + 1, from + "/") == 0) { error(fd, 400, "can't move a folder into itself"); return; }
            if (vfs::exists(to)) { error(fd, 409, to + " already exists"); return; }
            if (!vfs::rename(from, to, &err)) { error(fd, 500, err); return; }
            e.emit("file.edited", Json::object().set("file", to));
            json(fd, Json::object().set("path", to));
            return;
        }
    }
    // ── Folders: where new sessions start, recent and pinned ones ──
    if (m == "GET" && req.path == "/folder") {
        Json j = Json::object();
        j["workspace"] = e.workspace();
        Json rec = Json::array();
        for (const auto& f : e.config().recent_folders) rec.push_back(f);
        j["recent"] = rec;
        Json pins = Json::array();
        for (const char* p : {"/", "/atmosphere", "/switch", "/config", "/bootloader"})
            if (vfs::is_dir(p)) pins.push_back(p);
        pins.push_back(e.data_dir());
        j["pinned"] = pins;
        // Beyond the SD card (on the console): the NAND, saves and games.
        Json places = Json::array();
        for (const auto& p : console_places())
            places.push_back(Json::object().set("path", p.path).set("name", p.name).set("what", p.what));
        j["places"] = places;
        if (!places.empty()) {
            j["storage"] = platform::storage_kind();
            j["warning"] = places_warning();
        }
        json(fd, j);
        return;
    }
    if (m == "POST" && req.path == "/folder") {
        Json body = Json::parse_or(req.body, Json::object());
        std::string err;
        if (!e.open_folder(body["path"].str(), body["sessionID"].str(), &err)) { error(fd, 400, err); return; }
        json(fd, Json::object().set("workspace", e.workspace()));
        return;
    }
    if (m == "GET" && req.path == "/find/file") {
        std::string q = to_lower(req.param("query"));
        Json arr = Json::array();
        vfs::WalkOptions wo;
        wo.max_depth = 8;
        wo.skip_dirs = {"Nintendo", "emuMMC", ".git"};
        bool files_only = req.param("type") == "file";
        vfs::walk(req.param("path").empty() ? "/" : vfs::normalize("/", req.param("path")), wo, [&](const std::string& vp, const vfs::Entry& en) {
            if (files_only && en.is_dir) return true;
            if (q.empty() || to_lower(vp).find(q) != std::string::npos) arr.push_back(vp);
            return arr.size() < 50;
        });
        json(fd, arr);
        return;
    }

    // ── Sessions ──
    // A picture a tool returned in a conversation (the chat shows them):
    // /blob/<session>/<name>.b64, as the image file it was. Its name is its
    // hash, so it never changes.
    if (m == "GET" && parts.size() == 3 && parts[0] == "blob") {
        std::string bytes;
        if (!e.picture(parts[1] + "/" + parts[2], bytes)) { error(fd, 404, "no such picture"); return; }
        std::string type = image_type(bytes);
        respond(fd, 200, bytes, type.empty() ? "application/octet-stream" : type, "Cache-Control: private, max-age=31536000, immutable\r\n");
        return;
    }
    if (parts.empty() || parts[0] != "session") { error(fd, 404, "no route for " + m + " " + req.path); return; }
    if (parts.size() == 1) {
        if (m == "GET") {
            Json arr = Json::array();
            long limit = atol(req.param("limit").c_str());
            const bool put_away = req.param("archived") != "false";
            for (const auto& s : e.list_sessions(req.param("children") == "true")) {
                if (limit > 0 && (long)arr.size() >= limit) break;
                if (s.archived && !put_away) continue;
                Json j = Json::object();
                j["id"] = s.id;
                j["title"] = s.title;
                j["parentID"] = s.parent_id;
                j["agent"] = s.agent;
                j["model"] = s.model;
                j["time"] = Json::object().set("created", (double)s.created).set("updated", (double)s.updated);
                if (s.archived) j["time"]["archived"] = (double)s.archived;
                j["messages"] = (double)s.message_count;
                j["cost"] = s.cost;
                j["busy"] = e.busy(s.id);
                j["activity"] = e.activity(s.id);
                arr.push_back(j);
            }
            json(fd, arr);
            return;
        }
        if (m == "POST") {
            std::string id = e.create_session(body["parentID"].str(), body["title"].str(), body["agent"].str());
            json(fd, session_json(e, id, false));
            return;
        }
    }
    std::string sid = parts.size() > 1 ? parts[1] : "";
    if (!e.has_session(sid)) {
        // There, but it didn't open (the chat agent's memory): say why.
        std::string why = e.load_error(sid);
        if (why.empty()) error(fd, 404, "no such session");
        else error(fd, 503, why);
        return;
    }
    std::string action = parts.size() > 2 ? parts[2] : "";
    if (action.empty()) {
        if (m == "GET") { json(fd, session_json(e, sid, false)); return; }
        if (m == "DELETE") { json(fd, Json(e.delete_session(sid))); return; }
        if (m == "PATCH") {
            if (body["title"].is_string()) e.rename_session(sid, body["title"].str());
            if (body["archived"].is_bool()) e.archive_session(sid, body["archived"].boolean());
            if (body["agent"].is_string()) e.set_session_agent(sid, body["agent"].str());
            std::string mr = model_ref(body["model"]);
            if (!mr.empty() && !e.set_session_model(sid, mr)) { error(fd, 400, "unknown model " + mr); return; }
            if (body["cwd"].is_string() && !e.set_session_cwd(sid, body["cwd"].str())) { error(fd, 400, "no such folder"); return; }
            json(fd, session_json(e, sid, false));
            return;
        }
    }
    if (action == "message" && m == "GET") { json(fd, messages_json(e, sid)); return; }
    if (action == "brief" && m == "GET") {
        long lim = atol(req.param("limit").c_str());
        json(fd, brief_json(e, sid, lim > 0 && lim <= 100 ? (size_t)lim : 12));
        return;
    }
    if ((action == "message" || action == "prompt") && m == "POST") {
        PromptInput in = prompt_from(sid, body);
        if (trim(in.text).empty() && in.files.empty()) { error(fd, 400, "empty prompt"); return; }
        std::string out, err;
        if (!e.prompt_sync(in, &out, &err)) { error(fd, 500, err); return; }
        Json msgs = messages_json(e, sid);
        json(fd, msgs.size() ? msgs[msgs.size() - 1] : Json::object());
        return;
    }
    if (action == "prompt_async" && m == "POST") {
        PromptInput in = prompt_from(sid, body);
        if (trim(in.text).empty() && in.files.empty()) { error(fd, 400, "empty prompt"); return; }
        std::string err;
        if (!e.prompt(in, &err)) { error(fd, 500, err); return; }
        respond(fd, 204, "");
        return;
    }
    if (m == "POST" && action == "abort") { e.abort(sid); json(fd, Json(true)); return; }
    // The prompts waiting behind the running turn (OpenCode's queued prompts).
    if (action == "queue") {
        std::string qid = parts.size() > 3 ? parts[3] : "";
        std::string op = parts.size() > 4 ? parts[4] : "";
        auto list = [&] {
            Json items = Json::array();
            for (const auto& q : e.queued(sid)) {
                Json it = Json::object();
                it["id"] = q.queue_id;
                it["text"] = q.text;
                it["files"] = (int64_t)q.files.size();
                it["steer"] = q.steer;
                it["parked"] = q.parked;
                items.push_back(it);
            }
            return items;
        };
        if (m == "GET" && qid.empty()) { json(fd, list()); return; }
        if (m == "POST" && qid == "order") {
            std::vector<std::string> ids;
            const Json& a = body["ids"];
            for (size_t i = 0; i < a.size(); i++) ids.push_back(a[i].str());
            e.queue_order(sid, ids);
            json(fd, list());
            return;
        }
        if (m == "POST" && !qid.empty() && (op == "steer" || op == "send")) {
            if (!e.queue_send(sid, qid)) { error(fd, 404, "that prompt already ran"); return; }
            json(fd, list());
            return;
        }
        if (m == "DELETE" && !qid.empty()) {
            PromptInput q;
            if (!e.queue_remove(sid, qid, &q)) { error(fd, 404, "that prompt already ran"); return; }
            Json files = Json::array();
            for (const auto& f : q.files) {
                Json j = Json::object();
                j["type"] = "file";
                j["mime"] = f.mime;
                j["filename"] = f.path;
                j["url"] = "data:" + f.mime + ";base64," + f.data;
                files.push_back(j);
            }
            json(fd, Json::object().set("text", q.text).set("files", files));
            return;
        }
    }
    if (m == "POST" && action == "shell") {
        std::string err;
        if (!e.run_shell(sid, body["command"].str(), &err)) { error(fd, 409, err); return; }
        json(fd, Json(true));
        return;
    }
    if (m == "POST" && action == "command") {
        std::string name = body["command"].str();
        if (starts_with(name, "/")) name = name.substr(1);
        std::string err;
        if (!e.run_command(sid, name, body["arguments"].str(), &err)) { error(fd, 400, err); return; }
        json(fd, Json(true));
        return;
    }
    if (m == "POST" && (action == "revert" || action == "undo")) {
        std::string err, text;
        if (!e.undo(sid, &err, &text)) { error(fd, 409, err); return; }
        json(fd, Json::object().set("prompt", text).set("warning", err));
        return;
    }
    if (m == "POST" && (action == "unrevert" || action == "redo")) {
        std::string err;
        if (!e.redo(sid, &err)) { error(fd, 409, err); return; }
        json(fd, Json(true));
        return;
    }
    if (m == "POST" && (action == "summarize" || action == "compact")) {
        std::string err;
        if (!e.compact(sid, &err)) { error(fd, 409, err); return; }
        json(fd, Json(true));
        return;
    }
    if (m == "POST" && action == "aside") {   // /btw
        std::string text, err;
        if (!e.aside(sid, body["prompt"].str(), text, &err)) { error(fd, 502, err.empty() ? "The model gave no answer" : err); return; }
        json(fd, Json::object().set("text", text));
        return;
    }
    if (m == "POST" && action == "fork") {
        std::string before = body["before"].str();
        std::string nid = before.empty() ? e.fork_session(sid, body["messageID"].str()) : e.fork_before(sid, before);
        if (nid.empty()) { error(fd, 409, "This chat couldn't be copied: is it working, or the SD card full?"); return; }
        json(fd, session_json(e, nid, false));
        return;
    }
    if (m == "GET" && action == "todo") {
        Json arr = Json::array();
        for (const auto& t : e.todos(sid)) arr.push_back(t.to_json());
        json(fd, arr);
        return;
    }
    if (m == "POST" && action == "restore") {
        // One file back as it was before this session changed it.
        Json body = Json::parse_or(req.body, Json::object());
        std::string err;
        if (!e.revert_file(sid, vfs::normalize("/", body["file"].str()), &err)) { error(fd, 400, err); return; }
        json(fd, Json(true));
        return;
    }
    if (m == "GET" && action == "diff") {
        // Like OpenCode's /session/:id/diff: one entry per changed file.
        bool patches = req.param("patch") != "false";
        size_t budget = 2u << 20;
        Json arr = Json::array();
        for (auto& d : e.session_diff(sid, patches)) {
            Json j = Json::object();
            j["file"] = d.path;
            j["status"] = d.status;
            j["additions"] = (double)d.added;
            j["deletions"] = (double)d.removed;
            if (d.binary) j["binary"] = true;
            if (patches && !d.patch.empty()) {
                if (d.patch.size() > 256u * 1024 || d.patch.size() > budget) j["truncated"] = true;
                else { budget -= d.patch.size(); j["patch"] = d.patch; }
            }
            arr.push_back(j);
        }
        json(fd, arr);
        return;
    }
    if (m == "GET" && action == "children") {
        Json arr = Json::array();
        for (const auto& c : e.children(sid)) arr.push_back(session_json(e, c, false));
        json(fd, arr);
        return;
    }
    if (m == "GET" && action == "export") {
        respond(fd, 200, e.export_markdown(sid), "text/markdown; charset=utf-8");
        return;
    }
    error(fd, 404, "no route for " + m + " " + req.path);
}

}  // namespace oc
