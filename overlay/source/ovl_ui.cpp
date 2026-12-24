// ovl_ui.cpp: how the overlay looks and moves: its header and tabs, the
// lists, the chat and the model picker (the keyboard is in ovl_kb.cpp).
#include "ovl_ui.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace ovl {

// ── Small parts ──

uint32_t App::pulse(uint32_t col) {
    animate(90);
    unsigned a = 90 + (unsigned)(165.0 * (0.5 + 0.5 * std::sin((double)now_ / 200.0)));
    return (a << 24) | (col & 0xFFFFFF);
}

// Three squares that light up in turn: something is being done.
void App::draw_working(Canvas& c, int x, int y, uint32_t col) {
    animate(140);
    int on = (int)(now_ / 280 % 4);
    for (int i = 0; i < 3; i++) c.fill(x + i * 8, y, 5, 5, i == on ? col : C_EDGE);
}

int App::draw_cap(Canvas& c, int x, int y, const char* cap, uint32_t col) {
    int tw = font_.width(cap, 11), w = std::max(18, tw + 8);
    c.frame(x, y, w, 18, C_EDGE);
    font_.draw(c, x + (w - tw) / 2, y + 2, cap, 11, col);
    return w;
}

void App::draw_button(Canvas& c, int x, int y, int w, int h, const char* cap, const std::string& label, uint64_t key, bool main) {
    c.fill(x, y, w, h, main ? C_ACCENT : C_CARD);
    if (!main) c.frame(x, y, w, h, C_EDGE);
    int cw = std::max(18, font_.width(cap, 11) + 8);
    std::string t = font_.fit(label, 14, w - cw - 18);
    int tx = x + (w - cw - 8 - font_.width(t, 14)) / 2, cy = y + (h - 18) / 2;
    c.frame(tx, cy, cw, 18, main ? 0xFF885544 : C_EDGE);
    font_.draw(c, tx + (cw - font_.width(cap, 11)) / 2, cy + 2, cap, 11, main ? C_SOLID : C_DIM);
    font_.draw(c, tx + cw + 8, y + (h - font_.line(14)) / 2, t, 14, main ? C_SOLID : C_TEXT);
    hits_.push_back({x, y, w, h, key, ACT_NONE});
}

// What the buttons do here; a tap on one presses it.
void App::draw_footer(Canvas& c, const std::vector<Hint>& hints) {
    int top = kHeight - kFooter, x = kPad;
    c.fill(0, top, kWidth, 1, C_LINE);
    for (const auto& h : hints) {
        // Two buttons for one thing (L and R): their caps side by side.
        int w = std::max(18, font_.width(h.cap, 11) + 8) + (h.label.empty() ? 0 : 6 + font_.width(h.label, 13));
        if (x + w > kWidth - 8) break;
        int cw = draw_cap(c, x, top + 11, h.cap, C_SOFT);
        font_.draw(c, x + cw + 6, top + 11, h.label, 13, C_DIM);
        hits_.push_back({x - 4, top, w + (h.label.empty() ? 6 : 12), kFooter, h.key, ACT_NONE});
        x += w + (h.label.empty() ? 4 : 16);
    }
}

// An icon and a few words where a list would be.
void App::note_lines(Canvas& c, int top, Icon icon, const std::string& text) {
    c.icon(icon, (kWidth - 36) / 2, top + 54, 36, C_EDGE);
    int y = top + 106;
    for (const auto& l : font_.wrap(text, 15, kWidth - 5 * kPad)) {
        font_.draw(c, (kWidth - font_.width(l, 15)) / 2, y, l, 15, C_DIM);
        y += font_.line(15) + 2;
    }
}

// ── The panel ──

void App::draw(Canvas& c) {
    dirty_ = false;
    anim_at_ = 0;
    hits_.clear();
    c.clear(0);
    if (!shown_) { draw_banner(c); return; }
    c.fill(0, 0, kWidth, kHeight, C_BG);
    c.fill(kWidth - 1, 0, 1, kHeight, C_EDGE);
    // The header: OpenCode's mark, the app, and what's on the screen.
    static const char* mark[5] = {"####", "#  #", "#--#", "#--#", "####"};
    for (int y = 0; y < 5; y++)
        for (int x = 0; x < 4; x++)
            if (mark[y][x] != ' ') c.fill(kPad + x * 5, 15 + y * 5, 5, 5, mark[y][x] == '#' ? C_TEXT : C_FAINT);
    int tx = kPad + 34;
    const Json& st = status_;
    std::string game = T("HOME menu");
    if (st["app"].is_object())
        game = st["app"]["name"].str(st["app"]["program_id"].str()) +
               (st["app"]["version"].str().empty() ? "" : " v" + st["app"]["version"].str());
    else if (!st.is_object()) game = sys_off_.empty() ? T("The sysmodule isn't answering") : T("The sysmodule ended");
    if (through_) {   // the agent plays: its presses go to the game behind the panel
        c.fill(0, 0, kWidth - 1, 3, C_ACCENT);
        game = T("The agent is playing");
    }
    font_.draw(c, tx, game.empty() ? 16 : 7, "OpenCodeNX", 18, C_TEXT);
    draw_webui_chip(c);
    int right = chip_x_ ? chip_x_ - 10 : kWidth - kPad;
    font_.draw(c, tx, 31, font_.fit(game, 13, right - tx), 13, through_ ? C_ACCENT : C_DIM);
    c.fill(0, kHeader - 1, kWidth, 1, C_LINE);
    toast_above_ = kHeight - kFooter;
    if (screen_ == S_HOME) draw_home(c);
    else if (screen_ == S_SESSION) draw_session(c);
    else if (screen_ == S_MODELS) draw_models(c);
    else draw_keyboard(c);
    if (qr_open_) draw_qr(c);
    toast_on_ = !toast_.empty() && now_ < toast_until_;
    if (toast_on_) {
        auto lines = font_.wrap(toast_, 14, kWidth - 4 * kPad - 8);
        int h = (int)lines.size() * font_.line(14) + 20, y = toast_above_ - h - 10;
        c.fill(kPad, y, kWidth - 2 * kPad, h, C_SEL);
        c.frame(kPad, y, kWidth - 2 * kPad, h, C_FAINT);
        c.fill(kPad, y, 3, h, C_ACCENT);
        for (size_t i = 0; i < lines.size(); i++) font_.draw(c, kPad + 16, y + 10 + (int)i * font_.line(14), lines[i], 14, C_TEXT);
    }
}

void App::draw_webui_chip(Canvas& c) {
    std::string url = webui_url();
    chip_x_ = 0;
    if (url.empty()) return;
    std::string t = url.substr(url.find("//") + 2);
    int w = font_.width(t, 12) + 36, h = 26, x = kWidth - 12 - w, y = 14;
    if (x < kPad + 34 + font_.width("OpenCodeNX", 18) + 8) return;   // no room
    chip_x_ = x;
    uint32_t col = qr_open_ ? C_ACCENT : C_SOFT;
    c.fill(x, y, w, h, C_CARD);
    c.frame(x, y, w, h, qr_open_ ? C_ACCENT : C_EDGE);
    font_.draw(c, x + 9, y + 5, t, 12, col);
    c.icon(Icon::Open, x + w - 22, y + 6, 14, qr_open_ ? C_ACCENT : C_DIM);
}

