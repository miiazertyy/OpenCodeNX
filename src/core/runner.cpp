// runner.cpp — the paired PC (runner.hpp): the pairing and frame crypto, and
// the console's side, which keeps the connections, runs commands on the PC
// and syncs folders with it. The PC's side is runner_client.cpp.
#include "runner.hpp"

#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <set>
#include <thread>

#include <mbedtls/chachapoly.h>
#include <mbedtls/ecp.h>
#include <mbedtls/hkdf.h>
#include <mbedtls/md.h>
#include <mbedtls/platform_util.h>

#include "../platform/platform.hpp"
#include "nxsh_tls.hpp"
#include "util.hpp"
#include "vfs.hpp"

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

namespace oc::runner {

namespace {

using Lock = std::lock_guard<std::mutex>;

int rng(void*, unsigned char* out, size_t n) { return nxsh::tls::ready() ? nxsh::tls::random(nullptr, out, n) : -1; }
const mbedtls_md_info_t* md256() { return mbedtls_md_info_from_type(MBEDTLS_MD_SHA256); }

// X25519 (RFC 7748) of priv with the peer's key, or with the base point.
std::string x25519(const std::string& priv, const std::string* peer) {
    if (priv.size() != 32 || (peer && peer->size() != 32)) return "";
    mbedtls_ecp_group grp;
    mbedtls_ecp_point P, R;
    mbedtls_mpi d;
    mbedtls_ecp_group_init(&grp);
    mbedtls_ecp_point_init(&P);
    mbedtls_ecp_point_init(&R);
    mbedtls_mpi_init(&d);
    std::string c = priv;
    c[0] &= (char)248;
    c[31] = (char)((c[31] & 127) | 64);
    int r = mbedtls_ecp_group_load(&grp, MBEDTLS_ECP_DP_CURVE25519);
    if (!r) r = mbedtls_mpi_read_binary_le(&d, (const unsigned char*)c.data(), 32);
    if (!r && peer) r = mbedtls_ecp_point_read_binary(&grp, &P, (const unsigned char*)peer->data(), 32);
    if (!r) r = mbedtls_ecp_mul(&grp, &R, &d, peer ? &P : &grp.G, rng, nullptr);
    unsigned char out[32];
    size_t olen = 0;
    if (!r) r = mbedtls_ecp_point_write_binary(&grp, &R, MBEDTLS_ECP_PF_UNCOMPRESSED, &olen, out, sizeof out);
    mbedtls_platform_zeroize(&c[0], c.size());
    mbedtls_mpi_free(&d);
    mbedtls_ecp_point_free(&R);
    mbedtls_ecp_point_free(&P);
    mbedtls_ecp_group_free(&grp);
    if (r || olen != 32) return "";
    std::string s((const char*)out, 32);
    if (s == std::string(32, '\0')) return "";   // a key of low order
    return s;
}

std::string clean_code(const std::string& s) {
    std::string out;
    for (char ch : s)
        if (isalnum((unsigned char)ch)) out += (char)toupper((unsigned char)ch);
    return out;
}

void put32(std::string& s, uint32_t v) {
    for (int i = 3; i >= 0; i--) s += (char)((v >> (8 * i)) & 255);
}
uint32_t get32(const char* p) {
    return ((uint32_t)(unsigned char)p[0] << 24) | ((uint32_t)(unsigned char)p[1] << 16) | ((uint32_t)(unsigned char)p[2] << 8) | (unsigned char)p[3];
}

const size_t kMaxFrame = 48u << 20;
const uint64_t kMaxFile = 32u << 20;   // bigger files stay where they are

}  // namespace

// ── Crypto ──

std::string x25519_private() {
    std::string k(32, '\0');
    platform::random_bytes(&k[0], 32);
    return k;
}
std::string x25519_public(const std::string& priv) { return x25519(priv, nullptr); }
std::string x25519_shared(const std::string& priv, const std::string& peer_pub) { return x25519(priv, &peer_pub); }

std::string hmac_sha256(const std::string& key, const std::string& data) {
    unsigned char out[32];
    mbedtls_md_hmac(md256(), (const unsigned char*)key.data(), key.size(), (const unsigned char*)data.data(), data.size(), out);
    return std::string((const char*)out, 32);
}

std::string hkdf_sha256(const std::string& ikm, const std::string& salt, const std::string& info) {
    unsigned char out[32];
    mbedtls_hkdf(md256(), (const unsigned char*)salt.data(), salt.size(), (const unsigned char*)ikm.data(), ikm.size(),
                 (const unsigned char*)info.data(), info.size(), out, sizeof out);
    return std::string((const char*)out, 32);
}

bool same(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) return false;
    unsigned char d = 0;
    for (size_t i = 0; i < a.size(); i++) d |= (unsigned char)(a[i] ^ b[i]);
    return d == 0;
}

