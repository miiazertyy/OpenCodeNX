// ovl_app.cpp: the overlay's screens: the agent (sessions, prompts,
// questions), its tasks, the game's cheats and frozen values, and macros.
#include "ovl.hpp"
#include "ovl_disk.hpp"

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

// OpenCode's dark theme.
constexpr uint32_t C_BG = 0xEB0A0A0A, C_LINE = 0xFF2A2A2A, C_TEXT = 0xFFEDEDED, C_DIM = 0xFF8F8F8F,
                   C_ACCENT = 0xFFFAB283, C_SEL = 0xFF1C1C1C, C_BAD = 0xFFE06C75, C_GOOD = 0xFF7FD88F,
                   C_CARD = 0xFF161616, C_KEY = 0xFF202020,
                   // The chat: your messages' cards, the tools' rows, code.
                   // The layer keeps 4 bits a channel: these stay 0x11 apart.
                   C_USER = 0xFF222222, C_TOOL = 0xFF111111, C_CODE = 0xFF111111, C_CODE_TEXT = 0xFFD4D4D4,
                   C_THINK = 0xFF9C9C9C, C_THINK_BAR = 0xFF3A3A3A;

constexpr int kHeader = 64, kTabs = 40, kFooter = 40, kRow = 52, kPad = 16;
constexpr int kSessionHead = 50;   // a session's title and model, above its messages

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
        if (agent() && !pending_text_.empty() && !pending_failed_at_) {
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
            // It answers: new sessions' model, every 30 s (asked only of an
            // agent that answers, as each request left waiting costs it).
            if (r.ok() && now_ >= new_model_at_) {
                new_model_at_ = now_ + 30000;
                refresh_model("");
            }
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
    retry_pending();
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
        ip_ = env_.local_ip();
        ip_at_ = now_ms ? now_ms : 1;
    }
    if (!shown_ || through_) return;
    // The WebUI's address as a QR code: any tap or A, B or ZR closes it.
    if (qr_open_) {
        if (in.tap || (in.down & (K_A | K_B | K_ZR))) qr_open_ = false;
        return;
    }
    if ((in.tap && chip_x_ > 0 && in.ty < kHeader && in.tx >= chip_x_ - 8) || (screen_ == S_HOME && (in.down & K_ZR))) {
        if (!webui_url().empty()) qr_open_ = true;
        else toast("The console isn't on a network: no WebUI address yet");
        return;
    }
    if (screen_ == S_KEYBOARD) keyboard_input(in);
    else if (screen_ == S_SESSION) session_input(in);
    else if (screen_ == S_MODELS) models_input(in);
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
        if (agent() && !paused_ && !agent_down_) {   // the agent answers: it can change the model
            Row r;
            r.kind = 12;
            r.text = new_model_.empty() ? "Model" : "Model: " + new_model_;
            r.sub = "For new sessions \xC2\xB7 A to change";
            rows_.push_back(r);
        }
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
    case 1: case 2: case 4:
        open_session(r.id, r.kind == 4 ? r.text : "");
        break;
    case 3: open_keyboard("new"); break;
    case 12: open_models(""); break;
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
        agent_down_ = false;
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
    // A message that didn't go yet for the same session: this one goes with it.
    if (!pending_text_.empty() && pending_purpose_ == purpose && (purpose == "new" || pending_sid_ == sid)) {
        pending_text_ += "\n\n" + text;
        toast("Kept with the message that didn't go yet: they go together");
        screen_ = purpose == "new" ? S_HOME : S_SESSION;
        return;
    }
    const Agent* a = agent();
    if (!a) {
        // It waits for an agent; the chat starts for it when it's stopped.
        pending_text_ = text;
        pending_purpose_ = purpose;
        pending_sid_ = sid;
        pending_err_.clear();
        pending_failed_at_ = 0;
        pending_tries_ = 0;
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
    // Didn't reach the agent (no answer, the connection broke): it's kept,
    // shown in the chat, and goes again once the agent answers.
    auto keep = [this](const std::string& t, const std::string& p, const std::string& id, const std::string& why) {
        pending_text_ = t;
        pending_purpose_ = p;
        pending_sid_ = id;
        pending_err_ = why;
        pending_failed_at_ = now_ ? now_ : 1;
        if (pending_tries_ == 0)
            pending_after_ = id == sid_ && brief_.size() ? brief_[brief_.size() - 1]["id"].str() : "";
        pending_tries_++;
        pending_retry_at_ = now_ + 2000 * (uint64_t)pending_tries_;
        bool again = pending_tries_ < kTries;
        toast(again ? "Not sent: " + why + ". It's kept and goes again when the agent answers"
                    : "Not sent: " + why + ". Y in the chat sends it again", 5000);
        log("a message didn't reach the agent (" + why + ", " + std::to_string(pending_tries_) +
            (pending_tries_ == 1 ? " time" : " times") + "): " + (again ? "it goes again when the agent answers" : "it waits for Y"));
        next_poll_ = 0;
    };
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
        request("POST", agent_url("/session"), "{}", tok, [this, tok, b, direct, text, keep](Reply& r) {
            if (!r.ok()) {
                if (r.status == 0) keep(text, "new", "", r.error);
                else toast(r.error);
                return;
            }
            std::string id = r.json["id"].str();
            if (direct || screen_ == S_HOME) open_session(id, r.json["title"].str());
            else toast("Sent: a new session started");
            request("POST", agent_url("/session/" + id + "/prompt_async"), b, tok, [this, text, id, keep](Reply& r2) {
                if (r2.ok()) pending_tries_ = 0;
                else if (r2.status == 0) keep(text, "ask", id, r2.error);
                else toast(r2.error);
                next_poll_ = 0;
            });
        });
        if (direct) screen_ = S_HOME;
    } else {
        request("POST", agent_url("/session/" + sid + "/prompt_async"), b, tok, [this, direct, text, sid, keep](Reply& r) {
            if (r.ok()) {
                pending_tries_ = 0;
                if (!direct) toast("Sent");
            } else if (r.status == 0) {
                keep(text, "ask", sid, r.error);
            } else {
                toast(r.error);
            }
            next_poll_ = 0;
        });
        if (direct) {
            starget_ = spos_ = 0;
            svel_ = 0;
            screen_ = S_SESSION;
        }
    }
}

