// ovl_app.cpp: what the overlay does: it asks the sysmodule and the agent
// (sessions, prompts, questions, tasks, cheats, frozen values, macros), and
// gets messages to the agent. How it looks is in ovl_ui.cpp and ovl_kb.cpp.
#include "ovl_disk.hpp"
#include "ovl_ui.hpp"

#include <dirent.h>
#include <pthread.h>
#include <sys/stat.h>

#include <algorithm>
#include <cstdlib>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <thread>

#ifndef OCNX_BUILD
#define OCNX_BUILD "host"
#endif

namespace ovl {

namespace {

constexpr long kLogMax = 64 * 1024;   // then overlay.log becomes overlay.log.1

// What the agent is at, as OpenCodeNX names it: these, or a tool and its work.
std::string activity_text(const std::string& a) {
    static const char* const known[] = {OC_TEXT("thinking"), OC_TEXT("writing"), OC_TEXT("waiting for permission"), OC_TEXT("waiting for your answer")};
    for (const char* k : known)
        if (a == k) return T(k);
    return a;
}

std::string read_file(const std::string& path) {
    std::string out;
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) return out;
    char buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0 && out.size() < (1u << 20)) out.append(buf, n);
    fclose(f);
    return out;
}

bool write_file(const std::string& path, const std::string& data) {
    // Makes the folders on the way.
    for (size_t i = path.find('/', path.find(':') == std::string::npos ? 1 : path.find(':') + 2); i != std::string::npos;
         i = path.find('/', i + 1))
        mkdir(path.substr(0, i).c_str(), 0777);
    FILE* f = fopen(path.c_str(), "wb");
    if (!f) return false;
    bool ok = fwrite(data.data(), 1, data.size(), f) == data.size();
    return fclose(f) == 0 && ok;
}

uint64_t hash_text(const std::string& s) {
    uint64_t h = 1469598103934665603ull;
    for (unsigned char c : s) h = (h ^ c) * 1099511628211ull;
    return h;
}

}  // namespace

// ── Requests on a thread of their own ──

struct App::Worker {
    App* app;
    pthread_t th{};
    std::mutex mu;
    std::condition_variable cv;
    std::deque<Job> q;
    bool stop = false;
    static void* run(void* p) {
        Worker* w = (Worker*)p;
        if (w->app->env_.on_thread) w->app->env_.on_thread(false);
        for (;;) {
            Job j;
            {
                std::unique_lock<std::mutex> lk(w->mu);
                w->cv.wait(lk, [&] { return w->stop || !w->q.empty(); });
                if (w->stop) return nullptr;
                j = std::move(w->q.front());
                w->q.pop_front();
            }
            int timeout = j.url.find("/v1/input") != std::string::npos ? 130000 : w->app->env_.timeout_ms;
            Reply r = http(j.method, j.url, j.body, j.bearer, timeout);
            w->app->log_reply(j.method, j.url, r);
            std::lock_guard<std::mutex> g(w->app->done_mu_);
            w->app->finished_.emplace_back(std::move(r), std::move(j.done));
        }
    }
};

struct App::DiskWorker {
    App* app;
    pthread_t th{};
    std::mutex mu;
    std::condition_variable cv;
    std::deque<DiskJob> q;
    bool stop = false;
    static void* run(void* p) {
        DiskWorker* w = (DiskWorker*)p;
        if (w->app->env_.on_thread) w->app->env_.on_thread(true);
        for (;;) {
            DiskJob j;
            {
                std::unique_lock<std::mutex> lk(w->mu);
                w->cv.wait(lk, [&] { return w->stop || !w->q.empty(); });
                if (w->stop) return nullptr;
                j = std::move(w->q.front());
                w->q.pop_front();
            }
            Reply r = j.work();
            std::lock_guard<std::mutex> g(w->app->done_mu_);
            w->app->disk_done_.emplace_back(std::move(r), std::move(j.done));
        }
    }
};

App::App(Env env, Font& font) : env_(std::move(env)), font_(font) {
    log_path_ = env_.sd + "/switch/OpenCodeNX/logs/overlay.log";
    // Where an older overlay kept it.
    for (const char* ext : {"", ".1"}) {
        std::string old = env_.sd + "/switch/OpenCodeNX/overlay.log" + ext;
        struct stat st;
        if (stat(old.c_str(), &st) != 0) continue;
        mkdir((env_.sd + "/switch/OpenCodeNX/logs").c_str(), 0777);
        if (stat((log_path_ + ext).c_str(), &st) == 0 || rename(old.c_str(), (log_path_ + ext).c_str()) != 0) remove(old.c_str());
    }
    load_config();
    load_language();
    log(std::string("started, build ") + OCNX_BUILD + "; the sysmodule at " + env_.ocnxd +
        (env_.ocnxd_token.empty() ? ", without its token (console-control.json has none)" : ""));
    if (!env_.sync) {
        worker_.reset(new Worker());
        worker_->app = this;
        pthread_attr_t at;
        pthread_attr_init(&at);
        pthread_attr_setstacksize(&at, 256 * 1024);
        pthread_create(&worker_->th, &at, Worker::run, worker_.get());
        disk_.reset(new DiskWorker());
        disk_->app = this;
        pthread_create(&disk_->th, &at, DiskWorker::run, disk_.get());
        pthread_attr_destroy(&at);
    }
}

App::~App() {
    if (disk_) {
        {
            std::lock_guard<std::mutex> g(disk_->mu);
            disk_->stop = true;
        }
        disk_->cv.notify_all();
        pthread_join(disk_->th, nullptr);
    }
    if (worker_) {
        {
            std::lock_guard<std::mutex> g(worker_->mu);
            worker_->stop = true;
        }
        worker_->cv.notify_all();
        pthread_join(worker_->th, nullptr);
    }
    log("closed");
    log_flush();
}

// ── The log ──

void App::log(const std::string& line, const std::string& extra) {
    std::lock_guard<std::mutex> g(log_mu_);
    if (line == log_last_) {
        log_repeats_++;
        return;
    }
    struct stat st;
    if (stat(log_path_.c_str(), &st) == 0 && st.st_size > kLogMax) {
        remove((log_path_ + ".1").c_str());   // the SD card won't rename onto a file
        rename(log_path_.c_str(), (log_path_ + ".1").c_str());
    }
    FILE* f = fopen(log_path_.c_str(), "ab");
    if (!f) {
        write_file(log_path_, "");   // makes the folders
        f = fopen(log_path_.c_str(), "ab");
        if (!f) return;
    }
    if (log_repeats_) fprintf(f, "          (%d more times)\n", log_repeats_);
    // The console's clock since it was turned on (steady_clock on the
    // console), so lines line up with logs/sysmodule.log.
    double up = (double)std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now().time_since_epoch()).count() / 1000.0;
    fprintf(f, "%8.1f  %s%s\n", up, line.c_str(), extra.c_str());
    fclose(f);
    log_last_ = line;
    log_repeats_ = 0;
}

void App::log_flush() {
    std::lock_guard<std::mutex> g(log_mu_);
    if (!log_repeats_) return;
    if (FILE* f = fopen(log_path_.c_str(), "ab")) {
        fprintf(f, "          (%d more times)\n", log_repeats_);
        fclose(f);
    }
    log_repeats_ = 0;
    log_last_.clear();
}

std::string App::where(const std::string& url) const {
    if (!env_.ocnxd.empty() && url.compare(0, env_.ocnxd.size(), env_.ocnxd) == 0) return "sysmodule " + url.substr(env_.ocnxd.size());
    return url;
}