std::string pair_proof(const std::string& code, const std::string& pc_pub) {
    return hmac_sha256(clean_code(code), "OpenCodeNX runner pair 1" + pc_pub);
}
std::string pair_key(const std::string& shared, const std::string& code, const std::string& pc_pub, const std::string& console_pub) {
    return hkdf_sha256(shared, clean_code(code), "OpenCodeNX runner key 1" + pc_pub + console_pub);
}
std::string console_proof(const std::string& key, const std::string& pc_pub, const std::string& console_pub) {
    return hmac_sha256(key, "OpenCodeNX runner console 1" + pc_pub + console_pub);
}
std::string session_key(const std::string& key, const std::string& pc_nonce, const std::string& console_nonce) {
    return hkdf_sha256(key, pc_nonce + console_nonce, "OpenCodeNX runner session 1");
}

// ── Frames: be32 length, then sealed (be32 head length, head, data) and the tag ──

Conn::Conn(int fd, const std::string& key, bool console_side) : fd_(fd), key_(key), console_(console_side) {}

static bool seal(const std::string& key, uint32_t dir, uint64_t n, std::string& text, bool open) {
    unsigned char nonce[12];
    for (int i = 0; i < 4; i++) nonce[i] = (unsigned char)(dir >> (24 - 8 * i));
    for (int i = 0; i < 8; i++) nonce[4 + i] = (unsigned char)(n >> (56 - 8 * i));
    mbedtls_chachapoly_context c;
    mbedtls_chachapoly_init(&c);
    int r = mbedtls_chachapoly_setkey(&c, (const unsigned char*)key.data());
    if (!open) {
        size_t len = text.size();
        text.resize(len + 16);
        auto* p = (unsigned char*)&text[0];
        if (!r) r = mbedtls_chachapoly_encrypt_and_tag(&c, len, nonce, nullptr, 0, p, p, p + len);
    } else if (text.size() < 16) {
        r = -1;
    } else {
        size_t len = text.size() - 16;
        auto* p = (unsigned char*)&text[0];
        if (!r) r = mbedtls_chachapoly_auth_decrypt(&c, len, nonce, nullptr, 0, p + len, p, p);
        text.resize(len);
    }
    mbedtls_chachapoly_free(&c);
    return r == 0;
}

bool Conn::send(const Json& head, std::string_view data) {
    std::string h = head.dump(), text;
    text.reserve(4 + h.size() + data.size() + 16);
    put32(text, (uint32_t)h.size());
    text += h;
    text.append(data.data(), data.size());
    Lock lk(send_mu_);
    if (closed_ || !seal(key_, console_ ? 1 : 2, sent_++, text, false)) return false;
    std::string frame;
    put32(frame, (uint32_t)text.size());
    frame += text;
    const char* p = frame.data();
    size_t left = frame.size();
    while (left) {
        ssize_t n = ::send(fd_, p, left, MSG_NOSIGNAL);
        if (n <= 0) {
            if (n < 0 && (errno == EINTR || errno == EAGAIN)) {
                struct pollfd pf{fd_, POLLOUT, 0};
                poll(&pf, 1, 100);
                continue;
            }
            return false;
        }
        p += n;
        left -= (size_t)n;
    }
    return true;
}

int Conn::recv(Json& head, std::string& data, int timeout_ms) {
    int64_t end = now_ms() + timeout_ms;
    for (;;) {
        if (closed_) return -1;
        if (buf_.size() >= 4) {
            uint32_t len = get32(buf_.data());
            if (len > kMaxFrame || len < 20) return -1;
            if (buf_.size() >= 4 + (size_t)len) {
                std::string text = buf_.substr(4, len);
                buf_.erase(0, 4 + (size_t)len);
                if (!seal(key_, console_ ? 2 : 1, got_++, text, true) || text.size() < 4) return -1;
                uint32_t hl = get32(text.data());
                if (hl > text.size() - 4) return -1;
                head = Json::parse_or(std::string_view(text).substr(4, hl), Json());
                if (!head.is_object()) return -1;
                data = text.substr(4 + hl);
                return 1;
            }
        }
        int64_t left = end - now_ms();
        if (left <= 0) return 0;
        struct pollfd pf{fd_, POLLIN, 0};
        int pr = poll(&pf, 1, (int)std::min<int64_t>(left, 250));
        if (pr < 0 && errno != EINTR) return -1;
        if (pr <= 0) continue;
        char tmp[65536];
        ssize_t n = ::recv(fd_, tmp, sizeof tmp, 0);
        if (n == 0 || (n < 0 && errno != EINTR && errno != EAGAIN)) return -1;
        if (n > 0) buf_.append(tmp, (size_t)n);
    }
}