void App::draw_qr(Canvas& c) {
    std::string url = webui_url();
    if (url.empty()) { qr_open_ = false; return; }
    if (url != qr_text_) {
        qr_text_ = url;
        qr_mods_ = qr_modules(url, qr_n_);
    }
    hits_.clear();
    c.fill(0, kHeader, kWidth - 1, kHeight - kHeader, C_SOLID);
    int y = kHeader + 40;
    auto line = [&](const std::string& t, int px, uint32_t col) {
        for (const auto& l : font_.wrap(t, px, kWidth - 2 * kPad)) {
            font_.draw(c, (kWidth - font_.width(l, px)) / 2, y, l, px, col);
            y += font_.line(px);
        }
    };
    line(T("Open the WebUI"), 20, C_TEXT);
    y += 4;
    line(T("On a phone or a PC on the same network"), 13, C_DIM);
    y += 24;
    if (qr_n_ > 0) {
        int mp = std::max(2, std::min(8, (kWidth - 2 * kPad - 40) / (qr_n_ + 8)));
        int side = (qr_n_ + 8) * mp, x = (kWidth - side) / 2;
        c.fill(x, y, side, side, 0xFFFFFFFF);
        for (int yy = 0; yy < qr_n_; yy++)
            for (int xx = 0; xx < qr_n_; xx++)
                if (qr_mods_[(size_t)yy * qr_n_ + xx]) c.fill(x + (xx + 4) * mp, y + (yy + 4) * mp, mp, mp, 0xFF000000);
        y += side + 22;
    }
    line(url, 16, C_ACCENT);
    draw_footer(c, {{K_B, "B", T("Close")}});
}

void App::draw_banner(Canvas& c) {
    std::string b = banner();
    if (b.empty()) return;
    int h = 64;
    c.fill(0, 0, kWidth, h, C_BG);
    c.fill(0, h - 2, kWidth, 2, C_ACCENT);
    c.icon(Icon::Ask, kPad - 4, 20, 22, C_ACCENT);
    int x = kPad + 28;
    font_.draw(c, x, 9, font_.fit(b, 16, kWidth - x - kPad), 16, C_TEXT);
    std::string combo;   // "L + Down + R3"
    for (size_t i = 0; i <= env_.combo.size();) {
        size_t p = std::min(env_.combo.find('+', i), env_.combo.size());
        std::string k = env_.combo.substr(i, p - i);
        if (k == "DDOWN") k = T("Down");
        else if (k == "DUP") k = T("Up");
        else if (k == "DLEFT") k = T("Left");
        else if (k == "DRIGHT") k = T("Right");
        else if (k == "RS" || k == "RSTICK") k = "R3";
        else if (k == "LS" || k == "LSTICK") k = "L3";
        combo += (combo.empty() ? "" : " + ") + k;
        i = p + 1;
    }
    font_.draw(c, x, 35, font_.fit(T("Press {0} to answer", {combo}), 13, kWidth - x - kPad), 13, C_DIM);
}

// ── Lists ──

void App::size_rows(std::vector<Row>& rows) {
    for (auto& r : rows) {
        r.lines.clear();
        switch (r.kind) {
        case 0:
            r.lines = font_.wrap(r.sub, 13, kWidth - 2 * kPad - 30);
            if (r.lines.size() > 4) r.lines.resize(4);
            r.h = 34 + (int)r.lines.size() * font_.line(13);
            break;
        case 3: r.h = 66; break;
        case 12: r.h = 44; break;
        case 20: r.h = 36; break;
        case 1: case 2: r.h = 66; break;
        default: r.h = r.sub.empty() ? 44 : 56;
        }
    }
}

void App::list_show(List& l, const std::vector<Row>& rows, int room) {
    if (rows.empty()) return;
    l.sel = std::max(0, std::min(l.sel, (int)rows.size() - 1));
    int y = 0, first = 0;
    for (int i = 0; i < l.sel; i++) y += rows[i].h;
    while (first < (int)rows.size() - 1 && !selectable(rows[first].kind)) first++;
    int from = y;
    // The header above it, or what's above the first one, comes along.
    if (l.sel <= first) from = 0;
    else if (rows[l.sel - 1].kind == 20) from -= rows[l.sel - 1].h;
    if ((float)from < l.to) l.to = (float)from;
    if ((float)(y + rows[l.sel].h) > l.to + (float)room) l.to = (float)(y + rows[l.sel].h - room);
}

int App::list_input(List& l, const std::vector<Row>& rows, const Input& in, int top, int bottom) {
    int n = (int)rows.size(), room = bottom - top;
    float dt = l.t && now_ > l.t ? (float)std::min<uint64_t>(now_ - l.t, 100) : 16.f;
    l.t = now_;
    if (n == 0) { l.at = l.to = l.vel = 0; return -1; }
    int total = 0;
    for (const auto& r : rows) total += r.h;
    float most = (float)std::max(0, total - room);
    auto step = [&](int d) {
        for (int k = 0, i = l.sel; k < n; k++) {
            i = (i + d + n) % n;
            if (selectable(rows[i].kind)) { l.sel = i; return; }
        }
    };
    auto row_at = [&](int ty) {
        int y = ty - top + (int)l.at;
        for (int i = 0; i < n; i++) {
            if (y < rows[i].h) return i;
            y -= rows[i].h;
        }
        return -1;
    };
    l.sel = std::max(0, std::min(l.sel, n - 1));
    if (!selectable(rows[l.sel].kind)) step(1);
    if (in.down & (K_DOWN | K_UP)) {
        step((in.down & K_DOWN) ? 1 : -1);
        l.vel = 0;
        list_show(l, rows, room);
    }
    if (in.rstick_y > 5000 || in.rstick_y < -5000) {
        l.to -= (float)in.rstick_y / 32767.f * 2.2f * dt;
        l.vel = 0;
    }
    int act = -1;
    if (in.touching) {
        if (!l.drag) {
            if (in.touch_y >= top && in.touch_y < bottom) {
                l.drag = true;
                l.y0 = l.last = in.touch_y;
                l.from = l.at;
                l.vel = 0;
                int i = row_at(in.touch_y);   // lit under the finger
                if (i >= 0 && selectable(rows[i].kind)) l.sel = i;
            }
        } else {
            l.vel = l.vel * 0.5f + (float)(l.last - in.touch_y) / std::max(1.f, dt) * 0.5f;
            l.last = in.touch_y;
            l.at = l.to = std::max(0.f, std::min(most, l.from + (float)(l.y0 - in.touch_y)));
        }
        dirty_ = true;
    } else if (l.drag) {
        l.drag = false;
        if (std::fabs(l.vel) < 0.08f || in.tap) l.vel = 0;
    }
    if (in.tap && in.ty >= top && in.ty < bottom) {
        int i = row_at(in.ty);
        if (i >= 0 && selectable(rows[i].kind)) l.sel = act = i;
    }
    if ((in.down & K_A) && selectable(rows[l.sel].kind)) act = l.sel;
    if (!l.drag && l.vel != 0) {   // a fling slows down by itself
        l.to += l.vel * dt;
        l.at = l.to;
        l.vel *= std::pow(0.9965f, dt);
        if (std::fabs(l.vel) < 0.02f) l.vel = 0;
    }
    if (l.to < 0) l.to = 0, l.vel = 0;
    if (l.to > most) l.to = most, l.vel = 0;
    if (!l.drag) {
        l.at += (l.to - l.at) * std::min(1.f, dt / 55.f);
        if (std::fabs(l.to - l.at) < 0.5f) l.at = l.to;
        else dirty_ = true;
    }
    l.at = std::max(0.f, std::min(most, l.at));
    if (l.vel != 0) dirty_ = true;
    return act;
}