// A request's failure is logged when it starts and when its reason
// changes, then after 10, 100 and 1000 in a row; it working again ends the
// run. Slow answers (3 s or more) are logged too.
void App::log_reply(const std::string& method, const std::string& url, const Reply& r) {
    std::string what = method + " " + where(url);
    std::string key = method + " " + url.substr(0, url.find('?'));
    std::string took = " (" + std::to_string(r.ms) + " ms)";
    std::string line;
    {
        std::lock_guard<std::mutex> g(fails_mu_);
        Fails& f = fails_[key];
        if (!r.ok()) {
            std::string why = (r.status ? "answered " + std::to_string(r.status) + ": " : "") + r.error +
                              (r.detail.empty() ? "" : " [" + r.detail + "]");
            f.n++;
            if (why != f.last) line = what + ": " + why;
            else if (f.n == 10 || f.n == 100 || f.n == 1000) line = what + ": still failing, " + std::to_string(f.n) + " times in a row";
            f.last = why;
        } else {
            if (f.n) line = what + ": works again after " + std::to_string(f.n) + (f.n == 1 ? " failure" : " failures");
            else if (r.ms >= 3000) line = what + ": slow";
            if (!line.empty()) took = " (" + std::to_string(r.ms) + " ms, " + std::to_string(r.bytes) + " bytes)";
            f = Fails();
        }
    }
    if (!line.empty()) log(line, took);
}

void App::load_config() {
    Json c;
    if (Json::parse(read_file(env_.sd + "/switch/OpenCodeNX/console-control.json"), c) && c.is_object()) {
        if (env_.ocnxd_token.empty()) env_.ocnxd_token = c["token"].str();
        if (env_.ocnxd.empty()) env_.ocnxd = "http://127.0.0.1:" + std::to_string(c["port"].integer(4097));
        if (c["web"]["on"].boolean(false)) web_port_ = (int)c["web"]["port"].integer(0);
    }
    if (env_.ocnxd.empty()) env_.ocnxd = "http://127.0.0.1:4097";
}

void App::request(const std::string& method, const std::string& url, const std::string& body,
                  const std::string& bearer, std::function<void(Reply&)> done) {
    // The agent's answers say whether it answers at all.
    if (const Agent* a = agent()) {
        std::string base = a->url;
        while (!base.empty() && base.back() == '/') base.pop_back();
        if (!base.empty() && url.compare(0, base.size(), base) == 0)
            done = [this, d = std::move(done)](Reply& r) {
                note_agent(r);
                if (d) d(r);
            };
    }
    // What's shown is drawn again when an answer says something new.
    done = [this, get = method == "GET", url, d = std::move(done)](Reply& r) {
        uint64_t h = (r.hash ^ (uint64_t)r.status) * 1099511628211ull ^ hash_text(r.error);
        if (!get || bodies_[url] != h) dirty_ = true;
        if (get) bodies_[url] = h;
        if (d) d(r);
    };
    if (env_.sync || !worker_) {
        Reply r = http(method, url, body, bearer, env_.timeout_ms);
        log_reply(method, url, r);
        done(r);
        return;
    }
    in_flight_++;
    {
        std::lock_guard<std::mutex> g(worker_->mu);
        worker_->q.push_back(Job{method, url, body, bearer, std::move(done)});
    }
    worker_->cv.notify_one();
}

void App::disk_job(std::function<Reply()> work, std::function<void(Reply&)> done) {
    if (env_.sync || !disk_) {
        Reply r = work();
        done(r);
        return;
    }
    disk_busy_ = true;
    {
        std::lock_guard<std::mutex> g(disk_->mu);
        disk_->q.push_back(DiskJob{std::move(work), std::move(done)});
    }
    disk_->cv.notify_one();
}

