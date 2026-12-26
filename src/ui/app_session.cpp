// app_session.cpp — OpenCode's session commands on the console: jump to one
// of your messages (/timeline), fork from one (/fork), look for a text in
// the chat (/find) and ask a side question (/btw).
#include <algorithm>
#include <cmath>
#include <ctime>

#include "app.hpp"
#include "app_util.hpp"
#include "core/i18n.hpp"
#include "core/util.hpp"
#include "platform/platform.hpp"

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
    int pw = std::min(88 * cw, w_ - 120), inner = pw - 2 * dlg_pad();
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