// An answer from the agent, or a request to it that didn't get one.
void App::note_agent(const Reply& r) {
    if (r.status != 0) {
        if (agent_down_) log("the agent answers again");
        agent_down_ = false;
        return;
    }
    // The overlay's own trouble (its sockets) says nothing of the agent.
    if (r.error.empty() || r.error.compare(0, 12, "no socket fr") == 0 || r.error.compare(0, 11, "bad address") == 0) return;
    agent_down_ = true;
}

// Whether the session's last message from you is the one kept: the agent
// took it after all, and only its answer was lost.
bool App::pending_arrived(const std::string& want) const {
    const auto& ms = brief_.elements();
    for (size_t i = ms.size(); i-- > 0;) {
        const Json& m = ms[i];
        if (!pending_after_.empty() && m["id"].string_ref() == pending_after_) return false;
        if (m["role"].string_ref() != "user") continue;
        const std::string& t = m["text"].string_ref();
        if (t == want) return true;
        // The agent sends the end of a long one, after "…".
        static const std::string dots = "\xE2\x80\xA6";
        if (t.compare(0, dots.size(), dots) == 0) {
            size_t n = t.size() - dots.size();
            return n > 0 && want.size() >= n && want.compare(want.size() - n, n, t, dots.size(), n) == 0;
        }
        return false;
    }
    return false;
}

// A message kept because it didn't reach the agent goes again once the
// agent answers: in its own session, after the agent's newer copy of it
// shows the message isn't there already.
void App::retry_pending() {
    if (pending_text_.empty() || !pending_failed_at_ || pending_tries_ >= kTries || agent_down_ || paused_ || !agent() ||
        now_ < pending_retry_at_)
        return;
    bool here = screen_ == S_SESSION && pending_purpose_ != "new" && pending_sid_ == sid_;
    if (here && agent_brief_at_ <= pending_failed_at_) return;
    std::string t, p, sid;
    t.swap(pending_text_);
    p.swap(pending_purpose_);
    sid.swap(pending_sid_);
    pending_err_.clear();
    pending_failed_at_ = 0;
    if (here && pending_arrived(t)) {
        pending_tries_ = 0;
        log("the message that seemed lost had reached the agent");
        return;
    }
    log("the agent answers again: the kept message goes");
    Screen was = screen_;
    send_to(t, p, sid);
    screen_ = was;
}

void App::open_session(const std::string& id, const std::string& title) {
    sid_ = id;
    stitle_ = title;
    brief_ = Json();
    agent_brief_at_ = 0;
    disk_next_ = 0;
    qopt_ = 0;
    slines_.clear();
    slayout_key_ = 0;
    stotal_ = 0;
    starget_ = spos_ = svel_ = 0;
    sdrag_ = snewer_ = false;
    smodel_.clear();
    screen_ = S_SESSION;
    next_poll_ = 0;
    refresh_session();
    refresh_model(id);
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
    scroll_session(in, question != nullptr);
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
    if (in.down & K_PLUS) {
        if (agent()) open_models(sid_);
        else toast("The models come from the agent, and none answers now");
        return;
    }
    // A message kept for an OpenCodeNX that doesn't answer (paused behind
    // the HOME menu): closed, the chat agent takes over and sends it.
    if ((in.down & K_Y) && stuck_app()) {
        if (close_armed_ && now_ < close_armed_) close_paused();
        else {
            close_armed_ = now_ + 4000;
            toast("Y again closes OpenCodeNX");
        }
    } else if ((in.down & K_Y) && waits_for_y()) {
        std::string t, p, sid;
        t.swap(pending_text_);
        p.swap(pending_purpose_);
        sid.swap(pending_sid_);
        pending_err_.clear();
        pending_failed_at_ = 0;
        pending_tries_ = 0;
        log("Y: the kept message goes again");
        send_to(t, p, sid);
        screen_ = S_SESSION;
    }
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
        out = "session " + stitle_ + (sbusy_ ? " (working)" : "") + (smodel_.empty() ? "" : " [" + smodel_ + "]") + "\n";
        for (const auto& m : brief_.elements()) {
            if (m["thinking"].is_string())
                out += std::string(m["thinking_live"].boolean(false) ? "THINKING: " : "THOUGHT: ") + m["thinking"].str() + "\n";
            out += m["role"].str() + ": " + m["text"].str();
            for (const auto& t : m["tools"].elements()) out += " [" + t["title"].str() + " " + t["status"].str() + "]";
            out += "\n";
        }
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
            out += std::string((int)i == msel_ ? "> " : "  ") + (r.kind == 20 ? "# " : r.kind == 22 ? "> " : "") + r.text +
                   (r.sub.empty() ? "" : " | " + r.sub) + (r.on ? " [in use]" : "") + "\n";
        }
    } else {
        out = "keyboard " + kb_purpose_ + ": " + kb_text_ + "\n";
    }
    if (!pending_text_.empty()) out += "KEPT " + pending_text_ + (pending_err_.empty() ? "" : " (" + pending_err_ + ")") + "\n";
    if (!toast_.empty() && now_ < toast_until_) out += "toast: " + toast_ + "\n";
    if (through_) out += "THROUGH the agent plays the game\n";
    if (!webui_url().empty()) out += "WEBUI " + webui_url() + (qr_open_ ? " (QR)" : "") + "\n";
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
    if (through_) {
        // The agent plays: its presses go to the game behind the panel.
        c.fill(0, 0, kWidth - 1, 3, C_ACCENT);
        game = "The agent is playing \xC2\xB7 " + game;
    }
    font_.draw(c, kPad, 40, font_.fit(game, 14, kWidth - 2 * kPad), 14, through_ ? C_ACCENT : C_DIM);
    draw_webui_chip(c);
    toast_above_ = kHeight - kFooter;
    if (screen_ == S_HOME) draw_home(c);
    else if (screen_ == S_SESSION) draw_session(c);
    else if (screen_ == S_MODELS) draw_models(c);
    else draw_keyboard(c);
    if (qr_open_) draw_qr(c);
    if (!toast_.empty() && now_ < toast_until_) {
        auto lines = font_.wrap(toast_, 14, kWidth - 4 * kPad);
        int h = (int)lines.size() * font_.line(14) + 18, y = toast_above_ - h - 10;
        c.fill(kPad, y, kWidth - 2 * kPad, h, 0xFF222222);
        c.frame(kPad, y, kWidth - 2 * kPad, h, 0xFF333333);
        c.fill(kPad, y, 3, h, C_ACCENT);
        for (size_t i = 0; i < lines.size(); i++) font_.draw(c, kPad + 14, y + 9 + (int)i * font_.line(14), lines[i], 14, C_TEXT);
    }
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