void Conn::close() {
    closed_ = true;
    ::shutdown(fd_, SHUT_RDWR);
}

// ── Folders ──

std::string remote_dir(const std::string& vdir) {
    std::string d = vdir;
    while (!d.empty() && d[0] == '/') d.erase(0, 1);
    while (!d.empty() && d.back() == '/') d.pop_back();
    return d;
}

std::vector<std::string> ignore_patterns(const std::string& text) {
    std::vector<std::string> out = {"node_modules/", "__pycache__/", ".venv/", ".DS_Store"};
    for (auto& line : split(text, '\n', false)) {
        std::string l = trim(line);
        if (!l.empty() && l[0] != '#') out.push_back(l);
    }
    return out;
}

bool ignored(const std::string& rel, bool is_dir, const std::vector<std::string>& patterns) {
    std::vector<std::string> parts = split(rel, '/', false);
    std::string name = parts.empty() ? rel : parts.back();
    for (std::string p : patterns) {
        bool dir_only = !p.empty() && p.back() == '/';
        if (dir_only) p.pop_back();
        if (p.empty() || (dir_only && !is_dir)) continue;
        if (p.find('/') == std::string::npos) {
            if (wildcard_match(p, name)) return true;
        } else {
            if (p[0] == '/') p.erase(0, 1);
            if (wildcard_match(p, rel)) return true;
        }
    }
    return false;
}

std::string SyncResult::summary() const {
    std::vector<std::string> s;
    auto files = [](int n) { return std::to_string(n) + (n == 1 ? " file" : " files"); };
    if (sent) s.push_back(files(sent) + " to the PC");
    if (fetched) s.push_back(files(fetched) + " back");
    if (deleted_pc) s.push_back(files(deleted_pc) + " deleted on the PC");
    if (deleted_here) s.push_back(files(deleted_here) + " deleted here");
    return join(s, ", ");
}

// ── The console's side ──

namespace {

struct Waiter {
    std::deque<std::pair<Json, std::string>> q;
    bool closed = false;
};

struct Link {
    std::string id;
    std::unique_ptr<Conn> conn;
    Pc info;
    std::map<int64_t, std::shared_ptr<Waiter>> waiters;
};

}  // namespace

struct Hub::Impl {
    std::mutex mu;
    std::condition_variable cv;
    std::string data_dir, console_id;
    std::vector<Pc> paired;
    std::map<std::string, std::string> keys;
    bool loaded = false;
    std::vector<std::shared_ptr<Link>> links;
    int64_t next_rid = 1;
    std::mutex sync_mu;
    const void* owner = nullptr;
    std::function<void()> listener;

    std::string file() const { return data_dir + "/runners.json"; }

    void load() {   // with mu held
        if (loaded) return;
        loaded = true;
        std::string text;
        Json j = vfs::read_file(file(), text) ? Json::parse_or(text, Json::object()) : Json::object();
        console_id = j["console"].str();
        for (const auto& p : j["pcs"].elements()) {
            Pc pc;
            pc.id = p["id"].str();
            pc.name = p["name"].str();
            pc.created = p["created"].integer();
            pc.last_seen = p["last_seen"].integer();
            std::string key = base64_decode(p["key"].str());
            if (pc.id.empty() || key.size() != 32) continue;
            keys[pc.id] = key;
            paired.push_back(pc);
        }
        if (console_id.empty()) {
            console_id = platform::random_hex(8);
            save();
        }
    }

    void save() {   // with mu held
        Json arr = Json::array();
        for (const auto& p : paired) {
            Json j = Json::object();
            j["id"] = p.id;
            j["name"] = p.name;
            j["key"] = base64_encode(keys[p.id]);
            j["created"] = (double)p.created;
            j["last_seen"] = (double)p.last_seen;
            arr.push_back(j);
        }
        Json j = Json::object();
        j["console"] = console_id;
        j["pcs"] = arr;
        if (!data_dir.empty()) vfs::write_file_atomic(file(), j.dump(2) + "\n");
    }

