// backend_fake.cpp: see backend_fake.hpp.
#include "backend_fake.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <chrono>
#include <thread>

namespace ocnxd {

namespace {
// A 16x9 grey JPEG, so the screen route has something real to send.
const unsigned char kJpeg[] = {
#include "fake_screen.inc"
};
}

FakeBackend::FakeBackend() : main_(0x100000), heap_(0x400000) {
    for (size_t i = 0; i < main_.size(); i++) main_[i] = (uint8_t)(i * 31 + 7);
    uint32_t health = 100, timer = 0;
    float speed = 1.5f;
    memcpy(&heap_[kHealth - kHeap], &health, 4);
    memcpy(&heap_[kTimer - kHeap], &timer, 4);
    memcpy(&heap_[kSpeed - kHeap], &speed, 4);
    // A pointer in main to the heap's player record, as games have.
    uint64_t ptr = kHeap + 0x1200;
    memcpy(&main_[0x5000], &ptr, 8);
    apps_.push_back({0x0100000000010000ull, "Demo Quest", "OpenCodeNX", "1.2.0"});
    apps_.push_back({0x01000000000A0000ull, "Puzzle Garden", "OpenCodeNX", "2.0.1"});
    screen_.assign((const char*)kJpeg, sizeof kJpeg);
}

void FakeBackend::log(const std::string& s) { events_.push_back({clock_, s}); }

std::vector<FakeBackend::Event> FakeBackend::events() { std::lock_guard<std::mutex> g(mu_); return events_; }
void FakeBackend::clear_events() { std::lock_guard<std::mutex> g(mu_); events_.clear(); }

void FakeBackend::game_tick() {
    std::lock_guard<std::mutex> g(mu_);
    uint32_t health, timer;
    memcpy(&health, &heap_[kHealth - kHeap], 4);
    memcpy(&timer, &heap_[kTimer - kHeap], 4);
    health -= 7;
    timer += 1;
    if (frozen_.count(kHealth)) memcpy(&health, &frozen_[kHealth].value, 4);
    memcpy(&heap_[kHealth - kHeap], &health, 4);
    memcpy(&heap_[kTimer - kHeap], &timer, 4);
}

void FakeBackend::set_player(std::vector<std::pair<uint64_t, PadState>> script) {
    std::lock_guard<std::mutex> g(mu_);
    player_ = std::move(script);
    player_t0_ = clock_;
}

void FakeBackend::set_player_touch(std::vector<std::pair<uint64_t, std::vector<TouchPoint>>> script) {
    std::lock_guard<std::mutex> g(mu_);
    player_touch_ = std::move(script);
}

bool FakeBackend::touch_read(std::vector<TouchPoint>& out, std::string&) {
    std::lock_guard<std::mutex> g(mu_);
    out.clear();
    uint64_t t = clock_ - player_t0_;
    for (auto& e : player_touch_)
        if (e.first <= t) out = e.second;
    return true;
}

Json FakeBackend::info() {
    Json j = Json::object();
    j["firmware"] = "19.0.1";
    j["atmosphere"] = true;
    j["simulated"] = true;
    Json f = Json::object();
    f["screen"] = true;
    f["controller"] = true;
    f["memory"] = true;
    f["apps"] = true;
    j["features"] = f;
    return j;
}

bool FakeBackend::screen_jpeg(char* buf, size_t cap, size_t& size, bool overlays, std::string& err) {
    std::lock_guard<std::mutex> g(mu_);
    const std::string& now = plain_set_ && !overlays ? plain_ : screen_;
    if (now.empty()) { err = "the screenshot failed (2206-0112, 0xe0ce)"; return false; }
    if (now.size() > cap) { err = "the picture is bigger than its buffer"; return false; }
    memcpy(buf, now.data(), now.size());
    size = now.size();
    return true;
}

bool FakeBackend::pad_set(const PadState& s, std::string& err) {
    std::lock_guard<std::mutex> g(mu_);
    if (!attached_) pad_dropped = false;
    if (pad_dropped) { err = "setting the controller failed (2202-3602, 0x1c24ca)"; return false; }
    attached_ = true;
    char b[96];
    snprintf(b, sizeof b, " %d %d %d %d", s.lx, s.ly, s.rx, s.ry);
    log("pad " + (s.buttons ? button_names(s.buttons) : std::string("-")) + b);
    if (picker_ && (s.buttons & BTN_A) && clock_ - picker_since_ >= 1000) {
        picker_ = false;
        log("picker closed");
    }
    uint64_t down = s.buttons & ~pad_was_;
    pad_was_ = s.buttons;
    if (running_ && !picker_) {
        if (down & BTN_HOME) {
            asks_ = false;
            if (game_front) game_front = false, on_icon_ = true;
            else if (menu_elsewhere) menu_elsewhere = false, on_icon_ = false;   // out of the settings, say
            else game_front = true;
        } else if (game_front) {
            if (down) game_presses++;
        } else if (down & BTN_X) {
            asks_ = on_icon_;
        } else if ((down & BTN_A) && asks_) {
            asks_ = false;
            if (!app_stays) running_ = false, game_front = true, log("closed from the HOME menu");
        } else if (down & BTN_B) {
            asks_ = false;
        }
    }
    return true;
}

void FakeBackend::pad_detach() {
    std::lock_guard<std::mutex> g(mu_);
    if (attached_) log("detach");
    attached_ = false;
}

bool FakeBackend::pad_attached() { std::lock_guard<std::mutex> g(mu_); return attached_; }

bool FakeBackend::pad_read(PadState& out, std::string&) {
    std::lock_guard<std::mutex> g(mu_);
    out = PadState();
    uint64_t t = clock_ - player_t0_;
    for (auto& e : player_)
        if (e.first <= t) out = e.second;
    return true;
}

bool FakeBackend::touch_set(const std::vector<TouchPoint>& pts, std::string&) {
    std::lock_guard<std::mutex> g(mu_);
    if (pts.empty()) log("touch -");
    else log("touch " + std::to_string(pts[0].x) + "," + std::to_string(pts[0].y));
    return true;
}

bool FakeBackend::keys_set(uint64_t mods, const std::vector<uint8_t>& keys, std::string&) {
    std::lock_guard<std::mutex> g(mu_);
    std::string s = "keys " + std::to_string(mods);
    for (size_t i = 0; i < keys.size(); i++) s += (i ? "," : " ") + std::to_string(keys[i]);
    log(s);
    return true;
}

void FakeBackend::set_video(std::vector<std::string> pieces, int ms) {
    std::lock_guard<std::mutex> g(mu_);
    video_ = std::move(pieces);
    video_at_ = 0;
    video_ms_ = ms;
}

std::vector<std::string> FakeBackend::split_access_units(const std::string& s) {
    std::vector<std::string> out;
    std::string cur;
    bool vcl = false;
    nal_units(s.data(), s.size(), [&](int type, size_t a, size_t b) {
        bool slice = type == 1 || type == 5;
        bool first_slice = slice && b > a + 1 && ((unsigned char)s[a + 1] & 0x80);
        if (vcl && (type == 9 || type == 6 || type == 7 || type == 8 || first_slice)) {
            out.push_back(cur);
            cur.clear();
            vcl = false;
        }
        cur += std::string("\0\0\0\1", 4) + s.substr(a, b - a);
        if (slice) vcl = true;
    });
    if (!cur.empty()) out.push_back(cur);
    return out;
}

bool FakeBackend::video_open(const std::string&, std::string& err) {
    std::lock_guard<std::mutex> g(mu_);
    if (video_.empty()) { err = "no game is recording video"; return false; }
    video_opens++;
    return true;
}

bool FakeBackend::video_read(char* buf, size_t cap, size_t& size, uint64_t& ts, std::string& err) {
    std::string piece;
    int ms;
    {
        std::lock_guard<std::mutex> g(mu_);
        if (video_.empty()) { err = "no game is recording video"; return false; }
        piece = video_[video_at_++ % video_.size()];
        ms = video_ms_;
        ts = (video_ts_ += 33333);
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(ms));   // as the game makes them
    if (piece.size() > cap) { err = "a piece of video over the buffer"; return false; }
    memcpy(buf, piece.data(), piece.size());
    size = piece.size();
    return true;
}

void FakeBackend::sleep_ms(int ms) {
    if (int r = real_per_ms.load()) std::this_thread::sleep_for(std::chrono::milliseconds(std::max(1, ms / r)));
    std::lock_guard<std::mutex> g(mu_);
    clock_ += (uint64_t)ms;
}
uint64_t FakeBackend::now_ms() { std::lock_guard<std::mutex> g(mu_); return clock_; }

bool FakeBackend::process(ProcInfo& p, std::string& err) {
    std::lock_guard<std::mutex> g(mu_);
    if (!running_) { err = "no game is running"; return false; }
    p = ProcInfo();
    p.pid = 0x55;
    p.program_id = 0x0100000000010000ull;
    for (int i = 0; i < 32; i++) p.build_id[i] = (uint8_t)(i < 8 ? 0xA0 + i : 0);
    p.main_base = kMain; p.main_size = main_.size();
    p.heap_base = kHeap; p.heap_size = heap_.size();
    p.alias_base = 0x40000000; p.alias_size = 0x10000000;
    p.aslr_base = kMain; p.aslr_size = 0x7FF8000000ull;
    return true;
}

bool FakeBackend::regions(std::vector<MemRegion>& out, std::string& err) {
    std::lock_guard<std::mutex> g(mu_);
    if (!running_) { err = "no game is running"; return false; }
    out.clear();
    out.push_back({kMain, 0x80000, 3, 5});             // .text
    out.push_back({kMain + 0x80000, 0x80000, 4, 3});   // .data
    out.push_back({kHeap, heap_.size(), 5, 3});
    return true;
}

bool FakeBackend::read(uint64_t a, void* buf, size_t n, std::string& err) {
    std::lock_guard<std::mutex> g(mu_);
    if (!running_) { err = "no game is running"; return false; }
    if (a >= kMain && a + n <= kMain + main_.size()) { memcpy(buf, &main_[a - kMain], n); return true; }
    if (a >= kHeap && a + n <= kHeap + heap_.size()) { memcpy(buf, &heap_[a - kHeap], n); return true; }
    char b[64];
    snprintf(b, sizeof b, "0x%llx isn't mapped in the game", (unsigned long long)a);
    err = b;
    return false;
}

bool FakeBackend::write(uint64_t a, const void* buf, size_t n, std::string& err) {
    std::lock_guard<std::mutex> g(mu_);
    if (!running_) { err = "no game is running"; return false; }
    if (a >= kMain + 0x80000 && a + n <= kMain + main_.size()) { memcpy(&main_[a - kMain], buf, n); return true; }
    if (a >= kHeap && a + n <= kHeap + heap_.size()) {
        memcpy(&heap_[a - kHeap], buf, n);
        for (auto& f : frozen_)
            if (f.first >= a && f.first < a + n) memcpy(&heap_[f.first - kHeap], &f.second.value, f.second.width);
        return true;
    }
    char b[64];
    snprintf(b, sizeof b, "0x%llx isn't writable", (unsigned long long)a);
    err = b;
    return false;
}

bool FakeBackend::pause(bool p, std::string&) { std::lock_guard<std::mutex> g(mu_); paused_ = p; log(p ? "pause" : "resume"); return true; }

bool FakeBackend::freeze(uint64_t a, int width, uint64_t& value, std::string& err) {
    if (width != 1 && width != 2 && width != 4 && width != 8) { err = "width is 1, 2, 4 or 8"; return false; }
    value = 0;
    if (!read(a, &value, width, err)) return false;
    std::lock_guard<std::mutex> g(mu_);
    frozen_[a] = {a, value, width};
    return true;
}

bool FakeBackend::unfreeze(uint64_t a, std::string& err) {
    std::lock_guard<std::mutex> g(mu_);
    if (!frozen_.erase(a)) { err = "that address isn't frozen"; return false; }
    return true;
}

bool FakeBackend::frozen(std::vector<Frozen>& out, std::string&) {
    std::lock_guard<std::mutex> g(mu_);
    out.clear();
    for (auto& f : frozen_) out.push_back(f.second);
    return true;
}

bool FakeBackend::cheats(std::vector<Cheat>& out, std::string&) { std::lock_guard<std::mutex> g(mu_); out = cheats_; return true; }

bool FakeBackend::cheat_add(const Cheat& c, bool master, uint32_t& id, std::string&) {
    std::lock_guard<std::mutex> g(mu_);
    Cheat n = c;
    n.id = master ? 0 : next_cheat_++;
    n.enabled = true;
    if (master)
        for (auto it = cheats_.begin(); it != cheats_.end(); ++it)
            if (it->id == 0) { cheats_.erase(it); break; }
    cheats_.push_back(n);
    id = n.id;
    return true;
}

bool FakeBackend::cheat_toggle(uint32_t id, std::string& err) {
    std::lock_guard<std::mutex> g(mu_);
    for (auto& c : cheats_)
        if (c.id == id) { c.enabled = !c.enabled; return true; }
    err = "no cheat " + std::to_string(id);
    return false;
}

bool FakeBackend::cheat_remove(uint32_t id, std::string& err) {
    std::lock_guard<std::mutex> g(mu_);
    for (auto it = cheats_.begin(); it != cheats_.end(); ++it)
        if (it->id == id) { cheats_.erase(it); return true; }
    err = "no cheat " + std::to_string(id);
    return false;
}

bool FakeBackend::apps(std::vector<AppInfo>& out, std::string&) { std::lock_guard<std::mutex> g(mu_); out = apps_; return true; }

bool FakeBackend::running(uint64_t& prog, uint64_t& pid, std::string&) {
    std::lock_guard<std::mutex> g(mu_);
    prog = running_ ? 0x0100000000010000ull : 0;
    pid = running_ ? 0x55 : 0;
    return true;
}

bool FakeBackend::users(std::vector<UserInfo>& out, int& last, std::string&) {
    out = {{"0123456789abcdef0123456789abcdef", "Ann"}, {"fedcba9876543210fedcba9876543210", "Bo"},
           {"00112233445566778899aabbccddeeff", "Cy"}};
    last = 1;
    return true;
}

bool FakeBackend::program_start(uint64_t program_id, std::string& err) {
    if (on_start) return on_start(program_id, err);
    err = "no such program";
    return false;
}

bool FakeBackend::program_stop(uint64_t program_id) {
    if (on_stop) on_stop(program_id);
    return true;
}

bool FakeBackend::program_running(uint64_t program_id) {
    if (is_running && program_id != kPlayerSelect && program_id != 0x0100000000010000ull) return is_running(program_id);
    std::lock_guard<std::mutex> g(mu_);
    if (program_id == kPlayerSelect) return picker_;
    return running_ && program_id == 0x0100000000010000ull;
}

bool FakeBackend::app_kill(std::string&) { std::lock_guard<std::mutex> g(mu_); running_ = false; log("killed"); return true; }

bool FakeBackend::app_remove(uint64_t id, std::string& err) {
    std::lock_guard<std::mutex> g(mu_);
    for (auto it = apps_.begin(); it != apps_.end(); ++it)
        if (it->id == id) { apps_.erase(it); log("remove"); return true; }
    err = "no app with that id";
    return false;
}

Backend* fake_backend() { return new FakeBackend(); }

}  // namespace ocnxd
