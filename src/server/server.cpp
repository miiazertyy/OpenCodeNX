// server.cpp — see server.hpp.
#include "server.hpp"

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
#include <thread>

#include "../core/engine.hpp"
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
        case 400: return "Bad Request";
        case 401: return "Unauthorized";
        case 404: return "Not Found";
        case 409: return "Conflict";
        case 413: return "Payload Too Large";
        case 500: return "Internal Server Error";
        default: return "OK";
    }
}

void respond(int fd, int code, const std::string& body, const std::string& type = "application/json", const std::string& extra = "") {
    std::string h = "HTTP/1.1 " + std::to_string(code) + " " + status_text(code) + "\r\n";
    h += "Content-Type: " + type + "\r\n";
    h += "Content-Length: " + std::to_string(body.size()) + "\r\n";
    h += "Access-Control-Allow-Origin: *\r\nAccess-Control-Allow-Headers: *\r\nAccess-Control-Allow-Methods: GET, POST, PUT, PATCH, DELETE, OPTIONS\r\n";
    h += "Cache-Control: no-store\r\nConnection: close\r\n" + extra + "\r\n";
    send_str(fd, h);
    if (!body.empty()) send_str(fd, body);
}

void json(int fd, const Json& j, int code = 200) { respond(fd, code, j.dump()); }
void error(int fd, int code, const std::string& msg) { json(fd, Json::object().set("error", msg), code); }

bool read_request(int fd, Request& req) {
    std::string buf;
    char tmp[8192];
    size_t header_end = std::string::npos;
    while (header_end == std::string::npos) {
        struct pollfd p{fd, POLLIN, 0};
        if (poll(&p, 1, 15000) <= 0) return false;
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
        struct pollfd p{fd, POLLIN, 0};
        if (poll(&p, 1, 30000) <= 0) return false;
        ssize_t n = recv(fd, tmp, sizeof tmp, 0);
        if (n <= 0) return false;
        req.body.append(tmp, (size_t)n);
    }
    if (req.body.size() > len) req.body.resize(len);
    return true;
}

Json session_json(Engine& e, const std::string& id, bool messages) {
    Json j;
    e.with_session(id, [&](const SessionInfo& s) {
        j = s.to_json(messages);
        j["busy"] = false;
    });
    if (!j.is_null()) j["busy"] = e.busy(id);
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

Server::~Server() { stop(); }

std::string Server::url() const { return "http://" + platform::local_ip() + ":" + std::to_string(port_) + "/"; }

bool Server::start(int port, const std::string& password, std::string* err) {
    if (running_) return true;
    password_ = password;
    listen_fd_ = socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd_ < 0) { if (err) *err = "socket() failed"; return false; }
    int one = 1;
    setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons((uint16_t)port);
    if (bind(listen_fd_, (struct sockaddr*)&addr, sizeof addr) < 0 || listen(listen_fd_, 16) < 0) {
        if (err) *err = "port " + std::to_string(port) + " is not available";
        close(listen_fd_);
        listen_fd_ = -1;
        return false;
    }
    port_ = port;
    running_ = true;
    platform::spawn_thread([this] { accept_loop(); }, 128 * 1024);
    return true;
}

void Server::stop() {
    if (!running_) return;
    running_ = false;
    if (listen_fd_ >= 0) {
        shutdown(listen_fd_, SHUT_RDWR);
        close(listen_fd_);
        listen_fd_ = -1;
    }
    for (int i = 0; i < 50 && connections_.load() > 0; i++) std::this_thread::sleep_for(std::chrono::milliseconds(20));
}

void Server::accept_loop() {
    while (running_) {
        struct pollfd p{listen_fd_, POLLIN, 0};
        int pr = poll(&p, 1, 500);
        if (pr <= 0) continue;
        int fd = accept(listen_fd_, nullptr, nullptr);
        if (fd < 0) continue;
        if (connections_.load() >= 12) {
            respond(fd, 500, "{\"error\":\"too many connections\"}");
            close(fd);
            continue;
        }
        connections_++;
        platform::spawn_thread([this, fd] {
            handle(fd);
            close(fd);
            connections_--;
        }, 256 * 1024);
    }
}