    // Sends req to the PC connected last and hands each message answering it
    // to fn, until one says "done". Cancelling asks the PC to stop and waits a
    // little for its answer. False (and *err) with no PC, when it left, or
    // when nothing came within timeout_ms.
    bool request(Json req, std::string_view data, const std::function<void(const Json&, std::string&)>& fn,
                 int64_t timeout_ms, const Hub::Cancelled& cancelled, std::string* err) {
        std::shared_ptr<Link> link;
        auto w = std::make_shared<Waiter>();
        int64_t rid;
        {
            Lock lk(mu);
            if (links.empty()) {
                *err = "no PC is connected: run `opencodenx runner` on it";
                return false;
            }
            link = links.back();
            rid = next_rid++;
            link->waiters[rid] = w;
        }
        auto done = [&](bool ok) {
            Lock lk(mu);
            link->waiters.erase(rid);
            return ok;
        };
        req["rid"] = (double)rid;
        if (!link->conn->send(req, data)) {
            *err = "the PC left";
            return done(false);
        }
        int64_t end = now_ms() + timeout_ms;
        bool killed = false;
        for (;;) {
            std::deque<std::pair<Json, std::string>> got;
            bool closed;
            {
                std::unique_lock<std::mutex> lk(mu);
                cv.wait_for(lk, std::chrono::milliseconds(100), [&] { return !w->q.empty() || w->closed; });
                got.swap(w->q);
                closed = w->closed;
            }
            for (auto& m : got) {
                fn(m.first, m.second);
                if (m.first.has("done")) return done(true);
            }
            if (closed) {
                *err = "the PC left";
                return done(false);
            }
            if (cancelled && cancelled() && !killed) {
                killed = true;
                link->conn->send(Json::object().set("op", "kill").set("target", (double)rid));
                end = std::min(end, now_ms() + 10000);
            }
            if (now_ms() > end) {
                *err = killed ? "stopped" : "the PC didn't answer";
                return done(false);
            }
        }
    }

    // A call with one answer.
    bool call(const Json& req, std::string_view data, Json& reply, std::string* rdata, std::string* err, int64_t timeout_ms = 120000) {
        bool ok = request(req, data, [&](const Json& h, std::string& d) {
            reply = h;
            if (rdata) rdata->swap(d);
        }, timeout_ms, nullptr, err);
        if (ok && reply.has("error")) {
            *err = reply["error"].str();
            return false;
        }
        return ok;
    }
};

Hub& hub() {
    static Hub h;
    return h;
}

Hub::Impl* Hub::impl() {
    static std::mutex m;
    Lock lk(m);
    if (!impl_) impl_ = new Impl();
    return impl_;
}

void Hub::listen(const void* owner, std::function<void()> fn) {
    Impl* d = impl();
    Lock lk(d->mu);
    d->owner = owner;
    d->listener = std::move(fn);
}

void Hub::unlisten(const void* owner) {
    Impl* d = impl();
    Lock lk(d->mu);
    if (d->owner != owner) return;
    d->owner = nullptr;
    d->listener = nullptr;
}

void Hub::changed() {
    std::function<void()> fn;
    {
        Impl* d = impl();
        Lock lk(d->mu);
        fn = d->listener;
    }
    if (fn) fn();
}

void Hub::init(const std::string& data_dir) {
    Impl* d = impl();
    Lock lk(d->mu);
    if (d->data_dir == data_dir) return;
    d->data_dir = data_dir;
    d->loaded = false;
    d->paired.clear();
    d->keys.clear();
    d->load();
}

std::string Hub::console_id() {
    Impl* d = impl();
    Lock lk(d->mu);
    d->load();
    return d->console_id;
}

Json Hub::pair(const Json& body, const std::string& code, std::string* err) {
    std::string pc_pub = base64_decode(body["pub"].str()), proof = base64_decode(body["proof"].str());
    std::string name = utf8_truncate(trim(body["name"].str()), 64);
    if (name.empty()) name = "PC";
    if (pc_pub.size() != 32 || clean_code(code).size() != 8 || !same(proof, pair_proof(code, pc_pub))) {
        *err = "That code is not valid any more. Open Settings › Phone & PC on the console for a new one.";
        return Json();
    }
    std::string priv = x25519_private(), pub = x25519_public(priv), shared = x25519_shared(priv, pc_pub);
    if (pub.empty() || shared.empty()) {
        *err = "the PC's key is not valid";
        return Json();
    }
    std::string key = pair_key(shared, code, pc_pub, pub);
    Pc pc;
    pc.id = "pc_" + platform::random_hex(6);
    pc.name = name;
    pc.created = pc.last_seen = now_ms();
    Json reply = Json::object();
    {
        Impl* d = impl();
        Lock lk(d->mu);
        d->load();
        d->paired.push_back(pc);
        d->keys[pc.id] = key;
        d->save();
        reply["console"] = d->console_id;
    }
    reply["id"] = pc.id;
    reply["pub"] = base64_encode(pub);
    reply["proof"] = base64_encode(console_proof(key, pc_pub, pub));
    reply["name"] = platform::name();
    changed();
    return reply;
}

