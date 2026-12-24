// ctl_live.cpp: the live controller and picture, over WebSockets.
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
// /v1/live/video sends the screen as it changes: binary messages whose
// first byte says what follows (1: a JPEG picture; 2: 8 bytes of time in
// microseconds, little-endian, then one H.264 picture in Annex B form; 3:
// a byte of channels, 4 bytes of rate, little-endian, then the game's
// sound as 16-bit little-endian PCM, interleaved), each kind after a text
// message {"video": "jpeg" or "h264", "fps": N, "why": ..., "source": ...,
// "sound": true when there is sound to have}. With ?video=h264 it sends the
// running game's video: from Switch Frame Tap when it runs (frame_tap.hpp;
// 1080p60 docked), else as the console records it (grc:d; 720p30); JPEG
// pictures while there is none (the HOME menu). Sound comes from Frame Tap,
// with ?sound=1 or {"sound": true}. The browser may also send {"fps": N},
// {"overlays": true} and {"key": true} (a key frame now).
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
constexpr int kDefaultFps = 15;
constexpr uint64_t kSlowPictureMs = 2000;      // a screenshot waits this long for a picture on its way to a browser
constexpr uint64_t kButtonMask = 0xffffull | BTN_HOME | BTN_CAPTURE;

uint64_t now_ms() {
    return (uint64_t)std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

uint64_t now_us() {
    return (uint64_t)std::chrono::duration_cast<std::chrono::microseconds>(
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

void Server::live(int fd, const std::string& ws_key, bool video, const std::string& query) {
    // A send that can't go anywhere (a browser gone without closing) fails
    // after a while instead of holding the thread.
    struct timeval tv{5, 0};
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    std::string head = "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: " +
                       ws_accept(ws_key) + "\r\n\r\n";
    if (!send_all(fd, head.data(), head.size())) return;
    if (video) live_video(fd, query);
    else live_input(fd);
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

// Counts an open live session for the dot on the screen, which stays on
// kDotHoldMs after it ends.
struct Server::Open {
    std::atomic<int>& n;
    std::function<void()> after;
    Open(std::atomic<int>& n_, std::function<void()> a) : n(n_), after(std::move(a)) { n++; }
    ~Open() { after(); n--; }
};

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

void nal_units(const char* p, size_t n, const std::function<void(int, size_t, size_t)>& each) {
    size_t start = std::string::npos, i = 0;
    while (i + 3 <= n) {
        int c = 0;
        if (p[i] == 0 && p[i + 1] == 0) {
            if (p[i + 2] == 1) c = 3;
            else if (i + 4 <= n && p[i + 2] == 0 && p[i + 3] == 1) c = 4;
        }
        if (!c) {
            i++;
            continue;
        }
        if (start != std::string::npos && i > start) each(p[start] & 0x1f, start, i);
        start = i + (size_t)c;
        i = start;
    }
    if (start != std::string::npos && start < n) each(p[start] & 0x1f, start, n);
}

namespace {
constexpr size_t kVideoBuf = 0x32000;           // grc:d's own size for a piece of video
constexpr size_t kVideoQueued = 384 * 1024;     // frames waiting past this: dropped, until a key frame
constexpr uint64_t kVideoStaleMs = 1500;        // no frame this long: the picture goes back to JPEG
}  // namespace

bool Server::video_watch(bool on) {
    std::lock_guard<std::mutex> g(vid_mu_);
    if (!on) {
        if (vid_watchers_ > 0 && --vid_watchers_ == 0) {
            vid_q_.clear();
            vid_q_bytes_ = 0;
        }
        return true;
    }
    if (!vid_started_) {
        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_setstacksize(&attr, 32 * 1024);
        bool ok = pthread_create(&vid_thread_, &attr, [](void* p) -> void* {
            ((Server*)p)->video_reader();
            return nullptr;
        }, this) == 0;
        pthread_attr_destroy(&attr);
        if (!ok) return false;
        vid_started_ = true;
    }
    vid_watchers_++;
    vid_need_key_ = true;
    vid_cv_.notify_all();
    return true;
}

// The video thread: reads the game's video while someone watches. A read
// that returns at once is old video the system kept, so frames are kept
// only once a read has had to wait (caught up with the game).
void Server::video_reader() {
    be_.prompt_thread(true);
    std::string buf;
    bool open = false;
    std::string params_path = data_dir_ + "/sysmodule/video-params.bin";
    for (;;) {
        {
            std::unique_lock<std::mutex> g(vid_mu_);
            vid_cv_.wait(g, [&] { return vid_quit_ || vid_watchers_ > 0; });
            if (vid_quit_) break;
        }
        std::string err;
        if (!open) {
            if (!be_.video_open(data_dir_ + "/sysmodule/video-begun", err)) {
                std::unique_lock<std::mutex> g(vid_mu_);
                if (vid_err_ != err) note("live picture: no game video (" + err + ")");
                vid_err_ = err;
                vid_cv_.notify_all();
                vid_cv_.wait_for(g, std::chrono::seconds(5), [&] { return vid_quit_; });
                continue;
            }
            open = true;
            note("live picture: the game's video started");
            if (FILE* f = fopen(params_path.c_str(), "rb")) {
                char tmp[512];
                size_t n = fread(tmp, 1, sizeof tmp, f);
                fclose(f);
                std::lock_guard<std::mutex> g(vid_mu_);
                if (vid_params_.empty()) vid_params_.assign(tmp, n);
            }
        }
        if (buf.size() < kVideoBuf) buf.resize(kVideoBuf);
        size_t size = 0;
        uint64_t ts = 0, t0 = now_ms();
        if (!be_.video_read(&buf[0], buf.size(), size, ts, err)) {
            std::unique_lock<std::mutex> g(vid_mu_);
            vid_err_ = err;
            vid_cv_.notify_all();
            vid_cv_.wait_for(g, std::chrono::seconds(1), [&] { return vid_quit_; });
            continue;
        }
        bool waited = now_ms() - t0 >= 8;
        VFrame f;
        std::string sps, pps;
        nal_units(buf.data(), size, [&](int type, size_t a, size_t b) {
            if (type == 5) f.key = true;
            else if (type == 7) sps.assign(buf, a, b - a);
            else if (type == 8) pps.assign(buf, a, b - a);
        });
        f.params = !sps.empty() && !pps.empty();
        f.ts = ts;
        std::unique_lock<std::mutex> g(vid_mu_);
        vid_err_.clear();
        vid_last_ms_ = now_ms();
        if (f.params) {
            std::string params = std::string("\0\0\0\1", 4) + sps + std::string("\0\0\0\1", 4) + pps;
            if (params != vid_params_ && params.size() <= 512) {
                // Kept for later: the console may send them only once, when the stream starts.
                vid_params_ = params;
                if (FILE* o = fopen((params_path + ".tmp").c_str(), "wb")) {
                    fwrite(params.data(), 1, params.size(), o);
                    fclose(o);
                    remove(params_path.c_str());
                    rename((params_path + ".tmp").c_str(), params_path.c_str());
                }
            }
        }
        if (waited) vid_live_ = true;
        if (vid_watchers_ > 0 && vid_live_) {
            if (vid_q_bytes_ + size > kVideoQueued) {
                // The browser isn't keeping up: what waits is dropped, and
                // the picture starts again at the next key frame.
                vid_q_.clear();
                vid_q_bytes_ = 0;
                vid_need_key_ = true;
            }
            if (!vid_need_key_ || f.key) {
                vid_need_key_ = false;
                f.data.assign(buf.data(), size);
                vid_q_bytes_ += size;
                vid_q_.push_back(std::move(f));
            }
        }
        vid_cv_.notify_all();
        if (vid_watchers_ == 0) {
            // Nobody watches: the buffer goes back to the heap until someone does.
            vid_live_ = false;
            g.unlock();
            buf = std::string();
        }
    }
    vid_exited_ = true;
}

// What live_video sends: the mode messages, the JPEG pictures and the head
// of each H.264 message; and what the browser asks for.
struct Server::LiveOut {
    LiveOut(int fd_, Backend& be_, Server& s) : fd(fd_), be(be_), srv(s) {}
    LiveOut(const LiveOut&) = delete;
    LiveOut& operator=(const LiveOut&) = delete;
    int fd;
    Backend& be;
    Server& srv;
    WsIn w;
    int fps = kDefaultFps;
    bool overlays = false, ok = true, key_asked = false;
    bool sound = false;       // the browser wants the game's sound
    bool can_sound = false;   // there is some to have (Switch Frame Tap)
    std::string mode, why, last_err;
    uint64_t pictures = 0, video_frames = 0;

    // {"video": mode, "fps": N, "why": ..., "source": ...}, when one changes.
    void set_mode(const std::string& m, const std::string& reason, const char* source = nullptr) {
        if (m == mode && reason == why) return;
        mode = m;
        why = reason;
        std::string t = "{\"video\":\"" + m + "\",\"fps\":" + std::to_string(fps);
        if (!reason.empty()) t += ",\"why\":" + Json(reason).dump();
        if (source) t += ",\"source\":" + Json(source).dump();
        if (can_sound) t += ",\"sound\":true";
        ok = ok && ws_send(fd, 1, t + "}");
    }
    // The browser's messages for up to ms: {"fps": N}, {"overlays": bool},
    // {"sound": bool}, {"key": true} (a key frame, now: its player starts over).
    bool pump(int ms) {
        ok = ok && ws_pump(fd, w, ms, [this](const std::string& m) {
            Json j;
            if (json_depth(m) > 4 || !Json::parse(m, j, nullptr, false) || !j.is_object()) return;
            if (j["fps"].is_number()) fps = (int)j["fps"].number();
            if (j.has("overlays")) overlays = j["overlays"].boolean(false);
            if (j.has("sound")) sound = j["sound"].boolean(false);
            if (j["key"].boolean(false)) key_asked = true;
        });
        if (fps < 1) fps = 1;
        if (fps > 30) fps = 30;
        return ok;
    }
    // One JPEG picture of the screen; when the next one is due.
    uint64_t picture() {
        uint64_t t0 = now_ms();
        std::string err;
        size_t n = 0;
        {
            PictureBuffer pic(true, 200);
            if (!pic) return now_ms() + 20;   // a screenshot is being taken
            if (take_picture(be, pic.data(), PictureBuffer::kSize, n, overlays, false, err)) {
                err.clear();
                std::string h = ws_head(2, n + 1) + '\x01';
                ok = ok && send_all(fd, h.data(), h.size());
                // In pieces: a browser that doesn't keep up isn't waited for
                // while a screenshot needs the buffer (it connects again).
                uint64_t sent_from = now_ms();
                for (size_t at = 0; ok && at < n;) {
                    size_t k = std::min<size_t>(n - at, 16 * 1024);
                    ok = send_all(fd, pic.data() + at, k);
                    at += k;
                    if (ok && at < n && PictureBuffer::wanted() && now_ms() - sent_from > kSlowPictureMs) {
                        srv.note("live picture: the browser is too slow, and a screenshot waits");
                        ok = false;
                    }
                }
                pictures++;
            }
        }
        if (!err.empty() && err != last_err) {
            srv.note("live picture: " + err);
            if (ok) ok = ws_send(fd, 1, "{\"error\":" + Json(err).dump() + "}");
        }
        last_err = err;
        return t0 + (err.empty() ? 1000u / (unsigned)fps : 1000u);   // a second after a failed one
    }
    // The start of an H.264 message of n bytes: [2][8 bytes of time][...].
    bool video_head(uint64_t ts, size_t n) {
        char h[9];
        h[0] = 2;
        for (int i = 0; i < 8; i++) h[1 + i] = (char)(ts >> (8 * i));
        std::string head = ws_head(2, n + 9) + std::string(h, 9);
        ok = ok && send_all(fd, head.data(), head.size());
        video_frames++;
        return ok;
    }
    // The start of a sound message of n bytes: [3][channels][rate][...].
    bool sound_head(uint32_t rate, uint32_t channels, size_t n) {
        char h[6] = {3, (char)channels, (char)rate, (char)(rate >> 8), (char)(rate >> 16), (char)(rate >> 24)};
        std::string head = ws_head(2, n + 6) + std::string(h, 6);
        ok = ok && send_all(fd, head.data(), head.size());
        return ok;
    }
};

void Server::live_video(int fd, const std::string& query) {
    uint32_t gen = ++video_gen_;
    Open open(live_video_open_, [this] { looked(); });
    LiveOut o(fd, be_, *this);
    int fps = atoi(query_param(query, "fps").c_str());
    if (fps > 0) o.fps = fps < 30 ? fps : 30;
    o.overlays = query_param(query, "overlays") == "1";
    o.sound = query_param(query, "sound") == "1";
    // video=h264: the game's video when there is one, JPEG pictures
    // otherwise. From Switch Frame Tap when it runs, else from the
    // console's recorder; never both, as Frame Tap takes the game's sound
    // from the recorder, and a second user of it crashes it.
    bool want = query_param(query, "video") == "h264";
    bool tap = want && be_.program_running(kFrameTapProgram);
    note(std::string("live picture: a browser is watching") +
         (tap ? " (the game's video from Switch Frame Tap)" : want ? " (the game's video when there is one)" : ""));
    o.can_sound = tap;
    if (tap) video_from_tap(o, gen);
    else video_from_recorder(o, gen, want && video_watch(true));
    if (!o.w.closed)
        ws_send(fd, 8, gen != video_gen_ ? close_payload(4000, "another browser is watching the live picture") : close_payload(1000, ""));
    note("live picture: stopped after " + std::to_string(o.pictures) + " pictures and " + std::to_string(o.video_frames) + " video frames" +
         (o.last_err.empty() ? std::string() : " (the last picture: " + o.last_err + ")"));
}

// The console's recorder (grc:d): 720p, 30 frames a second, read by the
// video thread; JPEG pictures while there is none.
void Server::video_from_recorder(LiveOut& o, uint32_t gen, bool h264) {
    if (h264) {
        // A moment for the game's video to start before the first picture.
        std::unique_lock<std::mutex> g(vid_mu_);
        vid_cv_.wait_for(g, std::chrono::milliseconds(2500), [&] { return !vid_q_.empty() || !vid_err_.empty(); });
    }
    while (o.ok && !stop_ && gen == video_gen_) {
        if (h264) {
            VFrame f;
            std::string why;
            bool have = false, stale;
            {
                std::unique_lock<std::mutex> g(vid_mu_);
                if (o.key_asked) {
                    // The browser's player starts over: from the next key frame.
                    o.key_asked = false;
                    vid_q_.clear();
                    vid_q_bytes_ = 0;
                    vid_need_key_ = true;
                }
                if (vid_q_.empty()) vid_cv_.wait_for(g, std::chrono::milliseconds(o.mode == "h264" ? 100 : 0));
                stale = !vid_last_ms_ || now_ms() - vid_last_ms_ > kVideoStaleMs;
                why = vid_err_;
                // Showing pictures meanwhile: the video starts again at a key frame.
                while (o.mode != "h264" && !vid_q_.empty() && !vid_q_.front().key) {
                    vid_q_bytes_ -= vid_q_.front().data.size();
                    vid_q_.pop_front();
                }
                if (!vid_q_.empty()) {
                    f = std::move(vid_q_.front());
                    vid_q_.pop_front();
                    vid_q_bytes_ -= f.data.size();
                    have = true;
                    if (f.key && !f.params) f.data = vid_params_ + f.data;
                    if (f.key && !f.params && vid_params_.empty()) {
                        // Without SPS and PPS the browser can't decode it.
                        have = false;
                        why = "the game's video can't be shown until the console restarts (its first pictures were missed)";
                        stale = true;
                    }
                }
            }
            if (have && (o.mode == "h264" || f.key)) {
                o.set_mode("h264", "", "the console's recorder");
                if (o.video_head(f.ts, f.data.size())) o.ok = send_all(o.fd, f.data.data(), f.data.size());
                o.pump(0);
                continue;
            }
            if (!stale && o.mode == "h264") {
                o.pump(0);
                continue;
            }
            // No game video (the HOME menu, a game that doesn't record, or
            // it stopped): JPEG pictures meanwhile.
            o.set_mode("jpeg", why.empty() ? "no game video right now" : why);
        } else {
            o.set_mode("jpeg", "");
        }
        uint64_t next = o.picture();
        // Until the next picture, the browser's messages (and, waiting for
        // the game's video, its frames).
        while (o.ok && !stop_ && gen == video_gen_) {
            uint64_t now = now_ms();
            if (now >= next) break;
            if (h264) {
                std::lock_guard<std::mutex> g(vid_mu_);
                if (!vid_q_.empty()) break;
            }
            o.pump((int)std::min<uint64_t>(next - now, 50));
        }
    }
    if (h264) video_watch(false);
}

// Switch Frame Tap (frame_tap.hpp): each packet goes on to the browser as it
// comes, a piece at a time, so a 1080p key frame never sits in this heap.
// JPEG pictures while it sends none (no game on the screen).
void Server::video_from_tap(LiveOut& o, uint32_t gen) {
    std::string addr;
    {
        std::lock_guard<std::mutex> g(cfg_mu_);
        addr = cfg_.frame_tap;
    }
    const std::string idle = "no game picture from Switch Frame Tap right now";
    FrameTap tap;
    std::string err, why = idle;
    uint64_t retry_at = 0, last_video = 0, asked = 0, next_pic = 0;
    uint32_t width = 0, height = 0;
    bool need_key = true;
    while (o.ok && !stop_ && gen == video_gen_) {
        uint64_t now = now_ms();
        if (tap.fd() < 0 && now >= retry_at) {
            if (tap.open(addr, err)) {
                note("live picture: connected to Switch Frame Tap");
                need_key = true;
                why = idle;
                next_pic = std::max(next_pic, now + 1000);   // its first key frame comes at once
            } else {
                if (why == idle) note("live picture: Switch Frame Tap: " + err);
                retry_at = now + 3000;
                why = "Switch Frame Tap is running, but not on the network: set its Connection to Network in its app, then restart the console";
            }
        }
        if (o.key_asked) {
            o.key_asked = false;
            need_key = true;
        }
        if (need_key && tap.fd() >= 0 && now - asked >= 1000 && tap.ask_key()) asked = now;
        bool live = last_video && now - last_video <= kVideoStaleMs;
        if (!live && now >= next_pic) {
            o.set_mode("jpeg", why);
            next_pic = o.picture();
        }
        now = now_ms();
        int wait = live ? 100 : (int)(next_pic > now ? std::min<uint64_t>(next_pic - now, 100) : 0);
        pollfd p[2] = {{o.fd, POLLIN, 0}, {tap.fd(), POLLIN, 0}};
        int n = poll(p, tap.fd() >= 0 ? 2 : 1, wait);
        if (n < 0 && errno != EINTR) break;
        if (n <= 0) continue;
        if (p[0].revents && !o.pump(0)) break;
        if (tap.fd() < 0 || !p[1].revents) continue;
        TapPacket pk;
        if (!tap.next(pk, err)) {
            note("live picture: Switch Frame Tap's stream ended (" + err + ")");
            tap.close();
            retry_at = now_ms() + 1000;
            last_video = 0;
            continue;
        }
        if (pk.video() && (pk.key() || !need_key)) {
            if (pk.width != width || pk.height != height) {
                width = pk.width;
                height = pk.height;
                note("live picture: the game's video from Switch Frame Tap, " + std::to_string(width) + "x" + std::to_string(height));
            }
            o.set_mode("h264", "", "Switch Frame Tap");
            uint64_t age = pk.age_us < 1000000 ? pk.age_us : 0;
            if (!o.video_head(now_us() - age, pk.length)) break;
            if (!tap.payload([&](const char* d, size_t k) { return send_all(o.fd, d, k); }, err)) {
                // A message cut short: the browser connects again.
                o.ok = false;
                break;
            }
            need_key = false;
            last_video = now_ms();
        } else if (pk.sound() && o.sound && pk.length > 0) {
            // The game's sound, as it comes, whatever the picture is doing.
            if (!o.sound_head(pk.width, pk.height, pk.length)) break;
            if (!tap.payload([&](const char* d, size_t k) { return send_all(o.fd, d, k); }, err)) {
                o.ok = false;
                break;
            }
        } else if (pk.status()) {
            std::string s;
            if (!tap.payload([&](const char* d, size_t k) { s.append(d, std::min(k, 1024 - s.size())); return true; }, err)) continue;
            std::string t = tap_status(s);
            why = t.empty() ? idle : "Switch Frame Tap: " + t;
        }
        // Unwanted sound, and pictures before the key frame asked for: dropped by next().
    }
}

}  // namespace ocnxd