void App::draw_webui_chip(Canvas& c) {
    std::string url = webui_url();
    chip_x_ = 0;
    if (url.empty()) return;
    std::string t = url.substr(url.find("//") + 2);
    int w = font_.width(t, 13) + 36, h = 26, x = kWidth - kPad - w, y = 14;
    if (x < kPad + font_.width("OpenCodeNX", 22) + 12) return;   // no room
    chip_x_ = x;
    c.frame(x, y, w, h, qr_open_ ? C_ACCENT : 0xFF3A3A3A);
    font_.draw(c, x + 9, y + 5, t, 13, qr_open_ ? C_ACCENT : C_TEXT);
    // An arrow out of a box: it opens.
    int bx = x + w - 21, by = y + 8;
    c.frame(bx, by, 10, 10, C_DIM);
    c.fill(bx + 5, by - 2, 8, 6, C_BG);
    for (int i = 0; i < 6; i++) c.fill(bx + 5 + i, by + 4 - i, 2, 2, C_ACCENT);
    c.fill(bx + 8, by - 2, 5, 2, C_ACCENT);
    c.fill(bx + 11, by - 2, 2, 5, C_ACCENT);
}

void App::draw_qr(Canvas& c) {
    std::string url = webui_url();
    if (url.empty()) { qr_open_ = false; return; }
    if (url != qr_text_) {
        qr_text_ = url;
        qr_mods_ = qr_modules(url, qr_n_);
    }
    c.fill(0, kHeader, kWidth - 1, kHeight - kHeader, 0xFF0A0A0A);
    int top = kHeader + 24;
    font_.draw(c, kPad, top, "Open the WebUI", 20, C_TEXT);
    font_.draw(c, kPad, top + 30, "On a phone or a PC on the same network", 13, C_DIM);
    int y = top + 64;
    if (qr_n_ > 0) {
        int mp = std::max(2, std::min(8, (kWidth - 2 * kPad - 40) / (qr_n_ + 8)));
        int side = (qr_n_ + 8) * mp, x = (kWidth - side) / 2;
        c.fill(x, y, side, side, 0xFFFFFFFF);
        for (int yy = 0; yy < qr_n_; yy++)
            for (int xx = 0; xx < qr_n_; xx++)
                if (qr_mods_[(size_t)yy * qr_n_ + xx]) c.fill(x + (xx + 4) * mp, y + (yy + 4) * mp, mp, mp, 0xFF000000);
        y += side + 18;
    }
    for (const auto& line : font_.wrap(url, 16, kWidth - 2 * kPad)) {
        font_.draw(c, (kWidth - font_.width(line, 16)) / 2, y, line, 16, C_ACCENT);
        y += font_.line(16);
    }
    draw_footer(c, "B Close");
}

void App::draw_rows(Canvas& c, int top, int bottom, const std::vector<Row>& rows, int sel, int scroll) {
    int vis = (bottom - top) / kRow;
    for (int i = 0; i < vis && scroll + i < (int)rows.size(); i++) {
        const Row& r = rows[scroll + i];
        int y = top + i * kRow;
        if (r.kind == 20) {   // a header: a group's name, low in its row
            font_.draw(c, kPad, y + kRow - 24, font_.fit(r.text, 13, kWidth - 2 * kPad), 13, C_ACCENT);
            c.fill(kPad, y + kRow - 3, kWidth - 2 * kPad, 1, C_LINE);
            continue;
        }
        if (scroll + i == sel) {
            c.fill(0, y, kWidth - 1, kRow, C_SEL);
            c.fill(0, y, 3, kRow, C_ACCENT);
        }
        uint32_t tc = r.kind == 1 || r.kind == 2 ? C_ACCENT : r.kind == 23 ? C_DIM : C_TEXT;
        int x = kPad, right = kWidth - kPad - 14;
        if (r.kind == 6) {   // a switch
            c.frame(x, y + 16, 20, 20, r.on ? C_GOOD : C_DIM, 2);
            if (r.on) c.fill(x + 5, y + 21, 10, 10, C_GOOD);
            x += 32;
        }
        if ((r.kind == 4 || r.kind == 5) && r.on) {   // working
            c.fill(kWidth - kPad - 8, y + 22, 8, 8, C_ACCENT);
        }
        if (r.kind == 21 && r.on) {   // the model in use
            const char* t = "In use";
            int w = font_.width(t, 12) + 14;
            c.frame(kWidth - kPad - w, y + 15, w, 22, C_ACCENT);
            font_.draw(c, kWidth - kPad - w + 7, y + 18, t, 12, C_ACCENT);
            right = kWidth - kPad - w - 8;
            tc = C_ACCENT;
        }
        if (r.kind == 22) {   // a provider whose models open on their own
            int ax = kWidth - kPad - 6, ay = y + kRow / 2;
            for (int k = 0; k < 5; k++) c.fill(ax - 4 + k, ay - 4 + k, 2, 1, C_DIM), c.fill(ax - 4 + k, ay + 4 - k, 2, 1, C_DIM);
            if (r.on) c.fill(x, y + 24, 6, 6, C_ACCENT), x += 14;
            right = kWidth - kPad - 18;
        }
        font_.draw(c, x, y + 7, font_.fit(r.text, 17, right - x), 17, tc);
        font_.draw(c, x, y + 30, font_.fit(r.sub, 13, right - x), 13, C_DIM);
        c.fill(kPad, y + kRow - 1, kWidth - 2 * kPad, 1, 0xFF1A1A1A);
    }
    if ((int)rows.size() > vis) {   // where the list is
        int h = bottom - top, bh = std::max(24, h * vis / (int)rows.size());
        int by = top + (h - bh) * scroll / std::max(1, (int)rows.size() - vis);
        c.fill(kWidth - 4, by, 2, bh, C_LINE);
    }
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
    if (!a) { toast("The models come from the agent, and none answers now"); return; }
    if (provider.empty()) {
        if (screen_ != S_MODELS) mback_ = screen_;
        msid_ = sid;
        mtitle_ = "Model";
    } else {   // kept, to go back to without asking again
        mrows_main_ = mrows_;
        msel_main_ = msel_;
        mscroll_main_ = mscroll_;
    }
    mprovider_ = provider;
    mrows_.clear();
    msel_ = mscroll_ = 0;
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
                        ? "This agent's OpenCodeNX is older: update it to pick the model here"
                        : r.error.empty() ? "The agent answered " + std::to_string(r.status) : r.error;
            log("the models didn't load: " + merr_);
            return;
        }
        std::string cur = r.json["current"].str();
        int pick = -1;
        for (const auto& g : r.json["groups"].elements()) {
            if (!provider.empty()) {
                mtitle_ = g["title"].str("Models");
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
                    if (m["free"].boolean(false)) x.sub += x.sub.empty() ? "Free" : " \xC2\xB7 Free";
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
                x.sub = std::to_string(n) + (n == 1 ? " model" : " models") + (x.on ? " \xC2\xB7 the one in use is here" : "");
                mrows_.push_back(x);
            }
            if (g["more"].integer() > 0) {
                Row x;
                x.kind = 23;
                x.text = std::to_string(g["more"].integer()) + " more";
                x.sub = "Pick them in OpenCodeNX or the WebUI";
                mrows_.push_back(x);
            }
        }
        if (mrows_.empty()) merr_ = "No model works now: connect a provider in OpenCodeNX or the WebUI";
        if (pick < 0)
            for (int i = 0; i < (int)mrows_.size() && pick < 0; i++)
                if (mrows_[i].kind == 21 || mrows_[i].kind == 22) pick = i;
        msel_ = std::max(0, pick);
        int vis = (kHeight - kFooter - kHeader - kSessionHead) / kRow;
        mscroll_ = std::max(0, msel_ - vis / 2);
    });
}

