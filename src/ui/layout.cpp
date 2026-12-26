// layout.cpp — see layout.hpp.
#include "layout.hpp"

#include "core/i18n.hpp"

#include "core/util.hpp"

namespace oc::ui {

void wrap(const LayoutCtx& ctx, const std::vector<Run>& runs, const Line& proto, std::vector<Line>& out) {
    int max_w = std::max(40, ctx.width - proto.indent);
    Line cur = proto;
    cur.runs.clear();
    int x = 0;
    bool any = false;
    auto flush = [&] {
        out.push_back(cur);
        cur = proto;
        cur.runs.clear();
        x = 0;
    };
    auto put = [&](const Run& base, const std::string& piece, int w) {
        if (!cur.runs.empty() && cur.runs.back().fg == base.fg && cur.runs.back().style == base.style &&
            cur.runs.back().has_bg == base.has_bg && cur.runs.back().bg == base.bg)
            cur.runs.back().text += piece;
        else {
            Run r = base;
            r.text = piece;
            cur.runs.push_back(r);
        }
        x += w;
        any = true;
    };
    for (const Run& run : runs) {
        // Split into words and spaces; newlines force a break.
        size_t i = 0;
        const std::string& t = run.text;
        while (i < t.size()) {
            if (t[i] == '\n') { flush(); i++; continue; }
            size_t j = i;
            bool space = t[i] == ' ';
            while (j < t.size() && t[j] != '\n' && (t[j] == ' ') == space) j++;
            std::string piece = t.substr(i, j - i);
            i = j;
            int w = ctx.measure(piece, run.style);
            if (space) {
                if (x == 0 && !cur.runs.empty()) continue;   // no leading spaces after a wrap
                if (x + w > max_w) { flush(); continue; }
                put(run, piece, w);
                continue;
            }
            if (x + w <= max_w) { put(run, piece, w); continue; }
            if (w <= max_w && x > 0) {
                // Drop trailing spaces before wrapping.
                if (!cur.runs.empty()) {
                    std::string& last = cur.runs.back().text;
                    while (!last.empty() && last.back() == ' ') last.pop_back();
                }
                flush();
                put(run, piece, w);
                continue;
            }
            // A word longer than the line: break it by characters.
            size_t k = 0;
            std::string chunk;
            int cw = 0;
            while (k < piece.size()) {
                size_t start = k;
                uint32_t cp = utf8_next(piece, k);
                std::string ch = piece.substr(start, k - start);
                int gw = ctx.measure(ch, run.style);
                if (x + cw + gw > max_w && (cw > 0 || x > 0)) {
                    if (!chunk.empty()) put(run, chunk, cw);
                    flush();
                    chunk.clear();
                    cw = 0;
                }
                (void)cp;
                chunk += ch;
                cw += gw;
            }
            if (!chunk.empty()) put(run, chunk, cw);
        }
    }
    if (any || cur.runs.empty()) out.push_back(cur);
}

std::vector<Run> inline_runs(const std::string& text, uint32_t fg, const Theme& th, uint8_t base_style) {
    std::vector<Run> runs;
    std::string cur;
    uint8_t style = base_style;
    auto push = [&](const std::string& s, uint32_t color, uint8_t st, bool code = false) {
        if (s.empty()) return;
        Run r;
        r.text = s;
        r.fg = color;
        r.style = st;
        if (code) { r.has_bg = true; r.bg = th.element; }
        runs.push_back(r);
    };
    size_t i = 0;
    while (i < text.size()) {
        char c = text[i];
        if (c == '`') {
            size_t e = text.find('`', i + 1);
            if (e != std::string::npos) {
                push(cur, fg, style);
                cur.clear();
                push(text.substr(i + 1, e - i - 1), th.code, style, true);
                i = e + 1;
                continue;
            }
        }
        if ((c == '*' || c == '_') && i + 1 < text.size() && text[i + 1] == c) {
            push(cur, fg, style);
            cur.clear();
            style ^= kBold;
            i += 2;
            continue;
        }
        if (c == '*' || (c == '_' && (i == 0 || !isalnum((unsigned char)text[i - 1])))) {
            // Only treat as emphasis when it opens/closes around a word.
            bool opens = !(style & kItalic) && i + 1 < text.size() && text[i + 1] != ' ';
            bool closes = (style & kItalic) && i > 0 && text[i - 1] != ' ';
            if (opens || closes) {
                push(cur, fg, style);
                cur.clear();
                style ^= kItalic;
                i++;
                continue;
            }
        }
        if (c == '[') {
            size_t close = text.find("](", i);
            size_t end = close == std::string::npos ? std::string::npos : text.find(')', close);
            if (close != std::string::npos && end != std::string::npos && text.find('\n', i) > end) {
                push(cur, fg, style);
                cur.clear();
                push(text.substr(i + 1, close - i - 1), th.link, (uint8_t)(style | kUnderline));
                i = end + 1;
                continue;
            }
        }
        cur += c;
        i++;
    }
    push(cur, fg, style);
    return runs;
}

namespace {

// A table row's cells; a | in `code` or after a backslash is text.
std::vector<std::string> table_cells(const std::string& row) {
    std::vector<std::string> cells;
    std::string cur;
    bool code = false;
    size_t end = row.size() > 1 && row.back() == '|' && row[row.size() - 2] != '\\' ? row.size() - 1 : row.size();
    for (size_t i = row[0] == '|' ? 1 : 0; i < end; i++) {
        if (row[i] == '\\' && i + 1 < end && row[i + 1] == '|') { cur += '|'; i++; continue; }
        if (row[i] == '`') code = !code;
        if (row[i] == '|' && !code) { cells.push_back(trim(cur)); cur.clear(); continue; }
        cur += row[i];
    }
    cells.push_back(trim(cur));
    return cells;
}

bool table_rule(const std::string& t) { return t.size() > 2 && t[0] == '|' && t.find('-') != std::string::npos && t.find_first_not_of("|-: ") == std::string::npos; }

// A grid, as OpenCode draws one: columns as wide as what is in them, or
// sharing the width with their text wrapped. False when there isn't room.
bool table(const LayoutCtx& ctx, const std::vector<std::string>& rows, uint32_t fg, const Line& proto, std::vector<Line>& out) {
    const Theme& th = *ctx.theme;
    const int cw = std::max(1, ctx.measure(" ", 0));
    std::vector<std::vector<std::vector<Run>>> cells;   // by row, then column
    std::vector<char> align;
    for (const auto& c : table_cells(rows[1])) align.push_back(c.size() > 1 && c.back() == ':' ? (c[0] == ':' ? 'c' : 'r') : 'l');
    const size_t n = align.size();
    std::vector<int> want(n, 1);
    for (size_t r = 0; r < rows.size(); r++) {
        if (r == 1) continue;
        auto cs = table_cells(rows[r]);
        cs.resize(n);
        cells.emplace_back();
        for (size_t c = 0; c < n; c++) {
            cells.back().push_back(inline_runs(cs[c], fg, th, r == 0 ? kBold : 0));
            int w = 0;
            for (const auto& run : cells.back().back()) w += ctx.measure(run.text, run.style);
            want[c] = std::max(want[c], (w + cw - 1) / cw);
        }
    }
    int room = (ctx.width - proto.indent) / cw - (int)(3 * n + 1);
    std::vector<int> width = want;
    int total = 0;
    for (int w : want) total += w;
    if (total > room) {
        if (room < (int)n * 5) return false;
        // The narrow columns keep their width, the others share the rest.
        std::vector<bool> set(n, false);
        int left = room, open = (int)n;
        for (bool again = true; again && open;) {
            again = false;
            for (size_t c = 0; c < n; c++)
                if (!set[c] && want[c] <= left / open) {
                    set[c] = again = true;
                    left -= want[c];
                    if (--open == 0) break;
                }
        }
        for (size_t c = 0; c < n; c++)
            if (!set[c]) { width[c] = left / open; left -= width[c]; open--; }
    }
    auto text = [](const std::string& s, uint32_t color) { Run r; r.text = s; r.fg = color; return r; };
    auto rule = [&](const char* a, const char* b, const char* c) {
        std::string s = a;
        for (size_t i = 0; i < n; i++) {
            for (int k = 0; k < width[i] + 2; k++) s += "─";
            s += i + 1 < n ? b : c;
        }
        Line l = proto;
        l.runs = {text(s, th.border)};
        out.push_back(l);
    };
    std::vector<std::vector<std::vector<Line>>> laid;
    bool tall = false;
    for (const auto& row : cells) {
        laid.emplace_back();
        for (size_t c = 0; c < n; c++) {
            LayoutCtx cc = ctx;
            cc.width = width[c] * cw;
            std::vector<Line> ls;
            wrap(cc, row[c], Line{}, ls);
            tall |= ls.size() > 1 && laid.size() > 1;
            laid.back().push_back(std::move(ls));
        }
    }
    rule("┌", "┬", "┐");
    for (size_t r = 0; r < laid.size(); r++) {
        if (r == 1 || (r > 1 && tall)) rule("├", "┼", "┤");
        size_t h = 1;
        for (const auto& c : laid[r]) h = std::max(h, c.size());
        for (size_t k = 0; k < h; k++) {
            Line l = proto;
            l.runs = {text("│ ", th.border)};
            for (size_t c = 0; c < n; c++) {
                int w = 0;
                if (k < laid[r][c].size())
                    for (const auto& run : laid[r][c][k].runs) w += ctx.measure(run.text, run.style);
                int pad = std::max(0, (width[c] * cw - w) / cw), before = align[c] == 'r' ? pad : align[c] == 'c' ? pad / 2 : 0;
                if (before) l.runs.push_back(text(std::string((size_t)before, ' '), fg));
                if (k < laid[r][c].size()) l.runs.insert(l.runs.end(), laid[r][c][k].runs.begin(), laid[r][c][k].runs.end());
                l.runs.push_back(text(std::string((size_t)(pad - before), ' ') + (c + 1 < n ? " │ " : " │"), th.border));
            }
            out.push_back(l);
        }
    }
    rule("└", "┴", "┘");
    return true;
}

}  // namespace

void markdown(const LayoutCtx& ctx, const std::string& md, uint32_t fg, const Line& proto, std::vector<Line>& out) {
    const Theme& th = *ctx.theme;
    auto lines = split_lines(md);
    bool in_code = false;
    for (size_t i = 0; i < lines.size(); i++) {
        std::string l = lines[i];
        std::string t = trim(l);
        if (starts_with(t, "```")) {
            in_code = !in_code;
            if (in_code) {
                std::string lang = trim(t.substr(3));
                Line p = proto;
                p.has_bg = true;
                p.bg = th.panel;
                Run r;
                r.text = lang.empty() ? " " : lang;
                r.fg = th.muted;
                p.runs = {r};
                out.push_back(p);
            } else {
                Line p = proto;
                p.has_bg = true;
                p.bg = th.panel;
                out.push_back(p);
            }
            continue;
        }
        if (in_code) {
            Line p = proto;
            p.has_bg = true;
            p.bg = th.panel;
            p.indent += ctx.measure("  ", 0);
            Run r;
            r.text = replace_all(l, "\t", "    ");
            r.fg = th.code;
            wrap(ctx, {r}, p, out);
            continue;
        }
        if (t.empty()) {
            if (!out.empty() && !(out.back().runs.empty() && !out.back().has_bg)) {
                Line p = proto;
                out.push_back(p);
            }
            continue;
        }
        if (t == "---" || t == "***" || t == "___") {
            Line p = proto;
            Run r;
            int n = std::max(3, (ctx.width - proto.indent) / std::max(1, ctx.measure("─", 0)) - 1);
            for (int k = 0; k < n; k++) r.text += "─";
            r.fg = th.border;
            p.runs = {r};
            out.push_back(p);
            continue;
        }
        if (t[0] == '#') {
            size_t level = 0;
            while (level < t.size() && t[level] == '#') level++;
            if (level <= 6 && level < t.size() && t[level] == ' ') {
                std::vector<Run> runs = inline_runs(trim(t.substr(level)), th.heading, th, kBold);
                wrap(ctx, runs, proto, out);
                continue;
            }
        }
        if (t[0] == '>') {
            Line p = proto;
            p.indent += ctx.measure("│ ", 0);
            std::string body = trim(t.substr(1));
            std::vector<Run> runs = inline_runs(body, th.quote, th, kItalic);
            std::vector<Line> tmp;
            wrap(ctx, runs, p, tmp);
            for (auto& tl : tmp) {
                tl.indent -= ctx.measure("│ ", 0);
                Run bar;
                bar.text = "│ ";
                bar.fg = th.border;
                tl.runs.insert(tl.runs.begin(), bar);
                out.push_back(tl);
            }
            continue;
        }
        // Lists: "- ", "* ", "+ ", "1. ", "- [ ] ".
        size_t lead = l.find_first_not_of(' ');
        std::string bullet;
        std::string body;
        if ((t[0] == '-' || t[0] == '*' || t[0] == '+') && t.size() > 1 && t[1] == ' ') {
            bullet = "▪ ";
            body = t.substr(2);
            if (starts_with(body, "[ ] ")) { bullet = "□ "; body = body.substr(4); }
            else if (starts_with(body, "[x] ") || starts_with(body, "[X] ")) { bullet = "✓ "; body = body.substr(4); }
        } else {
            size_t d = 0;
            while (d < t.size() && isdigit((unsigned char)t[d])) d++;
            if (d > 0 && d + 1 < t.size() && (t[d] == '.' || t[d] == ')') && t[d + 1] == ' ') {
                bullet = t.substr(0, d + 1) + " ";
                body = t.substr(d + 2);
            }
        }
        if (!bullet.empty()) {
            Line p = proto;
            int bw = ctx.measure(bullet, 0);
            p.indent += (int)(lead / 2) * ctx.measure("  ", 0) + bw;
            std::vector<Line> tmp;
            wrap(ctx, inline_runs(body, fg, th), p, tmp);
            if (!tmp.empty()) {
                Run b;
                b.text = bullet;
                b.fg = th.primary;
                tmp[0].runs.insert(tmp[0].runs.begin(), b);
                tmp[0].indent -= bw;
            }
            out.insert(out.end(), tmp.begin(), tmp.end());
            continue;
        }
        if (t[0] == '|' && i + 1 < lines.size() && table_rule(trim(lines[i + 1]))) {
            std::vector<std::string> rows;
            size_t e = i;
            for (; e < lines.size() && !trim(lines[e]).empty() && trim(lines[e])[0] == '|'; e++) rows.push_back(trim(lines[e]));
            if (table(ctx, rows, fg, proto, out)) {
                i = e - 1;
                continue;
            }
        }
        // No room for its columns, or not a whole table yet: the rows as they are.
        if (t[0] == '|') {
            bool sep = t.find_first_not_of("|-: ") == std::string::npos;
            if (sep) continue;
            Run r;
            r.text = t;
            r.fg = fg;
            wrap(ctx, inline_runs(t, fg, th), proto, out);
            continue;
        }
        wrap(ctx, inline_runs(t, fg, th), proto, out);
    }
    // Trim trailing blank lines.
    while (!out.empty() && out.back().runs.empty() && !out.back().has_bg) out.pop_back();
}

// Where a Markdown text can be cut so its pieces lay out exactly as the whole:
// after a blank line outside code blocks (markdown() keeps no other state from
// one line to the next), once the piece has something to show. Pieces are at
// least `min` bytes; only complete lines count, so the cuts found in a text
// stay the same as it grows.
std::vector<size_t> markdown_cuts(const std::string& text, size_t min) {
    std::vector<size_t> cuts;
    bool in_code = false, content = false;   // the piece so far has something to show
    size_t start = 0, pos = 0;
    while (pos < text.size()) {
        size_t nl = text.find('\n', pos);
        if (nl == std::string::npos) break;
        std::string t = trim(text.substr(pos, nl - pos));
        if (starts_with(t, "```")) {
            in_code = !in_code;
            content = true;
        } else if (!t.empty() || in_code) {
            content = true;
        } else if (content && pos - start >= min) {
            cuts.push_back(nl + 1);
            start = nl + 1;
            content = false;
        }
        pos = nl + 1;
    }
    return cuts;
}

void plain(const LayoutCtx& ctx, const std::string& text, uint32_t fg, const Line& proto, std::vector<Line>& out, int max_lines) {
    auto lines = split_lines(text);
    while (!lines.empty() && trim(lines.back()).empty()) lines.pop_back();
    size_t start = 0;
    std::vector<Line> tmp;
    if (max_lines > 0 && (int)lines.size() > max_lines) {
        start = lines.size() - (size_t)max_lines;
        Line p = proto;
        Run r;
        r.text = T("… {0} earlier lines", {std::to_string(start)});
        r.fg = ctx.theme->muted;
        r.style = kItalic;
        p.runs = {r};
        tmp.push_back(p);
    }
    for (size_t i = start; i < lines.size(); i++) {
        Run r;
        r.text = replace_all(lines[i], "\t", "    ");
        r.fg = fg;
        wrap(ctx, {r}, proto, tmp);
    }
    out.insert(out.end(), tmp.begin(), tmp.end());
}

void diff(const LayoutCtx& ctx, const std::string& text, const Line& proto, std::vector<Line>& out, int max_lines) {
    const Theme& th = *ctx.theme;
    auto lines = split_lines(text);
    int n = 0;
    for (const auto& l : lines) {
        if (starts_with(l, "---") || starts_with(l, "+++")) continue;
        if (max_lines > 0 && n >= max_lines) {
            Line p = proto;
            Run r;
            r.text = T("… diff continues");
            r.fg = th.muted;
            r.style = kItalic;
            p.runs = {r};
            out.push_back(p);
            break;
        }
        Line p = proto;
        Run r;
        r.text = replace_all(l, "\t", "    ");
        if (starts_with(l, "@@")) r.fg = th.info;
        else if (starts_with(l, "+")) { r.fg = th.diff_add; p.has_bg = true; p.bg = th.diff_add_bg; }
        else if (starts_with(l, "-")) { r.fg = th.diff_del; p.has_bg = true; p.bg = th.diff_del_bg; }
        else r.fg = th.muted;
        wrap(ctx, {r}, p, out);
        n++;
    }
}

}  // namespace oc::ui
