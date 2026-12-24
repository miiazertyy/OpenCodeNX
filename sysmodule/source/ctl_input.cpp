// ctl_input.cpp: button names, the keyboard map, and input sequences.
#include "ctl.hpp"

#include <cmath>
#include <cstring>

namespace ocnxd {

namespace {

struct Name { const char* name; uint64_t bit; };
const Name kButtons[] = {
    {"A", BTN_A}, {"B", BTN_B}, {"X", BTN_X}, {"Y", BTN_Y},
    {"LSTICK", BTN_LSTICK}, {"RSTICK", BTN_RSTICK}, {"L", BTN_L}, {"R", BTN_R},
    {"ZL", BTN_ZL}, {"ZR", BTN_ZR}, {"PLUS", BTN_PLUS}, {"MINUS", BTN_MINUS},
    {"LEFT", BTN_LEFT}, {"UP", BTN_UP}, {"RIGHT", BTN_RIGHT}, {"DOWN", BTN_DOWN},
    {"HOME", BTN_HOME}, {"CAPTURE", BTN_CAPTURE},
};

std::string upper(std::string s) {
    for (auto& c : s) if (c >= 'a' && c <= 'z') c = (char)(c - 32);
    return s;
}

constexpr uint64_t kShiftMod = 1ull << 1;   // HidKeyboardModifier_Shift
constexpr uint8_t kLeftShift = 0xE1;
constexpr int kMaxMs = 120000;              // one request presses for two minutes at most
constexpr int kMaxSteps = 20000;
constexpr int kAttachMs = 500;             // for a new controller to be seen
constexpr int kTapMs = 80;                 // a tap that plugged it in, to be seen too
constexpr uint64_t kJustNowMs = 10000;     // used just now, when the app on the screen changes
constexpr size_t kMaxUses = 8;

std::string name_of(const std::string& who) {
    return who == kLiveUser ? "the browser" : who == kPickUser ? "the user picker" : who == kMacroUser ? "a macro" : who == kCloseUser ? "closing the app" : who.empty() ? "a request" : "the agent";
}

int clamp_axis(double v) {
    // -1..1 as a fraction of the stick's range; bigger numbers are raw units.
    double r = std::fabs(v) <= 1.0 ? v * 32767.0 : v;
    if (r > 32767) r = 32767;
    if (r < -32767) r = -32767;
    return (int)std::lround(r);
}

bool buttons_of(const Json& v, uint64_t& out, std::string& err) {
    out = 0;
    auto one = [&](const std::string& s) {
        // "A+B" works too.
        size_t i = 0;
        while (i <= s.size()) {
            size_t j = s.find('+', i);
            if (j == std::string::npos) j = s.size();
            std::string n = s.substr(i, j - i);
            uint64_t b;
            if (!button_bit(n, b)) { err = "unknown button \"" + n + "\" (A B X Y L R ZL ZR PLUS MINUS UP DOWN LEFT RIGHT LSTICK RSTICK HOME CAPTURE)"; return false; }
            out |= b;
            i = j + 1;
        }
        return true;
    };
    if (v.is_string()) return one(v.string_ref());
    if (v.is_array()) {
        for (size_t i = 0; i < v.size(); i++) {
            if (!v[i].is_string()) { err = "buttons are names like \"A\""; return false; }
            if (!one(v[i].string_ref())) return false;
        }
        return true;
    }
    err = "buttons are a name or a list of names";
    return false;
}

int ms_of(const Json& s, const char* key, int def) {
    const Json& v = s[key];
    if (!v.is_number()) return def;
    double d = v.number();
    if (d < 0) d = 0;
    if (d > kMaxMs) d = kMaxMs;
    return (int)d;
}

bool point_of(const Json& v, TouchPoint& p) {
    if (!v.is_array() || v.size() != 2 || !v[0].is_number() || !v[1].is_number()) return false;
    double x = v[0].number(), y = v[1].number();
    if (x < 0 || y < 0 || x > 1279 || y > 719) return false;
    p.x = (int32_t)x;
    p.y = (int32_t)y;
    return true;
}

}  // namespace

bool button_bit(const std::string& name, uint64_t& bit) {
    std::string n = upper(name);
    if (n == "+" ) n = "PLUS";
    if (n == "-") n = "MINUS";
    if (n == "DLEFT" || n == "DPAD_LEFT") n = "LEFT";
    if (n == "DRIGHT" || n == "DPAD_RIGHT") n = "RIGHT";
    if (n == "DUP" || n == "DPAD_UP") n = "UP";
    if (n == "DDOWN" || n == "DPAD_DOWN") n = "DOWN";
    if (n == "L3" || n == "LS") n = "LSTICK";
    if (n == "R3" || n == "RS") n = "RSTICK";
    if (n == "START") n = "PLUS";
    if (n == "SELECT") n = "MINUS";
    for (const auto& b : kButtons)
        if (n == b.name) { bit = b.bit; return true; }
    return false;
}

std::string button_names(uint64_t buttons) {
    std::string s;
    for (const auto& b : kButtons)
        if (buttons & b.bit) { if (!s.empty()) s += "+"; s += b.name; }
    return s;
}

bool key_for_char(uint32_t ch, uint8_t& key, bool& shift) {
    shift = false;
    if (ch >= 'a' && ch <= 'z') { key = (uint8_t)(4 + ch - 'a'); return true; }
    if (ch >= 'A' && ch <= 'Z') { key = (uint8_t)(4 + ch - 'A'); shift = true; return true; }
    if (ch >= '1' && ch <= '9') { key = (uint8_t)(30 + ch - '1'); return true; }
    if (ch == '0') { key = 39; return true; }
    static const char* plain = "\n\x1b\b\t -=[]\\#;'`,./";
    static const uint8_t pk[] = {40, 41, 42, 43, 44, 45, 46, 47, 48, 49, 50, 51, 52, 53, 54, 55, 56};
    for (int i = 0; plain[i]; i++)
        if ((uint32_t)(unsigned char)plain[i] == ch) { key = pk[i]; return true; }
    if (ch == '\r') { key = 40; return true; }
    static const char* shifted = "!@#$%^&*()_+{}|:\"~<>?";
    static const uint8_t sk[] = {30, 31, 32, 33, 34, 35, 36, 37, 38, 39, 45, 46, 47, 48, 49, 51, 52, 53, 54, 55, 56};
    for (int i = 0; shifted[i]; i++)
        if ((uint32_t)(unsigned char)shifted[i] == ch) { key = sk[i]; shift = true; return true; }
    return false;
}

bool key_for_name(const std::string& name, uint8_t& key) {
    std::string n = upper(name);
    struct K { const char* n; uint8_t k; };
    static const K keys[] = {
        {"ENTER", 40}, {"RETURN", 40}, {"ESCAPE", 41}, {"ESC", 41}, {"BACKSPACE", 42},
        {"TAB", 43}, {"SPACE", 44}, {"DELETE", 76}, {"HOME", 74}, {"END", 77},
        {"PAGEUP", 75}, {"PAGEDOWN", 78}, {"RIGHT", 79}, {"LEFT", 80}, {"DOWN", 81}, {"UP", 82},
        {"F1", 58}, {"F2", 59}, {"F3", 60}, {"F4", 61}, {"F5", 62}, {"F6", 63},
        {"F7", 64}, {"F8", 65}, {"F9", 66}, {"F10", 67}, {"F11", 68}, {"F12", 69},
    };
    for (const auto& k : keys)
        if (n == k.n) { key = k.k; return true; }
    if (name.size() == 1) {
        bool shift;
        return key_for_char((unsigned char)name[0], key, shift);
    }
    return false;
}

bool Input::check(const Json& steps, std::string& err, int depth) {
    if (!steps.is_array()) { err = "steps are a list"; return false; }
    if (depth > 4) { err = "repeat goes 4 levels deep at most"; return false; }
    for (size_t i = 0; i < steps.size(); i++)
        if (!check_one(steps[i], i, err, depth)) return false;
    return true;
}

bool Input::check_one(const Json& s, size_t i, std::string& err, int depth) {
    {
        std::string where = "step " + std::to_string(i + 1) + ": ";
        if (!s.is_object()) { err = where + "each step is an object"; return false; }
        uint64_t b;
        TouchPoint p;
        if (s.has("press")) { if (!buttons_of(s["press"], b, err)) { err = where + err; return false; } }
        else if (s.has("hold")) { if (!buttons_of(s["hold"], b, err)) { err = where + err; return false; } }
        else if (s.has("release")) {
            if (!(s["release"].is_string() && upper(s["release"].string_ref()) == "ALL") && !buttons_of(s["release"], b, err)) { err = where + err; return false; }
        } else if (s.has("stick")) {
            std::string w = s["stick"].is_string() ? upper(s["stick"].string_ref()) : "";
            if (w != "LEFT" && w != "RIGHT" && w != "L" && w != "R") { err = where + "stick is \"left\" or \"right\""; return false; }
            if (!s["x"].is_number() && !s["y"].is_number()) { err = where + "a stick step needs x and y (-1 to 1)"; return false; }
        } else if (s.has("set")) {
            const Json& v = s["set"];
            if (!v.is_object()) { err = where + "set is an object"; return false; }
            if (v.has("buttons") && !buttons_of(v["buttons"], b, err)) { err = where + err; return false; }
            if (v.has("touch") && !point_of(v["touch"], p)) { err = where + "set's touch is [x, y] on the 1280x720 screen"; return false; }
        } else if (s.has("wait")) {
            if (!s["wait"].is_number()) { err = where + "wait is milliseconds"; return false; }
        } else if (s.has("touch")) {
            if (!point_of(s["touch"], p)) { err = where + "touch is [x, y] on the 1280x720 screen"; return false; }
        } else if (s.has("swipe")) {
            const Json& v = s["swipe"];
            if (!v.is_array() || v.size() < 2) { err = where + "swipe is a list of two or more [x, y] points"; return false; }
            for (size_t k = 0; k < v.size(); k++)
                if (!point_of(v[k], p)) { err = where + "swipe points are [x, y] on the 1280x720 screen"; return false; }
        } else if (s.has("type")) {
            if (!s["type"].is_string()) { err = where + "type is text"; return false; }
            const std::string& t = s["type"].string_ref();
            for (size_t k = 0; k < t.size(); k++) {
                uint8_t key; bool sh;
                if (!key_for_char((unsigned char)t[k], key, sh)) { err = where + "type takes ASCII text (letters, digits, punctuation, spaces, newlines)"; return false; }
            }
        } else if (s.has("key")) {
            uint8_t key;
            if (!s["key"].is_string() || !key_for_name(s["key"].string_ref(), key)) { err = where + "unknown key (Enter, Escape, Backspace, Tab, Space, Delete, arrows, F1-F12 or one character)"; return false; }
        } else if (s.has("repeat")) {
            if (!s["repeat"].is_number() || s["repeat"].number() < 1 || s["repeat"].number() > 1000) { err = where + "repeat is 1 to 1000"; return false; }
            if (!check(s["steps"], err, depth + 1)) { err = where + err; return false; }
        } else {
            err = where + "a step is one of press, hold, release, stick, set, wait, touch, swipe, type, key, repeat";
            return false;
        }
    }
    return true;
}

bool Input::wait(int ms) {
    while (ms > 0) {
        if (cancel_) return false;
        int d = ms > 10 ? 10 : ms;
        be_.sleep_ms(d);
        ms -= d;
        elapsed_ += d;
        if (elapsed_ > kMaxMs) return false;
    }
    return !cancel_;
}

bool Input::pad_send(std::string& err) {
    if (be_.pad_set(pad_, err)) return true;
    // The console dropped the controller it had (it does when what's on the
    // screen changes), and refuses its old handle from then on: a new one.
    std::string first = err;
    be_.pad_detach();
    be_.sleep_ms(100);
    if (!be_.pad_set(PadState(), err)) return false;
    if (note) note("virtual controller: plugged in again (" + first + ")");
    be_.sleep_ms(kAttachMs);
    return pad_ == PadState() || be_.pad_set(pad_, err);
}

bool Input::apply(std::string& err) {
    if (!be_.pad_attached()) {
        // Nothing to press: it isn't plugged in for that.
        if (pad_ == PadState()) return true;
        // A controller that was just plugged in: the console takes a moment
        // to see it, and a press sent at once only wakes it up.
        if (!be_.pad_set(PadState(), err)) return false;
        if (note) note("virtual controller: plugged in for " + name_of(by_));
        be_.sleep_ms(kAttachMs);
    }
    return pad_send(err);
}

void Input::use(const std::string& who, int ms) {
    std::lock_guard<std::mutex> g(use_mu_);
    uint64_t now = be_.now_ms();
    for (auto& u : uses_)
        if (u.who == who) {
            u.seen = now;
            u.until = now + (uint64_t)(u.asked ? std::max(ms, kKeepAskedMs) : ms);
            return;
        }
    if (uses_.size() >= kMaxUses) uses_.erase(uses_.begin());
    Use u;
    u.who = who;
    u.seen = now;
    u.until = now + (uint64_t)ms;
    uses_.push_back(std::move(u));
}

// A button that stays down keeps the controller in use when a person holds
// it (the live controller lets go by itself when its browser goes quiet) or
// when a request that named nobody left it so. A session's goes with it.
bool Input::holds(const Use& u) const { return down() && u.who == by_ && (u.who.empty() || u.who == kLiveUser); }

void Input::let_go() {
    std::string err;
    if (pad_ != PadState()) {
        pad_ = PadState();
        if (be_.pad_attached()) be_.pad_set(pad_, err);
    }
    if (touching_) {
        touching_ = false;
        be_.touch_set({}, err);
    }
}

void Input::settle() {
    std::unique_lock<std::mutex> run(run_mu_, std::try_to_lock);
    if (!run.owns_lock()) return;   // steps are running
    bool none, held = false;
    std::string why;
    {
        std::lock_guard<std::mutex> g(use_mu_);
        uint64_t now = be_.now_ms();
        for (size_t i = 0; i < uses_.size();) {
            if (now >= uses_[i].until && !holds(uses_[i])) {
                why_ = name_of(uses_[i].who) + " stopped using it";
                uses_.erase(uses_.begin() + (long)i);
                continue;
            }
            if (uses_[i].who == by_) held = true;
            i++;
        }
        none = uses_.empty();
        why = why_;
    }
    if (down() && !held) let_go();
    if (!none || !be_.pad_attached()) return;
    be_.pad_detach();
    if (note) note("virtual controller: unplugged" + (why.empty() ? std::string() : " (" + why + ")"));
}

bool Input::plug(const std::string& who, int ms, std::string& err) {
    std::lock_guard<std::mutex> run(run_mu_);
    if (!be_.pad_attached()) {
        if (!be_.pad_set(PadState(), err)) return false;
        if (note) note("virtual controller: plugged in, " + name_of(who) + " asked for it to stay");
        be_.sleep_ms(kAttachMs);
    }
    use(who, ms);
    std::lock_guard<std::mutex> g(use_mu_);
    for (auto& u : uses_)
        if (u.who == who) {
            u.asked = true;
            u.until = u.seen + (uint64_t)ms;
        }
    return true;
}

void Input::leave(const std::string& who, int ms) {
    std::lock_guard<std::mutex> g(use_mu_);
    uint64_t t = be_.now_ms() + (uint64_t)ms;
    for (auto& u : uses_)
        if (u.who == who && !u.asked && u.until > t) u.until = t;
}

void Input::done(const std::string& who, bool off) {
    bool stop;
    {
        std::lock_guard<std::mutex> g(use_mu_);
        stop = busy_ && running_ == who;
        // Set in here, so it can't reach the steps of whoever comes next
        // (play() starts with use(), then clears it).
        if (stop) cancel_ = true;
        for (size_t i = 0; i < uses_.size(); i++)
            if (uses_[i].who == who && (off || !uses_[i].asked)) {
                why_ = name_of(who) + " is done with it";
                uses_.erase(uses_.begin() + (long)i);
                break;
            }
    }
    {
        // Its own steps stop at once; someone else's are left alone.
        std::unique_lock<std::mutex> run(run_mu_, std::defer_lock);
        if (stop) {
            run.lock();
            cancel_ = false;
        } else if (!run.try_lock()) {
            return;   // settle() sees to the rest once they end
        }
        if (by_ == who) let_go();
    }
    settle();
}

void Input::app_changed() {
    std::unique_lock<std::mutex> run(run_mu_, std::try_to_lock);
    if (!run.owns_lock()) return;   // steps are running: used right now
    {
        std::lock_guard<std::mutex> g(use_mu_);
        uint64_t now = be_.now_ms();
        for (auto& u : uses_)
            if (!u.asked && now - u.seen > kJustNowMs && !holds(u)) u.until = now;
    }
    run.unlock();
    settle();
}

std::string Input::users() {
    std::lock_guard<std::mutex> g(use_mu_);
    std::string s;
    for (const auto& u : uses_) {
        std::string n = name_of(u.who);
        if (s.find(n) == std::string::npos) s += (s.empty() ? "" : ", ") + n;
    }
    return s;
}

bool Input::step(const Json& s, std::string& err, int depth) {
    if (cancel_) { err = "stopped"; return false; }
    if (++pressed_ > kMaxSteps) { err = "too many steps (20000 at most)"; return false; }
    uint64_t b = 0;
    if (s.has("press")) {
        buttons_of(s["press"], b, err);
        pad_.buttons |= b;
        if (!apply(err)) return false;
        if (!wait(ms_of(s, "ms", 100))) { err = "stopped"; return false; }
        pad_.buttons &= ~b;
        if (!apply(err)) return false;
        if (!wait(ms_of(s, "gap", 60))) { err = "stopped"; return false; }
        return true;
    }
    if (s.has("hold")) {
        buttons_of(s["hold"], b, err);
        pad_.buttons |= b;
        if (!apply(err)) return false;
        return wait(ms_of(s, "ms", 0)) || (err = "stopped", false);
    }
    if (s.has("release")) {
        if (s["release"].is_string() && upper(s["release"].string_ref()) == "ALL") pad_ = PadState();
        else { buttons_of(s["release"], b, err); pad_.buttons &= ~b; }
        if (!apply(err)) return false;
        return wait(ms_of(s, "ms", 0)) || (err = "stopped", false);
    }
    if (s.has("stick")) {
        std::string w = upper(s["stick"].string_ref());
        bool left = w == "LEFT" || w == "L";
        int x = clamp_axis(s["x"].is_number() ? s["x"].number() : 0);
        int y = clamp_axis(s["y"].is_number() ? s["y"].number() : 0);
        (left ? pad_.lx : pad_.rx) = x;
        (left ? pad_.ly : pad_.ry) = y;
        if (!apply(err)) return false;
        if (s["ms"].is_number()) {
            if (!wait(ms_of(s, "ms", 0))) { err = "stopped"; return false; }
            (left ? pad_.lx : pad_.rx) = 0;
            (left ? pad_.ly : pad_.ry) = 0;
            if (!apply(err)) return false;
        }
        return true;
    }
    if (s.has("set")) {
        const Json& v = s["set"];
        PadState p;
        if (v.has("buttons")) buttons_of(v["buttons"], p.buttons, err);
        auto axis = [](const Json& a, int i) { return a.is_array() && a.size() == 2 && a[i].is_number() ? clamp_axis(a[i].number()) : 0; };
        p.lx = axis(v["left"], 0); p.ly = axis(v["left"], 1);
        p.rx = axis(v["right"], 0); p.ry = axis(v["right"], 1);
        pad_ = p;
        if (!apply(err)) return false;
        // A finger on the screen until a "set" without one (recordings).
        if (v.has("touch")) {
            TouchPoint t;
            point_of(v["touch"], t);
            if (!be_.touch_set({t}, err)) return false;
            touching_ = true;
        } else if (touching_) {
            touching_ = false;
            if (!be_.touch_set({}, err)) return false;
        }
        return true;
    }
    if (s.has("wait")) {
        if (!wait(ms_of(s, "wait", 0))) { err = "stopped"; return false; }
        return true;
    }
    if (s.has("touch") || s.has("swipe")) {
        std::vector<TouchPoint> path;
        TouchPoint p;
        if (s.has("touch")) { point_of(s["touch"], p); path.push_back(p); }
        else for (size_t k = 0; k < s["swipe"].size(); k++) { point_of(s["swipe"][k], p); path.push_back(p); }
        int ms = ms_of(s, "ms", s.has("touch") ? 100 : 300);
        if (path.size() == 1) {
            if (!be_.touch_set(path, err)) return false;
            bool ok = wait(ms);
            be_.touch_set({}, err);
            if (!ok) { err = "stopped"; return false; }
        } else {
            // Moves along the path a frame at a time.
            int frames = ms / 16;
            if (frames < (int)path.size()) frames = (int)path.size();
            for (int f = 0; f <= frames; f++) {
                double t = (double)f / frames * (path.size() - 1);
                size_t i = (size_t)t;
                if (i >= path.size() - 1) i = path.size() - 2;
                double u = t - i;
                TouchPoint q;
                q.x = (int32_t)std::lround(path[i].x + (path[i + 1].x - path[i].x) * u);
                q.y = (int32_t)std::lround(path[i].y + (path[i + 1].y - path[i].y) * u);
                if (!be_.touch_set({q}, err)) return false;
                if (!wait(16)) { be_.touch_set({}, err); err = "stopped"; return false; }
            }
            be_.touch_set({}, err);
        }
        return wait(ms_of(s, "gap", 60)) || (err = "stopped", false);
    }
    if (s.has("type") || s.has("key")) {
        std::vector<std::pair<uint8_t, bool>> seq;
        if (s.has("type")) {
            const std::string& t = s["type"].string_ref();
            for (size_t k = 0; k < t.size(); k++) {
                uint8_t key; bool sh;
                key_for_char((unsigned char)t[k], key, sh);
                seq.push_back({key, sh});
            }
        } else {
            uint8_t key;
            key_for_name(s["key"].string_ref(), key);
            bool sh = false;
            if (s["key"].string_ref().size() == 1) { uint8_t k2; key_for_char((unsigned char)s["key"].string_ref()[0], k2, sh); }
            seq.push_back({key, sh});
        }
        int hold = ms_of(s, "ms", 40);
        for (auto& k : seq) {
            std::vector<uint8_t> keys{k.first};
            if (k.second) keys.push_back(kLeftShift);
            if (!be_.keys_set(k.second ? kShiftMod : 0, keys, err)) return false;
            bool ok = wait(hold);
            be_.keys_set(0, {}, err);
            if (!ok || !wait(hold)) { err = "stopped"; return false; }
        }
        return true;
    }
    if (s.has("repeat")) {
        int n = (int)s["repeat"].number();
        for (int r = 0; r < n; r++) {
            const Json& sub = s["steps"];
            for (size_t i = 0; i < sub.size(); i++)
                if (!step(sub[i], err, depth + 1)) return false;
        }
        return true;
    }
    err = "unknown step";
    return false;
}

bool Input::run(const Json& steps, Json& report, std::string& err, const By& by) {
    if (!check(steps, err)) return false;
    return play([&](const std::function<bool(const Json&, size_t)>& each) {
        for (size_t i = 0; i < steps.size(); i++)
            if (!each(steps[i], i)) return false;
        return true;
    }, report, err, by);
}

bool Input::run_text(std::string_view steps, Json& report, std::string& err, const By& by) {
    auto items = [&](const std::function<bool(const Json&, size_t)>& each) {
        return json_items(steps, err, [&](std::string_view text, size_t i) {
            Json s;
            if (!Json::parse(text, s, nullptr, false)) {
                err = "step " + std::to_string(i + 1) + ": isn't valid JSON";
                return false;
            }
            return each(s, i);
        });
    };
    // Every step is checked before anything is pressed, as run() does.
    if (!items([&](const Json& s, size_t i) { return check_one(s, i, err, 0); })) {
        if (err.empty()) err = "steps are a list";
        return false;
    }
    return play(items, report, err, by);
}

bool Input::play(const std::function<bool(const std::function<bool(const Json&, size_t)>&)>& items, Json& report,
                 std::string& err, const By& by) {
    std::lock_guard<std::mutex> g(run_mu_);
    int keep = by.keep_ms >= 0 ? by.keep_ms : by.who.empty() ? kKeepOtherMs : kKeepSessionMs;
    use(by.who, keep);
    by_ = by.who;
    cancel_ = false;
    elapsed_ = 0;
    pressed_ = 0;
    uint64_t t0 = be_.now_ms();
    {
        std::lock_guard<std::mutex> u(use_mu_);
        running_ = by.who;
        busy_ = true;
    }
    struct Done { std::atomic<bool>& b; ~Done() { b = false; } } done{busy_};
    bool stopped = false;
    bool ok = items([&](const Json& s, size_t i) {
        if (step(s, err, 0)) return true;
        stopped = cancel_;
        if (err == "stopped" && elapsed_ > kMaxMs) err = "the steps ran past two minutes; stopped there";
        err = "step " + std::to_string(i + 1) + ": " + err;
        return false;
    });
    if (!ok) {
        // Nothing stays held after a failure.
        std::string e2;
        pad_ = PadState();
        if (be_.pad_attached()) be_.pad_set(pad_, e2);
        be_.touch_set({}, e2);
        touching_ = false;
        be_.keys_set(0, {}, e2);
    }
    if (stopped) {
        // Someone else took over, or whose steps these are is done.
        std::lock_guard<std::mutex> u(use_mu_);
        for (size_t i = 0; i < uses_.size(); i++)
            if (uses_[i].who == by.who && !uses_[i].asked) {
                uses_.erase(uses_.begin() + (long)i);
                break;
            }
    } else {
        use(by.who, keep);
    }
    report = Json::object();
    report["ms"] = (double)(be_.now_ms() - t0);
    report["held"] = button_names(pad_.buttons);
    report["controller"] = be_.pad_attached();
    return ok;
}

std::unique_lock<std::mutex> Input::take() {
    std::unique_lock<std::mutex> g(run_mu_, std::try_to_lock);
    if (!g.owns_lock()) {
        // Steps are running (the agent's): the person at the live
        // controller comes first, so they stop.
        cancel_ = true;
        g.lock();
        cancel_ = false;
    }
    if (by_ != kLiveUser && down()) let_go();   // what the agent left held, too
    by_ = kLiveUser;
    return g;
}

bool Input::live_pad(const PadState& p, std::string& err) {
    auto g = take();
    bool plugged = be_.pad_attached();
    if (p == pad_ && (plugged || p == PadState())) return true;
    pad_ = p;
    if (!apply(err)) return false;
    // Plugging it in took a moment, and the finger may be up already: the
    // press still lasts long enough for the game to see it.
    if (!plugged) be_.sleep_ms(kTapMs);
    use(kLiveUser, kKeepLiveMs);
    return true;
}

bool Input::live_touch(bool down, TouchPoint t, std::string& err) {
    auto g = take();
    if (!down) {
        if (!touching_) return true;
        touching_ = false;
        return be_.touch_set({}, err);
    }
    touching_ = true;
    use(kLiveUser, kKeepLiveMs);
    return be_.touch_set({t}, err);
}

bool Input::live_keys(uint64_t modifiers, const std::vector<uint8_t>& keys, std::string& err) {
    auto g = take();
    keys_down_ = modifiers || !keys.empty();
    return be_.keys_set(modifiers, keys, err);
}

bool Input::live_held() {
    std::unique_lock<std::mutex> g(run_mu_, std::try_to_lock);
    return g.owns_lock() && (pad_ != PadState() || touching_ || keys_down_);
}

void Input::live_up() {
    auto g = take();
    std::string err;
    let_go();
    if (keys_down_) {
        keys_down_ = false;
        be_.keys_set(0, {}, err);
    }
}

void Input::release() {
    cancel_ = true;
    std::lock_guard<std::mutex> g(run_mu_);
    std::string err;
    pad_ = PadState();
    if (be_.pad_attached()) be_.pad_set(pad_, err);
    be_.touch_set({}, err);
    touching_ = false;
    be_.keys_set(0, {}, err);
    {
        std::lock_guard<std::mutex> u(use_mu_);
        uses_.clear();
        why_.clear();
    }
    if (be_.pad_attached()) {
        be_.pad_detach();
        if (note) note("virtual controller: unplugged");
    }
    cancel_ = false;
}

bool Input::record(int ms, std::string& out, std::string& err) {
    if (ms <= 0 || ms > 60000) { err = "record for 1 to 60 seconds"; return false; }
    // Written as text as it goes: a minute of stick moves is thousands of
    // steps, far too many to hold as JSON objects in the sysmodule's memory.
    out += '[';
    bool any = false;
    auto add = [&](const std::string& step) {
        if (any) out += ',';
        out += step;
        any = true;
    };
    auto pair = [](int a, int b) { return "[" + std::to_string(a) + "," + std::to_string(b) + "]"; };
    PadState last;
    std::vector<TouchPoint> last_touch;
    bool first = true;
    uint64_t t0 = be_.now_ms(), changed = t0;
    auto near = [](int a, int b) { return std::abs(a - b) < 2000; };
    while (be_.now_ms() - t0 < (uint64_t)ms) {
        PadState p;
        if (!be_.pad_read(p, err)) return false;
        // The player's finger too: down, up, or moved a few pixels.
        std::vector<TouchPoint> touch;
        std::string terr;
        if (!be_.touch_read(touch, terr)) touch.clear();
        if (touch.size() > 1) touch.resize(1);
        bool touch_diff = touch.size() != last_touch.size() ||
                          (!touch.empty() && (std::abs(touch[0].x - last_touch[0].x) >= 4 || std::abs(touch[0].y - last_touch[0].y) >= 4));
        // Small stick wobble isn't worth a step.
        auto dz = [](int v) { return std::abs(v) < 3000 ? 0 : v; };
        p.lx = dz(p.lx); p.ly = dz(p.ly); p.rx = dz(p.rx); p.ry = dz(p.ry);
        bool diff = first || touch_diff || p.buttons != last.buttons || !near(p.lx, last.lx) || !near(p.ly, last.ly) ||
                    !near(p.rx, last.rx) || !near(p.ry, last.ry) ||
                    ((p.lx == 0) != (last.lx == 0)) || ((p.ly == 0) != (last.ly == 0)) ||
                    ((p.rx == 0) != (last.rx == 0)) || ((p.ry == 0) != (last.ry == 0));
        if (diff) {
            uint64_t now = be_.now_ms();
            if (!first && now > changed) add("{\"wait\":" + std::to_string(now - changed) + "}");
            std::string set = "{\"set\":{\"buttons\":[";
            bool b1 = true;
            for (const auto& b : kButtons)
                if (p.buttons & b.bit) {
                    if (!b1) set += ',';
                    set += '"';
                    set += b.name;
                    set += '"';
                    b1 = false;
                }
            set += ']';
            if (p.lx || p.ly) set += ",\"left\":" + pair(p.lx, p.ly);
            if (p.rx || p.ry) set += ",\"right\":" + pair(p.rx, p.ry);
            if (!touch.empty()) set += ",\"touch\":" + pair(touch[0].x, touch[0].y);
            set += "}}";
            add(set);
            last = p;
            last_touch = touch;
            changed = now;
            first = false;
        }
        be_.sleep_ms(16);
    }
    uint64_t now = be_.now_ms();
    if (now > changed) add("{\"wait\":" + std::to_string(now - changed) + "}");
    add("{\"set\":{}}");
    out += ']';
    return true;
}

namespace {

void skip_ws(std::string_view a, size_t& i) {
    while (i < a.size() && (a[i] == ' ' || a[i] == '\t' || a[i] == '\n' || a[i] == '\r')) i++;
}

// Moves i past one JSON value (a string, a number or word, or a whole list
// or object). False if the text ends first or there is no value there.
bool skip_value(std::string_view a, size_t& i) {
    size_t start = i;
    int depth = 0;
    bool in_str = false;
    for (; i < a.size(); i++) {
        char c = a[i];
        if (in_str) {
            if (c == '\\') i++;
            else if (c == '"') {
                in_str = false;
                if (depth == 0) { i++; return true; }
            }
            continue;
        }
        if (c == '"') {
            if (depth == 0 && i > start) return false;
            in_str = true;
        } else if (c == '[' || c == '{') {
            if (depth == 0 && i > start) return false;
            depth++;
        } else if (c == ']' || c == '}') {
            if (depth == 0) return i > start;
            if (--depth == 0) { i++; return true; }
        } else if (depth == 0 && (c == ',' || c == ':' || c == ' ' || c == '\t' || c == '\n' || c == '\r')) {
            return i > start;
        }
    }
    return depth == 0 && !in_str && i > start;
}

}  // namespace

bool json_member(std::string_view o, std::string_view key, std::string_view& value) {
    value = {};
    size_t i = 0;
    skip_ws(o, i);
    if (i >= o.size() || o[i] != '{') return false;
    i++;
    skip_ws(o, i);
    if (i < o.size() && o[i] == '}') return true;
    for (;;) {
        skip_ws(o, i);
        if (i >= o.size() || o[i] != '"') return false;
        size_t ks = i;
        if (!skip_value(o, i)) return false;
        std::string_view k = o.substr(ks + 1, i - ks - 2);
        skip_ws(o, i);
        if (i >= o.size() || o[i] != ':') return false;
        i++;
        skip_ws(o, i);
        size_t vs = i;
        if (!skip_value(o, i)) return false;
        if (k == key) value = o.substr(vs, i - vs);
        skip_ws(o, i);
        if (i < o.size() && o[i] == ',') { i++; continue; }
        if (i < o.size() && o[i] == '}') return true;
        return false;
    }
}

bool json_items(std::string_view a, std::string& err, const std::function<bool(std::string_view, size_t)>& each) {
    err.clear();
    size_t i = 0;
    skip_ws(a, i);
    if (i >= a.size() || a[i] != '[') return false;
    i++;
    skip_ws(a, i);
    if (i < a.size() && a[i] == ']') return true;
    for (size_t n = 0;; n++) {
        skip_ws(a, i);
        size_t s = i;
        if (!skip_value(a, i)) { err = "the steps list isn't valid JSON"; return false; }
        if (!each(a.substr(s, i - s), n)) return false;
        skip_ws(a, i);
        if (i < a.size() && a[i] == ',') { i++; continue; }
        if (i < a.size() && a[i] == ']') return true;
        err = "the steps list isn't valid JSON";
        return false;
    }
}

int json_depth(std::string_view a) {
    int depth = 0, most = 0;
    bool in_str = false;
    for (size_t i = 0; i < a.size(); i++) {
        char c = a[i];
        if (in_str) {
            if (c == '\\') i++;
            else if (c == '"') in_str = false;
        } else if (c == '"') {
            in_str = true;
        } else if (c == '[' || c == '{') {
            if (++depth > most) most = depth;
        } else if (c == ']' || c == '}') {
            depth--;
        }
    }
    return most;
}

}  // namespace ocnxd
