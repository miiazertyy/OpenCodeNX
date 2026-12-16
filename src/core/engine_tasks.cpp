// engine_tasks.cpp — background tasks: subagents started with the task tool's
// `background` and shell commands started with the shell tool's, each on a
// thread of its own while the session goes on. When one ends, the session
// that started it is told with a <task-notification> prompt. Also what each
// busy session is doing, for the session lists.
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <set>
#include <thread>

#include "../platform/platform.hpp"
#include "engine.hpp"
#include "engine_rt.hpp"
#include "nxsh.hpp"
#include "permission.hpp"
#include "util.hpp"
#include "vfs.hpp"

namespace oc {

using Lock = std::unique_lock<std::recursive_mutex>;


namespace {

constexpr size_t kTail = 4096;                 // a shell job's result: the end of its output
constexpr int64_t kDefaultJobMs = 3600000;     // 1 hour
constexpr int64_t kMaxJobMs = 24 * 3600000LL;  // 24 hours
constexpr size_t kKeepEnded = 50;              // ended tasks kept in the list

std::string tail_of(const std::string& s, size_t n) {
    if (s.size() <= n) return s;
    size_t at = s.size() - n;
    while (at < s.size() && ((unsigned char)s[at] & 0xc0) == 0x80) at++;
    return "…" + s.substr(at);
}

std::string duration_text(int64_t ms) {
    int64_t s = ms / 1000;
    if (s < 60) return std::to_string(s) + " s";
    if (s < 3600) return std::to_string(s / 60) + " min " + std::to_string(s % 60) + " s";
    return std::to_string(s / 3600) + " h " + std::to_string(s / 60 % 60) + " min";
}

}  // namespace

Json Engine::BgTask::to_json() const {
    Json j = Json::object();
    j["id"] = id;
    j["kind"] = kind;
    j["sessionID"] = session_id;
    if (!child_session.empty()) j["childSessionID"] = child_session;
    if (!agent.empty()) j["agent"] = agent;
    j["description"] = description;
    if (!command.empty()) j["command"] = command;
    if (!cwd.empty()) j["cwd"] = cwd;
    if (!log.empty()) j["log"] = log;
    j["status"] = status;
    if (!result.empty()) j["result"] = result;
    if (!error.empty()) j["error"] = error;
    if (kind == "shell" && status != "running") j["exit"] = exit_code;
    j["outputBytes"] = (double)output_bytes;
    Json t = Json::object();
    t["started"] = (double)started;
    if (ended) t["ended"] = (double)ended;
    j["time"] = t;
    return j;
}

std::string Engine::BgTask::summary() const {
    std::string s = "Task " + id + " (" + (kind == "agent" ? "@" + agent + " subagent" : "shell") + ": " + description + ") ";
    if (status == "running") {
        s += "is still running (" + duration_text(now_ms() - started) + " so far).";
        if (kind == "shell") s += " Its output so far is in " + log + " (" + std::to_string(output_bytes) + " bytes).";
        if (kind == "agent") s += " Its session: " + child_session + ".";
        return s;
    }
    s += status + " after " + duration_text(ended - started) + ".";
    if (kind == "shell") {
        s += " Exit code: " + std::to_string(exit_code) + ".";
        if (!error.empty()) s += " " + error;
        s += "\nThe full output is in " + log + " (" + std::to_string(output_bytes) + " bytes; read it with the read tool).";
        s += result.empty() ? "\n(no output)" : "\n<output>\n" + result + "\n</output>";
    } else {
        if (!error.empty()) s += " Error: " + error;
        if (!result.empty()) s += "\n<task_result>\n" + result + "\n</task_result>";
        s += "\ntask_id: " + child_session + " (pass it to the task tool as task_id to continue this subagent)";
    }
    return s;
}

void Engine::emit_task(const BgTask& t) {
    Json p = Json::object();
    p["task"] = t.to_json();
    emit("task.updated", p);
}

void Engine::prune_tasks() {
    // mu_ held. Keeps every running task and the newest ended ones.
    std::vector<std::pair<int64_t, std::string>> ended;
    for (auto& kv : tasks_)
        if (kv.second->info.status != "running" && kv.second->waiters == 0) ended.push_back({kv.second->info.ended, kv.first});
    if (ended.size() <= kKeepEnded) return;
    std::sort(ended.begin(), ended.end());
    for (size_t i = 0; i + kKeepEnded < ended.size(); i++) tasks_.erase(ended[i].second);
}

void Engine::finish_task(const std::shared_ptr<TaskRt>& t, const std::string& status, const std::string& result,
                         const std::string& error, int exit_code) {
    PromptInput note;
    bool tell = false;
    {
        Lock lk(mu_);
        BgTask& b = t->info;
        b.status = status;
        b.result = result;
        b.error = error;
        b.exit_code = exit_code;
        b.ended = now_ms();
        if (!b.child_session.empty()) bg_sessions_.erase(b.child_session);
        // Nobody is waiting for it: the session that started it hears about it
        // as a prompt of its own, which runs after the turn it is in (if any).
        if (!b.delivered && t->waiters == 0 && !shut_down_ && status != "cancelled" && rt(b.session_id)) {
            b.delivered = true;
            tell = true;
            note.session_id = b.session_id;
            note.synthetic = true;
            note.text = "<task-notification>\n" + b.summary() + "\n</task-notification>";
        }
        emit_task(b);
        prune_tasks();
        cv_.notify_all();
    }
    if (tell) prompt(note);
}

bool Engine::start_task(ToolContext& ctx, const std::string& agent, const std::string& description, const std::string& prompt_text,
                        std::string child_id, BgTask& out, std::string* err) {
    if (shut_down_) { if (err) *err = "OpenCodeNX is closing"; return false; }
    if (child_id.empty() || !has_session(child_id))
        child_id = create_session(ctx.session_id, description + " (@" + agent + " subagent)", agent);
    auto t = std::make_shared<TaskRt>();
    {
        Lock lk(mu_);
        for (auto& kv : tasks_)
            if (kv.second->info.child_session == child_id && kv.second->info.status == "running") {
                if (err) *err = "that subagent is already running as task " + kv.first;
                return false;
            }
        if (SessionRt* c = rt(child_id)) {
            c->info.agent = agent;
            c->info.title_generated = true;
        }
        BgTask& b = t->info;
        b.id = new_id("tsk");
        b.kind = "agent";
        b.session_id = ctx.session_id;
        b.child_session = child_id;
        b.agent = agent;
        b.description = description;
        b.started = now_ms();
        t->message_id = ctx.message_id;
        tasks_[b.id] = t;
        bg_sessions_.insert(child_id);
        out = b;
        emit_task(b);
    }
    task_threads_++;
    platform::spawn_thread([this, t, prompt_text] {
        PromptInput in;
        in.session_id = t->info.child_session;
        in.text = prompt_text;
        in.agent = t->info.agent;
        std::string output, e;
        bool ok = prompt_sync(in, &output, &e);
        std::string status = t->cancel.load() ? "cancelled" : ok ? "completed" : "failed";
        if (ok && output.empty()) {
            Lock lk(mu_);
            if (SessionRt* c = rt(t->info.child_session)) {
                const MessageInfo* m = c->info.last_assistant();
                if (m && !m->error.empty()) {
                    e = m->error;
                    if (status == "completed") status = "failed";
                }
            }
            if (status == "completed") output = "(the subagent finished without a text answer)";
        }
        if (status == "cancelled" && e.empty()) e = "cancelled";
        finish_task(t, status, output, status == "completed" ? "" : e, 0);
        task_threads_--;
    }, 1024 * 1024);
    return true;
}

bool Engine::start_job(ToolContext& ctx, const std::string& command, const std::string& description, const std::string& cwd,
                       int64_t timeout_ms, BgTask& out, std::string* err) {
    if (shut_down_) { if (err) *err = "OpenCodeNX is closing"; return false; }
    std::string dir = data_dir_ + "/jobs";
    if (!vfs::is_dir(dir) && !vfs::mkdirs(dir, err)) return false;
    auto t = std::make_shared<TaskRt>();
    {
        Lock lk(mu_);
        BgTask& b = t->info;
        b.id = new_id("tsk");
        b.kind = "shell";
        b.session_id = ctx.session_id;
        b.description = description.empty() ? utf8_truncate(command, 80) : description;
        b.command = command;
        b.cwd = cwd;
        b.log = dir + "/" + b.id + ".log";
        b.started = now_ms();
        t->message_id = ctx.message_id;
        t->agent = ctx.agent;
        if (!vfs::write_file(b.log, "", false, err)) return false;
        tasks_[b.id] = t;
        out = b;
        emit_task(b);
    }
    // The writes the static analysis found were approved with the tool call;
    // others (paths in $VARs, globs) follow the rules without asking, since
    // nobody may be there to answer.
    std::set<std::string> approved;
    {
        nxsh::Analysis a = nxsh::analyze(command, cwd);
        approved.insert(a.write_paths.begin(), a.write_paths.end());
    }
    int64_t limit = timeout_ms <= 0 ? kDefaultJobMs : std::min(timeout_ms, kMaxJobMs);
    task_threads_++;
    platform::spawn_thread([this, t, approved, limit] {
        std::set<std::string> asked = approved;
        nxsh::Options opt;
        opt.cwd = t->info.cwd;
        opt.timeout_ms = limit;
        opt.cancel = &t->cancel;
        opt.max_output = 64 * 1024;   // everything goes to the log
        opt.env["HOME"] = vfs::home();
        opt.env["OPENCODENX"] = "1";
        opt.before_write = [&](const std::string& vpath) {
            if (!asked.count(vpath)) {
                Effect e = evaluate(rules_for(t->info.session_id, t->agent), "edit", vpath);
                if (e != Effect::Allow)
                    throw nxsh::Denied{"permission denied: " + vpath + " (background jobs write only where the rules allow it)"};
                asked.insert(vpath);
            }
            record_snapshot(t->info.session_id, t->message_id, vpath);
        };
        // The output goes to the log as it comes, at least every half second
        // (a flusher thread writes what a quiet command left waiting).
        struct Out {
            std::mutex mu, write_mu;
            std::condition_variable cv;
            std::string pending, tail;
            int64_t bytes = 0, last_event = 0;
            bool done = false;
        };
        auto out = std::make_shared<Out>();
        // Called with out->mu held; writes with it released, one write at a
        // time and in order (write_mu, always taken after mu).
        auto flush = [this, t, out](std::unique_lock<std::mutex>& lk) {
            std::unique_lock<std::mutex> wl(out->write_mu);
            std::string chunk;
            chunk.swap(out->pending);
            int64_t bytes = out->bytes;
            lk.unlock();
            if (!chunk.empty()) vfs::write_file(t->info.log, chunk, true);
            wl.unlock();
            {
                Lock elk(mu_);
                t->info.output_bytes = bytes;
                if (now_ms() - out->last_event > 2000) {
                    out->last_event = now_ms();
                    emit_task(t->info);
                }
            }
            lk.lock();
        };
        std::thread flusher([out, flush] {
            std::unique_lock<std::mutex> lk(out->mu);
            while (!out->done) {
                out->cv.wait_for(lk, std::chrono::milliseconds(500));
                if (!out->pending.empty()) flush(lk);
            }
        });
        opt.on_output = [out, flush](const std::string& chunk) {
            std::unique_lock<std::mutex> lk(out->mu);
            out->pending += chunk;
            out->tail += chunk;
            out->bytes += (int64_t)chunk.size();
            if (out->tail.size() > 2 * kTail) out->tail.erase(0, out->tail.size() - kTail);
            if (out->pending.size() > 16 * 1024) flush(lk);
        };
        nxsh::Result res = nxsh::run(t->info.command, opt);
        std::string tail;
        {
            std::unique_lock<std::mutex> lk(out->mu);
            out->done = true;
            out->last_event = 0;
            flush(lk);
            tail = out->tail;
        }
        out->cv.notify_all();
        flusher.join();
        std::string status = res.cancelled || t->cancel.load() ? "cancelled" : res.exit_code == 0 && !res.timed_out ? "completed" : "failed";
        std::string error;
        if (res.timed_out) error = "It timed out after " + duration_text(limit) + ".";
        finish_task(t, status, tail_of(tail, kTail), error, res.exit_code);
        task_threads_--;
    }, 256 * 1024);
    return true;
}

std::vector<Engine::BgTask> Engine::tasks(const std::string& session_id) {
    Lock lk(mu_);
    std::vector<BgTask> out;
    for (auto& kv : tasks_)
        if (session_id.empty() || kv.second->info.session_id == session_id) out.push_back(kv.second->info);
    std::sort(out.begin(), out.end(), [](const BgTask& a, const BgTask& b) { return a.started > b.started; });
    return out;
}

bool Engine::task(const std::string& id, BgTask& out) {
    Lock lk(mu_);
    auto it = tasks_.find(id);
    if (it == tasks_.end()) return false;
    out = it->second->info;
    return true;
}

bool Engine::wait_task(const std::string& id, int64_t timeout_ms, const std::atomic<bool>* cancel, bool claim) {
    Lock lk(mu_);
    auto it = tasks_.find(id);
    if (it == tasks_.end()) return false;
    std::shared_ptr<TaskRt> t = it->second;
    if (claim) t->waiters++;
    int64_t until = now_ms() + std::max<int64_t>(0, timeout_ms);
    while (t->info.status == "running" && now_ms() < until && !(cancel && cancel->load()) && !shut_down_)
        cv_.wait_for(lk, std::chrono::milliseconds(100));
    if (claim) t->waiters--;
    return t->info.status != "running";
}

bool Engine::cancel_task(const std::string& id) {
    std::string child;
    {
        Lock lk(mu_);
        auto it = tasks_.find(id);
        if (it == tasks_.end() || it->second->info.status != "running") return false;
        it->second->cancel = true;
        child = it->second->info.child_session;
        cv_.notify_all();
    }
    if (!child.empty()) {
        // abort() leaves background sessions alone when their parent stops,
        // so take it off the list first.
        {
            Lock lk(mu_);
            bg_sessions_.erase(child);
        }
        abort(child);
    }
    return true;
}

void Engine::mark_task_delivered(const std::string& id) {
    Lock lk(mu_);
    auto it = tasks_.find(id);
    if (it != tasks_.end() && it->second->info.status != "running") it->second->info.delivered = true;
}

bool Engine::working() {
    Lock lk(mu_);
    for (auto& kv : sessions_)
        if (kv.second->busy || kv.second->worker_running) return true;
    for (auto& kv : tasks_)
        if (kv.second->info.status == "running") return true;
    return false;
}

int Engine::running_tasks() {
    Lock lk(mu_);
    int n = 0;
    for (auto& kv : tasks_)
        if (kv.second->info.status == "running") n++;
    return n;
}

}  // namespace oc
