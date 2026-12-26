// engine.cpp — see engine.hpp.
#include "engine.hpp"
#include "leaked_calls.hpp"
#include "engine_rt.hpp"
#include "pty.hpp"
#include "automation.hpp"
#include "catalog.hpp"
#include "console_ctl.hpp"
#include "diff.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <deque>
#include <new>
#include <ctime>
#include <set>
#include <thread>

#include "../platform/platform.hpp"
#include "http.hpp"
#include "i18n.hpp"
#include "nxsh.hpp"
#include "runner.hpp"
#include "util.hpp"
#include "variant.hpp"
#include "vfs.hpp"
#include "logs.hpp"

// The turn's notes (logs/agentd.log): the chat agent writes them, and the
// tests read them; the app, which has its own logs, leaves them out (size).
#if defined(OCNX_AGENTD) || !defined(__SWITCH__)
#define OC_TURN_NOTES 1
#else
#define OC_TURN_NOTES 0
#endif

namespace oc {

#if OC_TURN_NOTES
// Where this thread's turn is, for the note of one that runs out of memory
// (so it takes none).
static thread_local char t_where[96];
#define OC_WHERE(...) snprintf(t_where, sizeof t_where, __VA_ARGS__)
#else
#define OC_WHERE(...) ((void)0)
#endif

#if OC_TURN_NOTES
// The heap, for the notes: "heap 7.1 MB used, 0.9 MB free + 3.2 MB untouched, biggest 3.4 MB".
static std::string heap_text() {
    platform::HeapInfo h = platform::heap_info();
    auto mb = [](size_t n) {
        char b[24];
        snprintf(b, sizeof b, "%.1f MB", (double)n / 1048576.0);
        return std::string(b);
    };
    return "heap " + mb(h.used) + " used, " + mb(h.free) + " free + " + mb(h.untouched) + " untouched" +
           (h.biggest ? ", biggest block " + mb(h.biggest) : std::string());
}
#endif

using Lock = std::unique_lock<std::recursive_mutex>;


// ─────────────────────────────── JSON shapes ───────────────────────────────

Json Event::to_json() const {
    Json j = Json::object();
    j["type"] = type;
    j["properties"] = properties;
    return j;
}

Json PermissionRequest::to_json() const {
    Json j = Json::object();
    j["id"] = id;
    j["sessionID"] = session_id;
    j["messageID"] = message_id;
    j["callID"] = call_id;
    j["tool"] = tool;
    j["permission"] = action;
    Json r = Json::array();
    for (const auto& s : resources) r.push_back(s);
    j["patterns"] = r;
    Json a = Json::array();
    for (const auto& s : always) a.push_back(s);
    j["always"] = a;
    j["title"] = title;
    j["metadata"] = metadata;
    j["time"] = (double)created;
    return j;
}

Json QuestionRequest::to_json() const {
    Json j = Json::object();
    j["id"] = id;
    j["sessionID"] = session_id;
    j["messageID"] = message_id;
    j["callID"] = call_id;
    j["questions"] = questions;
    j["time"] = (double)created;
    return j;
}

namespace {

Json message_info_json(const MessageInfo& m, const std::string& session_id) {
    Json j = m.to_json();
    j.erase("parts");
    j["sessionID"] = session_id;
    return j;
}

std::string slug(const std::string& s) {
    std::string out;
    for (char c : s) {
        if (isalnum((unsigned char)c)) out += (char)tolower((unsigned char)c);
        else if (!out.empty() && out.back() != '-') out += '-';
        if (out.size() >= 40) break;
    }
    while (!out.empty() && out.back() == '-') out.pop_back();
    return out.empty() ? "session" : out;
}

int64_t estimate_tokens(const std::string& s) { return (int64_t)(s.size() / 4); }

const char* tool_action(const std::string& tool) {
    if (tool == "write" || tool == "edit" || tool == "patch") return "edit";
    if (tool == "todowrite" || tool == "todoread") return "todo";
    if (tool == "task") return "subagent";
    if (tool == "glob" || tool == "grep" || tool == "list") return "read";
    return nullptr;   // the tool's own name
}

// OpenCode semantics: a tool is hidden when the last rule matching its
// action denies everything ("*").
bool disabled_by_rules(const Ruleset& rules, const std::string& action) {
    for (auto it = rules.rbegin(); it != rules.rend(); ++it) {
        if (!wildcard_match(it->action, action)) continue;
        return it->resource == "*" && it->effect == Effect::Deny;
    }
    return false;
}

}  // namespace

// ─────────────────────────────── setup ───────────────────────────────

Engine::Engine() : automations_(std::make_unique<Automations>(*this)) {}

Engine::~Engine() { shutdown(); }

pty::Manager& Engine::terminals() {
    std::lock_guard<std::mutex> lk(pty_mu_);
    if (!ptys_)
        ptys_ = std::make_unique<pty::Manager>([this](const std::string& type, Json props) { emit(type, std::move(props)); },
                                               project_dir_.empty() ? "/" : project_dir_);
    return *ptys_;
}

void Engine::shutdown(int timeout_ms) {
    if (shut_down_) return;
    shut_down_ = true;
    runner::hub().unlisten(this);
    mcp_->shutdown();
    plugins_->shutdown();
    // The terminals hang up; a shell that doesn't end in time is left running.
    {
        std::unique_ptr<pty::Manager> p;
        {
            std::lock_guard<std::mutex> lk(pty_mu_);
            p.swap(ptys_);
        }
        if (p && !p->close(timeout_ms)) p.release();
    }
    // Stop every turn, and what the turns wait on.
    {
        Lock lk(mu_);
        for (auto& kv : sessions_) {
            kv.second->queue.clear();
            if (kv.second->busy || kv.second->worker_running) kv.second->abort = true;
        }
        for (auto& kv : tasks_) kv.second->cancel = true;
        cv_.notify_all();
    }
    for (const auto& p : pending_permissions()) reply_permission(p.id, "reject");
    for (const auto& q : pending_questions()) reject_question(q.id);
    catalog_cancel_ = true;
    remote_cancel_ = true;
    int64_t until = now_ms() + timeout_ms;
    for (;;) {
        bool idle = helpers_.load() == 0 && !catalog_busy_.load() && !remote_busy_.load() && task_threads_.load() == 0;
        {
            Lock lk(mu_);
            for (auto& kv : sessions_)
                if (kv.second->busy || kv.second->worker_running) idle = false;
        }
        if (idle || now_ms() > until) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    // Then the saver, which writes what is left.
    {
        Lock lk(mu_);
        saver_stop_ = true;
    }
    save_cv_.notify_all();
    if (saver_started_) {
        std::unique_lock<std::mutex> lk(saver_mu_);
        saver_done_cv_.wait_for(lk, std::chrono::seconds(5), [this] { return saver_done_; });
    }
    flush_saves();
}

void Engine::saver_loop() {
    while (true) {
        bool stop;
        {
            Lock lk(mu_);
            save_cv_.wait_for(lk, std::chrono::seconds(2), [this] {
                if (saver_stop_) return true;
                for (auto& kv : sessions_)
                    if (kv.second->save_pending) return true;
                return false;
            });
            stop = saver_stop_;
        }
        if (!write_pending(stop) && !stop) {   // short of memory: again in a moment
            Lock lk(mu_);
            save_cv_.wait_for(lk, std::chrono::seconds(2), [this] { return saver_stop_; });
        }
        if (stop) break;
        // Automations that are due start from here, every 10 s.
        int64_t now = now_ms();
        if (now - automations_tick_ >= 10000 && !shut_down_ && automations_->clock_ticks) {
            automations_tick_ = now;
            if (config_.automations) automations_->tick(now);
            if (now >= remote_next_) refresh_remote();
        }
        // A streaming turn changes the session many times a second: let the
        // changes gather.
        Lock lk(mu_);
        save_cv_.wait_for(lk, std::chrono::milliseconds(500), [this] { return saver_stop_; });
    }
    {
        std::lock_guard<std::mutex> lk(saver_mu_);
        saver_done_ = true;
    }
    saver_done_cv_.notify_all();
}

// One pass of saver_loop, from the owner's loop: what changed is written at
// most twice a second, and automations that are due start every 10 s.
void Engine::saver_tick() {
    int64_t now = now_ms();
    if (now - saver_last_ < 500) return;
    saver_last_ = now;
    bool pending = false;
    {
        Lock lk(mu_);
        if (saver_stop_) return;
        for (auto& kv : sessions_)
            if (kv.second->save_pending) pending = true;
    }
    if (pending) write_pending(false);
    if (now - automations_tick_ >= 10000 && !shut_down_ && automations_->clock_ticks) {
        automations_tick_ = now;
        if (config_.automations) automations_->tick(now);
    }
}

static uint64_t fnv1a(const std::string& s) {
    uint64_t h = 1469598103934665603ull;
    for (unsigned char c : s) h = (h ^ c) * 1099511628211ull;
    return h ? h : 1;
}

// While a turn runs, the session changes many times a second, almost always
// in its last messages: those that changed are appended to the session's log
// (a few KB) instead of rewriting the whole file, which grows to hundreds of
// KB on a long chat. A full write happens when the turn ends, when messages
// were removed or reordered, and when the log outgrows the file. A chat
// read lean (the chat agent's) is only ever added to: see below.
bool Engine::write_pending(bool all) {
    std::lock_guard<std::mutex> io(io_mu_);
    bool enough = true;
    struct Job {
        std::string id, data;
        bool full = true;
        SessionSummary sum;
    };
    std::vector<Job> jobs;
    {
        Lock lk(mu_);
        for (auto& kv : sessions_) {
            SessionRt& r = *kv.second;
            if (!r.save_pending) continue;
            SessionInfo& s = r.info;
            // Lean, each save adds the turn's message again: past a few MB
            // of log, every 5 s is enough.
            if (s.lean && !all && r.busy && r.log_bytes > (2u << 20) && now_ms() - r.last_save < 5000) continue;
            r.save_pending = false;
            r.last_save = now_ms();
            try {
            Job job;
            job.id = kv.first;
            job.sum = SessionStore::summary(s);
            if (s.lean) {
                // Some messages are cut short in memory (MessageInfo::cut):
                // the files keep them as they are, and get the messages
                // that changed added (cut ones never), with a "d" line for
                // each one gone since.
                std::string g = "{\"g\":" + std::to_string(s.log_gen);
                job.full = false;
                job.data = g + ",\"s\":" + s.to_json(false, true).dump() + "}\n";
                bool same = r.saved.size() <= s.messages.size();
                for (size_t i = 0; same && i < r.saved.size(); i++) same = r.saved[i].first == s.messages[i].id;
                std::vector<std::pair<std::string, uint64_t>> next;
                auto& saved = same ? r.saved : next;
                if (!same) {
                    std::set<std::string> here;
                    for (const auto& m : s.messages) here.insert(m.id);
                    for (const auto& sv : r.saved)
                        if (!here.count(sv.first)) job.data += g + ",\"d\":" + Json(sv.first).dump() + "}\n";
                    std::map<std::string, uint64_t> known(r.saved.begin(), r.saved.end());
                    for (const auto& m : s.messages) next.emplace_back(m.id, known.count(m.id) ? known[m.id] : 0);
                }
                size_t from = saved.size() > 4 ? saved.size() - 4 : 0;
                for (size_t i = from; i < s.messages.size(); i++) {
                    if (i >= saved.size()) saved.emplace_back(s.messages[i].id, 0);
                    if (s.messages[i].cut) continue;
                    std::string mj = s.messages[i].to_json().dump();
                    uint64_t h = fnv1a(mj);
                    if (saved[i].second == h) continue;
                    saved[i].second = h;
                    job.data += g + ",\"m\":" + mj + "}\n";
                }
                if (!same) r.saved.swap(next);
                r.log_bytes += job.data.size();
                jobs.push_back(std::move(job));
                continue;
            }
            bool full = !r.saved_full || r.saved.size() > s.messages.size();
            bool long_log = r.log_bytes > std::max<size_t>(256 * 1024, r.full_bytes);
            // The chat agent adds to the log after a turn too: a full write
            // takes several times the chat in memory.
            if (lean_.cut) full = full || (long_log && !r.busy && r.full_bytes + r.log_bytes < lean_.budget / 2);
            else full = full || !r.busy || long_log;
            for (size_t i = 0; !full && i < r.saved.size(); i++)
                if (r.saved[i].first != s.messages[i].id) full = true;
            if (full) {
                s.log_gen = std::max<uint64_t>((uint64_t)now_ms(), s.log_gen + 1);
                job.data = s.to_json(true).dump();
                r.saved.clear();
                for (const auto& m : s.messages) r.saved.emplace_back(m.id, 0);
                r.saved_full = true;
                r.full_bytes = job.data.size();
                r.log_bytes = 0;
            } else {
                // Messages before the last few don't change during a turn.
                std::string g = "{\"g\":" + std::to_string(s.log_gen);
                job.full = false;
                job.data = g + ",\"s\":" + s.to_json(false, true).dump() + "}\n";
                size_t from = r.saved.size() > 4 ? r.saved.size() - 4 : 0;
                for (size_t i = from; i < s.messages.size(); i++) {
                    std::string mj = s.messages[i].to_json().dump();
                    uint64_t h = fnv1a(mj);
                    if (i < r.saved.size()) {
                        if (r.saved[i].second == h) continue;
                        r.saved[i].second = h;
                    } else {
                        r.saved.emplace_back(s.messages[i].id, h);
                    }
                    job.data += g + ",\"m\":" + mj + "}\n";
                }
                r.log_bytes += job.data.size();
            }
            jobs.push_back(std::move(job));
            } catch (const std::bad_alloc&) {
                // Nothing of it was written: all of what changed next time.
                enough = false;
                if (!s.lean && r.log_bytes == 0) r.saved_full = false;   // it may have been a full write
                r.save_pending = true;
                for (auto& sv : r.saved) sv.second = 0;
            }
        }
    }
    bool any_full = false;
    for (const auto& j : jobs) {
        any_full = any_full || j.full;
        if (j.full ? store_.write(j.id, j.data, j.sum) : store_.append(j.id, j.data, j.sum)) continue;
        // Not written: write everything next time (lean: the last
        // messages again).
        Lock lk(mu_);
        auto it = sessions_.find(j.id);
        if (it == sessions_.end()) continue;
        it->second->saved_full = false;
        it->second->save_pending = true;
        for (auto& sv : it->second->saved) sv.second = 0;
    }
    // The list of sessions (titles, times, sizes) too, so the chat agent and
    // the next start find it current and read no session file to list them.
    if (!jobs.empty() && (any_full || now_ms() - index_flushed_ >= 5000)) {
        store_.flush_index();
        index_flushed_ = now_ms();
    }
    return enough;
}

void Engine::flush_saves() {
    write_pending(true);
    store_.flush_index();
}

// What older versions left in the data folder: their logs go to logs/,
// folders that were made ahead of use go while they're empty (they're made
// when something is first written there), and the sysmodule's folder from
// before it was named OpenCodeNX (ocnxd/) goes.
static void tidy_data_dir(const std::string& d) {
    logs::adopt_old(d);
    for (const char* sub : {"/snapshots", "/tool-output", "/plans", "/exports", "/cache", "/apps"}) {
        std::vector<vfs::Entry> in;
        if (vfs::is_dir(d + sub) && vfs::list_dir(d + sub, in) && in.empty()) vfs::remove_tree(d + sub);
    }
    if (vfs::is_dir(d + "/ocnxd")) vfs::remove_tree(d + "/ocnxd");
}

bool Engine::init(const std::string& data_dir, const std::string& project_dir, std::string* err) {
    data_dir_ = data_dir;
    project_dir_ = project_dir.empty() ? "/" : project_dir;
    // The conversations, the logs, and the folders that hold your own agents,
    // commands and skills (as in OpenCode); the rest is made when first used.
    for (const char* sub : {"", "/sessions", "/agents", "/commands", "/skills", "/logs"})
        vfs::mkdirs(data_dir_ + sub);
    tidy_data_dir(data_dir_);
    if (tools_.all().empty()) register_builtin_tools(tools_);
    store_.set_dir(data_dir_ + "/sessions");
    runner::hub().init(data_dir_);
    runner::hub().listen(this, [this] { emit("runner.updated", Json::object()); });
    mcp_->on_change([this](const std::string& name) {
        mcp::Status st;
        if (mcp_->status(name, st)) {
            emit("mcp.updated", st.to_json());
        } else {   // no longer in the config
            Json j = Json::object();
            j["name"] = name;
            j["status"] = "removed";
            emit("mcp.updated", j);
        }
    });
    automations_->load(data_dir_ + "/automations.json", now_ms());
    if (!saver_started_ && !inline_saver_) {
        saver_started_ = true;
        platform::spawn_thread([this] { saver_loop(); }, 256 * 1024);
    }
    reload();
    // Old truncated tool outputs are not needed forever.
    std::vector<vfs::Entry> outs;
    if (vfs::list_dir(data_dir_ + "/tool-output", outs)) {
        int64_t cutoff = now_ms() / 1000 - 7 * 86400;
        for (const auto& e : outs)
            if (!e.is_dir && e.mtime < cutoff) vfs::remove_file(data_dir_ + "/tool-output/" + e.name);
    }
    if (err && !config_.errors.empty()) *err = join(config_.errors, "\n");
    return true;
}

void Engine::start_catalog_refresh(bool force) {
#ifdef OCNX_AGENTD
    // The chat agent reads the list the app keeps up to date: downloading
    // and parsing models.dev takes more memory than it has.
    (void)force;
    return;
#endif
    if (shut_down_ || catalog_busy_.exchange(true)) return;
    std::shared_ptr<const catalog::Data> cur = config_.catalog;
    if (!force && cur && cur->updated_ms > 0 && now_ms() - cur->updated_ms < catalog::kRefreshMs &&
        now_ms() - cur->zen_ms < catalog::kRefreshMs) {
        catalog_busy_ = false;
        return;
    }
    catalog_cancel_ = false;
    platform::spawn_thread([this, cur, force] {
        // Let start-up finish (and the network come up) first.
        for (int i = 0; i < (force ? 0 : 30) && !catalog_cancel_.load(); i++)
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        if (!catalog_cancel_.load()) {
            auto d = std::make_shared<catalog::Data>();
            if (cur) *d = *cur;
            std::string e;
            if (catalog::refresh(*d, &catalog_cancel_, &e) && !catalog_cancel_.load()) {
                std::lock_guard<std::mutex> g(catalog_mu_);
                catalog_pending_ = d;
            }
        }
        catalog_busy_ = false;
    }, 256 * 1024);
}

bool Engine::apply_catalog() {
    {
        std::lock_guard<std::mutex> g(catalog_mu_);
        if (!catalog_pending_) return false;
    }
    Lock lk(mu_);
    // Running turns hold references into the provider list: wait for them.
    if (helpers_.load() > 0) return false;
    for (auto& kv : sessions_)
        if (kv.second->busy || kv.second->worker_running) return false;
    std::shared_ptr<const catalog::Data> c;
    {
        std::lock_guard<std::mutex> g(catalog_mu_);
        c = std::move(catalog_pending_);
    }
    config_.set_catalog(c);
    Json p = Json::object();
    p["providers"] = (double)c->providers.size();
    p["models"] = (double)c->model_count();
    emit("catalog.updated", p);
    return true;
}

void Engine::reload() {
    Lock lk(mu_);
    config_ = Config();
    config_.load(data_dir_, project_dir_);
    http::set_tls_verify(config_.tls_verify);
    std::vector<std::string> md_dirs = {data_dir_ + "/agents", vfs::join(project_dir_, ".opencode/agent"),
                                        vfs::join(project_dir_, ".opencode/agents"), vfs::join(project_dir_, ".opencodenx/agents")};
    agents_.load(config_.raw, md_dirs);
    load_commands();
    load_skills();
    mcp_->configure(config_.raw["mcp"], project_dir_);
    configure_plugins();
    refresh_remote();
}

void Engine::reload_mcp() {
    Json m = Config::load_mcp(data_dir_, project_dir_);
    {
        Lock lk(mu_);
        config_.raw["mcp"] = m;
    }
    mcp_->configure(m, project_dir_);
}

// ─────────────────────────────── events ───────────────────────────────

int Engine::subscribe(std::function<void(const Event&)> fn) {
    std::lock_guard<std::mutex> g(sub_mu_);
    int id = next_sub_++;
    subscribers_[id] = std::move(fn);
    return id;
}

void Engine::unsubscribe(int id) {
    std::lock_guard<std::mutex> g(sub_mu_);
    subscribers_.erase(id);
}

void Engine::emit(const std::string& type, Json properties) {
    Event e{type, std::move(properties)};
    std::vector<std::function<void(const Event&)>> subs;
    {
        std::lock_guard<std::mutex> g(sub_mu_);
        for (auto& kv : subscribers_) subs.push_back(kv.second);
    }
    for (auto& fn : subs) fn(e);
}

void Engine::emit_session(const SessionInfo& s, const char* type) {
    Json p = Json::object();
    p["info"] = s.to_json(false);
    emit(type, p);
}

void Engine::emit_message(const SessionInfo& s, const MessageInfo& m) {
    Json p = Json::object();
    p["info"] = message_info_json(m, s.id);
    emit("message.updated", p);
}

void Engine::emit_part(const SessionInfo& s, const MessageInfo& m, const Part& part) {
    if (m.role == "assistant") {
        std::string a;
        if (part.type == "tool")
            a = part.state.status == "running" || part.state.status == "pending"
                    ? part.tool + (part.state.title.empty() ? "" : ": " + utf8_truncate(part.state.title, 60))
                    : OC_TEXT("thinking");
        else if (part.type == "reasoning") a = OC_TEXT("thinking");
        else if (part.type == "text") a = OC_TEXT("writing");
        if (!a.empty()) set_activity(s.id, a);
    }
    Json p = Json::object();
    Json pj = part.to_json();
    pj["sessionID"] = s.id;
    pj["messageID"] = m.id;
    p["part"] = pj;
    emit("message.part.updated", p);
}

// ─────────────────────────────── sessions ───────────────────────────────

Engine::SessionRt* Engine::rt(const std::string& id) {
    auto it = sessions_.find(id);
    if (it != sessions_.end()) return it->second.get();
    if (id.empty()) return nullptr;
    auto r = std::make_unique<SessionRt>();
    std::string file = store_.dir() + "/" + id + ".json", log = store_.dir() + "/" + id + ".log";
    vfs::Stat fst = vfs::stat(file), lst = vfs::stat(log);
    // A chat that fits is read whole; a bigger one lean.
    bool lean = lean_.cut && fst.size + lst.size > lean_.budget;
    std::string err;
    int64_t t0 = now_ms();
    bool loaded = false, memory = false;
    SessionStore::Lean how = lean_;
    // Looked at while the agent works in another chat: half of the room.
    if (lean_.cut)
        for (const auto& kv : sessions_)
            if (kv.second->busy) how.budget = lean_.budget / 2;
    if (lean && how.budget != lean_.budget) r->budget = how.budget;
    for (int tries = 0; tries < 5; tries++) {
        memory = false;
        try {
            loaded = store_.load(id, r->info, &err, lean ? &how : nullptr);
        } catch (const std::bad_alloc&) {
            r->info = SessionInfo();
            memory = true;
        }
        if (!memory || !lean_.cut) break;
        // Less of it then: the files keep the rest.
        if (lean) {
            how.cut = std::max<size_t>(256, how.cut / 2);
            how.budget = std::max<size_t>(32 * 1024, how.budget / 2);
            r->budget = how.budget;
        }
        lean = true;
    }
    if (memory) err = "out of memory";
    auto kb = [](uint64_t n) { return std::to_string((n + 1023) / 1024) + " KB"; };
    if (!loaded) {
        if (!fst.exists) return nullptr;
        load_errors_[id] = memory ? "The chat agent has no memory free to open this chat: it opens as soon as there is some again"
                                  : "This chat didn't open (" + err + "): open OpenCodeNX to carry on with it";
        if (note) note("chat " + id + " didn't open (" + kb(fst.size) + " + " + kb(lst.size) + " of log): " + err);
        return nullptr;
    }
    load_errors_.erase(id);
    int64_t took = now_ms() - t0;
    if (note && (r->info.lean || took >= 1000)) {
        std::string how = r->info.lean ? ", read lean (long texts cut short in memory" +
                                             (r->info.dropped ? std::string(", the ") + std::to_string(r->info.dropped) + " oldest messages left out" : "") + ")"
                                       : "";
        note("chat " + id + " opened in " + std::to_string(took) + " ms: " + kb(fst.size) + " + " + kb(lst.size) + " of log, " +
             std::to_string(r->info.messages.size()) + " messages" + how
#if OC_TURN_NOTES
             + "; " + heap_text()
#endif
        );
    }
    // A file from before the log can't be added to: it gets its number.
    if (r->info.lean && !r->info.log_gen) {
        uint64_t gen = (uint64_t)now_ms();
        if (store_.start_log(id, gen, &err)) {
            r->info.log_gen = gen;
            fst = vfs::stat(file);
            lst.size = 0;
        } else if (note) {
            note("chat " + id + ": " + err);
        }
    }
    return adopt(id, std::move(r), (size_t)fst.size, (size_t)lst.size);
}

// What was read of a session's files (their sizes: file_bytes, log_bytes)
// becomes the session in memory; mu_ held.
Engine::SessionRt* Engine::adopt(const std::string& id, std::unique_ptr<SessionRt> r, size_t file_bytes, size_t log_bytes) {
    // A crash or power loss mid-run leaves tools "running": close them.
    for (auto& m : r->info.messages)
        for (auto& p : m.parts)
            if (p.type == "tool" && (p.state.status == "running" || p.state.status == "pending")) {
                p.state.status = "error";
                p.state.error = "Interrupted (the app was closed)";
            }
    // The files hold what was just read, so a turn can start appending to the
    // log straight away (files from before the log need one full write).
    if (r->info.log_gen) {
        for (const auto& m : r->info.messages) r->saved.emplace_back(m.id, 0);
        r->saved_full = true;
        r->full_bytes = file_bytes;
        r->log_bytes = log_bytes;
        // A long log (the chat agent's, which only adds to the files) is
        // folded into the file at once.
        if (!r->info.lean && r->log_bytes > std::max<size_t>(256 * 1024, r->full_bytes)) {
            r->saved_full = false;
            r->save_pending = true;
            save_cv_.notify_one();
        }
    }
    // Lean, the files stay as they are, images and all.
    if (r->info.lean) r->info.blobs_moved = false;
    // Images were moved out of the file as it was read: write it again
    // without them.
    if (r->info.blobs_moved) {
        r->info.blobs_moved = false;
        r->saved_full = false;
        r->save_pending = true;
        save_cv_.notify_one();
    }
    SessionRt* raw = r.get();
    sessions_[id] = std::move(r);
    return raw;
}

bool Engine::in_memory(const std::string& id) {
    Lock lk(mu_);
    return sessions_.count(id) > 0;
}

bool Engine::preload(const std::string& id) {
    if (id.empty()) return false;
    {
        Lock lk(mu_);
        if (sessions_.count(id)) return true;
        if (lean_.cut) return rt(id) != nullptr;   // the chat agent counts its memory as it reads
    }
    std::string file = store_.dir() + "/" + id + ".json", log = store_.dir() + "/" + id + ".log";
    vfs::Stat f0 = vfs::stat(file), l0 = vfs::stat(log);
    auto r = std::make_unique<SessionRt>();
    std::string err;
    bool ok = false;
    try {
        ok = store_.load(id, r->info, &err, nullptr);
    } catch (const std::bad_alloc&) {
    }
    Lock lk(mu_);
    // Opened, written or deleted by someone else meanwhile: theirs counts.
    if (sessions_.count(id)) return true;
    vfs::Stat f1 = vfs::stat(file), l1 = vfs::stat(log);
    if (!ok || !f1.exists || f1.size != f0.size || f1.mtime != f0.mtime || l1.exists != l0.exists || l1.size != l0.size)
        return rt(id) != nullptr;   // the usual way, which says what is wrong
    load_errors_.erase(id);
    adopt(id, std::move(r), (size_t)f1.size, (size_t)l1.size);
    return true;
}

void Engine::touch(SessionRt& r, bool save) {
    r.version++;
    r.info.updated = now_ms();
    if (save) {
        r.save_pending = true;
        save_cv_.notify_one();
    }
}

std::string Engine::create_session(const std::string& parent_id, const std::string& title, const std::string& agent) {
    Lock lk(mu_);
    auto r = std::make_unique<SessionRt>();
    SessionInfo& s = r->info;
    s.id = new_id("ses");
    s.parent_id = parent_id;
    s.created = s.updated = now_ms();
    s.title = title.empty() ? "New session - " + local_time_string(s.created) : title;
    s.title_generated = !title.empty();   // a title given is the one wanted: none is written over it
    std::string a = agent.empty() ? config_.default_agent : agent;
    const AgentInfo* ai = agents_.get(a);
    if (!ai || ai->disabled || ai->hidden) a = "build";
    s.agent = a;
    s.model = config_.effective_model();
    s.cwd = !config_.workspace.empty() && vfs::is_dir(config_.workspace) ? config_.workspace : project_dir_;
    if (!parent_id.empty()) {
        if (SessionRt* p = rt(parent_id)) {
            s.model = p->info.model;
            s.cwd = p->info.cwd;
        }
    }
    store_.save(s);
    std::string id = s.id;
    SessionInfo copy = s;
    sessions_[id] = std::move(r);
    lk.unlock();
    emit_session(copy, "session.created");
    return id;
}

std::vector<SessionSummary> Engine::list_sessions(bool include_children) {
    // The store has a lock of its own: reading the folder (the first time,
    // a stat per file) doesn't hold up everything else the engine does.
    return merge_sessions(store_.list(), include_children);
}

std::vector<SessionSummary> Engine::cached_sessions(bool include_children, bool* fresh) {
    return merge_sessions(store_.cached(fresh), include_children);
}

std::vector<SessionSummary> Engine::merge_sessions(std::vector<SessionSummary> all, bool include_children) {
    Lock lk(mu_);
    std::vector<SessionSummary> out;
    for (auto& s : all) {
        auto it = sessions_.find(s.id);
        if (it != sessions_.end()) {   // fresher in memory
            const SessionInfo& m = it->second->info;
            s.title = m.title;
            s.updated = m.updated;
            s.archived = m.archived;
            s.message_count = m.messages.size();
            s.cost = m.cost;
            s.agent = m.agent;
            s.model = m.model;
            s.cwd = m.cwd;
        }
        if (!include_children && !s.parent_id.empty()) continue;
        out.push_back(s);
    }
    std::sort(out.begin(), out.end(), [](const SessionSummary& a, const SessionSummary& b) { return a.updated > b.updated; });
    return out;
}

bool Engine::picture(const std::string& blob, std::string& bytes) {
    std::string b64;
    if (!store_.get_blob(blob, b64)) return false;
    bytes = base64_decode(b64);
    return !bytes.empty();
}

bool Engine::has_session(const std::string& id) {
    Lock lk(mu_);
    return rt(id) != nullptr;
}

std::string Engine::load_error(const std::string& id) {
    Lock lk(mu_);
    auto it = load_errors_.find(id);
    return it == load_errors_.end() ? std::string() : it->second;
}

bool Engine::with_session(const std::string& id, const std::function<void(const SessionInfo&)>& fn) {
    Lock lk(mu_);
    SessionRt* r = rt(id);
    if (!r) return false;
    fn(r->info);
    return true;
}

bool Engine::session_copy(const std::string& id, SessionInfo& out) {
    return with_session(id, [&](const SessionInfo& s) { out = s; });
}

uint64_t Engine::session_version(const std::string& id) {
    Lock lk(mu_);
    SessionRt* r = rt(id);
    return r ? r->version : 0;
}

std::vector<std::string> Engine::children(const std::string& id) {
    std::vector<std::string> out;
    for (const auto& s : list_sessions(true))
        if (s.parent_id == id) out.push_back(s.id);
    return out;
}

bool Engine::delete_session(const std::string& id) {
    for (const auto& c : children(id)) delete_session(c);
    abort(id);
    wait_idle(id);
    SessionInfo copy;
    {
        Lock lk(mu_);
        SessionRt* r = rt(id);
        if (!r) return false;
        copy = r->info;
        sessions_.erase(id);
    }
    {
        // After a save that was already under way.
        std::lock_guard<std::mutex> io(io_mu_);
        store_.remove(id);
    }
    emit_session(copy, "session.deleted");
    return true;
}

bool Engine::rename_session(const std::string& id, const std::string& title) {
    Lock lk(mu_);
    SessionRt* r = rt(id);
    if (!r) return false;
    r->info.title = trim(title).empty() ? r->info.title : trim(title);
    r->info.title_generated = true;
    touch(*r);
    emit_session(r->info);
    return true;
}

bool Engine::archive_session(const std::string& id, bool on) {
    Lock lk(mu_);
    SessionRt* r = rt(id);
    if (!r) return false;
    if ((r->info.archived != 0) == on) return true;
    r->info.archived = on ? now_ms() : 0;
    int64_t updated = r->info.updated;   // put away, not written in
    touch(*r);
    r->info.updated = updated;
    emit_session(r->info);
    return true;
}

bool Engine::set_session_agent(const std::string& id, const std::string& agent) {
    Lock lk(mu_);
    SessionRt* r = rt(id);
    const AgentInfo* a = agents_.get(agent);
    if (!r || !a || a->disabled) return false;
    r->info.agent = agent;
    touch(*r);
    emit_session(r->info);
    return true;
}

bool Engine::set_session_model(const std::string& id, const std::string& model) {
    Lock lk(mu_);
    SessionRt* r = rt(id);
    const ProviderInfo* p;
    ModelInfo m;
    if (!r || !config_.resolve_model(model, p, m)) return false;
    r->info.model = model;
    config_.remember_model(model);
    config_.save_state();
    touch(*r);
    emit_session(r->info);
    return true;
}

Engine::VariantState Engine::session_variants(const std::string& session_id) {
    Lock lk(mu_);
    VariantState st;
    const ProviderInfo* p = nullptr;
    ModelInfo m;
    if (!resolve(session_id, "", "", p, m, nullptr) && !p) return st;
    st.model = p->id + "/" + m.id;
    st.reasoning = m.reasoning;
    st.ids = variant_ids(model_variants(*p, m));
    auto it = config_.model_variants.find(st.model);
    if (it != config_.model_variants.end() && std::find(st.ids.begin(), st.ids.end(), it->second) != st.ids.end()) st.current = it->second;
    return st;
}

bool Engine::set_session_variant(const std::string& session_id, const std::string& variant, std::string* err) {
    Lock lk(mu_);
    VariantState st = session_variants(session_id);
    if (st.model.empty()) {
        if (err) *err = "No model configured. Pick one with /models.";
        return false;
    }
    std::string v = variant == "default" ? "" : variant;
    if (!v.empty() && std::find(st.ids.begin(), st.ids.end(), v) == st.ids.end()) {
        if (err) {
            if (st.ids.empty())
                *err = st.model + (st.reasoning ? " doesn't let you change how much it reasons." : " doesn't reason.");
            else
                *err = st.model + " has no variant \"" + v + "\". Pick one of: default, " + join(st.ids, ", ") + ".";
        }
        return false;
    }
    if (v.empty()) config_.model_variants.erase(st.model);
    else config_.model_variants[st.model] = v;
    config_.save_state();
    Json pr = Json::object();
    pr["sessionID"] = session_id;
    pr["model"] = st.model;
    pr["variant"] = v;
    emit("variant.updated", pr);
    return true;
}

std::string Engine::cycle_session_variant(const std::string& session_id) {
    Lock lk(mu_);
    VariantState st = session_variants(session_id);
    if (st.ids.empty()) return "";
    std::vector<Variant> fake;
    for (const auto& id : st.ids) {
        Variant x;
        x.id = id;
        fake.push_back(x);
    }
    std::string next = cycle_variant(fake, st.current);
    set_session_variant(session_id, next);
    return next;
}

bool Engine::set_session_cwd(const std::string& id, const std::string& cwd) {
    Lock lk(mu_);
    SessionRt* r = rt(id);
    std::string p = vfs::normalize(r ? r->info.cwd : "/", cwd);
    if (!r || !vfs::is_dir(p)) return false;
    r->info.cwd = p;
    touch(*r);
    emit_session(r->info);
    return true;
}

bool Engine::open_folder(const std::string& path, const std::string& session_id, std::string* err) {
    std::string p = vfs::normalize("/", path);
    if (!vfs::is_dir(p)) {
        if (err) *err = "no such folder: " + p;
        return false;
    }
    if (!session_id.empty() && !set_session_cwd(session_id, p)) {
        if (err) *err = "no such session";
        return false;
    }
    {
        Lock lk(mu_);
        config_.workspace = p;
        auto& r = config_.recent_folders;
        r.erase(std::remove(r.begin(), r.end(), p), r.end());
        r.insert(r.begin(), p);
        if (r.size() > 10) r.resize(10);
    }
    std::string e;
    config_.save_state(&e);
    return true;
}

std::string Engine::backup_file(const std::string& vpath) {
    vfs::Stat st = vfs::stat(vpath);
    if (!st.exists || st.is_dir) return "";
    std::string stamp = replace_all(replace_all(local_time_string(now_ms()), " ", "_"), ":", "-");
    std::string dest = config_.data_dir + "/backups/" + stamp + "_editor" + vpath;
    vfs::mkdirs(vfs::dirname(dest));
    return vfs::copy_file(vpath, dest) ? dest : "";
}

std::string Engine::workspace() const {
    Lock lk(mu_);
    return !config_.workspace.empty() ? config_.workspace : project_dir_;
}

// The chat agent's fork of a chat it holds cut short: its files are copied
// whole, and the messages after `up_to` taken out of the copy.
std::string Engine::fork_files(const std::string& id, const std::string& up_to) {
    write_pending(true);
    Lock lk(mu_);
    SessionRt* src = rt(id);
    if (!src || src->busy) return "";
    std::string nid = new_id("ses"), title = src->info.title + " (fork)";
    uint64_t gen = src->info.log_gen;
    SessionSummary sum = SessionStore::summary(src->info);
    sum.id = nid;
    if (!gen || !store_.copy_files(id, nid)) return "";
    if (!up_to.empty()) {
        // The messages after it: some may be in the files alone.
        std::vector<std::string> ids;
        bool ok = store_.message_ids(nid, ids);
        size_t n = 0;
        while (n < ids.size() && ids[n] != up_to) n++;
        std::string lines;
        for (size_t i = n + 1; i < ids.size(); i++) lines += "{\"g\":" + std::to_string(gen) + ",\"d\":" + Json(ids[i]).dump() + "}\n";
        if (!ok || (!lines.empty() && !store_.append(nid, lines, sum))) {
            store_.remove(nid);
            return "";
        }
    }
    SessionRt* r = rt(nid);
    if (!r) return "";
    SessionInfo& s = r->info;
    s.parent_id.clear();
    s.title = title;
    s.created = now_ms();
    s.changes.clear();
    s.redo.clear();
    s.redo_left_out = false;
    s.approvals.clear();
    touch(*r);
    emit_session(s, "session.created");
    return nid;
}

std::string Engine::fork_session(const std::string& id, const std::string& up_to) {
    Lock lk(mu_);
    SessionRt* src = rt(id);
    if (!src) return "";
    if (src->info.lean) {
        lk.unlock();
        return fork_files(id, up_to);
    }
    auto r = std::make_unique<SessionRt>();
    SessionInfo& s = r->info;
    s = src->info;
    s.id = new_id("ses");
    s.parent_id.clear();
    s.title = src->info.title + " (fork)";
    s.created = s.updated = now_ms();
    s.changes.clear();
    s.redo.clear();
    s.approvals.clear();
    if (!up_to.empty()) {
        for (size_t i = 0; i < s.messages.size(); i++)
            if (s.messages[i].id == up_to) { s.messages.resize(i + 1); break; }
    }
    store_.save(s);
    std::string nid = s.id;
    SessionInfo copy = s;
    sessions_[nid] = std::move(r);
    lk.unlock();
    emit_session(copy, "session.created");
    return nid;
}

static llm::ProviderConfig make_llm_config(const ProviderInfo& p, const ModelInfo& m, Config* cfg);

std::string Engine::fork_before(const std::string& id, const std::string& message_id) {
    std::string prev, title, agent, model, cwd;
    bool found = false;
    with_session(id, [&](const SessionInfo& s) {
        title = s.title;
        agent = s.agent;
        model = s.model;
        cwd = s.cwd;
        for (const auto& m : s.messages) {
            if (m.id == message_id) { found = true; break; }
            prev = m.id;
        }
    });
    if (!found) return "";
    if (!prev.empty()) return fork_session(id, prev);
    // Before the first message there is nothing to copy but the settings.
    std::string nid = create_session("", title.empty() ? "" : title + " (fork)", agent);
    if (nid.empty()) return "";
    if (!model.empty()) set_session_model(nid, model);
    if (!cwd.empty()) set_session_cwd(nid, cwd);
    return nid;
}

bool Engine::aside(const std::string& id, const std::string& question, std::string& answer, std::string* err, llm::Usage* usage, double* cost) {
    const ProviderInfo* p = nullptr;
    ModelInfo m;
    if (!resolve(id, "", "", p, m, err)) return false;
    llm::Request req;
    {
        Lock lk(mu_);
        SessionRt* r = rt(id);
        if (!r) { if (err) *err = "no such session"; return false; }
        const AgentInfo* a = agents_.get(r->info.agent);
        if (!a) a = agents_.get("build");
        if (!a) { if (err) *err = "no such agent"; return false; }
        // The session's own instructions and tools, so a provider that
        // caches prompts reads the chat from its cache.
        req.model = m.id;
        req.system = system_prompt(r->info, *a, m);
        req.tools = tool_specs(id, *a, m);
        if (m.options.is_object()) req.extra_body = m.options;
        // A copy: the chat may go on while this is answered.
        req.messages = build_history(r->info, *p, m);
    }
    llm::Message u;
    u.role = llm::Role::User;
    u.text = "The user has a side question about the conversation so far. Answer it directly and briefly, in Markdown, from what "
             "is already known here. Reply with text only: no tool runs for this one, and nothing is to be done or changed.\n\n" + question;
    req.messages.push_back(std::move(u));
    if (m.output > 0) req.max_tokens = std::min<int64_t>(m.output, 16000);
    auto prov = llm::make_provider(make_llm_config(*p, m, &config_));
    llm::Result res = prov->chat(req, {}, nullptr);
    if (usage) *usage = res.usage;
    if (res.usage.input + res.usage.output > 0) {
        const double spent = (m.cost_input * (double)std::max<int64_t>(0, res.usage.input - res.usage.cache_read) +
                              m.cost_output * (double)res.usage.output + m.cost_cache_read * (double)res.usage.cache_read +
                              m.cost_cache_write * (double)res.usage.cache_write) / 1e6;
        if (cost) *cost = spent;
        Lock lk(mu_);
        if (SessionRt* r = rt(id)) {
            r->info.cost += spent;
            touch(*r);
        }
    }
    answer = trim(res.text);
    if (!res.ok()) { if (err) *err = res.error; return false; }
    if (answer.empty()) { if (err) *err = "the model gave no answer: ask it again"; return false; }
    return true;
}

// ─────────────────────────────── rules / models ───────────────────────────────

Ruleset Engine::rules_for(const std::string& session_id, const std::string& agent) {
    Lock lk(mu_);
    Ruleset rules = default_rules();
    rules.insert(rules.end(), config_.permissions.begin(), config_.permissions.end());
    if (const AgentInfo* a = agents_.get(agent)) rules.insert(rules.end(), a->permissions.begin(), a->permissions.end());
    if (SessionRt* r = rt(session_id)) rules.insert(rules.end(), r->info.approvals.begin(), r->info.approvals.end());
    return rules;
}

bool Engine::resolve(const std::string& session_id, const std::string& agent_override, const std::string& model_override,
                     const ProviderInfo*& provider, ModelInfo& model, std::string* err) {
    Lock lk(mu_);
    SessionRt* r = rt(session_id);
    std::string ref = model_override;
    if (ref.empty()) {
        const AgentInfo* a = agents_.get(!agent_override.empty() ? agent_override : r ? r->info.agent : "build");
        if (a && !a->model.empty()) ref = a->model;
    }
    if (ref.empty() && r) ref = r->info.model;
    if (ref.empty()) ref = config_.effective_model();
    if (ref.empty()) {
        if (err) *err = "No model configured. Add an API key with /connect (or set \"model\" in opencodenx.json).";
        return false;
    }
    if (!config_.resolve_model(ref, provider, model)) {
        if (err) *err = "Unknown model '" + ref + "'. Pick one with /models.";
        return false;
    }
    // "provider/model#high" in the config names a variant, like an effort.
    size_t hash = ref.find('#', ref.find('/'));
    if (hash != std::string::npos && hash + 1 < ref.size()) model.reasoning_effort = ref.substr(hash + 1);
    if (!provider->supported() || model.api == "none") {
        if (err) *err = provider->name + (provider->supported() ? "'s model " + model.id : std::string()) +
                        " uses an API OpenCodeNX can't speak on the console yet. Pick another model with /models.";
        return false;
    }
    if (!provider->usable(model)) {
        if (err) *err = "No API key for " + provider->name + ". Add one with /connect" + (provider->env.empty() ? "" : " (or set " + provider->env + ")") + ".";
        return false;
    }
    return true;
}

bool Engine::model_supports_images(const std::string& session_id) {
    const ProviderInfo* p;
    ModelInfo m;
    return resolve(session_id, "", "", p, m, nullptr) && m.images;
}

// ─────────────────────────────── prompts ───────────────────────────────

// The session's queue as the WebUI and the console show it.
static Json queue_json(const std::string& id, const std::deque<PromptInput>& q) {
    Json items = Json::array();
    for (const auto& p : q) {
        if (p.synthetic) continue;
        Json it = Json::object();
        it["id"] = p.queue_id;
        it["text"] = p.text;
        it["files"] = (int64_t)p.files.size();
        it["steer"] = p.steer;
        it["parked"] = p.parked;
        items.push_back(it);
    }
    return Json::object().set("sessionID", id).set("items", items);
}

bool Engine::prompt(const PromptInput& in, std::string* err) {
    Lock lk(mu_);
    SessionRt* r = rt(in.session_id);
    if (!r) { if (err) *err = load_errors_.count(in.session_id) ? load_errors_[in.session_id] : "unknown session"; return false; }
    if (r->info.lean && !r->info.log_gen) {   // start_log failed as it opened
        if (err) *err = "The SD card didn't take a change to this chat's file: is it full?";
        return false;
    }
    if (r->info.archived) {   // written in again: back in the lists
        r->info.archived = 0;
        emit_session(r->info);
    }
    PromptInput q = in;
    q.queue_id = new_id("que");
    q.parked = false;
    // A prompt sent while the session is idle runs now, ahead of prompts a
    // stopped turn left parked; one sent while it works waits its turn.
    bool waits = r->worker_running || r->busy;
    if (waits) r->queue.push_back(q);
    else r->queue.push_front(q);
    if (waits) emit("session.queue", queue_json(in.session_id, r->queue));
    if (!r->worker_running) {
        r->worker_running = true;
        std::string id = in.session_id;
        // Never run here, under the lock, when no thread can be made (short
        // of memory): every other request would wait for the whole turn.
        if (!platform::try_spawn_thread([this, id] { worker(id); }, 1024 * 1024)) {
            r->worker_running = false;
            for (auto it = r->queue.begin(); it != r->queue.end(); ++it)
                if (it->queue_id == q.queue_id) {
                    r->queue.erase(it);
                    break;
                }
            if (waits) emit("session.queue", queue_json(in.session_id, r->queue));
            if (err) *err = "Not enough memory left to start it: try again in a moment";
            return false;
        }
    }
    return true;
}

// The next prompt to run: one the user steered, else the first one not
// parked.
static bool take_next(std::deque<PromptInput>& q, PromptInput& out) {
    for (int pass = 0; pass < 2; pass++)
        for (auto it = q.begin(); it != q.end(); ++it) {
            if (it->parked || (pass == 0 && !it->steer)) continue;
            out = *it;
            q.erase(it);
            return true;
        }
    return false;
}

void Engine::worker(const std::string& id) {
    for (;;) {
        PromptInput in;
        {
            Lock lk(mu_);
            SessionRt* r = rt(id);
            if (!r) return;
            if (!take_next(r->queue, in)) {
                r->worker_running = false;
                cv_.notify_all();
                return;
            }
            emit("session.queue", queue_json(id, r->queue));
        }
        std::string err;
        bool ok = false, failed = false, memory = false;
        std::string what;
        // A thread's exception used to end it without a word: the session
        // stayed busy for good ("Working" in the overlay, Stop doing
        // nothing) and the next prompts waited behind it.
        try {
            ok = run_turn(id, in, nullptr, &err);
        } catch (const std::bad_alloc&) {
            failed = memory = true;
        } catch (const std::exception& e) {
            failed = true;
            try { what = e.what(); } catch (...) {}
        } catch (...) {
            failed = true;
        }
        if (failed) {
            turn_failed(id, what, memory);
            continue;
        }
        if (!ok && !err.empty()) {
            Json p = Json::object();
            p["sessionID"] = id;
            p["error"] = err;
            emit("session.error", p);
        }
    }
}

void Engine::turn_failed(const std::string& id, const std::string& what, bool out_of_memory) {
    try {
        std::string why;
        {
            Lock lk(mu_);
            SessionRt* r = rt(id);
            if (!r) return;
            why = out_of_memory ? (lean_.cut ? "The chat agent ran out of memory and stopped here. Nothing is lost: OpenCodeNX carries it on when it "
                                               "opens, or send a message and it goes on here."
                                             : "Not enough memory for this turn: send a message to go on.")
                                : "The turn stopped on an error" + (what.empty() ? std::string(".") : ": " + what);
            MessageInfo* m = nullptr;
            if (!r->info.messages.empty() && r->info.messages.back().role == "assistant" && !r->info.messages.back().completed)
                m = &r->info.messages.back();
            if (!m) {
                MessageInfo n;
                n.id = new_id("msg");
                n.role = "assistant";
                n.agent = r->info.agent;
                n.created = now_ms();
                r->info.messages.push_back(n);
                m = &r->info.messages.back();
            }
            m->completed = now_ms();
            m->error = why;
            m->finish = "error";
            for (auto& p : m->parts) {
                if (!p.time_end) p.time_end = m->completed;
                if (p.type == "tool" && (p.state.status == "pending" || p.state.status == "running")) {
                    p.state.status = "error";
                    p.state.error = why;
                }
            }
            emit_message(r->info, *m);
        }
#if OC_TURN_NOTES
        if (note)
            note("turn in " + id + " failed: " + (out_of_memory ? std::string("out of memory") : what.empty() ? "an error" : what) +
                 (t_where[0] ? " (" + std::string(t_where) + ")" : std::string()) + "; " + heap_text());
#endif
        end_turn(id);
        if (out_of_memory && lean_.cut) leave_to_app(id);
        Json e = Json::object();
        e["sessionID"] = id;
        e["error"] = why;
        emit("session.error", e);
    } catch (...) {
        // Short of memory even now: at least the session is free again.
        Lock lk(mu_);
        if (SessionRt* r = rt(id)) {
            r->busy = false;
            r->abort = false;
        }
        cv_.notify_all();
    }
}

std::vector<PromptInput> Engine::queued(const std::string& id) {
    Lock lk(mu_);
    SessionRt* r = rt(id);
    std::vector<PromptInput> out;
    if (!r) return out;
    for (const auto& p : r->queue)
        if (!p.synthetic) out.push_back(p);
    return out;
}

bool Engine::queue_remove(const std::string& id, const std::string& qid, PromptInput* out) {
    Lock lk(mu_);
    SessionRt* r = rt(id);
    if (!r) return false;
    for (auto it = r->queue.begin(); it != r->queue.end(); ++it) {
        if (it->queue_id != qid) continue;
        if (out) *out = *it;
        r->queue.erase(it);
        emit("session.queue", queue_json(id, r->queue));
        return true;
    }
    return false;
}

bool Engine::queue_send(const std::string& id, const std::string& qid) {
    Lock lk(mu_);
    SessionRt* r = rt(id);
    if (!r) return false;
    auto it = r->queue.begin();
    while (it != r->queue.end() && it->queue_id != qid) ++it;
    if (it == r->queue.end()) return false;
    if (r->busy && !r->abort) {
        it->steer = true;     // joins the running turn at its next step
        it->parked = false;
    } else {
        // Idle: the parked queue runs again, this prompt first.
        PromptInput p = *it;
        r->queue.erase(it);
        p.steer = false;
        r->queue.push_front(p);
        for (auto& q : r->queue) q.parked = false;
        if (!r->worker_running) {
            r->worker_running = true;
            platform::spawn_thread([this, id] { worker(id); }, 1024 * 1024);
        }
    }
    emit("session.queue", queue_json(id, r->queue));
    return true;
}

bool Engine::queue_order(const std::string& id, const std::vector<std::string>& ids) {
    Lock lk(mu_);
    SessionRt* r = rt(id);
    if (!r) return false;
    std::deque<PromptInput> out;
    for (const auto& qid : ids)
        for (auto it = r->queue.begin(); it != r->queue.end(); ++it)
            if (it->queue_id == qid) { out.push_back(*it); r->queue.erase(it); break; }
    for (auto& p : r->queue) out.push_back(p);
    r->queue.swap(out);
    emit("session.queue", queue_json(id, r->queue));
    return true;
}

bool Engine::prompt_sync(const PromptInput& in, std::string* out_text, std::string* err) {
    {
        Lock lk(mu_);
        SessionRt* r = rt(in.session_id);
        if (!r) { if (err) *err = "unknown session"; return false; }
        while (r->worker_running) cv_.wait_for(lk, std::chrono::milliseconds(100));
        r->worker_running = true;
    }
    bool ok = false;
    try {
        ok = run_turn(in.session_id, in, out_text, err);
    } catch (const std::bad_alloc&) {
        // A subagent's turn, in its parent's thread: this session ends
        // too, and the parent's turn learns why.
        turn_failed(in.session_id, "", true);
        if (err) *err = "Not enough memory for the subagent's turn";
    } catch (...) {
        turn_failed(in.session_id, "", false);
        if (err) *err = "The subagent's turn stopped on an error";
    }
    Lock lk(mu_);
    if (SessionRt* r = rt(in.session_id)) {
        r->worker_running = false;
        bool runnable = false;
        for (const auto& q : r->queue) runnable = runnable || !q.parked;
        if (runnable) {
            r->worker_running = true;
            std::string id = in.session_id;
            platform::spawn_thread([this, id] { worker(id); }, 1024 * 1024);
        }
    }
    cv_.notify_all();
    return ok;
}

std::string Engine::activity(const std::string& id) {
    Lock lk(mu_);
    auto it = sessions_.find(id);
    return it == sessions_.end() ? std::string() : it->second->activity;
}

void Engine::set_activity(const std::string& id, const std::string& a) {
    {
        Lock lk(mu_);
        auto it = sessions_.find(id);
        if (it == sessions_.end() || it->second->activity == a) return;
        it->second->activity = a;
    }
    Json p = Json::object();
    p["sessionID"] = id;
    p["activity"] = a;
    emit("session.activity", p);
}

bool Engine::busy(const std::string& id) {
    Lock lk(mu_);
    // Not through rt(), which opens the chat's file: one that isn't in memory
    // isn't working, and the session list asks this of every chat there is.
    auto it = sessions_.find(id);
    return it != sessions_.end() && (it->second->busy || it->second->worker_running);
}

std::vector<std::string> Engine::busy_ids() {
    std::vector<std::string> ids;
    Lock lk(mu_);
    for (auto& kv : sessions_)
        if (kv.second->busy || kv.second->worker_running) ids.push_back(kv.first);
    return ids;
}

std::vector<std::string> Engine::at_work(const std::string& session) {
    std::vector<std::string> ids;
    Lock lk(mu_);
    for (auto& kv : sessions_) {
        if (!kv.second->busy && !kv.second->worker_running && kv.first != session) continue;
        // A subagent works for its parent's turn: the parent carries on.
        std::string cur = kv.first;
        for (int depth = 0; depth < 32; depth++) {
            SessionRt* r = rt(cur);
            if (!r || r->info.parent_id.empty()) break;
            cur = r->info.parent_id;
        }
        if (std::find(ids.begin(), ids.end(), cur) == ids.end()) ids.push_back(cur);
    }
    return ids;
}

bool Engine::save_resume(const std::string& why, const std::string& session) {
    Json ids = Json::array();
    for (const auto& id : at_work(session)) ids.push_back(id);
    bool ok = false;
    if (ids.size()) {
        Json j = Json::object().set("time", (int64_t)time(nullptr)).set("sessions", ids);
        if (!why.empty()) j["why"] = why;
        {
            Lock lk(mu_);
            if (!closing_for_.empty()) j["for"] = closing_for_;
        }
        ok = vfs::write_file(data_dir_ + "/resume.json", j.dump());
        if (!ok) return false;   // resume-live.json still says it
    }
    Lock lk(mu_);
    if (!noted_.empty()) vfs::remove_file(data_dir_ + "/resume-live.json");
    noted_.clear();
    return ok;
}

void Engine::note_working(uint64_t pid) {
    std::vector<std::string> ids = at_work();
    int64_t now = platform::uptime_ms();
    Lock lk(mu_);
    std::string path = data_dir_ + "/resume-live.json";
    if (ids.empty()) {
        if (!noted_.empty()) vfs::remove_file(path);
        noted_.clear();
        carried_.clear();
        return;
    }
    if (ids == noted_ && now - noted_at_ < 60000) return;
    noted_ = ids;
    noted_at_ = now;
    Json list = Json::array(), tries = Json::object();
    for (const auto& id : ids) list.push_back(id);
    for (auto it = carried_.begin(); it != carried_.end();) {
        if (std::find(ids.begin(), ids.end(), it->first) == ids.end()) { it = carried_.erase(it); continue; }
        tries[it->first] = it->second;
        ++it;
    }
    vfs::write_file_atomic(path, Json::object().set("time", (int64_t)time(nullptr)).set("up", now / 1000)
                                     .set("pid", (double)pid).set("sessions", list).set("tries", tries).dump());
}

void Engine::leave_to_app(const std::string& id) {
    std::string path = data_dir_ + "/resume-app.json", text, top = id;
    {
        Lock lk(mu_);
        for (int depth = 0; depth < 32; depth++) {   // a subagent's: its parent carries on
            SessionRt* r = rt(top);
            if (!r || r->info.parent_id.empty()) break;
            top = r->info.parent_id;
        }
    }
    Json ids = Json::array();
    if (vfs::read_file(path, text)) {
        const Json was = Json::parse_or(text);
        for (const auto& s : was["sessions"].elements())
            if (s.str() != top && ids.size() < 8) ids.push_back(s);
    }
    ids.push_back(top);
    vfs::write_file(path, Json::object().set("time", (int64_t)time(nullptr)).set("sessions", ids).dump());
}

int Engine::resume_saved(int64_t max_age_s, bool others_gone) {
    std::string path = data_dir_ + "/resume.json", live = data_dir_ + "/resume-live.json", text, cut;
    int n = 0;
    // Read first: the sysmodule may be turning it into the other one now.
    if (others_gone && vfs::read_file(live, cut)) vfs::remove_file(live);
    if (!lean_.cut && vfs::read_file(data_dir_ + "/resume-app.json", text)) {
        vfs::remove_file(data_dir_ + "/resume-app.json");
        Json j = Json::parse_or(text);
        int64_t age = (int64_t)time(nullptr) - j["time"].integer(0);
        for (const auto& id : j["sessions"].elements()) {
            if (age < 0 || age > 86400) break;
            bool as_left = false;   // still at the turn that stopped
            with_session(id.str(), [&](const SessionInfo& s) {
                as_left = !s.messages.empty() && s.messages.back().finish == "error";
            });
            PromptInput in;
            in.session_id = id.str();
            in.synthetic = true;
            in.text = "Your last turn ran in the background chat agent while OpenCodeNX was closed, and stopped when it had no memory left. "
                      "OpenCodeNX is open again, with room for it: carry on with the task from where you stopped. If you were driving "
                      "the console, look at its screen first, since it may have moved on.";
            if (as_left && !busy(in.session_id) && prompt(in)) n++;
        }
        text.clear();
    }
    auto carry_on = [&](const std::string& note) {
        Json j = Json::parse_or(note);
        int64_t age = (int64_t)time(nullptr) - j["time"].integer(0);
        if (age < 0 || age > max_age_s) return;
        std::string closed_for = j["for"].str();
        // resume-live.json's: whoever wrote it ended without a word, or the
        // console did (it had been on for longer than it is now).
        bool killed = j["pid"].is_number(), console_too = killed && j["up"].integer(0) > platform::uptime_ms() / 1000;
        for (const auto& id : j["sessions"].elements()) {
            PromptInput in;
            in.session_id = id.str();
            in.synthetic = true;
            int tries = killed ? (int)j["tries"][in.session_id].integer(0) : 0;
            if (in.session_id.empty() || tries >= kMaxCarried || busy(in.session_id)) continue;
            in.text = j["why"].str() == "reboot"
                          ? "The console has restarted, as you asked with the power tool, and is up again. Carry on with the task "
                            "from where you stopped; look at the console's screen or state first, since it has just started."
                      : console_too
                          ? "The console went off or crashed while you were working, so your last turn was cut off, and it is on again. "
                            "Carry on with the task from where you stopped; look at the console's screen or state first, since it has "
                            "just started, and if your last step is what brought it down, go about it another way."
                      : killed
                          ? "OpenCodeNX was ended while you were working (closed from the HOME menu or Settings, or a crash), so your last "
                            "turn was cut off. If a step of yours did that, that step went through. Carry on with the task from where you "
                            "stopped; look at the console's screen first, since it has moved on."
                      : !closed_for.empty()
                          ? "OpenCodeNX closed " + closed_for + ", and you carry on in the background without it. Look at the console's screen to "
                            "see what is open now, and go on with the task from there."
                          : "OpenCodeNX closed or opened while you were working, so your last turn was cut off. Carry on with the task "
                            "from where you stopped; if you were driving the console, look at its screen first, since it may have "
                            "moved on.";
            if (!prompt(in)) continue;
            n++;
            Lock lk(mu_);
            if (killed) carried_[in.session_id] = tries + 1;
        }
    };
    if (vfs::read_file(path, text)) {
        vfs::remove_file(path);
        carry_on(text);
    }
    if (!cut.empty()) carry_on(cut);
    return n;
}

void Engine::abort(const std::string& id) {
    std::vector<std::string> kids;
    {
        Lock lk(mu_);
        SessionRt* r = rt(id);
        if (!r) return;
        // Prompts queued behind the turn wait, parked, for the user to send
        // them again (OpenCode keeps a stopped session's queue).
        bool any = false;
        for (auto& q : r->queue) {
            any = any || !q.parked;
            q.parked = true;
            q.steer = false;
        }
        if (any) emit("session.queue", queue_json(id, r->queue));
        if (r->busy) r->abort = true;
        for (auto& kv : sessions_)
            if (kv.second->info.parent_id == id && kv.second->busy && !bg_sessions_.count(kv.first)) kids.push_back(kv.first);
        cv_.notify_all();
    }
    for (const auto& k : kids) abort(k);
}

void Engine::wait_idle(const std::string& id) {
    Lock lk(mu_);
    for (;;) {
        SessionRt* r = rt(id);
        if (!r || (!r->busy && !r->worker_running)) return;
        cv_.wait_for(lk, std::chrono::milliseconds(100));
    }
}

// What the history of a model call is made from, worked out once: where it
// starts, which old tool outputs are left out, which pictures go.
struct Engine::HistoryPlan {
    size_t start = 0, last_user = 0, skip_images = 0;
    // What the model is sent was cut down (SessionRt::trim): the message
    // put before `start` (the user's own, when what's sent starts inside
    // their turn), and how long a text may be.
    size_t lead = (size_t)-1, cap = 0;
    size_t units(size_t messages) const { return messages - start + (lead != (size_t)-1); }
    size_t at(size_t unit) const { return lead == (size_t)-1 ? start + unit : unit ? start + unit - 1 : lead; }
    std::vector<uint32_t> images_before;   // the tools' pictures before each message (from start), with a cap
    std::set<std::string> pruned;
    std::string provider;
    bool send_reasoning = false, anthropic = false, images = false;
};

bool Engine::run_turn(const std::string& id, const PromptInput& in, std::string* out_text, std::string* err) {
    let_go_idle(id);
    if (!push_user_message(id, in, false, err)) return false;

    // Title in the background (first prompt only).
    {
        Lock lk(mu_);
        SessionRt* r = rt(id);
        if (r && !r->info.title_generated && r->info.parent_id.empty()) {
            r->info.title_generated = true;   // claimed
            helpers_++;
            platform::spawn_thread([this, id] {
                try {
                    maybe_title(id);
                } catch (...) {
                }
                helpers_--;
            });
        }
    }

#if OC_TURN_NOTES
    int64_t t0 = now_ms();
    if (note) note("turn in " + id + " started");
    t_where[0] = 0;
#endif
    bool ok = false;
    for (int tries = 0;; tries++) {
        try {
            ok = run_loop(id, err);
            break;
        } catch (const std::bad_alloc&) {
            // The chat agent, short of memory: less of the chat stays in it,
            // and the turn goes on from where it was.
            if (!lean_.cut || tries >= 4) throw;
            std::this_thread::sleep_for(std::chrono::milliseconds(200 * tries));
            close_unfinished(id);
            size_t others = let_go_idle(id);
            std::string what;
            fit_chat(id, true, &what);
            if (others) what += ", " + std::to_string(others) + (others == 1 ? " other chat let go" : " other chats let go");
#if OC_TURN_NOTES
            if (note) note("short of memory in " + id + " (" + std::string(t_where) + "): " + what + ", going on; " + heap_text());
#endif
        }
    }
#if OC_TURN_NOTES
    if (note) {
        char took[32];
        snprintf(took, sizeof took, "%.1f s", (double)(now_ms() - t0) / 1000.0);
        note("turn in " + id + (ok ? std::string(" ended after ") + took
                                   : std::string(" failed after ") + took + ": " + (err && !err->empty() ? *err : std::string("no reason given"))));
    }
#endif
    if (out_text) {
        Lock lk(mu_);
        const MessageInfo* last = rt(id) ? rt(id)->info.last_assistant() : nullptr;
        *out_text = last ? last->plain_text() : "";
    }
    end_turn(id);
    return ok;
}

// The session idle again, its turn over (or cut short).
void Engine::end_turn(const std::string& id) {
    bool stopped = false;
    {
        Lock lk(mu_);
        if (SessionRt* r = rt(id)) stopped = r->abort;
    }
    console::pad_done(*this, id, stopped);   // the virtual controller, if this turn used it
    Lock lk(mu_);   // held throughout: a prompt sent now is "busy" after this "idle"
    SessionRt* r = rt(id);
    if (!r) return;
    r->busy = false;
    r->abort = false;
    touch(*r);
    set_activity(id, "");
    Json st = Json::object();
    st["sessionID"] = id;
    st["status"] = "idle";
    emit("session.status", st);
    emit("session.idle", Json::object().set("sessionID", id));
    cv_.notify_all();
}

bool Engine::push_user_message(const std::string& id, const PromptInput& in, bool steer, std::string* err) {
    {
        Lock lk(mu_);
        SessionRt* r = rt(id);
        if (!r) { if (err) *err = "unknown session"; return false; }
        if (!steer) {
            r->abort = false;
            r->busy = true;
        }
        SessionInfo& s = r->info;
        // A new prompt makes the undone turns unreachable.
        s.redo.clear();
        s.redo_left_out = false;
        if (!in.agent.empty() && agents_.get(in.agent)) s.agent = in.agent;
        if (!in.model.empty()) s.model = in.model;
        r->turn_variant = in.variant == "default" ? "" : in.variant;

        MessageInfo u;
        u.id = new_id("msg");
        if (in.message_id.size() > 4 && in.message_id.size() <= 64 && starts_with(in.message_id, "msg_") &&
            std::all_of(in.message_id.begin(), in.message_id.end(),
                        [](char c) { return isalnum((unsigned char)c) || c == '_' || c == '-'; }) &&
            !s.message(in.message_id))
            u.id = in.message_id;
        u.role = "user";
        u.agent = s.agent;
        u.model = s.model;
        u.variant = r->turn_variant;
        u.created = u.completed = now_ms();
        u.synthetic = in.synthetic;
        Part tp;
        tp.id = new_id("prt");
        tp.type = "text";
        tp.text = in.text;
        tp.synthetic = in.synthetic;
        u.parts.push_back(tp);

        // @file and @agent mentions.
        std::set<std::string> seen;
        const std::string& t = in.text;
        for (size_t i = 0; i < t.size(); i++) {
            if (t[i] != '@' || (i > 0 && !isspace((unsigned char)t[i - 1]))) continue;
            size_t e = i + 1;
            while (e < t.size() && !isspace((unsigned char)t[e])) e++;
            std::string tok = t.substr(i + 1, e - i - 1);
            while (!tok.empty() && strchr(",.;:!?)\"'", tok.back())) tok.pop_back();
            if (tok.empty() || seen.count(tok)) continue;
            seen.insert(tok);
            std::string range;
            size_t hash = tok.find('#');
            std::string ptxt = hash == std::string::npos ? tok : tok.substr(0, hash);
            if (hash != std::string::npos) range = tok.substr(hash + 1);
            std::string vp = vfs::normalize(s.cwd, ptxt);
            if (vfs::exists(vp)) {
                Json args = Json::object();
                args["filePath"] = vp;
                if (!range.empty()) {
                    if (range[0] == 'L') range = range.substr(1);
                    auto dash = range.find('-');
                    long a = atol(range.c_str());
                    long b = dash == std::string::npos ? a : atol(range.c_str() + dash + 1 + (range[dash + 1] == 'L' ? 1 : 0));
                    if (a > 0) {
                        args["offset"] = (double)a;
                        args["limit"] = (double)std::max(1L, b - a + 1);
                    }
                }
                Part fp;
                fp.id = new_id("prt");
                fp.type = "file";
                fp.path = vp;
                std::string ext = vfs::extension(vp);
                bool image = ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".gif" || ext == ".webp";
                if (image) {
                    fp.mime = ext == ".png" ? "image/png" : ext == ".gif" ? "image/gif" : ext == ".webp" ? "image/webp" : "image/jpeg";
                    std::string data;
                    if (vfs::stat(vp).size < 8u * 1024 * 1024 && vfs::read_file(vp, data)) fp.data = base64_encode(data);
                    u.parts.push_back(fp);
                    continue;
                }
                fp.mime = vfs::is_dir(vp) ? "inode/directory" : "text/plain";
                u.parts.push_back(fp);
                if (Tool* rt_tool = tools_.get("read")) {
                    ToolContext ctx;
                    ctx.engine = this;
                    ctx.session_id = id;
                    ctx.cwd = s.cwd;
                    ToolResult res;
                    lk.unlock();
                    res = rt_tool->execute(args, ctx);
                    lk.lock();
                    Part sp;
                    sp.id = new_id("prt");
                    sp.type = "text";
                    sp.synthetic = true;
                    sp.text = "Called the read tool with the following input: " + args.dump() + "\n" + res.output;
                    u.parts.push_back(sp);
                }
                continue;
            }
            const AgentInfo* a = agents_.get(tok);
            if (a && a->is_subagent() && !a->disabled) {
                Part sp;
                sp.id = new_id("prt");
                sp.type = "text";
                sp.synthetic = true;
                sp.text = "Use the task tool with subagent_type=\"" + tok + "\" to handle the user's request above.";
                u.parts.push_back(sp);
                continue;
            }
            // A skill named with @ is loaded with the prompt, as the skill tool would.
            bool skill = false;
            for (const auto& k : skills_) skill |= k.name == tok;
            if (Tool* st = skill ? tools_.get("skill") : nullptr) {
                Json args = Json::object();
                args["name"] = tok;
                ToolContext ctx;
                ctx.engine = this;
                ctx.session_id = id;
                ctx.cwd = s.cwd;
                lk.unlock();
                ToolResult res = st->execute(args, ctx);
                lk.lock();
                Part sp;
                sp.id = new_id("prt");
                sp.type = "text";
                sp.synthetic = true;
                sp.text = res.output;
                u.parts.push_back(sp);
            }
        }
        for (const auto& f : in.files) {
            Part p = f;
            if (p.id.empty()) p.id = new_id("prt");
            if (p.type.empty()) p.type = "file";
            u.parts.push_back(p);
        }
        s.messages.push_back(u);
        touch(*r);
        emit_session(s);
        emit_message(s, s.messages.back());
        for (const auto& p : s.messages.back().parts) emit_part(s, s.messages.back(), p);
        if (!steer) {
            set_activity(id, "thinking");
            Json st = Json::object();
            st["sessionID"] = id;
            st["status"] = "busy";
            emit("session.status", st);
        }
    }
    return true;
}

bool Engine::run_loop(const std::string& id, std::string* err) {
    bool compacted_for_overflow = false;
    {
        Lock lk(mu_);
        if (SessionRt* r = rt(id)) r->leak_nudges = 0;
    }
    for (int step_no = 1;; step_no++) {
        const ProviderInfo* provider = nullptr;
        ModelInfo model;
        AgentInfo agent;
        int max_steps;
        {
            Lock lk(mu_);
            SessionRt* r = rt(id);
            if (!r) return false;
            if (r->abort) return true;
            std::string agent_name = r->info.agent;
            for (auto it = r->info.messages.rbegin(); it != r->info.messages.rend(); ++it)
                if (it->role == "user") { agent_name = it->agent; break; }
            const AgentInfo* a = agents_.get(agent_name);
            if (!a) a = agents_.get("build");
            agent = *a;
            max_steps = agent.steps > 0 ? agent.steps : config_.max_steps;
        }
        if (!resolve(id, agent.name, "", provider, model, err)) {
            Lock lk(mu_);
            if (SessionRt* r = rt(id)) {
                MessageInfo m;
                m.id = new_id("msg");
                m.role = "assistant";
                m.agent = agent.name;
                m.created = m.completed = now_ms();
                m.error = err ? *err : "no model";
                r->info.messages.push_back(m);
                touch(*r);
                emit_message(r->info, r->info.messages.back());
            }
            return false;
        }
        // Auto-compaction before the context overflows.
        bool need_compact = false;
        {
            Lock lk(mu_);
            SessionRt* r = rt(id);
            need_compact = r && config_.auto_compact && needs_compaction(r->info, model);
        }
        if (need_compact) {
            std::string cerr;
            if (!summarize(id, true, &cerr) && err) *err = "compaction failed: " + cerr;
        }
        bool keep_going = false;
        std::string serr;
        bool ok = step(id, agent, *provider, model, step_no, step_no >= max_steps, keep_going, &serr);
        if (!ok) {
            if (serr == "context_overflow") {
                std::string cerr;
                if (!compacted_for_overflow) {
                    compacted_for_overflow = true;
                    if (summarize(id, true, &cerr)) continue;
                }
                // No summary: the newest half of what was sent goes, then
                // half of that, until the model takes it.
                {
                    Lock lk(mu_);
                    SessionRt* r = rt(id);
                    if (r && !r->abort && r->trim < 8) {
                        r->trim++;
                        continue;
                    }
                }
                serr = "This model takes less than your last message on its own: pick one with a larger context";
            }
            if (err) *err = serr;
            return false;
        }
        if (!keep_going) return true;
        // Follow-ups sent while the agent works: with "steer" they join the
        // turn here, between two steps, so the next call sees them (OpenCode's
        // follow-up setting); with "queue" they wait for the turn to end.
        // A prompt the user steered from the queue joins the same way.
        for (;;) {
            PromptInput next;
            {
                Lock lk(mu_);
                SessionRt* r = rt(id);
                if (!r || r->abort) break;
                bool all = config_.followup == "steer", found = false;
                for (auto it = r->queue.begin(); it != r->queue.end(); ++it) {
                    if (it->parked || it->synthetic || !(all || it->steer)) continue;
                    next = *it;
                    r->queue.erase(it);
                    found = true;
                    break;
                }
                if (!found) break;
                emit("session.queue", queue_json(id, r->queue));
            }
            push_user_message(id, next, true, nullptr);
        }
    }
}

// ─────────────────────────────── one model call ───────────────────────────────

// Builds the provider config for an LLM call. Claude.ai logins (OAuth) carry
// their token plus the callbacks that persist and re-read it, so the provider
// can refresh it in the background and stay consistent across threads.
static llm::ProviderConfig make_llm_config(const ProviderInfo& p, const ModelInfo& m, Config* cfg) {
    llm::ProviderConfig pc;
    pc.id = p.id;
    pc.api = model_api(p, m);
    pc.base_url = model_base_url(p, m);
    pc.api_key = p.api_key;
    // OpenCode Zen's free models answer to the key "public" (what OpenCode
    // sends when no key is set).
    if (pc.api_key.empty() && !p.has_oauth() && p.keyless && m.free) pc.api_key = "public";
    pc.headers = p.headers;
    if (p.has_oauth()) {
        pc.oauth_access = p.oauth_access;
        pc.oauth_refresh = p.oauth_refresh;
        pc.oauth_expires = p.oauth_expires;
        pc.on_oauth_saved = [cfg, id = p.id](const std::string& access, const std::string& refresh, int64_t expires_at) {
            if (cfg) cfg->set_oauth(id, access, refresh, expires_at);
        };
        pc.on_oauth_reload = [cfg, id = p.id](std::string& access, std::string& refresh, int64_t& expires_at) {
            if (!cfg) return false;
            const ProviderInfo* p = cfg->provider(id);
            if (!p || !p->has_oauth()) return false;
            access = p->oauth_access;
            refresh = p->oauth_refresh;
            expires_at = p->oauth_expires;
            return true;
        };
    }
    return pc;
}

bool Engine::step(const std::string& id, const AgentInfo& agent, const ProviderInfo& provider, const ModelInfo& model, int step_no,
                  bool last_step, bool& keep_going, std::string* err) {
    keep_going = false;
    OC_WHERE("making model call %d", step_no);
    if (lean_.cut) fit_chat(id, false);
    llm::Request req;
    std::string msg_id;
    // Where a model call's time goes (the chat agent's notes): waiting for
    // the session, and making its messages, as the request is written.
    struct Writing {
        int step = 0, pass = 0;
        int64_t wait_us = 0, make_us = 0;
    };
    auto writing = std::make_shared<Writing>();
    writing->step = step_no;
    std::shared_ptr<HistoryPlan> plan;
    std::atomic<bool>* abort_flag = nullptr;
    {
        Lock lk(mu_);
        SessionRt* r = rt(id);
        if (!r) return false;
        abort_flag = &r->abort;
        SessionInfo& s = r->info;
        req.model = model.id;
        req.system = system_prompt(s, agent, model);
        if (last_step)
            req.system += "\n\n# Step limit reached\nThis is the last step allowed for this request. Do not call tools. Reply with text "
                          "only: summarise what was done and list what remains, so the user can continue.";
        // The chat's messages are made one at a time as the request goes:
        // the history is never copied whole (a long chat's is MBs, and the
        // chat agent has a few). Nothing before this turn's new message
        // changes meanwhile: what would change it waits while it's busy.
        {
            plan = history_plan(s, provider, model, r->trim);
            req.history_units = plan->units(s.messages.size());
            size_t units = req.history_units;
            req.history = [this, id, plan, units, writing](size_t i, std::vector<llm::Message>& out) {
                if (i == 0) {
                    writing->pass++;
                    OC_WHERE("model call %d: %s its request", writing->step, writing->pass == 1 ? "sizing" : "writing");
                }
                int64_t t0 = now_us();
                Lock hl(mu_);
                int64_t t1 = now_us();
                auto it = sessions_.find(id);
                if (it != sessions_.end() && plan->at(i) < it->second->info.messages.size())
                    history_unit(it->second->info, *plan, plan->at(i), out);
                writing->wait_us += t1 - t0;
                writing->make_us += now_us() - t1;
                if (i + 1 == units && writing->pass >= 2) OC_WHERE("model call %d: waiting for its answer", writing->step);
            };
        }
        if (!last_step) req.tools = tool_specs(id, agent, model);
        req.temperature = agent.temperature >= 0 ? agent.temperature : model.temperature;
        req.top_p = agent.top_p;
        if (model.output > 0) req.max_tokens = std::min<int64_t>(model.output, 64000);
        if (model.options.is_object()) req.extra_body = model.options;
        // The variant picked with /effort, else the effort the agent or the
        // model's config names.
        std::string variant_id;
        {
            auto it = config_.model_variants.find(provider.id + "/" + model.id);
            if (!r->turn_variant.empty()) variant_id = r->turn_variant;
            else if (it != config_.model_variants.end()) variant_id = it->second;
            Variant v;
            if (pick_variant(provider, model, variant_id, !agent.reasoning_effort.empty() ? agent.reasoning_effort : model.reasoning_effort, v)) {
                apply_variant(v, req);
                variant_id = v.id;
            } else {
                variant_id.clear();
            }
        }

        MessageInfo m;
        m.id = new_id("msg");
        m.role = "assistant";
        m.agent = agent.name;
        m.model = provider.id + "/" + model.id;
        m.variant = variant_id;
        m.created = now_ms();
        s.messages.push_back(m);
        msg_id = m.id;
        touch(*r, false);
        emit_message(s, s.messages.back());
    }
    (void)step_no;
    plugin_request_hooks(id, agent, provider, model, req);

    llm::ProviderConfig pc = make_llm_config(provider, model, &config_);
    auto llm_provider = llm::make_provider(pc);

    // Streaming state.
    [[maybe_unused]] int64_t call_start = now_ms(), first_word = 0;
    std::string text_part, reasoning_part;
    std::map<int, std::string> tool_parts;   // stream index -> part id
    int64_t last_emit = 0;

    auto with_msg = [&](const std::function<void(SessionInfo&, MessageInfo&)>& fn) {
        Lock lk(mu_);
        SessionRt* r = rt(id);
        if (!r) return;
        MessageInfo* m = r->info.message(msg_id);
        if (!m) return;
        fn(r->info, *m);
        r->version++;
    };
    auto append = [&](std::string& part_id, const char* type, const std::string& delta) {
        if (!first_word) {
            first_word = now_ms();
            OC_WHERE("model call %d: reading its answer", step_no);
        }
        with_msg([&](SessionInfo& s, MessageInfo& m) {
            Part* p = part_id.empty() ? nullptr : s.part(m.id, part_id);
            if (!p) {
                Part np;
                np.id = new_id("prt");
                np.type = type;
                np.time_start = now_ms();
                m.parts.push_back(np);
                p = &m.parts.back();
                part_id = np.id;
                emit_part(s, m, *p);
            }
            p->text += delta;
            p->version++;
            Json d = Json::object();
            d["sessionID"] = s.id;
            d["messageID"] = m.id;
            d["partID"] = p->id;
            d["field"] = "text";
            d["delta"] = delta;
            emit("message.part.delta", d);
        });
    };
    llm::Callbacks cb;
    // A tool call the model writes as text (DeepSeek's DSML...) stays off
    // the screen; it is run as a call once the answer is in.
    llm::LeakFilter leak;
    cb.on_text = [&](const std::string& d) {
        std::string shown = leak.feed(d);
        if (!shown.empty()) append(text_part, "text", shown);
    };
    cb.on_reasoning = [&](const std::string& d) { append(reasoning_part, "reasoning", d); };
    cb.on_tool_start = [&](int index, const std::string& call_id, const std::string& name) {
        if (!first_word) {
            first_word = now_ms();
            OC_WHERE("model call %d: reading its answer", step_no);
        }
        with_msg([&](SessionInfo& s, MessageInfo& m) {
            Part p;
            p.id = new_id("prt");
            p.type = "tool";
            p.call_id = call_id;
            p.tool = name;
            p.state.status = "pending";
            p.time_start = now_ms();
            m.parts.push_back(p);
            tool_parts[index] = p.id;
            emit_part(s, m, m.parts.back());
        });
    };
    cb.on_tool_delta = [&](int index, const std::string& d) {
        with_msg([&](SessionInfo& s, MessageInfo& m) {
            auto it = tool_parts.find(index);
            if (it == tool_parts.end()) return;
            Part* p = s.part(m.id, it->second);
            if (!p) return;
            p->state.raw_input += d;
            p->version++;
            int64_t now = now_ms();
            if (now - last_emit > 150) {
                last_emit = now;
                emit_part(s, m, *p);
            }
        });
    };

    // Drops what was streamed so far, to make the call again.
    auto restart = [&] {
        with_msg([&](SessionInfo&, MessageInfo& m) { m.parts.clear(); });
        leak = llm::LeakFilter();
        text_part.clear();
        reasoning_part.clear();
        tool_parts.clear();
        first_word = 0;
        writing->pass = 0;
    };
    llm::Result res;
    int squeezes = 0;
    for (int attempt = 0;; attempt++) {
        OC_WHERE("model call %d", step_no);
        try {
            res = llm_provider->chat(req, cb, abort_flag);
        } catch (const std::bad_alloc&) {
            // Short of memory (the chat agent): less of the chat stays in it
            // (the files keep it whole), and the call is made again. Its
            // messages change places, so the request is planned again.
            std::string what;
            if (!lean_.cut || squeezes >= 4) throw;
            squeezes++;
            restart();
            bool went = fit_chat(id, true, &what);
            if (!went && squeezes > 2) throw;
            {
                Lock lk(mu_);
                SessionRt* r = rt(id);
                if (!r || r->info.messages.empty() || r->info.messages.back().id != msg_id) throw;
                // Without the answer being written, which is the last.
                *plan = *history_plan(r->info, provider, model, r->trim);
                req.history_units = plan->units(r->info.messages.size()) - 1;
            }
#if OC_TURN_NOTES
            if (note) note("short of memory at model call " + std::to_string(step_no) + ": " + what + ", trying again; " + heap_text());
#endif
            attempt--;
            continue;
        }
        OC_WHERE("taking model call %d's answer", step_no);
        if (res.ok() || abort_flag->load()) break;
        if (res.context_overflow) break;
        // Keyless free use refused (limit reached, or not offered here):
        // retrying won't help, a key will.
        if (pc.api_key == "public" && (res.http_status == 401 || res.http_status == 403 || res.http_status == 429 ||
                                       contains(res.error, "FreeUsageLimit") || contains(to_lower(res.error), "free usage"))) {
            res.error += "\n\nOpenCode Zen's free models without an account are limited. Connect a free OpenCode key "
                         "(opencode.ai/auth), which keeps free models at $0, or another provider with /connect.";
            res.retryable = false;
            break;
        }
        if (!res.retryable || attempt >= 5) break;
        // Retry with backoff; drop what was streamed so far.
        int64_t delay = std::min<int64_t>(30000, 2000LL << attempt);
        restart();
        Json st = Json::object();
        st["sessionID"] = id;
        st["status"] = "retry";
        st["attempt"] = attempt + 1;
        st["message"] = res.error;
        st["next"] = (double)(now_ms() + delay);
        emit("session.status", st);
        for (int64_t waited = 0; waited < delay && !abort_flag->load(); waited += 100)
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        if (abort_flag->load()) break;
        Json busy = Json::object();
        busy["sessionID"] = id;
        busy["status"] = "busy";
        emit("session.status", busy);
    }

    bool aborted = abort_flag->load();
#if OC_TURN_NOTES
    if (note) {
        auto secs = [](int64_t ms) {
            char b[32];
            snprintf(b, sizeof b, "%.1f s", (double)ms / 1000.0);
            return std::string(b);
        };
        std::string line = "model call " + std::to_string(step_no) + " (" + provider.id + "/" + model.id + ", " +
                           std::to_string(req.units()) + " messages): ";
        // The request: its size, when it was all sent, and how much of that
        // was waiting for the session and making its messages.
        if (res.sent_bytes)
            line += std::to_string((res.sent_bytes + 1023) / 1024) + " KB sent" +
                    (res.sent_at ? " after " + secs(res.sent_at - call_start) : std::string(", not all")) + " (made in " +
                    secs(writing->make_us / 1000) + (writing->wait_us >= 100000 ? ", waited " + secs(writing->wait_us / 1000) : std::string()) +
                    "), ";
        if (first_word) line += "first word after " + secs(first_word - call_start) + ", ";
        line += aborted ? "stopped" : res.ok() ? "answered" : "failed: " + utf8_truncate(res.error, 300);
        note(line + " in " + secs(now_ms() - call_start) + "; " + heap_text());
    }
#endif
    {
        std::string held = leak.flush();
        std::vector<llm::ToolCall> leaked;
        std::string clean = res.text;
        if (!aborted && res.ok() && res.tool_calls.empty() && leak.saw_markup() && !req.tools.empty() &&
            llm::extract_leaked_calls(clean, leaked, req.tools)) {
            res.text = clean;
            res.tool_calls = std::move(leaked);
            res.finish_reason = "tool_calls";
            with_msg([&](SessionInfo& s, MessageInfo& m) {
                Part* p = text_part.empty() ? nullptr : s.part(m.id, text_part);
                if (!p) return;
                p->text = clean;
                p->version++;
                emit_part(s, m, *p);
            });
        } else if (!held.empty()) {
            // Markup that isn't a call we can read: hidden when the model is
            // about to be asked to call the tool again (below); otherwise it
            // wasn't a call after all.
            bool nudge = false;
            if (!aborted && res.ok() && res.tool_calls.empty() && !req.tools.empty() && leak.saw_markup()) {
                Lock lk(mu_);
                SessionRt* r = rt(id);
                nudge = r && r->leak_nudges < 2;
            }
            if (!nudge) append(text_part, "text", held);
        }
    }
    std::vector<std::string> run_parts;
    {
        Lock lk(mu_);
        SessionRt* r = rt(id);
        if (!r) return false;
        SessionInfo& s = r->info;
        MessageInfo* m = s.message(msg_id);
        if (!m) return false;
        m->completed = now_ms();
        m->tokens = res.usage;
        m->finish = aborted ? "aborted" : res.finish_reason;
        // Claude.ai subscriptions are flat-rate: no API cost to add up.
        double cost = provider.has_oauth() ? 0.0 :
                       (model.cost_input * (double)std::max<int64_t>(0, res.usage.input - res.usage.cache_read) +
                       model.cost_output * (double)res.usage.output + model.cost_cache_read * (double)res.usage.cache_read +
                       model.cost_cache_write * (double)res.usage.cache_write) / 1e6;
        m->cost = cost;
        s.cost += cost;
        s.tokens.input += res.usage.input;
        s.tokens.output += res.usage.output;
        s.tokens.reasoning += res.usage.reasoning;
        s.tokens.cache_read += res.usage.cache_read;
        s.tokens.cache_write += res.usage.cache_write;
        // Non-streamed content (some providers): make sure the parts exist.
        if (!res.text.empty() && text_part.empty()) {
            Part p;
            p.id = new_id("prt");
            p.type = "text";
            p.text = res.text;
            m->parts.push_back(p);
        }
        if (!res.reasoning.empty() && reasoning_part.empty()) {
            Part p;
            p.id = new_id("prt");
            p.type = "reasoning";
            p.text = res.reasoning;
            m->parts.insert(m->parts.begin(), p);
        }
        for (auto& p : m->parts) {
            p.time_end = now_ms();
            if (p.type == "reasoning" && !res.reasoning_signature.empty()) p.signature = res.reasoning_signature;
        }
        // Reconcile tool calls with the streamed parts.
        for (const auto& tc : res.tool_calls) {
            Part* p = nullptr;
            for (auto& q : m->parts)
                if (q.type == "tool" && q.call_id == tc.id) p = &q;
            if (!p) {
                Part np;
                np.id = new_id("prt");
                np.type = "tool";
                np.call_id = tc.id;
                np.tool = tc.name;
                m->parts.push_back(np);
                p = &m->parts.back();
            }
            p->tool = tc.name;
            p->state.raw_input = tc.arguments;
            std::string perr;
            Json input;
            std::string args = trim(tc.arguments);
            if (args.empty()) args = "{}";
            if (!Json::parse(args, input, &perr, false) || !input.is_object()) {
                p->state.status = "error";
                p->state.error = "Invalid JSON arguments for " + tc.name + ": " + perr + ". Send a valid JSON object.";
                p->state.input = Json::object();
            } else {
                p->state.input = input;
                p->state.status = aborted ? "error" : "pending";
                if (aborted) p->state.error = "Aborted";
                else run_parts.push_back(p->id);
            }
        }
        // Tool parts that never got a final call (stream cut): close them.
        for (auto& p : m->parts) {
            if (p.type != "tool" || p.state.status != "pending") continue;
            if (std::find(run_parts.begin(), run_parts.end(), p.id) == run_parts.end()) {
                p.state.status = "error";
                p.state.error = aborted ? "Aborted" : "The tool call was incomplete";
            }
        }
        if (!res.ok() && !aborted) {
            m->error = res.error;
            if (res.context_overflow) {
                // Drop the failed message; the caller compacts and retries.
                s.messages.erase(std::remove_if(s.messages.begin(), s.messages.end(), [&](const MessageInfo& x) { return x.id == msg_id; }),
                                 s.messages.end());
                touch(*r);
                Json p = Json::object();
                p["sessionID"] = id;
                p["messageID"] = msg_id;
                emit("message.removed", p);
                if (err) *err = "context_overflow";
                return false;
            }
        }
        if (aborted && m->error.empty()) m->error = "Aborted";
        touch(*r);
        emit_message(s, *m);
        for (const auto& p : m->parts) emit_part(s, *m, p);
        if (!res.ok() && !aborted) {
            if (err) *err = res.error;
            return false;
        }
    }
    if (aborted) return true;

    bool halt = false;
    for (const auto& pid : run_parts) {
        if (abort_flag->load()) {
            Lock lk(mu_);
            SessionRt* r = rt(id);
            if (Part* p = r ? r->info.part(msg_id, pid) : nullptr) {
                p->state.status = "error";
                p->state.error = "Aborted";
            }
            continue;
        }
        if (halt) {
            Lock lk(mu_);
            SessionRt* r = rt(id);
            if (Part* p = r ? r->info.part(msg_id, pid) : nullptr) {
                p->state.status = "error";
                p->state.error = "Skipped: the user rejected an earlier tool call";
            }
            continue;
        }
        execute_tool(id, msg_id, pid, agent, halt);
    }
    {
        Lock lk(mu_);
        if (SessionRt* r = rt(id)) {
            touch(*r);
            if (MessageInfo* m = r->info.message(msg_id)) emit_message(r->info, *m);
        }
    }
    keep_going = !run_parts.empty() && !halt && !abort_flag->load();
    // A tool call with broken JSON also deserves another round.
    if (!keep_going && !halt && !abort_flag->load() && !res.tool_calls.empty()) keep_going = true;
    // Tool-call markup in the answer that couldn't be read as a call (a new
    // form of it, or cut off): rather than end the turn on it, tell the model
    // and let it call the tool again, twice at most in a turn.
    if (!keep_going && !abort_flag->load() && res.tool_calls.empty() && !req.tools.empty() &&
        llm::leaked_markup_start(res.text) != std::string::npos) {
        Lock lk(mu_);
        SessionRt* r = rt(id);
        if (r && r->leak_nudges < 2) {
            r->leak_nudges++;
            MessageInfo c;
            c.id = new_id("msg");
            c.role = "user";
            c.agent = r->info.agent;
            c.model = r->info.model;
            c.synthetic = true;
            c.created = c.completed = now_ms();
            Part tp;
            tp.id = new_id("prt");
            tp.type = "text";
            tp.synthetic = true;
            tp.text = "Your last reply wrote a tool call as text (markup in the answer), so it did not run. Make the call again "
                      "through the tool-calling interface, not as text, and carry on with the task.";
            c.parts.push_back(tp);
            r->info.messages.push_back(c);
            touch(*r);
            keep_going = true;
        }
    }
    return true;
}

// ─────────────────────────────── tools ───────────────────────────────

std::vector<llm::ToolSpec> Engine::tool_specs(const std::string& session_id, const AgentInfo& agent, const ModelInfo& m) {
    std::vector<llm::ToolSpec> out;
    if (agent.no_tools || !m.tools) return out;
    Ruleset rules = rules_for(session_id, agent.name);
    for (const auto& t : tools_.all()) {
        std::string n = t->name();
        if (!t->available() || !t->offered(*this) || !agent.tool_enabled(n)) continue;
        if (config_.tools_enabled.is_object() && config_.tools_enabled.has(n) && !config_.tools_enabled[n].boolean(true)) continue;
        const char* a = tool_action(n);
        if (disabled_by_rules(rules, a ? a : n)) continue;
        out.push_back({n, t->describe(*this), t->schema()});
    }
    // The plugins' tools, under their own names, as in OpenCode.
    std::set<std::string> named;
    for (const auto& s : out) named.insert(s.name);
    for (const auto& d : plugins_->tools()) {
        if (!agent.tool_enabled(d.id) || tools_.get(d.id) || !named.insert(d.id).second) continue;
        if (config_.tools_enabled.is_object() && config_.tools_enabled.has(d.id) && !config_.tools_enabled[d.id].boolean(true)) continue;
        if (disabled_by_rules(rules, d.id)) continue;
        out.push_back({d.id, d.description.empty() ? "The " + d.name + " tool of a plugin" : d.description, d.schema});
    }
    // The MCP servers' tools, under OpenCode's names (server_tool).
    for (const auto& d : mcp_->tools()) {
        if (!agent.tool_enabled(d.id) || tools_.get(d.id)) continue;
        if (config_.tools_enabled.is_object() && config_.tools_enabled.has(d.id) && !config_.tools_enabled[d.id].boolean(true)) continue;
        if (disabled_by_rules(rules, d.id)) continue;
        out.push_back({d.id, d.description.empty() ? "The " + d.name + " tool of the MCP server " + d.server : d.description, d.schema});
    }
    return out;
}

std::vector<llm::ToolSpec> Engine::offered_tools(const std::string& session_id, const std::string& agent) {
    const AgentInfo* a = agents_.get(agent);
    if (!a) return {};
    ModelInfo m;
    m.tools = true;
    return tool_specs(session_id, *a, m);
}

void Engine::execute_tool(const std::string& id, const std::string& msg_id, const std::string& part_id, const AgentInfo& agent, bool& halt) {
    std::string tool_name, call_id, cwd;
    Json input;
    std::atomic<bool>* abort_flag = nullptr;
    {
        Lock lk(mu_);
        SessionRt* r = rt(id);
        Part* p = r ? r->info.part(msg_id, part_id) : nullptr;
        if (!p) return;
        tool_name = p->tool;
        call_id = p->call_id;
        input = p->state.input;
        cwd = r->info.cwd;
        abort_flag = &r->abort;
    }
    OC_WHERE("the %s tool", tool_name.c_str());
    auto finish = [&](const ToolResult& res) {
        // Images go to files of their own (before the lock: it's card I/O),
        // so the session file stays small.
        Json atts = Json::array();
        for (const auto& img : res.images) {
            Json j = Json::object();
            j["mime"] = img.mime;
            std::string name;
            if (store_.put_blob(id, img.base64, name)) j["blob"] = name;
            else j["data"] = img.base64;
            atts.push_back(j);
        }
        Lock lk(mu_);
        SessionRt* r = rt(id);
        Part* p = r ? r->info.part(msg_id, part_id) : nullptr;
        if (!p) return;
        p->state.status = res.error ? "error" : "completed";
        if (res.error) p->state.error = res.output;
        else p->state.output = res.output;
        if (!res.title.empty()) p->state.title = res.title;
        if (res.metadata.is_object())
            for (const auto& kv : res.metadata.items()) p->state.metadata[kv.first] = kv.second;
        if (!res.images.empty()) p->state.metadata["attachments"] = atts;
        p->state.end = now_ms();
        p->time_end = p->state.end;
        p->version++;
        MessageInfo* m = r->info.message(msg_id);
        touch(*r);
        if (m) emit_part(r->info, *m, *p);
    };

    Tool* tool = tools_.get(tool_name);
    std::unique_ptr<Tool> mcp_tool;
    mcp::ToolDef mcp_def;
    if (!tool && plugins_->find(tool_name, mcp_def)) {
        mcp_tool = make_mcp_tool(*plugins_, mcp_def, true);
        tool = mcp_tool.get();
    }
    if (!tool && mcp_->find(tool_name, mcp_def)) {
        mcp_tool = make_mcp_tool(*mcp_, mcp_def);
        tool = mcp_tool.get();
    }
    if (!tool || !agent.tool_enabled(tool_name)) {
        std::vector<std::string> names;
        for (const auto& t : tools_.all()) names.push_back(t->name());
        finish(ToolResult::fail("Unknown tool '" + tool_name + "'. Available tools: " + join(names, ", ")));
        return;
    }

    ToolContext ctx;
    ctx.engine = this;
    ctx.session_id = id;
    ctx.message_id = msg_id;
    ctx.part_id = part_id;
    ctx.call_id = call_id;
    ctx.agent = agent.name;
    ctx.cwd = cwd;
    ctx.cancel = abort_flag;
    bool user_rejected = false;
    std::string reject_feedback;
    ctx.ask = [&](const PermissionNeed& need, std::string* why) {
        std::string w;
        bool ok = check_permission(ctx, tool_name, need, &w);
        if (!ok && starts_with(w, "rejected")) {
            user_rejected = true;
            size_t colon = w.find(':');
            if (colon != std::string::npos) reject_feedback = trim(w.substr(colon + 1));
        }
        if (why) *why = w;
        return ok;
    };
    ctx.snapshot = [&](const std::string& vpath) { record_snapshot(id, msg_id, vpath); };
    ctx.update = [&](const std::string& title, const Json& meta) {
        Lock lk(mu_);
        SessionRt* r = rt(id);
        Part* p = r ? r->info.part(msg_id, part_id) : nullptr;
        if (!p) return;
        if (!title.empty()) p->state.title = title;
        if (meta.is_object())
            for (const auto& kv : meta.items()) p->state.metadata[kv.first] = kv.second;
        p->version++;
        r->version++;
        if (MessageInfo* m = r->info.message(msg_id)) emit_part(r->info, *m, *p);
    };

    {
        Lock lk(mu_);
        SessionRt* r = rt(id);
        Part* p = r ? r->info.part(msg_id, part_id) : nullptr;
        if (!p) return;
        p->state.status = "running";
        p->state.start = now_ms();
        p->state.title = tool->title(input);
        p->version++;
        touch(*r, false);
        if (MessageInfo* m = r->info.message(msg_id)) emit_part(r->info, *m, *p);
    }

    // Doom-loop guard: the same call three times in a row.
    {
        int same = 0;
        Lock lk(mu_);
        SessionRt* r = rt(id);
        std::string sig = tool_name + input.dump();
        bool stop = false;
        for (auto mit = r->info.messages.rbegin(); mit != r->info.messages.rend() && !stop; ++mit) {
            if (mit->role != "assistant") { if (mit->role == "user" && !mit->synthetic) break; continue; }
            for (auto pit = mit->parts.rbegin(); pit != mit->parts.rend(); ++pit) {
                if (pit->type != "tool" || pit->id == part_id) continue;
                if (pit->tool + pit->state.input.dump() == sig) same++;
                else { stop = true; break; }
            }
        }
        lk.unlock();
        if (same >= 2) {
            PermissionNeed n;
            n.action = "doom_loop";
            n.resources = {tool_name};
            n.title = "The agent is calling " + tool_name + " with the same input for the third time. Continue?";
            n.always = {tool_name};
            std::string why;
            if (!ctx.ask(n, &why)) {
                if (user_rejected && reject_feedback.empty()) halt = true;
                finish(ToolResult::fail("Stopped: repeated identical tool call. " + why));
                return;
            }
        }
    }

    // Plugins' tool.execute.before: they may change the arguments, or stop the call.
    Json hook_in = Json::object();
    hook_in["tool"] = tool_name;
    hook_in["sessionID"] = id;
    hook_in["messageID"] = msg_id;
    hook_in["callID"] = call_id;
    hook_in["agent"] = agent.name;
    if (plugin_has("tool.execute.before")) {
        Json out = Json::object().set("args", input);
        std::string perr;
        if (!plugin_hook("tool.execute.before", hook_in, out, &perr)) {
            finish(ToolResult::fail(perr.empty() ? "A plugin stopped this call." : perr));
            return;
        }
        if (out["args"].is_object() && out["args"].dump() != input.dump()) {
            input = out["args"];
            Lock lk(mu_);
            SessionRt* r = rt(id);
            Part* p = r ? r->info.part(msg_id, part_id) : nullptr;
            if (p) {
                p->state.input = input;
                p->version++;
            }
        }
    }

    for (const auto& need : tool->permissions(input, ctx)) {
        std::string why;
        if (!ctx.ask(need, &why)) {
            if (user_rejected && reject_feedback.empty()) halt = true;
            std::string msg = user_rejected ? "The user rejected this action" + (reject_feedback.empty() ? std::string(".") : " with this feedback: " + reject_feedback)
                                            : "Permission denied: " + why;
            finish(ToolResult::fail(msg));
            return;
        }
    }

    if (tool_name != "console") console::pad_elsewhere(*this, id);
    ToolResult res;
    try {
        res = tool->execute(input, ctx);
    } catch (const std::exception& e) {
        res = ToolResult::fail(std::string("The tool crashed: ") + e.what());
    }
    if (user_rejected && reject_feedback.empty() && res.error) halt = true;
    // Plugins' tool.execute.after: they may change what the model reads.
    if (plugin_has("tool.execute.after")) {
        hook_in["args"] = input;
        Json out = Json::object();
        out["title"] = res.title;
        out["output"] = res.output;
        out["metadata"] = res.metadata.is_object() ? res.metadata : Json::object();
        if (res.error) out["error"] = true;
        if (plugin_hook("tool.execute.after", hook_in, out)) {
            if (out["title"].is_string()) res.title = out["title"].str();
            if (out["output"].is_string()) res.output = out["output"].str();
            if (out["metadata"].is_object()) res.metadata = out["metadata"];
        }
    }
    // Cap anything a tool returns (most tools already do).
    size_t cap = (size_t)std::max<int64_t>(config_.tool_max_bytes * 2, 16 * 1024);
    if (res.output.size() > cap) res.output = truncate_output(res.output, cap, (size_t)config_.tool_max_lines * 2, tool_output_path(call_id));
    finish(res);
}

bool Engine::check_permission(ToolContext& ctx, const std::string& tool, const PermissionNeed& need, std::string* why) {
    Ruleset rules = rules_for(ctx.session_id, ctx.agent);
    Effect e = evaluate_all(rules, need.action, need.resources.empty() ? std::vector<std::string>{"*"} : need.resources);
    if (e == Effect::Deny) {
        if (why) *why = "a permission rule denies " + need.action + " for " + join(need.resources, ", ");
        return false;
    }
    if (e == Effect::Allow) return true;
    bool system = false;
    if (need.action == "edit" || need.action == "install" || need.action == "uninstall")
        for (const auto& res : need.resources)
            if (is_system_path(res)) system = true;
    if (need.metadata["system"].boolean(false)) system = true;
    {
        Lock lk(mu_);
        bool covered = !system || config_.expert_mode;
        if (config_.auto_approve && covered && need.action != "power" && need.action != "doom_loop") return true;
    }
    // Plugins' permission.ask may allow or deny before the user is asked.
    if (plugin_has("permission.ask") && need.action != "doom_loop") {
        Json in = Json::object();
        in["type"] = need.action;
        Json pat = Json::array();
        for (const auto& r : need.resources) pat.push_back(r);
        in["pattern"] = pat;
        in["sessionID"] = ctx.session_id;
        in["messageID"] = ctx.message_id;
        in["callID"] = ctx.call_id;
        in["agent"] = ctx.agent;
        in["tool"] = tool;
        in["title"] = need.title;
        in["metadata"] = need.metadata.is_object() ? need.metadata : Json::object();
        Json out = Json::object().set("status", "ask");
        if (plugin_hook("permission.ask", in, out)) {
            std::string st = out["status"].str("ask");
            if (st == "allow") return true;
            if (st == "deny") {
                if (why) *why = out["message"].str("a plugin denies " + need.action + " for " + join(need.resources, ", "));
                return false;
            }
        }
    }
    PermissionRequest req;
    req.id = new_id("per");
    req.session_id = ctx.session_id;
    req.message_id = ctx.message_id;
    req.call_id = ctx.call_id;
    req.tool = tool;
    req.action = need.action;
    req.resources = need.resources;
    req.always = need.always.empty() ? need.resources : need.always;
    req.title = need.title.empty() ? need.action + " " + join(need.resources, ", ") : need.title;
    req.metadata = need.metadata.is_object() ? need.metadata : Json::object();
    if (system) req.metadata["system"] = true;
    req.created = now_ms();
    {
        Lock lk(mu_);
        permissions_.push_back(req);
    }
    std::string was = activity(ctx.session_id);
    set_activity(ctx.session_id, OC_TEXT("waiting for permission"));
    emit("permission.asked", req.to_json());
    console::pad_elsewhere(*this, ctx.session_id);
    std::string reply, message;
    {
        Lock lk(mu_);
        SessionRt* r = rt(ctx.session_id);
        for (;;) {
            auto it = permission_replies_.find(req.id);
            if (it != permission_replies_.end()) {
                reply = it->second;
                message = permission_messages_[req.id];
                permission_replies_.erase(it);
                permission_messages_.erase(req.id);
                break;
            }
            if ((r && r->abort) || (ctx.cancel && ctx.cancel->load())) { reply = "abort"; break; }
            cv_.wait_for(lk, std::chrono::milliseconds(200));
            r = rt(ctx.session_id);
        }
        permissions_.erase(std::remove_if(permissions_.begin(), permissions_.end(), [&](const PermissionRequest& p) { return p.id == req.id; }),
                           permissions_.end());
    }
    if (!was.empty()) set_activity(ctx.session_id, was);
    if (reply == "once" || reply == "always") return true;
    if (reply == "abort") {
        if (why) *why = "aborted";
        Json p = Json::object();
        p["sessionID"] = ctx.session_id;
        p["requestID"] = req.id;
        p["reply"] = "reject";
        emit("permission.replied", p);
        return false;
    }
    if (why) *why = "rejected" + (message.empty() ? std::string() : ": " + message);
    return false;
}

std::string Engine::root_session(const std::string& id) {
    Lock lk(mu_);
    std::string cur = id;
    for (int depth = 0; depth < 32; depth++) {
        SessionRt* r = rt(cur);
        if (!r || r->info.parent_id.empty()) break;
        cur = r->info.parent_id;
    }
    return cur;
}

std::vector<PermissionRequest> Engine::pending_permissions(const std::string& session_id) {
    Lock lk(mu_);
    std::vector<PermissionRequest> out;
    for (const auto& p : permissions_)
        if (session_id.empty() || p.session_id == session_id) out.push_back(p);
    return out;
}

bool Engine::reply_permission(const std::string& id, const std::string& reply, const std::string& message) {
    Json ev = Json::object();
    {
        Lock lk(mu_);
        auto it = std::find_if(permissions_.begin(), permissions_.end(), [&](const PermissionRequest& p) { return p.id == id; });
        if (it == permissions_.end()) return false;
        std::string r = reply == "always" || reply == "once" ? reply : "reject";
        permission_replies_[id] = r;
        permission_messages_[id] = message;
        PermissionRequest req = *it;
        if (r == "always") {
            if (SessionRt* s = rt(req.session_id)) {
                // Apply to the whole session family (parent and subagents).
                std::string root = req.session_id;
                for (SessionRt* cur = s; cur && !cur->info.parent_id.empty();) {
                    root = cur->info.parent_id;
                    cur = rt(root);
                }
                for (auto& kv : sessions_) {
                    SessionInfo& si = kv.second->info;
                    bool family = si.id == root || si.parent_id == root || si.id == req.session_id;
                    if (!family) continue;
                    for (const auto& pat : req.always) si.approvals.push_back({req.action, pat, Effect::Allow});
                    touch(*kv.second);
                }
                // Other pending requests now covered are answered too.
                for (const auto& other : permissions_) {
                    if (other.id == id || permission_replies_.count(other.id)) continue;
                    Ruleset approvals;
                    if (SessionRt* os = rt(other.session_id)) approvals = os->info.approvals;
                    if (evaluate_all(approvals, other.action, other.resources) == Effect::Allow) permission_replies_[other.id] = "always";
                }
            }
        }
        ev["sessionID"] = req.session_id;
        ev["requestID"] = id;
        ev["reply"] = r;
        cv_.notify_all();
    }
    emit("permission.replied", ev);
    return true;
}

bool Engine::ask_question(ToolContext& ctx, const Json& questions, Json& answers, std::string* err) {
    QuestionRequest q;
    q.id = new_id("que");
    q.session_id = ctx.session_id;
    q.message_id = ctx.message_id;
    q.call_id = ctx.call_id;
    q.questions = questions;
    q.created = now_ms();
    {
        Lock lk(mu_);
        questions_.push_back(q);
    }
    std::string was = activity(ctx.session_id);
    set_activity(ctx.session_id, OC_TEXT("waiting for your answer"));
    emit("question.asked", q.to_json());
    console::pad_elsewhere(*this, ctx.session_id);
    bool answered = false;
    {
        Lock lk(mu_);
        for (;;) {
            auto it = question_replies_.find(q.id);
            if (it != question_replies_.end()) {
                answers = it->second;
                answered = !answers.is_null();
                question_replies_.erase(it);
                break;
            }
            SessionRt* r = rt(ctx.session_id);
            if ((r && r->abort) || ctx.cancelled()) break;
            cv_.wait_for(lk, std::chrono::milliseconds(200));
        }
        questions_.erase(std::remove_if(questions_.begin(), questions_.end(), [&](const QuestionRequest& x) { return x.id == q.id; }), questions_.end());
    }
    if (!was.empty()) set_activity(ctx.session_id, was);
    if (!answered && err) *err = "The user dismissed the question.";
    return answered;
}

std::vector<QuestionRequest> Engine::pending_questions(const std::string& session_id) {
    Lock lk(mu_);
    std::vector<QuestionRequest> out;
    for (const auto& q : questions_)
        if (session_id.empty() || q.session_id == session_id) out.push_back(q);
    return out;
}

bool Engine::reply_question(const std::string& id, const Json& answers) {
    Json ev = Json::object();
    {
        Lock lk(mu_);
        auto it = std::find_if(questions_.begin(), questions_.end(), [&](const QuestionRequest& q) { return q.id == id; });
        if (it == questions_.end()) return false;
        Json a = answers.is_array() ? answers : Json::array();
        question_replies_[id] = a;
        ev["sessionID"] = it->session_id;
        ev["requestID"] = id;
        ev["answers"] = a;
        cv_.notify_all();
    }
    emit("question.replied", ev);
    return true;
}

bool Engine::reject_question(const std::string& id) {
    Json ev = Json::object();
    {
        Lock lk(mu_);
        auto it = std::find_if(questions_.begin(), questions_.end(), [&](const QuestionRequest& q) { return q.id == id; });
        if (it == questions_.end()) return false;
        question_replies_[id] = Json();
        ev["sessionID"] = it->session_id;
        ev["requestID"] = id;
        cv_.notify_all();
    }
    emit("question.rejected", ev);
    return true;
}

bool Engine::run_subagent(ToolContext& ctx, const std::string& agent, const std::string& description, const std::string& prompt,
                          std::string& child_id, std::string& output, std::string* err) {
    if (child_id.empty() || !has_session(child_id)) child_id = create_session(ctx.session_id, description + " (@" + agent + " subagent)", agent);
    {
        Lock lk(mu_);
        if (SessionRt* c = rt(child_id)) {
            c->info.agent = agent;
            c->info.title_generated = true;
        }
    }
    PromptInput in;
    in.session_id = child_id;
    in.text = prompt;
    in.agent = agent;
    // The child stops when the parent is aborted.
    std::atomic<bool> done{false};
    const std::atomic<bool>* parent_cancel = ctx.cancel;
    std::string cid = child_id;
    platform::spawn_thread([this, &done, parent_cancel, cid] {
        while (!done.load()) {
            if (parent_cancel && parent_cancel->load()) { abort(cid); break; }
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
    }, 64 * 1024);
    bool ok = prompt_sync(in, &output, err);
    done = true;
    std::this_thread::sleep_for(std::chrono::milliseconds(120));   // let the watcher see `done`
    if (ctx.cancelled()) {
        if (err) *err = "aborted";
        return false;
    }
    if (ok && output.empty()) {
        Lock lk(mu_);
        if (SessionRt* c = rt(child_id)) {
            const MessageInfo* m = c->info.last_assistant();
            if (m && !m->error.empty()) { if (err) *err = m->error; ok = false; }
        }
        if (ok) output = "(the subagent finished without a text answer)";
    }
    return ok;
}

// ─────────────────────────────── history → request ───────────────────────────────

size_t Engine::let_go_idle(const std::string& keep) {
    if (!lean_.cut) return 0;
    Lock lk(mu_);
    size_t n = 0;
    for (auto it = sessions_.begin(); it != sessions_.end();) {
        const SessionRt& r = *it->second;
        bool in_files = !r.save_pending && r.saved_full && r.info.log_gen;
        if (it->first == keep || r.busy || r.worker_running || !r.queue.empty() || !in_files) {
            ++it;
        } else {
            it = sessions_.erase(it);
            n++;
        }
    }
    return n;
}

bool Engine::fit_chat(const std::string& id, bool less, std::string* what) {
    if (!lean_.cut) return false;   // OpenCodeNX itself has GBs
    size_t used, budget;
    {
        Lock lk(mu_);
        SessionRt* r = rt(id);
        if (!r) return false;
        if (!r->budget) r->budget = lean_.budget;
        used = SessionStore::memory(r->info.messages);
        // Halved from what the chat takes: a budget it was well within
        // wouldn't free anything.
        if (less) r->budget = std::max<size_t>(32 * 1024, std::min(r->budget, used) / 2);
        budget = r->budget;
        if (what) *what = "the chat takes " + std::to_string(used / 1024) + " KB";
        if (used <= budget) return false;
        r->save_pending = true;
    }
    // What was said since the last save goes to the files first: only what
    // is there is cut short here.
    bool wrote = write_pending(true);
    Lock lk(mu_);
    SessionRt* r = rt(id);
    if (!r) return false;
    bool saved = wrote && r->info.log_gen && !r->saved.empty();
    if (!r->info.lean) {
        // From now on its files are only added to.
        if (!saved || !r->saved_full) return false;
        r->info.lean = true;
    }
    size_t n = 0;
    std::vector<std::string> gone;
    size_t went = SessionStore::make_room(r->info.messages, used - budget / 4 * 3, saved, &n, &gone);
    if (!gone.empty()) {
        // Left out of memory, not removed: the files keep them.
        std::set<std::string> ids(gone.begin(), gone.end());
        r->saved.erase(std::remove_if(r->saved.begin(), r->saved.end(), [&](const auto& sv) { return ids.count(sv.first) > 0; }), r->saved.end());
        r->info.dropped += gone.size();
    }
    if (what)
        *what += ", " + std::to_string(n) + " old messages squeezed" + (gone.empty() ? "" : " and " + std::to_string(gone.size()) + " left out") + " (" +
                 std::to_string(went / 1024) + " KB)";
    if (went) r->version++;
    return went > 0;
}

void Engine::close_unfinished(const std::string& id) {
    Lock lk(mu_);
    SessionRt* r = rt(id);
    if (!r || r->info.messages.empty()) return;
    MessageInfo& m = r->info.messages.back();
    if (m.role != "assistant") return;
    bool tools = false;
    for (const auto& p : m.parts) tools = tools || p.type == "tool";
    if (!m.completed && (!tools || m.finish.empty())) {
        // An answer cut off as it came: the call is made again.
        std::string mid = m.id;
        r->info.messages.pop_back();
        touch(*r);
        emit("message.removed", Json::object().set("sessionID", id).set("messageID", mid));
        return;
    }
    if (!m.completed) m.completed = now_ms();
    for (auto& p : m.parts) {
        if (p.type != "tool" || (p.state.status != "pending" && p.state.status != "running")) continue;
        p.state.status = "error";
        p.state.error = "The chat agent ran short of memory here. Try it again, on less at a time (a part of a file, a filtered output).";
        p.time_end = now_ms();
        emit_part(r->info, m, p);
    }
    touch(*r);
    emit_message(r->info, m);
}

std::shared_ptr<Engine::HistoryPlan> Engine::history_plan(const SessionInfo& s, const ProviderInfo& p, const ModelInfo& m, int trim) {
    auto h = std::make_shared<HistoryPlan>();
    h->provider = p.id;
    h->send_reasoning = p.send_reasoning;
    h->anthropic = model_api(p, m) == "anthropic";
    h->images = m.images;
    size_t start = 0;
    for (size_t i = s.messages.size(); i > 0; i--) {
        const MessageInfo& mi = s.messages[i - 1];
        if (mi.summary && mi.error.empty() && !mi.plain_text().empty()) { start = i - 1; break; }
    }
    for (size_t i = start; i < s.messages.size(); i++)
        if (s.messages[i].role == "user") h->last_user = i;
    // More than the model reads: the newest half, a quarter... of it, from
    // a message of the user's, or from inside their last turn with what
    // they sent put first; and long texts cut shorter each time.
    if (trim > 0) {
        size_t all = s.messages.size() - start, keep = std::max<size_t>(1, all >> trim);
        size_t from = s.messages.size() - std::min(keep, all), first = from;
        while (first < s.messages.size() && s.messages[first].role != "user") first++;
        if (first < s.messages.size()) {
            start = first;
        } else {
            start = std::max(from, h->last_user + 1);
            h->lead = h->last_user;
        }
        h->cap = std::max<size_t>(2000, (size_t)200000 >> trim);
    }
    h->start = start;

    // Images the tools returned: with a cap (the chat agent's few MB),
    // only the newest go to the model.
    if (history_images_ > 0 && m.images) {
        size_t n = 0;
        for (size_t i = start; i < s.messages.size(); i++) {
            h->images_before.push_back((uint32_t)n);
            const MessageInfo& mi = s.messages[i];
            if (mi.summary || mi.role == "user") continue;
            for (const auto& part : mi.parts)
                if (part.type == "tool") n += part.state.metadata["attachments"].size();
        }
        if (n > (size_t)history_images_) h->skip_images = n - (size_t)history_images_;
    }

    // Prune old tool outputs: keep the newest ~40k tokens of them.
    int64_t acc = 0;
    for (size_t i = s.messages.size(); i > start; i--) {
        const MessageInfo& mi = s.messages[i - 1];
        if (i - 1 >= h->last_user) continue;   // never the current turn
        for (auto it = mi.parts.rbegin(); it != mi.parts.rend(); ++it) {
            if (it->type != "tool") continue;
            int64_t t = estimate_tokens(it->state.output);
            acc += t;
            if (acc > 40000 && it->state.output.size() > 400) h->pruned.insert(it->id);
        }
    }
    return h;
}

// The model's messages for the chat's i-th message (i >= h.start).
void Engine::history_unit(const SessionInfo& s, const HistoryPlan& h, size_t i, std::vector<llm::Message>& out) {
    const MessageInfo& mi = s.messages[i];
    // Its start and its end, when what is sent was cut down.
    auto capped = [&](std::string& t) {
        if (!h.cap || t.size() <= h.cap) return;
        std::string end = t.substr(t.size() - h.cap / 4);
        while (!end.empty() && ((unsigned char)end[0] & 0xC0) == 0x80) end.erase(0, 1);
        t = utf8_truncate(t, h.cap / 4 * 3) + "\n\n[... the middle is left out to fit the model ...]\n\n" + end;
    };
    if (mi.summary) {
        llm::Message q;
        q.role = llm::Role::User;
        q.text = "What have we done so far? (Older messages were compacted into a summary.)";
        out.push_back(q);
        llm::Message a;
        a.role = llm::Role::Assistant;
        a.text = mi.plain_text();
        out.push_back(a);
        return;
    }
    if (mi.role == "user") {
        llm::Message u;
        u.role = llm::Role::User;
        for (const auto& part : mi.parts) {
            if (part.type == "text") {
                if (!u.text.empty()) u.text += "\n\n";
                u.text += part.text;
            } else if (part.type == "file" && starts_with(part.mime, "image/") && !part.data.empty()) {
                if (h.images) u.images.push_back({part.mime, part.data});
                else u.text += "\n\n[Image " + part.path + " attached, but the current model cannot see images]";
            }
        }
        capped(u.text);
        if (!u.text.empty() || !u.images.empty()) out.push_back(std::move(u));
        return;
    }
    // Assistant.
    llm::Message a;
    a.role = llm::Role::Assistant;
    std::vector<const Part*> tools;
    for (const auto& part : mi.parts) {
        if (part.type == "text" && !part.text.empty()) {
            if (!a.text.empty()) a.text += "\n\n";
            a.text += part.text;
        } else if (part.type == "reasoning") {
            bool same_provider = starts_with(mi.model, h.provider + "/");
            if (same_provider && ((h.send_reasoning && i > h.last_user) || (h.anthropic && !part.signature.empty()))) {
                a.reasoning += part.text;
                a.reasoning_signature = part.signature;
                a.send_reasoning = true;
            }
        } else if (part.type == "tool") {
            tools.push_back(&part);
            llm::ToolCall tc;
            tc.id = part.call_id.empty() ? part.id : part.call_id;
            tc.name = part.tool;
            tc.arguments = part.state.input.is_object() ? part.state.input.dump() : "{}";
            a.tool_calls.push_back(tc);
        }
    }
    if (a.text.empty() && a.tool_calls.empty()) return;
    out.push_back(std::move(a));
    size_t images_seen = h.images_before.empty() || i < h.start ? 0 : h.images_before[i - h.start];
    std::vector<llm::Image> images;
    for (const Part* tp : tools) {
        llm::Message t;
        t.role = llm::Role::Tool;
        t.tool_call_id = tp->call_id.empty() ? tp->id : tp->call_id;
        t.tool_name = tp->tool;
        const ToolState& st = tp->state;
        if (st.status == "completed") t.text = h.pruned.count(tp->id) ? "[Old tool output cleared to save context. Run the tool again if needed.]" : st.output;
        else if (st.status == "error") { t.text = "Error: " + st.error; t.tool_error = true; }
        else { t.text = "[Cut off before it answered. What it was doing may have happened all the same: check before running it again.]"; t.tool_error = true; }
        capped(t.text);
        for (const auto& att : st.metadata["attachments"].elements()) {
            if (!h.images) continue;
            if (images_seen++ < h.skip_images) {
                t.text += "\n[An image this tool returned is left out to save memory.]";
                continue;
            }
            llm::Image img{att["mime"].str(), att["data"].str()};
            if (img.base64.empty() && att["blob"].is_string() && !store_.get_blob(att["blob"].str(), img.base64)) {
                t.text += "\n[An image this tool returned is no longer on the SD card.]";
                continue;
            }
            if (img.base64.empty()) continue;
            if (h.anthropic) t.images.push_back(img);
            else images.push_back(img);
        }
        out.push_back(std::move(t));
    }
    if (!images.empty()) {
        // OpenAI-style tool messages cannot carry images.
        llm::Message u;
        u.role = llm::Role::User;
        u.text = "(Images returned by the tools above.)";
        u.images = std::move(images);
        out.push_back(std::move(u));
    }
}

std::vector<llm::Message> Engine::build_history(const SessionInfo& s, const ProviderInfo& p, const ModelInfo& m) {
    auto h = history_plan(s, p, m);
    std::vector<llm::Message> out;
    for (size_t i = h->start; i < s.messages.size(); i++) history_unit(s, *h, i, out);
    return out;
}

std::function<void(size_t, std::vector<llm::Message>&)> Engine::history_fn(const std::string& id, std::shared_ptr<HistoryPlan> plan) {
    return [this, id, plan](size_t i, std::vector<llm::Message>& out) {
        Lock lk(mu_);
        auto it = sessions_.find(id);
        if (it != sessions_.end() && plan->at(i) < it->second->info.messages.size()) history_unit(it->second->info, *plan, plan->at(i), out);
    };
}

std::string Engine::instructions_text(const SessionInfo& s) {
    std::vector<std::string> files;
    auto add = [&](const std::string& vp) {
        if (vfs::is_file(vp) && std::find(files.begin(), files.end(), vp) == files.end()) files.push_back(vp);
    };
    add(data_dir_ + "/AGENTS.md");
    add(vfs::join(project_dir_, "AGENTS.md"));
    if (s.cwd != project_dir_) add(vfs::join(s.cwd, "AGENTS.md"));
    if (files.empty()) {
        add(data_dir_ + "/CLAUDE.md");
        add(vfs::join(project_dir_, "CLAUDE.md"));
    }
    for (const auto& pat : config_.instructions) {
        if (is_url(pat)) continue;
        std::string vp = vfs::normalize(project_dir_, pat);
        if (!has_glob_chars(vp)) { add(vp); continue; }
        std::string base = vfs::dirname(vp.substr(0, vp.find_first_of("*?[{")) + "x");
        vfs::WalkOptions wo;
        wo.max_depth = 6;
        vfs::walk(base, wo, [&](const std::string& f, const vfs::Entry& e) {
            if (!e.is_dir && glob_match(vp, f)) add(f);
            return files.size() < 20;
        });
    }
    std::string out;
    for (const auto& f : files) {
        std::string text;
        if (vfs::read_file(f, text, 64 * 1024)) out += "\n\nInstructions from: " + f + "\n" + text;
    }
    for (const auto& url : config_.instructions) {
        std::string text;
        if (is_url(url) && vfs::read_file(instructions_cache(url), text, 64 * 1024)) out += "\n\nInstructions from: " + url + "\n" + text;
    }
    return out;
}

std::string Engine::system_prompt(const SessionInfo& s, const AgentInfo& agent, const ModelInfo& model) {
    std::string sys = agent.prompt.empty() ? default_system_prompt() : agent.prompt;
    // The language picked in the settings.
    std::string lang = config_.language.empty() ? "" : "\n\n# Language\nAlways answer the user in " + config_.language +
                                                         ", whatever language the files, tools and earlier messages use.";
    if (agent.no_tools) return sys + lang;
    sys += "\n\n<env>\n";
    sys += "Working folder: " + s.cwd + "\n";
    sys += "OpenCodeNX folder: " + data_dir_ + "\n";
    sys += "Today's date: " + local_time_string(now_ms()).substr(0, 10) + "\n";
    sys += "Model: " + model.name + "\n";
    sys += platform::short_env_summary();
    if (vfs::has_places()) sys += places_prompt(platform::storage_kind());
    sys += "</env>";
    sys += references_text();
    sys += instructions_text(s);
    return sys + lang;
}

// ─────────────────────────────── titles / compaction ───────────────────────────────

void Engine::maybe_title(const std::string& id) {
    std::string first;
    {
        Lock lk(mu_);
        SessionRt* r = rt(id);
        if (!r) return;
        for (const auto& m : r->info.messages)
            if (m.role == "user") { first = m.plain_text(); break; }
    }
    if (trim(first).empty()) return;
    auto fallback = [&] {
        std::string t = trim(first.substr(0, first.find('\n')));
        return utf8_truncate(t, 50) + (t.size() > 50 ? "…" : "");
    };
    std::string title;
    const ProviderInfo* p = nullptr;
    ModelInfo m;
    std::string ref = config_.effective_small_model();
    {
        Lock lk(mu_);
        SessionRt* r = rt(id);
        if (r && !r->info.model.empty() && config_.small_model.empty()) ref = r->info.model;
    }
    if (!ref.empty() && config_.resolve_model(ref, p, m) && p->usable(m) && m.api != "none") {
        llm::Request req;
        req.model = m.id;
        req.system = title_system_prompt();
        llm::Message u;
        u.role = llm::Role::User;
        u.text = "Write a title for a conversation that starts with this message:\n\n" + utf8_truncate(first, 4000);
        req.messages.push_back(u);
        req.max_tokens = m.reasoning ? 2000 : 60;
        llm::ProviderConfig pc = make_llm_config(*p, m, &config_);
        pc.timeout_sec = 60;
        auto prov = llm::make_provider(pc);
        llm::Result res = prov->chat(req, {}, nullptr);
        if (res.ok()) {
            std::string t = trim(res.text);
            // First non-empty line, without quotes or a "Title:" prefix.
            for (const auto& line : split_lines(t))
                if (!trim(line).empty()) { t = trim(line); break; }
            if (starts_with(to_lower(t), "title:")) t = trim(t.substr(6));
            while (!t.empty() && (t.front() == '"' || t.front() == '\'' || t.front() == '*' || t.front() == '#')) t.erase(0, 1);
            while (!t.empty() && (t.back() == '"' || t.back() == '\'' || t.back() == '*' || t.back() == '.')) t.pop_back();
            title = utf8_truncate(trim(t), 80);
        }
    }
    if (title.empty()) title = fallback();
    Lock lk(mu_);
    SessionRt* r = rt(id);
    if (!r) return;
    r->info.title = title;
    r->info.title_generated = true;
    touch(*r);
    emit_session(r->info);
}

bool Engine::needs_compaction(const SessionInfo& s, const ModelInfo& m) {
    const MessageInfo* last = s.last_assistant();
    if (!last || last->summary) return false;
    int64_t used = last->tokens.input + last->tokens.output;
    // The config's own buffer, unless it leaves this model no room.
    int64_t buffer = config_.compaction_buffer_share > 0 ? (int64_t)llround((double)m.context * config_.compaction_buffer_share / 100)
                                                         : config_.compaction_buffer;
    if (buffer >= 0 && buffer < m.context) return used >= m.context - buffer;
    int64_t reserve = std::min<int64_t>(m.output > 0 ? m.output : 8192, 32000);
    int64_t usable = m.context - reserve;
    return usable > 0 && used >= usable * 9 / 10;
}

bool Engine::summarize(const std::string& id, bool automatic, std::string* err) {
    const ProviderInfo* p = nullptr;
    ModelInfo m;
    if (!resolve(id, "", "", p, m, err)) return false;
    const AgentInfo* ca = agents_.get("compaction");
    llm::Request req;
    req.model = m.id;
    req.system = ca ? ca->prompt : compaction_system_prompt();
    std::atomic<bool>* abort_flag = nullptr;
    std::shared_ptr<HistoryPlan> plan;
    std::vector<int64_t> sizes;   // of each of the chat's messages, in characters
    int64_t total = 0;
    size_t count = 0;
    {
        Lock lk(mu_);
        SessionRt* r = rt(id);
        if (!r) return false;
        abort_flag = &r->abort;
        plan = history_plan(r->info, *p, m);
        count = r->info.messages.size();
        for (size_t i = plan->start; i < count; i++) {
            std::vector<llm::Message> made;
            history_unit(r->info, *plan, i, made);
            int64_t n = 0;
            for (const auto& msg : made) {
                n += (int64_t)(msg.text.size() + msg.reasoning.size());
                for (const auto& tc : msg.tool_calls) n += (int64_t)tc.arguments.size();
            }
            sizes.push_back(n);
            total += n;
        }
    }
    if (total == 0) { if (err) *err = "nothing to compact"; return false; }
    // Keep the request inside the context: drop the oldest messages if needed.
    size_t at = 0;
    auto keep_within = [&](int64_t budget) {   // ~chars
        while (total > budget && at + 1 < sizes.size()) {
            total -= sizes[at++];
            plan->start++;
            if (!plan->images_before.empty()) plan->images_before.erase(plan->images_before.begin());
        }
        // One message longer than all of that: its texts are cut.
        if (total > budget) plan->cap = (size_t)std::max<int64_t>(2000, budget / 4);
        req.history_units = count - plan->start;
    };
    keep_within((m.context - 16000) * 3);
    req.history = history_fn(id, plan);
    llm::Message u;
    u.role = llm::Role::User;
    u.text = "Summarize the conversation above following your instructions, so the work can continue in a new context.";
    req.messages.push_back(u);
    req.max_tokens = std::min<int64_t>(m.output > 0 ? m.output : 8192, 16000);

    std::string msg_id;
    {
        Lock lk(mu_);
        SessionRt* r = rt(id);
        MessageInfo sm;
        sm.id = new_id("msg");
        sm.role = "assistant";
        sm.agent = "compaction";
        sm.model = p->id + "/" + m.id;
        sm.summary = true;
        sm.created = now_ms();
        Part tp;
        tp.id = new_id("prt");
        tp.type = "text";
        sm.parts.push_back(tp);
        r->info.messages.push_back(sm);
        msg_id = sm.id;
        touch(*r, false);
        emit_message(r->info, r->info.messages.back());
    }
    llm::ProviderConfig pc = make_llm_config(*p, m, &config_);
    auto prov = llm::make_provider(pc);
    llm::Callbacks cb;
    cb.on_text = [&](const std::string& d) {
        Lock lk(mu_);
        SessionRt* r = rt(id);
        MessageInfo* mm = r ? r->info.message(msg_id) : nullptr;
        if (!mm || mm->parts.empty()) return;
        mm->parts[0].text += d;
        mm->parts[0].version++;
        r->version++;
        Json ev = Json::object();
        ev["sessionID"] = id;
        ev["messageID"] = msg_id;
        ev["partID"] = mm->parts[0].id;
        ev["field"] = "text";
        ev["delta"] = d;
        emit("message.part.delta", ev);
    };
    llm::Result res;
    for (int tries = 0; tries < 5; tries++) {
        res = prov->chat(req, cb, abort_flag);
        if (!res.context_overflow || abort_flag->load()) break;
        keep_within(total / 2);   // more than the model reads after all
    }
    Lock lk(mu_);
    SessionRt* r = rt(id);
    if (!r) return false;
    MessageInfo* mm = r->info.message(msg_id);
    if (!mm) return false;
    mm->completed = now_ms();
    mm->tokens = res.usage;
    if (!res.ok() || trim(res.text).empty()) {
        mm->error = res.ok() ? "empty summary" : res.error;
        if (err) *err = mm->error;
        touch(*r);
        emit_message(r->info, *mm);
        return false;
    }
    mm->parts[0].text = res.text;
    r->trim = 0;   // what follows starts from the summary
    if (automatic) {
        MessageInfo c;
        c.id = new_id("msg");
        c.role = "user";
        c.agent = r->info.agent;
        c.model = r->info.model;
        c.synthetic = true;
        c.created = c.completed = now_ms();
        Part tp;
        tp.id = new_id("prt");
        tp.type = "text";
        tp.synthetic = true;
        tp.text = "Continue with the task if there are next steps. If everything is done, briefly tell the user.";
        c.parts.push_back(tp);
        r->info.messages.push_back(c);
    }
    touch(*r);
    emit_message(r->info, *r->info.message(msg_id));
    emit("session.compacted", Json::object().set("sessionID", id));
    return true;
}

bool Engine::compact(const std::string& id, std::string* err) {
    if (busy(id)) { if (err) *err = "the session is busy"; return false; }
    {
        Lock lk(mu_);
        SessionRt* r = rt(id);
        if (!r) return false;
        r->busy = true;
        r->abort = false;
    }
    bool ok = summarize(id, false, err);
    Lock lk(mu_);
    if (SessionRt* r = rt(id)) r->busy = false;
    cv_.notify_all();
    return ok;
}

bool Engine::compact_later(const std::string& id) {
    if (shut_down_) return false;
    helpers_++;
    bool ok = platform::try_spawn_thread([this, id] {
        std::string err;
        if (!compact(id, &err)) emit("session.error", Json::object().set("sessionID", id).set("error", err));
        helpers_--;
    }, 256 * 1024);
    if (!ok) helpers_--;
    return ok;
}

// ─────────────────────────────── undo / redo ───────────────────────────────

// Copies a file or a folder (up to 64 MB) to `to`.
static bool backup_copy(const std::string& from, const vfs::Stat& st, const std::string& to) {
    if (!st.is_dir) return vfs::copy_file(from, to);
    uint64_t total = 0;
    vfs::walk(from, vfs::WalkOptions(), [&](const std::string&, const vfs::Entry& e) {
        total += e.size;
        return total < (64u << 20);
    });
    return total < (64u << 20) && vfs::copy_tree(from, to);
}

void Engine::record_snapshot(const std::string& id, const std::string& message_id, const std::string& vpath) {
    Lock lk(mu_);
    SessionRt* r = rt(id);
    if (!r) return;
    std::string key = message_id + "|" + vpath;
    if (r->snapshotted.count(key)) return;
    r->snapshotted.insert(key);
    if (is_system_path(vpath)) {
        // System data also gets a copy that outlives the session.
        vfs::Stat st = vfs::stat(vpath);
        if (st.exists) {
            int64_t when = now_ms();
            if (MessageInfo* m = r->info.message(message_id)) when = m->created ? m->created : when;
            std::string stamp = replace_all(replace_all(local_time_string(when), " ", "_"), ":", "-");
            std::string dest = config_.data_dir + "/backups/" + stamp + "_" + message_id.substr(message_id.size() > 6 ? message_id.size() - 6 : 0) + vpath;
            vfs::mkdirs(vfs::dirname(dest));
            backup_copy(vpath, st, dest);   // the session snapshot below still covers /undo
        }
    }
    if (!config_.snapshots) return;
    FileChange fc;
    fc.message_id = message_id;
    fc.path = vpath;
    vfs::Stat st = vfs::stat(vpath);
    fc.existed = st.exists;
    if (st.exists) {
        std::string dir = store_.snapshot_dir(id);
        fc.backup = dir + "/" + std::to_string(r->info.changes.size()) + "-" + std::to_string(random_u64() % 100000) + ".bak";
        if (!backup_copy(vpath, st, fc.backup)) fc.backup.clear();
    }
    r->info.changes.push_back(fc);
    r->save_pending = true;
    save_cv_.notify_one();
}

std::vector<Engine::FileDiff> Engine::session_diff(const std::string& id, bool with_patch) {
    // The first change to each path holds its state before the session.
    struct Before { std::string path, backup; bool existed = false; };
    std::vector<Before> firsts;
    with_session(id, [&](const SessionInfo& s) {
        std::set<std::string> seen;
        for (const auto& c : s.changes)
            if (seen.insert(c.path).second) firsts.push_back({c.path, c.backup, c.existed});
    });
    const size_t kMax = 1u << 20;   // compare text files up to 1 MB
    std::vector<FileDiff> out;
    for (const auto& b : firsts) {
        vfs::Stat now = vfs::stat(b.path);
        if (!b.existed && !now.exists) continue;
        FileDiff d;
        d.path = b.path;
        d.status = !b.existed ? "added" : !now.exists ? "deleted" : "modified";
        vfs::Stat was = b.backup.empty() ? vfs::Stat() : vfs::stat(b.backup);
        if (now.is_dir || was.is_dir || (b.existed && b.backup.empty())) {
            d.binary = true;
            if (d.status == "modified" && now.is_dir && was.is_dir) continue;   // can't tell; leave it out
            out.push_back(d);
            continue;
        }
        std::string before, after;
        bool ok = (!b.existed || (was.size <= kMax && vfs::read_file(b.backup, before, kMax))) &&
                  (!now.exists || (now.size <= kMax && vfs::read_file(b.path, after, kMax)));
        if (!ok || vfs::looks_binary(before) || vfs::looks_binary(after)) {
            d.binary = true;
            if (ok && before == after) continue;
            out.push_back(d);
            continue;
        }
        if (before == after) continue;
        DiffStats st;
        std::string patch = unified_diff(before, after, b.existed ? "a" + b.path : "/dev/null", now.exists ? "b" + b.path : "/dev/null", 3, &st);
        d.added = st.added;
        d.removed = st.removed;
        if (with_patch) d.patch = std::move(patch);
        out.push_back(std::move(d));
    }
    return out;
}

namespace {

bool restore_state(const std::string& path, bool existed, const std::string& backup) {
    vfs::Stat cur = vfs::stat(path);
    if (cur.exists) {
        if (cur.is_dir) vfs::remove_tree(path);
        else vfs::remove_file(path);
    }
    if (!existed) return true;
    if (backup.empty()) return false;
    if (vfs::is_dir(backup)) return vfs::copy_tree(backup, path);
    return vfs::copy_file(backup, path);
}

}  // namespace

bool Engine::revert_file(const std::string& id, const std::string& path, std::string* err) {
    if (busy(id)) {
        if (err) *err = "stop the agent first";
        return false;
    }
    bool found = false, existed = false;
    std::string backup;
    with_session(id, [&](const SessionInfo& s) {
        for (const auto& c : s.changes)
            if (c.path == path) {
                found = true;
                existed = c.existed;
                backup = c.backup;
                break;   // the first change holds the state before the session
            }
    });
    if (!found) {
        if (err) *err = "this session didn't change " + path;
        return false;
    }
    if (!restore_state(path, existed, backup)) {
        if (err) *err = "couldn't put back " + path;
        return false;
    }
    Json p = Json::object();
    p["sessionID"] = id;
    emit("session.diff", p);
    return true;
}

bool Engine::undo(const std::string& id, std::string* err, std::string* prompt_text) {
    if (busy(id)) { if (err) *err = "the session is busy"; return false; }
    Lock lk(mu_);
    SessionRt* r = rt(id);
    if (!r) return false;
    SessionInfo& s = r->info;
    size_t idx = s.messages.size();
    for (size_t i = s.messages.size(); i > 0; i--)
        if (s.messages[i - 1].role == "user" && !s.messages[i - 1].synthetic) { idx = i - 1; break; }
    if (idx >= s.messages.size()) {
        if (err) *err = s.dropped ? "The older messages are undone in OpenCodeNX itself" : "nothing to undo";
        return false;
    }
    // Redo puts them back whole: those cut short in memory are read again.
    std::set<std::string> cut;
    for (size_t i = idx; i < s.messages.size(); i++)
        if (s.messages[i].cut) cut.insert(s.messages[i].id);
    if (!cut.empty()) {
        std::vector<MessageInfo> whole;
        bool got = false;
        try {
            got = store_.load_messages(id, cut, whole) && whole.size() == cut.size();
        } catch (const std::bad_alloc&) {
        }
        if (!got) { if (err) *err = "Not enough memory to undo this here: OpenCodeNX can"; return false; }
        for (auto& w : whole)
            if (MessageInfo* m = s.message(w.id)) *m = std::move(w);
    }
    RedoEntry entry;
    std::set<std::string> removed;
    for (size_t i = idx; i < s.messages.size(); i++) {
        removed.insert(s.messages[i].id);
        entry.messages.push_back(s.messages[i]);
    }
    if (prompt_text) *prompt_text = s.messages[idx].plain_text();
    std::vector<FileChange> keep;
    for (auto& c : s.changes) {
        if (removed.count(c.message_id)) entry.changes.push_back(c);
        else keep.push_back(c);
    }
    // Save the current (after) state of each path once, then restore the
    // earliest snapshot of each path.
    std::string dir = store_.snapshot_dir(id);
    std::set<std::string> saved;
    for (auto it = entry.changes.rbegin(); it != entry.changes.rend(); ++it) {
        if (saved.count(it->path)) continue;
        saved.insert(it->path);
        vfs::Stat st = vfs::stat(it->path);
        it->post_existed = st.exists;
        if (st.exists) {
            it->post_backup = dir + "/post-" + std::to_string(random_u64() % 1000000) + ".bak";
            bool ok = st.is_dir ? vfs::copy_tree(it->path, it->post_backup) : vfs::copy_file(it->path, it->post_backup);
            if (!ok) it->post_backup.clear();
        }
    }
    std::vector<std::string> failed;
    for (auto it = entry.changes.rbegin(); it != entry.changes.rend(); ++it)
        if (!restore_state(it->path, it->existed, it->backup)) failed.push_back(it->path);
    s.changes = keep;
    s.messages.resize(idx);
    for (const auto& c : entry.changes) r->snapshotted.erase(c.message_id + "|" + c.path);
    s.redo.push_back(entry);
    touch(*r);
    for (const auto& mid : removed) {
        Json p = Json::object();
        p["sessionID"] = id;
        p["messageID"] = mid;
        emit("message.removed", p);
    }
    emit_session(s);
    if (!failed.empty() && err) *err = "could not restore: " + join(failed, ", ");
    return true;
}

bool Engine::redo(const std::string& id, std::string* err) {
    if (busy(id)) { if (err) *err = "the session is busy"; return false; }
    Lock lk(mu_);
    SessionRt* r = rt(id);
    if (!r) return false;
    SessionInfo& s = r->info;
    if (s.redo.empty()) { if (err) *err = s.redo_left_out ? "OpenCodeNX can redo that: the chat agent left it on the SD card" : "nothing to redo"; return false; }
    RedoEntry entry = s.redo.back();
    s.redo.pop_back();
    std::set<std::string> done;
    for (auto it = entry.changes.rbegin(); it != entry.changes.rend(); ++it) {
        if (done.count(it->path)) continue;
        done.insert(it->path);
        restore_state(it->path, it->post_existed, it->post_backup);
    }
    for (auto& m : entry.messages) {
        s.messages.push_back(m);
        emit_message(s, s.messages.back());
    }
    for (auto& c : entry.changes) {
        c.post_backup.clear();
        c.post_existed = false;
        s.changes.push_back(c);
        r->snapshotted.insert(c.message_id + "|" + c.path);
    }
    touch(*r);
    emit_session(s);
    return true;
}

// ─────────────────────────────── shell / commands ───────────────────────────────

bool Engine::run_shell(const std::string& id, const std::string& command, std::string* err) {
    if (busy(id)) { if (err) *err = "the session is busy"; return false; }
    std::string cwd, msg_id, part_id, call_id, agent;
    {
        Lock lk(mu_);
        SessionRt* r = rt(id);
        if (!r) return false;
        r->busy = true;
        r->abort = false;
        SessionInfo& s = r->info;
        cwd = s.cwd;
        MessageInfo u;
        u.id = new_id("msg");
        u.role = "user";
        u.agent = s.agent;
        u.model = s.model;
        u.created = u.completed = now_ms();
        Part tp;
        tp.id = new_id("prt");
        tp.type = "text";
        tp.text = "!" + command;
        tp.synthetic = false;
        u.parts.push_back(tp);
        Part note;
        note.id = new_id("prt");
        note.type = "text";
        note.synthetic = true;
        note.text = "The user ran this command in the shell themselves; the result follows as a shell tool call.";
        u.parts.push_back(note);
        s.messages.push_back(u);
        MessageInfo a;
        a.id = new_id("msg");
        a.role = "assistant";
        a.agent = s.agent;
        a.model = s.model;
        a.created = now_ms();
        Part p;
        p.id = new_id("prt");
        p.type = "tool";
        p.tool = "shell";
        p.call_id = new_id("call");
        p.state.status = "running";
        p.state.input = Json::object().set("command", command);
        p.state.title = command;
        p.state.start = now_ms();
        a.parts.push_back(p);
        s.messages.push_back(a);
        msg_id = a.id;
        part_id = p.id;
        touch(*r);
        emit_message(s, s.messages[s.messages.size() - 2]);
        emit_message(s, s.messages.back());
        call_id = p.call_id;
        agent = s.agent;
    }
    nxsh::Options opt;
    opt.cwd = cwd;
    {
        Lock lk(mu_);
        opt.cancel = &rt(id)->abort;
    }
    opt.env["HOME"] = vfs::home();
    opt.before_write = [&](const std::string& vp) {
        record_snapshot(id, msg_id, vp);
    };
    // python3 unpacking CPython from the app: the session's prompt asks.
    opt.confirm = [&](const std::string& what, const std::string& question) {
        ToolContext ctx;
        ctx.engine = this;
        ctx.session_id = id;
        ctx.message_id = msg_id;
        ctx.part_id = part_id;
        ctx.call_id = call_id;
        ctx.agent = agent;
        ctx.cwd = cwd;
        PermissionNeed n;
        n.action = "install";
        n.resources = {what};
        n.always = {what};
        n.title = question;
        std::string why;
        return check_permission(ctx, "shell", n, &why);
    };
    nxsh::Result res = nxsh::run(command, opt);
    Lock lk(mu_);
    SessionRt* r = rt(id);
    if (!r) return false;
    if (Part* p = r->info.part(msg_id, part_id)) {
        bool cut = false;
        std::string out = truncate_output(res.output, (size_t)config_.tool_max_bytes, (size_t)config_.tool_max_lines, tool_output_path(p->call_id), &cut);
        if (res.exit_code != 0) out += "\n\nExit code: " + std::to_string(res.exit_code);
        p->state.status = "completed";
        p->state.output = out.empty() ? "(no output)" : out;
        p->state.metadata["exit"] = res.exit_code;
        p->state.metadata["output"] = res.output.size() > 16384 ? res.output.substr(res.output.size() - 16384) : res.output;
        p->state.end = now_ms();
    }
    // `cd` in the shell changes the session's folder.
    if (!res.cwd.empty() && vfs::is_dir(res.cwd)) r->info.cwd = res.cwd;
    if (MessageInfo* m = r->info.message(msg_id)) m->completed = now_ms();
    r->busy = false;
    touch(*r);
    if (MessageInfo* m = r->info.message(msg_id)) {
        emit_message(r->info, *m);
        for (const auto& p : m->parts) emit_part(r->info, *m, p);
    }
    emit_session(r->info);
    cv_.notify_all();
    return true;
}

void Engine::load_commands() {
    commands_.clear();
    auto add = [&](CommandInfo c) {
        for (auto& e : commands_)
            if (e.name == c.name) { e = c; return; }
        commands_.push_back(c);
    };
    CommandInfo init;
    init.name = "init";
    init.builtin = true;
    init.description = "Explore this console and write AGENTS.md describing its setup";
    init.template_text =
        "Explore this console's SD card and write " + data_dir_ +
        "/AGENTS.md: a concise guide for future sessions. Include: firmware and Atmosphère versions (use sysinfo), emuMMC or sysMMC, "
        "the bootloader setup (hekate config, payloads), installed sysmodules (/atmosphere/contents/*/flags/boot2.flag and "
        "toolbox.json), installed overlays and notable homebrew (use homebrew list), important custom configs "
        "(/atmosphere/config/*.ini, /bootloader/hekate_ipl.ini), and any conventions or problems you notice. If the file already "
        "exists, improve it rather than replacing useful content. $ARGUMENTS";
    add(init);
    CommandInfo doctor;
    doctor.name = "doctor";
    doctor.builtin = true;
    doctor.description = "Check the CFW setup for problems";
    doctor.template_text =
        "Diagnose this console's custom firmware setup without changing anything. Check: firmware vs Atmosphère compatibility "
        "(sysinfo, release notes with websearch/webfetch if needed), missing or outdated sigpatches, sysmodules that may crash on "
        "this firmware (boot2 flags), hekate configuration errors, leftover files from old setups, free space, and anything odd "
        "in /atmosphere/config. Finish with a short report: problems found (most serious first) and how to fix each. $ARGUMENTS";
    add(doctor);
    CommandInfo updates;
    updates.name = "updates";
    updates.builtin = true;
    updates.description = "Check installed homebrew for updates";
    updates.template_text =
        "Check which installed homebrew has updates: use appstore list for App Store packages, and homebrew list plus GitHub releases "
        "(github_install action=releases) for well-known apps installed by hand. Report what can be updated; do not install anything "
        "until I confirm. $ARGUMENTS";
    add(updates);
    CommandInfo review;
    review.name = "review";
    review.builtin = true;
    review.description = "Review the files changed in this session";
    review.template_text =
        "Review the changes made in this session (the files edited or written). Look for mistakes, syntax errors in configs (INI/JSON), "
        "and risky settings. Report issues with exact paths and lines. $ARGUMENTS";
    add(review);

    if (config_.automations) {
        CommandInfo au;
        au.name = "automation";
        au.builtin = true;
        au.description = "Create an automation, or list, change, pause and delete them";
        au.template_text =
            "Manage the automations (prompts that run on a schedule) with the automation tool.\n\nRequest: $ARGUMENTS\n\n"
            "With an empty request, list them: name, schedule, status and next run. Otherwise reply in one line: what changed and when it runs.";
        add(au);
    }

    const Json& cfg = config_.raw["command"].is_object() ? config_.raw["command"] : config_.raw["commands"];
    for (const auto& kv : cfg.items()) {
        CommandInfo c;
        c.name = kv.first;
        c.template_text = kv.second["template"].str(kv.second.is_string() ? kv.second.str() : "");
        c.description = kv.second["description"].str();
        c.agent = kv.second["agent"].str();
        c.model = kv.second["model"].str();
        c.subtask = kv.second["subtask"].boolean(false);
        c.source = "config";
        if (!c.template_text.empty()) add(c);
    }
    for (const auto& dir : {data_dir_ + "/commands", vfs::join(project_dir_, ".opencode/command"),
                             vfs::join(project_dir_, ".opencode/commands"), vfs::join(project_dir_, ".opencodenx/commands")}) {
        std::vector<vfs::Entry> entries;
        if (!vfs::list_dir(dir, entries)) continue;
        for (const auto& e : entries) {
            if (e.is_dir || vfs::extension(e.name) != ".md") continue;
            std::string text;
            if (!vfs::read_file(vfs::join(dir, e.name), text, 256 * 1024)) continue;
            Json meta;
            std::string body;
            if (!parse_front_matter(text, meta, body)) body = text;
            CommandInfo c;
            c.name = e.name.substr(0, e.name.size() - 3);
            c.template_text = trim(body);
            c.description = meta["description"].str();
            c.agent = meta["agent"].str();
            c.model = meta["model"].str();
            c.subtask = meta["subtask"].boolean(false);
            c.source = vfs::join(dir, e.name);
            add(c);
        }
    }
}

std::vector<CommandInfo> Engine::commands() const {
    std::vector<CommandInfo> out = commands_;
    // The MCP servers' prompts, as OpenCode names them: /server:prompt.
    for (const auto& p : mcp_->prompts()) {
        CommandInfo c;
        c.name = p.command();
        c.description = p.description.empty() ? p.server + " · " + p.name : p.description;
        c.source = "mcp";
        for (const auto& a : p.args) c.wants_args = c.wants_args || a.second;
        out.push_back(c);
    }
    return out;
}

// Arguments split at spaces, honouring quotes.
static std::vector<std::string> split_args(const std::string& args) {
    std::vector<std::string> argv;
    std::string cur;
    char q = 0;
    bool has = false;
    for (char c : args) {
        if (q) { if (c == q) q = 0; else cur += c; continue; }
        if (c == '"' || c == '\'') { q = c; has = true; continue; }
        if (isspace((unsigned char)c)) { if (has || !cur.empty()) argv.push_back(cur); cur.clear(); has = false; continue; }
        cur += c;
    }
    if (has || !cur.empty()) argv.push_back(cur);
    return argv;
}

std::string Engine::expand_template(const std::string& tpl, const std::string& args, const std::string& cwd) {
    std::vector<std::string> argv = split_args(args);
    std::string out;
    bool used_args = false;
    for (size_t i = 0; i < tpl.size(); i++) {
        if (tpl[i] == '$') {
            if (tpl.compare(i, 10, "$ARGUMENTS") == 0) { out += args; i += 9; used_args = true; continue; }
            if (i + 1 < tpl.size() && isdigit((unsigned char)tpl[i + 1])) {
                size_t j = i + 1;
                while (j < tpl.size() && isdigit((unsigned char)tpl[j])) j++;
                size_t n = (size_t)atoi(tpl.substr(i + 1, j - i - 1).c_str());
                if (n >= 1 && n <= argv.size()) out += argv[n - 1];
                i = j - 1;
                used_args = true;
                continue;
            }
        }
        if (tpl[i] == '!' && i + 1 < tpl.size() && tpl[i + 1] == '`') {
            size_t e = tpl.find('`', i + 2);
            if (e != std::string::npos) {
                nxsh::Options opt;
                opt.cwd = cwd;
                opt.timeout_ms = 30000;
                opt.env["HOME"] = vfs::home();
                nxsh::Result r = nxsh::run(tpl.substr(i + 2, e - i - 2), opt);
                out += trim_right(r.output);
                i = e;
                continue;
            }
        }
        out += tpl[i];
    }
    if (!used_args && !trim(args).empty()) out += "\n\n" + args;
    return out;
}

bool Engine::run_command(const std::string& id, const std::string& name, const std::string& args, std::string* err) {
    const CommandInfo* cmd = nullptr;
    std::vector<CommandInfo> cmds = commands();
    for (const auto& c : cmds)
        if (c.name == name) cmd = &c;
    if (!cmd) { if (err) *err = "unknown command /" + name; return false; }
    if (cmd->source == "mcp") {
        for (const auto& p : mcp_->prompts()) {
            if (p.command() != name) continue;
            PromptInput in;
            std::string why;
            in.session_id = id;
            if (!mcp_->prompt_text(p, split_args(args), in.text, why)) { if (err) *err = why; return false; }
            return prompt(in, err);
        }
        if (err) *err = "the MCP server of /" + name + " isn't connected any more";
        return false;
    }
    std::string cwd = "/";
    with_session(id, [&](const SessionInfo& s) { cwd = s.cwd; });
    PromptInput in;
    in.session_id = id;
    in.text = expand_template(cmd->template_text, args, cwd);
    in.agent = cmd->agent;
    in.model = cmd->model;
    if (cmd->subtask) {
        std::string agent = cmd->agent.empty() ? "general" : cmd->agent;
        in.text = "Use the task tool with subagent_type=\"" + agent + "\" to do the following, then report the result:\n\n" + in.text;
        in.agent.clear();
    }
    return prompt(in, err);
}

void Engine::load_skills() {
    skills_.clear();
    // A project's own, wherever it keeps them, as in OpenCode.
    std::vector<std::string> dirs = {data_dir_ + "/skills"};
    for (const char* d : {".claude/skills", ".agents/skills", ".opencode/skill", ".opencode/skills", ".opencodenx/skills"})
        dirs.push_back(vfs::join(project_dir_, d));
    for (const auto& p : config_.skill_paths) dirs.push_back(is_url(p) ? skills_cache(p) : vfs::normalize(project_dir_, p));
    for (const auto& dir : dirs) {
        std::vector<vfs::Entry> entries;
        if (!vfs::list_dir(dir, entries)) continue;
        for (const auto& e : entries) {
            if (!e.is_dir) continue;
            std::string sdir = vfs::join(dir, e.name);
            std::string path = sdir + "/SKILL.md";
            std::string text;
            if (!vfs::read_file(path, text, 256 * 1024)) continue;
            Json meta;
            std::string body;
            parse_front_matter(text, meta, body);
            SkillInfo s;
            s.name = meta["name"].str(e.name);
            s.description = meta["description"].str();
            if (s.description.empty()) {
                for (const auto& line : split_lines(body))
                    if (!trim(line).empty() && trim(line)[0] != '#') { s.description = utf8_truncate(trim(line), 200); break; }
            }
            s.path = path;
            s.dir = sdir;
            bool dup = false;
            for (auto& x : skills_)
                if (x.name == s.name) { x = s; dup = true; }
            if (!dup) skills_.push_back(s);
        }
    }
}

std::vector<SkillInfo> Engine::skills() const { return skills_; }

// ─────────────────────────────── misc ───────────────────────────────

void Engine::mark_file_read(const std::string& id, const std::string& vpath) {
    Lock lk(mu_);
    if (SessionRt* r = rt(id)) r->read_times[vpath] = vfs::stat(vpath).mtime;
}

bool Engine::check_file_fresh(const std::string& id, const std::string& vpath, std::string& err) {
    Lock lk(mu_);
    SessionRt* r = rt(id);
    if (!r) return true;
    auto it = r->read_times.find(vpath);
    if (it == r->read_times.end()) {
        err = "You must read " + vpath + " before changing it. Use the read tool first.";
        return false;
    }
    int64_t mt = vfs::stat(vpath).mtime;
    if (mt > it->second) {
        err = vpath + " was modified since you last read it. Read it again before changing it.";
        return false;
    }
    return true;
}

std::string Engine::tool_output_path(const std::string& call_id) const {
    std::string id = call_id.empty() ? new_id("out") : call_id;
    for (auto& c : id)
        if (!isalnum((unsigned char)c) && c != '_' && c != '-') c = '_';
    return data_dir_ + "/tool-output/" + id + ".txt";
}

bool Engine::set_todos(const std::string& id, const std::vector<Todo>& todos) {
    Json ev = Json::object();
    {
        Lock lk(mu_);
        SessionRt* r = rt(id);
        if (!r) return false;
        r->info.todos = todos;
        touch(*r);
        Json arr = Json::array();
        for (const auto& t : todos) arr.push_back(t.to_json());
        ev["sessionID"] = id;
        ev["todos"] = arr;
    }
    emit("todo.updated", ev);
    return true;
}

std::vector<Todo> Engine::todos(const std::string& id) {
    Lock lk(mu_);
    SessionRt* r = rt(id);
    return r ? r->info.todos : std::vector<Todo>{};
}

std::string Engine::export_markdown(const std::string& id) {
    std::string out;
    with_session(id, [&](const SessionInfo& s) {
        out = "# " + s.title + "\n\n";
        out += "_Exported from OpenCodeNX on " + local_time_string(now_ms()) + " · " + std::to_string(s.messages.size()) + " messages";
        if (s.cost > 0) {
            char b[32];
            snprintf(b, sizeof b, " · $%.4f", s.cost);
            out += b;
        }
        out += "_\n\n";
        for (const auto& m : s.messages) {
            if (m.synthetic) continue;
            if (m.role == "user") out += "## User\n\n";
            else if (m.summary) out += "## Summary (compacted)\n\n";
            else out += "## Assistant (" + m.agent + (m.model.empty() ? "" : " · " + m.model) + ")\n\n";
            for (const auto& p : m.parts) {
                if (p.synthetic) continue;
                if (p.type == "text" && !p.text.empty()) out += p.text + "\n\n";
                else if (p.type == "reasoning" && !p.text.empty())
                    out += "<details><summary>Thinking</summary>\n\n" + p.text + "\n\n</details>\n\n";
                else if (p.type == "file") out += "📎 `" + p.path + "`\n\n";
                else if (p.type == "tool") {
                    out += "**Tool: " + p.tool + "** — " + p.state.title + " (" + p.state.status + ")\n\n";
                    out += "```json\n" + p.state.input.dump(2) + "\n```\n\n";
                    std::string o = p.state.status == "error" ? p.state.error : p.state.output;
                    if (!o.empty()) out += "```\n" + utf8_truncate(o, 3000) + (o.size() > 3000 ? "\n..." : "") + "\n```\n\n";
                }
            }
            if (!m.error.empty()) out += "> Error: " + m.error + "\n\n";
        }
    });
    return out;
}

bool Engine::export_to_file(const std::string& id, std::string& vpath, std::string* err) {
    std::string md = export_markdown(id);
    if (md.empty()) { if (err) *err = "unknown session"; return false; }
    std::string title;
    with_session(id, [&](const SessionInfo& s) { title = s.title; });
    vpath = data_dir_ + "/exports/" + slug(title) + "-" + id.substr(id.size() > 8 ? id.size() - 8 : 0) + ".md";
    return vfs::write_file(vpath, md, false, err);
}

}  // namespace oc
