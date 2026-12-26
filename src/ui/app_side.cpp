// app_side.cpp — OpenCode's side panel on the console: the session's title,
// the context used and the price, the MCP servers, the to-do list, and the
// folder with its git branch; and the short form under the prompt.
#include <algorithm>
#include <cmath>
#include <set>

#include "app.hpp"
#include "app_util.hpp"
#include "core/i18n.hpp"
#include "core/util.hpp"
#include "core/vfs.hpp"

namespace oc::ui {

namespace {

std::string thousands(int64_t n) {   // 12,345
    std::string s = std::to_string(n);
    for (int i = (int)s.size() - 3; i > 0; i -= 3) s.insert((size_t)i, ",");
    return s;
}

// The branch a folder is on, "" outside a repository. Read from .git/HEAD:
// it is asked for after every turn.
std::string git_branch(std::string dir) {
    for (;;) {
        std::string head;
        if (vfs::read_file((dir == "/" ? "" : dir) + "/.git/HEAD", head, 512)) {
            head = trim(head);
            const std::string ref = "ref: refs/heads/";
            return starts_with(head, ref) ? head.substr(ref.size()) : head.substr(0, 7);
        }
        std::string up = vfs::dirname(dir);
        if (dir == "/" || up.empty() || up == dir) return "";
        dir = up;
    }
}

int percent(int64_t used, int64_t limit) { return (int)std::lround(100.0 * (double)used / (double)limit); }

}  // namespace

// As OpenCode's: in view when there is room for it beside the chat (unless
// it was put away), else only while it is open over the chat.
bool App::side_visible() const {
    if (!has_visible_ || sid_.empty() || child_) return false;
    return cols() >= 100 ? eng_.config().sidebar : side_open_;
}

void App::toggle_side() {
    dirty_ = true;
    if (!has_visible_ || child_) {
        toast(T("The side panel shows beside a chat"));
        return;
    }
    if (cols() >= 100) {
        eng_.config().sidebar = !eng_.config().sidebar;
        save_state();
    } else side_open_ = !side_open_;
    side_ms_ = 0;
}

// What the panel shows that isn't in the session itself. Read when the chat
// changes, when a turn ends, and every few seconds while the agent works.
void App::refresh_side(bool turn_ended) {
    bool shown = side_visible();
    if (sid_ != side_sid_ || turn_ended || cwd_ != side_cwd_ || (shown && !side_shown_)) side_ms_ = 0;
    side_shown_ = shown;
    if (side_ms_ && frame_ms_ - side_ms_ < (busy_ ? 3000 : 10000)) return;
    if (cwd_ != side_cwd_ || side_ms_ == 0) {
        std::string b = git_branch(cwd_);
        if (b != branch_) dirty_ = true;
        branch_ = std::move(b);
    }
    side_sid_ = sid_;
    side_cwd_ = cwd_;
    side_ms_ = std::max<int64_t>(1, frame_ms_);

    // Its sub-agents' sessions count, and theirs.
    double cost = 0;
    if (!sid_.empty() && !child_) {
        auto all = eng_.cached_sessions(true, nullptr);
        std::set<std::string> family{sid_};
        for (bool more = true; more;) {
            more = false;
            for (const auto& s : all)
                if (!s.parent_id.empty() && family.count(s.parent_id) && family.insert(s.id).second) {
                    cost += s.cost;
                    more = true;
                }
        }
    }
    if (cost != child_cost_) dirty_ = true;
    child_cost_ = cost;

    if (!shown) return;
    auto servers = eng_.mcp().status();
    auto same = [](const mcp::Status& a, const mcp::Status& b) { return a.name == b.name && a.status == b.status; };
    if (!std::equal(servers.begin(), servers.end(), side_mcp_.begin(), side_mcp_.end(), same)) dirty_ = true;
    side_mcp_ = std::move(servers);
}

// "8.2K (1%) · $0.02", as under OpenCode's prompt: no price while it is free.
std::string App::usage_text() const {
    std::string s;
    if (ctx_tokens_ > 0) {
        s = fmt_tokens(ctx_tokens_);
        if (ctx_limit_ > 0) s += " (" + std::to_string(percent(ctx_tokens_, ctx_limit_)) + "%)";
    }
    double cost = cost_ + child_cost_;
    if (cost > 0) s += (s.empty() ? "" : " · ") + fmt_cost(cost);
    return s;
}

void App::draw_side() {
    const Theme& th = *th_;
    const int lh = g_.line_h(), cw = g_.char_w();
    const int sw = side_w(), x0 = w_ - sw, y0 = chat_y_, y1 = h_ - osk_h_;
    if (!side_beside()) {   // over the chat: a tap beside it closes it
        g_.fill(0, y0, x0, y1 - y0, 0x000000, 70);
        add_hit(0, y0, w_, y1 - y0, [this] { toggle_side(); });
    }
    g_.fill(x0, y0, sw, y1 - y0, th.panel);
    add_hit(x0, y0, sw, y1 - y0, nullptr);

    const int x = x0 + 2 * cw, w = sw - 4 * cw;
    LayoutCtx ctx = layout_ctx(w);
    auto wrapped = [&](std::vector<Run> runs, int indent) {
        std::vector<Line> out;
        Line base;
        base.indent = indent;
        wrap(ctx, std::move(runs), base, out);
        return out;
    };

    // The bottom: where the agent works.
    std::string dir = vfs::display(cwd_) + (branch_.empty() ? "" : ":" + branch_);
    std::vector<Line> foot = wrapped({Run{dir, th.muted}}, 0);
    if (foot.size() > 3) foot.erase(foot.begin(), foot.end() - 3);
    int fy = y1 - lh - (int)foot.size() * lh;
    for (size_t i = 0; i < foot.size(); i++) draw_line(foot[i], x, fy + (int)i * lh, w);
    const int bottom = fy - lh;

    int y = y0 + lh;
    auto put = [&](const Line& l) {
        if (y + lh <= bottom) draw_line(l, x, y, w);
        y += lh;
    };
    auto text = [&](const std::string& s, uint32_t color, uint8_t style = kRegular) {
        if (y + lh <= bottom) g_.text(x, y, s, color, style, w);
        y += lh;
    };

    std::vector<Line> name = wrapped({Run{title_.empty() ? std::string(T("Untitled")) : title_, th.text, kBold}}, 0);
    if (name.size() > 3) name.resize(3);
    for (const auto& l : name) put(l);
    y += lh;

    double cost = cost_ + child_cost_;
    if (ctx_tokens_ > 0 || cost > 0) {
        text(T("Context"), th.text, kBold);
        if (ctx_tokens_ > 0) {
            text(T("{0} tokens", {thousands(ctx_tokens_)}), th.muted);
            if (ctx_limit_ > 0) text(T("{0}% used", {std::to_string(percent(ctx_tokens_, ctx_limit_))}), th.muted);
        }
        if (cost > 0) text(T("{0} spent", {fmt_cost(cost)}), th.muted);
        y += lh;
    }

    if (!side_mcp_.empty()) {
        int top = y;
        text("MCP", th.text, kBold);
        for (const auto& s : side_mcp_) {
            bool up = s.status == "connected", bad = s.status == "failed", off = s.status == "disabled";
            std::string st = up ? T("Connected") : bad ? T("Error") : off ? T("Disabled") : T("Connecting…");
            if (y + lh <= bottom) {
                int sx = x + w - g_.width(st);
                int nx = g_.text(x, y, "• ", up ? th.success : bad ? th.error : th.muted);
                g_.text(nx, y, s.name, th.text, kBold, sx - cw - nx);
                g_.text(sx, y, st, bad ? th.error : th.muted);
            }
            y += lh;
        }
        add_hit(x0, top, sw, y - top, [this] { open_mcp(); });
        y += lh;
    }

    if (!todos_.empty() && (bottom - y) / lh < 3) {   // the keyboard is up: how many are left, as when OpenCode folds it
        size_t left = 0;
        for (const auto& t : todos_) left += t.status == "pending" || t.status == "in_progress";
        if (y + lh <= bottom) {
            int nx = g_.text(x, y, T("Todo"), th.text, kBold);
            g_.text(nx + cw, y, T("({0} remaining)", {std::to_string(left)}), th.muted);
        }
    } else if (!todos_.empty()) {
        text(T("Todo"), th.text, kBold);
        std::vector<std::vector<Line>> rows;
        int total = 0;
        for (const auto& t : todos_) {
            bool now = t.status == "in_progress", gone = t.status == "cancelled";
            uint32_t c = now ? th.warning : gone ? blend(th.muted, th.panel, 0.5f) : th.muted;
            const char* mark = t.status == "completed" ? "[✓]" : now ? "[•]" : gone ? "[-]" : "[ ]";
            rows.push_back(wrapped({Run{t.content, c}}, 4 * cw));
            if (rows.back().empty()) rows.back().push_back(Line{});
            rows.back().front().runs.insert(rows.back().front().runs.begin(), Run{mark, c});
            total += (int)rows.back().size();
        }
        // When they don't all fit, the ones done first make room.
        size_t from = 0;
        const int room = std::max(1, (bottom - y) / lh);
        if (total > room) {
            while (from + 1 < rows.size() && total + 1 > room && (todos_[from].status == "completed" || todos_[from].status == "cancelled"))
                total -= (int)rows[from++].size();
            if (from) text(T("{0} done", {std::to_string(from)}), th.muted);
        }
        for (size_t i = from; i < rows.size(); i++) {
            int left = (bottom - y) / lh;
            if (left < 1) break;
            if (left == 1 && i + 1 < rows.size()) {
                text(T("+{0} more", {std::to_string(rows.size() - i)}), th.muted);
                break;
            }
            for (size_t k = 0; k < rows[i].size() && (bottom - y) / lh >= 1; k++) {
                Line& l = rows[i][k];
                if (k == 0) {   // the mark, then the text in its column
                    g_.text(x, y, l.runs.front().text, l.runs.front().fg);
                    l.runs.erase(l.runs.begin());
                }
                put(l);
            }
        }
    }
}

}  // namespace oc::ui