void App::draw_list(Canvas& c, List& l, const std::vector<Row>& rows, int top, int bottom) {
    int total = 0, y = top - (int)std::lround(l.at);
    c.clip_top = top;
    c.clip_bottom = bottom;
    for (int i = 0; i < (int)rows.size(); i++) {
        if (y + rows[i].h > top && y < bottom) draw_row(c, rows[i], y, i == l.sel);
        y += rows[i].h;
        total += rows[i].h;
    }
    c.clip_top = 0;
    c.clip_bottom = 1 << 30;
    if (total > bottom - top) {
        int h = bottom - top - 8, bh = std::max(28, h * (bottom - top) / total);
        int by = top + 4 + (int)((float)(h - bh) * l.at / (float)(total - (bottom - top)));
        c.fill(kWidth - 5, by, 3, bh, l.drag || l.vel != 0 || l.at != l.to ? C_ACCENT : C_EDGE);
    }
}

void App::draw_row(Canvas& c, const Row& r, int y, bool sel) {
    const int L = 10, R = kWidth - 11, text_x = kPad + 30;
    if (r.kind == 20) {   // a group's name
        font_.draw(c, kPad, y + 13, font_.fit(r.text, 13, kWidth - 2 * kPad), 13, C_FAINT);
        return;
    }
    if (r.kind == 0) {
        c.icon(r.id == "none" ? Icon::Chat : Icon::Warn, kPad, y + 9, 18, C_DIM);
        font_.draw(c, text_x, y + 8, font_.fit(r.text, 14, R - text_x - 6), 14, C_SOFT);
        for (size_t i = 0; i < r.lines.size(); i++) font_.draw(c, text_x, y + 28 + (int)i * font_.line(13), r.lines[i], 13, C_DIM);
        return;
    }
    if (r.kind == 3) {   // the box to write in, for a new session
        c.fill(L, y + 6, R - L, r.h - 6, C_CARD);
        c.frame(L, y + 6, R - L, r.h - 6, sel ? C_ACCENT : C_EDGE);
        c.icon(Icon::Plus, kPad + 4, y + 26, 20, C_ACCENT);
        font_.draw(c, text_x + 8, y + 16, font_.fit(r.text, 17, R - text_x - 50), 17, C_TEXT);
        font_.draw(c, text_x + 8, y + 39, font_.fit(r.sub, 13, R - text_x - 50), 13, C_DIM);
        draw_cap(c, R - 30, y + 26, "Y", C_SOFT);
        return;
    }
    if (r.kind == 12) {   // under it, the model it goes to
        c.fill(L, y - 1, R - L, 34, sel ? C_CARD : C_SOLID);
        c.frame(L, y - 1, R - L, 34, sel ? C_ACCENT : C_EDGE);
        c.icon(Icon::Model, kPad + 6, y + 8, 16, C_DIM);
        font_.draw(c, text_x + 8, y + 7, font_.fit(new_model_.empty() ? std::string(T("Choose the model")) : new_model_, 13, R - text_x - 50), 13, C_SOFT);
        c.icon(Icon::Right, R - 26, y + 9, 14, C_FAINT);
        return;
    }
    if (r.kind == 1 || r.kind == 2) {   // the agent asks
        c.fill(L, y + 5, R - L, r.h - 8, sel ? C_SEL : C_CARD);
        c.frame(L, y + 5, R - L, r.h - 8, C_ACCENT);
        c.icon(r.kind == 1 ? Icon::Warn : Icon::Ask, kPad + 4, y + 23, 20, C_ACCENT);
        font_.draw(c, text_x + 8, y + 14, font_.fit(r.text, 16, R - text_x - 20), 16, C_TEXT);
        font_.draw(c, text_x + 8, y + 36, font_.fit(r.sub, 13, R - text_x - 20), 13, C_ACCENT);
        return;
    }
    if (sel) {
        c.fill(4, y + 1, kWidth - 13, r.h - 2, C_CARD);
        c.fill(4, y + 1, 3, r.h - 2, C_ACCENT);
    }
    int x = text_x, right = R - 8, mid = y + r.h / 2;
    uint32_t tc = C_TEXT;
    Icon icon = Icon::Chat;
    uint32_t ic = sel ? C_SOFT : C_FAINT;
    bool has = true;
    switch (r.kind) {
    case 5: icon = Icon::Terminal; break;
    case 6: has = false; x = kPad; break;
    case 7: icon = Icon::Frozen; ic = C_YOU; break;
    case 8: icon = Icon::Play; break;
    case 9: icon = Icon::Record; ic = C_BAD; break;
    case 10: icon = Icon::Cross; ic = C_BAD; break;
    case 21: case 22: has = false; x = kPad + 2; break;
    default: break;
    }
    if (has) c.icon(icon, kPad, mid - 9, 18, r.on && (r.kind == 4 || r.kind == 5) ? C_ACCENT : ic);
    if (r.kind == 6) {   // a switch
        int sx = R - 46, sy = mid - 10;
        c.fill(sx, sy, 38, 20, r.on ? 0xFF225533 : C_SOLID);
        c.frame(sx, sy, 38, 20, r.on ? C_GOOD : C_FAINT);
        c.fill(r.on ? sx + 21 : sx + 4, sy + 4, 13, 12, r.on ? C_GOOD : C_DIM);
        right = sx - 10;
    } else if (r.kind == 21 && r.on) {   // the model in use
        c.icon(Icon::Check, R - 28, mid - 9, 18, C_ACCENT);
        right = R - 36;
        tc = C_ACCENT;
    } else if (r.kind == 22) {   // a provider whose models open on their own
        c.icon(Icon::Right, R - 26, mid - 8, 16, C_FAINT);
        if (r.on) c.fill(R - 40, mid - 3, 6, 6, C_ACCENT);
        right = R - 48;
    } else if (r.on) {   // working
        draw_working(c, R - 32, mid - 2, C_ACCENT);
        right = R - 40;
    } else if (!r.side.empty()) {
        int w = font_.width(r.side, 12);
        font_.draw(c, right - w, y + 10, r.side, 12, C_FAINT);
        right -= w + 10;
    }
    if (r.kind == 23) tc = C_DIM;
    if (r.sub.empty()) {
        font_.draw(c, x, mid - 11, font_.fit(r.text, 16, right - x), 16, tc);
    } else {
        font_.draw(c, x, y + 8, font_.fit(r.text, 16, right - x), 16, tc);
        font_.draw(c, x, y + 31, font_.fit(r.sub, 13, right - x), 13, r.on && r.kind == 4 ? C_ACCENT : C_DIM);
    }
}

// ── The tabs ──

int App::home_top() const {
    return kHeader + kTabs + (strip_.empty() ? 6 : 10 + (int)strip_.size() * 18);
}