std::vector<Pc> Hub::list() {
    Impl* d = impl();
    Lock lk(d->mu);
    d->load();
    std::vector<Pc> out = d->paired;
    for (auto& p : out)
        for (const auto& l : d->links)
            if (l->id == p.id) {
                Pc keep = l->info;
                keep.id = p.id;
                keep.name = p.name;
                keep.created = p.created;
                keep.last_seen = now_ms();
                keep.connected = true;
                p = keep;
            }
    return out;
}

bool Hub::remove(const std::string& id) {
    Impl* d = impl();
    {
        Lock lk(d->mu);
        d->load();
        size_t n = d->paired.size();
        d->paired.erase(std::remove_if(d->paired.begin(), d->paired.end(), [&](const Pc& p) { return p.id == id; }), d->paired.end());
        if (d->paired.size() == n) return false;
        d->keys.erase(id);
        d->save();
        for (auto& l : d->links)
            if (l->id == id) l->conn->close();
    }
    changed();
    return true;
}

std::string Hub::key_of(const std::string& id) {
    Impl* d = impl();
    Lock lk(d->mu);
    d->load();
    auto it = d->keys.find(id);
    return it == d->keys.end() ? "" : it->second;
}

void Hub::serve(int fd, const std::string& id, const std::string& key) {
    Impl* d = impl();
    auto link = std::make_shared<Link>();
    link->id = id;
    link->conn = std::make_unique<Conn>(fd, key, true);
    Json head;
    std::string data;
    if (link->conn->recv(head, data, 15000) != 1 || head["op"].str() != "hello") return;
    link->info.os = utf8_truncate(head["os"].str(), 80);
    link->info.host = utf8_truncate(head["host"].str(), 80);
    link->info.workspace = utf8_truncate(head["workspace"].str(), 300);
    link->info.tools = head["tools"].is_object() ? head["tools"] : Json::object();
    link->info.connected = true;
    {
        Lock lk(d->mu);
        link->conn->send(Json::object().set("op", "welcome").set("name", platform::name()).set("console", d->console_id));
        d->links.push_back(link);
        for (auto& p : d->paired)
            if (p.id == id) p.last_seen = now_ms();
        d->save();
    }
    changed();
    int64_t last_rx = now_ms(), last_ping = last_rx;
    for (;;) {
        int r = link->conn->recv(head, data, 1000);
        if (r < 0) break;
        int64_t now = now_ms();
        if (r == 0) {
            if (now - last_rx > 60000) break;
            if (now - last_ping > 15000) {
                last_ping = now;
                if (!link->conn->send(Json::object().set("op", "ping"))) break;
            }
            continue;
        }
        last_rx = now;
        if (!head.has("re")) continue;
        Lock lk(d->mu);
        auto it = link->waiters.find(head["re"].integer());
        if (it != link->waiters.end()) {
            it->second->q.emplace_back(head, std::move(data));
            d->cv.notify_all();
        }
    }
    link->conn->close();
    {
        Lock lk(d->mu);
        d->links.erase(std::remove(d->links.begin(), d->links.end(), link), d->links.end());
        for (auto& w : link->waiters) w.second->closed = true;
        for (auto& p : d->paired)
            if (p.id == id) p.last_seen = now_ms();
        d->save();
        d->cv.notify_all();
    }
    changed();
}

void Hub::drop() {
    Impl* d = impl();
    Lock lk(d->mu);
    for (auto& l : d->links) l->conn->close();
}

bool Hub::connected() {
    Impl* d = impl();
    Lock lk(d->mu);
    return !d->links.empty();
}

Pc Hub::current() {
    Impl* d = impl();
    Lock lk(d->mu);
    if (d->links.empty()) return Pc();
    Pc p = d->links.back()->info;
    p.id = d->links.back()->id;
    for (const auto& q : d->paired)
        if (q.id == p.id) p.name = q.name;
    return p;
}

ExecResult Hub::exec(const std::string& rdir, const std::string& command, int64_t timeout_ms,
                     const Cancelled& cancelled, const std::function<void(const std::string&)>& on_output) {
    ExecResult res;
    Json req = Json::object();
    req["op"] = "exec";
    req["dir"] = rdir;
    req["cmd"] = command;
    req["timeout"] = (double)timeout_ms;
    bool ok = impl()->request(req, {}, [&](const Json& h, std::string& data) {
        if (h.has("done")) {
            res.code = (int)h["code"].integer(-1);
            res.timed_out = h["timed_out"].boolean();
            res.error = h["error"].str();
            return;
        }
        if (on_output) on_output(data);
        res.output += data;
        if (res.output.size() > (4u << 20)) res.output.erase(0, res.output.size() - (3u << 20));
    }, timeout_ms + 30000, cancelled, &res.error);
    if (cancelled && cancelled()) res.cancelled = true;
    if (!ok && res.error.empty()) res.error = "the PC left";
    return res;
}