void App::settle(int timeout_ms) {
    auto t0 = std::chrono::steady_clock::now();
    while (in_flight_ > 0 || disk_busy_) {
        Input none;
        tick(none, now_);
        if (in_flight_ == 0 && !disk_busy_) break;
        if (std::chrono::steady_clock::now() - t0 > std::chrono::milliseconds(timeout_ms)) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
}

const App::Agent* App::agent() const {
    if (agents_.empty()) return nullptr;
    return &agents_[std::min<size_t>((size_t)agent_ix_, agents_.size() - 1)];
}

std::string App::agent_url(const std::string& path) const {
    const Agent* a = agent();
    if (!a) return "";
    std::string base = a->url;
    while (!base.empty() && base.back() == '/') base.pop_back();
    return base + path;
}

void App::toast(const std::string& s, uint64_t ms) {
    toast_ = s;
    toast_until_ = now_ + ms;
    dirty_ = true;
    log("said: " + s);
}

// The menus' language, as OpenCodeNX left it: its code, then its texts.
void App::load_language() {
    std::string path = env_.sd + "/switch/OpenCodeNX/console/language.txt";
    struct stat st;
    int64_t stamp = stat(path.c_str(), &st) == 0 ? (int64_t)st.st_mtime * 1000003 + (int64_t)st.st_size : 0;
    if (stamp == language_stamp_) return;
    language_stamp_ = stamp;
    std::string text = read_file(path);
    size_t e = std::min(text.find('\n'), text.size());
    oc::i18n::use(text.substr(0, e), e < text.size() ? text.substr(e + 1) : "");
    font_.set_chinese(oc::i18n::language() == "zh");
}

void App::show(bool s) {
    if (s != shown_) log(s ? "shown" : "hidden");
    shown_ = s;
    if (s) next_poll_ = next_status_ = 0;
    if (s) load_language();
    dirty_ = true;
    through_at_ = 0;
    if (!s) {
        through_ = false;
        // Said at once, ahead of a macro played next (requests go in turn),
        // so its input doesn't wait for a panel that's gone.
        if (through_said_ && !through_unknown_ && !env_.ocnxd.empty()) {
            through_said_ = 0;
            request("GET", env_.ocnxd + "/v1/overlay?state=0", "", env_.ocnxd_token, [](Reply&) {});
        }
    }
}

// Every half second while the panel is open, the sysmodule hears whether
// the overlay holds the controller and says whether the agent's input goes
// to the game: then main.cpp lets go, and the next question (at once) is
// how the sysmodule knows it can press. Once more as the panel hides.
void App::poll_through(uint64_t now) {
    if (through_asking_ || through_unknown_ || env_.ocnxd.empty() || now < through_at_) return;
    int state = !shown_ ? 0 : through_ ? 2 : 1;
    if (!state && !through_said_) return;
    through_asking_ = true;
    request("GET", env_.ocnxd + "/v1/overlay?state=" + std::to_string(state), "", env_.ocnxd_token, [this, state](Reply& r) {
        through_asking_ = false;
        through_said_ = state;
        if (r.status == 404) {   // an older sysmodule
            through_unknown_ = true;
            return;
        }
        bool t = shown_ && r.ok() && r.json["through"].boolean(false);
        if (t != through_) log(t ? "the agent's input goes to the game: the panel only shows it" : "the panel takes the controller back");
        through_at_ = t != through_ ? 0 : now_ + 500;
        if (t != through_) dirty_ = true;
        through_ = t;
    });
}

void App::goodbye() {
    if (!through_said_ || through_unknown_ || env_.ocnxd.empty()) return;
    http("GET", env_.ocnxd + "/v1/overlay?state=0", "", env_.ocnxd_token, 500);
    through_said_ = 0;
}

std::string App::banner() const {
    if (shown_ || !agent()) return "";
    if (perms_.is_array() && perms_.size() > 0) return T("OpenCodeNX asks: {0}", {perms_[0]["title"].str(perms_[0]["permission"].str())});
    if (questions_.is_array() && questions_.size() > 0)
        return T("OpenCodeNX asks: {0}", {questions_[0]["questions"][0]["question"].str(T("a question"))});
    return "";
}

// ── Polling ──

void App::refresh(uint64_t now) {
    if (in_flight_ > 0 || now < next_poll_) return;
    // Closer together while a message is on its way, or the open chat's
    // agent works.
    bool waits = false;
    for (const auto& m : msgs_) waits = waits || m.tries < kTries;
    next_poll_ = now + (!shown_ ? (waits ? 1000 : 3000) : waits ? 400 : in_chat() && sbusy_ ? 800 : 1500);
    request("GET", env_.ocnxd + "/v1/agent", "", env_.ocnxd_token, [this](Reply& r) {
        // One or two lost in a row keep what the last one said (the agents,
        // and why the chat agent didn't start); the third says why.
        if (!r.ok() && agents_known_ && ++agent_fails_ < 3) return;
        if (r.ok()) agent_fails_ = 0;
        agents_known_ = true;
        std::vector<Agent> list;
        std::string seen, seen_key;   // for the log: every agent, and whether it was left out
        for (const auto& a : r.json["agents"].elements()) {
            Agent g;
            g.url = a["url"].str();
            g.token = a["token"].str();
            g.name = a["name"].str("OpenCodeNX");
            g.age = (int)a["age_s"].integer();
            g.kind = a["kind"].str();
            g.pid = (uint64_t)a["pid"].integer();
            g.pauses = a["pauses"].boolean(false);
            if (g.age < 300) list.push_back(g);   // it says so every minute
            std::string one = g.name + " at " + g.url + (g.token.empty() ? " without a token" : "");
            seen_key += one + (g.age < 300 ? "; " : " (old); ");
            seen += one + (g.age < 300 ? ", heard " : ", left out: last heard ") + std::to_string(g.age) + " s ago; ";
        }
        agent_err_ = r.ok() ? "" : r.error;
        chat_ = r.json["chat"].str();
        if (r.ok() && seen_key != logged_agents_) {
            log(seen.empty() ? "agents: none (no OpenCodeNX said where it is)" : "agents: " + seen.substr(0, seen.size() - 2));
            logged_agents_ = seen_key;
        }
        if (r.ok() && chat_ != logged_chat_) {
            log("the chat without the app: " + (chat_.empty() ? std::string("(not said)") : chat_));
            logged_chat_ = chat_;
        }
        bool had = agent() != nullptr;
        agents_ = list;
        if (agent_ix_ >= (int)agents_.size()) agent_ix_ = 0;
        if (agent()) refresh_agent_lists();
        else if (had) { perms_ = Json(); questions_ = Json(); sessions_ = Json(); tasks_ = Json(); }
    });
    if (!shown_) return;
    if (now >= next_status_) {
        next_status_ = now + 1500;
        request("GET", env_.ocnxd + "/v1/status", "", env_.ocnxd_token, [this](Reply& r) {
            if (r.ok()) {
                status_ = r.json;
                sys_off_.clear();
                status_fails_ = 0;
                if (!logged_status_) {
                    const Json& app = r.json["app"];
                    log("the sysmodule: build " + r.json["build"].str("?") + ", up " + std::to_string(r.json["uptime_s"].integer()) +
                        " s, on screen: " + (app.is_object() ? app["name"].str(app["program_id"].str()) : std::string("the HOME menu")));
                    logged_status_ = true;
                }
                return;
            }
            // One poll lost (busy, or the network buffers in use) keeps the last
            // status; three in a row: not answering. It may have ended and said
            // why on the SD card.
            if (++status_fails_ < 3) return;
            status_ = Json();
            std::string dir = env_.sd + "/switch/OpenCodeNX/sysmodule/";
            sys_off_ = read_file(dir + "disabled.txt");
            if (sys_off_.empty()) sys_off_ = read_file(dir + "stopped.txt");
            while (!sys_off_.empty() && (sys_off_.back() == '\n' || sys_off_.back() == '\r')) sys_off_.pop_back();
            if (logged_status_ || status_fails_ == 3)
                log("the sysmodule isn't answering" + (sys_off_.empty() ? std::string() : ": it ended: " + sys_off_));
            logged_status_ = false;
        });
    }
    if (screen_ == S_HOME && tab_ == T_CHEATS)
        request("GET", env_.ocnxd + "/v1/cheats", "", env_.ocnxd_token, [this](Reply& r) {
            cheats_err_ = r.ok() ? "" : r.error;
            cheats_ = r.ok() ? r.json["cheats"] : Json();
        });
    if (screen_ == S_HOME && tab_ == T_VALUES)
        request("GET", env_.ocnxd + "/v1/memory/frozen", "", env_.ocnxd_token, [this](Reply& r) {
            frozen_err_ = r.ok() ? "" : r.error;
            frozen_ = r.ok() ? r.json["frozen"] : Json();
        });
    if (screen_ == S_HOME && tab_ == T_MACROS) {
        macros_.clear();
        std::string dir = env_.sd + "/switch/OpenCodeNX/console/sequences";
        if (DIR* d = opendir(dir.c_str())) {
            while (struct dirent* e = readdir(d)) {
                std::string n = e->d_name;
                if (n.size() > 5 && n.compare(n.size() - 5, 5, ".json") == 0) macros_.push_back(n.substr(0, n.size() - 5));
            }
            closedir(d);
        }
        std::sort(macros_.begin(), macros_.end());
        dirty_ = true;
    }
}

void App::refresh_agent_lists() {
    const Agent* a = agent();
    if (!a) return;
    std::string tok = a->token;
    request("GET", agent_url("/permission?brief=1"), "", tok, [this](Reply& r) {
        if (!r.ok() && ++perm_fails_ < 3) return;   // the same: one lost poll says nothing
        if (r.ok()) perm_fails_ = 0;
        agent_err_ = r.ok() ? "" : r.error;
        perms_ = r.ok() ? r.json : Json();
    });
    request("GET", agent_url("/question"), "", tok, [this](Reply& r) { questions_ = r.ok() ? r.json : Json(); });
    if (!shown_) return;
    if (in_chat()) refresh_session();
    else if (tab_ == T_AGENT && now_ >= list_retry_at_)
        request("GET", agent_url("/session?limit=15"), "", tok, [this](Reply& r) {
            // Unanswered, it's asked again a little later rather than at
            // every poll: each request left waiting costs the agent a thread.
            list_retry_at_ = r.error == "no answer in time" ? now_ + 15000 : 0;
            if (r.ok()) sessions_ = r.json;
            // It answers: new sessions' model, every 30 s (asked only of an
            // agent that answers, as each request left waiting costs it).
            if (r.ok() && now_ >= new_model_at_) {
                new_model_at_ = now_ + 30000;
                refresh_model("");
            }
            sessions_err_ = r.ok() ? "" : r.error.empty() ? T("the agent answered {0}", {std::to_string(r.status)}) : r.error;
            // OpenCodeNX on this console, paused behind the HOME menu (it
            // runs there only as an application, not from the album): it
            // keeps its port and answers nothing. It says where it is every
            // minute while it runs, so a minute and more of silence means
            // it's paused rather than busy.
            // The chat agent (it says so; an older one is known by the
            // sysmodule saying it's starting or running: the app and the
            // chat agent never run together) isn't paused, it's starting or
            // stuck: its own log says which.
            const Agent* a = agent();
            bool silent = r.error == "no answer in time" && a && a->url.compare(0, 17, "http://127.0.0.1:") == 0;
            bool chat = a && (a->kind == "chat" || (a->kind.empty() && (chat_ == "starting" || chat_ == "running")));
            paused_ = silent && !chat;
            if (silent && chat)
                sessions_err_ = chat_ == "starting" ? T("The chat agent is starting and doesn't answer yet: it's asked again in a moment")
                                : T("The chat agent doesn't answer (its log: /switch/OpenCodeNX/logs/agentd.log)");
            else if (paused_)
                sessions_err_ = a->pauses ? T("OpenCodeNX is paused: started from the album, it stops behind the HOME menu. Open it again, or close it so the chat agent answers here")
                                : a->age >= 70 ? T("OpenCodeNX is paused behind the HOME menu. Open it again, or close it so the chat agent answers here")
                                : T("OpenCodeNX doesn't answer: it's busy, or paused behind the HOME menu. Open it again, or close it so the chat agent answers here");
            if (sessions_err_ != logged_list_err_) {
                log(sessions_err_.empty() ? "the session list loaded: " + std::to_string(sessions_.size()) + " sessions"
                    : std::string("the session list didn't load") + (sessions_.size() ? " (the last one stays)" : " (it says so)") +
                          ": " + sessions_err_);
                logged_list_err_ = sessions_err_;
            }
        });
    else if (tab_ == T_TASKS)
        request("GET", agent_url("/task"), "", tok, [this](Reply& r) { tasks_ = r.ok() ? r.json : Json(); });
}

void App::refresh_disk(uint64_t now) {
    if (!shown_ || disk_busy_ || now < disk_next_) return;
    disk_next_ = now + 1500;
    std::string dir = sessions_dir();
    if (in_chat() && !draft(sid_)) {
        // The agent's answer is newer while it comes (it has what isn't
        // written yet); the SD card's when it doesn't, read again when the
        // session's files change.
        if (agent_brief_at_ && now - agent_brief_at_ < 5000) return;
        std::string sid = sid_, stamp = disk_stamp(dir, sid);
        if (sid == disk_sid_ && stamp == disk_stamp_ && !brief_.is_null()) return;
        disk_job([dir, sid] {
            Reply r;
            std::string title;
            r.json = disk_brief(dir, sid, 30, &title, &r.error);
            r.status = r.json.is_null() ? 404 : 200;
            r.body = title;
            return r;
        }, [this, sid, stamp](Reply& r) {
            if (sid != sid_ || (agent_brief_at_ && now_ - agent_brief_at_ < 5000)) return;
            disk_sid_ = sid;
            disk_stamp_ = stamp;
            if (r.ok()) {
                brief_ = r.json;
                if (stitle_.empty()) stitle_ = r.body;
            } else if (brief_.is_null()) {
                brief_ = Json::array();
                if (!agent()) toast(r.error);
            }
        });
    } else if (screen_ == S_HOME && tab_ == T_AGENT) {
        disk_job([dir] {
            Reply r;
            r.json = disk_sessions(dir, 15, &r.error);
            r.status = r.error.empty() ? 200 : 404;
            return r;
        }, [this](Reply& r) {
            bool had = disk_list_.size() > 0;
            disk_list_ = r.json;
            if (r.error != disk_list_err_ || (!had && disk_list_.size() > 0))
                log(r.error.empty() ? "the SD card: " + std::to_string(disk_list_.size()) + " sessions" : "the SD card: " + r.error);
            disk_list_err_ = r.error;
        });
    }
}

void App::refresh_session() {
    const Agent* a = agent();
    if (!a || draft(sid_)) return;
    std::string sid = sid_;
    request("GET", agent_url("/session/" + sid + "/brief?limit=30"), "", a->token, [this, sid](Reply& r) {
        if (sid != sid_) return;
        agent_brief_at_ = r.ok() ? now_ : 0;
        if (r.ok()) brief_ = r.json;
        else if (r.status == 404) {
            msgs_.erase(std::remove_if(msgs_.begin(), msgs_.end(), [&](const Msg& m) { return m.sid == sid; }), msgs_.end());
            screen_ = S_HOME;
            toast(T("That session is gone"));
        }
    });
    request("GET", agent_url("/session/" + sid), "", a->token, [this, sid](Reply& r) {
        if (sid != sid_ || !r.ok()) return;
        stitle_ = r.json["title"].str(stitle_);
        sbusy_ = r.json["busy"].boolean(false);
        sactivity_ = activity_text(r.json["activity"].str());
    });
}

// ── Input ──

void App::tick(const Input& in, uint64_t now_ms) {
    if (in.down || in.held || in.tap || in.touching || in.rstick_y > 5000 || in.rstick_y < -5000) {
        dirty_ = true;
        bodies_.clear();   // what's shown may not be what they said any more
    }
    run(in, now_ms);
    // Another screen, or something of it that ended.
    uint64_t at = (uint64_t)screen_ | (uint64_t)tab_ << 4 | (uint64_t)qr_open_ << 8 | (uint64_t)through_ << 9 | (uint64_t)shown_ << 10 |
                  (uint64_t)agent_ix_ << 11;
    if (at != at_) {
        at_ = at;
        dirty_ = true;
        bodies_.clear();
    }
    if (toast_on_ && now_ >= toast_until_) dirty_ = true;
    if (close_armed_ && now_ >= close_armed_) {
        close_armed_ = 0;
        dirty_ = true;
    }
    if (shown_ && screen_ == S_HOME && dirty_) rows_for_tab();
}

void App::run(const Input& in, uint64_t now_ms) {
    now_ = now_ms;
    // Results of requests that finished.
    std::deque<std::pair<Reply, std::function<void(Reply&)>>> done, disk_done;
    {
        std::lock_guard<std::mutex> g(done_mu_);
        done.swap(finished_);
        disk_done.swap(disk_done_);
    }
    for (auto& d : done) {
        in_flight_--;
        if (d.second) d.second(d.first);
    }
    for (auto& d : disk_done) {
        disk_busy_ = false;
        dirty_ = true;
        if (d.second) d.second(d.first);
    }
    pump();
    if (macro_pending_ && !shown_) {
        macro_pending_ = false;
        Json f;
        if (macro_name_ == "\x01record") {
            request("POST", env_.ocnxd + "/v1/input/record", "{\"seconds\":10}", env_.ocnxd_token, [this](Reply& r) {
                show(true);
                if (!r.ok()) { toast(T("Recording failed: {0}", {r.error})); return; }
                std::string dir = env_.sd + "/switch/OpenCodeNX/console/sequences/";
                std::string name;
                for (int n = 1; n < 1000; n++) {
                    name = "macro-" + std::to_string(n);
                    if (read_file(dir + name + ".json").empty()) break;
                }
                Json f = Json::object();
                f["steps"] = r.json["steps"];
                f["seconds"] = 10;
                f["recorded"] = "overlay";
                if (write_file(dir + name + ".json", f.dump(1) + "\n")) toast(T("Saved {0}", {name}));
                else toast(T("Can't save {0}", {name}));
                tab_ = T_MACROS;
                next_poll_ = 0;
            });
        } else if (Json::parse(read_file(env_.sd + "/switch/OpenCodeNX/console/sequences/" + macro_name_ + ".json"), f)) {
            Json b = Json::object();
            b["who"] = "macro";
            b["keep_ms"] = 3000;   // then the virtual controller is unplugged
            b["steps"] = f["steps"];
            std::string name = macro_name_;
            request("POST", env_.ocnxd + "/v1/input", b.dump(), env_.ocnxd_token, [this, name](Reply& r) {
                if (!r.ok()) { show(true); toast(name + ": " + r.error); }
            });
        }
    }
    refresh(now_ms);
    refresh_disk(now_ms);
    poll_through(now_ms);
    if (env_.local_ip && (!ip_at_ || now_ms - ip_at_ > 5000)) {
        std::string ip = env_.local_ip();
        if (ip != ip_) dirty_ = true;
        ip_ = ip;
        ip_at_ = now_ms ? now_ms : 1;
    }
    if (!shown_ || through_) return;
    if (in.touching && in.finger != finger_) {
        finger_ = in.finger;
        list_.drag = mlist_.drag = sdrag_ = false;
    }
    // The WebUI's address as a QR code: any tap or A, B or ZR closes it.
    if (qr_open_) {
        if (in.tap || (in.down & (K_A | K_B | K_ZR))) qr_open_ = false;
        return;
    }
    if ((in.tap && chip_x_ > 0 && in.ty < kHeader && in.tx >= chip_x_ - 8) || (screen_ == S_HOME && (in.down & K_ZR))) {
        if (!webui_url().empty()) qr_open_ = true;
        else toast(T("The console isn't on a network: no WebUI address yet"));
        return;
    }
    // A tap on something drawn as a button presses it.
    Input i = in;
    if (in.tap)
        for (size_t k = hits_.size(); k-- > 0;) {
            const Hit h = hits_[k];
            if (in.tx < h.x || in.tx >= h.x + h.w || in.ty < h.y || in.ty >= h.y + h.h) continue;
            i.tap = false;
            if (h.act == ACT_MODEL) {
                open_models(kb_purpose_ == "new" || draft(sid_) ? "" : sid_);
                return;
            }
            if (h.act >= ACT_OPTION) qopt_ = h.act - ACT_OPTION;
            i.down |= h.key;
            break;
        }
    if (screen_ == S_KEYBOARD) keyboard_input(i);
    else if (screen_ == S_SESSION) session_input(i);
    else if (screen_ == S_MODELS) models_input(i);
    else home_input(i);
}

// How long ago that was, in a word.
static std::string ago(int64_t then, int64_t now) {
    if (then <= 0 || now <= 0) return "";
    int64_t m = std::max<int64_t>(0, now - then) / 60000;
    if (m < 1) return T("now");
    if (m < 60) return T("{0} min", {std::to_string(m)});
    if (m < 24 * 60) return T("{0} h", {std::to_string(m / 60)});
    return T("{0} d", {std::to_string(m / 60 / 24)});
}

void App::rows_for_tab() {
    // The row picked stays picked as others come and go; at the top, it
    // stays at the top (what the agent asks comes in there).
    int was_kind = -1;
    std::string was_id;
    for (int i = 0; i < (int)rows_.size() && i <= list_.sel; i++) {
        if (!selectable(rows_[i].kind)) continue;
        if (i == list_.sel && was_kind == -2) was_kind = rows_[i].kind, was_id = rows_[i].id;
        else was_kind = -2;   // not the first one
    }
    rows_.clear();
    strip_.clear();
    strip_pulse_ = false;
    if (tab_ == T_AGENT) {
        // What the agent does, in a line.
        std::string s;
        int busy = 0;
        for (const auto& x : sessions_.elements()) busy += x["busy"].boolean(false);
        strip_dot_ = C_FAINT;
        if (!status_.is_object() && !sys_off_.empty()) {
            s = T("The sysmodule ended: {0}. Open OpenCodeNX to start it again.", {sys_off_});
            strip_dot_ = C_BAD;
        } else if (!agents_known_) {
            s = T("Looking for the agent");
            strip_pulse_ = true;
        } else if (agent() && (paused_ || agent_down_)) {
            s = T("{0} doesn't answer", {agent()->name});
            strip_dot_ = C_BAD;
        } else if (agent() && busy) {
            s = busy == 1 ? T("Working on 1 session") : T("Working on {0} sessions", {std::to_string(busy)});
            strip_dot_ = C_ACCENT;
            strip_pulse_ = true;
        } else if (agent()) {
            s = agent()->kind == "chat" ? T("The chat agent is ready") : T("{0} is ready", {agent()->name});
            strip_dot_ = C_GOOD;
        } else if (chat_ == "starting" || chat_ == "running") {
            s = T("The chat agent is starting");
            strip_dot_ = C_ACCENT;
            strip_pulse_ = true;
        } else if (chat_ == "stopped") {
            s = T("The chat agent starts with your message");
        } else if (chat_ == "off") {
            s = T("The chat agent is off in its settings: open OpenCodeNX to talk");
        } else {
            s = chat_.empty() ? T("No agent answers: open OpenCodeNX to talk") : T("The chat agent didn't start: {0}", {chat_});
            if (!agent_err_.empty()) s += " (" + agent_err_ + ")";
            strip_dot_ = C_BAD;
        }
        strip_ = font_.wrap(s, 13, kWidth - 2 * kPad - 16 - (agents_.size() > 1 ? 70 : 0));
        if (strip_.size() > 3) strip_.resize(3);
        for (const auto& p : perms_.elements()) {
            Row r;
            r.kind = 1;
            r.text = T("Allow? {0}", {p["title"].str(p["permission"].str())});
            r.sub = p["tool"].str() + " \xC2\xB7 " + T("A to answer");
            r.id = p["sessionID"].str();
            rows_.push_back(r);
        }
        for (const auto& q : questions_.elements()) {
            Row r;
            r.kind = 2;
            r.text = q["questions"][0]["question"].str();
            r.sub = T("The agent asks \xC2\xB7 A to answer");
            r.id = q["sessionID"].str();
            rows_.push_back(r);
        }
        Row n;
        n.kind = 3;
        n.text = T("New session");
        n.sub = T("Ask the agent anything");
        rows_.push_back(n);
        if (agent() && !paused_ && !agent_down_) {   // the agent answers: it can change the model
            Row r;
            r.kind = 12;
            r.text = new_model_.empty() ? std::string(T("Model")) : T("Model: {0}", {new_model_});
            r.sub = T("For new sessions");
            rows_.push_back(r);
        }
        // The agent's list when it answers (it knows which sessions are
        // working); else the SD card's.
        bool live = agent() && sessions_err_.empty() && sessions_.is_array();
        const Json& list = live ? sessions_ : disk_list_;
        std::vector<const Msg*> drafts;   // the new sessions that aren't made yet
        for (const auto& m : msgs_)
            if (draft(m.sid) && (drafts.empty() || drafts.back()->sid != m.sid)) drafts.push_back(&m);
        if (list.size() || !drafts.empty()) {
            Row r;
            r.kind = 20;
            r.text = T("Sessions");
            rows_.push_back(r);
        }
        for (size_t i = drafts.size(); i-- > 0;) {
            Row r;
            r.kind = 14;
            r.text = drafts[i]->text.substr(0, drafts[i]->text.find('\n'));
            r.sub = stage(*drafts[i]);
            r.id = drafts[i]->sid;
            r.on = !drafts[i]->failed_at;
            rows_.push_back(r);
        }
        if (!live && list.size() > 0 && agent() && !sessions_err_.empty()) {
            Row r;
            r.text = T("Read from the SD card");
            r.sub = sessions_err_;
            rows_.push_back(r);
        } else if (list.size() == 0 && (!sessions_err_.empty() || (!disk_list_err_.empty() && drafts.empty()))) {
            Row r;
            bool none = sessions_err_.empty() && disk_list_err_ == kNoSessions;
            r.text = none ? T("No sessions yet") : T("The sessions didn't load");
            r.sub = none ? T("Your chats show here") : !sessions_err_.empty() ? sessions_err_ : disk_list_err_;
            if (none) r.id = "none";
            rows_.push_back(r);
        }
        // The paused app said which process it is: the sysmodule closes it,
        // and its chat agent answers in its place.
        if (paused_ && agent() && agent()->pid) {
            Row r;
            r.kind = 10;
            r.text = T("Close OpenCodeNX");
            r.sub = close_armed_ && now_ < close_armed_ ? T("A again to close it") : T("Its sessions stay, and the chat agent answers here");
            rows_.push_back(r);
        }
        int64_t wall = env_.wall_ms ? env_.wall_ms() : 0;
        for (const auto& x : list.elements()) {
            Row r;
            r.kind = 4;
            r.text = x["title"].str(T("Untitled"));
            r.id = x["id"].str();
            int64_t n = x["messages"].integer();
            const Msg* kept = nullptr;
            for (const auto& m : msgs_)
                if (m.sid == r.id && !m.ok_at && !kept) kept = &m;
            if (kept) {
                r.sub = stage(*kept);
                r.on = !kept->failed_at;
            } else if (x["busy"].boolean(false)) {
                r.on = true;
                r.sub = x["activity"].str().empty() ? T("Working") : activity_text(x["activity"].str());
                if (r.sub.empty()) r.sub = T("Working");
            } else if (n > 0) {
                r.sub = n == 1 ? T("1 message") : T("{0} messages", {std::to_string(n)});
            }
            r.side = ago(x["time"]["updated"].integer(), wall);
            rows_.push_back(r);
        }
    } else if (tab_ == T_TASKS) {
        for (const auto& t : tasks_.elements()) {
            Row r;
            r.kind = 5;
            r.id = t["id"].str();
            r.text = t["description"].str(t["title"].str(t["command"].str(r.id)));
            std::string st = t["status"].str();
            r.on = st == "running";
            r.sub = st + (r.on ? std::string(" \xC2\xB7 ") + T("X to stop") : std::string());
            rows_.push_back(r);
        }
    } else if (tab_ == T_CHEATS) {
        for (const auto& c : cheats_.elements()) {
            Row r;
            r.kind = 6;
            r.id = std::to_string(c["id"].integer());
            r.text = c["name"].str();
            r.on = c["enabled"].boolean(false);
            r.sub = r.on ? T("On") : T("Off");
            rows_.push_back(r);
        }
    } else if (tab_ == T_VALUES) {
        for (const auto& f : frozen_.elements()) {
            Row r;
            r.kind = 7;
            r.id = f["address"].str();
            unsigned long long v = strtoull(f["value"].str().c_str(), nullptr, 16);
            r.text = r.id + " = " + std::to_string(v);
            r.sub = T("{0} bytes, frozen \xC2\xB7 A to let go", {std::to_string(f["width"].integer())});
            rows_.push_back(r);
        }
    } else if (tab_ == T_MACROS) {
        Row rec;
        rec.kind = 9;
        rec.text = T("Record a macro");
        rec.sub = T("The next 10 seconds of your controller");
        rows_.push_back(rec);
        for (const auto& m : macros_) {
            Row r;
            r.kind = 8;
            r.id = m;
            r.text = m;
            r.sub = T("A to play it in the game");
            rows_.push_back(r);
        }
    }
    size_rows(rows_);
    if (was_kind >= 0)
        for (int i = 0; i < (int)rows_.size(); i++)
            if (rows_[i].kind == was_kind && rows_[i].id == was_id) list_.sel = i;
    list_.sel = std::max(0, std::min(list_.sel, (int)rows_.size() - 1));
    if (was_kind < 0)
        for (list_.sel = 0; list_.sel < (int)rows_.size() - 1 && !selectable(rows_[list_.sel].kind);) list_.sel++;
}

void App::activate(const Row& r) {
    switch (r.kind) {
    case 1: case 2: case 4:
        open_session(r.id, r.kind == 4 ? r.text : "");
        break;
    case 3: open_keyboard("new"); break;
    case 12: open_models(""); break;
    case 14: open_draft(r.id); break;
    case 6: {
        std::string name = r.text;
        bool on = r.on;
        request("POST", env_.ocnxd + "/v1/cheats/toggle", "{\"id\":" + r.id + "}", env_.ocnxd_token, [this, name, on](Reply& rep) {
            toast(rep.ok() ? on ? T("{0}: off", {name}) : T("{0}: on", {name}) : rep.error);
            next_poll_ = 0;
        });
        break;
    }
    case 7: {
        Json b = Json::object();
        b["address"] = r.id;
        request("POST", env_.ocnxd + "/v1/memory/unfreeze", b.dump(), env_.ocnxd_token, [this](Reply& rep) {
            toast(rep.ok() ? T("Let go") : rep.error);
            next_poll_ = 0;
        });
        break;
    }
    case 8: play_macro(r.id); break;
    case 9: record_macro(); break;
    case 10:
        if (close_armed_ && now_ < close_armed_) close_paused();
        else {
            close_armed_ = now_ + 4000;
            toast(T("A again closes OpenCodeNX"));
        }
        break;
    default: break;
    }
}

// Asks the sysmodule to close the OpenCodeNX that is paused behind the HOME
// menu: it checks that it still doesn't answer, ends its process and starts
// the chat agent once the port is free. Sessions are on the SD card already.
void App::close_paused() {
    const Agent* a = agent();
    close_armed_ = 0;
    if (!a) return;
    Json b = Json::object();
    b["url"] = a->url;
    log("closing the paused OpenCodeNX at " + a->url);
    request("POST", env_.ocnxd + "/v1/agent/close", b.dump(), env_.ocnxd_token, [this](Reply& r) {
        if (!r.ok()) {
            toast(r.error.empty() ? T("The sysmodule answered {0}", {std::to_string(r.status)}) : r.error);
            next_poll_ = 0;
            return;
        }
        chat_ = r.json["chat"].str("starting");
        agents_.clear();
        agent_ix_ = 0;
        paused_ = false;
        agent_down_ = false;
        list_retry_at_ = 0;
        sessions_ = perms_ = questions_ = tasks_ = Json();
        sessions_err_.clear();
        toast(chat_ == "off" ? T("Closed OpenCodeNX (the chat agent is off in its settings)")
                             : T("Closed OpenCodeNX: the chat agent starts in a moment"), 5000);
        next_poll_ = 0;
    });
}

void App::play_macro(const std::string& name) {
    macro_name_ = name;
    macro_pending_ = true;
    show(false);
}

void App::record_macro() {
    macro_name_ = "\x01record";
    macro_pending_ = true;
    show(false);
}

// ── Messages to the agent ──

App::Msg* App::msg(int n) {
    for (auto& m : msgs_)
        if (m.n == n) return &m;
    return nullptr;
}

const App::Msg* App::msg_here(bool failed) const {
    for (const auto& m : msgs_)
        if (m.sid == sid_ && (m.failed_at != 0) == failed && !arrived(m)) return &m;
    return nullptr;
}

// Written on the keyboard: its chat opens with it at once (a new session's
// too, though it isn't made yet), and it goes as soon as it can.
void App::send_text(const std::string& text) {
    size_t from = text.find_first_not_of(" \n");
    if (from == std::string::npos) return;
    std::string t = text.substr(from, text.find_last_not_of(" \n") + 1 - from);
    ed_.clear();
    if (kb_purpose_ == "answer") {
        screen_ = S_SESSION;
        answer_question(t);
        return;
    }
    if (kb_purpose_ == "new") open_draft();
    Msg m;
    m.n = ++msg_n_;
    m.text = t;
    m.sid = sid_;
    msgs_.push_back(m);
    starget_ = spos_ = svel_ = 0;
    screen_ = S_SESSION;
    next_poll_ = 0;
    if (!agent()) log("a message waits for an agent");
    pump();
}

void App::pump() {
    // The chat has it, or the agent took it a while ago.
    for (size_t i = 0; i < msgs_.size();) {
        const Msg& m = msgs_[i];
        bool open = m.sid == sid_ && in_chat();
        bool gone = m.ok_at && ((m.sid == sid_ && arrived(m)) || (open ? agent_brief_at_ > m.ok_at + 1500 : now_ > m.ok_at + 5000));
        if (gone) msgs_.erase(msgs_.begin() + (long)i), dirty_ = true;
        else i++;
    }
    for (size_t i = 0; i < msgs_.size(); i++) {
        Msg& m = msgs_[i];
        bool first = true;   // one at a time for each session, in order
        for (size_t k = 0; k < i; k++) first = first && msgs_[k].sid != m.sid;
        if (!first || m.going || m.ok_at || m.tries >= kTries) continue;
        if (!agent()) {
            start_chat();
            continue;
        }
        if (m.failed_at) {
            // Again once the agent answers, unless the agent's newer copy of
            // the chat shows it arrived after all.
            if (agent_down_ || paused_ || now_ < m.retry_at) continue;
            bool open = in_chat() && !draft(m.sid) && m.sid == sid_;
            if (open && agent_brief_at_ <= m.failed_at) continue;
            if (open && arrived(m)) {
                log("the message that seemed lost had reached the agent");
                msgs_.erase(msgs_.begin() + (long)i);
                dirty_ = true;
                return;
            }
            log("the agent answers again: the kept message goes");
        }
        go(m.n);   // answers may change the list: the others go next time
        return;
    }
}

void App::go(int n) {
    Msg* m = msg(n);
    const Agent* a = agent();
    if (!m || !a) return;
    m->going = true;
    m->failed_at = 0;
    if (m->tries == 0) m->after = m->sid == sid_ && brief_.size() ? brief_[brief_.size() - 1]["id"].str() : "";
    dirty_ = true;
    if (!draft(m->sid)) {
        post(n);
        return;
    }
    request("POST", agent_url("/session"), "{}", a->token, [this, n, was = m->sid](Reply& r) {
        std::string id = r.json["id"].str();
        if (!r.ok() || id.empty()) {
            msg_failed(n, r);
            return;
        }
        for (auto& x : msgs_)
            if (x.sid == was) x.sid = id;
        bool open = sid_ == was;
        if (open) {
            sid_ = id;
            agent_brief_at_ = 0;
        }
        post(n);
        if (open) refresh_model(id);
    });
}

void App::post(int n) {
    Msg* m = msg(n);
    const Agent* a = agent();
    if (!m) return;
    if (!a) {
        m->going = false;
        return;
    }
    Json part = Json::object();
    part["type"] = "text";
    part["text"] = m->text;
    Json body = Json::object();
    body["parts"] = Json::array();
    body["parts"].push_back(part);
    request("POST", agent_url("/session/" + m->sid + "/prompt_async"), body.dump(), a->token, [this, n](Reply& r) {
        if (!r.ok()) {
            msg_failed(n, r);
            return;
        }
        next_poll_ = 0;
        Msg* m = msg(n);
        if (!m) return;
        m->going = false;
        m->ok_at = now_ ? now_ : 1;
        m->tries = 0;
        m->err.clear();
        if (m->sid == sid_ && screen_ != S_HOME) sbusy_ = true;
        else toast(T("Sent"));
    });
}

// It didn't reach the agent (no answer, the connection broke): it's kept,
// shown in the chat, and goes again once the agent answers. One the agent
// turned down waits for Y.
void App::msg_failed(int n, const Reply& r) {
    next_poll_ = 0;
    Msg* m = msg(n);
    if (!m) return;
    m->going = false;
    m->err = r.error.empty() ? T("the agent answered {0}", {std::to_string(r.status)}) : r.error;
    m->failed_at = now_ ? now_ : 1;
    m->tries = r.status ? kTries : m->tries + 1;
    m->retry_at = now_ + 2000 * (uint64_t)m->tries;
    if (m->sid != sid_ || screen_ != S_SESSION) toast(stage(*m), 5000);
    log("a message didn't reach the agent (" + m->err + ", " + std::to_string(m->tries) + (m->tries == 1 ? " time" : " times") +
        "): " + (m->tries < kTries ? "it goes again when the agent answers" : "it waits for Y"));
}

std::string App::stage(const Msg& m) const {
    if (m.failed_at)
        return m.tries < kTries ? T("Not sent: {0}. It goes again when the agent answers.", {m.err}) : T("Not sent: {0}", {m.err});
    if (m.ok_at) return T("Waiting for the answer");
    if (m.going) return draft(m.sid) ? T("Starting the session") : T("Sending");
    if (agent()) return T("Sending");
    if (!agents_known_) return T("Looking for the agent");
    if (!status_.is_object() && status_fails_ >= 3) return T("The sysmodule isn't answering: open OpenCodeNX to start it");
    if (chat_ == "off") return T("It goes once OpenCodeNX is open (the chat agent is off in its settings)");
    if (chat_.empty()) return T("It goes once an agent answers");
    if (chat_ == "stopped" || chat_ == "starting" || chat_ == "running") return T("Starting the chat agent");
    return T("The chat agent didn't start: {0}", {chat_});
}

void App::start_chat() {
    if (agent() || !agents_known_ || chat_ != "stopped" || chat_asked_ || now_ < chat_next_) return;
    chat_asked_ = true;
    chat_next_ = now_ + 10000;
    request("POST", env_.ocnxd + "/v1/agent/start", "{}", env_.ocnxd_token, [this](Reply& r) {
        chat_asked_ = false;
        if (r.ok()) chat_ = r.json["chat"].str("starting");
        else toast(r.error);
        next_poll_ = 0;
    });
}

// An answer from the agent, or a request to it that didn't get one.
void App::note_agent(const Reply& r) {
    if (r.status != 0) {
        if (agent_down_) log("the agent answers again");
        agent_down_ = paused_ = false;
        return;
    }
    // The overlay's own trouble (its sockets) says nothing of the agent.
    if (r.error.empty() || r.error.compare(0, 12, "no socket fr") == 0 || r.error.compare(0, 11, "bad address") == 0) return;
    agent_down_ = true;
}

// Whether the open chat has the message: one after those it had as it went
// (when that isn't known, only the last one from you can be it).
bool App::arrived(const Msg& m) const {
    const auto& ms = brief_.elements();
    for (size_t i = ms.size(); i-- > 0;) {
        const Json& x = ms[i];
        if (!m.after.empty() && x["id"].string_ref() == m.after) return false;
        if (x["role"].string_ref() != "user") continue;
        const std::string& t = x["text"].string_ref();
        if (t == m.text) return true;
        // The agent sends the end of a long one, after "…".
        size_t d = strlen(dots());
        if (t.size() > d && t.compare(0, d, dots()) == 0) {
            size_t n = t.size() - d;
            if (m.text.size() >= n && m.text.compare(m.text.size() - n, n, t, d, n) == 0) return true;
        }
        if (m.after.empty()) return false;
    }
    return false;
}

void App::reset_chat() {
    sid_.clear();
    stitle_.clear();
    brief_ = Json();
    agent_brief_at_ = 0;
    disk_next_ = 0;
    qopt_ = 0;
    slines_.clear();
    slayout_key_ = 0;
    stotal_ = 0;
    starget_ = spos_ = svel_ = 0;
    sdrag_ = snewer_ = sbusy_ = false;
    sactivity_.clear();
    smodel_.clear();
    bodies_.clear();
    dirty_ = true;
}

void App::open_draft(const std::string& id) {
    reset_chat();
    sid_ = id.empty() ? "new:" + std::to_string(++draft_n_) : id;
    stitle_ = T("New session");
    smodel_ = new_model_;
    brief_ = Json::array();
    screen_ = S_SESSION;
}

void App::open_session(const std::string& id, const std::string& title) {
    reset_chat();
    sid_ = id;
    stitle_ = title;
    screen_ = S_SESSION;
    next_poll_ = 0;
    refresh_session();
    refresh_model(id);
}

void App::answer_permission(const std::string& reply) {
    for (const auto& p : perms_.elements()) {
        if (p["sessionID"].str() != sid_) continue;
        Json b = Json::object();
        b["reply"] = reply;
        request("POST", agent_url("/permission/" + p["id"].str() + "/reply"), b.dump(), agent()->token, [this](Reply& r) {
            if (!r.ok()) toast(r.error);
            next_poll_ = 0;
        });
        perms_ = Json();   // until the next poll
        return;
    }
}

// Answers the agent's question: the first of its questions with this, any
// others with their first option.
void App::answer_question(const std::string& answer) {
    for (const auto& q : questions_.elements()) {
        if (q["sessionID"].str() != sid_ || !agent()) continue;
        Json answers = Json::array();
        const Json& qs = q["questions"];
        for (size_t i = 0; i < qs.size(); i++) {
            Json one = Json::array();
            if (i == 0) one.push_back(answer);
            else if (qs[i]["options"].size() > 0) one.push_back(qs[i]["options"][0]["label"].str());
            answers.push_back(one);
        }
        Json b = Json::object();
        b["answers"] = answers;
        request("POST", agent_url("/question/" + q["id"].str() + "/reply"), b.dump(), agent()->token, [this](Reply& r) {
            if (!r.ok()) toast(r.error);
            next_poll_ = 0;
        });
        questions_ = Json();
        qopt_ = 0;
        return;
    }
    toast(T("The question isn't there any more"));
}

std::string App::describe() {
    std::string out;
    static const char* tabs[T_COUNT] = {"agent", "tasks", "cheats", "values", "macros"};
    if (!shown_) return "hidden" + (banner().empty() ? std::string() : ": " + banner());
    if (screen_ == S_HOME) {
        out = std::string("home ") + tabs[tab_] + "\n";
        for (size_t i = 0; i < rows_.size(); i++)
            out += std::string((int)i == list_.sel ? "> " : "  ") + rows_[i].text + " | " + rows_[i].sub + "\n";
        for (size_t i = 0; i < strip_.size(); i++) out += (i ? " " : "STATUS ") + strip_[i] + (i + 1 == strip_.size() ? "\n" : "");
    } else if (screen_ == S_SESSION) {
        out = "session " + stitle_ + (sbusy_ ? " (working)" : "") + (smodel_.empty() ? "" : " [" + smodel_ + "]") + "\n";
        for (const auto& m : brief_.elements()) {
            if (m["thinking"].is_string())
                out += std::string(m["thinking_live"].boolean(false) ? "THINKING: " : "THOUGHT: ") + m["thinking"].str() + "\n";
            out += m["role"].str() + ": " + m["text"].str();
            for (const auto& t : m["tools"].elements()) out += " [" + t["title"].str() + " " + t["status"].str() + "]";
            out += "\n";
        }
        for (const auto& m : msgs_)
            if (m.sid == sid_ && !m.failed_at && !arrived(m)) out += "SENDING " + m.text + " (" + stage(m) + ")\n";
        for (const auto& q : questions_.elements())
            if (q["sessionID"].str() == sid_) out += "QUESTION " + q["questions"][0]["question"].str() + "\n";
        for (const auto& p : perms_.elements())
            if (p["sessionID"].str() == sid_) out += "ASK " + p["permission"].str() + ": " + p["title"].str() + "\n";
        if (stuck_app()) out += "STUCK Y closes OpenCodeNX\n";
        else if (waits_for_y()) out += "WAITS Y sends it again\n";
    } else if (screen_ == S_MODELS) {
        out = "models " + mtitle_ + (msid_.empty() ? " (new sessions)" : " (" + msid_ + ")") + "\n";
        if (mloading_) out += "loading\n";
        if (!merr_.empty()) out += "error: " + merr_ + "\n";
        for (size_t i = 0; i < mrows_.size(); i++) {
            const Row& r = mrows_[i];
            out += std::string((int)i == mlist_.sel ? "> " : "  ") + (r.kind == 20 ? "# " : r.kind == 22 ? "> " : "") + r.text +
                   (r.sub.empty() ? "" : " | " + r.sub) + (r.on ? " [in use]" : "") + "\n";
        }
    } else {
        out = "keyboard " + kb_purpose_ + ": " + ed_.text + "\n";
        for (size_t i = 0; i < kb_alts_.size(); i++) out += ((int)i == kb_alt_ ? "[" : " ") + kb_alts_[i] + ((int)i == kb_alt_ ? "]" : " ");
        if (!kb_alts_.empty()) out += "\n";
        kb_suggest();
        for (const auto& w : kb_sugg_) out += "SUGGESTS " + w + "\n";
    }
    for (const auto& m : msgs_)
        if (m.failed_at) out += "KEPT " + m.text + " (" + m.err + ")\n";
    if (!toast_.empty() && now_ < toast_until_) out += "toast: " + toast_ + "\n";
    if (through_) out += "THROUGH the agent plays the game\n";
    if (!webui_url().empty()) out += "WEBUI " + webui_url() + (qr_open_ ? " (QR)" : "") + "\n";
    return out;
}

std::string App::webui_url() const {
    const Agent* a = agent();
    // OpenCodeNX on a PC: the WebUI is its own.
    if (a && a->url.compare(0, 17, "http://127.0.0.1:") != 0 && a->url.compare(0, 16, "http://localhost") != 0) {
        std::string u = a->url;
        while (!u.empty() && u.back() == '/') u.pop_back();
        return u;
    }
    if (ip_.empty() || ip_ == "127.0.0.1" || ip_ == "0.0.0.0") return "";
    // On this console: the app's port, else the one the sysmodule keeps
    // while the app is closed.
    int port = a ? std::atoi(a->url.c_str() + 17) : 0;
    if (!port) port = web_port_ ? web_port_ : 4096;
    return "http://" + ip_ + ":" + std::to_string(port);
}

// ── The model picker ──

void App::refresh_model(const std::string& sid) {
    const Agent* a = agent();
    if (!a) return;
    request("GET", agent_url("/variant" + (sid.empty() ? std::string() : "?session=" + sid)), "", a->token, [this, sid](Reply& r) {
        if (!r.ok()) return;
        std::string ref = r.json["model"].str(), name = r.json["name"].str(), prov = r.json["provider"].str();
        if (name.empty() && !ref.empty()) name = ref.substr(ref.find('/') + 1);   // an older agent says only its id
        std::string shown = name.empty() ? "" : name + (prov.empty() ? "" : " \xC2\xB7 " + prov);
        if (sid.empty()) new_model_ = shown;
        else if (sid == sid_) smodel_ = shown;
    });
}

void App::open_models(const std::string& sid, const std::string& provider) {
    const Agent* a = agent();
    if (!a) { toast(T("The models come from the agent, and none answers now")); return; }
    if (provider.empty()) {
        if (screen_ != S_MODELS) mback_ = screen_;
        msid_ = sid;
        mtitle_ = T("Model");
    } else {   // kept, to go back to without asking again
        mrows_main_ = mrows_;
        mlist_main_ = mlist_;
    }
    mprovider_ = provider;
    mrows_.clear();
    mlist_ = List();
    merr_.clear();
    mloading_ = true;
    screen_ = S_MODELS;
    std::string q = "/model/choices";
    if (!sid.empty()) q += "?session=" + sid;
    if (!provider.empty()) q += std::string(sid.empty() ? "?" : "&") + "provider=" + provider;
    request("GET", agent_url(q), "", a->token, [this, sid, provider](Reply& r) {
        if (screen_ != S_MODELS || sid != msid_ || provider != mprovider_) return;
        mloading_ = false;
        if (!r.ok()) {
            merr_ = r.status == 404 && r.error.compare(0, 8, "no route") == 0
                        ? T("This agent's OpenCodeNX is older: update it to pick the model here")
                        : r.error.empty() ? T("The agent answered {0}", {std::to_string(r.status)}) : r.error;
            log("the models didn't load: " + merr_);
            return;
        }
        std::string cur = r.json["current"].str();
        int pick = -1;
        for (const auto& g : r.json["groups"].elements()) {
            if (!provider.empty()) {
                mtitle_ = g["title"].str(T("Models"));
            } else {
                Row h;
                h.kind = 20;
                h.text = g["title"].str();
                mrows_.push_back(h);
            }
            if (g["models"].is_array()) {
                for (const auto& m : g["models"].elements()) {
                    Row x;
                    x.kind = 21;
                    x.id = m["ref"].str();
                    x.text = m["name"].str(x.id);
                    x.sub = m["detail"].str();
                    if (m["free"].boolean(false)) x.sub += (x.sub.empty() ? "" : " \xC2\xB7 ") + std::string(T("Free"));
                    x.on = x.id == cur;
                    if (x.on && pick < 0) pick = (int)mrows_.size();
                    mrows_.push_back(x);
                }
            } else if (g["id"].is_string()) {
                Row x;
                x.kind = 22;
                x.id = g["id"].str();
                x.text = g["title"].str(x.id);
                long n = (long)g["count"].integer();
                x.on = cur.compare(0, x.id.size() + 1, x.id + "/") == 0;
                x.sub = (n == 1 ? T("1 model") : T("{0} models", {std::to_string(n)})) + (x.on ? std::string(" \xC2\xB7 ") + T("the one in use is here") : std::string());
                mrows_.push_back(x);
            }
            if (g["more"].integer() > 0) {
                Row x;
                x.kind = 23;
                x.text = T("{0} more", {std::to_string(g["more"].integer())});
                x.sub = T("Pick them in OpenCodeNX or the WebUI");
                mrows_.push_back(x);
            }
        }
        if (mrows_.empty()) merr_ = T("No model works now: connect a provider in OpenCodeNX or the WebUI");
        if (pick < 0)
            for (int i = 0; i < (int)mrows_.size() && pick < 0; i++)
                if (mrows_[i].kind == 21 || mrows_[i].kind == 22) pick = i;
        size_rows(mrows_);
        mlist_.sel = std::max(0, pick);
        int y = 0;
        for (int i = 0; i < mlist_.sel; i++) y += mrows_[i].h;
        mlist_.at = mlist_.to = (float)std::max(0, y - (kHeight - kFooter - kHeader - kBar) / 2);
    });
}

void App::pick_model(const Row& r) {
    const Agent* a = agent();
    if (!a) { toast(T("The agent doesn't answer now")); return; }
    std::string sid = msid_, name = r.text;
    Json b = Json::object();
    b["model"] = r.id;
    request("PATCH", agent_url(sid.empty() ? "/config" : "/session/" + sid), b.dump(), a->token, [this, sid, name](Reply& rep) {
        if (!rep.ok()) { toast(T("The model didn't change: {0}", {rep.error})); return; }
        toast(sid.empty() ? T("Model: {0} (for new sessions)", {name}) : T("Model: {0}", {name}));
        log("model picked: " + name + (sid.empty() ? " for new sessions" : " for " + sid));
        // The session's pick is new sessions' too, as in the app.
        new_model_at_ = 0;
        refresh_model("");
        if (!sid.empty()) refresh_model(sid);
    });
    if (screen_ == S_MODELS) screen_ = mback_;
    if (!sid.empty()) smodel_ = name;
    else new_model_ = name;
    if (draft(sid_)) smodel_ = new_model_;   // the new session that isn't made yet
    std::vector<Row>().swap(mrows_);   // a provider's list can be long: its memory goes back
    std::vector<Row>().swap(mrows_main_);
}

bool App::waits_for_y() const {
    const Msg* m = msg_here(true);
    return m && m->tries >= kTries && agent();
}

bool App::stuck_app() const {
    const Agent* a = agent();
    if (!a || !msg_here(true) || (!agent_down_ && !paused_)) return false;
    return a->url.compare(0, 17, "http://127.0.0.1:") == 0 && a->kind != "chat";
}

}  // namespace ovl