void App::home_input(const Input& in) {
    int before = tab_;
    if (in.down & K_R) tab_ = (tab_ + 1) % T_COUNT;
    if (in.down & K_L) tab_ = (tab_ + T_COUNT - 1) % T_COUNT;
    if (in.tap && in.ty >= kHeader && in.ty < kHeader + kTabs) {
        if (in.tx < 34) tab_ = (tab_ + T_COUNT - 1) % T_COUNT;
        else if (in.tx >= kWidth - 34) tab_ = (tab_ + 1) % T_COUNT;
        else tab_ = std::min(T_COUNT - 1, (in.tx - 34) * T_COUNT / (kWidth - 68));
    }
    if (tab_ != before) {
        list_ = List();
        rows_.clear();
        next_poll_ = 0;
        rows_for_tab();
        return;
    }
    // B leaves the overlay; - hides it and keeps the agent's questions
    // coming as a line at the top of the screen.
    if (in.down & K_B) { exit_ = true; return; }
    if (in.down & K_MINUS) { show(false); return; }
    if ((in.down & K_X) && tab_ == T_AGENT && agents_.size() > 1) {
        agent_ix_ = (agent_ix_ + 1) % (int)agents_.size();
        sessions_ = perms_ = questions_ = Json();
        next_poll_ = 0;
        toast(T("Agent: {0}", {agents_[agent_ix_].name}));
    }
    int act = list_input(list_, rows_, in, home_top(), kHeight - kFooter);
    if (act >= 0 && act < (int)rows_.size()) {
        Row r = rows_[act];   // acting on it may make the list again
        activate(r);
        return;
    }
    if (rows_.empty()) return;
    if ((in.down & K_Y) && tab_ == T_AGENT) open_keyboard("new");
    if ((in.down & K_Y) && tab_ == T_MACROS) record_macro();
    if ((in.down & K_X) && tab_ == T_TASKS && agent() && rows_[list_.sel].on) {
        std::string id = rows_[list_.sel].id;
        request("POST", agent_url("/task/" + id + "/cancel"), "{}", agent()->token, [this](Reply& r) {
            toast(r.ok() ? T("Stopped") : r.error);
            next_poll_ = 0;
        });
    }
}

void App::draw_home(Canvas& c) {
    static const char* names[T_COUNT] = {OC_TEXT("Agent"), OC_TEXT("Tasks"), OC_TEXT("Cheats"), OC_TEXT("Values"), OC_TEXT("Macros")};
    int tw = (kWidth - 68) / T_COUNT, ty = kHeader;
    draw_cap(c, 10, ty + 12, "L", C_DIM);
    draw_cap(c, kWidth - 29, ty + 12, "R", C_DIM);
    for (int i = 0; i < T_COUNT; i++) {
        std::string t = font_.fit(T(names[i]), 14, tw - 2);
        int w = font_.width(t, 14);
        font_.draw(c, 34 + i * tw + (tw - w) / 2, ty + 12, t, 14, i == tab_ ? C_TEXT : C_DIM);
        if (i == tab_) c.fill(34 + i * tw + 4, ty + kTabs - 3, tw - 8, 3, C_ACCENT);
    }
    c.fill(0, ty + kTabs - 1, kWidth, 1, C_LINE);
    if (!strip_.empty()) {
        int y = ty + kTabs + 8;
        c.fill(kPad, y + 5, 7, 7, strip_pulse_ ? pulse(strip_dot_) : strip_dot_);
        for (const auto& l : strip_) {
            font_.draw(c, kPad + 16, y, l, 13, C_DIM);
            y += 18;
        }
        if (agents_.size() > 1) {
            int w = font_.width(T("Next"), 12);
            font_.draw(c, kWidth - kPad - w, ty + kTabs + 8, T("Next"), 12, C_DIM);
            draw_cap(c, kWidth - kPad - w - 24, ty + kTabs + 7, "X", C_DIM);
            hits_.push_back({kWidth - kPad - w - 34, ty + kTabs, w + 50, 30, K_X, ACT_NONE});
        }
    }
    int top = home_top(), bottom = kHeight - kFooter;
    if (rows_.empty()) {
        Icon i = tab_ == T_TASKS ? Icon::Terminal : tab_ == T_CHEATS ? Icon::Play : tab_ == T_VALUES ? Icon::Frozen : Icon::Chat;
        note_lines(c, top, i,
                   tab_ == T_TASKS ? (agent() ? T("No tasks") : T("Tasks are the agent's, and none is running"))
                   : tab_ == T_CHEATS ? (!cheats_err_.empty() ? cheats_err_.c_str() : T("No cheats for this game. Ask the agent to add some."))
                   : tab_ == T_VALUES ? (!frozen_err_.empty() ? frozen_err_.c_str() : T("Nothing is frozen. Ask the agent to freeze a value it finds in the game's memory."))
                                      : "");
    }
    draw_list(c, list_, rows_, top, bottom);
    int kind = rows_.empty() || list_.sel >= (int)rows_.size() ? -1 : rows_[list_.sel].kind;
    std::vector<Hint> h;
    if (tab_ == T_AGENT) h = {{K_A, "A", kind == 3 ? T("Write") : kind == 12 ? T("Change") : T("Open")}, {K_Y, "Y", T("New")}};
    else if (tab_ == T_TASKS) h = {{K_X, "X", T("Stop")}};
    else if (tab_ == T_CHEATS && kind == 6) h = {{K_A, "A", T("On/off")}};
    else if (tab_ == T_VALUES && kind == 7) h = {{K_A, "A", T("Let go")}};
    else if (tab_ == T_MACROS) h = {{K_A, "A", kind == 9 ? T("Record") : T("Play")}, {K_Y, "Y", T("Record")}};
    h.push_back({K_MINUS, "\xE2\x88\x92", T("Hide")});
    h.push_back({K_B, "B", T("Close")});
    draw_footer(c, h);
}

// ── The model picker ──

void App::models_input(const Input& in) {
    int top = kHeader + kBar, bottom = kHeight - kFooter;
    if (in.down & K_B) {
        if (!mprovider_.empty()) {   // back to the whole list
            mprovider_.clear();
            mtitle_ = T("Model");
            mrows_.swap(mrows_main_);
            mrows_main_.clear();
            mlist_ = mlist_main_;
            merr_.clear();
            mloading_ = false;
        } else {
            screen_ = mback_;
            std::vector<Row>().swap(mrows_);
            std::vector<Row>().swap(mrows_main_);
        }
        return;
    }
    int n = (int)mrows_.size();
    if (n == 0) return;
    if (in.down & (K_R | K_L)) {   // a page
        int d = (in.down & K_R) ? 1 : -1, left = bottom - top - 56, i = mlist_.sel;
        for (int k = i; k >= 0 && k < n && left > 0; k += d) {
            if (selectable(mrows_[k].kind)) i = k;
            left -= mrows_[k].h;
        }
        mlist_.sel = i;
        list_show(mlist_, mrows_, bottom - top);
    }
    int act = list_input(mlist_, mrows_, in, top, bottom);
    if (act < 0) return;
    Row r = mrows_[act];
    if (r.kind == 22) open_models(msid_, r.id);
    else pick_model(r);
}

void App::draw_models(Canvas& c) {
    int top = kHeader, bottom = kHeight - kFooter;
    c.icon(Icon::Back, 12, top + 14, 20, C_SOFT);
    hits_.push_back({0, top, 44, kBar, K_B, ACT_NONE});
    font_.draw(c, 42, top + 5, font_.fit(mtitle_, 17, kWidth - 42 - kPad), 17, C_TEXT);
    std::string sub = msid_.empty() ? std::string(T("For new sessions")) : stitle_.empty() ? std::string(T("For this session")) : stitle_;
    font_.draw(c, 42, top + 27, font_.fit(sub, 13, kWidth - 42 - kPad), 13, C_DIM);
    top += kBar;
    c.fill(0, top - 1, kWidth, 1, C_LINE);
    if (mloading_) {
        note_lines(c, top, Icon::Model, T("Loading the models"));
        draw_working(c, kWidth / 2 - 10, top + 150, C_ACCENT);
    } else if (!merr_.empty()) {
        note_lines(c, top, Icon::Warn, merr_);
    } else {
        draw_list(c, mlist_, mrows_, top, bottom);
    }
    bool open = mrows_.size() > (size_t)mlist_.sel && mrows_[mlist_.sel].kind == 22;
    draw_footer(c, {{K_A, "A", open ? T("Open") : T("Use")}, {K_L, "L", ""}, {K_R, "R", T("Page")}, {K_B, "B", T("Back")}});
}