int Hub::terminal(const std::string& rdir, const std::string& cmd, const Term& t, std::string* err) {
    Impl* d = impl();
    std::shared_ptr<Link> link;
    auto w = std::make_shared<Waiter>();
    int64_t rid;
    {
        Lock lk(d->mu);
        if (d->links.empty()) {
            *err = "no PC is connected: run `opencodenx runner` on it";
            return -1;
        }
        link = d->links.back();
        rid = d->next_rid++;
        link->waiters[rid] = w;
    }
    auto leave = [&](int code) {
        Lock lk(d->mu);
        link->waiters.erase(rid);
        return code;
    };
    int rows = 24, cols = 80;
    if (t.size) t.size(rows, cols);
    Json req = Json::object().set("op", "term").set("rid", (double)rid).set("dir", rdir).set("cmd", cmd);
    if (!link->conn->send(req.set("rows", rows).set("cols", cols))) {
        *err = "the PC left";
        return leave(-1);
    }
    auto to_pc = [&](const char* op) { return Json::object().set("op", op).set("target", (double)rid); };
    int64_t gone_at = 0;
    for (;;) {
        std::deque<std::pair<Json, std::string>> got;
        bool closed;
        {
            Lock lk(d->mu);
            got.swap(w->q);
            closed = w->closed;
        }
        for (auto& m : got) {
            if (m.first.has("done")) {
                if (m.first.has("error")) {
                    *err = m.first["error"].str();
                    return leave(-1);
                }
                return leave((int)m.first["code"].integer(-1));
            }
            if (t.output) t.output(m.second);
        }
        if (closed) {
            *err = "the PC left";
            return leave(-1);
        }
        if (gone_at) {   // the terminal went away: the PC hangs up its side
            if (now_ms() - gone_at > 5000) return leave(-1);
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            continue;
        }
        std::string keys;
        bool alive = t.keys(keys);
        if (!keys.empty()) link->conn->send(to_pc("term_in"), keys);
        int r = rows, c = cols;
        if (t.size) t.size(r, c);
        if (r != rows || c != cols) {
            rows = r;
            cols = c;
            link->conn->send(to_pc("term_size").set("rows", rows).set("cols", cols));
        }
        if (!alive) {
            gone_at = now_ms();
            link->conn->send(to_pc("kill"));
        }
    }
}

bool Hub::fetch(const std::string& rpath, std::string& data, std::string* err) {
    Json reply;
    return impl()->call(Json::object().set("op", "get").set("path", rpath), {}, reply, &data, err);
}

void Hub::run(Run& r) {
    bool sync = r.sync && !r.folder.empty() && r.folder != "/";
    std::string rf = remote_dir(r.folder);
    if (sync) {
        r.before = this->sync(r.folder, rf, true, r.before_change, r.cancelled);
        if (!r.before.error.empty()) {
            r.exec.error = "syncing " + r.folder + " to the PC: " + r.before.error;
            return;
        }
    }
    if (r.term) r.exec.code = terminal(remote_dir(r.dir), r.command, *r.term, &r.exec.error);
    else r.exec = exec(remote_dir(r.dir), r.command, r.timeout_ms, r.cancelled, r.on_output);
    // What it changed comes back even when it failed or was stopped.
    if (sync && r.exec.error.empty()) {
        r.after = this->sync(r.folder, rf, false, r.before_change, nullptr);
        if (!r.after.error.empty()) r.exec.error = "syncing back from the PC: " + r.after.error;
    }
    if (r.install.empty() || r.exec.code != 0 || !r.exec.error.empty()) return;
    std::string data, err, rpath = remote_dir(r.dir), target = nro_path(r.install);
    rpath = rpath.empty() ? r.install : rpath + "/" + r.install;
    if (!fetch(rpath, data, &err)) r.installed = "Not installed: " + err;
    else if (data.size() < 20 || data.compare(16, 4, "NRO0") != 0) r.installed = "Not installed: " + r.install + " is not an .nro";
    else {
        if (r.before_change) r.before_change(target);
        vfs::mkdirs(vfs::dirname(target));
        if (vfs::write_file(target, data, false, &err)) r.installed = "Installed " + target + " (" + human_bytes(data.size()) + ").";
        else r.installed = "Not installed: " + err;
    }
}

std::string nro_path(const std::string& file) {
    std::string stem = vfs::basename(file);
    if (ends_with(to_lower(stem), ".nro")) stem.resize(stem.size() - 4);
    return "/switch/" + stem + "/" + stem + ".nro";
}

