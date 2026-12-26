// app_session.cpp — OpenCode's session commands on the console: jump to one
// of your messages (/timeline), fork from one (/fork), look for a text in
// the chat (/find) and ask a side question (/btw).
#include <algorithm>
#include <cmath>
#include <cstring>
#include <ctime>
#include <memory>
#include <set>

#include "app.hpp"
#include "app_util.hpp"
#include "core/i18n.hpp"
#include "core/util.hpp"
#include "platform/platform.hpp"
#include "server/server.hpp"

namespace oc::ui {

namespace {

std::string one_line(std::string s) {
    for (auto& c : s)
        if (c == '\n' || c == '\t' || c == '\r') c = ' ';
    return trim(s);
}

// When a message was sent: the time today, the date and time before that.
std::string sent_at(int64_t ms) {
    time_t t = (time_t)(ms / 1000), now = time(nullptr);
    struct tm a, b;
    localtime_r(&t, &a);
    localtime_r(&now, &b);
    char s[32];
    strftime(s, sizeof s, a.tm_year == b.tm_year && a.tm_yday == b.tm_yday ? "%H:%M" : "%Y-%m-%d %H:%M", &a);
    return s;
}

std::string text_of(const Line& l) {
    std::string s;
    for (const auto& r : l.runs) s += r.text;
    return s;
}

}  // namespace

// ─── Something to read ───────────────────────────────────────────────────────

void App::open_doc(const std::string& title, const std::string& sub, const std::string& md) {
    Modal m;
    m.kind = Kind::Doc;
    m.doc.title = title;
    m.doc.sub = one_line(sub);
    m.doc.md = md;
    modals_.push_back(std::move(m));
    dirty_ = true;
}

void App::draw_doc(DocModal& d) {
    const Theme& th = *th_;
    int lh = g_.line_h(), cw = g_.char_w();
    int pw = std::min((d.paint ? 116 : 88) * cw, w_ - 120), inner = pw - 2 * dlg_pad();
    if (d.paint) {
        int x, y, h = d.paint(0, 0, inner, false);
        panel(pw, dlg_head() + h + dlg_foot(), d.title, x, y);
        d.paint(x, y, inner, true);
        hint(x, y + h + lh, "A", T("ok"), [this] { press(Btn::A); });
        return;
    }
    if (d.w != inner || d.gen != layout_gen_) {
        d.w = inner;
        d.gen = layout_gen_;
        d.lines.clear();
        markdown(layout_ctx(inner - 2 * cw), d.md, th.text, Line{}, d.lines);
    }
    int sub_h = d.sub.empty() ? 0 : 2 * lh;
    int rows = std::max(1, std::min((int)d.lines.size(), (h_ - 80 - dlg_head() - sub_h - dlg_foot()) / lh));
    int x, y;
    panel(pw, dlg_head() + sub_h + rows * lh + dlg_foot(), d.title, x, y);
    if (sub_h) {
        g_.text(x, y, d.sub, th.muted, kRegular, inner);
        y += sub_h;
    }
    const int view = rows * lh, all = (int)d.lines.size() * lh;
    d.sc.set_max((float)std::max(0, all - view));
    g_.clip(x - cw, y, inner + 2 * cw, view);
    int sc = (int)std::floor(d.sc.pos), first = std::max(0, sc / lh);
    for (int i = first, ly = y + first * lh - sc; i < (int)d.lines.size() && ly < y + view; i++, ly += lh) draw_line(d.lines[(size_t)i], x, ly, inner - 2 * cw);
    g_.unclip();
    if (all > view) {
        int thumb = std::max(24, view * view / all);
        float f = std::clamp(d.sc.pos / (float)(all - view), 0.0f, 1.0f);
        g_.fill(x + inner + cw, y + (int)((float)(view - thumb) * f), 4, thumb, th.border);
    }
    add_hit(x - cw, y, inner + 2 * cw, view, nullptr);
    add_scroll(x - cw, y, inner + 2 * cw, view, Area::Doc, modals_.empty() ? 0 : modals_.size() - 1);
    hint(x, y + view + lh, "A", T("ok"), [this] { press(Btn::A); });
}

// ─── Your messages ───────────────────────────────────────────────────────────

void App::jump_to(const std::string& message_id) {
    for (const auto& m : msg_lines_) {
        if (m.first != message_id) continue;
        chat_sc_.to(std::min((float)m.second * (float)g_.line_h(), (float)max_scroll()));
        after_chat_scroll();
        dirty_ = true;
        return;
    }
}

void App::open_timeline() {
    ListModal l;
    l.title = T("Jump to message");
    l.tag = "timeline";
    if (!sid_.empty())
        eng_.with_session(sid_, [&](const SessionInfo& s) {
            for (auto it = s.messages.rbegin(); it != s.messages.rend(); ++it) {
                std::string text = one_line(it->plain_text());
                if (it->role != "user" || it->synthetic || text.empty()) continue;
                ListItem row;
                row.id = it->id;
                row.label = text;
                row.detail = sent_at(it->created);
                l.items.push_back(row);
            }
        });
    if (l.items.empty()) {
        toast(T("No messages in this chat yet"), th_->muted);
        return;
    }
    l.on_pick = [this](const ListItem& it) { open_message(it.id, it.label); };
    push_list(std::move(l));
}

// OpenCode's "Message Actions", with the message already in view behind it.
void App::open_message(const std::string& id, const std::string& text) {
    jump_to(id);
    ListModal l;
    l.title = T("Message");
    auto item = [&](const char* key, const std::string& label, const std::string& detail) {
        ListItem it;
        it.id = key;
        it.label = label;
        it.detail = detail;
        l.items.push_back(it);
    };
    ListItem note;
    note.note = true;
    note.label = shorten(text, 160);
    l.items.push_back(note);
    item("jump", T("Jump to it"), T("view it in the chat"));
    item("undo", T("Undo back to here"), T("messages and file changes"));
    item("fork", T("Fork from here"), T("a new session, up to it"));
    item("again", T("Copy to the prompt"), "");
    l.on_pick = [this, id](const ListItem& it) {
        if (it.id == "undo") undo_to(id);
        else if (it.id == "fork" || it.id == "again") {
            std::string prompt;
            eng_.with_session(sid_, [&](const SessionInfo& s) {
                for (const auto& m : s.messages)
                    if (m.id == id) prompt = m.plain_text();
            });
            if (it.id == "fork") fork_from(id, prompt);
            else in_.set(prompt);
        }
    };
    push_list(std::move(l));
}

void App::undo_to(const std::string& message_id) {
    if (busy_) {
        toast(T("Stop the agent first (B twice)"), th_->warning);
        return;
    }
    auto there = [&] {
        bool in = false;
        eng_.with_session(sid_, [&](const SessionInfo& s) {
            for (const auto& m : s.messages) in |= m.id == message_id;
        });
        return in;
    };
    std::string err, text;
    bool any = false;
    while (there() && eng_.undo(sid_, &err, &text)) any = true;
    if (any) in_.set(text);
    if (!any || there()) toast(err.empty() ? T("Nothing to undo") : T(err.c_str()), th_->warning);
    else toast(T("Undone back to that message, with its file changes"), th_->success);
}

void App::fork_from(const std::string& message_id, const std::string& prompt) {
    std::string nid = message_id.empty() ? eng_.fork_session(sid_) : eng_.fork_before(sid_, message_id);
    if (nid.empty()) {
        toast(T("This chat couldn't be copied"), th_->error);
        return;
    }
    show_session(nid);
    if (!prompt.empty()) in_.set(prompt);
    toast(T("Forked session"), th_->success);
}

void App::open_fork() {
    if (sid_.empty() || !has_visible_) {
        toast(T("No messages in this chat yet"), th_->muted);
        return;
    }
    ListModal l;
    l.title = T("Fork session");
    l.tag = "fork";
    ListItem whole;
    whole.label = T("Full session");
    l.items.push_back(whole);
    eng_.with_session(sid_, [&](const SessionInfo& s) {
        for (auto it = s.messages.rbegin(); it != s.messages.rend(); ++it) {
            std::string text = one_line(it->plain_text());
            if (it->role != "user" || it->synthetic || text.empty()) continue;
            ListItem row;
            row.id = it->id;
            row.label = text;
            row.detail = sent_at(it->created);
            l.items.push_back(row);
        }
    });
    l.on_pick = [this](const ListItem& it) {
        std::string prompt;
        if (!it.id.empty())
            eng_.with_session(sid_, [&](const SessionInfo& s) {
                for (const auto& m : s.messages)
                    if (m.id == it.id) prompt = m.plain_text();
            });
        fork_from(it.id, prompt);
    };
    push_list(std::move(l));
}

// ─── What there is ───────────────────────────────────────────────────────────

void App::open_skills() {
    ListModal l;
    l.title = T("Skills");
    l.tag = "skills";
    for (const auto& s : eng_.skills()) {
        ListItem it;
        it.id = s.name;
        it.label = s.name;
        it.detail = shorten(one_line(s.description), 90);
        l.items.push_back(it);
    }
    if (l.items.empty()) {
        ListItem n;
        n.note = true;
        n.label = T("None yet");
        l.items.push_back(n);
        n.label = T("Put each in a folder of {0}/skills, with a SKILL.md, as in OpenCode", {eng_.data_dir()});
        l.items.push_back(n);
    }
    // As OpenCode does: named in the prompt, and loaded with it.
    l.on_pick = [this](const ListItem& it) {
        std::string t = in_.text;
        if (!t.empty() && !isspace((unsigned char)t.back())) t += " ";
        in_.set(t + "@" + it.id + " ");
    };
    push_list(std::move(l));
}

void App::open_status() {
    std::string md = "**OpenCodeNX** " + std::string(kVersion) + "\n";
    auto row = [&](const std::string& name, const std::string& value) { md += "- **" + name + "** " + value + "\n"; };
    row(T("Model"), model_ref_.empty() ? std::string("–") : model_ref_);
    row(T("Web UI server"), server_ && server_->running() ? server_->url() : std::string(T("off")));
    auto servers = eng_.mcp().status();
    md += "\n### " + (servers.empty() ? std::string(T("No MCP servers")) : count_text(servers.size(), T("{0} MCP server"), T("{0} MCP servers"))) + "\n";
    for (const auto& st : servers)
        row(st.name, st.status == "connected" ? T("Connected") : st.status == "failed" ? shorten(one_line(st.error), 200) :
                     st.status == "disabled" ? T("Disabled") : st.status);
    Json pl = eng_.plugin_status();
    if (pl["plugins"].size()) md += "\n### " + std::string(T("Plugins")) + "\n";
    for (const auto& p : pl["plugins"].elements())
        row(p["name"].str(), p["status"].str() == "loaded" ? T("Connected") : shorten(one_line(p["error"].str()), 200));
    const Json refs = eng_.reference_list();
    if (refs.size()) md += "\n### " + std::string(T("References")) + "\n";
    for (const auto& r : refs.elements()) {
        const std::string s = r["status"].str();
        row(r["name"].str(), s == "ready" ? r["path"].str() : s == "waiting" ? T("Downloading…") : s == "missing" ? std::string(T("No such folder")) + ": " + r["path"].str() :
                             shorten(one_line(r["error"].str()), 200));
    }
    open_doc(T("Status"), "", md);
}

namespace {

// "1.2M", as OpenCode's /stats writes a number.
std::string compact(int64_t n) {
    static const char* const unit[] = {"", "K", "M", "B", "T"};
    double v = (double)n;
    int u = 0;
    while (u < 4 && v >= 999.95) { v /= 1000; u++; }
    char s[32];
    snprintf(s, sizeof s, u && v < 999.5 && std::fabs(v - std::round(v)) >= 0.05 ? "%.1f%s" : "%.0f%s", v, unit[u]);
    return s;
}

// OpenCode's digits for /stats, five rows of pixels.
const char* const* big_digit(char c) {
    static const char* const d[][5] = {
        {"111", "101", "101", "101", "111"}, {"010", "110", "010", "010", "111"}, {"111", "001", "111", "100", "111"},
        {"111", "001", "111", "001", "111"}, {"101", "101", "111", "001", "001"}, {"111", "100", "111", "001", "111"},
        {"111", "100", "111", "101", "111"}, {"111", "001", "010", "010", "010"}, {"111", "101", "111", "101", "111"},
        {"111", "101", "111", "001", "111"}, {"0", "0", "0", "0", "1"},           {"101", "110", "100", "110", "101"},
        {"10001", "11011", "10101", "10001", "10001"}, {"110", "101", "110", "101", "110"}, {"111", "010", "010", "010", "010"}};
    size_t at = std::string("0123456789.KMBT").find(c);
    return d[at == std::string::npos ? 0 : at];
}

}  // namespace

// OpenCode's /stats: this year's tokens, and a square for each day.
void App::open_stats() {
    struct Shared {
        std::mutex mu;
        bool ready = false;
        SessionStore::Stats s;
    };
    auto sh = std::make_shared<Shared>();
    time_t t = time(nullptr);
    struct tm l;
    localtime_r(&t, &l);
    const int year = l.tm_year + 1900;
    l.tm_mon = l.tm_hour = l.tm_min = l.tm_sec = 0;
    l.tm_mday = 1;
    l.tm_isdst = -1;
    const int64_t from = (int64_t)mktime(&l) * 1000;
    platform::spawn_thread([this, sh, from] {
        SessionStore::Stats s = eng_.stats(from);
        std::lock_guard<std::mutex> lk(sh->mu);
        sh->s = std::move(s);
        sh->ready = true;
        dirty_ = true;
    });
    Modal m;
    m.kind = Kind::Doc;
    m.doc.title = T("Usage statistics") + std::string(" · ") + std::to_string(year);
    m.doc.paint = [this, sh, from](int x, int y, int w, bool draw) {
        const Theme& th = *th_;
        const int lh = g_.line_h(), cw = g_.char_w();
        const int first = SessionStore::local_day(from), today = SessionStore::local_day(now_ms());
        const int monday = first - (first + 3) % 7, all = (today - monday) / 7 + 1;   // day 0 was a Thursday
        const int cell = std::clamp((w - 3 * cw) / 53, 12, lh), weeks = std::min(all, (w - 3 * cw) / cell);
        const int start = monday + (all - weeks) * 7, px = std::max(4, lh / 2);
        const int height = 5 * px + 2 * lh + lh + 7 * cell + lh + 2 * lh;
        if (!draw) return height;
        std::lock_guard<std::mutex> lk(sh->mu);
        if (!sh->ready) {
            std::string s = T("Gathering your stats…");
            g_.text(x + (w - g_.width(s, 0)) / 2, y + height / 2, s, th.muted);
            return height;
        }
        const auto& st = sh->s;
        std::string n = compact(st.tokens);
        int nw = -px;
        for (char c : n) nw += ((int)strlen(big_digit(c)[0]) + 1) * px;
        int cx = x + (w - nw) / 2;
        for (char c : n) {
            const char* const* rows = big_digit(c);
            const int cols = (int)strlen(rows[0]);
            for (int r = 0; r < 5; r++)
                for (int k = 0; k < cols; k++)
                    if (rows[r][k] == '1') g_.fill(cx + k * px, y + r * px, px, px, th.text);
            cx += (cols + 1) * px;
        }
        auto centred = [&](int mid, int at, const std::string& s, uint32_t color, int style) { g_.text(mid - g_.width(s, style) / 2, at, s, color, style); };
        y += 5 * px + lh / 2;
        centred(x + w / 2, y, T("tokens"), th.muted, 0);
        y += lh + lh / 2;
        // The shade of a day: where its answers stand among the other days'.
        std::set<int> levels;
        for (const auto& d : st.days) levels.insert(d.second);
        const char* const months[] = {T("Jan"), T("Feb"), T("Mar"), T("Apr"), T("May"), T("Jun"), T("Jul"), T("Aug"), T("Sep"), T("Oct"), T("Nov"), T("Dec")};
        const int gx = x + (w - 3 * cw - weeks * cell) / 2 + 3 * cw;
        int shown = -1, clear = gx;
        for (int k = 0; k < weeks; k++) {
            // A week's Thursday says which month it is in.
            time_t noon = (time_t)std::clamp(start + k * 7 + 3, first, today) * 86400 + 43200;
            struct tm u;
            gmtime_r(&noon, &u);
            if (u.tm_mon == shown) continue;
            shown = u.tm_mon;
            if (gx + k * cell >= clear) clear = g_.text(gx + k * cell, y, months[u.tm_mon], th.muted) + cw;
        }
        y += lh;
        std::string days = T("MTWTFSS");
        for (int r = 0; r < 7; r++) {
            size_t n1 = 1;
            while (n1 < days.size() && ((unsigned char)days[n1] & 0xC0) == 0x80) n1++;
            std::string letter = days.substr(0, n1);
            days.erase(0, n1);
            // Every other one where the text is taller than a square.
            if (cell >= lh - 6 || r % 2 == 0) g_.text(gx - 3 * cw, y + r * cell + (cell - lh) / 2, letter, th.muted);
            for (int k = 0; k < weeks; k++) {
                const int day = start + k * 7 + r, gap = std::max(2, cell / 6);
                if (day < first || day > today) continue;
                auto it = st.days.find(day);
                uint32_t color = th.element;
                if (it != st.days.end()) {
                    int rank = (int)std::distance(levels.begin(), levels.upper_bound(it->second));
                    static const float shade[] = {0.3f, 0.5f, 0.75f, 1.0f};
                    color = blend(th.panel, th.primary, shade[std::clamp((rank * 4 + (int)levels.size() - 1) / (int)levels.size(), 1, 4) - 1]);
                }
                g_.fill(gx + k * cell, y + r * cell, cell - gap, cell - gap, color);
            }
        }
        y += 7 * cell + lh;
        char spent[32];
        snprintf(spent, sizeof spent, "$%.2f", st.cost);
        const std::pair<std::string, std::string> metrics[] = {{count_text((size_t)st.streak, T("{0} day"), T("{0} days")), T("best streak")},
                                                               {std::to_string(st.active_days), T("active days")},
                                                               {std::to_string(st.sessions), T("sessions")},
                                                               {spent, T("spent")}};
        for (int k = 0; k < 4; k++) {
            int mid = x + w * (2 * k + 1) / 8;
            centred(mid, y, metrics[k].first, th.text, kBold);
            centred(mid, y + lh, metrics[k].second, th.muted, 0);
        }
        return height;
    };
    modals_.push_back(std::move(m));
    dirty_ = true;
}

// ─── A side question ─────────────────────────────────────────────────────────

void App::ask_aside(const std::string& question) {
    if (question.empty()) return;
    if (sid_.empty() || !has_visible_) {
        toast(T("Open a session first"), th_->warning);
        return;
    }
    asides_++;
    dirty_ = true;
    platform::spawn_thread([this, sid = sid_, question] {
        AsideAnswer a;
        a.question = question;
        if (!eng_.aside(sid, question, a.answer, &a.error) && a.error.empty()) a.error = T("The model gave no answer");
        {
            std::lock_guard<std::mutex> lk(aside_mu_);
            aside_done_.push_back(std::move(a));
        }
        asides_--;
        dirty_ = true;
    });
}

void App::run_custom(const CommandInfo& c, const std::string& args) {
    ensure_session();
    follow_ = true;
    auto run = [this, sid = sid_, name = c.name, args] {
        std::string err;
        if (!eng_.run_command(sid, name, args, &err)) toast(err, th_->error);
    };
    // An MCP server's prompt is asked of the server first.
    if (c.source == "mcp") platform::spawn_thread(run);
    else run();
}

// ─── Find in session ─────────────────────────────────────────────────────────

void App::open_find(const std::string& query) {
    if (sid_.empty() || !has_visible_) {
        toast(T("No messages in this chat yet"), th_->muted);
        return;
    }
    if (query.empty() && !physical_kb()) {
        ask_text(T("Find in session"), chat_find_, false, [this](const std::string& t) {
            if (!trim(t).empty()) open_find(trim(t));
        });
        return;
    }
    find_on_ = true;
    chat_find_ = query;
    find_again();
    // From what is on screen, back to the first when nothing is below it.
    size_t top = (size_t)std::max(0.0f, chat_sc_.pos / (float)g_.line_h());
    find_at_ = 0;
    for (const auto& f : found_)
        if (f.line >= top) { find_at_ = f.match; break; }
    find_move(0);
}

void App::close_find() {
    find_on_ = false;
    found_.clear();
    find_n_ = 0;
    dirty_ = true;
}

void App::find_again() {
    found_.clear();
    find_n_ = 0;
    const std::string want = to_lower(trim(chat_find_));
    size_t base = 0;   // the block's first line
    for (const auto& b : blocks_) {
        const size_t n = b->size();
        if (!want.empty()) {
            // The block's lines in one text: a match can go over a line's end.
            std::string all;
            std::vector<size_t> at;
            for (const auto& l : *b) {
                if (!all.empty() && all.back() != ' ') all += ' ';
                at.push_back(all.size());
                all += text_of(l);
            }
            all = to_lower(all);
            size_t li = 0;
            for (size_t p = all.find(want); p != std::string::npos; p = all.find(want, p + want.size())) {
                const size_t end = p + want.size();
                while (li + 1 < n && at[li + 1] <= p) li++;
                for (size_t k = li; k < n && at[k] < end; k++) {
                    size_t from = std::max(p, at[k]), to = std::min(end, k + 1 < n ? at[k + 1] : all.size());
                    if (to > from) found_.push_back({base + k, from - at[k], to - at[k], find_n_});
                }
                find_n_++;
            }
        }
        base += n;
    }
    find_at_ = find_n_ ? std::min(find_at_, find_n_ - 1) : 0;
}

void App::find_move(int delta) {
    dirty_ = true;
    if (!find_n_) return;
    find_at_ = ((find_at_ + delta) % find_n_ + find_n_) % find_n_;
    for (const auto& f : found_) {
        if (f.match != find_at_) continue;
        // In view already: the chat stays where it is.
        float y = (float)(f.line + 1) * (float)g_.line_h();
        if (y < chat_sc_.pos + (float)g_.line_h() || y > chat_sc_.pos + (float)(chat_h_ - 2 * g_.line_h()))
            chat_sc_.to(std::clamp(y - (float)chat_h_ / 3, 0.0f, (float)max_scroll()));
        follow_ = false;
        return;
    }
}

bool App::find_press(Btn b) {
    switch (b) {
        case Btn::Down:
        case Btn::Right: find_move(1); return true;
        case Btn::Up:
        case Btn::Left: find_move(-1); return true;
        case Btn::B: close_find(); return true;
        case Btn::A:
            ask_text(T("Find in session"), chat_find_, false, [this](const std::string& t) {
                if (trim(t).empty()) close_find();
                else open_find(trim(t));
            });
            return true;
        default: return false;
    }
}

// In the prompt's place and shape: what is looked for, and where it stands.
void App::draw_find(int bx, int by, int bw, int bh) {
    const Theme& th = *th_;
    int lh = g_.line_h(), cw = g_.char_w();
    g_.fill(bx + cw, by, bw - cw, bh, th.element);
    g_.fill(bx + cw - bar_w(), by, bar_w(), bh, th.border);
    int tx = bx + 3 * cw, ty = by + prompt_pad();
    int x = tx;
    if (chat_find_.empty()) g_.text(tx, ty + 1, T("Find in session…"), th.muted, kRegular, bw - 5 * cw);
    else x = g_.text(tx, ty + 1, chat_find_, th.text, kRegular, bw - 5 * cw);
    if (physical_kb() && blink_on(frame_ms_)) g_.fill(x, ty + 3, 2, lh - 6, th.primary);
    int iy = by + bh - lh - lh / 2;
    x = g_.text(tx, iy, T("Find"), th.text);
    if (!chat_find_.empty())
        g_.text(x, iy, " · " + (find_n_ ? T("{0} of {1}", {std::to_string(find_at_ + 1), std::to_string(find_n_)}) : std::string(T("No matches"))), th.muted);
    add_hit(bx, by, bw, bh, [this] { find_press(Btn::A); });
}

void App::draw_found(size_t line, int x, int y) {
    auto it = std::lower_bound(found_.begin(), found_.end(), line, [](const Found& f, size_t l) { return f.line < l; });
    if (it == found_.end() || it->line != line) return;
    const Theme& th = *th_;
    const Line& l = *lines_[line];
    for (; it != found_.end() && it->line == line; ++it) {
        const bool here = it->match == find_at_;
        const uint32_t bg = here ? th.warning : blend(th.bg, th.warning, 0.35f);
        int cx = x + l.indent;
        size_t at = 0;
        for (const Run& r : l.runs) {
            size_t a = std::max(it->from, at), b = std::min(it->to, at + r.text.size());
            if (a < b) {
                int x0 = cx + g_.width(r.text.substr(0, a - at), r.style);
                std::string part = r.text.substr(a - at, b - a);
                g_.fill(x0, y + 1, g_.width(part, r.style), g_.line_h() - 2, bg);
                g_.text(x0, y + 1, part, here ? th.bg : th.text, r.style);
            }
            cx += g_.width(r.text, r.style);
            at += r.text.size();
        }
    }
}

}  // namespace oc::ui
