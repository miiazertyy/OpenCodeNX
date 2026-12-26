// app.cpp — see app.hpp.
#include "app.hpp"
#include "app_util.hpp"
#include "qrcodegen.hpp"

#include <algorithm>
#include <cmath>
#include <ctime>
#include <set>

#include "core/lang.hpp"
#include "core/http.hpp"
#include "core/nxsh.hpp"
#include "core/util.hpp"
#include "core/claude_oauth.hpp"
#include "core/console_ctl.hpp"
#include "core/miniapp.hpp"
#include "core/image.hpp"
#include "core/nro.hpp"
#include "platform/platform.hpp"
#include "server/server.hpp"
#include "server/ftp_server.hpp"
#include "core/mtp.hpp"
#include "core/updater.hpp"
#include "core/permission.hpp"
#include "core/report.hpp"
#include "core/runner.hpp"
#include "core/vfs.hpp"

namespace oc::ui {

namespace {

// The OpenCode wordmark and logo mark are pixel art on a square grid (from
// the official brand SVGs): g = "open" grey, w = "code" white, s = the inner
// shadow. "nx" is drawn in the same style in the theme's accent colour.
const char* kWordmark[7] = {
    ".................................w...........",
    "gggg.gggg.gggg.ggg..wwww.wwww.wwww.wwww.nnn..x..x",
    "g..g.g..g.g..g.g..g.w....w..w.w..w.w..w.n..n.x..x",
    "gssg.gssg.gggg.gssg.wsss.wssw.wssw.wwww.nssn..xx.",
    "gssg.gssg.gsss.gssg.wsss.wssw.wssw.wsss.nssn.x..x",
    "gggg.gggg.gggg.gssg.wwww.wwww.wwww.wwww.nssn.x..x",
    ".....g...........................................",
};
const char* kMark[5] = {"wwww", "w..w", "wssw", "wssw", "wwww"};

}  // namespace

// ─── Lifecycle ───────────────────────────────────────────────────────────────

App::App(Engine& engine, Server* server, Gfx& gfx, int width, int height)
    : eng_(engine), server_(server), g_(gfx), w_(width), h_(height) {
    th_ = &theme_by_name(eng_.config().theme);
    lang::apply(eng_.config().menu_language);
    console::share_language(eng_);
    agent_ = eng_.config().default_agent;
    sub_ = eng_.subscribe([this](const Event& e) {
        dirty_ = true;
        if (e.type == "session.status") {
            std::lock_guard<std::mutex> lk(toast_mu_);
            if (e.properties["status"].str() == "retry")
                retry_msg_ = "retry " + std::to_string(e.properties["attempt"].integer()) + ": " +
                             shorten(e.properties["message"].str(), 80);
            else
                retry_msg_.clear();
        } else if (e.type == "session.error") {
            toast(shorten(e.properties["error"].str(), 160), th_->error);
        } else if (e.type == "variant.updated") {
            variants_gen_++;   // picked here or in the WebUI
        } else if (e.type == "runner.updated") {
            runners_gen_++;   // a PC connected or left: Phone & PC shows it
        } else if (e.type == "mcp.updated" || e.type == "plugin.updated") {
            mcp_gen_++;
        } else if (e.type == "tui.toast.show") {   // a plugin's toast, as OpenCode's TUI shows it
            const Json& p = e.properties;
            std::string v = p["variant"].str("info"), title = p["title"].str();
            toast(shorten((title.empty() ? "" : title + ": ") + p["message"].str(), 160),
                  v == "error" ? th_->error : v == "warning" ? th_->warning : v == "success" ? th_->success : th_->muted);
        } else if (e.type == "task.updated") {
            tasks_gen_++;
            const Json& t = e.properties["task"];
            std::string st = t["status"].str();
            if (st != "running") {
                // Ended: a toast and a buzz, wherever the user is.
                std::string what = st == "completed" ? T("Finished") : st == "failed" ? T("Failed") : T("Stopped");
                toast(T("{0}: {1} (X: Tasks)", {what, shorten(t["description"].str(), 60)}),
                      st == "completed" ? th_->success : st == "failed" ? th_->error : th_->muted);
                if (st != "cancelled") buzz_ = true;
            }
        }
    });
    // File transfer that was on last time comes back on.
    // Screenshots (OC_CLOCK set) show the same example and tip every time.
    example_ = getenv("OC_CLOCK") ? 0 : (size_t)(now_ms() / 1000);
    // The session list's first read, done now: Y then opens at once.
    refresh_sessions();
    if (eng_.config().ftp_enabled) start_ftp();
    if (eng_.config().mtp_enabled && mtp::supported()) {
        std::string err;
        if (!mtp::start(&err)) toast("MTP: " + err, th_->error);
    }
}

App::~App() { eng_.unsubscribe(sub_); }

void App::toast(const std::string& msg, uint32_t color) {
    std::lock_guard<std::mutex> lk(toast_mu_);
    Toast t;
    t.msg = msg;
    t.color = color ? color : th_->primary;
    t.until = now_ms() + 3500;
    toasts_.push_back(t);
    while (toasts_.size() > 4) toasts_.pop_front();
    dirty_ = true;
}

void App::save_state() {
    std::string err;
    if (!eng_.config().save_state(&err)) toast(T("Could not save settings: {0}", {err}), th_->error);
    console::sync_web(eng_);   // the sysmodule signs in browsers as the Web UI does
}

// ─── Update ──────────────────────────────────────────────────────────────────

void App::update() {
    frame_ms_ = now_ms();
    // A newer model catalog arrived: it is swapped in between turns.
    if (eng_.apply_catalog()) {
        layout_gen_++;
        dirty_ = true;
    }
    // The Web UI's port was taken: it runs on the next free one.
    if (server_ && server_->running()) {
        int moved = server_->port() != server_->wanted_port() ? server_->port() : 0;
        if (moved && moved != port_told_)
            toast(T("Port {0} was taken: the Web UI is on port {1}", {std::to_string(server_->wanted_port()), std::to_string(moved)}), th_->warning);
        port_told_ = moved;
    }
    // The WebUI changed the menus' language.
    if (lang::changes.load() != lang_seen_) {
        apply_language();
        layout_gen_++;
        dirty_ = true;
    }
    if (int g = runners_gen_.load(); g != runners_seen_) {
        runners_seen_ = g;
        if (!modals_.empty() && modals_.back().kind == Kind::List && modals_.back().list.tag == "phone") open_phone();
    }
    {
        std::vector<std::string> read;
        {
            std::lock_guard<std::mutex> lk(chats_read_mu_);
            read.swap(chats_read_);
        }
        for (const auto& id : read)
            if (id == opening_) open_session(id);
    }
    if (int g = sessions_gen_.load(); g != sessions_seen_) {
        sessions_seen_ = g;
        if (!modals_.empty() && modals_.back().kind == Kind::List && modals_.back().list.tag == "sessions") open_sessions(false);
    }
    if (int g = mcp_gen_.load(); g != mcp_seen_) {
        mcp_seen_ = g;
        if (!modals_.empty() && modals_.back().kind == Kind::List && modals_.back().list.tag == "mcp") open_mcp();
    }
    {
        int g = tasks_gen_.load();
        bool shown = !modals_.empty() && modals_.back().kind == Kind::List && modals_.back().list.tag == "tasks";
        if (g != tasks_seen_ || (shown && running_tasks_ > 0 && frame_ms_ - tasks_drawn_ >= 1000)) {
            tasks_seen_ = g;
            running_tasks_ = eng_.running_tasks();
            if (shown) open_tasks();
            dirty_ = true;
        }
    }
    if (buzz_.exchange(false)) platform::haptic_notify();
    if (server_ && frame_ms_ - asks_checked_ >= 500) {
        asks_checked_ = frame_ms_;
        show_ask();
    }
    if (frame_ms_ - work_checked_ >= 250) {
        // Awake, and running behind the HOME menu, while anything works.
        // With the Web UI server up, the app keeps running behind the HOME
        // menu too: suspended, it would keep its port and answer nothing, so
        // the browser's connections are reset and the overlay's time out.
        work_checked_ = frame_ms_;
        // Background tasks count too: a sub-agent or a shell job left
        // running keeps the console awake as the turn did.
        bool w = eng_.working() || eng_.running_tasks() > 0;
        bool serving = server_ && server_->running();
        if (w != working_ || serving != serving_) {
            if (w != working_) platform::set_busy(w);
            working_ = w;
            serving_ = serving;
            platform::set_background_work(w || serving);
        }
    }
    {
        // Flings and overscrolls.
        float dt = tick_ms_ ? (float)(frame_ms_ - tick_ms_) / 1000.0f : 0.0f;
        tick_ms_ = frame_ms_;
        bool was = chat_sc_.moving();
        bool any = chat_sc_.step(dt);
        if (was) after_chat_scroll();
        any |= perm_sc_.step(dt);
        if (!modals_.empty() && modals_.back().kind == Kind::List) any |= modals_.back().list.sc.step(dt);
        if (!modals_.empty() && modals_.back().kind == Kind::Doc) any |= modals_.back().doc.sc.step(dt);
        if (!modals_.empty() && modals_.back().kind == Kind::Code && !tabs_.empty())
            any |= tabs_[std::min(tab_, tabs_.size() - 1)].sc.step(dt);
        if (any || was) dirty_ = true;
    }
    // A side question's answer: shown once nothing else is open.
    if (modals_.empty() && !osk_on()) {
        AsideAnswer a;
        {
            std::lock_guard<std::mutex> lk(aside_mu_);
            if (!aside_done_.empty()) {
                a = std::move(aside_done_.front());
                aside_done_.erase(aside_done_.begin());
            }
        }
        if (!a.answer.empty()) open_doc("/btw", a.question, a.answer);
        else if (!a.error.empty()) toast("/btw: " + a.error, th_->error);
    }
    if (!modals_.empty() && modals_.back().kind == Kind::List && modals_.back().list.tick) {
        auto fn = modals_.back().list.tick;   // may close the modal; what it changes marks the frame
        size_t n = modals_.size();
        fn();
        if (modals_.size() != n) dirty_ = true;
    }
    {
        int us = (int)updater::state();
        if (us != update_seen_) {
            if (us == (int)updater::State::UpdateAvailable && update_seen_ == (int)updater::State::Checking)
                toast(T("OpenCodeNX {0} is out: + › Updates", {updater::latest().version}), th_->primary);
            update_seen_ = us;
            dirty_ = true;
        }
    }
    if (time_t now = time(nullptr); now != clock_now_) {
        clock_now_ = now;
        struct tm lt;
        localtime_r(&now, &lt);
        char b[16];
        strftime(b, sizeof b, "%H:%M", &lt);
        clock_ = b;
        strftime(b, sizeof b, "%H:%M:%S", &lt);
        clock_secs_ = b;
        clock_h_ = lt.tm_hour, clock_m_ = lt.tm_min, clock_s_ = lt.tm_sec;
        long up = (long)std::max<time_t>(0, now - opened_);
        snprintf(b, sizeof b, "%ld:%02ld:%02ld", up / 3600, up / 60 % 60, up % 60);
        open_for_ = b;
        // A fixed time, for screenshots compared with each other.
        if (const char* fixed = getenv("OC_CLOCK")) {
            clock_ = fixed;
            clock_secs_ = clock_ + ":00";
            open_for_ = "0:00:00";
            clock_h_ = atoi(fixed), clock_m_ = strchr(fixed, ':') ? atoi(strchr(fixed, ':') + 1) : 0, clock_s_ = 0;
        }
    }
    if (frame_ms_ - last_info_ > 5000 || last_info_ == 0) {
        battery_ = platform::battery_percent(&charging_);
        last_info_ = frame_ms_;
    }

    // The engine's requests become dialogs, but only for the session on
    // screen (and its subagents). Another session's wait shows as a badge in
    // the session list, a count in the status bar and one toast.
    std::string here = sid_.empty() ? std::string() : eng_.root_session(sid_);
    std::set<std::string> pending_ids;
    waiting_.clear();
    auto belongs_here = [&](const std::string& request_id, const std::string& session_id) {
        pending_ids.insert(request_id);
        std::string root = eng_.root_session(session_id);
        if (!here.empty() && root == here) return true;
        waiting_.insert(root);
        if (notified_.insert(request_id).second) {
            buzz_ = true;
            std::string title;
            eng_.with_session(root, [&](const SessionInfo& si) { title = si.title; });
            toast(T("“{0}” is waiting for you (Y: sessions)", {shorten(title.empty() ? T("Untitled") : title, 40)}), th_->warning);
        }
        return false;
    };
    std::vector<PermissionRequest> perms;
    for (auto& p : eng_.pending_permissions())
        if (belongs_here(p.id, p.session_id)) perms.push_back(p);
    bool still = false;
    for (auto& p : perms)
        if (p.id == perm_id_) still = true;
    if (!still) {
        close_reply(perm_id_);
        perm_id_.clear();
        if (!perms.empty()) {
            perm_ = perms.front();
            perm_id_ = perm_.id;
            perm_sc_ = Scroller{};
            perm_lines_id_.clear();
        }
    }
    std::vector<QuestionRequest> qs;
    for (auto& q : eng_.pending_questions())
        if (belongs_here(q.id, q.session_id)) qs.push_back(q);
    for (auto it = notified_.begin(); it != notified_.end();)
        it = pending_ids.count(*it) ? std::next(it) : notified_.erase(it);
    still = false;
    for (auto& q : qs)
        if (q.id == question_id_) still = true;
    if (!still) {
        close_reply(question_id_);
        question_id_.clear();
        if (!qs.empty()) {
            question_ = qs.front();
            question_id_ = question_.id;
            q_index_ = 0;
            q_sel_ = 0;
            q_selected_.clear();
            q_answers_ = Json::array();
        }
    }

    if (osk_on()) osk_.tick(target(), frame_ms_);

    busy_ = !sid_.empty() && eng_.busy(sid_);
    bool relayout = false;
    if (busy_ != was_busy_) {
        if (busy_) busy_since_ = frame_ms_;
        else {
            std::lock_guard<std::mutex> lk(toast_mu_);
            retry_msg_.clear();
        }
        if (!busy_) check_files_now_ = true;   // the agent may have edited open files
        was_busy_ = busy_;
        relayout = true;   // the last message's footer shows once the turn is over
    }
    // Words from the chat, for the keyboard's suggestions (between turns).
    if (osk_allowed_ && !busy_ && !sid_.empty() && (sid_ != words_sid_ || relayout)) {
        if (sid_ != words_sid_) {
            words_sid_ = sid_;
            words_msgs_ = 0;
        }
        eng_.with_session(sid_, [&](const SessionInfo& s) {
            size_t from = std::max(words_msgs_, s.messages.size() > 30 ? s.messages.size() - 30 : (size_t)0);
            for (size_t i = from; i < s.messages.size(); i++)
                for (const auto& p : s.messages[i].parts)
                    if (p.type == "text" && !p.synthetic) words_.add_text(p.text.substr(0, 20000));
            words_msgs_ = s.messages.size();
        });
    }

    check_open_files();

    uint64_t v = sid_.empty() ? 0 : eng_.session_version(sid_);
    if (relayout || v != seen_version_ || layout_gen_ != seen_gen_ || chat_w() != layout_width_) {
        seen_version_ = v;
        seen_gen_ = layout_gen_;
        layout_width_ = chat_w();
        rebuild_layout();
        dirty_ = true;
    }
    refresh_side(relayout && !busy_);

    std::lock_guard<std::mutex> lk(toast_mu_);
    while (!toasts_.empty() && toasts_.front().until < frame_ms_) toasts_.pop_front();
    if (toasts_.size() != toasts_seen_) {
        toasts_seen_ = toasts_.size();
        dirty_ = true;
    }
}

// What drawing reads from the clock. When it is the same as at the last
// frame and nothing else changed, the frame would come out the same.
uint64_t App::visual_key() const {
    uint64_t k = 1469598103934665603ull;
    auto mix = [&](uint64_t v) { k = (k ^ v) * 1099511628211ull; };
    mix(busy_ || opening() || asides_ > 0 ? (uint64_t)(frame_ms_ / 90) + 1 : 0);              // the spinner and the turn's time
    mix(typing() ? (uint64_t)((frame_ms_ / 500) % 2) + 1 : 0);    // the caret blinks
    mix(std::hash<std::string>{}(clock_));
    mix(eng_.config().clock == "digital" ? 0 : (uint64_t)clock_now_);   // seconds: the analog hand, the time open
    mix((uint64_t)(battery_ + 1) * 2 + (charging_ ? 1 : 0));
    mix(eng_.config().perf_overlay ? (uint64_t)perf_.window + 1 : 0);
    mix(osk_.shown() ? osk_.state_key() : 0);
    return k;
}

bool App::frame_due() const {
    return dirty_ || animating() || visual_key() != drawn_key_ || frame_ms_ - drawn_ms_ >= 1000;
}

void App::perf_sample(int64_t work_us, bool drew) {
    int64_t now = now_us();
    if (!perf_.start_us) perf_.start_us = now;
    perf_.work_us += work_us;
    if (drew) {
        perf_.frames++;
        perf_.frame_us += work_us;
        perf_.worst_us = std::max(perf_.worst_us, work_us);
    }
    int64_t span = now - perf_.start_us;
    if (span < 1000000) return;
    perf_.fps = (int)std::lround(perf_.frames * 1e6 / (double)span);
    perf_.cpu = (float)(100.0 * (double)perf_.work_us / (double)span);
    perf_.frame_ms = perf_.frames ? (float)(perf_.frame_us / perf_.frames) / 1000.0f : 0.0f;
    perf_.worst_ms = (float)perf_.worst_us / 1000.0f;
    platform::memory_info(&perf_.mem_used, &perf_.mem_total);
    perf_.start_us = now;
    perf_.work_us = perf_.frame_us = perf_.worst_us = 0;
    perf_.frames = 0;
    perf_.window++;
}

void App::draw_perf() {
    const Theme& th = *th_;
    int lh = g_.line_h();
    char a[96], b[96], c[96], d[96];
    snprintf(a, sizeof a, "%d fps  %.1f ms  worst %.1f", perf_.fps, perf_.frame_ms, perf_.worst_ms);
    snprintf(b, sizeof b, "cpu %.0f%%  %d draws", perf_.cpu, perf_.calls);
    snprintf(c, sizeof c, "mem %.0f / %.0f MB", perf_.mem_used / 1048576.0, perf_.mem_total / 1048576.0);
    http::Stats ns = http::stats();
    snprintf(d, sizeof d, "net %llu req  %llu new conn", (unsigned long long)ns.requests, (unsigned long long)ns.connects);
    int tw = std::max({g_.width(a), g_.width(b), g_.width(c), g_.width(d)});
    int x = w_ - tw - 36, y = lh + 16 + 10;
    g_.fill(x, y, tw + 24, lh * 4 + 16, th.panel, 235);
    g_.fill(x, y, 3, lh * 4 + 16, th.accent);
    g_.text(x + 14, y + 8, a, th.text);
    g_.text(x + 14, y + 8 + lh, b, th.muted);
    g_.text(x + 14, y + 8 + 2 * lh, c, th.muted);
    g_.text(x + 14, y + 8 + 3 * lh, d, th.muted);
}

// ─── Layout ──────────────────────────────────────────────────────────────────

LayoutCtx App::layout_ctx(int width) {
    LayoutCtx c;
    c.theme = th_;
    c.measure = [this](const std::string& s, uint8_t st) { return g_.width(s, st); };
    c.width = width;
    return c;
}

uint32_t App::agent_color(const std::string& name) const {
    const Theme& th = *th_;
    const AgentInfo* a = eng_.agents().get(name);
    if (a && !a->color.empty()) {
        const std::string& c = a->color;
        if (c[0] == '#' && c.size() == 7) return (uint32_t)strtoul(c.c_str() + 1, nullptr, 16);
        if (c == "primary") return th.primary;
        if (c == "secondary") return th.secondary;
        if (c == "accent") return th.accent;
        if (c == "success") return th.success;
        if (c == "warning") return th.warning;
        if (c == "error") return th.error;
        if (c == "info") return th.info;
    }
    // OpenCode's TUI order: Build blue, Plan orange, then purple, green,
    // yellow, red.
    const uint32_t palette[] = {th.secondary, 0xf5a742, th.accent, th.success, th.warning, th.error};
    auto prim = eng_.agents().primaries();
    for (size_t i = 0; i < prim.size(); i++)
        if (prim[i]->name == name) return palette[i % 6];
    return th.accent;   // subagents
}

std::string App::model_label(const std::string& ref) const {
    const ProviderInfo* p = nullptr;
    ModelInfo m;
    if (ref.empty()) return T("no model");
    if (!eng_.config().resolve_model(ref, p, m)) return ref;
    return m.name.empty() ? m.id : m.name;
}

void App::refresh_status(const SessionInfo& s) {
    agent_ = s.agent;
    title_ = s.title;
    if (s.parent_id.empty()) note_tab(s.id, s.title);
    cwd_ = s.cwd.empty() ? "/" : s.cwd;
    {
        std::set<std::string> paths;
        for (const auto& c : s.changes) paths.insert(c.path);
        changed_files_ = (int)paths.size();
    }
    cost_ = s.cost;
    todos_ = s.todos;
    child_ = !s.parent_id.empty();
    model_ref_ = s.model.empty() ? eng_.config().effective_model() : s.model;
    ctx_tokens_ = 0;
    for (auto it = s.messages.rbegin(); it != s.messages.rend(); ++it)
        if (it->role == "user" && !it->synthetic) { turn_start_ = it->created; break; }
    for (auto it = s.messages.rbegin(); it != s.messages.rend(); ++it) {
        if (it->role == "assistant" && it->tokens.input + it->tokens.output > 0) {
            ctx_tokens_ = it->tokens.input + it->tokens.output;
            break;
        }
    }
    const ProviderInfo* p = nullptr;
    ModelInfo m;
    ctx_limit_ = eng_.config().resolve_model(model_ref_, p, m) ? m.context : 0;
}

App::Lines App::add_block(const std::string& key, const std::function<void(std::vector<Line>&)>& build, bool push) {
    Lines lines;
    auto it = key.empty() ? cache_.end() : cache_.find(key);
    if (it != cache_.end()) lines = it->second;
    else {
        auto v = std::make_shared<std::vector<Line>>();
        build(*v);
        lines = v;
    }
    if (!key.empty()) {
        if (it == cache_.end()) cache_[key] = lines;
        block_keys_.push_back(key);
    }
    if (push) push_lines(key, lines);
    return lines;
}

void App::push_lines(const std::string& key, const Lines& lines) {
    if (!lines || lines->empty()) return;
    blocks_.push_back(lines);
    has_visible_ = true;
}

static const std::shared_ptr<const std::vector<Line>>& spacer_lines() {
    static const std::shared_ptr<const std::vector<Line>> spacer = std::make_shared<std::vector<Line>>(1);
    return spacer;
}

void App::add_spacer() {
    if (blocks_.empty() || blocks_.back() == spacer_lines()) return;
    blocks_.push_back(spacer_lines());
}

// Everything layout_message reads from a message and its surroundings.
uint64_t App::message_sig(const SessionInfo& s, size_t index) const {
    const MessageInfo& m = s.messages[index];
    uint64_t h = 1469598103934665603ull;
    auto mix = [&h](uint64_t v) { h = (h ^ v) * 1099511628211ull; };
    auto mix_str = [&mix](const std::string& v) {
        mix(v.size());
        for (unsigned char c : v) mix(c);
    };
    mix_str(m.role);
    mix_str(m.agent);
    mix_str(m.model);
    mix_str(m.finish);
    mix(m.error.size());
    mix((uint64_t)m.completed);
    mix((m.summary ? 1 : 0) | (m.synthetic ? 2 : 0));
    mix(m.parts.size());
    for (const auto& p : m.parts) {
        mix(p.version);
        mix(p.text.size());
        mix(p.synthetic ? 1 : 0);
        mix(p.type.empty() ? 0 : (unsigned char)p.type[0]);
    }
    bool last = index + 1 == s.messages.size();
    bool end_of_turn = last || s.messages[index + 1].role == "user";
    mix((last ? 1 : 0) | (end_of_turn ? 2 : 0) | (last && busy_ ? 4 : 0));
    return h;
}

void App::rebuild_layout() {
    int width = chat_w();   // before has_visible_ is worked out again: the side panel goes by it
    blocks_.clear();
    last_compact_ = false;
    has_visible_ = false;
    if (layout_gen_ != cache_gen_ || width != cache_width_) {
        cache_.clear();
        msg_cache_.clear();
        line_files_.clear();
        cache_gen_ = layout_gen_;
        cache_width_ = width;
    }
    uint64_t stamp = ++layout_stamp_;
    LayoutCtx ctx = layout_ctx(width);
    msg_blocks_.clear();
    if (!sid_.empty()) {
        bool ok = eng_.with_session(sid_, [&](const SessionInfo& s) {
            refresh_status(s);
            for (size_t i = 0; i < s.messages.size(); i++) {
                const MessageInfo& m = s.messages[i];
                msg_blocks_.emplace_back(m.id, blocks_.size());
                // What add_spacer() and the compact tool rows look at.
                int in_state = (blocks_.empty() ? 1 : 0) |
                               (!blocks_.empty() && blocks_.back() == spacer_lines() ? 2 : 0) | (last_compact_ ? 4 : 0);
                uint64_t sig = message_sig(s, i);
                MsgBlocks& mc = msg_cache_[m.id];
                mc.stamp = stamp;
                if (mc.sig == sig && mc.in_state == in_state) {
                    blocks_.insert(blocks_.end(), mc.blocks.begin(), mc.blocks.end());
                    last_compact_ = mc.out_compact;
                    has_visible_ = has_visible_ || mc.visible;
                    continue;
                }
                size_t b0 = blocks_.size();
                bool vis0 = has_visible_;
                has_visible_ = false;
                block_keys_.clear();
                layout_message(s, i, ctx);
                // Drop the keys this message no longer uses (a streaming
                // text's last piece changes key with every word).
                for (const auto& k : mc.keys)
                    if (std::find(block_keys_.begin(), block_keys_.end(), k) == block_keys_.end()) cache_.erase(k);
                mc.keys.swap(block_keys_);
                mc.blocks.assign(blocks_.begin() + (long)b0, blocks_.end());
                mc.sig = sig;
                mc.in_state = in_state;
                mc.out_compact = last_compact_;
                mc.visible = has_visible_;
                has_visible_ = has_visible_ || vis0;
            }
        });
        if (!ok) sid_.clear();
    }
    // Messages that are gone (undo, another session).
    for (auto it = msg_cache_.begin(); it != msg_cache_.end();) {
        if (it->second.stamp == stamp) { ++it; continue; }
        for (const auto& k : it->second.keys) cache_.erase(k);
        it = msg_cache_.erase(it);
    }
    if (sid_.empty()) {
        model_ref_ = eng_.config().effective_model();
        title_.clear();
        cwd_ = eng_.project_dir();
        cost_ = 0;
        ctx_tokens_ = 0;
        todos_.clear();
    }
    lines_.clear();
    msg_lines_.clear();
    size_t mb = 0;
    for (size_t i = 0; i <= blocks_.size(); i++) {
        for (; mb < msg_blocks_.size() && msg_blocks_[mb].second == i; mb++) msg_lines_.emplace_back(msg_blocks_[mb].first, lines_.size());
        if (i < blocks_.size())
            for (const auto& l : *blocks_[i]) lines_.push_back(&l);
    }
    if (find_on_) find_again();
    content_h_ = (int)lines_.size() * g_.line_h() + g_.line_h();   // and the blank row above them
    chat_sc_.set_max((float)max_scroll());
    if (follow_ && !chat_sc_.held) chat_sc_.to(chat_sc_.max);
}

int App::max_scroll() const { return std::max(0, content_h_ - chat_h_); }

void App::layout_message(const SessionInfo& s, size_t index, const LayoutCtx& ctx) {
    const MessageInfo& m = s.messages[index];
    const Theme& th = *th_;
    const Config& cfg = eng_.config();
    int ch = g_.char_w();
    std::string gen = "@" + std::to_string(layout_gen_);

    if (m.role == "user") {
        if (m.synthetic) return;
        uint64_t vsum = 0;
        bool any = false;
        for (const auto& p : m.parts) {
            vsum += p.version;
            if (!p.synthetic && (p.type == "text" || p.type == "file")) any = true;
        }
        if (!any) return;
        add_spacer();
        add_block(m.id + ":u" + std::to_string(vsum) + gen, [&](std::vector<Line>& out) {
            Line proto;
            proto.has_bg = true;
            proto.bg = th.panel;
            proto.has_bar = true;
            proto.bar = agent_color(m.agent);
            proto.indent = ch * 2;
            out.push_back(proto);
            for (const auto& p : m.parts) {
                if (p.synthetic) continue;
                if (p.type == "text") plain(ctx, p.text, th.text, proto, out);
                else if (p.type == "file") {
                    Line l = proto;
                    l.runs = {run("▪ ", th.accent), run(p.path.empty() ? std::string(T("attachment")) : p.path, th.text),
                              run(p.mime.empty() ? "" : "  " + p.mime, th.muted)};
                    out.push_back(l);
                    if (starts_with(p.mime, "image/")) pic_rows(chat_pic("", p.data), proto, out);
                }
            }
            out.push_back(proto);
        });
        last_compact_ = false;
        return;
    }

    if (m.summary) {
        add_spacer();
        add_block(m.id + ":sum" + gen, [&](std::vector<Line>& out) {
            Line l;
            l.runs = {run("── ", th.border), run(T("Session compacted"), th.muted, kItalic), run(" ──", th.border)};
            out.push_back(l);
            if (cfg.show_details) {
                Line proto;
                proto.indent = ch * 2;
                markdown(ctx, m.plain_text(), th.muted, proto, out);
            }
        });
        last_compact_ = false;
        return;
    }

    Line proto;
    proto.indent = ch * 2;
    // Hidden thinking shows as "+ 2 thoughts", as in OpenCode's TUI; a tap
    // on the line shows it all.
    int hidden = 0;
    auto flush_thoughts = [&] {
        if (hidden == 0) return;
        int k = hidden;
        hidden = 0;
        add_spacer();
        add_block("", [&](std::vector<Line>& out) {
            Line l = proto;
            l.act = 1;
            l.runs = {run("+ " + count_text(k, T("{0} thought"), T("{0} thoughts")), th.muted)};
            out.push_back(l);
        });
        last_compact_ = false;
    };
    for (size_t pi = 0; pi < m.parts.size(); pi++) {
        const Part& p = m.parts[pi];
        if (p.synthetic) continue;
        std::string key = p.id + "#" + std::to_string(p.version) + gen;
        if (p.type != "reasoning" && (p.type != "text" || !trim(p.text).empty())) flush_thoughts();
        if (p.type == "text") {
            if (trim(p.text).empty()) continue;
            add_spacer();
            markdown_chunks(p, key, gen, th.text, proto, ctx, nullptr);
            last_compact_ = false;
        } else if (p.type == "reasoning") {
            if (trim(p.text).empty()) continue;
            bool streaming = m.completed == 0 && pi + 1 == m.parts.size();
            if (!cfg.show_thinking) {
                if (!streaming) {
                    hidden++;
                    continue;
                }
                flush_thoughts();
                add_spacer();
                add_block("", [&](std::vector<Line>& out) {
                    Line l = proto;
                    l.runs = {run(T("Thinking…"), th.muted, kItalic)};
                    out.push_back(l);
                });
                last_compact_ = false;
                continue;
            }
            add_spacer();
            Line rp = proto;
            rp.has_bar = true;
            rp.bar = th.border;
            Line head = rp;
            head.runs = {run(T("Thinking"), th.muted, kBold | kItalic)};
            markdown_chunks(p, key, gen, th.muted, rp, ctx, &head);
            last_compact_ = false;
        } else if (p.type == "tool") {
            Lines lines = add_block(key, [&](std::vector<Line>& out) { layout_tool(p, out, ctx); }, false);
            bool compact = lines->size() == 1;
            if (!(compact && last_compact_)) add_spacer();
            push_lines(key, lines);
            last_compact_ = compact;
            for (const Line& l : *lines)
                if (l.act == 2) line_files_[&l] = vfs::normalize(cwd_, p.state.input["filePath"].str());
            // Pictures it gave back (a screenshot, an image it read) under it.
            const Json& atts = p.state.metadata["attachments"];
            for (size_t k = 0; k < atts.size() && k < 4; k++)
                if (starts_with(atts[k]["mime"].str(), "image/")) {
                    uint16_t id = chat_pic(atts[k]["blob"].str(), atts[k]["data"].str());
                    add_block(key + ":pic" + std::to_string(k) + gen, [&](std::vector<Line>& out) { pic_rows(id, proto, out); });
                    last_compact_ = false;
                }
        } else if (p.type == "file") {
            add_spacer();
            add_block(key, [&](std::vector<Line>& out) {
                Line l = proto;
                l.runs = {run("▪ ", th.accent), run(p.path, th.text), run("  " + p.mime, th.muted)};
                out.push_back(l);
                if (starts_with(p.mime, "image/")) pic_rows(chat_pic("", p.data), proto, out);
            });
            last_compact_ = !starts_with(p.mime, "image/") || p.data.empty();
        }
    }

    flush_thoughts();
    if (!m.error.empty() && m.error != "Aborted") {
        add_spacer();
        add_block(m.id + ":err" + std::to_string(m.error.size()) + gen, [&](std::vector<Line>& out) {
            Line ep = proto;
            ep.has_bg = true;
            ep.bg = th.diff_del_bg;
            ep.has_bar = true;
            ep.bar = th.error;
            plain(ctx, m.error, th.error, ep, out, 12);
        });
        last_compact_ = false;
    }

    bool last = index + 1 == s.messages.size();
    bool end_of_turn = last || s.messages[index + 1].role == "user";
    if (end_of_turn && m.completed > 0 && !(last && busy_)) {
        int64_t start = m.created;
        // Output speed over the turn's answers: output tokens over the time
        // the model took to write them.
        int64_t out_tokens = 0, gen_ms = 0;
        for (size_t j = index + 1; j-- > 0;) {
            const MessageInfo& mj = s.messages[j];
            if (mj.role == "user") {
                start = mj.created;
                break;
            }
            if (mj.completed > mj.created) {
                out_tokens += mj.tokens.output;
                gen_ms += mj.completed - mj.created;
            }
        }
        add_spacer();
        add_block("", [&](std::vector<Line>& out) {
            Line l = proto;
            l.runs.push_back(run(capitalize(m.agent), agent_color(m.agent)));
            if (!m.model.empty()) l.runs.push_back(run(" · " + model_label(m.model), th.muted));
            if (!m.variant.empty()) l.runs.push_back(run(" · " + m.variant, th.muted));
            if (m.completed > start) l.runs.push_back(run(" · " + fmt_duration(m.completed - start), th.muted));
            if (out_tokens > 0 && gen_ms > 0) {
                char tps[32];
                snprintf(tps, sizeof tps, " · %.1f tok/s", (double)out_tokens * 1000.0 / (double)gen_ms);
                l.runs.push_back(run(tps, th.muted));
            }
            if (m.finish == "aborted" || m.error == "Aborted") l.runs.push_back(run(T(" · interrupted"), th.warning));
            out.push_back(l);
        });
        last_compact_ = false;
    }
}

// A long text, or one still streaming in, is laid out in pieces: the pieces
// before the last are cached by their position and never laid out again, so
// each new word only lays out the last paragraphs.
void App::markdown_chunks(const Part& p, const std::string& key, const std::string& gen, uint32_t fg, const Line& proto,
                          const LayoutCtx& ctx, const Line* head) {
    std::vector<size_t> cuts = markdown_cuts(p.text, 1536);
    size_t start = 0;
    for (size_t ci = 0; ci <= cuts.size(); ci++) {
        bool last = ci == cuts.size();
        size_t end = last ? p.text.size() : cuts[ci];
        std::string ckey = last ? key + ":" + std::to_string(start)
                                : p.id + ":" + std::to_string(start) + "-" + std::to_string(end) + gen;
        bool first = ci == 0;
        add_block(ckey, [&](std::vector<Line>& out) {
            if (first && head) out.push_back(*head);
            std::vector<Line> tmp;
            markdown(ctx, p.text.substr(start, end - start), fg, proto, tmp);
            // The blank line the cut was made at.
            if (!first && !tmp.empty()) out.push_back(proto);
            out.insert(out.end(), tmp.begin(), tmp.end());
        });
        start = end;
    }
}

void App::layout_tool(const Part& p, std::vector<Line>& out, const LayoutCtx& ctx) {
    const Theme& th = *th_;
    const Config& cfg = eng_.config();
    const ToolState& st = p.state;
    const Json& in = st.input;
    const Json& md = st.metadata;
    const std::string& tool = p.tool;
    int ch = g_.char_w();
    bool running = st.status == "pending" || st.status == "running";
    bool failed = st.status == "error";

    std::string icon = "▪", label = capitalize(tool), arg = st.title, extra;
    std::string body_diff, body_text;
    int body_max = cfg.show_details ? 14 : 6;
    bool shell_block = false;
    auto quoted = [](const std::string& s) { return "\"" + s + "\""; };

    if (tool == "read") {
        icon = "→";
        label = T("Read");
        arg = in["filePath"].str(st.title);
        if (in.has("offset") || in.has("limit"))
            extra = "[" + (in.has("offset") ? "offset=" + std::to_string(in["offset"].integer()) : std::string()) +
                    (in.has("offset") && in.has("limit") ? ", " : "") +
                    (in.has("limit") ? "limit=" + std::to_string(in["limit"].integer()) : std::string()) + "]";
    } else if (tool == "write" || tool == "edit" || tool == "patch") {
        icon = "←";
        label = tool == "write" ? T("Write") : tool == "edit" ? T("Edit") : T("Patch");
        if (tool != "patch") arg = in["filePath"].str(st.title);
        if (md.has("added") || md.has("removed"))
            extra = "+" + std::to_string(md["added"].integer()) + " -" + std::to_string(md["removed"].integer());
        if (cfg.show_details) body_diff = md["diff"].str();
    } else if (tool == "list") {
        icon = "→";
        label = T("List");
        arg = in["path"].str(st.title.empty() ? "." : st.title);
        if (md.has("entries")) extra = count_text(md["entries"].integer(), T("{0} entry"), T("{0} entries"));
    } else if (tool == "glob" || tool == "grep") {
        icon = "*";
        label = tool == "glob" ? "Glob" : "Grep";
        arg = quoted(in["pattern"].str(st.title));
        if (in.has("path")) arg = T("{0} in {1}", {arg, in["path"].str()});
        if (md.has("count")) extra = count_text(md["count"].integer(), T("{0} file"), T("{0} files"));
        if (md.has("matches")) extra = count_text(md["matches"].integer(), T("{0} match"), T("{0} matches"));
    } else if (tool == "shell" || tool == "runner") {
        shell_block = true;
        icon = "$";
        label.clear();
        if (tool == "runner") label = "PC";   // on the paired PC
        arg = in["command"].str(st.title);
        body_text = md["output"].str();
        if (body_text.empty() && !running) body_text = st.output;
        if (md.has("exit") && md["exit"].integer() != 0) extra = T("exit {0}", {std::to_string(md["exit"].integer())});
        if (!in["description"].str().empty() && !cfg.show_details) extra = in["description"].str() + (extra.empty() ? "" : " · " + extra);
    } else if (tool == "webfetch") {
        icon = "%";
        label = "WebFetch";
        arg = in["url"].str(st.title);
    } else if (tool == "http") {
        icon = "%";
        label = "HTTP";
        std::string m = in["method"].str();
        for (auto& c : m) c = (char)toupper((unsigned char)c);
        arg = in["url"].str().empty() ? st.title : m + (m.empty() ? "" : " ") + in["url"].str();
        if (md.has("status")) extra = std::to_string(md["status"].integer()) + (in["session"].str().empty() ? "" : " · " + in["session"].str());
        else if (md.has("progress")) {
            uint64_t done = (uint64_t)md["progress"]["done"].number(), total = (uint64_t)md["progress"]["total"].number();
            extra = total ? std::to_string(done * 100 / total) + "% · " + T("{0} of {1}", {human_bytes(done), human_bytes(total)}) : human_bytes(done);
        }
    } else if (tool == "console") {
        icon = "#";
        label = T("Console");
        arg = st.title;
        if (starts_with(arg, "console: ")) arg = arg.substr(9);
        if (arg.empty()) arg = in["action"].str();
    } else if (tool == "browser") {
        icon = "%";
        label = T("Browser");
        std::string a = in["action"].str("snapshot");
        std::string what = !in["url"].str().empty() ? in["url"].str() : !in["target"].str().empty() ? in["target"].str() : in["key"].str();
        arg = a + (what.empty() ? "" : " " + what);
        if (md.has("url") && md["url"].str() != in["url"].str()) extra = md["url"].str();
    } else if (tool == "websearch") {
        icon = "◇";
        label = T("Search");
        arg = quoted(in["query"].str(st.title));
    } else if (tool == "todowrite" || tool == "todoread") {
        const Json& todos = md.has("todos") ? md["todos"] : in["todos"];
        if (todos.is_array() && !todos.empty()) {
            Line h;
            h.indent = ch * 2;
            h.runs = {run("◈ ", th.accent), run(T("Todos"), th.text, kBold)};
            out.push_back(h);
            for (const auto& t : todos.elements()) {
                std::string s = t["status"].str();
                Line l;
                l.indent = ch * 4;
                std::string mark = s == "completed" ? "✓ " : s == "in_progress" ? "■ " : s == "cancelled" ? "✗ " : "□ ";
                uint32_t c = s == "completed" ? th.success : s == "in_progress" ? th.warning : s == "cancelled" ? th.muted : th.text;
                std::vector<Run> runs = {run(mark, c), run(t["content"].str(), s == "completed" || s == "cancelled" ? th.muted : th.text)};
                wrap(ctx, runs, l, out);
            }
            return;
        }
        icon = "◈";
        label = T("Todos");
    } else if (tool == "task") {
        icon = "◆";
        std::string agent = md["agent"].str(in["subagent_type"].str("general"));
        label = T("{0} Task", {capitalize(agent)});
        arg = in["description"].str(st.title);
        if (running) extra = T("working…");
        else if (!st.output.empty() && cfg.show_details) {
            std::string out_text = st.output;
            size_t a = out_text.find("<task_result>"), b = out_text.find("</task_result>");
            if (a != std::string::npos && b != std::string::npos && b > a) out_text = trim(out_text.substr(a + 13, b - a - 13));
            body_text = out_text;
            body_max = 6;
        }
    } else if (tool == "question") {
        icon = "?";
        label = T("Asked");
        size_t n = in["questions"].size();
        arg = count_text(n, T("{0} question"), T("{0} questions"));
        if (md.has("answers")) {
            std::vector<std::string> a;
            for (const auto& ans : md["answers"].elements()) {
                std::vector<std::string> sel;
                for (const auto& x : ans.elements()) sel.push_back(x.str());
                a.push_back(join(sel, ", "));
            }
            extra = "→ " + join(a, " | ");
        }
    } else if (tool == "skill") {
        icon = "◈";
        label = T("Skill");
        arg = in["name"].str(st.title);
    } else if (tool == "session" || tool == "automation") {
        icon = "◇";
        label = T("Sessions");
        arg = st.title;
    } else if (tool == "list_mcp_resources" || tool == "read_mcp_resource") {
        icon = "◇";
        label = T("MCP resources");
        arg = tool[0] == 'l' ? in["server"].str() : st.title;
    } else if (tool == "sysinfo") {
        icon = "◈";
        label = T("System info");
        arg.clear();
    } else if (tool == "titles") {
        icon = "◈";
        label = T("Installed games");
        arg = in["search"].str();
    } else if (tool == "homebrew") {
        icon = "◈";
        label = T("Homebrew");
        arg = st.title.empty() ? in["action"].str("list") : st.title;
    } else if (tool == "appstore" || tool == "github_install") {
        icon = "↓";
        label = tool == "appstore" ? "App Store" : "GitHub";
        arg = tool == "appstore" ? in["action"].str() + " " + in["package"].str(in["query"].str()) : in["repo"].str();
        if (running && !st.title.empty()) extra = st.title;
    } else if (tool == "power") {
        icon = "▲";
        label = T("Power");
        arg = in["action"].str();
    }

    if (running && extra.empty()) extra = "…";
    uint32_t icon_c = failed ? th.error : running ? th.warning : th.muted;

    // A command, or a change with its diff, is a block as in OpenCode's TUI:
    // a raised panel with a ┃ notch, a blank row above and below, and a
    // blank row between the title and what follows. Other tools are one row.
    bool block = shell_block || !body_diff.empty();
    Line head;
    head.indent = ch * 2;
    if (block) {
        head.has_bg = true;
        head.bg = th.panel;
        head.has_bar = true;
        head.bar = th.bg;
    }
    Line pad = head;
    if (block) out.push_back(pad);
    std::vector<Run> runs;
    runs.push_back(run(icon + " ", icon_c, kBold));
    if (!label.empty()) runs.push_back(run(label + (arg.empty() ? "" : " "), th.text, kBold));
    if (!arg.empty()) runs.push_back(run(shorten(arg, 400), shell_block ? th.text : th.muted));
    if (!extra.empty()) runs.push_back(run("  " + shorten(extra, 200), failed ? th.error : th.muted, kItalic));
    size_t head_at = out.size();
    wrap(ctx, runs, head, out);
    if ((tool == "read" || tool == "write" || tool == "edit") && in.has("filePath") && head_at < out.size()) out[head_at].act = 2;

    if (shell_block && !body_text.empty()) {
        out.push_back(pad);
        plain(ctx, body_text, th.muted, head, out, body_max);
    }
    if (!body_diff.empty()) {
        out.push_back(pad);
        diff(ctx, body_diff, head, out, cfg.show_details ? 40 : 12);
    }
    if (block) out.push_back(pad);
    if (!block && !body_text.empty()) {
        Line bp;
        bp.indent = ch * 4;
        bp.has_bar = false;
        plain(ctx, body_text, th.muted, bp, out, body_max);
    }
    if (failed && !st.error.empty()) {
        Line ep;
        ep.indent = ch * 4;
        plain(ctx, st.error, th.error, ep, out, 8);
    }
}

// ─── Drawing ─────────────────────────────────────────────────────────────────

void App::add_hit(int x, int y, int w, int h, std::function<void()> fn) {
    if (!fn) return;
    hits_.push_back({SDL_Rect{x, y, w, h}, std::move(fn)});
}

// Key hints look like OpenCode's ("ctrl+p commands"): the key in bright
// text, the action in muted text, no badges.
int App::hint(int x, int y, const char* btn, const std::string& label, std::function<void()> fn) {
    int x0 = x;
    x = g_.text(x, y, btn, th_->text, kBold);
    x = g_.text(x + g_.char_w(), y, to_lower(label), th_->muted);
    add_hit(x0 - 6, y - 4, x - x0 + 12, g_.line_h() + 8, std::move(fn));
    return x + g_.char_w() * 3;
}

static int hint_width(Gfx& g, const char* btn, const std::string& label) {
    return g.width(btn, kBold) + g.char_w() + g.width(to_lower(label)) + g.char_w() * 3;
}

void App::render() {
    const Theme& th = *th_;
    g_.reset_stats();
    hits_.clear();
    int lh = g_.line_h();
    int top_h = lh + 16;
    int status_h = this->status_h();

    // The built-in keyboard takes the bottom of the screen (docked or split);
    // the prompt sits right above it and the status bar makes way.
    osk_h_ = osk_on() ? osk_.reserved(g_, w_, h_) : 0;
    if (osk_h_ > 0) status_h = osk_h_;
    // Input height depends on the wrapped prompt.
    bool home = !has_visible_;
    {
        int n = std::clamp((int)wrap_edit(g_, in_.text, prompt_w() - 5 * g_.char_w()).size(), 1, 5);
        input_h_ = lh + prompt_h(n);   // OpenCode's "Jump to latest" row, then the box
        // Prompts queued behind the turn: a row above the box.
        queued_ = sid_.empty() ? std::vector<PromptInput>() : eng_.queued(sid_);
        queue_h_ = !home && !queued_.empty() ? 2 * lh + lh / 2 : 0;
        input_h_ += queue_h_;
    }
    chat_y_ = top_h;
    // On the home screen the prompt sits under the logo, inside the chat area.
    chat_h_ = h_ - top_h - (home ? 0 : input_h_) - status_h;
    scroll_areas_.clear();
    chat_sc_.set_max((float)max_scroll());
    if (follow_ && !chat_sc_.held && !chat_sc_.moving()) chat_sc_.pos = chat_sc_.max;

    // The editor covers the screen: what is under it isn't drawn.
    size_t from = 0;
    for (size_t k = 0; k < modals_.size(); k++)
        if (modals_[k].kind == Kind::Code) from = k + 1;
    if (from > 0) from--;
    // Under a dialog nothing moves while it is open: what is behind it is
    // drawn once into a picture, and each frame draws the picture and the
    // dialog alone, so menus scroll as fast as the chat.
    bool under = !modals_.empty() && modals_.back().kind != Kind::Code && draw_backdrop(from, modals_.size() - 1, home);
    if (under) {
        g_.snap_draw();
        draw_modal(modals_.back(), false);
    } else {
        if (!modals_.empty()) g_.snap_drop();
        g_.fill(0, 0, w_, h_, th.bg);
        if (from == 0) {
            draw_chat();
            draw_top();
            if (!home) draw_input();
            if (osk_h_ == 0) draw_status();
            if (side_visible()) draw_side();
        }
        for (size_t k = from; k < modals_.size(); k++) draw_modal(modals_[k]);
    }
    if (modals_.empty() && g_.snap_ready()) g_.snap_drop();
    // The agent's requests take the buttons, so they go on top of everything.
    if (perm_up()) draw_permission();
    else if (question_up()) draw_question();
    if (osk_on()) osk_.draw(g_, th, w_, h_, target(), frame_ms_);
    draw_toasts();
    g_.flush();
    perf_.calls = g_.draw_calls();
    if (eng_.config().perf_overlay) draw_perf();
    g_.flush();
    dirty_ = false;
    drawn_key_ = visual_key();
    drawn_ms_ = frame_ms_;
}

void App::draw_top() {
    const Theme& th = *th_;
    int lh = g_.line_h();
    int h = lh + 16;
    g_.fill(0, 0, w_, h, th.bg);
    int y = 8;
    int cw = g_.char_w();

    // Right side: the address (a tap shows its QR code), the clock (a tap
    // changes its kind) and the battery (a tap shows it and the console).
    int rx = w_ - 22;
    if (battery_ >= 0) {
        int bx = draw_battery(rx, y);
        add_hit(bx - 8, 0, rx - bx + 16, h, [this] { open_console_info(); });
        rx = bx - 24;
    }
    {
        int cx = draw_clock(rx, y);
        add_hit(cx - 8, 0, rx - cx + 16, h, [this] {
            static const char* kinds[] = {"digital", "analog", "open", "full"};
            static const char* names[] = {OC_TEXT("Clock"), OC_TEXT("Analog clock"), OC_TEXT("Clock and the time OpenCodeNX has been open"),
                                          OC_TEXT("All of them")};
            auto& c = eng_.config();
            int i = 0;
            while (i < 4 && c.clock != kinds[i]) i++;
            i = (i + 1) % 4;
            c.clock = kinds[i];
            c.save_state();
            toast(T(names[i]), th_->muted);
            dirty_ = true;
        });
        rx = cx - 24;
    }
    if (server_ && server_->running()) {
        // The whole address, or without http:// when the clock takes room.
        std::string u = server_->url();
        int is = lh / 2 + 4;
        int uw = g_.width("■ " + u) + 8 + is;
        if (rx - uw <= w_ / 2) {
            if (u.rfind("http://", 0) == 0) u = u.substr(7);
            if (!u.empty() && u.back() == '/') u.pop_back();
            uw = g_.width("■ " + u) + 8 + is;
        }
        if (rx - uw > w_ / 3) {
            rx -= uw;
            g_.text(rx, y, "■ ", th.success);
            int ux = g_.text(rx + g_.width("■ "), y, u, th.info);
            draw_open_icon(ux + 8, y + (lh - is) / 2, is, th.info);
            add_hit(rx - 6, 0, uw + 12, h, [this] { open_phone(); });
            rx -= 24;
        }
    }

    // Left: the session tabs, like OpenCode's, then "+ New session".
    const int pad = 14;
    auto tab_label = [](const std::string& t) { return t.empty() ? std::string(T("New session")) : shorten(t, 28); };
    bool home_tab = sid_.empty();
    std::string plus = home_tab ? T("+ New session") : "+";
    int plus_w = g_.width(plus) + pad * 2;
    std::string close = "×";
    int close_w = g_.width(close) + cw;
    struct T { size_t i; int w; };
    std::vector<T> shown;
    int total = plus_w;
    for (size_t i = 0; i < stabs_.size(); i++) {
        int w = g_.width(tab_label(stabs_[i].title)) + pad * 2 + (stabs_[i].id == sid_ ? close_w : 0);
        shown.push_back({i, w});
        total += w;
    }
    // Too many to fit: the oldest go first, never the current one.
    int room = rx - 12;
    for (size_t k = 0; total > room && k < shown.size();) {
        if (stabs_[shown[k].i].id == sid_) { k++; continue; }
        total -= shown[k].w;
        shown.erase(shown.begin() + (long)k);
    }
    int x = 12, ty = 5, th_h = h - 10;
    for (const T& t : shown) {
        const SessionTab& tab = stabs_[t.i];
        bool cur = tab.id == sid_;
        if (cur) g_.fill(x, ty, t.w, th_h, th.element);
        g_.text(x + pad, y, tab_label(tab.title), cur ? th.text : th.muted);
        std::string id = tab.id;
        add_hit(x, 0, t.w, h, [this, id] { if (id != sid_ || opening()) show_session(id); });
        if (cur) {
            int cx = x + t.w - pad - close_w + cw;
            g_.text(cx, y, close, th.muted);
            add_hit(cx - cw, 0, close_w + pad, h, [this, id] { close_tab(id); });
        }
        x += t.w;
    }
    if (home_tab) g_.fill(x, ty, plus_w, th_h, th.element);
    g_.text(x + pad, y, plus, home_tab ? th.text : th.muted);
    add_hit(x, 0, plus_w, h, [this] { new_session(); });
}

void App::note_tab(const std::string& id, const std::string& title) {
    if (id.empty()) return;
    for (auto& t : stabs_)
        if (t.id == id) {
            t.title = title;
            return;
        }
    stabs_.push_back({id, title});
    // Eight at most: the oldest one that isn't open goes.
    if (stabs_.size() > 8)
        for (size_t i = 0; i < stabs_.size(); i++)
            if (stabs_[i].id != sid_) {
                stabs_.erase(stabs_.begin() + (long)i);
                break;
            }
}

void App::close_tab(const std::string& id) {
    for (size_t i = 0; i < stabs_.size(); i++) {
        if (stabs_[i].id != id) continue;
        stabs_.erase(stabs_.begin() + (long)i);
        if (id == sid_) {
            // The tab beside it takes its place, or the home screen.
            new_session();
            if (!stabs_.empty()) show_session(stabs_[std::min(i, stabs_.size() - 1)].id);
        }
        dirty_ = true;
        return;
    }
}

// Inside the screen's 2-column margins; on the home screen at most 75
// columns wide, as OpenCode's.
int App::prompt_w() const {
    int cw = g_.char_w();
    return has_visible_ ? main_w() - 4 * cw : std::min(w_ - 4 * cw, 75 * cw);
}

void App::toggle_thinking() {
    Config& c = eng_.config();
    c.show_thinking = !c.show_thinking;
    layout_gen_++;
    save_state();
    dirty_ = true;
}

void App::draw_line(const Line& l, int x, int y, int w) {
    int lh = g_.line_h(), cw = g_.char_w();
    // Panels start a column left of x, where OpenCode draws its ┃ border
    // (flush against the panel), and end a column right of x + w.
    int bar = l.has_bar ? bar_w() : 0;
    if (l.has_bg) g_.fill(x - cw + bar, y, w + 2 * cw - bar, lh, l.bg);
    if (l.has_bar) g_.fill(x - cw, y, bar, lh, l.bar);
    int cx = x + l.indent;
    for (const Run& r : l.runs) {
        if (r.text.empty()) continue;
        if (r.has_bg) {
            int rw = g_.width(r.text, r.style);
            g_.fill(cx - 2, y + 1, rw + 4, lh - 2, r.bg);
        }
        cx = g_.text(cx, y + 1, r.text, r.fg, r.style, x + w + cw - cx);
    }
}

// A hand of the analog clock, from its middle: turns is 0 at twelve
// o'clock and 0.25 at three.
void App::draw_hand(int cx, int cy, float turns, int len, int thick, uint32_t color) {
    float a = turns * 6.2831853f, dx = std::sin(a), dy = -std::cos(a);
    for (int i = 0; i <= len; i++)
        g_.fill(cx + (int)std::lround(dx * (float)i) - thick / 2, cy + (int)std::lround(dy * (float)i) - thick / 2, thick, thick, color);
}

// The clock at the top right, of the kind the settings say (a tap on it
// moves to the next): digital, analog (a square face, as the rest of the
// UI), the time and how long OpenCodeNX has been open, or all of them with
// seconds. right is its right edge; returns its left edge.
int App::draw_clock(int right, int y) {
    const Theme& th = *th_;
    int lh = g_.line_h(), cw = g_.char_w();
    const std::string& kind = eng_.config().clock;
    int x = right;
    if (kind == "open" || kind == "full") {
        x -= g_.width(open_for_);
        g_.text(x, y, open_for_, th.muted);
        std::string open = std::string(T("open")) + " ";
        x -= g_.width(open);
        g_.text(x, y, open, blend(th.bg, th.muted, 0.6f));
        x -= 2 * cw;
    }
    if (kind != "analog") {
        const std::string& t = kind == "full" ? clock_secs_ : clock_;
        x -= g_.width(t);
        g_.text(x, y, t, th.muted);
        x -= cw;
    }
    if (kind == "analog" || kind == "full") {
        int s = (lh - 4) | 1;   // odd: the hands turn about a pixel
        x -= s;
        int fy = y + (lh - s) / 2, cx = x + s / 2, cy = fy + s / 2;
        g_.rect(x, fy, s, s, th.muted);
        uint32_t mark = blend(th.bg, th.muted, 0.7f);
        g_.fill(cx, fy + 2, 1, 2, mark);
        g_.fill(cx, fy + s - 4, 1, 2, mark);
        g_.fill(x + 2, cy, 2, 1, mark);
        g_.fill(x + s - 4, cy, 2, 1, mark);
        draw_hand(cx, cy, ((float)(clock_h_ % 12) + (float)clock_m_ / 60.f) / 12.f, s * 24 / 100, 2, th.text);
        draw_hand(cx, cy, ((float)clock_m_ + (float)clock_s_ / 60.f) / 60.f, s * 36 / 100, 2, th.text);
        draw_hand(cx, cy, (float)clock_s_ / 60.f, s * 40 / 100, 1, th.primary);
        g_.fill(cx - 1, cy - 1, 3, 3, th.primary);
    }
    return x;
}

// The battery at the top right: its charge as a number and a picture, red
// or orange when it's low and with a bolt while it charges. Returns its
// left edge.
int App::draw_battery(int right, int y) {
    const Theme& th = *th_;
    int lh = g_.line_h();
    int bh = lh / 2 + 4, bw = bh * 9 / 5, nub = std::max(2, bh / 6), t = bh >= 16 ? 2 : 1;
    bool low = battery_ <= 15 && !charging_;
    uint32_t level = charging_ ? th.success : battery_ <= 15 ? th.error : battery_ <= 30 ? th.warning : th.success;
    int x = right - nub - bw, by = y + (lh - bh) / 2;
    // The body, square like the rest, and its nub.
    uint32_t edge = low ? th.error : th.muted;
    g_.fill(x, by, bw, t, edge);
    g_.fill(x, by + bh - t, bw, t, edge);
    g_.fill(x, by, t, bh, edge);
    g_.fill(x + bw - t, by, t, bh, edge);
    g_.fill(x + bw, by + bh / 3, nub, bh - 2 * (bh / 3), edge);
    int ix = x + t + 1, iy = by + t + 1, iw = bw - 2 * t - 2, ih = bh - 2 * t - 2;
    int fw = std::max(battery_ > 0 ? 1 : 0, iw * std::min(battery_, 100) / 100);
    g_.fill(ix, iy, fw, ih, level);
    if (charging_) {
        static const char* bolt[7] = {"..##", ".##.", "##..", "####", "..##", ".##.", "##.."};
        int k = std::max(1, ih / 7), bx = x + (bw - 4 * k) / 2, byy = by + (bh - 7 * k) / 2;
        for (int r = 0; r < 7; r++)
            for (int c = 0; c < 4; c++)
                if (bolt[r][c] == '#') g_.fill(bx + c * k, byy + r * k, k, k, bx + c * k < ix + fw ? th.bg : th.text);
    }
    std::string pct = std::to_string(battery_) + "%";
    int px = x - 8 - g_.width(pct);
    g_.text(px, y, pct, low ? th.error : th.muted);
    return px;
}

// A box with an arrow leaving it at its top right: a tap here opens
// something (the address at the top right, which shows its QR code).
void App::draw_open_icon(int x, int y, int s, uint32_t color) {
    int t = s >= 16 ? 2 : 1, b = s * 3 / 4, by = y + s - b, gap = b / 2;
    g_.fill(x, by, t, b, color);                       // left
    g_.fill(x, by + b - t, b, t, color);               // bottom
    g_.fill(x + b - t, by + gap, t, b - gap, color);   // right, up to the gap
    g_.fill(x, by, b - gap, t, color);                 // top, up to the gap
    int x0 = x + b / 2 - t / 2, y0 = by + b / 2 - t / 2, n = x + s - t - x0;
    for (int i = 0; i <= n; i++) g_.fill(x0 + i, y0 - i, t, t, color);
    int head = std::max(3, s * 2 / 5);
    g_.fill(x + s - head, y, head, t, color);
    g_.fill(x + s - t, y, t, head, color);
}

void App::draw_chat() {
    const Theme& th = *th_;
    add_hit(0, chat_y_, main_w(), chat_h_, nullptr);
    g_.clip(0, chat_y_, main_w(), chat_h_);
    if (!has_visible_) draw_home();
    else {
        int lh = g_.line_h();
        int top_pad = lh;   // each of OpenCode's rows has a blank row above it
        int sc = (int)std::floor(chat_sc_.pos);
        int first = std::max(0, (sc - top_pad) / lh);
        int y = chat_y_ + top_pad + first * lh - sc;
        std::vector<std::pair<const Line*, int>> pics;
        for (size_t i = (size_t)first; i < lines_.size() && y < chat_y_ + chat_h_; i++, y += lh) {
            draw_line(*lines_[i], chat_x(), y, chat_w());
            if (find_on_) draw_found(i, chat_x(), y);
            if (lines_[i]->act == 1) add_hit(chat_x() - g_.char_w(), y, chat_w() + 2 * g_.char_w(), lh, [this] { toggle_thinking(); });
            if (lines_[i]->act == 2 && line_files_.count(lines_[i]))
                add_hit(chat_x(), y, chat_w(), lh, [this, f = line_files_[lines_[i]]] {
                    if (vfs::is_file(f)) open_file(f);
                    else toast(T("{0} isn't there any more", {f}), th_->error);
                });
            if (lines_[i]->pic && (lines_[i]->pic_row == 0 || i == (size_t)first)) pics.push_back({lines_[i], y - lines_[i]->pic_row * lh});
        }
        pic_decoded_ = false;
        for (auto& [l, py] : pics) draw_pic(l->pic, chat_x() + l->indent, py + lh / 2, chat_w() - l->indent - g_.char_w(), (kPicRows - 1) * lh);

        // Scrollbar.
        if (content_h_ > chat_h_) {
            int track = chat_h_ - 16;
            int thumb = std::max(24, track * chat_h_ / content_h_);
            float f = std::clamp(chat_sc_.pos / (float)std::max(1, max_scroll()), 0.0f, 1.0f);
            int ty = chat_y_ + 8 + (int)((track - thumb) * f);
            g_.fill(main_w() - g_.char_w() - 2, ty, 4, thumb, th.border);
        }
    }
    g_.unclip();
    add_scroll(0, chat_y_, main_w(), chat_h_, Area::Chat);
}

int App::draw_wordmark(int x, int y, int pw, int ph, bool nx) {
    const Theme& th = *th_;
    int cols = nx ? 49 : 39;
    uint32_t shadow = blend(th.bg, th.text, 0.28f);
    uint32_t nx_shadow = blend(th.bg, th.primary, 0.4f);
    for (int r = 0; r < 7; r++) {
        const char* row = kWordmark[r];
        for (int c = 0; c < cols && row[c]; c++) {
            uint32_t col;
            switch (row[c]) {
                case 'g': col = blend(th.muted, th.text, 0.45f); break;
                case 'w': col = th.text; break;
                case 's': col = c >= 40 ? nx_shadow : shadow; break;
                case 'n':
                case 'x': col = th.primary; break;
                default: continue;
            }
            g_.fill(x + c * pw, y + r * ph, pw, ph, col);
        }
    }
    return x + cols * pw;
}

void App::draw_mark(int x, int y, int cell) {
    const Theme& th = *th_;
    for (int r = 0; r < 5; r++)
        for (int c = 0; c < 4; c++) {
            char ch = kMark[r][c];
            if (ch == '.') continue;
            g_.fill(x + c * cell, y + r * cell, cell, cell, ch == 'w' ? th.text : blend(th.bg, th.text, 0.28f));
        }
}

void App::draw_home() {
    const Theme& th = *th_;
    int lh = g_.line_h(), cw = g_.char_w();
    int bw = prompt_w(), bh = input_h_ - lh;
    // OpenCode's logo is 4 rows of half blocks: a "pixel" is a column wide
    // and half a row tall, under half a blank row.
    int logo_h = 4 * lh;

    // What goes under the prompt: a warning, an update or a tip.
    bool any_key = false;
    for (const auto& p : eng_.config().providers)
        if (p.needs_key && p.has_key()) any_key = true;
    const ProviderInfo* cur_p = nullptr;
    ModelInfo cur_m;
    bool free_ready = eng_.config().resolve_model(model_ref_, cur_p, cur_m) && cur_p->usable(cur_m);
    bool no_key = !any_key && !free_ready;
    updater::State us = updater::state();
    bool update = us == updater::State::UpdateAvailable || us == updater::State::Ready || us == updater::State::Downloading;
    // The hints row, then a blank row and the warning or the update, if any.
    // (The address and its QR code are behind the address at the top right.)
    int under_h = lh + (no_key ? lh * 3 : update ? lh * 2 : 0);

    // OpenCode's home: the logo, a blank row, the prompt with a blank row
    // above it, and the hints under it, in the middle of the screen below
    // 3 rows that give way first when space runs short.
    int avail = chat_h_;
    int gap = 2 * lh;   // the blank row under the logo and the prompt's top padding
    int block = logo_h + gap + bh + under_h;
    if (block > avail) { block -= logo_h + gap; logo_h = 0; gap = 0; }
    int free = avail - block - 3 * lh;
    int y = chat_y_ + (free >= 0 ? free / 2 + 3 * lh : std::max(0, avail - block));
    if (logo_h) {
        draw_wordmark((w_ - 49 * cw) / 2, y + lh / 2, cw, lh / 2, true);
        y += logo_h + gap;
    }
    int bx = (w_ - bw) / 2;
    draw_prompt(bx, y, bw, bh);
    y += bh;

    // The row under the box, as OpenCode's: the folder on the left (muted),
    // and "shift+tab agents  ctrl+p commands" on the right, two columns
    // apart, with the console's buttons.
    {
        int fx = bx;
        int fe = g_.text(fx, y, vfs::display(cwd_), th.muted);
        add_hit(fx - 6, y - 4, fe - fx + 12, lh + 8, [this] { open_folder_picker(); });
        struct H { const char* b; const char* l; Btn btn; };
        const H hs[] = {{"R", T("agents"), Btn::R}, {"X", T("commands"), Btn::X}};
        int total = 0;
        for (const auto& h : hs) total += g_.width(h.b, kBold) + cw + g_.width(h.l) + 2 * cw;
        total -= 2 * cw;
        int x = std::max(fe + 2 * cw, bx + bw - total);
        for (const auto& h : hs) {
            Btn b = h.btn;
            int x0 = x;
            x = g_.text(x, y, h.b, th.text, kBold);
            x = g_.text(x + cw, y, h.l, th.muted);
            add_hit(x0 - 6, y - 4, x - x0 + 12, lh + 8, [this, b] { press(b); });
            x += 2 * cw;
        }
    }
    y += lh * 2;

    auto center = [&](const std::string& s, uint32_t c, uint8_t st = 0) {
        int tw = g_.width(s, st);
        g_.text((w_ - tw) / 2, y, s, c, st);
        y += lh;
    };
    if (no_key) {
        center(T("No API key yet: press + and pick \"Providers & API keys\""), th.warning, kBold);
        center("(OpenCode Zen, DeepSeek, OpenAI, Anthropic, OpenRouter, Groq, Mistral, Gemini…)", th.muted);
    } else if (update) {
        std::string v = updater::latest().version;
        std::string s = us == updater::State::Ready ? T("■ v{0} is ready: it installs when you close OpenCodeNX", {v})
                        : us == updater::State::Downloading ? T("■ Downloading v{0}…", {v})
                                                             : T("■ Update available: v{0} (press + then Updates)", {v});
        int tw = g_.width(s, kBold);
        int ux = (w_ - tw) / 2;
        g_.text(ux, y, s, th.primary, kBold);
        add_hit(ux, y, tw, lh, [this] { open_update(); });
        y += lh;
    }
}

void App::draw_input() {
    const Theme& th = *th_;
    int lh = g_.line_h(), cw = g_.char_w();
    int y0 = h_ - (osk_h_ > 0 ? osk_h_ : status_h()) - input_h_;
    g_.fill(0, y0, main_w(), input_h_, th.bg);
    // The row above the box: OpenCode's "Jump to latest ↓" when the chat
    // isn't at the bottom.
    if (!follow_ && content_h_ > chat_h_) {
        std::string s = T("Jump to latest ↓");
        int sw = g_.width(s);
        int jx = main_w() - 2 * cw - sw;
        g_.text(jx, y0, s, th.info);
        add_hit(jx - cw, y0, sw + 2 * cw, lh, [this] { follow_ = true; chat_sc_.to((float)max_scroll()); });
    }
    if (queue_h_) {
        // OpenCode's queued-prompt dock: "2 queued · the next one", on the
        // raised background with a bar in the border colour. A tap lists them.
        int bx = 2 * cw, by = y0 + lh, bw = main_w() - 4 * cw, bh = 2 * lh;
        g_.fill(bx + cw, by, bw - cw, bh, th.element);
        g_.fill(bx + cw - bar_w(), by, bar_w(), bh, th.border);
        std::string next = queued_.front().text;
        for (auto& c : next)
            if (c == '\n' || c == '\t') c = ' ';
        int tx = bx + 3 * cw, ty = by + lh / 2;
        int x = g_.text(tx, ty, T("{0} queued", {std::to_string(queued_.size())}), th.text);
        bool parked = queued_.front().parked;
        if (parked) x = g_.text(x, ty, T(" (stopped: tap to send)"), th.warning);
        g_.text(x, ty, " · " + next, th.muted, kRegular, bx + bw - 2 * cw - x);
        add_hit(bx, by, bw, bh, [this] { open_queue(); });
    }
    if (find_on_) draw_find(2 * cw, y0 + lh + queue_h_, main_w() - 4 * cw, input_h_ - lh - queue_h_);
    else draw_prompt(2 * cw, y0 + lh + queue_h_, main_w() - 4 * cw, input_h_ - lh - queue_h_);
}

// Examples for the empty prompt, as OpenCode's TUI shows one.
static const char* kExamples[] = {
    OC_TEXT("What is the tech stack of this project?"),
    OC_TEXT("Fix a TODO in the codebase"),
    OC_TEXT("Write a small homebrew app that shows the battery"),
    OC_TEXT("Clone a git repo and explain how it is organised"),
    OC_TEXT("Find the biggest files on the SD card"),
    OC_TEXT("Add tests for the last change"),
};

void App::draw_prompt(int bx, int by, int bw, int bh) {
    const Theme& th = *th_;
    int lh = g_.line_h(), cw = g_.char_w();
    uint32_t ac = agent_color(agent_);
    // OpenCode's prompt: a ┃ in the agent's colour in the first column, the
    // box after it, the text 2 columns in with padding above it.
    g_.fill(bx + cw, by, bw - cw, bh, th.element);
    g_.fill(bx + cw - bar_w(), by, bar_w(), bh, ac);   // flush against the box
    int tx = bx + 3 * cw, ty = by + prompt_pad();
    bool editing = typing() && modals_.empty();
    bool caret = editing && blink_on(frame_ms_);
    if (in_.empty() && busy_) {
        // While the agent works OpenCode's prompt is empty but for the
        // terminal's blinking block cursor.
        if (blink_on(frame_ms_)) g_.fill(tx, ty + 2, cw, lh - 2, th.text);
        in_lines_.clear();
    } else if (in_.empty()) {
        size_t ne = sizeof(kExamples) / sizeof(kExamples[0]);
        std::string ph = T("Ask anything… \"{0}\"", {T(kExamples[example_ % ne])});
        g_.text(tx, ty + 1, ph, th.muted, kRegular, bw - 5 * cw);
        if (caret) g_.fill(tx - 4, ty + 3, 2, lh - 6, th.primary);
        in_lines_.clear();
    } else {
        draw_editor(in_, tx, ty + 1, bw - 5 * cw, 5, caret, false, th.text);
    }
    add_hit(bx, by, bw, bh - lh - lh / 2, [this] {
        if (osk_on() && modals_.empty()) tap_editor(tap_x_, tap_y_);
        else edit_prompt();
    });

    // "Build · Model Provider", as in OpenCode's prompt: after a blank row,
    // with half a row of the box under it.
    int iy = by + bh - lh - lh / 2;
    int x = tx;
    x = g_.text(x, iy, capitalize(agent_), ac);
    add_hit(tx - 6, iy - 4, x - tx + 12, lh + 8, [this] { cycle_agent(1); });
    x = g_.text(x, iy, " · ", th.muted);
    int mx = x;
    x = g_.text(x, iy, model_label(model_ref_), th.text);
    const ProviderInfo* p = nullptr;
    ModelInfo mi;
    if (eng_.config().resolve_model(model_ref_, p, mi)) x = g_.text(x + g_.char_w(), iy, p->name, th.muted);
    add_hit(mx - 6, iy - 4, x - mx + 12, lh + 8, [this] { open_models(); });
    // The model's variant (/effort), as OpenCode shows it after the model;
    // a tap moves to the next one.
    {
        const Engine::VariantState& vs = footer_variants();
        if (!vs.ids.empty()) {
            x = g_.text(x, iy, " · ", th.muted);
            int vx = x;
            x = g_.text(x, iy, vs.current.empty() ? std::string(T("default")) : vs.current, vs.current.empty() ? th.muted : th.warning);
            add_hit(vx - 6, iy - 4, x - vx + 12, lh + 8, [this] { cycle_variant(); });
        }
    }

}

void App::draw_spinner(int x, int y, uint32_t color, uint32_t bg) {
    const Theme& th = *th_;
    if (!bg) bg = th.panel;
    const int n = 8, sz = 7, gap = 3;
    int pos = (int)((frame_ms_ / 90) % (2 * n - 2));
    if (pos >= n) pos = 2 * n - 2 - pos;
    for (int i = 0; i < n; i++) {
        int d = std::abs(i - pos);
        float t = d == 0 ? 1.0f : d == 1 ? 0.55f : d == 2 ? 0.25f : 0.08f;
        g_.fill(x + i * (sz + gap), y, sz, sz, blend(bg, color, t));
    }
}

void App::draw_status() {
    const Theme& th = *th_;
    int sh = status_h();
    int y0 = h_ - sh;
    const int mw = main_w();
    g_.fill(0, y0, mw, sh, th.bg);
    int y = y0;   // the row under the prompt; a blank row below it
    int cw = g_.char_w();

    // Right: the context used and the price, then key hints. The hints make
    // room for the usage, as in OpenCode, and the folder for both.
    struct H { const char* b; const char* l; Btn btn; };
    std::vector<H> hs;
    if (find_on_) hs = {{"↓", T("next"), Btn::Down}, {"↑", T("previous"), Btn::Up}, {"B", T("close"), Btn::B}};
    else if (has_visible_) hs = {{"X", T("commands"), Btn::X}, {"Y", T("sessions"), Btn::Y}, {"+", T("menu"), Btn::Plus}};
    const std::string info = has_visible_ ? usage_text() : "";
    const int iw = info.empty() ? 0 : g_.width(info) + cw * 3;
    auto right_w = [&] {
        int t = iw;
        for (const auto& h : hs) t += hint_width(g_, h.b, h.l);
        return t - (t > 0 ? cw * 3 : 0);
    };

    // Left: where the agent works, like OpenCode's "~/project:branch";
    // while it works, OpenCode's spinner and "esc interrupt" in its place.
    int x0 = 2 * cw;
    int x = x0;
    if (opening()) {
        draw_spinner(x, y + (g_.line_h() - 7) / 2, th.primary, th.bg);
        g_.text(x + 8 * 10 + cw, y, T("Opening the chat…"), th.muted);
    } else if (busy_) {
        draw_spinner(x, y + g_.line_h() / 2 - 3, agent_color(agent_), th.bg);
        x = hint(x + 8 * 10 + cw, y, "B", T("interrupt"), [this] {
            last_b_ = frame_ms_;
            press(Btn::B);
        }) - cw * 3;
        std::string retry;
        {
            std::lock_guard<std::mutex> lk(toast_mu_);
            retry = retry_msg_;
        }
        if (!retry.empty()) x = g_.text(x + cw * 3, y, retry, th.warning, kRegular, mw - 2 * cw - (x + cw * 3));
    } else {
        // OpenCode's "~/project:branch"; a long one loses its start.
        std::string dir = vfs::display(cwd_) + (branch_.empty() ? "" : ":" + branch_);
        int room = std::max(mw / 3, mw - 6 * cw - right_w());
        if (g_.width(dir) > room) {
            while (dir.size() > 1 && g_.width("…" + dir) > room) {
                size_t i = 0;
                utf8_next(dir, i);
                dir.erase(0, i);
            }
            dir = "…" + dir;
        }
        x = g_.text(x0, y, dir, th.muted);
        add_hit(x0 - 6, y0, x - x0 + 12, sh, [this] { open_folder_picker(); });
    }
    if (asides_ > 0) {
        draw_spinner(x + cw * 3, y + g_.line_h() / 2 - 3, th.primary, th.bg);
        x = g_.text(x + cw * 4 + 8 * 10, y, "/btw", th.muted);
    }
    if (changed_files_ > 0) {
        int cx = x + cw * 3;
        x = g_.text(cx, y, count_text(changed_files_, T("{0} file changed"), T("{0} files changed")), th.warning);
        add_hit(cx - 6, y0, x - cx + 12, sh, [this] { open_changes(); });
    }
    if (eng_.config().auto_approve) x = g_.text(x + cw * 3, y, T("auto-approve"), th.warning);
    if (!waiting_.empty()) {
        int wx = x + cw * 3;
        x = g_.text(wx, y, count_text(waiting_.size(), T("{0} session waits for you"), T("{0} sessions wait for you")), th.warning);
        add_hit(wx - 6, y0, x - wx + 12, sh, [this] { open_sessions(); });
    }
    if (running_tasks_ > 0) {
        int tx = x + cw * 3;
        x = g_.text(tx, y, count_text(running_tasks_, T("{0} task running"), T("{0} tasks running")), th.primary);
        add_hit(tx - 6, y0, x - tx + 12, sh, [this] { open_tasks(); });
    }

    // The home screen shows the version on the right, as OpenCode does.
    if (!has_visible_) {
        int vw = g_.width(kVersion);
        if (w_ - 2 * cw - vw > x + cw * 2) g_.text(w_ - 2 * cw - vw, y, kVersion, th.muted);
        return;
    }

    // Y sessions goes first, then + menu, then X commands.
    while (!hs.empty() && mw - 2 * cw - right_w() < x + cw * 2) hs.erase(hs.begin() + (hs.size() > 1 ? 1 : 0));
    int rx = mw - 2 * cw - right_w();
    if (rx < x + cw * 2) return;
    if (!info.empty()) {
        g_.text(rx, y, info, th.muted);
        add_hit(rx - 6, y0, iw - cw * 3 + 12, sh, [this] { toggle_side(); });
        rx += iw;
    }
    for (const auto& h : hs) {
        Btn b = h.btn;
        rx = hint(rx, y, h.b, h.l, [this, b] { press(b); });
    }
}

void App::panel(int w, int h, const std::string& title, int& x, int& y) {
    const Theme& th = *th_;
    w = std::min(w, w_ - 40);
    h = std::min(h, h_ - 40);
    int avail = osk_h_ > 0 && !modals_.empty() && modals_.back().kind == Kind::Text ? h_ - osk_h_ : h_;
    x = (w_ - w) / 2;
    // A quarter of the way down, as OpenCode's dialogs, when it fits.
    y = std::max(20, std::min(avail / 4, (avail - h) / 2));
    g_.fill(x, y, w, h, th.panel);
    int lh = g_.line_h(), pad = dlg_pad();
    bool kbd = osk_on() && !modals_.empty() && modals_.back().kind == Kind::Text;
    const char* esc = kbd ? "−" : "B";
    int ew = hint_width(g_, esc, T("close")) - g_.char_w() * 3;
    g_.text(x + pad, y + lh, title, th.text, kBold, w - 2 * pad - ew - 2 * g_.char_w());
    hint(x + w - pad - ew, y + lh, esc, T("close"), [this] {
        if (osk_on() && !modals_.empty() && modals_.back().kind == Kind::Text) osk_event(OskEvent::Hide);
        else press(Btn::B);
    });
    (void)esc;
    x += pad;
    y += dlg_head();
}

bool App::draw_backdrop(size_t from, size_t top, bool home) {
    // What the picture shows. A change in the first key redraws it now; in the
    // second (the chat growing, the clock, a turn's timer) at most twice a
    // second, which a dimmed screen doesn't show.
    auto mix = [](uint64_t& k, uint64_t v) { k = (k ^ v) * 1099511628211ull; };
    uint64_t hard = 1469598103934665603ull, soft = hard;
    mix(hard, (uint64_t)w_ << 32 | (uint32_t)h_);
    mix(hard, (uint64_t)(uintptr_t)th_);
    mix(hard, (uint64_t)g_.px());
    mix(hard, (uint64_t)osk_h_);
    mix(hard, (uint64_t)from << 32 | top);
    mix(hard, home ? 1 : 2);
    for (size_t k = 0; k < top; k++) mix(hard, (uint64_t)modals_[k].kind + 7 * (uint64_t)(uintptr_t)&modals_[k]);
    mix(hard, std::hash<std::string>{}(sid_));
    mix(hard, std::hash<std::string>{}(in_.text));
    mix(hard, (uint64_t)queued_.size());
    mix(hard, (uint64_t)input_h_);
    mix(hard, side_visible() ? (uint64_t)side_w() : 0);
    mix(soft, (uint64_t)(int64_t)((cost_ + child_cost_) * 1e6));
    mix(soft, seen_version_);
    mix(soft, (uint64_t)layout_gen_);
    mix(soft, (uint64_t)(int64_t)std::floor(chat_sc_.pos));
    mix(soft, busy_ ? (uint64_t)(frame_ms_ / 1000) + 1 : 0);
    mix(soft, std::hash<std::string>{}(clock_));
    mix(soft, (uint64_t)(battery_ + 1) * 2 + (charging_ ? 1 : 0));
    bool fresh = g_.snap_ready() && hard == snap_hard_ && (soft == snap_soft_ || frame_ms_ - snap_ms_ < 500);
    if (fresh) return true;
    if (!g_.snap_begin(w_, h_)) return false;
    g_.fill(0, 0, w_, h_, th_->bg);
    if (from == 0) {
        draw_chat();
        draw_top();
        if (!home) draw_input();
        if (osk_h_ == 0) draw_status();
        if (side_visible()) draw_side();
    }
    for (size_t k = from; k < top; k++) draw_modal(modals_[k]);
    g_.fill(0, 0, w_, h_, 0x000000, 150);   // the top dialog's dimming
    g_.snap_end();
    snap_hard_ = hard;
    snap_soft_ = soft;
    snap_ms_ = frame_ms_;
    return true;
}

void App::draw_modal(Modal& m, bool dim) {
    if (m.kind == Kind::Code) {   // full screen, opaque
        draw_code();
        return;
    }
    // Dim what is behind; a tap outside closes.
    if (dim) g_.fill(0, 0, w_, h_, 0x000000, 150);
    add_hit(0, 0, w_, h_, [this] {
        if (osk_on() && !modals_.empty() && modals_.back().kind == Kind::Text) osk_event(OskEvent::Hide);
        else press(Btn::B);
    });
    scroll_areas_.clear();   // nothing behind a dialog scrolls
    switch (m.kind) {
        case Kind::List: draw_list(m.list); break;
        case Kind::Text: draw_text_modal(m.text); break;
        case Kind::Confirm: draw_confirm(m.confirm); break;
        case Kind::Help: draw_help(); break;
        case Kind::Doc: draw_doc(m.doc); break;
        case Kind::Code: break;
    }
}

std::vector<int> App::visible_items(const ListModal& l) const {
    std::vector<int> v;
    for (int i = 0; i < (int)l.items.size(); i++) {
        const ListItem& it = l.items[(size_t)i];
        if (!l.filter.empty()) {
            if (it.fixed()) continue;
            if (!icontains(it.label, l.filter) && !icontains(it.detail, l.filter) && !icontains(it.id, l.filter)) continue;
        }
        v.push_back(i);
    }
    // Drop headers with nothing under them.
    std::vector<int> out;
    for (size_t k = 0; k < v.size(); k++) {
        if (l.items[(size_t)v[k]].header && (k + 1 >= v.size() || l.items[(size_t)v[k + 1]].header)) continue;
        out.push_back(v[k]);
    }
    return out;
}

void App::list_move(ListModal& l, int delta, bool wrap) {
    auto vis = visible_items(l);
    std::vector<int> sel, selpos;   // selectable rows: item index, position in vis
    for (size_t k = 0; k < vis.size(); k++)
        if (!l.items[(size_t)vis[k]].fixed()) {
            sel.push_back(vis[k]);
            selpos.push_back((int)k);
        }
    if (sel.empty()) return;
    int pos = -1;
    for (size_t k = 0; k < sel.size(); k++)
        if (sel[k] == l.sel) pos = (int)k;
    l.reveal = true;
    // The selection was scrolled out of sight (touch, right stick): start
    // from what is on screen instead of jumping back to it.
    if (pos >= 0 && l.last_vis >= l.first_vis && (selpos[(size_t)pos] < l.first_vis || selpos[(size_t)pos] > l.last_vis)) {
        int pick = -1;
        for (size_t k = 0; k < sel.size(); k++) {
            if (selpos[k] < l.first_vis || selpos[k] > l.last_vis) continue;
            if (pick < 0 || delta < 0) pick = (int)k;   // first on screen going down, last going up
            if (delta > 0) break;
        }
        if (pick >= 0) {
            l.sel = sel[(size_t)pick];
            return;
        }
    }
    if (pos < 0) pos = 0;
    int np = pos + delta;
    if (std::abs(delta) == 1 && wrap) np = (np + (int)sel.size()) % (int)sel.size();   // wrap around
    else np = std::clamp(np, 0, (int)sel.size() - 1);
    l.sel = sel[(size_t)np];
}

static constexpr int kQrDialogW = 1180;

// The QR codes beside a list's rows: how big, and how wide their column is.
App::QrLayout App::qr_layout(const ListModal& l) {
    QrLayout q;
    q.text = l.qr ? l.qr() : "";
    q.n = q.text.empty() ? 0 : qr_modules(q.text);
    if (!q.n) return q;
    q.text2 = l.qr2 ? l.qr2() : "";
    q.n2 = q.text2.empty() ? 0 : qr_modules(q.text2);
    int lh = g_.line_h();
    // Two codes share the height, each with its caption; the space between
    // them keeps a camera from taking one for the other.
    q.cap_h = lh + 8;
    q.gap = lh / 2;
    q.mp = q.n2 ? (h_ - 40 - dlg_head() - lh / 3 - 2 * q.cap_h - q.gap) / (q.n + q.n2 + 16) : (h_ - 300) / (q.n + 8);
    q.mp = std::max(3, std::min(8, q.mp));
    q.px = (std::max(q.n, q.n2) + 8) * q.mp;
    // The column is as wide as what is written under the codes, which a
    // translation or a big font makes wider than the code itself.
    int pw = std::min(kQrDialogW, w_ - 60);
    int cap_w = std::max(g_.width(l.qr_caption, kBold), q.n2 ? g_.width(l.qr2_caption, kBold) : 0);
    q.col = std::max(q.px, std::min(cap_w + 2, pw * 45 / 100));
    q.rows_w = pw - 2 * dlg_pad() - q.col - 32;
    return q;
}

void App::draw_list(ListModal& l) {
    const Theme& th = *th_;
    int lh = g_.line_h();
    int row_h = l.icons ? 2 * lh + 18 : lh + 10;
    int icon_px = row_h - 12;
    int filter_h = lh + 10;
    auto vis = visible_items(l);
    // Keep the selection on a visible, selectable row.
    bool ok = false;
    for (int i : vis)
        if (i == l.sel && !l.items[(size_t)i].fixed()) ok = true;
    if (!ok) {
        for (int i : vis)
            if (!l.items[(size_t)i].fixed()) { l.sel = i; break; }
    }
    int rows = std::min<int>(std::max<int>(1, (int)vis.size()), (h_ - 260) / row_h);
    bool show_filter = !l.filter.empty() || (physical_kb() && l.items.size() > 8);
    if (l.side) rows = std::max(1, (h_ - dlg_head() - (show_filter ? filter_h : 0) - (16 + 2 * (lh + 6) + 12)) / row_h);
    const QrLayout qr = qr_layout(l);
    const int qr_n = qr.n, qr2_n = qr.n2, qr_mp = qr.mp, qr_px = qr.px, cap_h = qr.cap_h, qr_gap = qr.gap;
    // OpenCode's dialogs are 60 columns wide, or 88 ("large") when what
    // they list needs it; lists with pictures get more.
    int cw = g_.char_w();
    // Measuring every row each frame costs more than drawing the rows on
    // screen: measure again only when the items or the font change.
    size_t nk = l.items.size() * 1000003u + (size_t)g_.px();
    for (const auto& it : l.items) nk = nk * 31 + it.label.size() * 7 + it.detail.size() * 3 + it.badge.size() + (size_t)it.indent;
    if (l.need_w < 0 || l.need_key != nk) {
        l.need_w = 0;
        l.need_key = nk;
        for (const auto& it : l.items) {
            if (it.header) continue;
            int iw = g_.width(it.label, kBold) + (it.detail.empty() ? 0 : g_.width(it.detail) + 3 * cw) +
                     (it.badge.empty() ? 0 : g_.width(it.badge) + 2 * cw) + (it.has_color ? 2 * cw : 0) + it.indent * 2 * cw;
            l.need_w = std::max(l.need_w, iw);
        }
    }
    int need = qr_n || l.icons ? 0 : l.need_w;
    int list_w = std::clamp(need + 2 * dlg_pad() + 3 * cw, 60 * cw, 88 * cw);
    int pw = std::min(qr_n ? kQrDialogW : l.icons ? 940 : list_w, w_ - (qr_n ? 60 : 120));
    int ph = dlg_head() + (show_filter ? filter_h : 0) + rows * row_h + dlg_foot();
    if (qr2_n) ph = std::max(ph, dlg_head() + (qr_n + qr2_n + 16) * qr_mp + 2 * cap_h + qr_gap + lh / 3);
    else if (qr_n) ph = std::max(ph, dlg_head() + qr_px + lh + 24 + dlg_foot());
    int x, y;
    if (l.side) {
        // A full-height panel on the left, like VS Code's side bar.
        pw = std::min(560, std::max(420, w_ * 2 / 5));
        g_.fill(0, 0, pw, h_, th.panel);
        g_.fill(pw - 1, 0, 1, h_, th.border);
        add_hit(0, 0, pw, h_, [] {});   // taps on the panel don't close it
        g_.text(24, 16, l.title, th.text, kBold);
        int ew = hint_width(g_, "B", T("close"));
        hint(pw - ew - 8, 16, "B", T("close"), [this] { press(Btn::B); });
        x = 24;
        y = dlg_head();
    } else {
        panel(pw, ph, l.title, x, y);
    }
    int inner = pw - 2 * dlg_pad() - (qr_n ? qr.col + 32 : 0);
    if (qr_n) {
        int qx = x + inner + 32, qy = y;
        auto code = [&](int n, const std::string& text, const std::string& caption) {
            int px = (n + 8) * qr_mp;
            draw_qr(qx + (qr.col - px) / 2, qy, qr_mp, text);
            // Two codes: what each is for stands out.
            if (!caption.empty()) {
                int tw = g_.width(caption, qr2_n ? kBold : kRegular);
                g_.text(qx + std::max(0, (qr.col - tw) / 2), qy + px + (qr2_n ? 4 : 8), caption, qr2_n ? th.text : th.muted, qr2_n ? kBold : kRegular, qr.col);
            }
            qy += px + cap_h + qr_gap;
        };
        code(qr_n, qr.text, l.qr_caption);
        if (qr2_n) code(qr2_n, qr.text2, l.qr2_caption);
    }
    if (show_filter) {
        g_.fill(x, y, inner, filter_h - 4, th.element);
        int fx = g_.text(x + 10, y + 3, T("Search: "), th.muted);
        fx = g_.text(fx, y + 3, l.filter, th.text);
        if (physical_kb() && blink_on(frame_ms_)) g_.fill(fx + 1, y + 6, 2, lh - 6, th.primary);
        y += filter_h;
    }
    size_t mi = 0;
    for (size_t k = 0; k < modals_.size(); k++)
        if (&modals_[k].list == &l) mi = k;
    int view_h = rows * row_h;
    int total_h = (int)vis.size() * row_h;
    l.sc.set_max((float)(total_h - view_h));
    int pos = -1;
    for (size_t k = 0; k < vis.size(); k++)
        if (vis[k] == l.sel) pos = (int)k;
    if (l.reveal && pos >= 0) l.sc.reveal((float)(pos * row_h), (float)row_h, (float)view_h);
    l.reveal = false;
    if (vis.empty()) g_.text(x + 10, y + 5, T("Nothing matches."), th.muted, kItalic);
    int off = (int)std::floor(l.sc.pos);
    g_.clip(x - 6, y, inner + 12, view_h);
    for (int k = std::max(0, off / row_h); k < (int)vis.size(); k++) {
        int ry = y + k * row_h - off;
        if (ry >= y + view_h) break;
        if (ry + row_h <= y) continue;
        int idx = vis[(size_t)k];
        const ListItem& it = l.items[(size_t)idx];
        if (it.header) {
            g_.text(x + 4, ry + 8, it.label, th.primary, kBold);
            continue;
        }
        if (it.note) {
            int ny = l.icons ? ry + (row_h - lh) / 2 : ry + 4;
            int nx = g_.text(x + 12, ny, it.label, th.muted, kRegular, inner - 24);
            if (!it.detail.empty()) g_.text(nx + 12, ny, it.detail, it.has_color ? it.color : th.text, kBold, inner - (nx - x) - 24);
            continue;
        }
        bool sel = idx == l.sel;
        if (sel) {
            g_.fill(x - 6, ry, inner + 12, row_h - 2, th.element);
            g_.fill(x - 6, ry + 4, 3, row_h - 10, th.primary);
        }
        if (l.icons) {
            // The icon, then the name with its tag, and the detail under it.
            int ix = x + 12, iy = ry + 5;
            int pic = it.icon.empty() ? -1 : nro_icon(it.icon, icon_px);
            if (pic >= 0) {
                g_.image(pic, ix, iy);
            } else {
                g_.fill(ix, iy, icon_px, icon_px, blend(th.element, th.text, 0.12f));
                size_t i = 0;
                std::string first = it.label.empty() ? "?" : it.label.substr(0, (utf8_next(it.label, i), i));
                g_.text(ix + (icon_px - g_.width(first, kBold)) / 2, iy + (icon_px - lh) / 2, first, th.muted, kBold);
            }
            int tx = ix + icon_px + 16, top = ry + (row_h - 2 * lh - 4) / 2;
            int bw = it.badge.empty() ? 0 : g_.width(it.badge) + 12;
            int lx = g_.text(tx, top, it.label, sel ? th.text : blend(th.text, th.muted, 0.25f), kBold, inner - (tx - x) - bw - 24);
            if (bw) {
                g_.fill(lx + 10, top + 1, bw, lh, blend(th.success, th.bg, 0.78f));
                g_.text(lx + 16, top, it.badge, th.success, kBold);
            }
            if (!it.detail.empty()) g_.text(tx, top + lh + 4, it.detail, th.muted, kRegular, inner - (tx - x) - 16);
            int hy0 = std::max(ry, y), hy1 = std::min(ry + row_h - 2, y + view_h);
            if (hy1 > hy0)
                add_hit(x - 6, hy0, inner + 12, hy1 - hy0, [this, idx, mi] {
                    if (mi >= modals_.size() || modals_[mi].kind != Kind::List) return;
                    modals_[mi].list.sel = idx;
                    press(Btn::A);
                });
            continue;
        }
        int tx = x + 12 + it.indent * g_.char_w() * 2;
        if (it.has_color) {
            g_.fill(tx, ry + row_h / 2 - 5, 9, 9, it.color);
            tx += 20;
        } else if (l.side) {
            tx += 20;   // the tree lines up whether or not a file is marked
        }
        int lw0 = g_.width(it.label, sel ? kBold : kRegular);
        int dw = it.detail.empty() ? 0 : std::min(g_.width(it.detail), std::max(inner / 2, inner - (tx - x) - lw0 - 48));
        int bw = it.badge.empty() ? 0 : g_.width(it.badge) + 12;
        uint32_t lc = it.dim ? blend(th.muted, th.bg, 0.3f) : sel ? th.text : blend(th.text, th.muted, 0.25f);
        int lx = g_.text(tx, ry + 4, it.label, lc, sel ? kBold : kRegular,
                         inner - (tx - x) - dw - bw - 24);
        if (bw) {
            // A square tag, as OpenCode marks free models.
            g_.fill(lx + 10, ry + 5, bw, lh, blend(th.success, th.bg, 0.78f));
            g_.text(lx + 16, ry + 4, it.badge, th.success, kBold);
        }
        if (!it.detail.empty()) g_.text(x + inner - dw - 4, ry + 4, it.detail, th.muted, kRegular, dw);
        int hy0 = std::max(ry, y), hy1 = std::min(ry + row_h - 2, y + view_h);
        if (hy1 > hy0)
            add_hit(x - 6, hy0, inner + 12, hy1 - hy0, [this, idx, mi] {
                if (mi >= modals_.size() || modals_[mi].kind != Kind::List) return;
                modals_[mi].list.sel = idx;
                press(Btn::A);
            });
    }
    g_.unclip();
    int n = (int)vis.size();
    l.first_vis = std::clamp((std::max(0, off) + row_h - 1) / row_h, 0, std::max(0, n - 1));
    l.last_vis = std::clamp((off + view_h) / row_h - 1, -1, n - 1);
    add_scroll(x - 6, y, inner + 12, view_h, Area::List, mi);
    if (total_h > view_h) {
        int thumb = std::max(20, view_h * view_h / total_h);
        float f = std::clamp(l.sc.pos / std::max(1.0f, l.sc.max), 0.0f, 1.0f);
        g_.fill(x + inner + 10, y + (int)((view_h - thumb) * f), 3, thumb, th.border);
        std::string more = T("{0} of {1}", {std::to_string(l.first_vis + 1) + "–" + std::to_string(std::max(l.first_vis + 1, l.last_vis + 1)),
                                            std::to_string(n)});
        if (!l.side) g_.text(x + inner - g_.width(more), y + view_h + (l.side ? 6 : lh), more, th.muted);
    }
    int hy = y + rows * row_h + (l.side ? 6 : lh);   // after a blank row, as OpenCode's footer
    int hx = x;
    bool selectable = false;
    for (int i : vis)
        if (!l.items[(size_t)i].fixed()) selectable = true;
    // Button hints; in the side panel they wrap onto a second line.
    auto put = [&](const char* b, const std::string& label, Btn btn) {
        int w = hint_width(g_, b, label) - g_.char_w() * 3;
        if (l.side && hx > x && hx + w > x + inner) {
            hx = x;
            hy += lh + 6;
        }
        hx = hint(hx, hy, b, label, [this, btn] { press(btn); });
    };
    if (selectable) put("A", !l.a_label.empty() ? l.a_label : l.side ? T("Open") : T("Select"), Btn::A);
    if (l.on_x) put("X", l.x_label, Btn::X);
    if (l.on_y) put("Y", l.y_label, Btn::Y);
    if (l.on_plus) put("+", l.plus_label, Btn::Plus);
    if (!physical_kb() && (l.items.size() > 8 || l.side)) put("-", T("Search"), Btn::Minus);
}

void App::draw_text_modal(TextModal& t) {
    const Theme& th = *th_;
    int lh = g_.line_h();
    int pw = std::min(900, w_ - 120);
    const int in_w = pw - 2 * dlg_pad();
    // A title too long for its row (the agent's whole question) is written
    // out under a short one, as far as the keyboard leaves room for it.
    std::vector<Line> about;
    if (g_.width(t.title, kBold) > in_w - hint_width(g_, "B", T("close")) - 2 * g_.char_w()) {
        LayoutCtx ctx = layout_ctx(in_w);
        wrap(ctx, {Run{t.title, th.muted}}, Line{}, about);
        size_t room = osk_h_ > 0 ? (size_t)std::max(1, (h_ - osk_h_ - 40 - (dlg_head() + 12 + dlg_foot() + lh / 2)) / lh - 2) : 8;
        if (about.size() > room) {
            about.resize(room);
            about.back().runs.push_back(Run{" …", th.muted});
        }
    }
    const int about_h = about.empty() ? 0 : (int)about.size() * lh + lh / 2;
    int max_nl = osk_h_ > 0 ? std::max(2, (h_ - osk_h_ - 40 - about_h - (dlg_head() + 12 + dlg_foot())) / lh) : 10;
    max_nl = std::min(max_nl, 10);
    std::string shown = t.ed.text;
    if (t.secret) {
        shown.clear();
        size_t i = 0;
        while (i < t.ed.text.size()) { utf8_next(t.ed.text, i); shown += "*"; }
    }
    int inner = in_w;
    int nl = std::clamp((int)wrap_edit(g_, shown, inner - 20).size(), 1, max_nl);
    int ph = dlg_head() + about_h + nl * lh + 12 + dlg_foot();
    int x, y;
    panel(pw, ph, about.empty() ? t.title : T("Your answer"), x, y);
    for (size_t i = 0; i < about.size(); i++) draw_line(about[i], x, y + (int)i * lh, inner);
    y += about_h;
    g_.fill(x, y, inner, nl * lh + 12, th.element);
    draw_editor(t.ed, x + 10, y + 6, inner - 20, max_nl, blink_on(frame_ms_), t.secret, th.text);
    int hy = y + nl * lh + 12 + lh;
    int hx = x;
    if (osk_on()) {
        hx = hint(hx, hy, "ZR", T("ok"), [this] { key_enter(false); });
        hx = hint(hx, hy, "−", T("cancel"), [this] { osk_event(OskEvent::Hide); });
        if (t.multiline) hint(hx, hy, "⇧ ⏎", T("new line"));
    } else if (!physical_kb()) {
        hx = hint(hx, hy, "A", T("ok"), [this] { key_enter(false); });
        hint(hx, hy, "B", T("cancel"), [this] { press(Btn::B); });
    } else {
        hx = hint(hx, hy, "enter", T("ok"), [this] { key_enter(false); });
        hx = hint(hx, hy, "esc", T("cancel"), [this] { press(Btn::B); });
        if (t.multiline) hint(hx, hy, "shift+enter", T("new line"));
    }
}

void App::draw_confirm(ConfirmModal& c) {
    const Theme& th = *th_;
    int lh = g_.line_h();
    int pw = std::min(60 * g_.char_w(), w_ - 160);
    int inner = pw - 2 * dlg_pad();
    LayoutCtx ctx = layout_ctx(inner);
    std::vector<Line> tmp;
    wrap(ctx, inline_runs(c.body, th.text, th), Line{}, tmp);
    int ph = dlg_head() + (int)tmp.size() * lh + dlg_foot();
    int x, y;
    panel(pw, ph, c.title, x, y);
    for (const auto& l : tmp) {
        draw_line(l, x, y, inner);
        y += lh;
    }
    y += lh;
    int hx = x;
    hx = hint(hx, y, "A", T("Yes"), [this] { press(Btn::A); });
    hint(hx, y, "B", T("No"), [this] { press(Btn::B); });
}

void App::draw_help() {
    const Theme& th = *th_;
    int lh = g_.line_h();
    struct Row { const char* k; const char* v; };
    const Row rows[] = {
        {"A", T("Type a prompt (software keyboard) / select")},
        {"B  B", T("Stop the agent (press twice) / close dialogs")},
        {"X", T("Command palette")},
        {"Y", T("Sessions")},
        {"L / R", T("Switch agent (build ⇄ plan)")},
        {T("ZL / ZR"), T("Page up / page down")},
        {T("Stick / D-pad"), T("Scroll · ← → recall earlier prompts")},
        {"+", T("Menu & settings")},
        {"-", T("This help")},
        {T("Touch"), T("Tap anything, drag to scroll")},
        {T("Keyboard"), T("A type · B ⌫ · Y space · X ⇧ (twice: caps) · L R cursor")},
        {"", T("ZL suggestion · ZR send · + layout · − hide · hold A: accents")},
        {"", ""},
        {"@path", T("Attach a file to the prompt")},
        {"/command", T("Run a command (/new /undo /models /compact…)")},
        {"!command", T("Run a shell command on the console")},
        {T("Web UI"), T("Open the address shown at the top on a phone or PC")},
    };
    int pw = std::min(1100, w_ - 120);
    int kw = 0;
    for (const auto& r : rows) kw = std::max(kw, g_.width(r.k, kBold));
    kw += 30;
    std::vector<std::vector<Line>> texts;   // in lines: some languages take more room
    LayoutCtx ctx = layout_ctx(pw - 2 * dlg_pad() - kw);
    int n = 0;
    for (const auto& r : rows) {
        texts.emplace_back();
        wrap(ctx, {run(r.v, th.text)}, Line(), texts.back());
        if (texts.back().empty()) texts.back().emplace_back();
        n += (int)texts.back().size();
    }
    int ph = dlg_head() + n * lh + lh;
    int x, y;
    panel(pw, ph, T("Help · OpenCodeNX {0}", {std::string(kVersion)}), x, y);
    for (size_t i = 0; i < texts.size(); i++) {
        g_.text(x, y, rows[i].k, th.primary, kBold);
        for (const auto& l : texts[i]) {
            draw_line(l, x + kw, y, pw - 2 * dlg_pad() - kw);
            y += lh;
        }
    }
}

void App::draw_permission() {
    const Theme& th = *th_;
    int lh = g_.line_h();
    int pw = w_ - 64;
    if (perm_lines_id_ != perm_id_) {
        perm_lines_.clear();
        perm_lines_id_ = perm_id_;
        LayoutCtx ctx = layout_ctx(pw - 64);
        const Json& md = perm_.metadata;
        Line base;
        if (!md["diff"].str().empty()) diff(ctx, md["diff"].str(), base, perm_lines_);
        else if (perm_.tool == "shell" || !md["command"].str().empty()) {
            Line l;
            l.has_bg = true;
            l.bg = th.element;
            l.indent = 8;
            wrap(ctx, {run("$ ", th.muted, kBold), run(md["command"].str(), th.text)}, l, perm_lines_);
            if (!md["description"].str().empty()) plain(ctx, md["description"].str(), th.muted, base, perm_lines_);
        }
        for (const auto& r : perm_.resources) {
            if (r == "*" || (!md["diff"].str().empty() && perm_.resources.size() == 1)) continue;
            Line l;
            wrap(ctx, {run("▪ ", th.muted), run(r, th.text)}, l, perm_lines_);
        }
        bool place = false;
        for (const auto& r : perm_.resources)
            if (vfs::is_place(r)) place = true;
        if (place) {
            perm_lines_.push_back(Line{});
            plain(ctx, places_warning(), th.error, base, perm_lines_);
        }
        if (!perm_.always.empty() && !(perm_.always.size() == 1 && perm_.always[0] == "*")) {
            perm_lines_.push_back(Line{});
            wrap(ctx, {run(T("\"Always\" allows: "), th.muted, kItalic), run(join(perm_.always, ", "), th.muted)}, base, perm_lines_);
        }
    }
    int max_rows = std::max(3, (h_ - 300) / lh);
    int rows = std::min<int>(std::max<int>(1, (int)perm_lines_.size()), max_rows);
    int body_h = rows * lh;
    perm_sc_.set_max((float)((int)perm_lines_.size() * lh - body_h));
    int ph = 18 + lh + 10 + lh + 10 + rows * lh + 18 + lh + 20;
    int x = 32, y = h_ - status_h() - input_h_ - ph + 4;
    g_.fill(0, 0, w_, h_, 0x000000, 110);
    scroll_areas_.clear();
    bool system = perm_.metadata["system"].boolean(false);
    uint32_t accent = system ? th.error : th.warning;
    g_.fill(x, y, pw, ph, th.panel);
    g_.rect(x, y, pw, ph, accent);
    g_.fill(x, y + 8, 3, ph - 16, accent);
    int cx = x + 28, cy = y + 18;
    int tx = g_.text(cx, cy, system ? T("△ System data · backed up first") : T("△ Permission required"), accent, kBold);
    if (!perm_.session_id.empty() && perm_.session_id != sid_) g_.text(tx + 16, cy, T("(from a subagent)"), th.muted, kItalic);
    cy += lh + 10;
    std::string title = perm_.title.empty() ? perm_.tool + " " + perm_.action : perm_.title;
    g_.text(cx, cy, title, th.text, kBold, pw - 56);
    cy += lh + 10;
    int off = (int)std::floor(perm_sc_.pos);
    g_.clip(cx - 8, cy, pw - 48, body_h);
    for (int r = std::max(0, off / lh); r < (int)perm_lines_.size(); r++) {
        int ly = cy + r * lh - off;
        if (ly >= cy + body_h) break;
        draw_line(perm_lines_[(size_t)r], cx, ly, pw - 64);
    }
    g_.unclip();
    add_scroll(x, cy, pw, body_h, Area::Perm);
    if ((int)perm_lines_.size() > rows) {
        int shown = std::clamp((off + body_h) / lh, rows, (int)perm_lines_.size());
        std::string more = "▲▼ " + std::to_string(shown) + "/" + std::to_string(perm_lines_.size());
        g_.text(x + pw - 28 - g_.width(more), cy + rows * lh + 2, more, th.muted);
    }
    cy += rows * lh + 18;
    int hx = cx;
    hx = hint(hx, cy, "A", T("Allow once"), [this] { handle_permission(Btn::A); });
    hx = hint(hx, cy, "X", T("Allow always"), [this] { handle_permission(Btn::X); });
    hx = hint(hx, cy, "B", T("Reject"), [this] { handle_permission(Btn::B); });
    hint(hx, cy, "Y", T("Reject with a message"), [this] { handle_permission(Btn::Y); });
}

void App::draw_question() {
    const Theme& th = *th_;
    int lh = g_.line_h();
    const Json& qs = question_.questions;
    if (q_index_ >= qs.size()) return;
    const Json& q = qs[q_index_];
    bool multiple = q["multiple"].boolean(false);
    const Json& opts = q["options"];
    int pw = w_ - 64;
    LayoutCtx ctx = layout_ctx(pw - 64);
    std::vector<Line> qlines;
    wrap(ctx, inline_runs(q["question"].str(), th.text, th), Line{}, qlines);
    int n_opts = (int)opts.size() + 1;
    int row_h = lh + 8;
    int ph = 18 + lh + 10 + (int)qlines.size() * lh + 12 + n_opts * row_h + 14 + lh + 20;
    // A description that doesn't fit beside its answer goes under it, on up
    // to three rows, while the box still fits on the screen.
    const int mark_w = 4 * g_.char_w();
    std::vector<std::vector<Line>> below((size_t)n_opts);
    for (size_t i = 0; i < opts.size(); i++) {
        std::string label = opts[i]["label"].str(), desc = opts[i]["description"].str();
        if (desc.empty() || g_.width(label, kBold) + 16 + g_.width(desc) <= pw - 64 - mark_w - 24) continue;
        std::vector<Line> dl;
        wrap(layout_ctx(pw - 80 - mark_w), {Run{desc, th.muted}}, Line{}, dl);
        if (dl.size() > 3) {
            dl.resize(3);
            dl.back().runs.push_back(Run{" …", th.muted});
        }
        int more = (int)dl.size() * lh;
        if (ph + more > h_ - status_h() - input_h_ - 12) continue;
        ph += more;
        below[i] = std::move(dl);
    }
    int x = 32, y = h_ - status_h() - input_h_ - ph + 4;
    g_.fill(0, 0, w_, h_, 0x000000, 110);
    scroll_areas_.clear();
    g_.fill(x, y, pw, ph, th.panel);
    g_.rect(x, y, pw, ph, th.secondary);
    g_.fill(x, y + 8, 3, ph - 16, th.secondary);
    int cx = x + 28, cy = y + 18;
    std::string head = "? " + q["header"].str(T("Question"));
    if (qs.size() > 1) head += "  (" + std::to_string(q_index_ + 1) + "/" + std::to_string(qs.size()) + ")";
    g_.text(cx, cy, head, th.secondary, kBold);
    cy += lh + 10;
    for (const auto& l : qlines) {
        draw_line(l, cx, cy, pw - 64);
        cy += lh;
    }
    cy += 12;
    for (int i = 0; i < n_opts; i++) {
        bool custom = i == n_opts - 1;
        std::string label = custom ? T("Type your own answer…") : opts[(size_t)i]["label"].str();
        std::string desc = custom ? "" : opts[(size_t)i]["description"].str();
        bool sel = i == q_sel_;
        bool checked = !custom && std::find(q_selected_.begin(), q_selected_.end(), label) != q_selected_.end();
        const std::vector<Line>& under = below[(size_t)i];
        const int opt_h = row_h + (int)under.size() * lh;
        if (!under.empty()) desc.clear();
        if (sel) g_.fill(cx - 8, cy, pw - 48, opt_h - 2, th.element);
        std::string mark = custom ? "✎ " : multiple ? (checked ? "■ " : "□ ") : (sel ? "■ " : "□ ");
        if (custom) mark = "› ";
        int tx = g_.text(cx + 4, cy + 3, mark, sel ? th.secondary : th.muted);
        tx = g_.text(tx, cy + 3, label, sel ? th.text : blend(th.text, th.muted, 0.3f), sel ? kBold : kRegular);
        if (!desc.empty()) g_.text(tx + 16, cy + 3, desc, th.muted, kRegular, pw - 64 - (tx - cx) - 24);
        for (size_t k = 0; k < under.size(); k++) draw_line(under[k], cx + 4 + g_.width("□ "), cy + 3 + (int)(k + 1) * lh, pw - 80 - mark_w);
        add_hit(cx - 8, cy, pw - 48, opt_h - 2, [this, i] {
            q_sel_ = i;
            handle_question(Btn::A);
        });
        cy += opt_h;
    }
    cy += 14;
    int hx = cx;
    hx = hint(hx, cy, "A", multiple ? T("Toggle") : T("Choose"), [this] { handle_question(Btn::A); });
    if (multiple) hx = hint(hx, cy, "+", T("Submit"), [this] { handle_question(Btn::Plus); });
    hint(hx, cy, "B", T("Dismiss"), [this] { handle_question(Btn::B); });
}

void App::draw_toasts() {
    const Theme& th = *th_;
    std::lock_guard<std::mutex> lk(toast_mu_);
    int lh = g_.line_h();
    int y = h_ - status_h() - input_h_ - 12;
    for (auto it = toasts_.rbegin(); it != toasts_.rend(); ++it) {
        // At most 60 characters wide, as in OpenCode, on as many rows as it takes.
        LayoutCtx ctx = layout_ctx(std::min(60 * g_.char_w(), w_ * 3 / 5));
        std::vector<Line> lines;
        wrap(ctx, {run(it->msg, th.text)}, Line{}, lines);
        int tw = 0;
        for (const auto& l : lines) {
            int lw = 0;
            for (const auto& r : l.runs) lw += g_.width(r.text);
            tw = std::max(tw, lw);
        }
        int bw = tw + 36, bh = lh * std::max(1, (int)lines.size()) + 16;
        y -= bh;
        int x = w_ - bw - 20;
        g_.fill(x, y, bw, bh, th.element);
        g_.fill(x, y, 3, bh, it->color);
        int ty = y + 8;
        for (const auto& l : lines) {
            int tx = x + 20;
            for (const auto& r : l.runs) {
                g_.text(tx, ty, r.text, th.text);
                tx += g_.width(r.text);
            }
            ty += lh;
        }
        y -= 8;
    }
}

// ─── Input ───────────────────────────────────────────────────────────────────

bool App::typing() const {
    if (perm_up() || question_up()) return false;
    if (!modals_.empty()) {
        Kind k = modals_.back().kind;
        if (k == Kind::Code) return osk_on() || physical_kb();
        return k == Kind::Text || (k == Kind::List && physical_kb());
    }
    return physical_kb() || osk_on();
}

void App::press(Btn b) {
    dirty_ = true;
    int lh = g_.line_h();
    if (perm_up()) { handle_permission(b); return; }
    if (question_up()) { handle_question(b); return; }
    if (osk_on() && osk_.press(b, target(), frame_ms_ ? frame_ms_ : now_ms())) return;
    if (!modals_.empty()) {
        Modal& m = modals_.back();
        switch (m.kind) {
            case Kind::Help:
                modals_.pop_back();
                return;
            case Kind::Doc:
                if (b == Btn::Up || b == Btn::Down) m.doc.sc.by((b == Btn::Up ? -3.0f : 3.0f) * (float)lh);
                else if (b == Btn::ZL || b == Btn::ZR) m.doc.sc.by((b == Btn::ZL ? -1.0f : 1.0f) * (float)h_ / 2);
                else if (b == Btn::A || b == Btn::B) modals_.pop_back();
                return;
            case Kind::Code:
                code_press(b);
                return;
            case Kind::Confirm:
                if (b == Btn::A) {
                    auto fn = m.confirm.yes;
                    modals_.pop_back();
                    if (fn) fn();
                } else if (b == Btn::B) {
                    modals_.pop_back();
                }
                return;
            case Kind::Text:
                if (b == Btn::B) {
                    modals_.pop_back();
                    if (osk_.shown() && !osk_prompt_) osk_.hide();
                } else if (b == Btn::A) key_enter(false);
                return;
            case Kind::List: {
                ListModal& l = m.list;
                switch (b) {
                    case Btn::Up: list_move(l, -1); break;
                    case Btn::Down: list_move(l, 1); break;
                    case Btn::Left:
                    case Btn::ZL: list_move(l, -8); break;
                    case Btn::Right:
                    case Btn::ZR: list_move(l, 8); break;
                    case Btn::B:
                        if (!l.filter.empty()) l.filter.clear();
                        else modals_.pop_back();
                        break;
                    case Btn::A: {
                        if (l.sel < 0 || l.sel >= (int)l.items.size() || l.items[(size_t)l.sel].fixed()) break;
                        auto vis = visible_items(l);
                        if (std::find(vis.begin(), vis.end(), l.sel) == vis.end()) break;
                        auto fn = l.on_pick;
                        ListItem it = l.items[(size_t)l.sel];
                        if (l.close_on_pick) modals_.pop_back();
                        if (fn) fn(it);
                        break;
                    }
                    case Btn::X:
                    case Btn::Y: {
                        auto fn = b == Btn::X ? l.on_x : l.on_y;
                        if (!fn || l.sel < 0 || l.sel >= (int)l.items.size()) break;
                        ListItem it = l.items[(size_t)l.sel];
                        fn(it);
                        break;
                    }
                    case Btn::Minus:
                        if (!physical_kb()) {
                            size_t idx = modals_.size() - 1;
                            std::string cur = l.filter;
                            ask_text(T("Search"), cur, false, [this, idx](const std::string& t) {
                                if (idx < modals_.size() && modals_[idx].kind == Kind::List) modals_[idx].list.filter = trim(t);
                            });
                        }
                        break;
                    case Btn::Plus:
                        if (l.tag == "settings") modals_.pop_back();
                        else if (l.on_plus) {
                            auto fn = l.on_plus;
                            fn();
                        }
                        break;
                    default: break;
                }
                return;
            }
        }
        return;
    }
    if (find_on_ && find_press(b)) return;
    switch (b) {
        case Btn::A: edit_prompt(); break;
        case Btn::B:
            if (side_visible() && !side_beside()) { toggle_side(); break; }
            if (busy_) {
                if (frame_ms_ - last_b_ < 2000) {
                    eng_.abort(sid_);
                    toast(T("Stopping…"), th_->warning);
                    last_b_ = 0;
                } else {
                    last_b_ = frame_ms_;
                    toast(T("Press B again to stop the agent"), th_->warning);
                }
            }
            break;
        case Btn::X: open_palette(); break;
        case Btn::Y: open_sessions(); break;
        case Btn::L: cycle_agent(-1); break;
        case Btn::R: cycle_agent(1); break;
        case Btn::ZL: scroll_by(-(float)(chat_h_ - lh * 2)); break;
        case Btn::ZR: scroll_by((float)(chat_h_ - lh * 2)); break;
        case Btn::Up: scroll_by(-(float)lh * 3); break;
        case Btn::Down: scroll_by((float)lh * 3); break;
        case Btn::Left:
        case Btn::Right: {
            if (history_.empty()) break;
            int n = (int)history_.size();
            if (b == Btn::Left) history_pos_ = history_pos_ < 0 ? n - 1 : std::max(0, history_pos_ - 1);
            else history_pos_ = history_pos_ < 0 ? -1 : history_pos_ + 1;
            if (history_pos_ >= n) history_pos_ = -1;
            in_.set(history_pos_ < 0 ? "" : history_[(size_t)history_pos_]);
            break;
        }
        case Btn::Plus: open_settings(); break;
        case Btn::Minus: open_help(); break;
    }
}

void App::scroll_by(float px) {
    dirty_ = true;
    if (perm_up()) { perm_sc_.by(px); return; }
    if (question_up()) return;
    if (!modals_.empty()) {
        if (modals_.back().kind == Kind::List) modals_.back().list.sc.by(px);
        if (modals_.back().kind == Kind::Code && !tabs_.empty()) tabs_[tab_].sc.by(px);
        if (modals_.back().kind == Kind::Doc) modals_.back().doc.sc.by(px);
        return;
    }
    chat_sc_.by(px);
    after_chat_scroll();
}

void App::after_chat_scroll() { follow_ = chat_sc_.pos >= chat_sc_.max - 1.0f; }

void App::add_scroll(int x, int y, int w, int h, Area area, size_t modal) {
    scroll_areas_.push_back({SDL_Rect{x, y, w, h}, area, modal});
}

Scroller* App::scroller(Area area, size_t modal) {
    switch (area) {
        case Area::Chat: return &chat_sc_;
        case Area::Perm: return perm_id_.empty() ? nullptr : &perm_sc_;
        case Area::List: return modal < modals_.size() && modals_[modal].kind == Kind::List ? &modals_[modal].list.sc : nullptr;
        case Area::Doc: return modal < modals_.size() && modals_[modal].kind == Kind::Doc ? &modals_[modal].doc.sc : nullptr;
        case Area::Code: return tabs_.empty() ? nullptr : &tabs_[std::min(tab_, tabs_.size() - 1)].sc;
    }
    return nullptr;
}

bool App::animating() const {
    if (chat_sc_.moving() || perm_sc_.moving()) return true;
    if (osk_on() && osk_.animating(frame_ms_)) return true;
    if (!modals_.empty() && modals_.back().kind == Kind::Code && !tabs_.empty() && tabs_[std::min(tab_, tabs_.size() - 1)].sc.moving())
        return true;
    if (!modals_.empty() && modals_.back().kind == Kind::Doc) return modals_.back().doc.sc.moving();
    return !modals_.empty() && modals_.back().kind == Kind::List && modals_.back().list.sc.moving();
}

void App::sticks(float lx, float ly, float rx, float ry) {
    (void)rx;
    int64_t now = now_ms();
    float dt = stick_ms_ ? std::min(0.1f, (float)(now - stick_ms_) / 1000.0f) : 0.0f;
    stick_ms_ = now;
    // Stick up is positive; scrolling up is negative pixels.
    if (perm_up()) {
        lstep_.update(0, now);
        float v = stick_speed(std::fabs(ry) > std::fabs(ly) ? ry : ly, 1400.0f);
        if (v != 0.0f) {
            perm_sc_.by(-v * dt);
            dirty_ = true;
        }
        return;
    }
    if (question_up()) {
        int st = lstep_.update(ly, now);
        if (st) handle_question(st > 0 ? Btn::Up : Btn::Down);
        return;
    }
    if (osk_on() && osk_.dual()) {
        lstep_.update(0, now);
        uint64_t before = osk_.state_key();
        osk_.sticks(lx, ly, rx, ry);
        if (osk_.state_key() != before) dirty_ = true;
        return;
    }
    if (osk_on() && osk_.moving()) {
        lstep_.update(0, now);
        float vx = stick_speed(rx, 900.0f), vy = stick_speed(ry, 900.0f);
        if (vx != 0.0f || vy != 0.0f) {
            osk_.nudge(vx * dt, -vy * dt);
            dirty_ = true;
        }
        return;
    }
    if (osk_on()) {
        // Left stick: the highlight, like the d-pad. Right stick: the chat.
        bool horiz = std::fabs(lx) > std::fabs(ly);
        int st = lstep_.update(horiz ? lx : ly, now);
        if (st) osk_.press(horiz ? (st > 0 ? Btn::Right : Btn::Left) : (st > 0 ? Btn::Up : Btn::Down), target(), now);
        if (st) dirty_ = true;
        if (!modals_.empty() && modals_.back().kind == Kind::Code && !tabs_.empty()) {
            // Right stick: the cursor in the code.
            bool rh = std::fabs(rx) > std::fabs(ry);
            int rs = rstep_.update(rh ? rx : ry, now);
            if (rs) {
                kb::Editor& e = tabs_[tab_].ed;
                if (rh) rs > 0 ? e.right() : e.left();
                else rs > 0 ? e.up() : e.down();
                tabs_[tab_].reveal = true;
                dirty_ = true;
            }
        }
        if (modals_.empty()) {
            float v = stick_speed(ry, 1800.0f);
            if (v != 0.0f) {
                chat_sc_.by(-v * dt);
                after_chat_scroll();
                dirty_ = true;
            }
        }
        return;
    }
    if (!modals_.empty() && modals_.back().kind == Kind::Code && !tabs_.empty()) {
        // Left stick: the cursor, like the d-pad. Right stick: scrolls.
        CodeTab& t = tabs_[std::min(tab_, tabs_.size() - 1)];
        bool horiz = std::fabs(lx) > std::fabs(ly);
        int st = lstep_.update(horiz ? lx : ly, now);
        if (st) {
            if (horiz) st > 0 ? t.ed.right() : t.ed.left();
            else st > 0 ? t.ed.up() : t.ed.down();
            t.reveal = true;
            dirty_ = true;
        }
        float v = stick_speed(ry, 1800.0f);
        if (v != 0.0f) {
            t.sc.by(-v * dt);
            dirty_ = true;
        }
        return;
    }
    if (!modals_.empty()) {
        Modal& m = modals_.back();
        if (m.kind == Kind::Doc) {
            float v = stick_speed(std::fabs(ry) > std::fabs(ly) ? ry : ly, 1600.0f);
            if (v != 0.0f) {
                m.doc.sc.by(-v * dt);
                dirty_ = true;
            }
        }
        if (m.kind != Kind::List) {
            lstep_.update(0, now);
            return;
        }
        // Left stick: the highlight, like the d-pad. Right stick: the list.
        int st = lstep_.update(ly, now);
        if (st) {
            list_move(m.list, st > 0 ? -1 : 1, !lstep_.repeat);
            dirty_ = true;
        }
        float v = stick_speed(ry, 1600.0f);
        if (v != 0.0f) {
            m.list.sc.by(-v * dt);
            dirty_ = true;
        }
        return;
    }
    lstep_.update(0, now);
    float v = stick_speed(std::fabs(ry) > std::fabs(ly) ? ry : ly, 1800.0f);
    if (v != 0.0f) {
        chat_sc_.by(-v * dt);
        after_chat_scroll();
        dirty_ = true;
    }
}

void App::touch_down(int x, int y) {
    dirty_ = true;
    osk_touch_ = false;
    if (osk_on() && osk_.touch_down(x, y, target(), now_ms())) {
        osk_touch_ = true;
        touch_on_ = false;
        return;
    }
    touch_on_ = true;
    touch_drag_ = false;
    touch_caught_ = false;
    touch_x0_ = x;
    touch_y0_ = y;
    touch_ly_ = y;
    touch_vt_.reset(now_ms());
    touch_has_area_ = false;
    for (auto it = scroll_areas_.rbegin(); it != scroll_areas_.rend(); ++it) {
        const SDL_Rect& r = it->rc;
        if (x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h) {
            touch_has_area_ = true;
            touch_area_ = it->area;
            touch_modal_ = it->modal;
            if (Scroller* s = scroller(touch_area_, touch_modal_)) touch_caught_ = s->grab();
            break;
        }
    }
}

void App::touch_move(int x, int y) {
    if (osk_touch_) {
        if (osk_on()) osk_.touch_move(x, y, target(), now_ms());
        dirty_ = true;
        return;
    }
    if (!touch_on_) return;
    int64_t now = now_ms();
    if (!touch_drag_ && (std::abs(y - touch_y0_) > 8 || std::abs(x - touch_x0_) > 8)) {
        touch_drag_ = true;
        touch_ly_ = y;   // follow from here, without a jump
        touch_vt_.reset(now);
    }
    if (touch_drag_) {
        float dy = (float)(y - touch_ly_);
        touch_vt_.add(dy, now);
        if (Scroller* s = touch_has_area_ ? scroller(touch_area_, touch_modal_) : nullptr) {
            s->drag(dy);
            if (touch_area_ == Area::Chat) follow_ = false;
            dirty_ = true;
        }
    }
    touch_ly_ = y;
}

void App::touch_up(int x, int y) {
    if (osk_touch_) {
        osk_touch_ = false;
        if (osk_on()) osk_.touch_up(x, y, target(), now_ms());
        dirty_ = true;
        return;
    }
    if (!touch_on_) return;
    touch_on_ = false;
    dirty_ = true;
    Scroller* s = touch_has_area_ ? scroller(touch_area_, touch_modal_) : nullptr;
    if (touch_drag_) {
        if (s) s->release(touch_vt_.at_release(now_ms()));
    } else {
        if (s) s->held = false;
        if (!touch_caught_) tap(touch_x0_, touch_y0_);   // catching a flick is not a tap
    }
    if (s && touch_area_ == Area::Chat && !s->moving()) after_chat_scroll();
}

void App::tap(int x, int y) {
    dirty_ = true;
    if (osk_on() && osk_.contains(x, y)) {
        int64_t now = now_ms();
        if (osk_.touch_down(x, y, target(), now)) osk_.touch_up(x, y, target(), now);
        return;
    }
    tap_x_ = x;
    tap_y_ = y;
    for (auto it = hits_.rbegin(); it != hits_.rend(); ++it) {
        const SDL_Rect& r = it->rc;
        if (x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h) {
            auto fn = it->fn;   // the handler may rebuild hits_
            tapping_ = true;
            if (fn) fn();
            tapping_ = false;
            return;
        }
    }
}

void App::text_input(const std::string& s) {
    dirty_ = true;
    if (perm_up() || question_up()) return;
    if (!modals_.empty()) {
        Modal& m = modals_.back();
        if (m.kind == Kind::Text) m.text.ed.insert(s);
        else if (m.kind == Kind::Code) {
            if (!tabs_.empty() && !tabs_[tab_].readonly) {
                tabs_[tab_].ed.insert(s);
                tabs_[tab_].reveal = true;
            }
        } else if (m.kind == Kind::List) {
            m.list.filter += s;
            m.list.sc.to(0);
            m.list.reveal = true;
        }
        return;
    }
    if (find_on_) {
        chat_find_ += s;
        find_again();
        find_move(0);
        return;
    }
    in_.insert(s);
    history_pos_ = -1;
}

void App::paste(const std::string& s) { text_input(s); }

void App::key_backspace() {
    dirty_ = true;
    if (!modals_.empty()) {
        Modal& m = modals_.back();
        if (m.kind == Kind::Text) m.text.ed.backspace();
        else if (m.kind == Kind::Code) {
            if (!tabs_.empty() && !tabs_[tab_].readonly) {
                tabs_[tab_].ed.backspace();
                tabs_[tab_].reveal = true;
            }
        } else if (m.kind == Kind::List) pop_utf8(m.list.filter);
        return;
    }
    if (find_on_) {
        pop_utf8(chat_find_);
        find_again();
        find_move(0);
        return;
    }
    in_.backspace();
}

bool App::key_edit(int what, bool shift, bool word) {
    if (!typing() || perm_up() || question_up()) return false;
    bool code = !modals_.empty() && modals_.back().kind == Kind::Code && !tabs_.empty();
    if (!modals_.empty() && modals_.back().kind != Kind::Text && !code) return false;
    if (!code && what >= 8) return false;
    dirty_ = true;
    kb::Editor& e = target();
    if (code) {
        tabs_[tab_].reveal = true;
        if (tabs_[tab_].readonly && (what == 4 || what == 5 || what == 6 || what == 9)) return true;
    }
    switch (what) {
        case 8: save_tab(tab_); break;
        case 9: e.insert(tabs_[tab_].indent); break;
        case 10: e.up(shift); break;
        case 11: e.down(shift); break;
        case 0: word ? e.word_left(shift) : e.left(shift); break;
        case 1: word ? e.word_right(shift) : e.right(shift); break;
        case 2: e.home(shift); break;
        case 3: e.end(shift); break;
        case 4: e.del(); break;
        case 5: e.undo(); break;
        case 6: e.redo(); break;
        case 7: e.select_all(); break;
        default: return false;
    }
    return true;
}

void App::key_enter(bool shift) {
    dirty_ = true;
    if (perm_up()) return;   // never approve by accident
    if (question_up()) { handle_question(Btn::A); return; }
    if (!modals_.empty()) {
        Modal& m = modals_.back();
        if (m.kind == Kind::Code) {
            code_newline();
            return;
        }
        if (m.kind == Kind::Text) {
            if (shift && m.text.multiline) { m.text.ed.insert("\n"); return; }
            auto fn = m.text.done;
            std::string t = m.text.ed.text;
            modals_.pop_back();
            if (osk_.shown()) {
                if (osk_prompt_) show_osk();
                else osk_.hide();
            }
            if (fn) fn(t);
            return;
        }
        press(Btn::A);
        return;
    }
    if (find_on_) { find_move(shift ? -1 : 1); return; }
    if (shift) { in_.insert("\n"); return; }
    if (!trim(in_.text).empty()) send(in_.text);
}

void App::handle_permission(Btn b) {
    std::string id = perm_id_;
    switch (b) {
        case Btn::A: eng_.reply_permission(id, "once"); perm_id_.clear(); break;
        case Btn::X: eng_.reply_permission(id, "always"); perm_id_.clear(); break;
        case Btn::B: eng_.reply_permission(id, "reject"); perm_id_.clear(); break;
        case Btn::Y:
            ask_reply(id, T("Tell the agent what to do instead"), [this, id](const std::string& t) {
                eng_.reply_permission(id, "reject", trim(t));
                if (perm_id_ == id) perm_id_.clear();
            });
            break;
        case Btn::Up: perm_sc_.by(-3.0f * (float)g_.line_h()); break;
        case Btn::Down: perm_sc_.by(3.0f * (float)g_.line_h()); break;
        case Btn::ZL: perm_sc_.by(-12.0f * (float)g_.line_h()); break;
        case Btn::ZR: perm_sc_.by(12.0f * (float)g_.line_h()); break;
        default: break;
    }
}

void App::handle_question(Btn b) {
    const Json& qs = question_.questions;
    if (q_index_ >= qs.size()) return;
    const Json& q = qs[q_index_];
    bool multiple = q["multiple"].boolean(false);
    int n_opts = (int)q["options"].size() + 1;
    std::string id = question_id_;
    auto answer = [this, id](const std::vector<std::string>& sel) {
        if (question_id_ != id) return;
        Json a = Json::array();
        for (const auto& s : sel) a.push_back(s);
        q_answers_.push_back(a);
        q_index_++;
        q_sel_ = 0;
        q_selected_.clear();
        if (q_index_ >= question_.questions.size()) {
            eng_.reply_question(id, q_answers_);
            question_id_.clear();
        }
    };
    switch (b) {
        case Btn::Up: q_sel_ = (q_sel_ - 1 + n_opts) % n_opts; break;
        case Btn::Down: q_sel_ = (q_sel_ + 1) % n_opts; break;
        case Btn::A: {
            if (q_sel_ == n_opts - 1) {
                ask_reply(id, q["question"].str(T("Your answer")), [answer](const std::string& t) {
                    if (!trim(t).empty()) answer({trim(t)});
                });
                break;
            }
            std::string label = q["options"][(size_t)q_sel_]["label"].str();
            if (multiple) {
                auto it = std::find(q_selected_.begin(), q_selected_.end(), label);
                if (it == q_selected_.end()) q_selected_.push_back(label);
                else q_selected_.erase(it);
            } else {
                answer({label});
            }
            break;
        }
        case Btn::Plus:
        case Btn::X:
            if (multiple) answer(q_selected_);
            break;
        case Btn::B:
            eng_.reject_question(id);
            question_id_.clear();
            break;
        default: break;
    }
}

// The agent's prompts take the buttons and hide the keyboard, except while
// their own text box is on top: that one is typed in, the prompt waits.
bool App::replying(const std::string& id) const {
    return !id.empty() && !modals_.empty() && modals_.back().kind == Kind::Text && modals_.back().text.reply_to == id;
}
bool App::perm_up() const { return !perm_id_.empty() && !replying(perm_id_); }
bool App::question_up() const { return !question_id_.empty() && !replying(question_id_); }

void App::ask_reply(const std::string& id, const std::string& title, TextCallback done) {
    size_t n = modals_.size();
    ask_text(title, "", true, std::move(done));
    if (modals_.size() > n) modals_.back().text.reply_to = id;   // not the system's keyboard, which has answered already
}

// The prompt is gone (answered from a phone, or the turn was stopped): so
// is the box its answer was being typed in.
void App::close_reply(const std::string& id) {
    if (!replying(id)) return;
    modals_.pop_back();
    if (osk_.shown() && !osk_prompt_) osk_.hide();
}

// ─── Actions ─────────────────────────────────────────────────────────────────

void App::ask_text(const std::string& title, const std::string& initial, bool multiline, TextCallback done, bool secret) {
    if (system_kb()) {
        std::string out;
        if (keyboard_(title, initial, multiline, secret, out)) done(out);
        return;
    }
    Modal m;
    m.kind = Kind::Text;
    m.text.title = title;
    m.text.ed.set(initial);
    m.text.multiline = multiline;
    m.text.secret = secret;
    m.text.done = std::move(done);
    modals_.push_back(std::move(m));
    if (osk_allowed_ && !system_kb()) {
        osk_prompt_ = osk_.shown() && (modals_.size() == 1 || modals_[modals_.size() - 2].kind == Kind::Code);
        osk_.enter_label = T("ok");
        osk_.autocap = false;
        osk_.multiline = multiline;
        osk_.show(!tapping_);
    }
}

// A browser on the network asks to use OpenCodeNX (and this console): the
// person here allows it or not, and it signs in with no code to type.
void App::show_ask() {
    Server::Ask a;
    if (!server_->next_ask(a)) return;
    ListModal l;
    l.title = T("Allow a new device?");
    l.tag = "ask:" + a.id;
    ListItem who;
    who.note = true;
    who.label = T("\u201c{0}\u201d wants to use OpenCodeNX from its browser: your chats, your files and this console.",
                  {a.ip.empty() ? a.name : a.name + " (" + a.ip + ")"});
    ListItem yes, no;
    yes.id = "allow";
    yes.label = T("Allow");
    yes.detail = T("it stays signed in (+ › Phone & PC lists it)");
    no.id = "deny";
    no.label = T("Don't allow");
    l.items = {who, yes, no};
    std::string id = a.id;
    l.on_pick = [this, id](const ListItem& it) {
        server_->answer_ask(id, it.id == "allow");
        toast(it.id == "allow" ? T("Allowed") : T("Not allowed"), it.id == "allow" ? th_->success : th_->muted);
    };
    // Gone (answered elsewhere, or too old): the question goes away.
    l.tick = [this, id] {
        if (!server_->ask_waiting(id) && !modals_.empty() && modals_.back().list.tag == "ask:" + id) modals_.pop_back();
    };
    push_list(std::move(l));
    platform::haptic_notify();
    dirty_ = true;
}

void App::confirm(const std::string& title, const std::string& body, std::function<void()> yes) {
    Modal m;
    m.kind = Kind::Confirm;
    m.confirm.title = title;
    m.confirm.body = body;
    m.confirm.yes = std::move(yes);
    modals_.push_back(std::move(m));
}

void App::push_list(ListModal l) {
    // A long note goes on over the next rows: a translation can be longer
    // than the panel, where the English fits.
    int note_w = l.side ? std::min(560, std::max(420, w_ * 2 / 5)) - 48 : 84 * g_.char_w();
    if (l.qr && !l.side) {
        QrLayout q = qr_layout(l);
        if (q.n) note_w = q.rows_w - 24;
        // What a note says after its label (an address, a command to type)
        // goes on a row of its own when both don't fit on one.
        for (size_t i = 0; q.n && i < l.items.size(); i++) {
            ListItem& it = l.items[i];
            if (!it.note || it.label.empty() || it.detail.empty()) continue;
            if (g_.width(it.label) + 12 + g_.width(it.detail, kBold) <= note_w) continue;
            ListItem rest = it;
            rest.label.clear();
            it.detail.clear();
            if (l.sel > (int)i) l.sel++;
            l.items.insert(l.items.begin() + (long)i + 1, rest);
        }
    }
    for (size_t i = 0; i < l.items.size(); i++) {
        if (!l.items[i].note || !l.items[i].detail.empty() || g_.width(l.items[i].label) <= note_w) continue;
        LayoutCtx ctx = layout_ctx(note_w);
        std::vector<Line> lines;
        wrap(ctx, {run(l.items[i].label, th_->text)}, Line{}, lines);
        std::vector<ListItem> parts;
        for (const auto& line : lines) {
            parts.push_back(l.items[i]);
            parts.back().label.clear();
            for (const auto& r : line.runs) parts.back().label += r.text;
        }
        if (parts.size() < 2) continue;
        if (l.sel > (int)i) l.sel += (int)parts.size() - 1;
        l.items.erase(l.items.begin() + (long)i);
        l.items.insert(l.items.begin() + (long)i, parts.begin(), parts.end());
        i += parts.size() - 1;
    }
    if (!modals_.empty() && modals_.back().kind == Kind::List && !l.tag.empty() && modals_.back().list.tag == l.tag) {
        ListModal& cur = modals_.back().list;
        l.sel = cur.sel;
        l.sc = cur.sc;
        l.reveal = false;
        l.filter = cur.filter;
        cur = std::move(l);
        dirty_ = true;
        return;
    }
    // Select the first selectable row (or a pre-selected one).
    if (l.sel <= 0 || l.sel >= (int)l.items.size() || l.items[(size_t)l.sel].fixed()) {
        l.sel = 0;
        for (size_t i = 0; i < l.items.size(); i++)
            if (!l.items[i].fixed()) { l.sel = (int)i; break; }
    }
    Modal m;
    m.kind = Kind::List;
    m.list = std::move(l);
    modals_.push_back(std::move(m));
    dirty_ = true;
}

void App::open(const std::string& what) {
    if (what == "palette") open_palette();
    else if (what == "sessions") open_sessions();
    else if (what == "models") open_models();
    else if (what == "agents") open_agents();
    else if (what == "settings") open_settings();
    else if (what == "themes") open_themes();
    else if (what == "connect") open_connect();
    else if (what == "phone") open_phone();
    else if (what == "console") open_console_info();
    else if (what == "console-control") open_console_control();
    else if (what == "update") open_update();
    else if (what == "report") open_report(true);
    else if (starts_with(what, "phone-connect:")) open_phone_connect(what.substr(14), false);
    else if (what == "openrouter") open_phone_connect("openrouter", true);
    else if (what == "help") open_help();
    else if (what == "commands") open_commands();
    else if (what == "keyboard") open_keyboard_settings();
    else if (what == "new") new_session();
    else if (what == "folder") open_folder_picker();
    else if (what == "explorer") open_explorer();
    else if (starts_with(what, "explorer:")) open_explorer(vfs::normalize(cwd_, what.substr(9)));
    else if (what == "changes") open_changes();
    else if (what == "tasks") open_tasks();
    else if (starts_with(what, "diff:")) open_diff(vfs::normalize(cwd_, what.substr(5)));
    else if (starts_with(what, "edit:")) {
        // "edit:a.json,b.lua:12" opens each; the last stays in front.
        for (const auto& f : split(what.substr(5), ',', false)) run_slash("/edit " + f);
    }
}

void App::edit_prompt() {
    if (system_kb()) {
        std::string initial = in_.text;
        ask_text(busy_ ? T("Queue a prompt") : T("Ask OpenCodeNX"), initial, true, [this](const std::string& t) {
            in_.set(t);
            if (!trim(t).empty()) send(t);
        });
        return;
    }
    if (osk_allowed_) {
        show_osk();
        return;
    }
    if (!trim(in_.text).empty()) send(in_.text);
}

void App::ensure_session() {
    if (!sid_.empty() && eng_.has_session(sid_)) return;
    sid_ = eng_.create_session("", "", agent_);
    seen_version_ = ~0ull;
    follow_ = true;
}

void App::new_session() {
    close_find();
    sid_.clear();
    opening_.clear();
    example_++;
    seen_version_ = ~0ull;
    follow_ = true;
    chat_sc_ = Scroller{};
    perm_lines_id_.clear();
}

void App::show_session(const std::string& id) {
    if (id == sid_ || eng_.in_memory(id)) {
        open_session(id);
        return;
    }
    if (opening_ == id) return;
    opening_ = id;
    dirty_ = true;
    platform::spawn_thread([this, id] {
        eng_.preload(id);   // one that doesn't open: open_session says so
        {
            std::lock_guard<std::mutex> lk(chats_read_mu_);
            chats_read_.push_back(id);
        }
        dirty_ = true;
    });
}

void App::open_session(const std::string& id) {
    opening_.clear();
    if (!eng_.has_session(id)) {
        toast(T("That session no longer exists"), th_->error);
        close_tab(id);
        return;
    }
    if (sid_ != id) close_find();
    sid_ = id;
    seen_version_ = ~0ull;
    follow_ = true;
}

void App::send(const std::string& text) {
    std::string t = trim(text);
    if (t.empty()) return;
    if (opening()) {   // it is for the chat about to show, not the one still on screen
        toast(T("Opening the chat…"), th_->muted);
        return;
    }
    if (history_.empty() || history_.back() != t) history_.push_back(t);
    history_pos_ = -1;
    words_.add_text(t);
    if (t[0] == '/') {
        in_.clear();
        if (osk_.shown()) osk_.hide();
        run_slash(t);
        return;
    }
    ensure_session();
    std::string err;
    if (t[0] == '!') {
        in_.clear();
        if (osk_.shown()) osk_.hide();
        follow_ = true;
        std::string cmd = trim(t.substr(1));
        std::string sid = sid_;
        platform::spawn_thread([this, sid, cmd] {
            std::string e;
            if (!eng_.run_shell(sid, cmd, &e)) toast(e, th_->error);
        });
        return;
    }
    const ProviderInfo* p = nullptr;
    ModelInfo mi;
    if (!eng_.resolve(sid_, "", "", p, mi, &err)) {
        toast(err.empty() ? T("Pick a model first") : err, th_->error);
        open_connect();
        return;
    }
    if (!p->usable(mi)) {
        toast(T("Add an API key for {0} first", {p->name}), th_->warning);
        open_connect(p->id);
        return;
    }
    PromptInput in;
    in.session_id = sid_;
    in.text = t;
    if (!eng_.prompt(in, &err)) {
        toast(err, th_->error);
        return;
    }
    in_.clear();
    if (osk_.shown()) osk_.hide();
    follow_ = true;
}

// ─── QR codes ────────────────────────────────────────────────────────────────

int App::qr_modules(const std::string& text) {
    auto it = qr_cache_.find(text);
    if (it == qr_cache_.end()) {
        QrCache c;
        try {
            qrcodegen::QrCode q = qrcodegen::QrCode::encodeText(text.c_str(), qrcodegen::QrCode::Ecc::MEDIUM);
            c.n = q.getSize();
            c.mods.resize((size_t)(c.n * c.n));
            for (int yy = 0; yy < c.n; yy++)
                for (int xx = 0; xx < c.n; xx++) c.mods[(size_t)(yy * c.n + xx)] = q.getModule(xx, yy) ? 1 : 0;
        } catch (const std::exception&) {
            c.n = 0;
        }
        if (qr_cache_.size() > 8) {
            auto oldest = qr_cache_.begin();
            for (auto i = qr_cache_.begin(); i != qr_cache_.end(); ++i)
                if (i->second.used < oldest->second.used) oldest = i;
            qr_cache_.erase(oldest);
        }
        it = qr_cache_.emplace(text, std::move(c)).first;
    }
    it->second.used = frame_ms_;
    return it->second.n;
}

int App::draw_qr(int x, int y, int mp, const std::string& text) {
    int n = qr_modules(text);
    if (!n) return 0;
    const QrCache& c = qr_cache_[text];
    int side = (n + 8) * mp;
    g_.fill(x, y, side, side, 0xFFFFFF);   // light background with the quiet zone
    int ox = x + 4 * mp, oy = y + 4 * mp;
    for (int yy = 0; yy < n; yy++) {
        int run = -1;
        for (int xx = 0; xx <= n; xx++) {
            bool dark = xx < n && c.mods[(size_t)(yy * n + xx)];
            if (dark && run < 0) run = xx;
            if (!dark && run >= 0) {
                g_.fill(ox + run * mp, oy + yy * mp, (xx - run) * mp, mp, 0x000000);
                run = -1;
            }
        }
    }
    return side;
}

// ─── Phone & PC ──────────────────────────────────────────────────────────────

// ─── MCP servers ─────────────────────────────────────────────────────────────

uint16_t App::chat_pic(const std::string& blob, const std::string& data) {
    if (blob.empty() && data.size() < 16) return 0;
    std::string key = blob.empty() ? std::to_string(std::hash<std::string>{}(data)) + "#" + std::to_string(data.size()) : blob;
    auto it = pic_ids_.find(key);
    if (it != pic_ids_.end()) return it->second;
    if (pics_.size() >= 60000) return 0;
    ChatPic p;
    p.blob = blob;
    if (blob.empty()) p.data = data;
    pics_.push_back(std::move(p));
    return pic_ids_[key] = (uint16_t)pics_.size();
}

void App::pic_rows(uint16_t id, const Line& proto, std::vector<Line>& out) {
    for (int r = 0; id && r < kPicRows; r++) {
        Line l = proto;
        l.pic = id;
        l.pic_row = (uint8_t)r;
        out.push_back(l);
    }
}

void App::draw_pic(uint16_t id, int x, int y, int mw, int mh) {
    ChatPic& p = pics_[id - 1];
    p.used = ++pic_clock_;
    if (p.img >= 0 && p.w > mw) { g_.drop_image(p.img); p.img = -1; }   // the chat got narrower
    if (p.img < 0 && !p.bad) {
        if (pic_decoded_) return;
        pic_decoded_ = true;
        std::string bytes;
        if (p.blob.empty()) bytes = base64_decode(p.data);
        else eng_.picture(p.blob, bytes);
        img::Image im;
        if (!img::png_decode(bytes, im) && !img::jpeg_decode(bytes, im)) p.bad = true;
        else {
            float s = std::min({1.0f, (float)mw / (float)im.w, (float)mh / (float)im.h});
            int w = std::max(1, (int)((float)im.w * s)), h = std::max(1, (int)((float)im.h * s));
            img::Image sm = s < 1 ? img::shrink(im, w, h) : std::move(im);
            p.img = g_.add_image(sm.px.data(), sm.w, sm.h);
            p.w = sm.w;
            p.h = sm.h;
            // The six seen last stay on the GPU.
            for (int live = 7; live > 6;) {
                ChatPic* old = nullptr;
                live = 0;
                for (auto& q : pics_)
                    if (q.img >= 0 && ++live && (!old || q.used < old->used)) old = &q;
                if (live > 6) { g_.drop_image(old->img); old->img = -1; }
            }
        }
    }
    if (p.img >= 0) {
        g_.image(p.img, x, y);
        g_.rect(x, y, p.w, p.h, th_->border);
    } else g_.text(x, y, p.bad ? T("▪ A picture in a format this screen doesn't draw: the WebUI shows it") : T("▪ Picture…"), th_->muted, 0, mw);
}

int App::nro_icon(const std::string& nro, int size) {
    std::string key = nro + "#" + std::to_string(size);
    auto it = icons_.find(key);
    if (it != icons_.end()) return it->second;
    if (icons_.size() > 200) {   // a big SD card, scrolled through: start over
        for (auto& [k, id] : icons_) g_.drop_image(id);
        icons_.clear();
    }
    int id = -1;
    NroInfo info;
    std::string jpg;
    img::Image pic;
    if (read_nro_info(nro, info, &jpg) && !jpg.empty() && img::jpeg_decode(jpg, pic)) {
        img::Image small = img::shrink(pic, size, size);
        id = g_.add_image(small.px.data(), small.w, small.h);
    }
    icons_[key] = id;
    return id;
}

// ─── Updates ─────────────────────────────────────────────────────────────────

// ─── Keyboards ───────────────────────────────────────────────────────────────

bool App::system_kb() const { return keyboard_ && (!osk_allowed_ || eng_.config().keyboard == "nintendo"); }

bool App::physical_kb() const { return !keyboard_ && !osk_allowed_; }

bool App::osk_on() const {
    if (!osk_allowed_ || system_kb() || !osk_.shown()) return false;
    if (perm_up() || question_up()) return false;
    return modals_.empty() || modals_.back().kind == Kind::Text || modals_.back().kind == Kind::Code;
}

kb::Editor& App::target() {
    if (!modals_.empty() && modals_.back().kind == Kind::Text) return modals_.back().text.ed;
    if (!modals_.empty() && modals_.back().kind == Kind::Code && !tabs_.empty()) return tabs_[std::min(tab_, tabs_.size() - 1)].ed;
    return in_;
}

void App::set_osk_allowed(bool on) {
    osk_allowed_ = on;
    if (!on) {
        osk_.hide();
        return;
    }
    osk_.suggest = [this](const kb::Editor& e) { return suggestions(e); };
    osk_.on_event = [this](OskEvent e) { osk_event(e); };
    apply_osk_settings();
}

void App::apply_osk_settings() {
    auto& c = eng_.config();
    if (c.kb_layouts.empty()) c.kb_layouts.push_back(kb::layout_for_language(platform::system_info()["language"].str()));
    OskSettings s;
    s.layouts = c.kb_layouts;
    s.place = c.kb_place;
    s.scale = (float)c.kb_scale;
    s.opacity = (float)c.kb_opacity;
    s.code_row = c.kb_code_row;
    s.suggest = c.kb_suggest;
    s.dual = c.kb_dual;
    s.float_x = c.kb_float_x;
    s.float_y = c.kb_float_y;
    std::vector<std::string> errs;
    auto custom = kb::load_custom(eng_.data_dir() + "/keyboards", &errs);
    if (!errs.empty()) toast(T("Keyboard layout {0}", {errs[0]}), th_->warning);
    osk_.configure(s, std::move(custom));
    osk_.on_click = [this] {
        if (eng_.config().kb_rumble) platform::haptic_click();
    };
    // Snippets: ;name in the prompt offers the text saved under that name.
    snippets_.clear();
    std::string text;
    if (vfs::read_file(eng_.data_dir() + "/snippets.json", text, 256 * 1024)) {
        Json j = Json::parse_or(text, Json());
        if (j.is_object()) {
            for (const auto& m : j.items())
                if (m.second.is_string() && !m.first.empty()) snippets_.emplace_back(m.first, m.second.str());
        } else toast(T("snippets.json is not a JSON object of names and texts"), th_->warning);
    }
    dirty_ = true;
}

void App::show_osk() {
    osk_prompt_ = false;
    if (!modals_.empty() && modals_.back().kind == Kind::Code) {
        osk_.enter_label = T("return");
        osk_.autocap = false;
        osk_.multiline = true;
        osk_.show(!tapping_);
        dirty_ = true;
        return;
    }
    osk_.enter_label = busy_ ? T("queue") : T("send");
    osk_.autocap = true;
    osk_.multiline = true;
    osk_.show(!tapping_);
    dirty_ = true;
}

void App::osk_event(OskEvent e) {
    dirty_ = true;
    bool dialog = !modals_.empty() && modals_.back().kind == Kind::Text;
    bool code = !modals_.empty() && modals_.back().kind == Kind::Code && !tabs_.empty();
    switch (e) {
        case OskEvent::Enter:
            if (code) code_newline();
            else if (dialog) key_enter(false);
            else if (!trim(in_.text).empty()) send(in_.text);
            break;
        case OskEvent::Hide:
            if (code) osk_.hide();
            else if (dialog) {
                modals_.pop_back();
                if (osk_prompt_) show_osk();
                else osk_.hide();
            } else osk_.hide();
            break;
        case OskEvent::Tab:
            if (code) {
                if (!tabs_[tab_].readonly) tabs_[tab_].ed.insert(tabs_[tab_].indent);
            } else if (dialog) target().insert("\t");
            else cycle_agent(1);
            break;
        case OskEvent::Moved: {
            auto& c = eng_.config();
            c.kb_float_x = osk_.settings().float_x;
            c.kb_float_y = osk_.settings().float_y;
            save_state();
            break;
        }
    }
}

// What the suggestion bar offers for the text being typed: earlier prompts
// when it is empty, /commands, @files, shell commands after "!", and words
// from the chat.
std::vector<Suggestion> App::suggestions(const kb::Editor& ed) {
    std::vector<Suggestion> out;
    const std::string& t = ed.text;
    bool dialog = !modals_.empty() && modals_.back().kind == Kind::Text;
    if (dialog && modals_.back().text.secret) return out;
    if (t.empty()) {
        if (dialog) return out;
        for (auto it = history_.rbegin(); it != history_.rend() && out.size() < 3; ++it) {
            Suggestion s;
            std::string first = it->substr(0, it->find('\n'));
            s.label = shorten(first, 40);
            s.text = *it;
            out.push_back(s);
        }
        return out;
    }
    if (ed.has_selection()) return out;
    size_t first_break = t.find_first_of(" \n");
    if (!dialog && t[0] == '/' && (first_break == std::string::npos || ed.cur <= first_break)) {
        std::string typed = to_lower(t.substr(1, ed.cur - 1));
        std::vector<std::pair<std::string, std::string>> names;
        for (const auto& c : eng_.commands()) names.emplace_back(c.name, c.description);
        static const char* kBuiltin[] = {"new", "undo", "redo", "compact", "models", "sessions", "agents", "themes",
                                         "connect", "export", "rename", "details", "effort", "variants", "thinking", "help", "open",
                                         "files", "edit", "changes", "tasks", "sidebar", "btw", "timeline", "fork", "find", "skills",
                                         "mcps", "archive", "stats", "status", "pair", "settings", "update", "reload", "exit"};
        for (const char* n : kBuiltin) names.emplace_back(n, "");
        for (const auto& n : names) {
            if (out.size() >= 4) break;
            if (n.first.size() <= typed.size() || to_lower(n.first).compare(0, typed.size(), typed) != 0) continue;
            bool dup = false;
            for (const auto& o : out) dup |= o.label == "/" + n.first;
            if (dup) continue;
            Suggestion s;
            s.label = "/" + n.first;
            s.detail = shorten(n.second, 30);
            s.text = "/" + n.first + " ";
            s.extra = "/-_";
            out.push_back(s);
        }
        return out;
    }
    const std::string kPath = "/@._-~";
    std::string w = ed.word_before(kPath);
    if (starts_with(w, "@")) {
        std::string path = w.substr(1);
        size_t slash = path.rfind('/');
        std::string dir = slash == std::string::npos ? "" : path.substr(0, slash + 1);
        std::string prefix = to_lower(slash == std::string::npos ? path : path.substr(slash + 1));
        std::string base = vfs::normalize(cwd_, dir.empty() ? "." : dir);
        std::vector<vfs::Entry> entries;
        if (!vfs::list_dir(base, entries)) return out;
        std::sort(entries.begin(), entries.end(), [](const vfs::Entry& a, const vfs::Entry& b) {
            return a.is_dir != b.is_dir ? a.is_dir : to_lower(a.name) < to_lower(b.name);
        });
        for (const auto& e : entries) {
            if (out.size() >= 4) break;
            if (e.name[0] == '.' && (prefix.empty() || prefix[0] != '.')) continue;
            if (to_lower(e.name).compare(0, prefix.size(), prefix) != 0) continue;
            Suggestion s;
            s.label = e.name + (e.is_dir ? "/" : "");
            s.text = "@" + dir + e.name + (e.is_dir ? "/" : " ");
            s.extra = kPath;
            out.push_back(s);
        }
        return out;
    }
    if (!dialog && t[0] == '!' && (first_break == std::string::npos || ed.cur <= first_break)) {
        std::string typed = ed.word_before("-_");
        for (const auto& n : nxsh::builtin_names()) {
            if (out.size() >= 4) break;
            if (n.size() > typed.size() && n.compare(0, typed.size(), typed) == 0) {
                Suggestion s;
                s.label = n;
                s.text = n + " ";
                s.extra = "-_";
                out.push_back(s);
            }
        }
        return out;
    }
    std::string sw = ed.word_before(";-_");
    if (starts_with(sw, ";") && !snippets_.empty()) {
        std::string typed = to_lower(sw.substr(1));
        for (const auto& sn : snippets_) {
            if (out.size() >= 4) break;
            if (to_lower(sn.first).compare(0, typed.size(), typed) != 0) continue;
            Suggestion s;
            s.label = ";" + sn.first;
            s.detail = shorten(sn.second.substr(0, sn.second.find('\n')), 30);
            s.text = sn.second;
            s.extra = ";-_";
            out.push_back(s);
        }
        return out;
    }
    std::string word = ed.word_before();
    if (word.size() >= 2)
        for (const auto& c : words_.complete(word, 3)) {
            Suggestion s;
            s.label = c;
            s.text = c + " ";
            out.push_back(s);
        }
    return out;
}

int App::draw_editor(const kb::Editor& ed, int x, int y, int w, int max_lines, bool caret, bool secret, uint32_t fg) {
    const Theme& th = *th_;
    int lh = g_.line_h();
    const std::string* text = &ed.text;
    std::string stars;
    size_t cur = ed.cur;
    auto sel = ed.selection();
    if (secret) {
        auto count = [&](size_t upto) {
            size_t n = 0, i = 0;
            while (i < upto && i < ed.text.size()) { utf8_next(ed.text, i); n++; }
            return n;
        };
        stars.assign(count(ed.text.size()), '*');
        cur = count(ed.cur);
        sel = {count(sel.first), count(sel.second)};
        text = &stars;
    }
    auto lines = wrap_edit(g_, *text, w);
    int cl = edit_line_of(lines, cur);
    int n = (int)lines.size();
    int first = n > max_lines ? std::clamp(cl - max_lines + 1, 0, n - max_lines) : 0;
    int last = std::min(n, first + max_lines);
    for (int i = first; i < last; i++) {
        const EditLine& L = lines[(size_t)i];
        int ly = y + (i - first) * lh;
        if (sel.first != sel.second) {
            size_t a = std::max(sel.first, L.start), b = std::min(sel.second, L.end);
            bool past_end = sel.first <= L.end && sel.second > L.end && i + 1 < n;   // the newline is selected too
            if (a < b || past_end) {
                int xa = edit_x_of(g_, *text, L, a), xb = edit_x_of(g_, *text, L, std::max(a, b));
                if (past_end) xb += g_.char_w() / 2;
                g_.fill(x + xa, ly, std::max(2, xb - xa), lh, blend(th.primary, th.element, 0.65f));
            }
        }
        if (L.end > L.start) g_.text(x, ly, text->substr(L.start, L.end - L.start), fg);
        if (caret && i == cl) g_.fill(x + edit_x_of(g_, *text, L, cur) - 1, ly + 3, 2, lh - 6, th.primary);
    }
    if (&ed == &in_) {
        in_lines_ = std::move(lines);
        in_x_ = x;
        in_y_ = y;
        in_first_ = first;
    }
    return (last - first) * lh;
}

void App::tap_editor(int x, int y) {
    if (in_lines_.empty()) return;
    int lh = std::max(1, g_.line_h());
    int li = std::clamp(in_first_ + (y - in_y_) / lh, 0, (int)in_lines_.size() - 1);
    in_.move_to(edit_offset_at(g_, in_.text, in_lines_[(size_t)li], x - in_x_));
    dirty_ = true;
}

void App::release(Btn b) {
    if (osk_on()) {
        osk_.release(b, target(), now_ms());
        dirty_ = true;
    }
}

}  // namespace oc::ui