// ── The chat ──

namespace {
// What a line of an answer is, in the bits of Markdown agents write.
std::string md_clean(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '`') continue;
        if (s[i] == '*' && i + 1 < s.size() && s[i + 1] == '*') { i++; continue; }
        if (s[i] == '\t') { out += "    "; continue; }
        out += s[i];
    }
    return out;
}
constexpr int kChatR = kWidth - 16;   // room at the right for the scroll bar
}  // namespace

// The open chat's messages as lines, laid out again only when what's shown
// changes: your messages in cards, the agent's answers with their tools
// (the last few), headings, lists, quotes and code.
void App::lay_out_session() {
    uint64_t k = 1469598103934665603ull;
    auto mix = [&](const std::string& t) {
        for (unsigned char ch : t) { k ^= ch; k *= 1099511628211ull; }
        k ^= 0x1F;
        k *= 1099511628211ull;
    };
    auto mixn = [&](uint64_t n) {
        k ^= n + 0x9E3779B97F4A7C15ull;
        k *= 1099511628211ull;
    };
    mixn(brief_.is_null() ? 7 : brief_.size());
    for (const auto& m : brief_.elements()) {
        mix(m["id"].string_ref());
        mixn(m["text"].string_ref().size());
        mixn(m["done"].boolean(false));
        mixn(m["error"].string_ref().size());
        mixn(m["thinking"].string_ref().size());
        mixn(m["thinking_live"].boolean(false));
        mixn((uint64_t)(m["thought_ms"].number(0) / 1000));
        for (const auto& t : m["tools"].elements()) {
            mix(t["status"].string_ref());
            mixn(t["title"].string_ref().size());
        }
    }
    std::vector<const Msg*> mine;   // yours that the chat doesn't have yet
    for (const auto& m : msgs_)
        if (m.sid == sid_ && !arrived(m)) mine.push_back(&m);
    for (const Msg* m : mine) {
        mix(m->text);
        if (m->failed_at) mix(stage(*m));
    }
    mixn(sbusy_);
    if (k == slayout_key_ && !slines_.empty()) return;
    int old_total = stotal_;
    bool had = slayout_key_ != 0 && !slines_.empty();
    slayout_key_ = k;
    slines_.clear();

    const int L = kPad, R = kChatR;
    auto gap = [&](int h, uint32_t bg = 0, uint32_t bar = 0) {
        SLine l;
        l.h = h;
        l.bg = bg;
        l.bar = bar;
        slines_.push_back(l);
    };
    auto text = [&](const std::string& t, int px, uint32_t col, int x, int w, uint32_t bg, uint32_t bar,
                    const std::string& pre = "", uint32_t pre_col = 0, int pre_w = 0) {
        auto lines = font_.wrap(t, px, std::max(40, w - pre_w));
        if (lines.empty()) lines.push_back("");
        for (size_t i = 0; i < lines.size(); i++) {
            SLine l;
            l.t = lines[i];
            l.px = px;
            l.col = col;
            l.h = font_.line(px) + (px >= 15 ? 2 : 0);
            l.x = x + pre_w;
            l.bg = bg;
            l.bar = bar;
            if (i == 0 && !pre.empty()) {
                l.pre = pre;
                l.pre_col = pre_col;
                l.pre_x = x;
            }
            slines_.push_back(l);
        }
    };
    // Markdown, the parts that read better shown: # headings, - and 1.
    // lists, > quotes, ``` code, --- rules; ** and ` go.
    auto markdown = [&](const std::string& s, int x, int w, uint32_t col, uint32_t bg, uint32_t bar) {
        bool code = false, empty = true;
        size_t i = 0;
        while (i <= s.size()) {
            size_t e = s.find('\n', i);
            if (e == std::string::npos) e = s.size();
            std::string ln = s.substr(i, e - i);
            i = e + 1;
            if (!ln.empty() && ln.back() == '\r') ln.pop_back();
            size_t ind = ln.find_first_not_of(' ');
            std::string t = ind == std::string::npos ? "" : ln.substr(ind);
            if (t.compare(0, 3, "```") == 0) {
                code = !code;
                gap(6, C_CARD, C_EDGE);
                if (code && t.size() > 3) text(t.substr(3), 11, C_FAINT, x + 12, w - 20, C_CARD, C_EDGE);
                if (!code) gap(8, bg, bar);
                empty = false;
                continue;
            }
            if (code) {
                text(md_clean(ln.empty() ? " " : ln), 13, C_SOFT, x + 12, w - 20, C_CARD, C_EDGE);
                continue;
            }
            if (t.empty()) {   // several empty lines are one, and none at the start
                if (!empty && i <= s.size()) gap(8, bg, bar);
                empty = true;
                continue;
            }
            bool first = empty;
            empty = false;
            if (t == "---" || t == "***" || t == "___") {
                SLine l;
                l.t = "\x01rule";
                l.h = 13;
                l.x = x;
                l.bg = bg;
                l.bar = bar;
                slines_.push_back(l);
                continue;
            }
            int indent = std::min<int>((int)(ind == std::string::npos ? 0 : ind), 8) * 5;
            size_t h = t.find_first_not_of('#');
            if (h != std::string::npos && h >= 1 && h <= 4 && t[h] == ' ') {
                if (!first) gap(6, bg, bar);
                text(md_clean(t.substr(h + 1)), h == 1 ? 18 : 16, 0xFFFFFFFF, x, w, bg, bar);
                gap(3, bg, bar);
                continue;
            }
            if (t.size() > 2 && (t[0] == '-' || t[0] == '*' || t[0] == '+') && t[1] == ' ') {
                text(md_clean(t.substr(2)), 15, col, x + indent, w - indent, bg, bar, "\x01" "dot", C_ACCENT, 16);
                continue;
            }
            size_t d = t.find_first_not_of("0123456789");
            if (d != std::string::npos && d >= 1 && d <= 3 && d + 1 < t.size() && (t[d] == '.' || t[d] == ')') && t[d + 1] == ' ') {
                std::string n = t.substr(0, d + 1);
                text(md_clean(t.substr(d + 2)), 15, col, x + indent, w - indent, bg, bar, n, C_ACCENT, font_.width(n, 15) + 8);
                continue;
            }
            if (t[0] == '>') {
                std::string q = t.substr(t.size() > 1 && t[1] == ' ' ? 2 : 1);
                size_t before = slines_.size();
                text(md_clean(q), 15, C_DIM, x + 12, w - 12, bg, bar);
                for (size_t j = before; j < slines_.size(); j++) slines_[j].pre = "\x01quote", slines_[j].pre_x = x;
                continue;
            }
            text(md_clean(ln), 15, col, x + indent, w - indent, bg, bar);
        }
    };
    auto yours = [&](const std::string& t, uint32_t col, uint32_t bar, const std::string& note, uint32_t note_col) {
        gap(9, C_CARD, bar);
        markdown(t, L + 14, R - L - 26, col, C_CARD, bar);
        if (!note.empty()) {
            gap(4, C_CARD, bar);
            text(note, 12, note_col, L + 14, R - L - 26, C_CARD, bar);
        }
        gap(9, C_CARD, bar);
        gap(14);
    };

    const auto& ms = brief_.elements();
    for (size_t mi = 0; mi < ms.size(); mi++) {
        const Json& m = ms[mi];
        bool last = mi + 1 == ms.size();
        if (m["role"].string_ref() == "user") {
            yours(m["text"].string_ref(), C_TEXT, C_YOU, "", 0);
            continue;
        }
        bool working = !m["done"].boolean(false) && last && sbusy_;
        // Its thinking, behind a bar: all that came (its end) for the newest
        // answer, the last lines of it for older ones.
        const std::string& th = m["thinking"].string_ref();
        if (!th.empty()) {
            bool live = m["thinking_live"].boolean(false) && last && sbusy_;
            int secs = (int)(m["thought_ms"].number(0) / 1000);
            std::string time = secs >= 60 ? std::to_string(secs / 60) + "m " + std::to_string(secs % 60) + "s" : std::to_string(secs) + "s";
            std::string head = live ? T("Thinking") : secs > 0 ? T("Thought for {0}", {time}) : T("Thought");
            if (live && secs > 0) head += " " + time;
            uint32_t bar = live ? C_ACCENT : C_EDGE;
            text(head, 12, live ? C_ACCENT : C_FAINT, L + 12, R - L - 12, 0, bar);
            std::string flat;   // no empty lines: it reads as one block
            for (size_t i = 0; i < th.size();) {
                size_t e = th.find('\n', i);
                if (e == std::string::npos) e = th.size();
                std::string ln = md_clean(th.substr(i, e - i));
                if (ln.find_first_not_of(" \r") != std::string::npos) flat += (flat.empty() ? "" : "\n") + ln;
                i = e + 1;
            }
            auto lines = font_.wrap(flat, 13, R - L - 24);
            size_t keep = last ? lines.size() : 3, from = lines.size() > keep ? lines.size() - keep : 0;
            for (size_t i = from; i < lines.size(); i++) {
                SLine l;
                l.t = i == from && from ? dots() + lines[i] : lines[i];
                l.px = 13;
                l.col = C_DIM;
                l.h = font_.line(13);
                l.x = L + 12;
                l.bar = bar;
                slines_.push_back(l);
            }
            gap(10);
        }
        const auto& tools = m["tools"].elements();
        if (!tools.empty()) {
            size_t from = tools.size() > 5 ? tools.size() - 5 : 0;
            if (from) text(from == 1 ? T("1 earlier tool") : T("{0} earlier tools", {std::to_string(from)}), 12, C_FAINT, L + 24, R - L - 24, 0, 0);
            for (size_t ti = from; ti < tools.size(); ti++) {
                const Json& t = tools[ti];
                const std::string& st = t["status"].string_ref();
                bool done = st == "completed", bad = st == "error";
                std::string title = t["title"].string_ref();
                SLine l;
                l.t = font_.fit(title.empty() ? std::string("tool") : title, 13, R - L - 26);
                l.px = 13;
                l.col = bad ? C_BAD : done ? C_DIM : C_TEXT;
                l.h = font_.line(13) + 6;
                l.x = L + 24;
                l.pre = done ? "\x01ok" : bad ? "\x01" "bad" : "\x01run";
                l.pre_col = done ? C_GOOD : bad ? C_BAD : C_ACCENT;
                l.pre_x = L;
                slines_.push_back(l);
            }
            gap(8);
        }
        const std::string& body = m["text"].string_ref();
        if (!body.empty()) markdown(body, L, R - L, C_TEXT, 0, 0);
        else if (tools.empty() && !working && !m["error"].is_string() && th.empty()) text(T("(no text)"), 13, C_FAINT, L, R - L, 0, 0);
        if (m["error"].is_string()) {
            gap(4);
            gap(6, C_CARD, C_BAD);
            text(m["error"].string_ref(), 13, C_BAD, L + 14, R - L - 26, C_CARD, C_BAD);
            gap(6, C_CARD, C_BAD);
        }
        gap(18);
    }
    bool moves = sbusy_;
    for (const Msg* m : mine) {
        if (m->failed_at) yours(m->text, C_SOFT, C_BAD, stage(*m), C_BAD);
        else yours(m->text, C_TEXT, C_YOU, "", 0), moves = true;
    }
    if (moves) {   // drawn as it moves
        SLine l;
        l.t = "\x01work";
        l.h = 24;
        l.x = L;
        slines_.push_back(l);
        gap(8);
    }
    if (slines_.empty()) text(brief_.is_null() ? T("Loading\xE2\x80\xA6") : T("Nothing yet: write a message."), 15, C_DIM, L, R - L, 0, 0);

    stotal_ = 0;
    for (const auto& l : slines_) stotal_ += l.h;
    // Scrolled up, what's shown stays where it is as newer lines come in
    // below it.
    if (had && starget_ > 1 && stotal_ > old_total) {
        float d = (float)(stotal_ - old_total);
        starget_ += d;
        spos_ += d;
        snewer_ = true;
    }
}

