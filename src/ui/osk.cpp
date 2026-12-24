// osk.cpp — see osk.hpp.
#include "osk.hpp"

#include "core/i18n.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>

#include "core/util.hpp"

namespace oc::ui {

using kb::Action;
using kb::Key;

// ─────────────────────────────── edited text ───────────────────────────────

std::vector<EditLine> wrap_edit(Gfx& g, const std::string& s, int width, uint8_t style) {
    std::vector<EditLine> out;
    size_t start = 0, i = 0, space_end = std::string::npos;
    int w = 0;
    width = std::max(width, 40);
    while (i < s.size()) {
        if (s[i] == '\n') {
            out.push_back({start, i});
            i++;
            start = i;
            w = 0;
            space_end = std::string::npos;
            continue;
        }
        size_t st = i;
        uint32_t cp = utf8_next(s, i);
        int a = g.advance(cp, style);
        if (w + a > width && st > start) {
            if (space_end != std::string::npos && space_end > start && space_end <= st) {
                out.push_back({start, space_end});
                start = space_end;
                w = 0;
                for (size_t k = start; k < st;) w += g.advance(utf8_next(s, k), style);
            } else {
                out.push_back({start, st});
                start = st;
                w = 0;
            }
            space_end = std::string::npos;
        }
        w += a;
        if (cp == ' ') space_end = i;
    }
    out.push_back({start, s.size()});
    return out;
}

int edit_line_of(const std::vector<EditLine>& lines, size_t offset) {
    for (int i = (int)lines.size() - 1; i >= 0; i--)
        if (lines[(size_t)i].start <= offset) return i;
    return 0;
}

size_t edit_offset_at(Gfx& g, const std::string& s, const EditLine& l, int x, uint8_t style) {
    int w = 0;
    size_t i = l.start;
    while (i < l.end) {
        size_t st = i;
        int a = g.advance(utf8_next(s, i), style);
        if (x < w + a / 2) return st;
        w += a;
    }
    return l.end;
}

int edit_x_of(Gfx& g, const std::string& s, const EditLine& l, size_t offset, uint8_t style) {
    int w = 0;
    size_t i = l.start;
    while (i < l.end && i < offset) w += g.advance(utf8_next(s, i), style);
    return w;
}

// ─────────────────────────────── setup ───────────────────────────────

namespace {

Key special(const std::string& label, Action a, float w = 1.0f) {
    Key k;
    k.label = label;
    k.action = a;
    k.w = w;
    return k;
}

Key chr(const std::string& s, float w = 1.0f) {
    Key k;
    k.out = s;
    k.w = w;
    return k;
}

bool inside(const SDL_Rect& r, int x, int y) { return x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h; }

}  // namespace

void Osk::configure(const OskSettings& s, std::vector<kb::Layout> custom) {
    std::string current = lays_.empty() || lay_ >= lays_.size() ? "" : lays_[lay_]->id;
    set_ = s;
    set_.scale = std::clamp(set_.scale, 0.8f, 1.25f);
    set_.opacity = std::clamp(set_.opacity, 0.6f, 1.0f);
    custom_ = std::move(custom);
    lays_.clear();
    for (const auto& id : set_.layouts)
        if (const kb::Layout* l = kb::find_layout(id, custom_))
            if (std::find(lays_.begin(), lays_.end(), l) == lays_.end()) lays_.push_back(l);
    if (lays_.empty()) lays_.push_back(kb::find_layout("en-us", {}));
    lay_ = 0;
    for (size_t i = 0; i < lays_.size(); i++)
        if (lays_[i]->id == current) lay_ = i;
    page_ = 0;
    built_sig_ = 0;
}

const kb::Layout& Osk::layout() const {
    static const kb::Layout fallback = *kb::find_layout("en-us", {});
    return lays_.empty() || lay_ >= lays_.size() ? fallback : *lays_[lay_];
}

void Osk::show(bool focus) {
    if (lays_.empty()) configure(set_, custom_);
    shown_ = true;
    show_focus_ = focus;
    focus_ = -1;
    built_sig_ = 0;
    page_ = 0;
    ctrl_ = false;
    synced_ = false;
    focus_sug_ = -1;
}

void Osk::hide() {
    shown_ = false;
    popup_ = false;
    touch_ = Touch::None;
    pressed_ = sug_pressed_ = -1;
    a_down_ = b_down_ = zl_down_ = false;
    ctrl_ = false;
}

// ─────────────────────────────── geometry ───────────────────────────────

std::vector<std::vector<Key>> Osk::rows() const {
    std::vector<std::vector<Key>> out;
    if (set_.code_row) out.push_back(kb::code_row());
    const kb::Layout& L = layout();
    std::vector<std::vector<Key>> body = page_ == 0 ? L.rows : kb::symbol_page(page_ - 1, L.currency);
    float widest = 0;
    for (size_t i = 0; i + 1 < body.size(); i++) {
        float u = 0;
        for (const auto& k : body[i]) u += k.w;
        widest = std::max(widest, u);
    }
    for (size_t i = 0; i < body.size(); i++) {
        std::vector<Key> r = body[i];
        if (i + 1 == body.size()) {
            if (page_ != 0 && !r.empty()) {
                // Few keys between the two wide ones: as wide as the rows above.
                float each = std::max(1.0f, (std::max(widest, 10.0f) - 3.0f) / (float)r.size());
                for (auto& k : r) k.w = each;
            }
            Key left = page_ == 0 ? special(shift_ == 2 ? "⇪" : "⇧", Action::Shift, 1.5f)
                                  : special(page_ == 1 ? "#+=" : "123", Action::Symbols, 1.5f);
            r.insert(r.begin(), left);
            r.push_back(special("⌫", Action::Backspace, 1.5f));
        }
        out.push_back(std::move(r));
    }
    std::vector<Key> bottom;
    bottom.push_back(page_ == 0 ? special("?123", Action::Symbols, 1.5f) : special("ABC", Action::Letters, 1.5f));
    bottom.push_back(chr(","));
    if (lays_.size() > 1) {
        std::string code = L.id.substr(0, L.id.find('-'));
        bottom.push_back(special(kb::upper(code.substr(0, 3)), Action::NextLayout));
    }
    if (L.compose == "kana") bottom.push_back(special(katakana_ ? "カナ" : "かな", Action::Kana));
    Key space = special(lays_.size() > 1 ? L.name : L.space, Action::Space, 0);   // takes what is left
    space.out = L.space;   // shown instead when the name doesn't fit
    bottom.push_back(space);
    bottom.push_back(chr("."));
    bottom.push_back(special(shift_ == 1 && !shift_auto_ && multiline ? "⏎" : enter_label, Action::Enter, 1.75f));
    bottom.push_back(special("⌄", Action::Hide));
    out.push_back(std::move(bottom));
    return out;
}

int Osk::reserved(Gfx& g, int sw, int sh) {
    if (!shown_ || set_.place == "floating") return 0;
    build(g, sw, sh);
    return panels_.empty() ? 0 : sh - panels_[0].y;
}

bool Osk::contains(int x, int y) const {
    if (!shown_) return false;
    for (const auto& r : panels_)
        if (inside(r, x, y)) return true;
    for (const auto& r : pop_rc_)
        if (popup_ && inside(r, x, y)) return true;
    return false;
}

void Osk::build(Gfx& g, int sw, int sh) {
    // Rebuilt when anything it depends on changed.
    uint64_t sig = 1469598103934665603ull;
    auto mix = [&](uint64_t v) { sig = (sig ^ v) * 1099511628211ull; };
    mix((uint64_t)sw); mix((uint64_t)sh); mix((uint64_t)page_); mix((uint64_t)shift_ * 2 + shift_auto_); mix(katakana_);
    mix((uint64_t)lay_); mix((uint64_t)g.line_h()); mix(std::hash<std::string>{}(set_.place + enter_label));
    mix((uint64_t)(set_.scale * 100)); mix(set_.code_row); mix(set_.suggest); mix(multiline);
    mix((uint64_t)(int64_t)set_.float_x * 7919 + (uint64_t)(int64_t)set_.float_y);
    mix((uint64_t)(uintptr_t)lays_.data()); mix(lays_.size());
    if (sig == built_sig_ && !keys_.empty()) return;
    built_sig_ = sig;
    built_w_ = sw;
    built_h_ = sh;
    char_w_ = g.char_w();

    const float s = set_.scale;
    kh_ = (int)std::lround(48 * s);
    gap_ = std::max(4, (int)std::lround(6 * s));
    const int pad = 8;
    const int code_h = (int)std::lround(kh_ * 0.78f);
    const int handle_h = 24;   // the floating keyboard's grab bar, at its bottom as on an iPad
    sug_h_ = set_.suggest ? g.line_h() + 16 : 0;
    auto rs = rows();
    int rows_h = 0;
    for (size_t r = 0; r < rs.size(); r++) rows_h += (set_.code_row && r == 0 ? code_h : kh_) + (r ? gap_ : 0);
    const bool floating = set_.place == "floating", split = set_.place == "split";
    int total = sug_h_ + pad * 2 + rows_h + (floating ? handle_h : 0);

    // Where the keys go: vw wide from x0 (split: the two halves of vw are pushed apart).
    int px, py, pw;
    int vw, x0, shift_right = 0;
    if (floating) {
        // Phone-sized, like the iPad's floating keyboard.
        pw = std::min(sw - 16, (int)std::lround(560 * s));
        if (set_.float_x < 0 || set_.float_y < 0) {
            set_.float_x = sw - pw - 16;
            set_.float_y = sh - total - 16;
        }
        set_.float_x = std::clamp(set_.float_x, 0, std::max(0, sw - pw));
        set_.float_y = std::clamp(set_.float_y, 0, std::max(0, sh - total));
        px = set_.float_x;
        py = set_.float_y;
        vw = pw - pad * 2;
        x0 = px + pad;
    } else if (set_.place == "left" || set_.place == "right") {
        pw = std::min(sw, (int)std::lround(std::min(sw * 0.62f, 780.0f * s)));
        px = set_.place == "left" ? 0 : sw - pw;
        py = sh - total;
        vw = pw - pad * 2;
        x0 = px + pad;
    } else {
        px = 0;
        pw = sw;
        py = sh - total;
        if (split) {
            int half = std::min(sw / 2 - 60, (int)std::lround(430 * s));
            vw = half * 2;
            x0 = pad;
            shift_right = sw - pad * 2 - vw;
        } else {
            vw = sw - pad * 2;
            x0 = pad;
        }
    }
    panels_.assign(1, SDL_Rect{px, py, pw, total});
    handle_ = floating ? SDL_Rect{px, py + total - handle_h, pw, handle_h} : SDL_Rect{0, 0, 0, 0};
    int y = py;
    sug_rc_.clear();
    int sug_y = y;
    y += sug_h_ + pad;

    // One key width for the letter rows: the narrowest fit among them.
    float unit = 1e9f;
    size_t first_body = set_.code_row ? 1 : 0;
    for (size_t r = first_body; r + 1 < rs.size(); r++) {
        float u = 0;
        for (const auto& k : rs[r]) u += k.w;
        if (u > 0) unit = std::min(unit, (float)(vw - (int)(rs[r].size() - 1) * gap_) / u);
    }
    if (unit > 1e8f) unit = (float)vw / 10.0f;

    // The highlight stays where it was: the same row, the nearest key.
    int frow = -1, fcx = 0;
    if (focus_ >= 0 && focus_ < (int)keys_.size()) {
        frow = keys_[(size_t)focus_].row;
        fcx = keys_[(size_t)focus_].rc.x + keys_[(size_t)focus_].rc.w / 2;
    }
    keys_.clear();
    for (size_t r = 0; r < rs.size(); r++) {
        auto& row = rs[r];
        bool code = set_.code_row && r == 0;
        bool bottom = r + 1 == rs.size();
        int h = code ? code_h : kh_;
        int n = (int)row.size();
        float u = 0;
        for (const auto& k : row) u += k.w;
        float ru = unit;
        if (code) ru = (float)(vw - (n - 1) * gap_) / u;
        if (bottom) {
            float left = (float)(vw - (n - 1) * gap_) / unit - u;
            for (auto& k : row)
                if (k.action == Action::Space) k.w = std::max(2.0f, left);
            u = 0;
            for (const auto& k : row) u += k.w;
            ru = std::min(unit, (float)(vw - (n - 1) * gap_) / u);
        }
        float row_w = u * ru + (float)((n - 1) * gap_);
        float x = (float)x0 + ((float)vw - row_w) / 2.0f;
        for (const auto& k : row) {
            int kx = (int)std::lround(x), kw = (int)std::lround(k.w * ru);
            x += k.w * ru + (float)gap_;
            if (shift_right) {
                int mid = x0 + vw / 2;
                if (k.action == Action::Space && kx < mid && kx + kw > mid + gap_) {
                    // The space bar: one piece on each side.
                    Placed a{k, SDL_Rect{kx, y, mid - gap_ / 2 - kx, h}, (int)r};
                    Placed b{k, SDL_Rect{mid + gap_ / 2 + shift_right, y, kx + kw - mid - gap_ / 2, h}, (int)r};
                    keys_.push_back(a);
                    keys_.push_back(b);
                    continue;
                }
                if (kx + kw / 2 >= mid) kx += shift_right;
            }
            keys_.push_back(Placed{k, SDL_Rect{kx, y, kw, h}, (int)r});
        }
        y += h + gap_;
    }

    if (set_.suggest) {
        // Up to four cells across the bar (built for the suggestions at draw time).
        int bx = px + pad, bw = pw - pad * 2;
        int n = std::min<int>(4, (int)sugs_.size());
        for (int i = 0; i < n; i++) sug_rc_.push_back(SDL_Rect{bx + bw * i / n, sug_y, bw / n, sug_h_});
    }
    if (frow >= 0) {
        frow = std::min(frow, (int)rs.size() - 1);
        int best = -1, best_d = 1 << 30;
        for (size_t i = 0; i < keys_.size(); i++) {
            if (keys_[i].row != frow) continue;
            int d = std::abs(keys_[i].rc.x + keys_[i].rc.w / 2 - fcx);
            if (d < best_d) { best_d = d; best = (int)i; }
        }
        focus_ = best;
    }
    if (focus_ >= (int)keys_.size()) focus_ = (int)keys_.size() - 1;
    if (focus_ < 0)
        for (size_t i = 0; i < keys_.size(); i++)
            if (keys_[i].row == (set_.code_row ? 1 : 0)) { focus_ = (int)i; break; }
}

int Osk::key_at(int x, int y) const {
    int best = -1, best_d = 1 << 30;
    for (size_t i = 0; i < keys_.size(); i++) {
        const SDL_Rect& r = keys_[i].rc;
        int dx = x < r.x ? r.x - x : (x >= r.x + r.w ? x - (r.x + r.w - 1) : 0);
        int dy = y < r.y ? r.y - y : (y >= r.y + r.h ? y - (r.y + r.h - 1) : 0);
        int d = dx * dx + dy * dy * 4;
        if (d < best_d) { best_d = d; best = (int)i; }
    }
    return best_d <= (gap_ + 8) * (gap_ + 8) * 4 ? best : -1;
}

// ─────────────────────────────── drawing ───────────────────────────────

void Osk::sync(const kb::Editor& ed) {
    if (synced_ && ed.text == sync_text_ && ed.cur == sync_cur_) return;
    bool changed = !synced_ || ed.text != sync_text_;
    synced_ = true;
    sync_text_ = ed.text;
    sync_cur_ = ed.cur;
    if (changed && autocap && shift_ != 2 && page_ == 0 && layout().compose.empty()) {
        std::string before = ed.text.substr(0, ed.cur);
        bool cap = before.empty() || ends_with(before, ". ") || ends_with(before, "! ") || ends_with(before, "? ") ||
                   before.back() == '\n';
        shift_ = cap ? 1 : 0;
        shift_auto_ = cap;
    }
    sugs_ = set_.suggest && suggest ? suggest(ed) : std::vector<Suggestion>{};
    if (sugs_.size() > 4) sugs_.resize(4);
    if (focus_sug_ >= (int)sugs_.size()) focus_sug_ = sugs_.empty() ? -1 : (int)sugs_.size() - 1;
    built_sig_ = 0;   // the suggestion cells change with them
}

void Osk::draw(Gfx& g, const Theme& th, int sw, int sh, const kb::Editor& ed, int64_t now) {
    (void)now;
    if (!shown_) return;
    sync(ed);
    build(g, sw, sh);
    const uint8_t a = (uint8_t)std::lround(255 * set_.opacity);
    const int lh = g.line_h();
    const bool floating = set_.place == "floating";
    // The iPad's keyboard: a tray a little lighter than the page, letter keys
    // lighter still, the other keys between, each with a thin shadow.
    const bool light = (((th.bg >> 16) & 255) * 299 + ((th.bg >> 8) & 255) * 587 + (th.bg & 255) * 114) / 1000 > 128;
    const uint32_t tray = blend(th.bg, th.text, light ? 0.13f : 0.11f);
    const uint32_t key_c = light ? th.bg : blend(th.bg, th.text, 0.33f);
    const uint32_t key2_c = blend(th.bg, th.text, light ? 0.30f : 0.20f);
    const uint32_t shade = blend(tray, 0x000000, light ? 0.28f : 0.6f);
    const int rad = std::max(4, (int)std::lround(7 * set_.scale));
    for (const auto& p : panels_) {
        if (floating) {
            // Floating: rounded, lifted off the page by a soft shadow.
            for (int k = 3; k >= 1; k--)
                g.fill_round(p.x - k * 3, p.y - k * 3 + 6, p.w + k * 6, p.h + k * 6, 16 + k * 3, 0x000000,
                             (uint8_t)std::lround((double)a * (0.07 * (4 - k))));
            g.fill_round(p.x - 1, p.y - 1, p.w + 2, p.h + 2, 17, th.border, a);
            g.fill_round(p.x, p.y, p.w, p.h, 16, tray, a);
        } else {
            g.fill(p.x, p.y, p.w, p.h, tray, a);
            g.hline(p.x, p.y, p.w, th.border);
            if (set_.place == "left" || set_.place == "right") g.vline(set_.place == "left" ? p.x + p.w - 1 : p.x, p.y, p.h, th.border);
        }
    }
    if (handle_.w) {
        // The grab bar: a pill at the bottom, as on an iPad.
        int gw = 64, gh = 6;
        g.fill_round(handle_.x + (handle_.w - gw) / 2, handle_.y + (handle_.h - gh) / 2 - 2, gw, gh, 3, th.muted, a);
    }

    // The suggestion bar, or what the buttons do.
    if (set_.suggest && !panels_.empty()) {
        const SDL_Rect& p = panels_[0];
        int by = p.y;
        if (!sugs_.empty()) {
            for (size_t i = 0; i < sug_rc_.size() && i < sugs_.size(); i++) {
                const SDL_Rect& r = sug_rc_[i];
                bool hot = (show_focus_ && focus_sug_ == (int)i) || (touch_ == Touch::Suggestion && sug_pressed_ == (int)i);
                if (hot) g.fill_round(r.x + 2, r.y + 4, r.w - 4, r.h - 8, rad, key_c);
                if (i) g.vline(r.x, r.y + 8, r.h - 16, th.border);
                int tx = r.x + 12, ty = r.y + (r.h - lh) / 2;
                tx = g.text(tx, ty, sugs_[i].label, i == 0 ? th.text : th.text, i == 0 ? kBold : kRegular, r.w - 24);
                if (!sugs_[i].detail.empty() && tx < r.x + r.w - 40)
                    g.text(tx + g.char_w(), ty, sugs_[i].detail, th.muted, kRegular, r.x + r.w - 12 - tx - g.char_w());
                if (show_focus_ && focus_sug_ == (int)i) g.fill(r.x + 8, r.y + r.h - 6, r.w - 16, 2, th.primary);
            }
        } else {
            int ty = by + (sug_h_ - lh) / 2;
            int x = p.x + 16;
            x = g.text(x, ty, layout().name, th.muted);
            if (ctrl_) g.text(x + g.char_w() * 2, ty, T("ctrl: A all · C copy · X cut · V paste · Z undo · Y redo"), th.warning);
            else {
                struct H { const char* b; const char* l; };
                const H normal[] = {{"A", T("type")}, {"B", "⌫"}, {"Y", T("space")}, {"X", "⇧"}, {"L R", T("move")}, {"ZR", enter_label.c_str()}, {"+", T("layout")}, {"−", T("hide")}};
                const H dual[] = {{"L", T("left key")}, {"R", T("right key")}, {"B", "⌫"}, {"Y", T("space")}, {"X", "⇧"}, {"ZR", enter_label.c_str()}, {"−", T("hide")}};
                std::vector<H> hs(set_.dual ? std::begin(dual) : std::begin(normal), set_.dual ? std::end(dual) : std::end(normal));
                int w = 0;
                for (const auto& h : hs) w += g.width(h.b, kBold) + g.char_w() + g.width(h.l) + g.char_w() * 2;
                int hx = p.x + p.w - 16 - w;
                if (hx > x + g.char_w() * 2)
                    for (const auto& h : hs) {
                        hx = g.text(hx, ty, h.b, th.text, kBold);
                        hx = g.text(hx + g.char_w(), ty, h.l, th.muted) + g.char_w() * 2;
                    }
            }
        }
    }

    // Keys.
    for (size_t i = 0; i < keys_.size(); i++) {
        const Placed& p = keys_[i];
        const Key& k = p.key;
        const SDL_Rect& r = p.rc;
        bool down = (touch_ == Touch::Key || touch_ == Touch::Popup || touch_ == Touch::Cursor) && pressed_ == (int)i;
        if (!down && a_down_ && a_key_ == (int)i) down = true;
        bool plain = k.action == Action::Char || k.action == Action::Space;
        uint32_t bg = plain ? key_c : key2_c, fg = th.text;
        uint8_t style = kRegular;
        // Send in the iPad's blue; shift turns white while it's on.
        if (k.action == Action::Enter) { bg = th.secondary; fg = 0xffffff; }
        if (k.action == Action::Shift && shift_ >= 1) { bg = light ? th.text : blend(th.text, 0xffffff, 0.5f); fg = th.bg; }
        if (k.action == Action::Ctrl && ctrl_) { bg = th.warning; fg = th.bg; }
        if (k.action == Action::Space) fg = th.muted;
        if (down) bg = plain ? key2_c : key_c;
        bool ring = false;
        uint32_t ring_c = th.primary;
        if (set_.dual && ((int)i == dual_l_ || (int)i == dual_r_)) {
            ring = true;
            ring_c = (int)i == dual_l_ ? th.primary : th.accent;
        } else if (show_focus_ && focus_sug_ < 0 && focus_ == (int)i && !set_.dual) {
            ring = true;
            ring_c = k.action == Action::Enter || (k.action == Action::Shift && shift_ >= 1) ? th.text : th.primary;
        }
        if (ring) g.fill_round(r.x - 3, r.y - 3, r.w + 6, r.h + 6, rad + 3, ring_c);
        else g.fill_round(r.x, r.y + 1, r.w, r.h, rad, shade, a);
        g.fill_round(r.x, r.y, r.w, r.h, rad, bg, a);
        std::string label = k.action == Action::Char ? k.shown(shifted()) : k.label;
        int tw = g.width(label, style);
        if (k.action == Action::Space && tw > r.w - 16) {
            label = k.out;
            tw = g.width(label, style);
        }
        int tx = r.x + std::max(4, (r.w - tw) / 2), ty = r.y + (r.h - lh) / 2;
        g.text(tx, ty, label, fg, style, r.w - 8);
        // Caps lock: a bar under the arrow.
        if (k.action == Action::Shift && shift_ == 2) g.fill(r.x + r.w / 2 - 8, ty + lh - 2, 16, 2, fg);
    }

    // The key under the finger, larger above it.
    if (touch_ == Touch::Key && !popup_ && pressed_ >= 0 && pressed_ < (int)keys_.size() &&
        keys_[(size_t)pressed_].key.action == Action::Char) {
        const Placed& p = keys_[(size_t)pressed_];
        std::string label = p.key.shown(shifted());
        int bw = std::max(p.rc.w + 16, g.width(label, kBold) + 28), bh = p.rc.h + 12;
        int bx = std::clamp(p.rc.x + p.rc.w / 2 - bw / 2, 0, sw - bw), by = std::max(0, p.rc.y - bh - 6);
        g.fill_round(bx - 1, by, bw + 2, bh + 3, rad + 2, shade);
        g.fill_round(bx, by, bw, bh, rad + 2, key_c);
        g.text(bx + (bw - g.width(label, kBold)) / 2, by + (bh - lh) / 2, label, th.text, kBold);
    }

    // Long-press alternatives, on a key-coloured tray.
    if (popup_) {
        if (!pop_rc_.empty()) {
            const SDL_Rect& f = pop_rc_.front();
            const SDL_Rect& l = pop_rc_.back();
            g.fill_round(f.x - 4, f.y - 4, l.x + l.w - f.x + 8, f.h + 11, rad + 4, shade);
            g.fill_round(f.x - 4, f.y - 4, l.x + l.w - f.x + 8, f.h + 8, rad + 4, key_c);
        }
        for (size_t i = 0; i < pop_rc_.size() && i < pop_.size(); i++) {
            const SDL_Rect& r = pop_rc_[i];
            bool sel = (int)i == pop_sel_;
            if (sel) g.fill_round(r.x + 2, r.y + 2, r.w - 4, r.h - 4, rad, th.secondary);
            g.text(r.x + (r.w - g.width(pop_[i], kBold)) / 2, r.y + (r.h - lh) / 2, pop_[i], sel ? 0xffffff : th.text, kBold);
        }
    }
}

uint64_t Osk::state_key() const {
    uint64_t k = 1469598103934665603ull;
    auto mix = [&](uint64_t v) { k = (k ^ v) * 1099511628211ull; };
    mix(shown_); mix((uint64_t)page_); mix((uint64_t)shift_); mix(ctrl_); mix(katakana_); mix(lay_);
    mix((uint64_t)(focus_ + 1)); mix((uint64_t)(focus_sug_ + 1)); mix(show_focus_); mix((uint64_t)(pressed_ + 1));
    mix(popup_); mix((uint64_t)pop_sel_); mix((uint64_t)touch_); mix(a_down_); mix(sugs_.size());
    mix((uint64_t)(int64_t)set_.float_x); mix((uint64_t)(int64_t)set_.float_y);
    mix((uint64_t)(dual_l_ + 1) * 977 + (uint64_t)(dual_r_ + 1));
    return k;
}

bool Osk::animating(int64_t now) const {
    (void)now;
    if (!shown_) return false;
    if (a_down_ && !popup_) return true;
    if (b_down_ && releases_) return true;
    return touch_ == Touch::Key && pressed_ >= 0;
}

// ─────────────────────────────── typing ───────────────────────────────

std::vector<std::string> Osk::alternatives(const Key& k) const {
    if (k.action != Action::Char) return {};
    if (!k.more.empty()) {
        if (!shifted()) return k.more;
        std::vector<std::string> up;
        for (const auto& m : k.more) up.push_back(kb::upper(m));
        return up;
    }
    return kb::accents_for(k.typed(shifted()));
}

void Osk::type(const std::string& s, kb::Editor& ed, int64_t now) {
    if (ctrl_) {
        ctrl_combo(s, ed);
        ctrl_ = false;
        return;
    }
    if (s == " ") {
        size_t c = ed.cur;
        if (autocap && now - space_ms_ < 700 && !ed.has_selection() && c >= 2 && ed.text[c - 1] == ' ' &&
            std::isalnum((unsigned char)ed.text[c - 2])) {
            ed.backspace();
            ed.insert(". ");
            space_ms_ = 0;
        } else {
            ed.insert(" ");
            space_ms_ = now;
        }
        if (page_ != 0) page_ = 0;   // back to the letters after a space, as on a phone
        return;
    }
    const std::string& mode = layout().compose;
    if (page_ == 0 && !mode.empty()) ed.compose(s, mode, katakana_);
    else ed.insert(s);
    if (shift_ == 1) shift_ = 0;
}

void Osk::backspace(kb::Editor& ed, bool word) {
    if (word) {
        if (!ed.has_selection()) ed.word_left(true);
        ed.backspace();
        return;
    }
    if (page_ == 0 && layout().compose == "hangul") ed.compose_backspace("hangul");
    else ed.backspace();
}

void Osk::shift_key(int64_t now) {
    shift_auto_ = false;
    if (shift_ == 2) shift_ = 0;
    else if (shift_ == 1 && now - shift_ms_ < 400) shift_ = 2;   // twice quickly: caps lock
    else shift_ = shift_ == 1 ? 0 : 1;
    shift_ms_ = now;
}

void Osk::ctrl_combo(const std::string& s, kb::Editor& ed) {
    std::string c = to_lower(s);
    if (c == "a") ed.select_all();
    else if (c == "c") { if (ed.has_selection()) clipboard = ed.selected(); }
    else if (c == "x") { if (ed.has_selection()) { clipboard = ed.selected(); ed.insert(""); } }
    else if (c == "v") { if (!clipboard.empty()) ed.insert(clipboard); }
    else if (c == "z") ed.undo();
    else if (c == "y") ed.redo();
    else if (c == "w") backspace(ed, true);
    else if (c == "u") { ed.home(true); if (ed.has_selection()) ed.insert(""); }
    else if (c == "k") { ed.end(true); if (ed.has_selection()) ed.insert(""); }
    else if (c == "e") ed.end();
    else ed.insert(s);
}

void Osk::apply(const Suggestion& s, kb::Editor& ed) {
    ed.replace_word(s.text, s.extra);
    if (shift_ == 1) shift_ = 0;
}

void Osk::activate(const Key& k, kb::Editor& ed, int64_t now) {
    bool sel = shift_ > 0;
    if (on_click) on_click();
    switch (k.action) {
        case Action::Char: type(k.typed(shifted()), ed, now); break;
        case Action::Shift: shift_key(now); break;
        case Action::Backspace: backspace(ed, ctrl_); ctrl_ = false; break;
        case Action::Enter:
            if (shift_ == 1 && !shift_auto_ && multiline) {
                ed.insert("\n");
                shift_ = 0;
            } else emit(OskEvent::Enter);
            break;
        case Action::Space: type(" ", ed, now); break;
        case Action::Symbols: page_ = page_ == 1 ? 2 : 1; break;
        case Action::Letters: page_ = 0; break;
        case Action::NextLayout:
            if (lays_.size() > 1) {
                lay_ = (lay_ + 1) % lays_.size();
                page_ = 0;
            }
            break;
        case Action::Hide:
        case Action::Esc: emit(OskEvent::Hide); break;
        case Action::Tab: emit(OskEvent::Tab); break;
        case Action::Ctrl: ctrl_ = !ctrl_; break;
        case Action::Left: ctrl_ ? ed.word_left(sel) : ed.left(sel); ctrl_ = false; break;
        case Action::Right: ctrl_ ? ed.word_right(sel) : ed.right(sel); ctrl_ = false; break;
        case Action::Up: ed.up(sel); break;
        case Action::Down: ed.down(sel); break;
        case Action::Kana: katakana_ = !katakana_; break;
    }
}

void Osk::open_popup(int idx) {
    if (idx < 0 || idx >= (int)keys_.size()) return;
    pop_ = alternatives(keys_[(size_t)idx].key);
    if (pop_.empty()) return;
    popup_ = true;
    pop_key_ = idx;
    pop_sel_ = 0;
    const SDL_Rect& r = keys_[(size_t)idx].rc;
    int cw = std::max((int)std::lround(44 * set_.scale), std::min(r.w, (int)std::lround(64 * set_.scale))), n = (int)pop_.size();
    int total = cw * n;
    int x = std::clamp(r.x + r.w / 2 - total / 2, 8, std::max(8, built_w_ - total - 8));
    int y = std::max(0, r.y - kh_ - gap_ - 4);
    pop_rc_.clear();
    for (int i = 0; i < n; i++) pop_rc_.push_back(SDL_Rect{x + i * cw, y, cw, kh_});
}

// ─────────────────────────────── controller ───────────────────────────────

void Osk::move_focus(int dx, int dy) {
    if (keys_.empty()) return;
    if (focus_ < 0 || focus_ >= (int)keys_.size()) {
        focus_ = 0;
        for (size_t i = 0; i < keys_.size(); i++)
            if (keys_[i].row == (set_.code_row ? 1 : 0)) { focus_ = (int)i; break; }
        return;
    }
    if (focus_sug_ >= 0) {
        if (dx) focus_sug_ = std::clamp(focus_sug_ + dx, 0, (int)sugs_.size() - 1);
        if (dy > 0) focus_sug_ = -1;
        return;
    }
    int row = keys_[(size_t)focus_].row;
    if (dx) {
        std::vector<int> in;
        for (size_t i = 0; i < keys_.size(); i++)
            if (keys_[i].row == row) in.push_back((int)i);
        auto it = std::find(in.begin(), in.end(), focus_);
        int pos = (int)(it - in.begin());
        int n = (int)in.size();
        focus_ = in[(size_t)(((pos + dx) % n + n) % n)];
        return;
    }
    if (dy) {
        int target = row + dy;
        if (target < 0) {
            if (!sugs_.empty()) focus_sug_ = 0;
            return;
        }
        const SDL_Rect& r = keys_[(size_t)focus_].rc;
        int cx = r.x + r.w / 2, best = -1, best_d = 1 << 30;
        for (size_t i = 0; i < keys_.size(); i++) {
            if (keys_[i].row != target) continue;
            const SDL_Rect& o = keys_[i].rc;
            int d = std::abs(o.x + o.w / 2 - cx);
            if (d < best_d) { best_d = d; best = (int)i; }
        }
        if (best >= 0) focus_ = best;
    }
}

bool Osk::press(Btn b, kb::Editor& ed, int64_t now) {
    if (!shown_) return false;
    show_focus_ = true;
    if (popup_) {
        if (b == Btn::Left) pop_sel_ = std::max(0, pop_sel_ - 1);
        else if (b == Btn::Right) pop_sel_ = std::min((int)pop_.size() - 1, pop_sel_ + 1);
        else if (b == Btn::A && !a_down_) {
            type(pop_[(size_t)pop_sel_], ed, now);
            popup_ = false;
        } else if (b == Btn::B) popup_ = false;
        return true;
    }
    if (focus_ < 0) move_focus(0, 0);
    switch (b) {
        case Btn::Up: move_focus(0, -1); break;
        case Btn::Down: move_focus(0, 1); break;
        case Btn::Left: move_focus(-1, 0); break;
        case Btn::Right: move_focus(1, 0); break;
        case Btn::A:
            if (focus_sug_ >= 0 && focus_sug_ < (int)sugs_.size()) {
                apply(sugs_[(size_t)focus_sug_], ed);
                focus_sug_ = -1;
                break;
            }
            if (focus_ >= 0 && focus_ < (int)keys_.size()) {
                Key k = keys_[(size_t)focus_].key;
                if (k.action == Action::Char && releases_ && !alternatives(k).empty()) {
                    // Typed when A comes up; held, it shows the accents.
                    a_down_ = true;
                    a_key_ = focus_;
                    a_since_ = now;
                } else activate(k, ed, now);
            }
            break;
        case Btn::B:
            backspace(ed, ctrl_);
            ctrl_ = false;
            b_down_ = true;
            b_since_ = now;
            b_next_ = now + 450;
            break;
        case Btn::Y: type(" ", ed, now); break;
        case Btn::X: shift_key(now); break;
        case Btn::L:
            if (set_.dual && dual_l_ >= 0 && dual_l_ < (int)keys_.size()) {
                Key k = keys_[(size_t)dual_l_].key;
                activate(k, ed, now);
            } else ed.left();
            break;
        case Btn::R:
            if (set_.dual && dual_r_ >= 0 && dual_r_ < (int)keys_.size()) {
                Key k = keys_[(size_t)dual_r_].key;
                activate(k, ed, now);
            } else ed.right();
            break;
        case Btn::ZL:
            if (releases_ && set_.place == "floating") {
                // Held, the right stick moves the keyboard; let go untouched, it is a press.
                zl_down_ = true;
                zl_used_ = false;
                break;
            }
            if (!sugs_.empty()) apply(sugs_[0], ed);
            else page_ = page_ == 0 ? 1 : 0;
            break;
        case Btn::ZR: emit(OskEvent::Enter); break;
        case Btn::Plus:
            if (lays_.size() > 1) {
                lay_ = (lay_ + 1) % lays_.size();
                page_ = 0;
            }
            break;
        case Btn::Minus: emit(OskEvent::Hide); break;
    }
    return true;
}

void Osk::release(Btn b, kb::Editor& ed, int64_t now) {
    releases_ = true;
    if (b == Btn::A && a_down_) {
        a_down_ = false;
        if (popup_) {
            if (pop_sel_ >= 0 && pop_sel_ < (int)pop_.size()) type(pop_[(size_t)pop_sel_], ed, now);
            popup_ = false;
        } else if (a_key_ >= 0 && a_key_ < (int)keys_.size()) {
            activate(keys_[(size_t)a_key_].key, ed, now);
        }
        a_key_ = -1;
    }
    if (b == Btn::B) b_down_ = false;
    if (b == Btn::ZL && zl_down_) {
        zl_down_ = false;
        if (zl_used_) emit(OskEvent::Moved);
        else if (!sugs_.empty()) apply(sugs_[0], ed);
        else page_ = page_ == 0 ? 1 : 0;
    }
}

void Osk::nudge(float dx, float dy) {
    nudge_x_ += dx;
    nudge_y_ += dy;
    int ix = (int)nudge_x_, iy = (int)nudge_y_;
    if (!ix && !iy) return;
    nudge_x_ -= (float)ix;
    nudge_y_ -= (float)iy;
    set_.float_x += ix;
    set_.float_y += iy;
    zl_used_ = true;
}

void Osk::sticks(float lx, float ly, float rx, float ry) {
    if (!set_.dual || keys_.empty()) return;
    int minx = 1 << 30, maxx = -(1 << 30), miny = 1 << 30, maxy = -(1 << 30);
    for (const auto& k : keys_) {
        minx = std::min(minx, k.rc.x);
        maxx = std::max(maxx, k.rc.x + k.rc.w);
        miny = std::min(miny, k.rc.y);
        maxy = std::max(maxy, k.rc.y + k.rc.h);
    }
    int mid = (minx + maxx) / 2;
    auto pick = [&](float sx, float sy, bool right) {
        float hw = (float)(mid - minx) / 2.0f, hh = (float)(maxy - miny) / 2.0f;
        float cx = right ? (float)mid + hw : (float)minx + hw, cy = (float)miny + hh;
        float x = cx + sx * hw, y = cy - sy * hh;
        int best = -1;
        float best_d = 1e18f;
        for (size_t i = 0; i < keys_.size(); i++) {
            const SDL_Rect& r = keys_[i].rc;
            float kx = (float)r.x + (float)r.w / 2.0f, ky = (float)r.y + (float)r.h / 2.0f;
            if ((kx >= (float)mid) != right) continue;
            float d = (kx - x) * (kx - x) + (ky - y) * (ky - y) * 1.5f;
            if (d < best_d) { best_d = d; best = (int)i; }
        }
        return best;
    };
    dual_l_ = pick(lx, ly, false);
    dual_r_ = pick(rx, ry, true);
    show_focus_ = true;
}

void Osk::tick(kb::Editor& ed, int64_t now) {
    if (!shown_) return;
    if (a_down_ && !popup_ && now - a_since_ >= 420) open_popup(a_key_);
    if (b_down_ && releases_ && now >= b_next_) {
        backspace(ed, now - b_since_ > 1800);
        b_next_ = now + 60;
    }
    if (touch_ == Touch::Key && pressed_ >= 0 && pressed_ < (int)keys_.size()) {
        const Key& k = keys_[(size_t)pressed_].key;
        if (k.action == Action::Char && !popup_ && now - press_ms_ >= 400) {
            open_popup(pressed_);
            if (popup_) touch_ = Touch::Popup;
        } else if (k.action == Action::Backspace && now >= rep_next_) {
            backspace(ed, now - press_ms_ > 1800);
            rep_next_ = now + 60;
        }
    }
}

// ─────────────────────────────── touch ───────────────────────────────

bool Osk::touch_down(int x, int y, kb::Editor& ed, int64_t now) {
    if (!contains(x, y)) return false;
    show_focus_ = false;
    tx0_ = x;
    ty0_ = y;
    pressed_ = sug_pressed_ = -1;
    touch_ = Touch::None;
    if (popup_) popup_ = false;
    if (handle_.w && inside(handle_, x, y)) {
        touch_ = Touch::Handle;
        hx0_ = set_.float_x;
        hy0_ = set_.float_y;
        return true;
    }
    for (size_t i = 0; i < sug_rc_.size() && i < sugs_.size(); i++)
        if (inside(sug_rc_[i], x, y)) {
            touch_ = Touch::Suggestion;
            sug_pressed_ = (int)i;
            return true;
        }
    int k = key_at(x, y);
    if (k < 0) return true;   // on the keyboard, between keys
    touch_ = Touch::Key;
    pressed_ = k;
    press_ms_ = now;
    if (keys_[(size_t)k].key.action == Action::Backspace) {
        backspace(ed, ctrl_);
        ctrl_ = false;
        rep_next_ = now + 450;
    }
    return true;
}

void Osk::touch_move(int x, int y, kb::Editor& ed, int64_t now) {
    switch (touch_) {
        case Touch::Handle:
            set_.float_x = hx0_ + (x - tx0_);
            set_.float_y = hy0_ + (y - ty0_);
            break;
        case Touch::Popup:
            for (size_t i = 0; i < pop_rc_.size(); i++) {
                const SDL_Rect& r = pop_rc_[i];
                if (x >= r.x && x < r.x + r.w) pop_sel_ = (int)i;
            }
            if (!pop_rc_.empty()) {
                if (x < pop_rc_.front().x) pop_sel_ = 0;
                if (x >= pop_rc_.back().x + pop_rc_.back().w) pop_sel_ = (int)pop_rc_.size() - 1;
            }
            break;
        case Touch::Key: {
            if (pressed_ < 0 || pressed_ >= (int)keys_.size()) break;
            Action a = keys_[(size_t)pressed_].key.action;
            if (a == Action::Space && std::abs(x - tx0_) > 16) {
                // Sliding on the space bar moves the cursor.
                touch_ = Touch::Cursor;
                drag_x_ = tx0_;
                touch_move(x, y, ed, now);
                break;
            }
            if (a == Action::Backspace) break;
            int k = key_at(x, y);
            if (k >= 0 && k != pressed_) {
                pressed_ = k;
                press_ms_ = now;
            }
            break;
        }
        case Touch::Cursor: {
            int step = std::max(8, char_w_);
            while (x - drag_x_ >= step) { ed.right(); drag_x_ += step; }
            while (drag_x_ - x >= step) { ed.left(); drag_x_ -= step; }
            break;
        }
        default: break;
    }
}

void Osk::touch_up(int x, int y, kb::Editor& ed, int64_t now) {
    switch (touch_) {
        case Touch::Handle:
            // Near an edge, it goes to the edge.
            if (!panels_.empty()) {
                const SDL_Rect& p = panels_[0];
                const int snap = 32;
                if (set_.float_x < snap) set_.float_x = 0;
                if (set_.float_x + p.w > built_w_ - snap) set_.float_x = built_w_ - p.w;
                if (set_.float_y < snap) set_.float_y = 0;
                if (set_.float_y + p.h > built_h_ - snap) set_.float_y = built_h_ - p.h;
            }
            emit(OskEvent::Moved);
            break;
        case Touch::Popup:
            if (pop_sel_ >= 0 && pop_sel_ < (int)pop_.size()) type(pop_[(size_t)pop_sel_], ed, now);
            popup_ = false;
            break;
        case Touch::Key:
            if (pressed_ >= 0 && pressed_ < (int)keys_.size() && keys_[(size_t)pressed_].key.action != Action::Backspace) {
                Key k = keys_[(size_t)pressed_].key;   // activate() may rebuild the keys
                activate(k, ed, now);
            }
            break;
        case Touch::Suggestion:
            if (sug_pressed_ >= 0 && sug_pressed_ < (int)sugs_.size() && sug_pressed_ < (int)sug_rc_.size() &&
                inside(sug_rc_[(size_t)sug_pressed_], x, y)) {
                Suggestion s = sugs_[(size_t)sug_pressed_];
                apply(s, ed);
            }
            break;
        default: break;
    }
    touch_ = Touch::None;
    pressed_ = sug_pressed_ = -1;
}

}  // namespace oc::ui