void App::pick_model(const Row& r) {
    const Agent* a = agent();
    if (!a) { toast("The agent doesn't answer now"); return; }
    std::string sid = msid_, name = r.text;
    Json b = Json::object();
    b["model"] = r.id;
    request("PATCH", agent_url(sid.empty() ? "/config" : "/session/" + sid), b.dump(), a->token, [this, sid, name](Reply& rep) {
        if (!rep.ok()) { toast("The model didn't change: " + rep.error); return; }
        toast("Model: " + name + (sid.empty() ? " (for new sessions)" : ""));
        log("model picked: " + name + (sid.empty() ? " for new sessions" : " for " + sid));
        // The session's pick is new sessions' too, as in the app.
        new_model_at_ = 0;
        refresh_model("");
        if (!sid.empty()) refresh_model(sid);
    });
    if (screen_ == S_MODELS) screen_ = mback_;
    if (!sid.empty()) smodel_ = name;
    else new_model_ = name;
    std::vector<Row>().swap(mrows_);   // a provider's list can be long: its memory goes back
    std::vector<Row>().swap(mrows_main_);
}

void App::models_input(const Input& in) {
    int top = kHeader + kSessionHead, bottom = kHeight - kFooter, vis = (bottom - top) / kRow;
    if (in.down & K_B) {
        if (!mprovider_.empty()) {   // back to the whole list
            mprovider_.clear();
            mtitle_ = "Model";
            mrows_.swap(mrows_main_);
            mrows_main_.clear();
            msel_ = msel_main_;
            mscroll_ = mscroll_main_;
            merr_.clear();
            mloading_ = false;
        } else {
            screen_ = mback_;
            std::vector<Row>().swap(mrows_);
            std::vector<Row>().swap(mrows_main_);
        }
        return;
    }
    int n = (int)mrows_.size();
    if (n == 0) return;
    auto pickable = [&](int i) { return mrows_[i].kind == 21 || mrows_[i].kind == 22; };
    auto step = [&](int d) {
        for (int k = 0, i = msel_; k < n; k++) {
            i = (i + d + n) % n;
            if (pickable(i)) { msel_ = i; return; }
        }
    };
    if (in.down & K_DOWN) step(1);
    if (in.down & K_UP) step(-1);
    if (in.down & (K_R | K_L)) {   // a page
        int d = (in.down & K_R) ? 1 : -1;
        int to = std::max(0, std::min(n - 1, msel_ + d * std::max(1, vis - 1)));
        msel_ = to;
        if (!pickable(msel_)) step(d > 0 ? 1 : -1);
    }
    if (in.tap && in.ty >= top && in.ty < bottom) {
        int i = mscroll_ + (in.ty - top) / kRow;
        if (i < n && pickable(i)) {
            msel_ = i;
            if (mrows_[i].kind == 22) open_models(msid_, mrows_[i].id);
            else pick_model(mrows_[i]);
            return;
        }
    }
    if (msel_ < mscroll_) mscroll_ = msel_;
    if (msel_ >= mscroll_ + vis) mscroll_ = msel_ - vis + 1;
    // A header right above the first row shown comes into view with it.
    if (mscroll_ > 0 && msel_ == mscroll_ && mrows_[mscroll_ - 1].kind == 20) mscroll_--;
    if (in.down & K_A) {
        if (!pickable(msel_)) return;
        if (mrows_[msel_].kind == 22) open_models(msid_, mrows_[msel_].id);
        else pick_model(mrows_[msel_]);
    }
}

void App::draw_models(Canvas& c) {
    int top = kHeader, bottom = kHeight - kFooter;
    c.fill(0, top, kWidth, 1, C_LINE);
    font_.draw(c, kPad, top + 6, font_.fit(mtitle_, 17, kWidth - 2 * kPad), 17, C_TEXT);
    std::string sub = msid_.empty() ? "For new sessions" : "For " + (stitle_.empty() ? std::string("this session") : stitle_);
    font_.draw(c, kPad, top + 29, font_.fit(sub, 12, kWidth - 2 * kPad), 12, C_DIM);
    top += kSessionHead;
    c.fill(0, top - 1, kWidth, 1, C_LINE);
    auto note = [&](const std::string& t) {
        auto lines = font_.wrap(t, 15, kWidth - 2 * kPad);
        for (size_t i = 0; i < lines.size(); i++) font_.draw(c, kPad, top + 16 + (int)i * font_.line(15), lines[i], 15, C_DIM);
    };
    if (mloading_) note("Loading the models\xE2\x80\xA6");
    else if (!merr_.empty()) note(merr_);
    else draw_rows(c, top, bottom, mrows_, msel_, mscroll_);
    draw_footer(c, !mprovider_.empty() ? "A Use   L/R Page   B Back to all"
                   : mrows_.size() > (size_t)msel_ && mrows_[msel_].kind == 22 ? "A Open   L/R Page   B Back" : "A Use   L/R Page   B Back");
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

bool App::waits_for_y() const {
    return !pending_text_.empty() && pending_failed_at_ && pending_tries_ >= kTries && pending_sid_ == sid_ && agent();
}

bool App::stuck_app() const {
    const Agent* a = agent();
    if (!a || pending_text_.empty() || !pending_failed_at_ || pending_sid_ != sid_) return false;
    if (!agent_down_ && !paused_) return false;
    return a->url.compare(0, 17, "http://127.0.0.1:") == 0 && a->kind != "chat";
}

namespace {
// What a line of an answer is, in the bits of Markdown agents write.
std::string md_clean(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '`') continue;
        if (s[i] == '*' && i + 1 < s.size() && s[i + 1] == '*') { i++; continue; }
        if (s[i] == '\t') { out += "    "; continue; }
        out += s[i];
    }
    return out;
}
}  // namespace

