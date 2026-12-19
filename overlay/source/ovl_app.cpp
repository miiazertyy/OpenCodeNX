// ovl_app.cpp: the overlay's screens: the agent (sessions, prompts,
// questions), its tasks, the game's cheats and frozen values, and macros.
#include "ovl.hpp"
#include "ovl_disk.hpp"

#include <dirent.h>
#include <pthread.h>
#include <sys/stat.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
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

// OpenCode's dark theme.
constexpr uint32_t C_BG = 0xEB0A0A0A, C_LINE = 0xFF2A2A2A, C_TEXT = 0xFFEDEDED, C_DIM = 0xFF8F8F8F,
                   C_ACCENT = 0xFFFAB283, C_SEL = 0xFF1C1C1C, C_BAD = 0xFFE06C75, C_GOOD = 0xFF7FD88F,
                   C_CARD = 0xFF161616, C_KEY = 0xFF202020;

constexpr int kHeader = 64, kTabs = 40, kFooter = 40, kRow = 52, kPad = 16;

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

std::string pretty_combo(std::string c) {
    std::string out;
    size_t i = 0;
    while (i <= c.size()) {
        size_t p = c.find('+', i);
        std::string k = c.substr(i, p == std::string::npos ? std::string::npos : p - i);
        if (k == "DDOWN") k = "Down";
        else if (k == "DUP") k = "Up";
        else if (k == "DLEFT") k = "Left";
        else if (k == "DRIGHT") k = "Right";
        else if (k == "RS" || k == "RSTICK") k = "R3";
        else if (k == "LS" || k == "LSTICK") k = "L3";
        out += (out.empty() ? "" : " + ") + k;
        if (p == std::string::npos) break;
        i = p + 1;
    }
    return out;
}

const char* kKeys[2][4] = {
    {"1234567890", "qwertyuiop", "asdfghjkl-", "zxcvbnm,.?"},
    {"!@#$%^&*()", "\"'/\\:;_=+~", "[]{}<>|`\xE2\x82\xAC\xC2\xA3",
     "\xC3\xA0\xC3\xA9\xC3\xA8\xC3\xAA\xC3\xA7\xC3\xB9\xC3\xB4\xC3\xAE\xC3\xAF\xC3\xBC"},
};
const char* kSpecial[5] = {"Shift", "?123", "Space", "Del", "Send"};

// The n-th character (UTF-8) of a key row.
std::string key_at(const char* row, int n) {
    std::string s = row;
    size_t i = 0;
    for (int k = 0; k < n && i < s.size(); k++) utf8_next(s, i);
    size_t st = i;
    if (i < s.size()) utf8_next(s, i);
    return s.substr(st, i - st);
}

std::string upper(const std::string& k) {
    if (k.size() == 1 && k[0] >= 'a' && k[0] <= 'z') return std::string(1, (char)(k[0] - 32));
    if (k.size() == 2 && (unsigned char)k[0] == 0xC3 && (unsigned char)k[1] >= 0xA0) {
        std::string u = k;
        u[1] = (char)((unsigned char)k[1] - 0x20);
        return u;
    }
    return k;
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
    }
    if (env_.ocnxd.empty()) env_.ocnxd = "http://127.0.0.1:4097";
}

void App::request(const std::string& method, const std::string& url, const std::string& body,
                  const std::string& bearer, std::function<void(Reply&)> done) {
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
    log("said: " + s);
}

void App::show(bool s) {
    if (s != shown_) log(s ? "shown" : "hidden");
    shown_ = s;
    if (s) next_poll_ = 0;
}

std::string App::banner() const {
    if (shown_ || !agent()) return "";
    if (perms_.is_array() && perms_.size() > 0) return "OpenCodeNX asks: " + perms_[0]["title"].str(perms_[0]["permission"].str());
    if (questions_.is_array() && questions_.size() > 0)
        return "OpenCodeNX asks: " + questions_[0]["questions"][0]["question"].str("a question");
    return "";
}

// ── Polling ──

void App::refresh(uint64_t now) {
    if (in_flight_ > 0 || now < next_poll_) return;
    next_poll_ = now + (shown_ ? 1500 : 3000);
    request("GET", env_.ocnxd + "/v1/agent", "", env_.ocnxd_token, [this](Reply& r) {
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
        if (agent() && !pending_text_.empty()) {
            std::string t, p, sid;
            t.swap(pending_text_);
            p.swap(pending_purpose_);
            sid.swap(pending_sid_);
            log("an agent answers: the message typed meanwhile goes");
            send_to(t, p, sid);
        }
    });
    if (!shown_) return;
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
    }
}

