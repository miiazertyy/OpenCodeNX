// screen.cpp: the Dev Installer's screen (see screen.hpp).
#include "screen.hpp"

#include <algorithm>
#include <cstdio>

namespace devinstaller {
namespace {

// OpenCode's dark theme, as the app has it ("opencode" in src/ui/gfx.cpp).
constexpr uint32_t kBg = 0xFF0A0A0A, kPanel = 0xFF141414, kElement = 0xFF1E1E1E, kBorder = 0xFF3C3C3C,
                   kText = 0xFFEEEEEE, kMuted = 0xFF808080, kPrimary = 0xFFFAB283, kError = 0xFFE06C75,
                   kWarning = 0xFFF5A742, kSuccess = 0xFF7FD88F, kInfo = 0xFF5C9CF5;

uint32_t mix(uint32_t a, uint32_t b, float t) {
    auto ch = [&](int sh) {
        float x = (float)((a >> sh) & 255) * (1 - t) + (float)((b >> sh) & 255) * t;
        return (uint32_t)(x + 0.5f) << sh;
    };
    return 0xFF000000u | ch(16) | ch(8) | ch(0);
}

// The OpenCode wordmark, pixel art from the brand SVGs (as in the app):
// g "open" grey, w "code" white, s the inner shadow, n x "nx" in the accent.
const char* kWordmark[7] = {
    ".................................w...........",
    "gggg.gggg.gggg.ggg..wwww.wwww.wwww.wwww.nnn..x..x",
    "g..g.g..g.g..g.g..g.w....w..w.w..w.w..w.n..n.x..x",
    "gssg.gssg.gggg.gssg.wsss.wssw.wssw.wwww.nssn..xx.",
    "gssg.gssg.gsss.gssg.wsss.wssw.wssw.wsss.nssn.x..x",
    "gggg.gggg.gggg.gssg.wwww.wwww.wwww.wwww.nssn.x..x",
    ".....g...........................................",
};

void wordmark(oc::img::Surface& s, int x, int y, int pw, int ph) {
    for (int r = 0; r < 7; r++)
        for (int c = 0; kWordmark[r][c]; c++) {
            uint32_t col;
            switch (kWordmark[r][c]) {
                case 'g': col = mix(kMuted, kText, 0.45f); break;
                case 'w': col = kText; break;
                case 's': col = c >= 40 ? mix(kBg, kPrimary, 0.4f) : mix(kBg, kText, 0.28f); break;
                case 'n': case 'x': col = kPrimary; break;
                default: continue;
            }
            s.fill(x + c * pw, y + r * ph, pw, ph, col);
        }
}

uint32_t state_color(const std::string& st) {
    return st == "passed" ? kSuccess : st == "failed" || st == "cancelled" ? kError : kWarning;
}

std::string mb(uint64_t n) {
    char b[32];
    snprintf(b, sizeof b, "%.1f MB", n / 1048576.0);
    return b;
}

}  // namespace

void draw(oc::img::Surface& s, Fonts& f, const View& v) {
    const int W = s.width(), H = s.height(), px = 22, small = 19;
    const int lh = f.regular.line(px);
    s.clear(kBg);

    // The wordmark, and under it what this is and what it's doing.
    const int pw = 8, ph = 10;
    int y = 44;
    wordmark(s, (W - 49 * pw) / 2, y, pw, ph);
    y += 7 * ph + 22;
    std::string name = "Dev Installer", ver = "  " + v.version;
    int nw = f.bold.width(name, px), vw = f.regular.width(ver, px);
    int x = (W - nw - vw) / 2;
    x = f.bold.draw(s, x, y, name, px, kText);
    f.regular.draw(s, x, y, ver, px, kMuted);
    y += lh;
    if (!v.status.empty()) {
        std::string st = f.regular.fit(v.status, small, W - 200);
        f.regular.draw(s, (W - f.regular.width(st, small)) / 2, y + 4, st, small, kMuted);
    }
    y += lh + 18;

    const int x0 = 180, cw = W - 2 * x0, pad = 24, bottom = H - 56;

    // Asking for a GitHub token: one panel, the steps on the left and the
    // page's QR code on the right.
    if (v.ask.on) {
        const View::Ask& a = v.ask;
        const int top = y - 6, h = bottom - 22 - top, sl = f.regular.line(small);
        s.fill(x0 - 60, top, cw + 120, h, kPanel);
        s.fill(x0 - 60, top, 4, h, a.ok ? kSuccess : kPrimary);
        int qs = 0, side = 0;
        if (a.qr > 0) {
            qs = std::max(3, std::min(7, 250 / (a.qr + 8)));
            side = (a.qr + 8) * qs;
        }
        const int right = x0 + cw + 60 - pad, qx = right - side;
        const int tx = x0 - 60 + pad + 4, tw = (side ? qx - 36 : right) - tx;
        int ty = top + pad;
        f.bold.draw(s, tx, ty, "Faster downloads with a GitHub token", px, kText);
        ty += lh + 2;
        std::string lead = a.why.empty() ? "Without a token, builds come through nightly.link, a free service that is "
                                           "sometimes slow or down. With one, they come straight from GitHub."
                                         : a.why;
        for (const auto& l : f.regular.wrap(lead, small, tw)) {
            f.regular.draw(s, tx, ty, l, small, a.why.empty() ? kMuted : kWarning);
            ty += sl;
        }
        ty += 14;
        std::vector<std::string> steps;
        if (!a.url.empty()) {
            steps = {"Scan the code with your phone, or open this address on a PC on the same network:",
                     "On that page, tap Make a token on GitHub. Leave every box unticked and press Generate token.",
                     "Copy the token, paste it in the page and press Send. The console checks it with GitHub."};
        } else {
            steps = {"On a phone or PC, make a classic token at github.com/settings/tokens/new, with no box ticked.",
                     "Press A and type it here. The console checks it with GitHub."};
        }
        for (size_t i = 0; i < steps.size(); i++) {
            s.fill(tx, ty + 1, 28, 28, kElement);
            std::string n = std::to_string(i + 1);
            f.bold.draw(s, tx + (28 - f.bold.width(n, small)) / 2, ty + 3, n, small, kPrimary);
            for (const auto& l : f.regular.wrap(steps[i], small, tw - 44)) {
                f.regular.draw(s, tx + 44, ty + 3, l, small, kText);
                ty += sl;
            }
            if (i == 0 && !a.url.empty()) {
                f.bold.draw(s, tx + 44, ty + 5, f.bold.fit(a.url, small, tw - 44), small, kPrimary);
                ty += sl + 4;
            }
            ty += 12;
        }
        if (!a.url.empty()) f.regular.draw(s, tx + 44, ty, "Or press A to type it here.", small, kMuted);
        if (!a.result.empty()) {
            auto lines = f.regular.wrap(a.result, small, tw);
            int ry = top + h - pad - (int)lines.size() * sl;
            for (const auto& l : lines) {
                f.regular.draw(s, tx, ry, l, small, a.ok ? kSuccess : kError);
                ry += sl;
            }
        }
        if (side) {
            int qy = top + pad;
            s.fill(qx, qy, side, side, 0xFFFFFFFF);
            for (int yy = 0; yy < a.qr; yy++)
                for (int xx = 0; xx < a.qr; xx++)
                    if (a.mods[(size_t)(yy * a.qr + xx)]) s.fill(qx + (4 + xx) * qs, qy + (4 + yy) * qs, qs, qs, 0xFF000000);
            std::string cap = "Scan with your phone";
            f.regular.draw(s, qx + (side - f.regular.width(cap, small)) / 2, qy + side + 12, cap, small, kMuted);
        }
    }

    // The newest build: a panel with a bar on its left, like OpenCode's blocks.
    if (!v.build.empty() && !v.ask.on) {
        int h = pad * 2 + lh * (1 + (int)v.rows.size()) + 8;
        s.fill(x0, y, cw, h, kPanel);
        s.fill(x0, y, 4, h, kPrimary);
        int tx = x0 + pad + 4, ty = y + pad;
        int ax = f.bold.draw(s, tx, ty, "Newest build of main", px, kText);
        f.regular.draw(s, ax + 16, ty, v.build, px, kPrimary);
        if (!v.checks.empty()) {
            std::string c = "checks " + v.checks;
            int w = f.regular.width(c, px), rx = x0 + cw - pad - w;
            s.fill(rx - 22, ty + px / 2, 10, 10, state_color(v.checks));
            f.regular.draw(s, rx, ty, c, px, state_color(v.checks));
        }
        ty += lh + 8;
        for (const auto& [k, val] : v.rows) {
            f.regular.draw(s, tx, ty, k, px, kMuted);
            f.regular.draw(s, tx + 190, ty, f.regular.fit(val, px, cw - pad * 2 - 194), px, kText);
            ty += lh;
        }
        y += h + 22;
    }

    // A download: what, how far, how fast.
    if (!v.task.empty() && !v.ask.on) {
        int pct = v.total ? (int)(v.done * 100 / v.total) : 0;
        std::string p = std::to_string(std::min(pct, 100)) + "%";
        f.bold.draw(s, x0, y, v.task, px, kText);
        f.bold.draw(s, x0 + cw - f.bold.width(p, px), y, p, px, kPrimary);
        y += lh + 4;
        s.fill(x0, y, cw, 10, kElement);
        if (v.total) s.fill(x0, y, (int)((double)cw * std::min<uint64_t>(v.done, v.total) / (double)v.total), 10, kPrimary);
        y += 10 + 10;
        std::string under = mb(v.done) + " of " + mb(v.total);
        if (v.rate > 0) {
            char r[32];
            snprintf(r, sizeof r, "  ·  %.1f MB/s", v.rate / 1048576.0);
            under += r;
        }
        f.regular.draw(s, x0, y, under, small, kMuted);
        y += lh + 16;
    }

    // What happened, newest last; as many as fit.
    std::vector<std::pair<uint32_t, std::string>> lines;   // marker colour (0: none), text
    for (const auto& n : v.ask.on ? std::vector<View::Note>() : v.notes) {
        uint32_t c = n.kind == View::Ok ? kSuccess : n.kind == View::Warn ? kWarning : n.kind == View::Error ? kError : kInfo;
        bool first = true;
        for (const auto& l : f.regular.wrap(n.text, px, cw - 28)) {
            lines.push_back({first ? c : 0, l});
            first = false;
        }
    }
    int fit = std::max(0, (bottom - 16 - y) / lh);
    size_t from = lines.size() > (size_t)fit ? lines.size() - (size_t)fit : 0;
    for (size_t i = from; i < lines.size(); i++, y += lh) {
        if (lines[i].first) s.fill(x0, y + px / 2 + 1, 8, 8, lines[i].first);
        f.regular.draw(s, x0 + 28, y, lines[i].second, px, lines[i].first == kError ? kError : kText);
    }

    // Key hints along the bottom, as OpenCode shows them: the key bright,
    // what it does muted.
    s.fill(0, bottom, W, H - bottom, kPanel);
    s.fill(0, bottom, W, 1, kBorder);
    int hx = 40, hy = bottom + (H - bottom - px) / 2 - 2;
    for (const auto& [k, what] : v.keys) {
        hx = f.bold.draw(s, hx, hy, k, px, kText);
        hx = f.regular.draw(s, hx + 10, hy, what, px, kMuted) + 36;
    }
    std::string repo = "miiazertyy/OpenCodeNX";
    f.regular.draw(s, W - 40 - f.regular.width(repo, small), hy + 2, repo, small, mix(kBg, kMuted, 0.7f));
}

}  // namespace devinstaller