std::string Hub::Run::notes() const {
    std::string out;
    auto line = [&](const std::string& s) { out += (out.empty() ? "" : "\n") + s; };
    if (folder.empty() || folder == "/") line("(Nothing was synced: the session's folder is the SD card's root. Give the session a project folder to have it copied to the PC and back.)");
    else if (!sync) line("(Nothing was synced, as asked.)");
    if (!before.summary().empty()) line("Before: " + before.summary() + ".");
    if (!after.summary().empty()) line("After: " + after.summary() + ".");
    std::vector<std::string> both = before.conflicts;
    both.insert(both.end(), after.conflicts.begin(), after.conflicts.end());
    if (!both.empty()) line("Changed on both sides (the console's copy went to the PC before the command, the PC's came back after it): " + join(both, ", ") + ".");
    std::set<std::string> skipped(before.skipped.begin(), before.skipped.end());
    skipped.insert(after.skipped.begin(), after.skipped.end());
    if (!skipped.empty()) line("Not synced, over 32 MB: " + join(std::vector<std::string>(skipped.begin(), skipped.end()), ", ") + ".");
    if (!installed.empty()) line(installed);
    return out;
}

// The last sync of a folder: for each file, its size and modification time on
// either side (the console's in seconds, the PC's in microseconds), and a hash
// for a file changed in the last seconds before the sync, as the SD card's
// times are only good to a second or two.
namespace {
struct Base {
    uint64_t size = 0;
    int64_t mc = 0, mr = 0;
    std::string sha;
};
struct Side {
    uint64_t size = 0;
    int64_t mtime = 0;
};
}  // namespace