// Scrolling the chat: the d-pad or left stick (a step, then faster the
// longer it's held), the right stick (by how far it's pushed), L and R a
// page, ZR the newest and ZL the oldest, and a finger that drags it and
// flings it on.
void App::scroll_session(const Input& in, bool lists_options) {
    float dt = stick_at_ && now_ > stick_at_ ? (float)std::min<uint64_t>(now_ - stick_at_, 100) : 16.f;
    stick_at_ = now_;
    float maxs = (float)std::max(0, stotal_ - sroom_), was = spos_;
    int top = kHeader + kBar, bottom = kHeight - kFooter - kReply;
    bool moved = false;
    if (!lists_options) {
        uint64_t ud = in.held & (K_UP | K_DOWN);
        uint64_t pressed = in.down & (K_UP | K_DOWN) & ~sheld_prev_;
        if (pressed) sheld_since_ = now_;
        if (pressed & K_UP) starget_ += 64, moved = true;
        else if (pressed & K_DOWN) starget_ -= 64, moved = true;
        else if (ud && now_ - sheld_since_ > 220) {
            float held = (float)(now_ - sheld_since_) / 1000.f;
            float speed = std::min(2.6f, 0.6f + held * 1.4f);   // pixels a millisecond
            starget_ += ((ud & K_UP) ? 1.f : -1.f) * speed * dt;
            moved = true;
        }
        sheld_prev_ = ud;
    }
    if (in.rstick_y > 5000 || in.rstick_y < -5000) {
        starget_ += (float)in.rstick_y / 32767.f * 2.8f * dt;
        moved = true;
    }
    if (in.down & K_L) starget_ += (float)(sroom_ - 60), moved = true;
    if (in.down & K_R) starget_ -= (float)(sroom_ - 60), moved = true;
    if (in.down & K_ZR) starget_ = 0, moved = true;
    if (in.down & K_ZL) starget_ = maxs, moved = true;
    if (moved) svel_ = 0;
    if (in.touching) {
        if (!sdrag_) {
            if (in.touch_y >= top && in.touch_y < bottom) {
                sdrag_ = true;
                sdrag_y_ = sdrag_last_y_ = in.touch_y;
                sdrag_from_ = spos_;
                svel_ = 0;
            }
        } else {
            float v = (float)(in.touch_y - sdrag_last_y_) / std::max(1.f, dt);
            svel_ = svel_ * 0.5f + v * 0.5f;
            sdrag_last_y_ = in.touch_y;
            starget_ = spos_ = sdrag_from_ + (float)(in.touch_y - sdrag_y_);
        }
    } else if (sdrag_) {
        sdrag_ = false;
        if (std::fabs(svel_) < 0.08f) svel_ = 0;
        dirty_ = true;
    }
    if (!sdrag_ && svel_ != 0) {   // a fling slows down by itself
        starget_ += svel_ * dt;
        spos_ = starget_;
        svel_ *= std::pow(0.9965f, dt);
        if (std::fabs(svel_) < 0.02f) svel_ = 0;
        dirty_ = true;
    }
    if (starget_ < 0) starget_ = 0, svel_ = 0;
    if (starget_ > maxs) starget_ = maxs, svel_ = 0;
    if (!sdrag_) {
        float k = std::min(1.f, dt / 70.f);
        spos_ += (starget_ - spos_) * k;
        if (std::fabs(starget_ - spos_) < 0.5f) spos_ = starget_;
    }
    if (spos_ < 0) spos_ = 0;
    if (spos_ > maxs) spos_ = maxs;
    if (spos_ < 4) snewer_ = false;
    if (spos_ != was || spos_ != starget_) dirty_ = true;
}

