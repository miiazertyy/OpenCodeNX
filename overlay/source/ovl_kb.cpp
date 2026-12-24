// ovl_kb.cpp: the overlay's keyboard. What it types is the app's (its
// layouts, accents, composing and word suggestions, src/core/keyboard.cpp);
// here is how it looks, for a panel 448 pixels wide, and how the
// controller and a finger use it:
//
//   A types (held: the letter's accents, picked with left and right),
//   B deletes (held: repeats, then whole words; on an empty message: back),
//   X shift (again: it stays on), Y space, L and R move the cursor,
//   ZL takes the first suggestion, ZR or + sends, - goes back,
//   L3 the signs, R3 the next layout.
#include "ovl_ui.hpp"

#include <dirent.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>

namespace ovl {

namespace {

enum { KA_CHAR, KA_SHIFT, KA_DELETE, KA_SIGNS, KA_MORE, KA_LAYOUT, KA_SPACE, KA_ENTER, KA_SEND };

constexpr int kEdge = 8, kGap = 5;
constexpr int kNumH = 38, kKeyH = 50, kLastH = 46;
constexpr int kKeysH = kNumH + 3 * kKeyH + kLastH + 4 * kGap;
constexpr int kKeysTop = kHeight - kFooter - 8 - kKeysH;
constexpr int kSuggH = 36, kSuggTop = kKeysTop - kSuggH - 4;
constexpr int kTextTop = kHeader + 40, kTextPx = 17;
constexpr int kAltW = 42;   // an accent, above a held key
constexpr uint64_t kHoldMs = 380;

// The signs, over two pages (the digits stay on top of both).
const char* kSigns[2][3] = {
    {"!@#$%^&*()", "-_=+[]{}\\|", "/?;:'\"<>"},
    {"\xE2\x82\xAC\xC2\xA3\xC2\xA5\xC2\xA2\xC2\xB0\xC2\xA7\xC2\xA9\xC2\xAE\xE2\x84\xA2\xC2\xB6",            // € £ ¥ ¢ ° § © ® ™ ¶
     "`~\xC2\xB1\xC3\x97\xC3\xB7\xE2\x89\xA0\xE2\x89\xA4\xE2\x89\xA5\xE2\x86\x90\xE2\x86\x92",              // ` ~ ± × ÷ ≠ ≤ ≥ ← →
     "\xC2\xAB\xC2\xBB\xE2\x80\x9C\xE2\x80\x9D\xC2\xBF\xC2\xA1\xE2\x80\xA2\xE2\x80\x94"},                  // « » “ ” ¿ ¡ • —
};

std::string read_small(const std::string& path) {
    std::string out;
    if (FILE* f = fopen(path.c_str(), "rb")) {
        char buf[4096];
        size_t n;
        while ((n = fread(buf, 1, sizeof buf, f)) > 0 && out.size() < 256 * 1024) out.append(buf, n);
        fclose(f);
    }
    return out;
}

// What to ask first, when nothing's typed yet.
const char* const kFirst[] = {OC_TEXT("What's on the screen?"), OC_TEXT("Take a screenshot"), OC_TEXT("Find cheats for this game")};
const char* const kNext[] = {OC_TEXT("Continue"), OC_TEXT("Try again"), OC_TEXT("What's on the screen?")};

}  // namespace

// The layouts the app uses (its settings, on the SD card), else the one for
// the console's language; the words of the chat, for the suggestions.
void App::kb_load() {
    if (kb_ready_) return;
    kb_ready_ = true;
    std::string data = env_.sd + "/switch/OpenCodeNX/";
    Json st;
    std::vector<std::string> want;
    if (Json::parse(read_small(data + "state.json"), st))
        for (const auto& l : st["kb_layouts"].elements())
            if (l.is_string() && want.size() < 8) want.push_back(l.str());
    if (want.empty()) {
        want.push_back(oc::kb::layout_for_language(env_.language));
        for (const char* other : {"ru", "ko", "ja"})   // and Latin letters
            if (want[0] == other) want.push_back("en-us");
    }
    bool own = false;
    for (const auto& id : want) own = own || !oc::kb::find_layout(id, {});
    if (own)
        if (DIR* d = opendir((data + "keyboards").c_str())) {
            while (struct dirent* e = readdir(d)) {
                std::string n = e->d_name;
                Json j;
                oc::kb::Layout l;
                if (n.size() > 5 && n.compare(n.size() - 5, 5, ".json") == 0 && Json::parse(read_small(data + "keyboards/" + n), j) &&
                    oc::kb::parse_layout(j, l, nullptr))
                    kb_custom_.push_back(std::move(l));
            }
            closedir(d);
        }
    for (const auto& id : want)
        if (oc::kb::find_layout(id, kb_custom_)) kb_layouts_.push_back(id);
    if (kb_layouts_.empty()) kb_layouts_.push_back("en-us");
}

const oc::kb::Layout& App::kb_layout() {
    if (const oc::kb::Layout* l = oc::kb::find_layout(kb_layouts_[(size_t)kb_lix_ % kb_layouts_.size()], kb_custom_)) return *l;
    return oc::kb::builtin_layouts()[0];
}

void App::open_keyboard(const std::string& purpose) {
    kb_load();
    // The chat's words, and what's on the screen, are suggested.
    for (const auto& m : brief_.elements()) words_.add_text(m["text"].string_ref().substr(0, 8000));
    words_.add_text(stitle_);
    words_.add_text(status_["app"]["name"].str());
    // Written and not sent: it's still there.
    if (purpose != kb_purpose_) ed_.clear();
    kb_purpose_ = purpose;
    kb_layer_ = kb_shift_ = 0;
    kb_alts_.clear();
    kb_touch_ = -1;
    kb_touching_ = false;
    kb_hold_at_ = kb_del_at_ = 0;
    kb_sugg_rev_ = ~0ull;
    keys_.clear();
    kb_build();
    // The middle of the letters: every key is a few steps away.
    int cx = kWidth / 2, best = 1 << 30;
    for (int i = 0; i < (int)keys_.size(); i++)
        if (keys_[(size_t)i].row == 2 && std::abs(keys_[(size_t)i].x + keys_[(size_t)i].w / 2 - cx) < best) {
            best = std::abs(keys_[(size_t)i].x + keys_[(size_t)i].w / 2 - cx);
            kb_sel_ = i;
        }
    screen_ = S_KEYBOARD;
    // It can answer by the time the message is written.
    if (!agent()) start_chat();
}

void App::kb_close() {
    kb_alts_.clear();
    screen_ = kb_purpose_ == "new" ? S_HOME : S_SESSION;
    next_poll_ = 0;
}

// The keys, laid out for the page, the layout and shift. The key picked
// stays under the same spot.
void App::kb_build() {
    int cx = 0, cy = 0;
    bool had = kb_sel_ < (int)keys_.size();
    if (had) {
        const Key& k = keys_[(size_t)kb_sel_];
        cx = k.x + k.w / 2;
        cy = k.y + k.h / 2;
    }
    keys_.clear();
    const oc::kb::Layout& lay = kb_layout();
    std::vector<std::string> rows[3];
    if (kb_layer_ == 0) {
        for (size_t r = 0; r < 3 && r < lay.rows.size(); r++)
            for (const auto& k : lay.rows[r]) rows[r].push_back(k.typed(kb_shift_ != 0));
    } else {
        for (int r = 0; r < 3; r++) {
            std::string s = kSigns[kb_layer_ - 1][r];
            for (size_t i = 0; i < s.size();) {
                size_t st = i;
                utf8_next(s, i);
                rows[r].push_back(s.substr(st, i - st));
            }
        }
    }
    auto add = [&](int row, int x, int w, int act, const std::string& out, const std::string& label = "") {
        static const int tops[5] = {0, kNumH + kGap, kNumH + kKeyH + 2 * kGap, kNumH + 2 * kKeyH + 3 * kGap, kNumH + 3 * kKeyH + 4 * kGap};
        Key k;
        k.row = row;
        k.x = x;
        k.y = kKeysTop + tops[row];
        k.w = w;
        k.h = row == 0 ? kNumH : row == 4 ? kLastH : kKeyH;
        k.act = act;
        k.out = out;
        k.label = label;
        keys_.push_back(k);
    };
    const int all = kWidth - 2 * kEdge - 1;
    int nw = (all - 9 * kGap) / 10, nx = kEdge + (all - 10 * nw - 9 * kGap) / 2;
    for (int i = 0; i < 10; i++) add(0, nx + i * (nw + kGap), nw, KA_CHAR, std::string(1, "1234567890"[i]));
    // Every letter as wide: as many as the longest row has, and shift and
    // delete on the last one.
    int widest = std::max<int>(10, std::max((int)std::max(rows[0].size(), rows[1].size()), (int)rows[2].size() + 2));
    int gap = widest > 11 ? 3 : widest > 10 ? 4 : kGap, kw = (all - (widest - 1) * gap) / widest;
    for (int r = 0; r < 3; r++) {
        int n = (int)rows[r].size(), w = n * kw + (n - 1) * gap, x = kEdge + (all - w) / 2;
        if (r == 2) {
            int side = (all - w - 2 * gap) / 2;
            add(3, kEdge, side, kb_layer_ ? KA_MORE : KA_SHIFT, "", kb_layer_ == 1 ? "\xE2\x82\xAC\xC2\xA3" : kb_layer_ == 2 ? "!?" : "");
            for (int i = 0; i < n; i++) add(3, x + i * (kw + gap), kw, KA_CHAR, rows[r][(size_t)i]);
            add(3, kEdge + all - side, side, KA_DELETE, "");
        } else {
            for (int i = 0; i < n; i++) add(r + 1, x + i * (kw + gap), kw, KA_CHAR, rows[r][(size_t)i]);
        }
    }
    int x = kEdge;
    auto last = [&](int w, int act, const std::string& out, const std::string& label) {
        add(4, x, w, act, out, label);
        x += w + kGap;
    };
    bool many = kb_layouts_.size() > 1;
    int send = std::max(66, font_.width(T("Send"), 14) + 20), rest = 52 + (many ? 40 + kGap : 0) + 34 + 34 + 42 + send + 5 * kGap;
    last(52, KA_SIGNS, "", kb_layer_ ? "abc" : "!#1");
    if (many) last(40, KA_LAYOUT, "", "");
    last(34, KA_CHAR, ",", "");
    last(all - rest, KA_SPACE, " ", many ? lay.name : lay.space);
    last(34, KA_CHAR, ".", "");
    last(42, KA_ENTER, "\n", "");
    last(send, KA_SEND, "", T("Send"));
    if (had) {
        int best = 1 << 30;
        for (int i = 0; i < (int)keys_.size(); i++) {
            const Key& k = keys_[(size_t)i];
            int d = std::abs(k.x + k.w / 2 - cx) + 4 * std::abs(k.y + k.h / 2 - cy);
            if (d < best) best = d, kb_sel_ = i;
        }
    }
    kb_sel_ = std::max(0, std::min(kb_sel_, (int)keys_.size() - 1));
}

int App::kb_at(int x, int y) const {
    if (y < kKeysTop - 4 || y >= kHeight - kFooter) return -1;
    // Between two keys counts as the nearer one.
    int best = -1, bd = 14;
    for (int i = 0; i < (int)keys_.size(); i++) {
        const Key& k = keys_[(size_t)i];
        int dx = std::max(0, std::max(k.x - x, x - (k.x + k.w - 1))), dy = std::max(0, std::max(k.y - y, y - (k.y + k.h - 1)));
        if (dx + dy < bd) bd = dx + dy, best = i;
    }
    return best;
}

void App::kb_press(int key) {
    if (key < 0 || key >= (int)keys_.size()) return;
    Key k = keys_[(size_t)key];   // the keys may be laid out again
    const std::string mode = kb_layer_ ? "" : kb_layout().compose;
    switch (k.act) {
    case KA_CHAR:
        ed_.compose(k.out, mode, false);
        if (kb_shift_ == 1) {
            kb_shift_ = 0;
            kb_build();
        }
        break;
    case KA_SPACE: ed_.insert(" "); break;
    case KA_ENTER: ed_.insert("\n"); break;
    case KA_DELETE: ed_.compose_backspace(mode); break;
    case KA_SHIFT: kb_shift_ = (kb_shift_ + 1) % 3; kb_build(); break;
    case KA_SIGNS: kb_layer_ = kb_layer_ ? 0 : 1; kb_shift_ = 0; kb_build(); break;
    case KA_MORE: kb_layer_ = kb_layer_ == 1 ? 2 : 1; kb_build(); break;
    case KA_LAYOUT:
        kb_lix_ = (kb_lix_ + 1) % (int)kb_layouts_.size();
        kb_layer_ = kb_shift_ = 0;
        kb_build();
        break;
    case KA_SEND: send_text(ed_.text); break;
    }
}

// The other letters of the key held down, which typed ch (the key itself
// may have changed since: shift goes off after a letter).
bool App::kb_open_alts(int key, const std::string& ch) {
    if (key < 0 || key >= (int)keys_.size() || keys_[(size_t)key].act != KA_CHAR || !kb_layout().compose.empty()) return false;
    auto more = oc::kb::accents_for(ch);
    if (more.empty()) return false;
    // The letter goes right above its key, the likeliest accents on each side.
    int n = std::min(9, 1 + (int)more.size());
    kb_alts_.assign((size_t)n, "");
    kb_alt_key_ = key;
    const Key& k = keys_[(size_t)key];
    kb_alt_home_ = kb_alt_ = std::max(0, std::min(n - 1, (k.x + k.w / 2 - kb_alts_x()) / kAltW));
    kb_alts_[(size_t)kb_alt_home_] = ch;
    int left = kb_alt_home_ - 1, right = kb_alt_home_ + 1;
    for (int i = 0; i + 1 < n; i++) {
        bool r = right < n && (left < 0 || i % 2 == 0);
        kb_alts_[(size_t)(r ? right++ : left--)] = more[(size_t)i];
    }
    return true;
}

int App::kb_alts_x() const {
    const Key& k = keys_[(size_t)kb_alt_key_];
    int w = (int)kb_alts_.size() * kAltW;
    return std::max(6, std::min(kWidth - 7 - w, k.x + k.w / 2 - w / 2));
}

// The message's box: in a chat it's as tall as what's written needs, and
// the chat shows above it.
int App::kb_box_top(size_t lines) const {
    if (kb_purpose_ == "new") return kTextTop;
    int h = std::max(2, (int)lines) * (font_.line(kTextPx) + 2) + 18, y = kSuggTop - 6 - h;
    return y - kTextTop < 56 ? kTextTop : y;
}

// The words that finish the one being typed; what to ask when nothing is.
void App::kb_suggest() {
    if (kb_sugg_rev_ == ed_.rev && kb_sugg_cur_ == ed_.cur) return;
    kb_sugg_rev_ = ed_.rev;
    kb_sugg_cur_ = ed_.cur;
    kb_sugg_.clear();
    if (ed_.empty()) {
        if (kb_purpose_ == "answer") return;
        for (const char* s : kb_purpose_ == "new" ? kFirst : kNext) kb_sugg_.push_back(T(s));
        return;
    }
    std::string w = ed_.word_before();
    if (w.size() >= 2) kb_sugg_ = words_.complete(w, 3);
}

void App::kb_take(size_t i) {
    kb_suggest();
    if (i >= kb_sugg_.size()) return;
    std::string s = kb_sugg_[i];
    if (ed_.empty()) ed_.set(s);
    else {
        ed_.replace_word(s);
        ed_.insert(" ");
    }
}

std::vector<App::EditLine> App::kb_lines(int width) {
    std::vector<EditLine> out;
    const std::string& s = ed_.text;
    size_t start = 0, i = 0, space = std::string::npos;
    int w = 0;
    while (i < s.size()) {
        if (s[i] == '\n') {
            out.push_back({start, i});
            start = ++i;
            w = 0;
            space = std::string::npos;
            continue;
        }
        size_t st = i;
        utf8_next(s, i);
        int a = font_.width(s.substr(st, i - st), kTextPx);
        if (w + a > width && st > start) {
            if (space != std::string::npos && space > start) {
                out.push_back({start, space});
                start = space;
                w = font_.width(s.substr(start, st - start), kTextPx);
            } else {
                out.push_back({start, st});
                start = st;
                w = 0;
            }
            space = std::string::npos;
        }
        w += a;
        if (s[st] == ' ') space = i;
    }
    out.push_back({start, s.size()});
    return out;
}

void App::keyboard_input(const Input& in) {
    if (keys_.empty()) kb_build();
    auto shut = [&](bool take) {   // the accents: the one picked takes the letter's place
        if (take && kb_alt_ != kb_alt_home_) {
            ed_.backspace();
            ed_.insert(kb_alts_[(size_t)kb_alt_]);
        }
        kb_alts_.clear();
    };
    auto rep = [&](uint64_t& since, uint64_t first, uint64_t every) {   // held: again after `first`, then every `every`
        if (!since || now_ - since < first || now_ - kb_rep_at_ < every) return false;
        kb_rep_at_ = now_;
        return true;
    };

    // ── A finger: the key under it as it lifts is typed. ──
    bool lifted = kb_touching_ && (!in.touching || in.finger != kb_finger_), typed = false;
    if (lifted) {
        kb_touching_ = false;
        int key = kb_touch_;
        kb_touch_ = -1;
        typed = key >= 0 || !kb_alts_.empty();
        if (!kb_alts_.empty()) {
            std::string s = kb_alts_[(size_t)kb_alt_];
            kb_alts_.clear();
            ed_.insert(s);
            if (kb_shift_ == 1) kb_shift_ = 0, kb_build();
        } else if (key >= 0) {
            if (!(keys_[(size_t)key].act == KA_DELETE && kb_rep_at_ > kb_hold_at_)) kb_press(key);
            if (screen_ != S_KEYBOARD) return;
        }
        kb_hold_at_ = 0;
    }
    if (in.touching && !kb_touching_) {
        kb_touching_ = true;
        kb_finger_ = in.finger;
        kb_touch_ = kb_at(in.touch_x, in.touch_y);
        kb_hold_at_ = now_ ? now_ : 1;
        if (kb_touch_ >= 0) kb_sel_ = kb_touch_;
    } else if (in.touching) {
        if (!kb_alts_.empty()) {   // sliding picks an accent
            kb_alt_ = std::max(0, std::min((int)kb_alts_.size() - 1, (in.touch_x - kb_alts_x()) / kAltW));
        } else {
            int k = kb_at(in.touch_x, in.touch_y);
            if (k != kb_touch_) {
                kb_touch_ = k;
                kb_hold_at_ = now_ ? now_ : 1;
                if (k >= 0) kb_sel_ = k;
            } else if (k >= 0 && keys_[(size_t)k].act == KA_DELETE) {
                if (rep(kb_hold_at_, 420, 70)) kb_press(k);
            } else if (k >= 0 && now_ - kb_hold_at_ >= kHoldMs) {
                if (!kb_open_alts(k, std::string(keys_[(size_t)k].out))) kb_hold_at_ = now_ + 100000;   // nothing to offer
            }
        }
        animate(60);
    }
    if (in.touching || typed) return;

    // A tap: a key (one that came at once), a suggestion, or where the
    // cursor goes in the text.
    if (in.tap) {
        if (in.ty >= kSuggTop && in.ty < kSuggTop + kSuggH) {
            kb_suggest();
            if (!kb_sugg_.empty()) kb_take(std::min(kb_sugg_.size() - 1, (size_t)(std::max(0, in.tx) * (int)kb_sugg_.size() / kWidth)));
            return;
        }
        if (in.ty >= kTextTop && in.ty < kSuggTop) {
            auto lines = kb_lines(kWidth - 2 * kPad - 20);
            int box = kb_box_top(lines.size()), lh = font_.line(kTextPx) + 2, room = std::max(1, (kSuggTop - box - 24) / lh), at = 0;
            if (in.ty < box) return;
            for (size_t i = 0; i < lines.size(); i++)
                if (lines[i].start <= ed_.cur) at = (int)i;
            int from = std::max(0, std::min(at - room + 1, (int)lines.size() - room));
            int li = std::max(0, std::min((int)lines.size() - 1, from + (in.ty - box - 10) / lh));
            size_t p = lines[(size_t)li].start, e = lines[(size_t)li].end;
            int x = kPad + 10;
            while (p < e) {
                size_t q = p;
                utf8_next(ed_.text, q);
                int a = font_.width(ed_.text.substr(p, q - p), kTextPx);
                if (in.tx < x + a / 2) break;
                x += a;
                p = q;
            }
            ed_.move_to(p);
            return;
        }
        int k = kb_at(in.tx, in.ty);
        if (k >= 0) {
            kb_sel_ = k;
            kb_press(k);
            return;
        }
    }

    // ── The controller ──
    if (!kb_alts_.empty()) {
        int n = (int)kb_alts_.size();
        if (in.down & K_RIGHT) kb_alt_ = (kb_alt_ + 1) % n;
        if (in.down & K_LEFT) kb_alt_ = (kb_alt_ + n - 1) % n;
        if (in.down & K_B) shut(false);
        else if (!(in.held & K_A)) shut(true);
        dirty_ = true;
        return;
    }
    if (in.down & K_A) {
        kb_hold_at_ = now_ ? now_ : 1;
        kb_held_ = keys_[(size_t)kb_sel_].out;
        kb_press(kb_sel_);
        if (screen_ != S_KEYBOARD) return;
    } else if ((in.held & K_A) && kb_hold_at_) {
        const Key& k = keys_[(size_t)kb_sel_];
        if (k.act == KA_DELETE || k.act == KA_SPACE) {
            if (rep(kb_hold_at_, 420, 70)) kb_press(kb_sel_);
        } else if (now_ - kb_hold_at_ >= kHoldMs) {
            kb_open_alts(kb_sel_, kb_held_);
            kb_hold_at_ = 0;
        }
        animate(60);
    } else {
        kb_hold_at_ = 0;
    }
    if (in.down & K_B) {
        if (ed_.empty()) { kb_close(); return; }
        ed_.compose_backspace(kb_layer_ ? "" : kb_layout().compose);
        kb_del_at_ = now_ ? now_ : 1;
    } else if ((in.held & K_B) && kb_del_at_) {
        bool words = now_ - kb_del_at_ > 1700;
        if (rep(kb_del_at_, 420, words ? 170 : 65)) {
            if (words) ed_.word_left(true);
            ed_.backspace();
        }
        animate(60);
    } else {
        kb_del_at_ = 0;
    }
    if (in.down & K_MINUS) { kb_close(); return; }
    if (in.down & (K_PLUS | K_ZR)) { send_text(ed_.text); return; }
    if (in.down & K_Y) ed_.insert(" ");
    if (in.down & K_X) {
        if (kb_layer_) kb_layer_ = kb_layer_ == 1 ? 2 : 1;
        else kb_shift_ = (kb_shift_ + 1) % 3;
        kb_build();
    }
    if (in.down & K_LSTICK) {
        kb_layer_ = kb_layer_ ? 0 : 1;
        kb_shift_ = 0;
        kb_build();
    }
    if ((in.down & K_RSTICK) && kb_layouts_.size() > 1) {
        kb_lix_ = (kb_lix_ + 1) % (int)kb_layouts_.size();
        kb_layer_ = kb_shift_ = 0;
        kb_build();
    }
    if (in.down & K_ZL) kb_take(0);
    if (in.down & (K_L | K_R)) {
        kb_move_at_ = now_ ? now_ : 1;
        if (in.down & K_L) ed_.left();
        else ed_.right();
    } else if ((in.held & (K_L | K_R)) && kb_move_at_) {
        if (rep(kb_move_at_, 380, 55)) {
            if (in.held & K_L) ed_.left();
            else ed_.right();
        }
        animate(50);
    } else {
        kb_move_at_ = 0;
    }
    if (in.down & (K_LEFT | K_RIGHT | K_UP | K_DOWN)) {
        const Key from = keys_[(size_t)kb_sel_];
        int n = (int)keys_.size();
        if (in.down & (K_LEFT | K_RIGHT)) {   // along the row, round its ends
            int d = (in.down & K_RIGHT) ? 1 : -1, i = kb_sel_ + d;
            if (i < 0 || i >= n || keys_[(size_t)i].row != from.row) {
                i = kb_sel_;
                while (i - d >= 0 && i - d < n && keys_[(size_t)(i - d)].row == from.row) i -= d;
            }
            kb_sel_ = i;
        }
        if (in.down & (K_UP | K_DOWN)) {   // the key under the same spot
            int row = (from.row + ((in.down & K_DOWN) ? 1 : 4)) % 5, cx = from.x + from.w / 2, best = 1 << 30;
            for (int i = 0; i < n; i++) {
                const Key& k = keys_[(size_t)i];
                if (k.row != row) continue;
                int d = cx < k.x ? k.x - cx : cx > k.x + k.w ? cx - k.x - k.w : 0;
                d = d * 1000 + std::abs(k.x + k.w / 2 - cx);
                if (d < best) best = d, kb_sel_ = i;
            }
        }
    }
}

void App::draw_keyboard(Canvas& c) {
    if (keys_.empty()) kb_build();
    kb_suggest();
    int top = kHeader;
    // What it's for, and the model it goes to (a tap changes it).
    c.icon(Icon::Back, 12, top + 10, 20, C_SOFT);
    hits_.push_back({0, top, 42, 40, K_MINUS, ACT_NONE});
    std::string head = kb_purpose_ == "new" ? T("New session") : kb_purpose_ == "answer" ? T("Your answer") : T("Message");
    font_.draw(c, 42, top + 9, head, 16, C_TEXT);
    const std::string& model = kb_purpose_ == "new" || smodel_.empty() ? new_model_ : smodel_;
    if (!model.empty() && kb_purpose_ != "answer") {
        int x0 = 42 + font_.width(head, 16) + 16;
        std::string t = font_.fit(model, 13, kWidth - kPad - 18 - x0);
        int w = font_.width(t, 13), x = kWidth - kPad - 16 - w;
        font_.draw(c, x, top + 11, t, 13, C_DIM);
        c.icon(Icon::Down, x + w + 5, top + 15, 11, C_FAINT);
        hits_.push_back({x - 8, top, w + 40, 40, 0, ACT_MODEL});
    }
    // The message, the lines around the cursor.
    auto lines = kb_lines(kWidth - 2 * kPad - 20);
    int box = kb_box_top(lines.size()), bh = kSuggTop - box - 6;
    if (box > kTextTop) {   // what you answer, above it
        const Json* ask = nullptr;
        if (kb_purpose_ == "answer")
            for (const auto& q : questions_.elements())
                if (q["sessionID"].str() == sid_) { ask = &q["questions"][0]; break; }
        c.fill(0, kTextTop - 1, kWidth, 1, C_LINE);
        if (ask) {
            int qy = kTextTop + 12;
            c.icon(Icon::Ask, kPad, qy + 1, 18, C_ACCENT);
            for (auto& l : font_.wrap((*ask)["question"].str(), 15, kWidth - 2 * kPad - 28)) {
                if (qy + font_.line(15) > box - 8) break;
                font_.draw(c, kPad + 28, qy, l, 15, C_TEXT);
                qy += font_.line(15);
            }
        } else {
            draw_messages(c, kTextTop, box - 8);
        }
    }
    c.fill(kEdge, box, kWidth - 2 * kEdge - 1, bh, C_CARD);
    c.frame(kEdge, box, kWidth - 2 * kEdge - 1, bh, C_EDGE);
    int lh = font_.line(kTextPx) + 2, room = std::max(1, (bh - 18) / lh), x0 = kPad + 10, y = box + 10;
    int at = 0;
    for (size_t i = 0; i < lines.size(); i++)
        if (lines[i].start <= ed_.cur) at = (int)i;
    int from = std::max(0, std::min(at - room + 1, (int)lines.size() - room));
    if (ed_.empty()) font_.draw(c, x0 + 6, y, kb_purpose_ == "answer" ? T("Type your answer\xE2\x80\xA6") : T("Ask anything\xE2\x80\xA6"), kTextPx, C_FAINT);
    for (int i = from; i < (int)lines.size() && i < from + room; i++) {
        const EditLine& l = lines[(size_t)i];
        font_.draw(c, x0, y, ed_.text.substr(l.start, l.end - l.start), kTextPx, C_TEXT);
        if (i == at) c.fill(x0 + font_.width(ed_.text.substr(l.start, ed_.cur - l.start), kTextPx), y + 1, 2, lh - 4, C_ACCENT);
        y += lh;
    }
    if (from > 0) c.icon(Icon::Down, kWidth - 34, box + 6, 12, C_FAINT);   // more above
    // Suggestions, side by side.
    if (!kb_sugg_.empty()) {
        int n = (int)kb_sugg_.size(), w = kWidth / n;
        for (int i = 0; i < n; i++) {
            int x = i * w, cap = i == 0 ? std::max(18, font_.width("ZL", 11) + 8) + 6 : 0;
            if (i) c.fill(x, kSuggTop + 9, 1, kSuggH - 18, C_EDGE);
            std::string t = font_.fit(kb_sugg_[(size_t)i], 13, w - 14 - cap);
            int tx = x + (w - cap - font_.width(t, 13)) / 2;
            if (cap) draw_cap(c, tx, kSuggTop + 9, "ZL", C_DIM);
            font_.draw(c, tx + cap, kSuggTop + 9, t, 13, C_SOFT);
        }
    }
    // The keys.
    for (int i = 0; i < (int)keys_.size(); i++) {
        const Key& k = keys_[(size_t)i];
        bool sel = i == kb_sel_;
        bool lit = (k.act == KA_SHIFT && kb_shift_) || ((k.act == KA_SIGNS || k.act == KA_MORE) && kb_layer_);
        bool plain = k.act == KA_CHAR || k.act == KA_SPACE;
        c.fill(k.x, k.y, k.w, k.h, sel ? C_ACCENT : plain && k.row ? C_CARD : C_SOLID);
        if (!sel) c.frame(k.x, k.y, k.w, k.h, k.act == KA_SEND && !ed_.empty() ? C_ACCENT : plain && k.row ? C_SEL : C_LINE);
        uint32_t col = sel ? C_SOLID : lit || (k.act == KA_SEND && !ed_.empty()) ? C_ACCENT : k.act == KA_CHAR && k.row ? C_TEXT : C_DIM;
        int mx = k.x + k.w / 2, my = k.y + k.h / 2;
        auto icon = [&](Icon ic, int s) { c.icon(ic, mx - s / 2, my - s / 2, s, col); };
        if (k.act == KA_SHIFT) icon(kb_shift_ == 2 ? Icon::Caps : Icon::Shift, 20);
        else if (k.act == KA_DELETE) icon(Icon::Delete, 22);
        else if (k.act == KA_LAYOUT) icon(Icon::Globe, 18);
        else if (k.act == KA_ENTER) icon(Icon::Enter, 20);
        else {
            std::string t = k.label.empty() ? k.out : k.label;
            int px = k.act != KA_CHAR ? (k.act == KA_SPACE ? 12 : 14) : k.row == 0 ? 15 : 20;
            t = font_.fit(t, px, k.w - 2);
            font_.draw(c, mx - font_.width(t, px) / 2, my - font_.line(px) / 2, t, px, col);
        }
    }
    // A held key's accents, above it.
    if (!kb_alts_.empty() && kb_alt_key_ < (int)keys_.size()) {
        int n = (int)kb_alts_.size(), w = kAltW, h = 48, x = kb_alts_x(), ay = keys_[(size_t)kb_alt_key_].y - h - 8;
        c.fill(x - 3, ay - 3, n * w + 6, h + 6, C_SEL);
        c.frame(x - 3, ay - 3, n * w + 6, h + 6, C_ACCENT);
        for (int i = 0; i < n; i++) {
            if (i == kb_alt_) c.fill(x + i * w, ay, w, h, C_ACCENT);
            font_.draw(c, x + i * w + (w - font_.width(kb_alts_[(size_t)i], 21)) / 2, ay + 9, kb_alts_[(size_t)i], 21, i == kb_alt_ ? C_SOLID : C_TEXT);
        }
    }
    toast_above_ = kSuggTop;
    draw_footer(c, {{K_B, "B", ed_.empty() ? T("Back") : T("Delete")}, {K_Y, "Y", T("Space")}, {K_X, "X", T("Shift")}, {K_L, "L", ""}, {K_R, "R", T("Cursor")},
                    {K_PLUS, "+", T("Send")}});
}

}  // namespace ovl