// The open session's messages as lines, laid out again only when what's
// shown changes: your messages in cards, the agent's answers with their
// tools (the last few), headings, lists, quotes and code.
void App::lay_out_session() {
    uint64_t k = 1469598103934665603ull;
    auto mix = [&](const std::string& t) {
        for (unsigned char ch : t) { k ^= ch; k *= 1099511628211ull; }
        k ^= 0x1F;
        k *= 1099511628211ull;
    };
    auto mixn = [&](uint64_t n) {
        k ^= n + 0x9E3779B97F4A7C15ull;
        k *= 1099511628211ull;
    };
    mixn(brief_.is_null() ? 7 : brief_.size());
    for (const auto& m : brief_.elements()) {
        mix(m["id"].string_ref());
        mixn(m["text"].string_ref().size());
        mixn(m["done"].boolean(false));
        mixn(m["error"].string_ref().size());
        mixn(m["thinking"].string_ref().size());
        mixn(m["thinking_live"].boolean(false));
        mixn((uint64_t)(m["thought_ms"].number(0) / 1000));
        for (const auto& t : m["tools"].elements()) {
            mix(t["status"].string_ref());
            mixn(t["title"].string_ref().size());
        }
    }
    bool pend = !pending_text_.empty() && pending_purpose_ != "new" && pending_sid_ == sid_;
    if (pend) { mix(pending_text_); mix(pending_err_); mixn(pending_failed_at_ ? 1 : 0); mixn((uint64_t)pending_tries_); }
    mixn(sbusy_);
    if (k == slayout_key_ && !slines_.empty()) return;
    int old_total = stotal_;
    bool had = slayout_key_ != 0 && !slines_.empty();
    slayout_key_ = k;
    slines_.clear();

    const int L = kPad, R = kWidth - kPad - 6;   // room at the right for the scroll bar
    auto gap = [&](int h, uint32_t bg = 0, uint32_t bar = 0) {
        SLine l;
        l.h = h;
        l.bg = bg;
        l.bar = bar;
        slines_.push_back(l);
    };
    auto text = [&](const std::string& t, int px, uint32_t col, int x, int w, uint32_t bg, uint32_t bar,
                    const std::string& pre = "", uint32_t pre_col = 0, int pre_w = 0) {
        auto lines = font_.wrap(t, px, std::max(40, w - pre_w));
        if (lines.empty()) lines.push_back("");
        for (size_t i = 0; i < lines.size(); i++) {
            SLine l;
            l.t = lines[i];
            l.px = px;
            l.col = col;
            l.h = font_.line(px);
            l.x = x + pre_w;
            l.bg = bg;
            l.bar = bar;
            if (i == 0 && !pre.empty()) {
                l.pre = pre;
                l.pre_col = pre_col;
                l.pre_x = x;
            }
            slines_.push_back(l);
        }
    };
    // Markdown, the parts that read better shown: # headings, - and 1.
    // lists, > quotes, ``` code, --- rules; ** and ` go.
    auto markdown = [&](const std::string& s, int x, int w, uint32_t col, uint32_t bg, uint32_t bar) {
        bool code = false;
        size_t i = 0;
        while (i <= s.size()) {
            size_t e = s.find('\n', i);
            if (e == std::string::npos) e = s.size();
            std::string ln = s.substr(i, e - i);
            i = e + 1;
            if (!ln.empty() && ln.back() == '\r') ln.pop_back();
            size_t ind = ln.find_first_not_of(' ');
            std::string t = ind == std::string::npos ? "" : ln.substr(ind);
            if (t.compare(0, 3, "```") == 0) {
                code = !code;
                gap(4, C_CODE, C_LINE);
                if (code && t.size() > 3) text(t.substr(3), 11, C_DIM, x + 10, w - 18, C_CODE, C_LINE);
                if (!code) gap(6, bg, bar);
                continue;
            }
            if (code) {
                std::string c = md_clean(ln.empty() ? " " : ln);
                text(c, 13, C_CODE_TEXT, x + 10, w - 18, C_CODE, C_LINE);
                continue;
            }
            if (t.empty()) { gap(8, bg, bar); continue; }
            if (t == "---" || t == "***" || t == "___") {
                SLine l;
                l.t = "\x01rule";
                l.h = 13;
                l.x = x;
                l.bg = bg;
                l.bar = bar;
                slines_.push_back(l);
                continue;
            }
            int indent = std::min<int>((int)(ind == std::string::npos ? 0 : ind), 8) * 5;
            size_t h = t.find_first_not_of('#');
            if (h != std::string::npos && h >= 1 && h <= 4 && t[h] == ' ') {
                gap(4, bg, bar);
                text(md_clean(t.substr(h + 1)), h == 1 ? 17 : 16, C_TEXT, x, w, bg, bar);
                gap(2, bg, bar);
                continue;
            }
            if (t.size() > 2 && (t[0] == '-' || t[0] == '*' || t[0] == '+') && t[1] == ' ') {
                text(md_clean(t.substr(2)), 15, col, x + indent, w - indent, bg, bar, "\xE2\x80\xA2", C_ACCENT, 16);
                continue;
            }
            size_t d = t.find_first_not_of("0123456789");
            if (d != std::string::npos && d >= 1 && d <= 3 && d + 1 < t.size() && (t[d] == '.' || t[d] == ')') && t[d + 1] == ' ') {
                std::string n = t.substr(0, d + 1);
                text(md_clean(t.substr(d + 2)), 15, col, x + indent, w - indent, bg, bar, n, C_ACCENT, font_.width(n, 15) + 8);
                continue;
            }
            if (t[0] == '>') {
                std::string q = t.substr(t.size() > 1 && t[1] == ' ' ? 2 : 1);
                size_t before = slines_.size();
                text(md_clean(q), 15, C_DIM, x + 12, w - 12, bg, bar);
                for (size_t j = before; j < slines_.size(); j++) slines_[j].pre = "\x01quote", slines_[j].pre_x = x;
                continue;
            }
            text(md_clean(ln), 15, col, x + indent, w - indent, bg, bar);
        }
    };

    const auto& ms = brief_.elements();
    for (size_t mi = 0; mi < ms.size(); mi++) {
        const Json& m = ms[mi];
        bool last = mi + 1 == ms.size();
        if (m["role"].string_ref() == "user") {
            gap(8, C_USER, C_ACCENT);
            markdown(m["text"].string_ref(), L + 14, R - L - 26, C_TEXT, C_USER, C_ACCENT);
            gap(8, C_USER, C_ACCENT);
            gap(14);
            continue;
        }
        bool working = !m["done"].boolean(false) && last && sbusy_;
        text(working ? "Agent \xC2\xB7 working\xE2\x80\xA6" : "Agent", 12, working ? C_ACCENT : C_DIM, L, R - L, 0, 0, "\x01mark",
             working ? C_ACCENT : 0xFF5A5A5A, 14);
        gap(4);
        // Its thinking, behind a bar: all that came (its end) for the newest
        // answer, the last lines of it for older ones.
        const std::string& th = m["thinking"].string_ref();
        if (!th.empty()) {
            bool live = m["thinking_live"].boolean(false) && last && sbusy_;
            int secs = (int)(m["thought_ms"].number(0) / 1000);
            std::string head = live ? "Thinking\xE2\x80\xA6" : "Thought";
            if (secs > 0) head += (live ? " " : " for ") + (secs >= 60 ? std::to_string(secs / 60) + "m " + std::to_string(secs % 60) + "s" : std::to_string(secs) + "s");
            text(head, 12, live ? C_ACCENT : C_DIM, L + 12, R - L - 12, 0, live ? C_ACCENT : C_THINK_BAR);
            std::string flat;   // no empty lines: it reads as one block
            for (size_t i = 0; i < th.size();) {
                size_t e = th.find('\n', i);
                if (e == std::string::npos) e = th.size();
                std::string ln = md_clean(th.substr(i, e - i));
                if (ln.find_first_not_of(" \r") != std::string::npos) flat += (flat.empty() ? "" : "\n") + ln;
                i = e + 1;
            }
            auto lines = font_.wrap(flat, 13, R - L - 24);
            size_t keep = last ? lines.size() : 3, from = lines.size() > keep ? lines.size() - keep : 0;
            for (size_t i = from; i < lines.size(); i++) {
                SLine l;
                l.t = i == from && from ? "\xE2\x80\xA6" + lines[i] : lines[i];
                l.px = 13;
                l.col = C_THINK;
                l.h = font_.line(13);
                l.x = L + 12;
                l.bar = live ? C_ACCENT : C_THINK_BAR;
                slines_.push_back(l);
            }
            gap(10);
        }
        const auto& tools = m["tools"].elements();
        if (!tools.empty()) {
            size_t from = tools.size() > 5 ? tools.size() - 5 : 0;
            gap(4, C_TOOL, C_LINE);
            if (from)
                text(std::to_string(from) + (from == 1 ? " earlier tool" : " earlier tools"), 12, C_DIM, L + 12, R - L - 20, C_TOOL, C_LINE);
            for (size_t ti = from; ti < tools.size(); ti++) {
                const Json& t = tools[ti];
                const std::string& st = t["status"].string_ref();
                bool done = st == "completed", bad = st == "error";
                std::string mark = done ? "\xE2\x9C\x93" : bad ? "\xC3\x97" : "\xE2\x80\xA6";
                std::string title = t["title"].string_ref();
                SLine l;
                l.t = font_.fit(title.empty() ? std::string("tool") : title, 13, R - L - 40);
                l.px = 13;
                l.col = bad ? C_BAD : done ? C_DIM : C_TEXT;
                l.h = font_.line(13) + 4;
                l.x = L + 30;
                l.pre = mark;
                l.pre_col = done ? C_GOOD : bad ? C_BAD : C_ACCENT;
                l.pre_x = L + 12;
                l.bg = C_TOOL;
                l.bar = C_LINE;
                slines_.push_back(l);
            }
            gap(4, C_TOOL, C_LINE);
            gap(8);
        }
        const std::string& body = m["text"].string_ref();
        if (!body.empty()) markdown(body, L, R - L, C_TEXT, 0, 0);
        else if (tools.empty() && !working && !m["error"].is_string() && th.empty()) text("(no text)", 13, C_DIM, L, R - L, 0, 0);
        if (m["error"].is_string()) {
            gap(4);
            gap(4, 0, C_BAD);
            text(m["error"].string_ref(), 13, C_BAD, L + 12, R - L - 12, 0, C_BAD);
            gap(4, 0, C_BAD);
        }
        gap(18);
    }
    if (pend) {
        gap(8, C_USER, C_DIM);
        markdown(pending_text_, L + 14, R - L - 26, 0xFFB8B8B8, C_USER, C_DIM);
        gap(4, C_USER, C_DIM);
        text(!pending_failed_at_ ? "Waiting for an agent: it goes as soon as one answers."
             : pending_tries_ >= kTries ? "Not sent (" + std::to_string(pending_tries_) + " tries): " + pending_err_ + ". Y sends it again."
                                        : "Not sent: " + pending_err_ + ". It goes again when the agent answers.",
             12, pending_failed_at_ ? C_BAD : C_DIM, L + 14, R - L - 26, C_USER, C_DIM);
        gap(8, C_USER, C_DIM);
        gap(14);
    }
    if (brief_.is_null()) text("Loading\xE2\x80\xA6", 15, C_DIM, L, R - L, 0, 0);
    else if (slines_.empty()) text("Nothing yet. A asks the agent something.", 15, C_DIM, L, R - L, 0, 0);

    stotal_ = 0;
    for (const auto& l : slines_) stotal_ += l.h;
    // Scrolled up, what's shown stays where it is as newer lines come in
    // below it.
    if (had && starget_ > 1 && stotal_ > old_total) {
        float d = (float)(stotal_ - old_total);
        starget_ += d;
        spos_ += d;
        snewer_ = true;
    }
}