void Server::handle(int fd) {
    Request req;
    if (!read_request(fd, req)) return;
    if (req.method == "OPTIONS") { respond(fd, 204, ""); return; }
    if (!password_.empty()) {
        std::string auth = req.header("Authorization");
        bool ok = false;
        if (starts_with(auth, "Basic ")) {
            std::string dec = base64_decode(auth.substr(6));
            ok = dec.substr(dec.find(':') + 1) == password_;
        } else if (starts_with(auth, "Bearer ")) ok = auth.substr(7) == password_;
        if (!ok && req.param("password") == password_) ok = true;
        if (!ok) {
            respond(fd, 401, "{\"error\":\"password required\"}", "application/json", "WWW-Authenticate: Basic realm=\"OpenCodeNX\"\r\n");
            return;
        }
    }
    Engine& e = engine_;
    const std::string& m = req.method;
    auto parts = split(req.path, '/', false);
    const Json body = req.body.empty() ? Json::object() : Json::parse_or(req.body, Json::object());

    // ── WebUI ──
    if (m == "GET" && (req.path == "/" || req.path == "/index.html")) {
        std::string data((const char*)webui::data(), webui::size());
        respond(fd, 200, data, "text/html; charset=utf-8", webui::gzipped() ? "Content-Encoding: gzip\r\n" : "");
        return;
    }

    // ── Events (SSE) ──
    if (m == "GET" && (req.path == "/event" || req.path == "/global/event")) {
        std::mutex qm;
        std::condition_variable qcv;
        std::deque<std::string> q;
        bool overflow = false;
        int sub = e.subscribe([&](const Event& ev) {
            std::lock_guard<std::mutex> g(qm);
            if (q.size() > 5000) { overflow = true; return; }
            q.push_back(ev.to_json().dump());
            qcv.notify_one();
        });
        std::string h = "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nCache-Control: no-cache\r\nConnection: keep-alive\r\n"
                        "Access-Control-Allow-Origin: *\r\nX-Accel-Buffering: no\r\n\r\n";
        bool ok = send_str(fd, h) && send_str(fd, "data: {\"type\":\"server.connected\",\"properties\":{}}\n\n");
        auto last_beat = std::chrono::steady_clock::now();
        while (ok && running_) {
            std::deque<std::string> batch;
            {
                std::unique_lock<std::mutex> lk(qm);
                qcv.wait_for(lk, std::chrono::milliseconds(500), [&] { return !q.empty(); });
                batch.swap(q);
                if (overflow) { ok = false; break; }
            }
            std::string out;
            for (const auto& s : batch) out += "data: " + s + "\n\n";
            if (!out.empty()) ok = send_str(fd, out);
            if (ok && std::chrono::steady_clock::now() - last_beat > std::chrono::seconds(10)) {
                ok = send_str(fd, ": ping\n\n");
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

    // ── App / config ──
    if (m == "GET" && (req.path == "/app" || req.path == "/global/health")) {
        Json j = Json::object();
        j["name"] = "OpenCodeNX";
        j["version"] = APP_VERSION;
        j["healthy"] = true;
        j["platform"] = platform::name();
        j["url"] = url();
        j["data_dir"] = e.data_dir();
        json(fd, j);
        return;
    }
    if (m == "GET" && req.path == "/config") {
        Json j = e.config().raw;
        if (j.is_object()) j.erase("provider");   // may hold keys
        j["model"] = e.config().effective_model();
        j["small_model"] = e.config().effective_small_model();
        j["default_agent"] = e.config().default_agent;
        j["theme"] = e.config().theme;
        j["auto_approve"] = e.config().auto_approve;
        j["expert_mode"] = e.config().expert_mode;
        j["show_thinking"] = e.config().show_thinking;
        j["show_details"] = e.config().show_details;
        Json rm = Json::array();
        for (const auto& r : e.config().recent_models) rm.push_back(r);
        j["recent_models"] = rm;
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
        std::string err;
        if (!c.save_state(&err)) { error(fd, 500, err); return; }
        Json j = Json::object();
        j["model"] = c.effective_model();
        j["theme"] = c.theme;
        j["auto_approve"] = c.auto_approve;
        j["expert_mode"] = c.expert_mode;
        j["show_thinking"] = c.show_thinking;
        j["show_details"] = c.show_details;
        json(fd, j);
        return;
    }
    if (m == "GET" && req.path == "/config/providers") {
        Json all = Json::array();
        for (const auto& p : e.config().providers) {
            Json pj = Json::object();
            pj["id"] = p.id;
            pj["name"] = p.name;
            pj["api"] = p.api;
            pj["connected"] = p.has_key();
            pj["needs_key"] = p.needs_key;
            pj["key_url"] = p.key_url;
            Json models = Json::object();
            for (const auto& mi : p.models) {
                Json mj = Json::object();
                mj["id"] = mi.id;
                mj["name"] = mi.name;
                mj["context"] = (double)mi.context;
                mj["reasoning"] = mi.reasoning;
                mj["images"] = mi.images;
                mj["tools"] = mi.tools;
                models[mi.id] = mj;
            }
            pj["models"] = models;
            all.push_back(pj);
        }
        Json j = Json::object();
        j["providers"] = all;
        j["default"] = e.config().effective_model();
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
        Json arr = Json::array();
        for (const auto& p : e.pending_permissions()) arr.push_back(p.to_json());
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

    // ── Files ──
    if (parts.size() >= 1 && parts[0] == "file") {
        std::string path = vfs::normalize("/", req.param("path"));
        if (m == "GET" && parts.size() == 1) {
            std::string data;
            vfs::Stat st = vfs::stat(path);
            if (!st.exists || st.is_dir) { error(fd, 404, "not found"); return; }
            if (st.size > 32u * 1024 * 1024 || !vfs::read_file(path, data)) { error(fd, 413, "too large"); return; }
            respond(fd, 200, data, vfs::looks_binary(data) ? "application/octet-stream" : "text/plain; charset=utf-8");
            return;
        }
        if (m == "GET" && parts.size() == 2 && parts[1] == "list") {
            std::vector<vfs::Entry> entries;
            std::string err;
            if (!vfs::list_dir(path, entries, &err)) { error(fd, 404, err); return; }
            Json arr = Json::array();
            for (const auto& en : entries) {
                Json j = Json::object();
                j["name"] = en.name;
                j["path"] = vfs::join(path, en.name);
                j["type"] = en.is_dir ? "directory" : "file";
                j["size"] = (double)en.size;
                j["mtime"] = (double)en.mtime;
                arr.push_back(j);
            }
            json(fd, arr);
            return;
        }
        if ((m == "PUT" || m == "POST") && parts.size() == 1) {
            std::string err;
            if (!vfs::write_file(path, req.body, false, &err)) { error(fd, 500, err); return; }
            json(fd, Json::object().set("path", path).set("size", (double)req.body.size()));
            return;
        }
    }
    if (m == "GET" && req.path == "/find/file") {
        std::string q = to_lower(req.param("query"));
        Json arr = Json::array();
        vfs::WalkOptions wo;
        wo.max_depth = 8;
        wo.skip_dirs = {"Nintendo", "emuMMC", ".git"};
        vfs::walk(req.param("path").empty() ? "/" : vfs::normalize("/", req.param("path")), wo, [&](const std::string& vp, const vfs::Entry&) {
            if (q.empty() || to_lower(vp).find(q) != std::string::npos) arr.push_back(vp);
            return arr.size() < 50;
        });
        json(fd, arr);
        return;
    }

    // ── Sessions ──
    if (parts.empty() || parts[0] != "session") { error(fd, 404, "no route for " + m + " " + req.path); return; }
    if (parts.size() == 1) {
        if (m == "GET") {
            Json arr = Json::array();
            for (const auto& s : e.list_sessions(req.param("children") == "true")) {
                Json j = Json::object();
                j["id"] = s.id;
                j["title"] = s.title;
                j["parentID"] = s.parent_id;
                j["agent"] = s.agent;
                j["model"] = s.model;
                j["time"] = Json::object().set("created", (double)s.created).set("updated", (double)s.updated);
                j["messages"] = (double)s.message_count;
                j["cost"] = s.cost;
                j["busy"] = e.busy(s.id);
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
    if (!e.has_session(sid)) { error(fd, 404, "no such session"); return; }
    std::string action = parts.size() > 2 ? parts[2] : "";
    if (action.empty()) {
        if (m == "GET") { json(fd, session_json(e, sid, false)); return; }
        if (m == "DELETE") { json(fd, Json(e.delete_session(sid))); return; }
        if (m == "PATCH") {
            if (body["title"].is_string()) e.rename_session(sid, body["title"].str());
            if (body["agent"].is_string()) e.set_session_agent(sid, body["agent"].str());
            std::string mr = model_ref(body["model"]);
            if (!mr.empty() && !e.set_session_model(sid, mr)) { error(fd, 400, "unknown model " + mr); return; }
            if (body["cwd"].is_string() && !e.set_session_cwd(sid, body["cwd"].str())) { error(fd, 400, "no such folder"); return; }
            json(fd, session_json(e, sid, false));
            return;
        }
    }
    if (action == "message" && m == "GET") { json(fd, messages_json(e, sid)); return; }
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
    if (m == "POST" && action == "fork") {
        std::string nid = e.fork_session(sid, body["messageID"].str());
        json(fd, session_json(e, nid, false));
        return;
    }
    if (m == "GET" && action == "todo") {
        Json arr = Json::array();
        for (const auto& t : e.todos(sid)) arr.push_back(t.to_json());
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