void App::session_input(const Input& in) {
    const Json* perm = nullptr;
    const Json* question = nullptr;
    for (const auto& p : perms_.elements())
        if (p["sessionID"].str() == sid_) { perm = &p; break; }
    if (!perm)
        for (const auto& q : questions_.elements())
            if (q["sessionID"].str() == sid_) { question = &q; break; }
    if (in.down & K_B) { screen_ = S_HOME; next_poll_ = 0; return; }
    scroll_session(in, question != nullptr);
    if (perm) {
        if (in.down & K_A) answer_permission("once");
        else if (in.down & K_X) answer_permission("always");
        else if (in.down & K_Y) answer_permission("reject");
        return;
    }
    if (question) {
        const Json& opts = (*question)["questions"][0]["options"];
        int n = (int)opts.size();
        if (n > 0 && (in.down & K_DOWN)) qopt_ = (qopt_ + 1) % n;
        if (n > 0 && (in.down & K_UP)) qopt_ = (qopt_ + n - 1) % n;
        qopt_ = std::max(0, std::min(qopt_, n - 1));
        if ((in.down & K_A) && n > 0) answer_question(opts[(size_t)qopt_]["label"].str());
        else if (in.down & (K_A | K_X)) open_keyboard("answer");
        else if (in.down & K_Y) {
            request("POST", agent_url("/question/" + (*question)["id"].str() + "/reject"), "{}", agent()->token, [this](Reply&) { next_poll_ = 0; });
            questions_ = Json();
        }
        return;
    }
    if (in.down & K_A) { open_keyboard("ask"); return; }
    if (in.down & K_PLUS) {
        if (agent()) open_models(draft(sid_) ? "" : sid_);
        else toast(T("The models come from the agent, and none answers now"));
        return;
    }
    // A message kept for an OpenCodeNX that doesn't answer (paused behind
    // the HOME menu): closed, the chat agent takes over and sends it.
    if ((in.down & K_Y) && stuck_app()) {
        if (close_armed_ && now_ < close_armed_) close_paused();
        else {
            close_armed_ = now_ + 4000;
            toast(T("Y again closes OpenCodeNX"));
        }
    } else if ((in.down & K_Y) && waits_for_y()) {
        for (auto& m : msgs_)
            if (m.sid == sid_ && m.failed_at) m.tries = 0, m.failed_at = m.retry_at = 0, m.err.clear();
        log("Y: the kept message goes again");
        pump();
        return;
    }
    if ((in.down & K_X) && !sbusy_ && msg_here(true)) {   // it isn't wanted any more
        for (size_t i = msgs_.size(); i-- > 0;)
            if (msgs_[i].sid == sid_ && msgs_[i].failed_at) msgs_.erase(msgs_.begin() + (long)i);
        if (draft(sid_) && !msg_here(false)) screen_ = S_HOME;
        return;
    }
    if ((in.down & K_X) && sbusy_ && agent())
        request("POST", agent_url("/session/" + sid_ + "/abort"), "{}", agent()->token, [this](Reply& r) {
            toast(r.ok() ? T("Stopped") : r.error);
            next_poll_ = 0;
        });
}