// Scrolling the chat: the d-pad or left stick (a step, then faster the
// longer it's held), the right stick (by how far it's pushed), L and R a
// page, ZR the newest and ZL the oldest, and a finger that drags it and
// flings it on.
void App::scroll_session(const Input& in, bool lists_options) {
    float dt = stick_at_ && now_ > stick_at_ ? (float)std::min<uint64_t>(now_ - stick_at_, 100) : 16.f;
    stick_at_ = now_;
    float maxs = (float)std::max(0, stotal_ - sroom_);
    int top = kHeader + kSessionHead, bottom = kHeight - kFooter;
    bool moved = false;
    if (!lists_options) {
        uint64_t ud = in.held & (K_UP | K_DOWN);
        uint64_t pressed = in.down & (K_UP | K_DOWN) & ~sheld_prev_;
        if (pressed) sheld_since_ = now_;
        if (pressed & K_UP) starget_ += 64, moved = true;
        else if (pressed & K_DOWN) starget_ -= 64, moved = true;
        else if (ud && now_ - sheld_since_ > 220) {
            float held = (float)(now_ - sheld_since_) / 1000.f;
            float speed = std::min(2.6f, 0.6f + held * 1.4f);   // pixels a millisecond
            starget_ += ((ud & K_UP) ? 1.f : -1.f) * speed * dt;
            moved = true;
        }
        sheld_prev_ = ud;
    }
    if (in.rstick_y > 5000 || in.rstick_y < -5000) {
        starget_ += (float)in.rstick_y / 32767.f * 2.8f * dt;
        moved = true;
    }
    if (in.down & K_L) starget_ += (float)(sroom_ - 60), moved = true;
    if (in.down & K_R) starget_ -= (float)(sroom_ - 60), moved = true;
    if (in.down & K_ZR) starget_ = 0, moved = true;
    if (in.down & K_ZL) starget_ = maxs, moved = true;
    if (moved) svel_ = 0;
    // The "newer below" tab, tapped.
    if (in.tap && spos_ > 4 && in.ty >= bottom - 46 && in.ty < bottom - 10 && std::abs(in.tx - kWidth / 2) < 90) {
        starget_ = 0;
        svel_ = 0;
    }
    if (in.touching) {
        if (!sdrag_) {
            if (in.touch_y >= top && in.touch_y < bottom) {
                sdrag_ = true;
                sdrag_y_ = sdrag_last_y_ = in.touch_y;
                sdrag_from_ = spos_;
                svel_ = 0;
            }
        } else {
            float v = (float)(in.touch_y - sdrag_last_y_) / std::max(1.f, dt);
            svel_ = svel_ * 0.5f + v * 0.5f;
            sdrag_last_y_ = in.touch_y;
            starget_ = spos_ = sdrag_from_ + (float)(in.touch_y - sdrag_y_);
        }
    } else if (sdrag_) {
        sdrag_ = false;
        if (std::fabs(svel_) < 0.08f) svel_ = 0;
    }
    if (!sdrag_ && svel_ != 0) {   // a fling slows down by itself
        starget_ += svel_ * dt;
        spos_ = starget_;
        svel_ *= std::pow(0.9965f, dt);
        if (std::fabs(svel_) < 0.02f) svel_ = 0;
    }
    if (starget_ < 0) starget_ = 0, svel_ = 0;
    if (starget_ > maxs) starget_ = maxs, svel_ = 0;
    if (!sdrag_) {
        float k = std::min(1.f, dt / 70.f);
        spos_ += (starget_ - spos_) * k;
        if (std::fabs(starget_ - spos_) < 0.5f) spos_ = starget_;
    }
    if (spos_ < 0) spos_ = 0;
    if (spos_ > maxs) spos_ = maxs;
    if (spos_ < 4) snewer_ = false;
}