void App::refresh_agent_lists() {
    const Agent* a = agent();
    if (!a) return;
    std::string tok = a->token;
    request("GET", agent_url("/permission?brief=1"), "", tok, [this](Reply& r) {
        agent_err_ = r.ok() ? "" : r.error;
        perms_ = r.ok() ? r.json : Json();
    });
    request("GET", agent_url("/question"), "", tok, [this](Reply& r) { questions_ = r.ok() ? r.json : Json(); });
    if (!shown_) return;
    if (screen_ == S_SESSION) refresh_session();
    else if (tab_ == T_AGENT && now_ >= list_retry_at_)
        request("GET", agent_url("/session?limit=15"), "", tok, [this](Reply& r) {
            // Unanswered, it's asked again a little later rather than at
            // every poll: each request left waiting costs the agent a thread.
            list_retry_at_ = r.error == "no answer in time" ? now_ + 15000 : 0;
            if (r.ok()) sessions_ = r.json;
            sessions_err_ = r.ok() ? "" : r.error.empty() ? "the agent answered " + std::to_string(r.status) : r.error;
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
                sessions_err_ = chat_ == "starting" ? "The chat agent is starting and doesn't answer yet: it's asked again in a moment"
                                : "The chat agent doesn't answer (its log: /switch/OpenCodeNX/logs/agentd.log)";
            else if (paused_)
                sessions_err_ = a->pauses ? "OpenCodeNX is paused: started from the album, it stops behind the HOME menu. Open it again, or close it so the chat agent answers here"
                                : a->age >= 70 ? "OpenCodeNX is paused behind the HOME menu. Open it again, or close it so the chat agent answers here"
                                : "OpenCodeNX doesn't answer: it's busy, or paused behind the HOME menu. Open it again, or close it so the chat agent answers here";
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
    if (screen_ == S_SESSION && !sid_.empty()) {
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
    if (!a || sid_.empty()) return;
    std::string sid = sid_;
    request("GET", agent_url("/session/" + sid + "/brief?limit=30"), "", a->token, [this, sid](Reply& r) {
        if (sid != sid_) return;
        agent_brief_at_ = r.ok() ? now_ : 0;
        if (r.ok()) brief_ = r.json;
        else if (r.status == 404) { screen_ = S_HOME; toast("That session is gone"); }
    });
    request("GET", agent_url("/session/" + sid), "", a->token, [this, sid](Reply& r) {
        if (sid != sid_ || !r.ok()) return;
        stitle_ = r.json["title"].str(stitle_);
        sbusy_ = r.json["busy"].boolean(false);
    });
}

// ── Input ──

void App::tick(const Input& in, uint64_t now_ms) {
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
        if (d.second) d.second(d.first);
    }
    if (macro_pending_ && !shown_) {
        macro_pending_ = false;
        Json f;
        if (macro_name_ == "\x01record") {
            request("POST", env_.ocnxd + "/v1/input/record", "{\"seconds\":10}", env_.ocnxd_token, [this](Reply& r) {
                show(true);
                if (!r.ok()) { toast("Recording failed: " + r.error); return; }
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
                if (write_file(dir + name + ".json", f.dump(1) + "\n")) toast("Saved " + name);
                else toast("Can't save " + name);
                tab_ = T_MACROS;
                next_poll_ = 0;
            });
        } else if (Json::parse(read_file(env_.sd + "/switch/OpenCodeNX/console/sequences/" + macro_name_ + ".json"), f)) {
            Json b = Json::object();
            b["steps"] = f["steps"];
            std::string name = macro_name_;
            request("POST", env_.ocnxd + "/v1/input", b.dump(), env_.ocnxd_token, [this, name](Reply& r) {
                if (!r.ok()) { show(true); toast(name + ": " + r.error); }
            });
        }
    }
    refresh(now_ms);
    refresh_disk(now_ms);
    if (!shown_) return;
    if (screen_ == S_KEYBOARD) keyboard_input(in);
    else if (screen_ == S_SESSION) session_input(in);
    else home_input(in);
    if (screen_ == S_HOME) rows_for_tab();
}

void App::rows_for_tab() {
    rows_.clear();
    if (tab_ == T_AGENT) {
        // No agent: the chat can be started, and the sessions are read from
        // the SD card all the same.
        if (!agent() && agents_known_ && chat_ == "stopped") {
            Row r;
            r.kind = 11;
            r.text = "Start the chat";
            r.sub = "Without the app: about 10 MB of the console's memory, until 5 minutes after its last message";
            rows_.push_back(r);
        }
        for (const auto& p : perms_.elements()) {
            Row r;
            r.kind = 1;
            r.text = "Allow? " + p["title"].str(p["permission"].str());
            r.sub = p["tool"].str() + " \xC2\xB7 A to answer";
            r.id = p["sessionID"].str();
            rows_.push_back(r);
        }
        for (const auto& q : questions_.elements()) {
            Row r;
            r.kind = 2;
            r.text = "Question: " + q["questions"][0]["question"].str();
            r.sub = "A to answer";
            r.id = q["sessionID"].str();
            rows_.push_back(r);
        }
        Row n;
        n.kind = 3;
        n.text = "New session";
        n.sub = agent() ? "Ask the agent something" : "Ask something: it goes when an agent answers";
        rows_.push_back(n);
        // The agent's list when it answers (it knows which sessions are
        // working); else the SD card's.
        bool live = agent() && sessions_err_.empty() && sessions_.is_array();
        const Json& list = live ? sessions_ : disk_list_;
        if (!live && list.size() > 0 && agent() && !sessions_err_.empty()) {
            Row r;
            r.kind = 0;
            r.text = "Read from the SD card";
            r.sub = sessions_err_;
            rows_.push_back(r);
        } else if (list.size() == 0 && (!sessions_err_.empty() || !disk_list_err_.empty())) {
            Row r;
            r.kind = 0;
            r.text = "The sessions didn't load";
            r.sub = !sessions_err_.empty() ? sessions_err_ : disk_list_err_;
            rows_.push_back(r);
        }
        // The paused app said which process it is: the sysmodule closes it,
        // and its chat agent answers in its place.
        if (paused_ && agent() && agent()->pid) {
            Row r;
            r.kind = 10;
            r.text = "Close OpenCodeNX";
            r.sub = close_armed_ && now_ < close_armed_ ? "A again to close it" : "Its sessions stay; the chat agent answers here instead (A twice)";
            rows_.push_back(r);
        }
        for (const auto& s : list.elements()) {
            Row r;
            r.kind = 4;
            r.text = s["title"].str("Untitled");
            r.id = s["id"].str();
            if (s["busy"].boolean(false)) {
                r.on = true;
                std::string act = s["activity"].str();
                r.sub = act.empty() ? "Working\xE2\x80\xA6" : act;
            } else {
                r.sub = std::to_string(s["messages"].integer()) + " messages";
            }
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
            r.sub = st + (r.on ? " \xC2\xB7 X to stop" : "");
            rows_.push_back(r);
        }
    } else if (tab_ == T_CHEATS) {
        for (const auto& c : cheats_.elements()) {
            Row r;
            r.kind = 6;
            r.id = std::to_string(c["id"].integer());
            r.text = c["name"].str();
            r.on = c["enabled"].boolean(false);
            r.sub = r.on ? "On" : "Off";
            rows_.push_back(r);
        }
    } else if (tab_ == T_VALUES) {
        for (const auto& f : frozen_.elements()) {
            Row r;
            r.kind = 7;
            r.id = f["address"].str();
            unsigned long long v = strtoull(f["value"].str().c_str(), nullptr, 16);
            r.text = r.id + " = " + std::to_string(v);
            r.sub = std::to_string(f["width"].integer()) + " bytes, frozen \xC2\xB7 A to let go";
            rows_.push_back(r);
        }
    } else if (tab_ == T_MACROS) {
        Row rec;
        rec.kind = 9;
        rec.text = "Record a macro";
        rec.sub = "The next 10 seconds of your controller";
        rows_.push_back(rec);
        for (const auto& m : macros_) {
            Row r;
            r.kind = 8;
            r.id = m;
            r.text = m;
            r.sub = "A to play it in the game";
            rows_.push_back(r);
        }
    }
    if (sel_ >= (int)rows_.size()) sel_ = std::max(0, (int)rows_.size() - 1);
}

void App::home_input(const Input& in) {
    int tabs_before = tab_;
    if (in.down & K_R) tab_ = (tab_ + 1) % T_COUNT;
    if (in.down & K_L) tab_ = (tab_ + T_COUNT - 1) % T_COUNT;
    if (in.tap && in.ty >= kHeader && in.ty < kHeader + kTabs) tab_ = std::min(T_COUNT - 1, in.tx * T_COUNT / kWidth);
    if (tab_ != tabs_before) {
        sel_ = scroll_ = 0;
        next_poll_ = 0;
        rows_for_tab();
        return;
    }
    // B leaves the overlay; − hides it and keeps the agent's questions
    // coming as a line at the top of the screen.
    if (in.down & K_B) { exit_ = true; return; }
    if (in.down & K_MINUS) { show(false); return; }
    if ((in.down & K_X) && tab_ == T_AGENT && agents_.size() > 1) {
        agent_ix_ = (agent_ix_ + 1) % (int)agents_.size();
        sessions_ = perms_ = questions_ = Json();
        next_poll_ = 0;
        toast("Agent: " + agents_[agent_ix_].name);
    }
    int n = (int)rows_.size();
    if (n == 0) return;
    if (in.down & K_DOWN) sel_ = (sel_ + 1) % n;
    if (in.down & K_UP) sel_ = (sel_ + n - 1) % n;
    int top = kHeader + kTabs, vis = (kHeight - kFooter - top) / kRow;
    if (in.tap && in.ty >= top && in.ty < kHeight - kFooter) {
        int i = scroll_ + (in.ty - top) / kRow;
        if (i < n) { sel_ = i; activate(rows_[i]); return; }
    }
    if (sel_ < scroll_) scroll_ = sel_;
    if (sel_ >= scroll_ + vis) scroll_ = sel_ - vis + 1;
    if (in.down & K_A) activate(rows_[sel_]);
    if ((in.down & K_Y) && tab_ == T_AGENT) open_keyboard("new");
    if ((in.down & K_Y) && tab_ == T_MACROS) activate(rows_[0]);
    if ((in.down & K_X) && tab_ == T_TASKS && rows_[sel_].on) {
        std::string id = rows_[sel_].id;
        request("POST", agent_url("/task/" + id + "/cancel"), "{}", agent()->token, [this](Reply& r) {
            toast(r.ok() ? "Stopped" : r.error);
            next_poll_ = 0;
        });
    }
}

void App::activate(const Row& r) {
    switch (r.kind) {
    case 1: case 2: case 4: {
        sid_ = r.id;
        stitle_ = r.kind == 4 ? r.text : "";
        brief_ = Json();
        agent_brief_at_ = 0;
        disk_next_ = 0;
        sscroll_ = 0;
        qopt_ = 0;
        screen_ = S_SESSION;
        next_poll_ = 0;
        refresh_session();
        break;
    }
    case 3: open_keyboard("new"); break;
    case 11:
        // The sysmodule's chat agent (never unasked: it takes memory games need).
        request("POST", env_.ocnxd + "/v1/agent/start", "{}", env_.ocnxd_token, [this](Reply& r) {
            if (r.ok()) chat_ = r.json["chat"].str("starting");
            toast(r.ok() ? "Starting the chat\xE2\x80\xA6" : r.error);
            next_poll_ = 0;
        });
        break;
    case 6: {
        std::string name = r.text;
        bool on = r.on;
        request("POST", env_.ocnxd + "/v1/cheats/toggle", "{\"id\":" + r.id + "}", env_.ocnxd_token, [this, name, on](Reply& rep) {
            toast(rep.ok() ? name + (on ? ": off" : ": on") : rep.error);
            next_poll_ = 0;
        });
        break;
    }
    case 7: {
        Json b = Json::object();
        b["address"] = r.id;
        request("POST", env_.ocnxd + "/v1/memory/unfreeze", b.dump(), env_.ocnxd_token, [this](Reply& rep) {
            toast(rep.ok() ? "Let go" : rep.error);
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
            toast("A again closes OpenCodeNX");
            rows_for_tab();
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
            toast(r.error.empty() ? "The sysmodule answered " + std::to_string(r.status) : r.error);
            next_poll_ = 0;
            return;
        }
        chat_ = r.json["chat"].str("starting");
        agents_.clear();
        agent_ix_ = 0;
        paused_ = false;
        list_retry_at_ = 0;
        sessions_ = perms_ = questions_ = tasks_ = Json();
        sessions_err_.clear();
        toast(chat_ == "off" ? "Closed OpenCodeNX (the chat agent is off in its settings)" : "Closed OpenCodeNX: the chat agent starts in a moment", 5000);
        next_poll_ = 0;
        rows_for_tab();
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

void App::open_keyboard(const std::string& purpose) {
    kb_purpose_ = purpose;
    kb_text_.clear();
    kb_row_ = 1;
    kb_col_ = 0;
    kb_layer_ = 0;
    kb_shift_ = false;
    screen_ = S_KEYBOARD;
}

void App::send_text(const std::string& text) { send_to(text, kb_purpose_, sid_); }

void App::send_to(const std::string& text, const std::string& purpose, const std::string& sid) {
    if (text.empty()) return;
    const Agent* a = agent();
    if (!a) {
        // It waits for an agent; the chat starts for it when it's stopped.
        pending_text_ = text;
        pending_purpose_ = purpose;
        pending_sid_ = sid;
        bool start = agents_known_ && chat_ == "stopped";
        if (start)
            request("POST", env_.ocnxd + "/v1/agent/start", "{}", env_.ocnxd_token, [this](Reply& r) {
                if (r.ok()) chat_ = r.json["chat"].str("starting");
                else toast(r.error);
                next_poll_ = 0;
            });
        toast(start ? "Starting the chat: the message goes as soon as it answers" : "The message goes as soon as an agent answers");
        log("a message waits for an agent");
        screen_ = purpose == "new" ? S_HOME : S_SESSION;
        return;
    }
    // Typed now (from the keyboard), or typed before an agent answered: that
    // one goes without moving the overlay off what it shows.
    bool direct = screen_ == S_KEYBOARD;
    Json body = Json::object();
    Json parts = Json::array();
    Json p = Json::object();
    p["type"] = "text";
    p["text"] = text;
    parts.push_back(p);
    body["parts"] = parts;
    std::string tok = a->token, b = body.dump();
    if (purpose == "new") {
        request("POST", agent_url("/session"), "{}", tok, [this, tok, b, direct](Reply& r) {
            if (!r.ok()) { toast(r.error); return; }
            std::string id = r.json["id"].str();
            if (direct || screen_ == S_HOME) {
                sid_ = id;
                stitle_ = r.json["title"].str();
                brief_ = Json();
                agent_brief_at_ = 0;
                screen_ = S_SESSION;
            } else {
                toast("Sent: a new session started");
            }
            request("POST", agent_url("/session/" + id + "/prompt_async"), b, tok, [this](Reply& r2) {
                if (!r2.ok()) toast(r2.error);
                next_poll_ = 0;
            });
        });
        if (direct) screen_ = S_HOME;
    } else {
        request("POST", agent_url("/session/" + sid + "/prompt_async"), b, tok, [this, direct](Reply& r) {
            if (!r.ok()) toast(r.error);
            else if (!direct) toast("Sent");
            next_poll_ = 0;
        });
        if (direct) {
            sscroll_ = 0;
            screen_ = S_SESSION;
        }
    }
}

namespace {
// The keyboard's layout: 4 rows of 10 keys, then a row of 5 wide keys.
constexpr int kKbTop = 300, kKey = 40, kGap = 4, kKbLeft = (kWidth - (10 * kKey + 9 * kGap)) / 2;
int kb_cols(int row) { return row == 4 ? 5 : 10; }
void kb_rect(int row, int col, int& x, int& y, int& w) {
    y = kKbTop + row * (kKey + kGap + 4);
    if (row < 4) {
        x = kKbLeft + col * (kKey + kGap);
        w = kKey;
    } else {
        static const int widths[5] = {72, 72, 132, 64, 76};
        x = kKbLeft;
        for (int i = 0; i < col; i++) x += widths[i] + kGap;
        w = widths[col];
    }
}
}  // namespace

void App::keyboard_input(const Input& in) {
    auto press = [&](int row, int col) {
        if (row < 4) {
            std::string k = key_at(kKeys[kb_layer_][row], col);
            kb_text_ += kb_shift_ ? upper(k) : k;
            kb_shift_ = false;
        } else if (col == 0) kb_shift_ = !kb_shift_;
        else if (col == 1) kb_layer_ ^= 1;
        else if (col == 2) kb_text_ += ' ';
        else if (col == 3) {
            while (!kb_text_.empty() && ((unsigned char)kb_text_.back() & 0xC0) == 0x80) kb_text_.pop_back();
            if (!kb_text_.empty()) kb_text_.pop_back();
        } else send_text(kb_text_);
    };
    if (in.tap) {
        for (int r = 0; r < 5; r++)
            for (int c = 0; c < kb_cols(r); c++) {
                int x, y, w;
                kb_rect(r, c, x, y, w);
                if (in.tx >= x && in.tx < x + w && in.ty >= y && in.ty < y + kKey) {
                    kb_row_ = r;
                    kb_col_ = c;
                    press(r, c);
                    return;
                }
            }
    }
    if (in.down & K_B) { screen_ = kb_purpose_ == "new" ? S_HOME : S_SESSION; return; }
    if (in.down & K_PLUS) { send_text(kb_text_); return; }
    if (in.down & K_Y) press(4, 3);
    if (in.down & K_X) press(4, 2);
    if (in.down & K_L) kb_shift_ = !kb_shift_;
    if (in.down & K_R) kb_layer_ ^= 1;
    if (in.down & K_RIGHT) kb_col_ = (kb_col_ + 1) % kb_cols(kb_row_);
    if (in.down & K_LEFT) kb_col_ = (kb_col_ + kb_cols(kb_row_) - 1) % kb_cols(kb_row_);
    if (in.down & (K_UP | K_DOWN)) {
        int x, y, w;
        kb_rect(kb_row_, kb_col_, x, y, w);
        int cx = x + w / 2;
        kb_row_ = (kb_row_ + ((in.down & K_DOWN) ? 1 : 4)) % 5;
        // The key under the same spot.
        int best = 0, bd = 1 << 30;
        for (int c = 0; c < kb_cols(kb_row_); c++) {
            kb_rect(kb_row_, c, x, y, w);
            int d = std::abs(x + w / 2 - cx);
            if (d < bd) { bd = d; best = c; }
        }
        kb_col_ = best;
    }
    if (in.down & K_A) press(kb_row_, kb_col_);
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

void App::session_input(const Input& in) {
    const Json* perm = nullptr;
    const Json* question = nullptr;
    for (const auto& p : perms_.elements())
        if (p["sessionID"].str() == sid_) { perm = &p; break; }
    if (!perm)
        for (const auto& q : questions_.elements())
            if (q["sessionID"].str() == sid_) { question = &q; break; }
    if (in.down & K_B) { screen_ = S_HOME; next_poll_ = 0; return; }
    int step = 48;
    if (in.down & K_UP && !question) sscroll_ += step;
    if (in.down & K_DOWN && !question) sscroll_ = std::max(0, sscroll_ - step);
    if (in.rstick_y > 8000) sscroll_ += in.rstick_y / 4000;
    if (in.rstick_y < -8000) sscroll_ = std::max(0, sscroll_ + in.rstick_y / 4000);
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
        std::string id = (*question)["id"].str();
        if ((in.down & K_A) && n > 0) {
            Json answers = Json::array();
            // One answer per question: the picked option for the first, the
            // first option for any others.
            const Json& qs = (*question)["questions"];
            for (size_t i = 0; i < qs.size(); i++) {
                Json one = Json::array();
                const Json& o = qs[i]["options"];
                if (o.size() > 0) one.push_back(o[i == 0 ? (size_t)qopt_ : 0]["label"].str());
                answers.push_back(one);
            }
            Json b = Json::object();
            b["answers"] = answers;
            request("POST", agent_url("/question/" + id + "/reply"), b.dump(), agent()->token, [this](Reply& r) {
                if (!r.ok()) toast(r.error);
                next_poll_ = 0;
            });
            questions_ = Json();
            qopt_ = 0;
        } else if (in.down & K_Y) {
            request("POST", agent_url("/question/" + id + "/reject"), "{}", agent()->token, [this](Reply&) { next_poll_ = 0; });
            questions_ = Json();
        }
        return;
    }
    if (in.down & K_A) open_keyboard("ask");
    if ((in.down & K_X) && sbusy_ && agent())
        request("POST", agent_url("/session/" + sid_ + "/abort"), "{}", agent()->token, [this](Reply& r) {
            toast(r.ok() ? "Stopped" : r.error);
            next_poll_ = 0;
        });
}

std::string App::describe() {
    std::string out;
    static const char* tabs[T_COUNT] = {"agent", "tasks", "cheats", "values", "macros"};
    if (!shown_) return "hidden" + (banner().empty() ? std::string() : ": " + banner());
    if (screen_ == S_HOME) {
        out = std::string("home ") + tabs[tab_] + "\n";
        for (size_t i = 0; i < rows_.size(); i++)
            out += std::string((int)i == sel_ ? "> " : "  ") + rows_[i].text + " | " + rows_[i].sub + "\n";
    } else if (screen_ == S_SESSION) {
        out = "session " + stitle_ + (sbusy_ ? " (working)" : "") + "\n";
        for (const auto& m : brief_.elements()) {
            out += m["role"].str() + ": " + m["text"].str();
            for (const auto& t : m["tools"].elements()) out += " [" + t["title"].str() + " " + t["status"].str() + "]";
            out += "\n";
        }
        for (const auto& p : perms_.elements())
            if (p["sessionID"].str() == sid_) out += "ASK " + p["permission"].str() + ": " + p["title"].str() + "\n";
    } else {
        out = "keyboard " + kb_purpose_ + ": " + kb_text_ + "\n";
    }
    if (!toast_.empty() && now_ < toast_until_) out += "toast: " + toast_ + "\n";
    return out;
}

// ── Drawing ──

void App::draw_footer(Canvas& c, const std::string& hints) {
    c.fill(0, kHeight - kFooter, kWidth, 1, C_LINE);
    font_.draw(c, kPad, kHeight - kFooter + 10, font_.fit(hints, 14, kWidth - 2 * kPad), 14, C_DIM);
}

void App::draw(Canvas& c) {
    c.clear(0);
    if (!shown_) { draw_banner(c); return; }
    c.fill(0, 0, kWidth, kHeight, C_BG);
    c.fill(kWidth - 1, 0, 1, kHeight, C_LINE);
    // The header: the app, and what runs.
    font_.draw(c, kPad, 12, "OpenCodeNX", 22, C_TEXT);
    const Json& st = status_;
    std::string game = "HOME menu";
    if (st["app"].is_object())
        game = st["app"]["name"].str(st["app"]["program_id"].str()) +
               (st["app"]["version"].str().empty() ? "" : " v" + st["app"]["version"].str());
    else if (!st.is_object()) game = sys_off_.empty() ? "the sysmodule isn't answering" : "the sysmodule ended";
    font_.draw(c, kPad, 40, font_.fit(game, 14, kWidth - 2 * kPad), 14, C_DIM);
    if (screen_ == S_HOME) draw_home(c);
    else if (screen_ == S_SESSION) draw_session(c);
    else draw_keyboard(c);
    if (!toast_.empty() && now_ < toast_until_) {
        auto lines = font_.wrap(toast_, 15, kWidth - 4 * kPad);
        int h = (int)lines.size() * font_.line(15) + 16, y = kHeight - kFooter - h - 12;
        c.fill(kPad, y, kWidth - 2 * kPad, h, 0xFF2A2A2A);
        for (size_t i = 0; i < lines.size(); i++) font_.draw(c, 2 * kPad, y + 8 + (int)i * font_.line(15), lines[i], 15, C_TEXT);
    }
}

void App::draw_list(Canvas& c, int top, int bottom) {
    int vis = (bottom - top) / kRow;
    for (int i = 0; i < vis && scroll_ + i < (int)rows_.size(); i++) {
        const Row& r = rows_[scroll_ + i];
        int y = top + i * kRow;
        if (scroll_ + i == sel_) {
            c.fill(0, y, kWidth - 1, kRow, C_SEL);
            c.fill(0, y, 3, kRow, C_ACCENT);
        }
        uint32_t tc = r.kind == 1 || r.kind == 2 ? C_ACCENT : C_TEXT;
        int x = kPad;
        if (r.kind == 6) {   // a switch
            c.frame(x, y + 16, 20, 20, r.on ? C_GOOD : C_DIM, 2);
            if (r.on) c.fill(x + 5, y + 21, 10, 10, C_GOOD);
            x += 32;
        }
        if ((r.kind == 4 || r.kind == 5) && r.on) {   // working
            c.fill(kWidth - kPad - 8, y + 22, 8, 8, C_ACCENT);
        }
        font_.draw(c, x, y + 7, font_.fit(r.text, 17, kWidth - x - kPad - 14), 17, tc);
        font_.draw(c, x, y + 30, font_.fit(r.sub, 13, kWidth - x - kPad - 14), 13, C_DIM);
        c.fill(kPad, y + kRow - 1, kWidth - 2 * kPad, 1, 0xFF1A1A1A);
    }
    if ((int)rows_.size() > vis) {   // where the list is
        int h = bottom - top, bh = std::max(24, h * vis / (int)rows_.size());
        int by = top + (h - bh) * scroll_ / std::max(1, (int)rows_.size() - vis);
        c.fill(kWidth - 4, by, 2, bh, C_LINE);
    }
}

void App::draw_home(Canvas& c) {
    static const char* names[T_COUNT] = {"Agent", "Tasks", "Cheats", "Values", "Macros"};
    int tw = kWidth / T_COUNT;
    for (int i = 0; i < T_COUNT; i++) {
        int w = font_.width(names[i], 15);
        font_.draw(c, i * tw + (tw - w) / 2, kHeader + 10, names[i], 15, i == tab_ ? C_TEXT : C_DIM);
        if (i == tab_) c.fill(i * tw + 12, kHeader + kTabs - 3, tw - 24, 3, C_ACCENT);
    }
    c.fill(0, kHeader + kTabs - 1, kWidth, 1, C_LINE);
    int top = kHeader + kTabs, bottom = kHeight - kFooter;
    auto note = [&](const std::string& t) {
        auto lines = font_.wrap(t, 15, kWidth - 2 * kPad);
        for (size_t i = 0; i < lines.size(); i++) font_.draw(c, kPad, top + 16 + (int)i * font_.line(15), lines[i], 15, C_DIM);
    };
    std::string hints;
    if (tab_ == T_AGENT) {
        std::string head;
        if (!status_.is_object() && !sys_off_.empty())
            head = "The OpenCodeNX sysmodule ended: " + sys_off_ + ". Open the OpenCodeNX app to start it again.";
        else if (!agents_known_) head = "Looking for the agent\xE2\x80\xA6";
        else if (!agent() && chat_ == "starting") head = "Starting the chat\xE2\x80\xA6 It shows up here in a few seconds.";
        else if (!agent())
            head = "No agent answers: the sessions are read from the SD card. Open the OpenCodeNX app, or start the chat, to talk." +
                   (chat_.empty() || chat_ == "off" || chat_ == "running" || chat_ == "stopped" ? std::string() : "\nThe chat without the app: " + chat_) +
                   (agent_err_.empty() ? std::string() : "\n" + agent_err_);
        else
            head = "Agent: " + agent()->name + (agents_.size() > 1 ? "  (X: next)" : "");
        if (rows_.empty()) {
            note(head);
        } else {
            int y = top + 6;
            for (const auto& line : font_.wrap(head, 13, kWidth - 2 * kPad)) {
                if (y > top + 6 + 3 * 17) break;
                font_.draw(c, kPad, y, line, 13, C_DIM);
                y += 17;
            }
            draw_list(c, y + 3, bottom);
        }
        hints = "A Open   Y New   L/R Tabs   \xE2\x88\x92 Hide   B Close";
    } else {
        std::string empty;
        if (tab_ == T_TASKS) empty = !agent() ? "Tasks are the agent's: none is connected." : "No tasks.";
        if (tab_ == T_CHEATS) empty = !cheats_err_.empty() ? cheats_err_ : "No cheats for this game. The agent can add some.";
        if (tab_ == T_VALUES) empty = !frozen_err_.empty() ? frozen_err_ : "Nothing is frozen. The agent freezes values it finds in the game's memory.";
        if (rows_.empty()) note(empty);
        draw_list(c, top, bottom);
        hints = tab_ == T_TASKS ? "X Stop   L/R Tabs   B Close" : tab_ == T_CHEATS ? "A On/off   L/R Tabs   B Close"
              : tab_ == T_VALUES ? "A Let go   L/R Tabs   B Close" : "A Play   Y Record   L/R Tabs   B Close";
    }
    draw_footer(c, hints);
}

void App::draw_session(Canvas& c) {
    int top = kHeader, bottom = kHeight - kFooter;
    c.fill(0, top, kWidth, 1, C_LINE);
    std::string title = stitle_.empty() ? "Session" : stitle_;
    font_.draw(c, kPad, top + 10, font_.fit(title, 17, kWidth - 2 * kPad - 80), 17, C_TEXT);
    if (sbusy_) font_.draw(c, kWidth - kPad - font_.width("Working", 13), top + 13, "Working", 13, C_ACCENT);
    top += 40;
    c.fill(0, top - 1, kWidth, 1, C_LINE);
    // A prompt or question for this session, as a card at the bottom.
    const Json* perm = nullptr;
    const Json* question = nullptr;
    for (const auto& p : perms_.elements())
        if (p["sessionID"].str() == sid_) { perm = &p; break; }
    if (!perm)
        for (const auto& q : questions_.elements())
            if (q["sessionID"].str() == sid_) { question = &q; break; }
    std::vector<std::pair<std::string, uint32_t>> card;
    if (perm) {
        card.push_back({"Allow " + (*perm)["permission"].str() + "?", C_ACCENT});
        for (auto& l : font_.wrap((*perm)["title"].str(), 15, kWidth - 4 * kPad)) card.push_back({l, C_TEXT});
    } else if (question) {
        const Json& q = (*question)["questions"][0];
        for (auto& l : font_.wrap(q["question"].str(), 15, kWidth - 4 * kPad)) card.push_back({l, C_ACCENT});
        int i = 0;
        for (const auto& o : q["options"].elements()) {
            bool on = i++ == qopt_;
            card.push_back({(on ? "> " : "   ") + o["label"].str(), on ? C_TEXT : C_DIM});
        }
    }
    if (card.size() > 9) card.resize(9);
    int ch = card.empty() ? 0 : (int)card.size() * font_.line(15) + 20;
    if (ch) {
        c.fill(kPad / 2, bottom - ch - 6, kWidth - kPad, ch, C_CARD);
        c.frame(kPad / 2, bottom - ch - 6, kWidth - kPad, ch, perm ? C_ACCENT : C_LINE);
        for (size_t i = 0; i < card.size(); i++)
            font_.draw(c, kPad + 4, bottom - ch + 4 + (int)i * font_.line(15), card[i].first, 15, card[i].second);
        bottom -= ch + 12;
    }
    // The messages, newest at the bottom.
    struct L { std::string t; int px; uint32_t col; };
    std::vector<L> lines;
    for (const auto& m : brief_.elements()) {
        bool user = m["role"].str() == "user";
        lines.push_back({user ? "You" : "Agent", 12, user ? C_ACCENT : C_DIM});
        for (const auto& t : m["tools"].elements()) {
            std::string st = t["status"].str();
            std::string mark = st == "completed" ? "\xE2\x9C\x93 " : st == "error" ? "\xC3\x97 " : "\xE2\x80\xA6 ";
            lines.push_back({font_.fit(mark + t["title"].str(), 13, kWidth - 2 * kPad), 13, st == "error" ? C_BAD : C_DIM});
        }
        for (auto& l : font_.wrap(m["text"].str(), 15, kWidth - 2 * kPad)) lines.push_back({l, 15, C_TEXT});
        if (m["error"].is_string()) for (auto& l : font_.wrap(m["error"].str(), 13, kWidth - 2 * kPad)) lines.push_back({l, 13, C_BAD});
        lines.push_back({"", 6, 0});
    }
    if (!pending_text_.empty() && (pending_purpose_ == "new" ? false : pending_sid_ == sid_)) {
        lines.push_back({"You (waiting for an agent)", 12, C_ACCENT});
        for (auto& l : font_.wrap(pending_text_, 15, kWidth - 2 * kPad)) lines.push_back({l, 15, C_DIM});
        lines.push_back({"", 6, 0});
    }
    if (brief_.is_null()) lines.push_back({"Loading\xE2\x80\xA6", 15, C_DIM});
    else if (lines.empty()) lines.push_back({"Nothing yet. A asks the agent something.", 15, C_DIM});
    if (!agent() && !brief_.is_null())
        for (auto& l : font_.wrap("Read from the SD card. What you send goes as soon as an agent answers.", 12, kWidth - 2 * kPad))
            lines.push_back({l, 12, C_DIM});
    int total = 0;
    for (auto& l : lines) total += font_.line(l.px);
    int room = bottom - top - 8;
    sscroll_ = std::min(sscroll_, std::max(0, total - room));
    int y = bottom - 4 - total + sscroll_;
    for (auto& l : lines) {
        int lh = font_.line(l.px);
        if (y >= top && y + lh <= bottom + 2 && !l.t.empty()) font_.draw(c, kPad, y, l.t, l.px, l.col);
        y += lh;
    }
    draw_footer(c, perm ? "A Once   X Always   Y Reject   B Back"
                     : question ? "A Answer   Y Dismiss   B Back"
                     : sbusy_ ? "A Ask   X Stop   B Back" : "A Ask   B Back   Up/Down Scroll");
}

void App::draw_keyboard(Canvas& c) {
    int top = kHeader;
    c.fill(0, top, kWidth, 1, C_LINE);
    font_.draw(c, kPad, top + 10, kb_purpose_ == "new" ? "New session" : "Ask", 17, C_TEXT);
    // The text so far, its last lines.
    int bx = kPad, by = top + 40, bw = kWidth - 2 * kPad, bh = kKbTop - by - 16;
    c.fill(bx, by, bw, bh, C_CARD);
    c.frame(bx, by, bw, bh, C_LINE);
    auto lines = font_.wrap(kb_text_ + "|", 16, bw - 16);
    int maxl = (bh - 12) / font_.line(16);
    size_t from = lines.size() > (size_t)maxl ? lines.size() - maxl : 0;
    for (size_t i = from; i < lines.size(); i++)
        font_.draw(c, bx + 8, by + 6 + (int)(i - from) * font_.line(16), lines[i], 16, C_TEXT);
    for (int r = 0; r < 5; r++)
        for (int col = 0; col < kb_cols(r); col++) {
            int x, y, w;
            kb_rect(r, col, x, y, w);
            bool sel = r == kb_row_ && col == kb_col_;
            bool lit = r == 4 && ((col == 0 && kb_shift_) || (col == 1 && kb_layer_));
            c.fill(x, y, w, kKey, sel ? 0xFF3A3A3A : C_KEY);
            if (sel) c.frame(x, y, w, kKey, C_ACCENT, 2);
            std::string label = r < 4 ? key_at(kKeys[kb_layer_][r], col) : kSpecial[col];
            if (r < 4 && kb_shift_) label = upper(label);
            if (r == 4 && col == 1 && kb_layer_) label = "abc";
            int px = r < 4 ? 18 : 14;
            int lw = font_.width(label, px);
            font_.draw(c, x + (w - lw) / 2, y + (kKey - font_.line(px)) / 2, label, px, lit ? C_ACCENT : col == 4 && r == 4 ? C_ACCENT : C_TEXT);
        }
    draw_footer(c, "A Type   Y Delete   X Space   + Send   L Shift   R Symbols   B Back");
}

void App::draw_banner(Canvas& c) {
    std::string b = banner();
    if (b.empty()) return;
    int h = 62;
    c.fill(0, 0, kWidth, h, C_BG);
    c.fill(0, h - 2, kWidth, 2, C_ACCENT);
    font_.draw(c, kPad, 8, font_.fit(b, 16, kWidth - 2 * kPad), 16, C_TEXT);
    font_.draw(c, kPad, 34, font_.fit("Press " + pretty_combo(env_.combo) + " to answer", 13, kWidth - 2 * kPad), 13, C_DIM);
}

}  // namespace ovl