void App::draw_session(Canvas& c) {
    int top = kHeader, bottom = kHeight - kFooter;
    // The title and the model, and what the session does: working, or read
    // from the SD card.
    std::string title = stitle_.empty() ? std::string(T("Session")) : stitle_;
    bool sd = !draft(sid_) && (!agent() || agent_down_ || paused_);
    std::string tag = sbusy_ ? T("Working") : sd ? T("SD card") : "";
    int tw = tag.empty() ? 0 : font_.width(tag, 12) + 34;
    c.icon(Icon::Back, 12, top + 14, 20, C_SOFT);
    hits_.push_back({0, top, 40, kBar, K_B, ACT_NONE});
    int tx = 42, room = kWidth - tx - kPad - tw - (tw ? 10 : 0);
    if (smodel_.empty()) {
        font_.draw(c, tx, top + 12, font_.fit(title, 17, room), 17, C_TEXT);
    } else {
        font_.draw(c, tx, top + 4, font_.fit(title, 17, room), 17, C_TEXT);
        std::string m = font_.fit(smodel_, 13, room - 16);
        font_.draw(c, tx, top + 26, m, 13, C_DIM);
        c.icon(Icon::Down, tx + font_.width(m, 13) + 4, top + 30, 11, C_FAINT);
        hits_.push_back({tx, top, room, kBar, K_PLUS, ACT_NONE});
    }
    if (!tag.empty()) {
        int x = kWidth - 12 - tw, y = top + 12;
        c.frame(x, y, tw, 23, sbusy_ ? C_ACCENT : C_EDGE);
        if (sbusy_) c.fill(x + 9, y + 8, 7, 7, pulse(C_ACCENT));
        else c.icon(Icon::Card, x + 7, y + 5, 13, C_DIM);
        font_.draw(c, x + 24, y + 3, tag, 12, sbusy_ ? C_ACCENT : C_DIM);
    }
    top += kBar;
    c.fill(0, top - 1, kWidth, 1, C_LINE);
    // A prompt or question for this session, or a kept message for an
    // OpenCodeNX that doesn't answer, as a card at the bottom.
    const Json* perm = nullptr;
    const Json* question = nullptr;
    for (const auto& p : perms_.elements())
        if (p["sessionID"].str() == sid_) { perm = &p; break; }
    if (!perm)
        for (const auto& q : questions_.elements())
            if (q["sessionID"].str() == sid_) { question = &q; break; }
    bool stuck = !perm && !question && stuck_app();
    std::vector<Hint> hints;
    const int CL = 8, CW = kWidth - 17, cx = CL + 14, cw = CW - 28;
    auto card = [&](int h) {
        int y = bottom - h - 8;
        c.fill(CL, y, CW, h, C_CARD);
        c.frame(CL, y, CW, h, C_ACCENT);
        bottom = y - 8;
        return y;
    };
    if (perm) {
        auto lines = font_.wrap((*perm)["title"].str(), 14, cw);
        if (lines.size() > 6) lines.resize(6);
        int y = card(36 + (int)lines.size() * font_.line(14) + 58);
        c.icon(Icon::Warn, cx, y + 12, 18, C_ACCENT);
        font_.draw(c, cx + 26, y + 10, font_.fit(T("Allow {0}?", {(*perm)["permission"].str()}), 16, cw - 26), 16, C_TEXT);
        y += 38;
        for (auto& l : lines) {
            font_.draw(c, cx, y, l, 14, C_SOFT);
            y += font_.line(14);
        }
        y += 8;
        int bw = (cw - 16) / 3;
        draw_button(c, cx, y, bw, 36, "A", T("Once"), K_A, true);
        draw_button(c, cx + bw + 8, y, bw, 36, "X", T("Always"), K_X, false);
        draw_button(c, cx + 2 * (bw + 8), y, bw, 36, "Y", T("Reject"), K_Y, false);
    } else if (question) {
        const Json& q = (*question)["questions"][0];
        const auto& opts = q["options"].elements();
        auto lines = font_.wrap(q["question"].str(), 15, cw - 26);
        if (lines.size() > 6) lines.resize(6);
        int n = (int)opts.size(), vis = std::min(n, 6), from = std::max(0, std::min(qopt_ - vis / 2, n - vis));
        int y = card(20 + (int)lines.size() * font_.line(15) + (vis ? 8 + vis * 34 : 0));
        c.icon(Icon::Ask, cx, y + 12, 18, C_ACCENT);
        y += 10;
        for (auto& l : lines) {
            font_.draw(c, cx + 26, y, l, 15, C_TEXT);
            y += font_.line(15);
        }
        y += 8;
        for (int i = from; i < from + vis; i++) {
            bool on = i == qopt_;
            if (on) c.fill(CL + 1, y, CW - 2, 34, C_SEL), c.fill(CL + 1, y, 3, 34, C_ACCENT);
            font_.draw(c, cx + 26, y + 7, font_.fit(opts[(size_t)i]["label"].str(), 15, cw - 30), 15, on ? C_TEXT : C_SOFT);
            hits_.push_back({CL, y, CW, 34, K_A, ACT_OPTION + i});
            y += 34;
        }
        if (n) hints.push_back({K_A, "A", T("Answer")});
        hints.push_back({n ? K_X : K_A, n ? "X" : "A", T("Type")});
        hints.push_back({K_Y, "Y", T("Dismiss")});
    } else if (stuck) {
        auto lines = font_.wrap(T("It's paused behind the HOME menu, or busy. Open it to send your message, or close it: the chat agent sends it."), 13, cw);
        int y = card(38 + (int)lines.size() * font_.line(13) + 56);
        c.icon(Icon::Warn, cx, y + 12, 18, C_ACCENT);
        font_.draw(c, cx + 26, y + 10, font_.fit(T("OpenCodeNX doesn't answer"), 16, cw - 26), 16, C_TEXT);
        y += 38;
        for (auto& l : lines) {
            font_.draw(c, cx, y, l, 13, C_SOFT);
            y += font_.line(13);
        }
        draw_button(c, cx, y + 8, cw, 36, "Y", T("Close OpenCodeNX"), K_Y, true);
        hints.push_back({K_A, "A", T("Write")});
    } else {   // the box to write in
        int y = bottom - kReply + 4, h = kReply - 12;
        c.fill(CL, y, CW, h, C_CARD);
        c.frame(CL, y, CW, h, C_EDGE);
        draw_cap(c, CL + 12, y + 13, "A", C_SOFT);
        hits_.push_back({CL, y, CW, h, K_A, ACT_NONE});
        int right = CL + CW - 8;
        if (sbusy_) {
            int bw = font_.width(T("Stop"), 14) + 48;
            draw_button(c, right - bw, y + 6, bw, h - 12, "X", T("Stop"), K_X, false);
            right -= bw + 8;
        } else if (waits_for_y()) {
            int bw = font_.width(T("Send again"), 14) + 48;
            draw_button(c, right - bw, y + 6, bw, h - 12, "Y", T("Send again"), K_Y, true);
            right -= bw + 8;
        }
        font_.draw(c, CL + 40, y + 11, font_.fit(T("Write a message\xE2\x80\xA6"), 15, right - CL - 44), 15, C_DIM);
        bottom = y - 8;
        hints = {{K_PLUS, "+", T("Model")}, {K_ZR, "ZR", T("Newest")}};
        if (!sbusy_ && msg_here(true)) hints[1] = {K_X, "X", T("Remove it")};
    }
    hints.push_back({K_B, "B", T("Back")});
    toast_above_ = bottom + 8;
    draw_messages(c, top, bottom);
    // Scrolled up: a tab that goes back to the newest (ZR, or a tap).
    if (spos_ > 4) {
        std::string t = snewer_ ? T("New messages") : T("Newest");
        int w = font_.width(t, 13) + 42, x = kChatR - w, by = bottom - 38;
        c.fill(x, by, w, 30, C_SEL);
        c.frame(x, by, w, 30, snewer_ ? C_ACCENT : C_FAINT);
        c.icon(Icon::Down, x + 10, by + 8, 14, snewer_ ? C_ACCENT : C_TEXT);
        font_.draw(c, x + 30, by + 6, t, 13, snewer_ ? C_ACCENT : C_TEXT);
        hits_.push_back({x - 10, by - 6, w + 20, 42, K_ZR, ACT_NONE});
    }
    draw_footer(c, hints);
}

// The messages, the newest at the bottom, cut at the edges as they scroll.
void App::draw_messages(Canvas& c, int top, int bottom) {
    sroom_ = std::max(1, bottom - top - 12);
    lay_out_session();
    int y = stotal_ <= sroom_ ? top + 12 : bottom - 4 - stotal_ + (int)std::lround(spos_);
    c.clip_top = top;
    c.clip_bottom = bottom;
    for (const auto& l : slines_) {
        if (y + l.h > top && y < bottom) {
            if (l.bg) c.fill(kPad, y, kChatR - kPad, l.h, l.bg);
            if (l.bar) c.fill(kPad, y, 3, l.h, l.bar);
            if (l.t == "\x01rule") {
                c.fill(l.x, y + l.h / 2, kChatR - l.x, 1, C_EDGE);
            } else if (l.t == "\x01work") {
                draw_working(c, l.x, y + 9, C_ACCENT);
                const Msg* m = msg_here(false);
                std::string s = m && !(m->ok_at && sbusy_) ? stage(*m) : sactivity_.empty() ? std::string(T("Working")) : sactivity_;
                font_.draw(c, l.x + 32, y + 2, font_.fit(s, 13, kChatR - l.x - 32), 13, C_DIM);
            } else {
                int ty = y + (l.h - font_.line(l.px)) / 2;
                if (l.pre == "\x01quote") c.fill(l.pre_x, y, 2, l.h, C_EDGE);
                else if (l.pre == "\x01" "dot") c.fill(l.pre_x + 3, y + l.h / 2 - 2, 5, 5, l.pre_col);
                else if (l.pre == "\x01ok") c.icon(Icon::Check, l.pre_x, y + (l.h - 14) / 2, 14, l.pre_col);
                else if (l.pre == "\x01" "bad") c.icon(Icon::Cross, l.pre_x, y + (l.h - 14) / 2, 14, l.pre_col);
                else if (l.pre == "\x01run") c.fill(l.pre_x + 4, y + l.h / 2 - 3, 7, 7, pulse(l.pre_col));
                else if (!l.pre.empty()) font_.draw(c, l.pre_x, ty, l.pre, l.px, l.pre_col);
                if (!l.t.empty()) font_.draw(c, l.x, ty, l.t, l.px, l.col);
            }
        }
        y += l.h;
    }
    c.clip_top = 0;
    c.clip_bottom = 1 << 30;
    // Where it is: a bar at the right, bright while it moves.
    if (stotal_ > sroom_) {
        int h = bottom - top - 8;
        int bh = std::max(28, (int)((int64_t)h * sroom_ / stotal_));
        float frac = 1.f - spos_ / (float)(stotal_ - sroom_);
        int by = top + 4 + (int)((float)(h - bh) * frac);
        bool moving = sdrag_ || svel_ != 0 || std::fabs(starget_ - spos_) > 0.5f;
        c.fill(kWidth - 5, by, 3, bh, moving ? C_ACCENT : C_EDGE);
    }
}

}  // namespace ovl