void App::draw_session(Canvas& c) {
    int top = kHeader, bottom = kHeight - kFooter;
    c.fill(0, top, kWidth, 1, C_LINE);
    // The title, and what the session does: working, or read from the SD card.
    std::string title = stitle_.empty() ? "Session" : stitle_;
    bool sd = !agent() || agent_down_ || paused_;
    std::string tag = sbusy_ ? "Working" : sd ? "SD card" : "";
    int tw = tag.empty() ? 0 : font_.width(tag, 12) + 28;
    font_.draw(c, kPad, top + 6, font_.fit(title, 17, kWidth - 2 * kPad - tw - 10), 17, C_TEXT);
    if (!smodel_.empty()) font_.draw(c, kPad, top + 29, font_.fit(smodel_, 12, kWidth - 2 * kPad - tw - 10), 12, C_DIM);
    if (!tag.empty()) {
        int x = kWidth - kPad - tw, y = top + 14;
        c.frame(x, y, tw, 22, sbusy_ ? C_ACCENT : C_LINE);
        uint32_t dot = C_DIM;
        if (sbusy_) {
            unsigned a = 90 + (unsigned)(165.0 * (0.5 + 0.5 * std::sin((double)now_ / 160.0)));
            dot = (a << 24) | (C_ACCENT & 0xFFFFFF);
        }
        c.fill(x + 9, y + 7, 8, 8, dot);
        font_.draw(c, x + 22, y + 3, tag, 12, sbusy_ ? C_ACCENT : C_DIM);
    }
    top += kSessionHead;
    c.fill(0, top - 1, kWidth, 1, C_LINE);
    if (sbusy_) {   // a light running along the line while it works
        int seg = 96, span = kWidth + seg, x = (int)(now_ / 3 % (uint64_t)span) - seg;
        c.fill(std::max(0, x), top - 1, std::min(seg, kWidth - std::max(0, x)) + std::min(0, x), 1, C_ACCENT);
    }
    // A prompt or question for this session, or a kept message for an
    // OpenCodeNX that doesn't answer, as a card at the bottom.
    const Json* perm = nullptr;
    const Json* question = nullptr;
    for (const auto& p : perms_.elements())
        if (p["sessionID"].str() == sid_) { perm = &p; break; }
    if (!perm)
        for (const auto& q : questions_.elements())
            if (q["sessionID"].str() == sid_) { question = &q; break; }
    bool stuck = !perm && !question && stuck_app();
    struct CL { std::string t; int px; uint32_t col; };
    std::vector<CL> card;
    int cw = kWidth - 2 * kPad - 24;
    if (perm) {
        card.push_back({"Permission", 12, C_DIM});
        card.push_back({"Allow " + (*perm)["permission"].str() + "?", 16, C_ACCENT});
        for (auto& l : font_.wrap((*perm)["title"].str(), 14, cw)) card.push_back({l, 14, C_TEXT});
    } else if (question) {
        const Json& q = (*question)["questions"][0];
        card.push_back({"Question", 12, C_DIM});
        for (auto& l : font_.wrap(q["question"].str(), 15, cw)) card.push_back({l, 15, C_TEXT});
        int i = 0;
        for (const auto& o : q["options"].elements()) {
            bool on = i++ == qopt_;
            card.push_back({(on ? "> " : "  ") + font_.fit(o["label"].str(), 15, cw - 20), 15, on ? C_ACCENT : C_DIM});
        }
    } else if (stuck) {
        card.push_back({"OpenCodeNX doesn't answer", 15, C_ACCENT});
        for (auto& l : font_.wrap("It's paused behind the HOME menu, or busy. Open it to send your message, or press Y to close it: the chat agent sends it.", 13, cw))
            card.push_back({l, 13, C_TEXT});
    }
    if (card.size() > 10) card.resize(10);
    if (!card.empty()) {
        int ch = 20;
        for (auto& l : card) ch += font_.line(l.px);
        int cy = bottom - ch - 8;
        c.fill(kPad / 2, cy, kWidth - kPad, ch, C_CARD);
        c.fill(kPad / 2, cy, 3, ch, perm || stuck ? C_ACCENT : C_LINE);
        c.frame(kPad / 2, cy, kWidth - kPad, ch, C_LINE);
        int y = cy + 10;
        for (auto& l : card) {
            font_.draw(c, kPad + 8, y, l.t, l.px, l.col);
            y += font_.line(l.px);
        }
        bottom = cy - 6;
        toast_above_ = cy;   // a toast goes above the card, not over it
    }
    // The messages, the newest at the bottom, cut at the edges as they scroll.
    sroom_ = std::max(1, bottom - top - 12);
    lay_out_session();
    int R = kWidth - kPad - 6;
    int y = stotal_ <= sroom_ ? top + 10 : bottom - 6 - stotal_ + (int)std::lround(spos_);
    c.clip_top = top;
    c.clip_bottom = bottom;
    for (const auto& l : slines_) {
        if (y + l.h > top && y < bottom) {
            if (l.bg) c.fill(kPad, y, R - kPad, l.h, l.bg);
            if (l.bar) c.fill(kPad, y, 2, l.h, l.bar);
            if (l.t == "\x01rule") {
                c.fill(l.x, y + l.h / 2, R - l.x, 1, C_LINE);
            } else {
                int ty = y + (l.h - font_.line(l.px)) / 2;
                if (l.pre == "\x01quote") c.fill(l.pre_x, y, 2, l.h, C_LINE);
                else if (l.pre == "\x01mark") c.fill(l.pre_x, y + (l.h - 7) / 2, 7, 7, l.pre_col);
                else if (!l.pre.empty()) font_.draw(c, l.pre_x, ty, l.pre, l.px, l.pre_col);
                if (!l.t.empty()) font_.draw(c, l.x, ty, l.t, l.px, l.col);
            }
        }
        y += l.h;
    }
    c.clip_top = 0;
    c.clip_bottom = 1 << 30;
    // Where it is: a bar at the right, bright while it moves.
    if (stotal_ > sroom_) {
        int h = bottom - top - 8;
        int bh = std::max(28, (int)((int64_t)h * sroom_ / stotal_));
        float frac = 1.f - spos_ / (float)(stotal_ - sroom_);
        int by = top + 4 + (int)((float)(h - bh) * frac);
        bool moving = sdrag_ || svel_ != 0 || std::fabs(starget_ - spos_) > 0.5f;
        c.fill(kWidth - 6, top + 4, 3, h, 0xFF181818);
        c.fill(kWidth - 6, by, 3, bh, moving ? C_ACCENT : 0xFF4A4A4A);
    }
    // Scrolled up: a tab that goes back to the newest (ZR, or a tap).
    if (spos_ > 4) {
        std::string t = snewer_ ? "New messages" : "Newest";
        int w = font_.width(t, 13) + 40, x = (kWidth - w) / 2, ty = bottom - 40;
        c.fill(x, ty, w, 28, 0xF0202020);
        c.frame(x, ty, w, 28, snewer_ ? C_ACCENT : C_LINE);
        int ax = x + 14, ay = ty + 11;   // an arrow down
        for (int i = 0; i < 5; i++) c.fill(ax - 4 + i, ay + i, 9 - 2 * i, 1, snewer_ ? C_ACCENT : C_TEXT);
        font_.draw(c, x + 28, ty + 5, t, 13, snewer_ ? C_ACCENT : C_TEXT);
    }
    draw_footer(c, perm ? "A Once   X Always   Y Reject   B Back"
                     : question ? "A Answer   Y Dismiss   B Back"
                     : stuck ? "Y Close OpenCodeNX   A Ask   B Back"
                     : waits_for_y() ? "Y Send again   A Ask   B Back"
                     : sbusy_ ? "A Ask   X Stop   + Model   B Back" : "A Ask   + Model   B Back   ZR Newest");
}

void App::draw_keyboard(Canvas& c) {
    int top = kHeader;
    c.fill(0, top, kWidth, 1, C_LINE);
    font_.draw(c, kPad, top + 10, kb_purpose_ == "new" ? "New session" : "Ask", 17, C_TEXT);
    {   // the model it goes to
        const std::string& mdl = kb_purpose_ == "new" ? new_model_ : smodel_;
        if (!mdl.empty()) {
            int lw = font_.width(kb_purpose_ == "new" ? "New session" : "Ask", 17) + 24;
            std::string t = font_.fit(mdl, 12, kWidth - 2 * kPad - lw);
            font_.draw(c, kWidth - kPad - font_.width(t, 12), top + 15, t, 12, C_DIM);
        }
    }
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
