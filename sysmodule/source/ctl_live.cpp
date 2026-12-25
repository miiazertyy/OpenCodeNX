// ctl_live.cpp: the live controller, over a WebSocket.
//
// /v1/live takes a browser's buttons, sticks, finger and keys as they
// change ({"pad": [buttons, lx, ly, rx, ry]}, {"touch": [x, y]} or
// {"touch": null}, {"keys": [modifiers, usage...]}, {"ping": 1}), so a
// button stays down while the browser holds it, instead of one request per
// press. Everything held is let go when the browser leaves, or goes quiet
// for a few seconds while holding something (a dropped connection). The
// browser is told when the virtual controller is plugged in and unplugged
// ({"controller": true, "by": "the browser, the agent"}), and {"unplug":
// true} from it unplugs it now.
//
// The screen itself is a picture on demand (GET /v1/screen.jpg): the
// live video the WebUI used to show cost the sysmodule a thread, buffers
// and a lot of the console's time, so it is gone.
#include "ctl.hpp"

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <chrono>
#include <cstring>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <thread>
#include <unistd.h>

namespace ocnxd {

namespace {

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

constexpr uint64_t kQuietMs = 3000;      // held with nothing heard this long: let go
constexpr size_t kMaxMessage = 4096;     // a browser's message, at most
constexpr uint64_t kButtonMask = 0xffffull | BTN_HOME | BTN_CAPTURE;

uint64_t now_ms() {
    return (uint64_t)std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

bool send_all(int fd, const char* p, size_t n) {
    while (n > 0) {
        ssize_t w = send(fd, p, n, MSG_NOSIGNAL);
        if (w <= 0) {
            if (w < 0 && errno == EINTR) continue;
            return false;
        }
        p += w;
        n -= (size_t)w;
    }
    return true;
}

uint32_t rol(uint32_t v, int n) { return (v << n) | (v >> (32 - n)); }

void sha1(const std::string& data, uint8_t out[20]) {
    uint32_t h[5] = {0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0};
    std::string m = data;
    uint64_t bits = (uint64_t)data.size() * 8;
    m += (char)0x80;
    while (m.size() % 64 != 56) m += (char)0;
    for (int i = 7; i >= 0; i--) m += (char)(bits >> (i * 8));
    for (size_t off = 0; off < m.size(); off += 64) {
        uint32_t w[80];
        for (int i = 0; i < 16; i++) {
            const unsigned char* q = (const unsigned char*)m.data() + off + 4 * i;
            w[i] = (uint32_t)q[0] << 24 | (uint32_t)q[1] << 16 | (uint32_t)q[2] << 8 | q[3];
        }
        for (int i = 16; i < 80; i++) w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
        for (int i = 0; i < 80; i++) {
            uint32_t f, k;
            if (i < 20) { f = (b & c) | (~b & d); k = 0x5A827999; }
            else if (i < 40) { f = b ^ c ^ d; k = 0x6ED9EBA1; }
            else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDC; }
            else { f = b ^ c ^ d; k = 0xCA62C1D6; }
            uint32_t t = rol(a, 5) + f + e + k + w[i];
            e = d; d = c; c = rol(b, 30); b = a; a = t;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e;
    }
    for (int i = 0; i < 5; i++)
        for (int j = 0; j < 4; j++) out[4 * i + j] = (uint8_t)(h[i] >> (24 - 8 * j));
}

std::string base64(const uint8_t* p, size_t n) {
    static const char* t = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string o;
    for (size_t i = 0; i < n; i += 3) {
        uint32_t v = (uint32_t)p[i] << 16 | (i + 1 < n ? (uint32_t)p[i + 1] << 8 : 0) | (i + 2 < n ? p[i + 2] : 0);
        o += t[(v >> 18) & 63];
        o += t[(v >> 12) & 63];
        o += i + 1 < n ? t[(v >> 6) & 63] : '=';
        o += i + 2 < n ? t[v & 63] : '=';
    }
    return o;
}

// A frame's head (the server's frames aren't masked).
std::string ws_head(int op, size_t n) {
    std::string f(1, (char)(0x80 | op));
    if (n < 126) {
        f += (char)n;
    } else if (n < 65536) {
        f += (char)126;
        f += (char)(n >> 8);
        f += (char)(n & 255);
    } else {
        f += (char)127;
        for (int i = 7; i >= 0; i--) f += (char)((uint64_t)n >> (8 * i));
    }
    return f;
}

bool ws_send(int fd, int op, const std::string& payload) {
    std::string f = ws_head(op, payload.size()) + payload;
    return send_all(fd, f.data(), f.size());
}

// One frame from the start of buf (a browser's frames are masked): the
// bytes it took, 0 when more must come, -1 when it isn't a frame.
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
    if (n > kMaxMessage) return -1;
    if (buf.size() < at + 4 + n) return 0;
    const char* mask = buf.data() + at;
    at += 4;
    payload.assign(buf, at, (size_t)n);
    for (size_t i = 0; i < payload.size(); i++) payload[i] ^= mask[i & 3];
    return (long)(at + n);
}

// What has come from the browser and not been used yet.
struct WsIn {
    std::string in, msg;   // bytes not parsed yet; a text message in pieces
    bool closed = false;   // its close was answered: nothing more goes out
};

// Reads the browser's messages for up to ms: each whole text message goes
// to on_text. False once the connection is over (closed, or not WebSocket).
bool ws_pump(int fd, WsIn& w, int ms, const std::function<void(const std::string&)>& on_text) {
    std::string& in = w.in;
    std::string& msg = w.msg;
    pollfd p{fd, POLLIN, 0};
    int r = poll(&p, 1, ms);
    if (r < 0) return errno == EINTR;
    if (r == 0) return true;
    char buf[1024];
    ssize_t n = recv(fd, buf, sizeof buf, 0);
    if (n <= 0) return false;
    in.append(buf, (size_t)n);
    if (in.size() > 4 * kMaxMessage) return false;
    for (;;) {
        int op = 0;
        bool fin = false;
        std::string payload;
        long used = ws_parse(in, op, fin, payload);
        if (used < 0) return false;
        if (used == 0) return true;
        in.erase(0, (size_t)used);
        if (op == 8) {
            ws_send(fd, 8, payload.substr(0, 2));
            w.closed = true;
            return false;
        }
        if (op == 9) {
            if (!ws_send(fd, 10, payload)) return false;
            continue;
        }
        if (op == 10) continue;
        msg += payload;
        if (msg.size() > kMaxMessage) return false;
        if (!fin) continue;
        std::string m;
        m.swap(msg);
        on_text(m);
    }
}

std::string close_payload(int code, const std::string& why) {
    std::string p;
    p += (char)(code >> 8);
    p += (char)(code & 255);
    return p + why.substr(0, 120);
}

int axis_of(const Json& a, size_t i) {
    if (!a.is_array() || a.size() <= i || !a[i].is_number()) return 0;
    double v = a[i].number();
    if (v > 32767) v = 32767;
    if (v < -32767) v = -32767;
    return (int)v;
}

}  // namespace

std::string ws_accept(const std::string& key) {
    uint8_t d[20];
    sha1(key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11", d);
    return base64(d, 20);
}

void Server::live(int fd, const std::string& ws_key) {
    // A send that can't go anywhere (a browser gone without closing) fails
    // after a while instead of holding the thread.
    struct timeval tv{5, 0};
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    std::string head = "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: " +
                       ws_accept(ws_key) + "\r\n\r\n";
    if (!send_all(fd, head.data(), head.size())) return;
    live_input(fd);
}

// ── The pictures' buffer ──

namespace {
alignas(0x1000) char g_picture[PictureBuffer::kSize];
std::mutex g_picture_mu;
std::condition_variable g_picture_cv;
bool g_picture_taken = false;
int g_picture_wanted = 0;   // screenshots waiting for it
}  // namespace

PictureBuffer::PictureBuffer(bool live, int ms) {
    std::unique_lock<std::mutex> g(g_picture_mu);
    if (!live) g_picture_wanted++;
    mine_ = g_picture_cv.wait_for(g, std::chrono::milliseconds(ms), [&] { return !g_picture_taken && (!live || !g_picture_wanted); });
    if (!live) g_picture_wanted--;
    if (mine_) g_picture_taken = true;
}

PictureBuffer::~PictureBuffer() {
    if (!mine_) return;
    {
        std::lock_guard<std::mutex> g(g_picture_mu);
        g_picture_taken = false;
    }
    g_picture_cv.notify_all();
}

char* PictureBuffer::data() const { return g_picture; }

bool PictureBuffer::wanted() {
    std::lock_guard<std::mutex> g(g_picture_mu);
    return g_picture_wanted > 0;
}

void Server::live_input(int fd) {
    uint32_t gen = ++live_gen_;
    note("live controller: a browser is at it");
    WsIn w;
    uint64_t heard = now_ms();
    bool held = false;   // the live controller holds something down
    std::string told;    // who uses the controller, as the browser knows it ("": unplugged)
    ws_send(fd, 1, "{\"ok\":true}");
    auto on_text = [&](const std::string& m) {
        heard = now_ms();
        Json j;
        std::string err;
        if (json_depth(m) > 4 || !Json::parse(m, j, &err, false) || !j.is_object()) {
            ws_send(fd, 1, "{\"error\":\"a message is a small JSON object\"}");
            return;
        }
        if (j["unplug"].boolean(false)) {
            input_.release();
            held = false;
            return;
        }
        bool pad = j.has("pad"), touch = j.has("touch"), keys = j.has("keys"), press = false;
        PadState p;
        if (pad) {
            const Json& a = j["pad"];
            if (a.is_array() && a.size() >= 1 && a[0].is_number()) p.buttons = (uint64_t)a[0].number() & kButtonMask;
            p.lx = axis_of(a, 1);
            p.ly = axis_of(a, 2);
            p.rx = axis_of(a, 3);
            p.ry = axis_of(a, 4);
            press = p != PadState();
        }
        TouchPoint q;
        bool down = false;
        if (touch) {
            const Json& t = j["touch"];
            down = t.is_array() && t.size() == 2 && t[0].is_number() && t[1].is_number();
            if (down) {
                q.x = std::min(1279, std::max(0, (int)t[0].number()));
                q.y = std::min(719, std::max(0, (int)t[1].number()));
                press = true;
            }
        }
        uint64_t mods = 0;
        std::vector<uint8_t> typed;
        if (keys) {
            const Json& k = j["keys"];
            for (size_t i = 0; k.is_array() && i < k.size() && i < 7; i++) {
                if (!k[i].is_number()) continue;
                uint64_t v = (uint64_t)k[i].number();
                if (i == 0) mods = v & 0xfff;
                else if (v > 0 && v < 256) typed.push_back((uint8_t)v);
            }
            press = press || mods || !typed.empty();
        }
        // A page that only watches says "nothing is pressed": the agent goes
        // on, the overlay keeps the controller and none is plugged in.
        if (!press && !held) return;
        through(false);   // to the game, behind the overlay
        controlled();
        bool ok = true;
        if (pad) ok = input_.live_pad(p, err);
        if (ok && touch) ok = input_.live_touch(down, q, err);
        if (ok && keys) ok = input_.live_keys(mods, typed, err);
        if (!ok) ws_send(fd, 1, "{\"error\":" + Json(err).dump() + "}");
        held = input_.live_held();
    };
    while (!stop_ && gen == live_gen_) {
        if (!ws_pump(fd, w, 100, on_text)) break;
        if (held && now_ms() - heard > kQuietMs) {
            // A connection that dropped without closing: nothing stays down.
            input_.live_up();
            held = false;
            ws_send(fd, 1, "{\"released\":\"nothing came from the browser for 3 s\"}");
        }
        if (held) controlled();
        std::string by = be_.pad_attached() ? input_.users() : "";
        if (by != told) {
            told = by;
            ws_send(fd, 1, by.empty() ? std::string("{\"controller\":false}") : "{\"controller\":true,\"by\":" + Json(by).dump() + "}");
        }
    }
    if (gen == live_gen_) {
        // The page is closed or hidden: unplugged in a moment, which a
        // connection that only blinked comes back within.
        if (held) input_.live_up();
        input_.leave(kLiveUser, kKeepLeavingMs);
    }
    if (!w.closed)
        ws_send(fd, 8, gen != live_gen_ ? close_payload(4000, "another browser took the live controller") : close_payload(1000, ""));
    note("live controller: the browser left");
}

}  // namespace ocnxd