SyncResult Hub::sync(const std::string& vdir, const std::string& rdir, bool prefer_console,
                     const std::function<void(const std::string&)>& before_change, const Cancelled& cancelled) {
    SyncResult res;
    Impl* d = impl();
    Lock sync_lock(d->sync_mu);
    std::string pc = current().id;
    if (pc.empty()) {
        res.error = "no PC is connected: run `opencodenx runner` on it";
        return res;
    }
    std::string ign;
    vfs::read_file(vfs::join(vdir, ".runnerignore"), ign, 65536);
    std::vector<std::string> pats = ignore_patterns(ign);
    auto local = [&](const std::string& rel) { return vfs::join(vdir, rel); };
    auto remote = [&](const std::string& rel) { return rdir.empty() ? rel : rdir + "/" + rel; };

    std::map<std::string, Side> C, R;
    vfs::WalkOptions wo;
    wo.max_entries = 50000;
    bool whole = vfs::walk(vdir, wo, [&](const std::string& vp, const vfs::Entry& e) {
        std::string rel = vp.substr(vdir == "/" ? 1 : vdir.size() + 1);
        if (ignored(rel, e.is_dir, pats)) return false;
        if (e.is_dir) return true;
        if (e.size > kMaxFile) res.skipped.push_back(rel);
        else C[rel] = {e.size, e.mtime};
        return true;
    });
    if (!whole) {
        res.error = "the folder has too many files to sync (more than 50,000)";
        return res;
    }
    Json reply, pats_json = Json::array();
    for (const auto& p : pats) pats_json.push_back(p);
    if (!d->call(Json::object().set("op", "list").set("dir", rdir).set("ignore", pats_json), {}, reply, nullptr, &res.error)) return res;
    for (const auto& f : reply["files"].elements()) {
        uint64_t size = (uint64_t)f[1].integer();
        if (size > kMaxFile) res.skipped.push_back(f[0].str());
        else R[f[0].str()] = {size, f[2].integer()};
    }

    std::string base_file = d->data_dir + "/runner/" + pc + "-" + sha1_hex(vdir).substr(0, 16) + ".json";
    std::map<std::string, Base> B;
    int64_t stamp = 0;
    {
        std::string text;
        Json j = vfs::read_file(base_file, text) ? Json::parse_or(text, Json::object()) : Json::object();
        stamp = j["stamp"].integer();
        for (const auto& kv : j["files"].items()) {
            const Json& v = kv.second;
            B[kv.first] = {(uint64_t)v[0].integer(), v[1].integer(), v[2].integer(), v[3].str()};
        }
    }
    auto file_sha = [&](const std::string& rel) {
        std::string data;
        return vfs::read_file(local(rel), data) ? sha1_hex(data) : std::string();
    };

    std::set<std::string> all;
    for (auto* m : {&C, &R})
        for (const auto& kv : *m) all.insert(kv.first);
    for (const auto& kv : B) all.insert(kv.first);
    std::vector<std::string> send, fetch, del_pc, del_here, both;
    for (const auto& p : all) {
        auto c = C.find(p), r = R.find(p);
        auto b = B.find(p);
        bool hc = c != C.end(), hr = r != R.end(), hb = b != B.end();
        bool cch = hc ? (!hb || c->second.size != b->second.size || c->second.mtime != b->second.mc) : hb;
        bool rch = hr ? (!hb || r->second.size != b->second.size || r->second.mtime != b->second.mr) : hb;
        // Changed in the same second or two as the last sync, keeping its size.
        if (hc && hb && !cch && !b->second.sha.empty() && b->second.mc >= stamp - 2 && file_sha(p) != b->second.sha) cch = true;
        if (!cch && !rch) continue;
        if (cch && rch) {
            if (!hc && !hr) B.erase(p);
            else if (hc && hr && c->second.size == r->second.size) both.push_back(p);
            else {
                res.conflicts.push_back(p);
                (prefer_console ? (hc ? send : del_pc) : (hr ? fetch : del_here)).push_back(p);
            }
        } else if (cch) (hc ? send : del_pc).push_back(p);
        else (hr ? fetch : del_here).push_back(p);
    }
    if (!both.empty()) {   // changed on both sides: the same now?
        Json paths = Json::array();
        for (const auto& p : both) paths.push_back(remote(p));
        if (!d->call(Json::object().set("op", "hash").set("paths", paths), {}, reply, nullptr, &res.error)) return res;
        for (size_t i = 0; i < both.size(); i++) {
            const std::string& p = both[i];
            if (reply["sha"][i].str() == file_sha(p) && !reply["sha"][i].str().empty()) {
                B[p] = {C[p].size, C[p].mtime, R[p].mtime, ""};
                continue;
            }
            res.conflicts.push_back(p);
            (prefer_console ? send : fetch).push_back(p);
        }
    }

    std::map<std::string, std::string> shas;   // of what went over, for the racy check
    auto stop = [&] { return cancelled && cancelled(); };
    for (const auto& p : send) {
        if (stop()) break;
        std::string data;
        if (!vfs::read_file(local(p), data)) continue;
        if (!d->call(Json::object().set("op", "put").set("path", remote(p)), data, reply, nullptr, &res.error)) return res;
        B[p] = {data.size(), C[p].mtime, reply["mtime"].integer(), ""};
        shas[p] = sha1_hex(data);
        res.sent++;
    }
    if (!del_pc.empty() && !stop()) {
        Json paths = Json::array();
        for (const auto& p : del_pc) paths.push_back(remote(p));
        if (!d->call(Json::object().set("op", "rm").set("paths", paths), {}, reply, nullptr, &res.error)) return res;
        for (const auto& p : del_pc) B.erase(p);
        res.deleted_pc += (int)del_pc.size();
    }
    for (const auto& p : fetch) {
        if (stop()) break;
        std::string data;
        if (!d->call(Json::object().set("op", "get").set("path", remote(p)), {}, reply, &data, &res.error)) return res;
        std::string vp = local(p), werr;
        if (before_change) before_change(vp);
        vfs::mkdirs(vfs::dirname(vp));
        if (!vfs::write_file(vp, data, false, &werr)) {
            res.error = "couldn't write " + vp + ": " + werr;
            return res;
        }
        vfs::written(vp);
        B[p] = {data.size(), vfs::stat(vp).mtime, reply["mtime"].integer(), ""};
        shas[p] = sha1_hex(data);
        res.fetched++;
    }
    for (const auto& p : del_here) {
        if (stop()) break;
        std::string vp = local(p);
        if (before_change) before_change(vp);
        vfs::remove_file(vp);
        vfs::written(vp);
        B.erase(p);
        res.deleted_here++;
    }

    stamp = now_ms() / 1000;
    Json files = Json::object();
    for (auto& kv : B) {
        Base& b = kv.second;
        if (b.mc >= stamp - 2) {
            auto s = shas.find(kv.first);
            b.sha = s != shas.end() ? s->second : file_sha(kv.first);
        } else b.sha.clear();
        Json e = Json::array();
        e.push_back((double)b.size);
        e.push_back((double)b.mc);
        e.push_back((double)b.mr);
        e.push_back(b.sha);
        files.items().emplace_back(kv.first, std::move(e));   // [] would search the members each time
    }
    Json j = Json::object();
    j["folder"] = vdir;
    j["stamp"] = (double)stamp;
    j["files"] = files;
    vfs::mkdirs(d->data_dir + "/runner");
    vfs::write_file_atomic(base_file, j.dump() + "\n");
    if (stop()) res.error = "stopped";
    return res;
}

}  // namespace oc::runner
