// ctl_server.cpp: ocnxd's HTTP server and its routes.
#include "ctl.hpp"
#include "../../src/core/report.hpp"

#include <arpa/inet.h>
#include <cerrno>
#include <chrono>
#include <thread>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <algorithm>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

namespace ocnxd {

namespace {

// A minute of recorded stick moves is about 250 KB of steps.
constexpr size_t kMaxBody = 512 * 1024;
constexpr int kMaxDepth = 32;            // lists and objects in a body, nested
// A request isn't started with less of the heap free than this: it is
// answered 503 instead of running out (which would crash the console).
constexpr size_t kMinFree = 192 * 1024;
constexpr size_t kMaxWho = 64;   // a session's id, at /v1/input
constexpr size_t kWorkerStack = 64 * 1024;   // bodies nest 32 deep at most
// Connections kept at once: waiting for their request, being answered, or
// read to their end after the answer. Past it a new one is answered 503.
constexpr size_t kMaxHeld = 16;
constexpr uint64_t kIdleMs = 15000;     // a connection that sends nothing is closed
constexpr uint64_t kDrainMs = 3000;     // the most an answered one is read after
constexpr int kCtlLogFirst = 12;         // the control port's first requests are logged (then only failures)
constexpr int kWorkers = 4;   // threads answering requests
// The virtual controller is unplugged after this long unused.
constexpr size_t kMaxRead = 64 * 1024;

std::string hex(uint64_t v) {
    char b[24];
    snprintf(b, sizeof b, "0x%llx", (unsigned long long)v);
    return b;
}

std::string tid(uint64_t v) {
    char b[24];
    snprintf(b, sizeof b, "%016llX", (unsigned long long)v);
    return b;
}

std::string to_hex(const uint8_t* p, size_t n) {
    static const char* d = "0123456789abcdef";
    std::string s;
    s.reserve(n * 2);
    for (size_t i = 0; i < n; i++) { s += d[p[i] >> 4]; s += d[p[i] & 15]; }
    return s;
}

bool from_hex(const std::string& s, std::vector<uint8_t>& out) {
    std::string h;
    for (char c : s)
        if (!isspace((unsigned char)c)) h += c;
    if (h.size() % 2) return false;
    out.clear();
    for (size_t i = 0; i < h.size(); i += 2) {
        if (!isxdigit((unsigned char)h[i]) || !isxdigit((unsigned char)h[i + 1])) return false;
        out.push_back((uint8_t)strtoul(h.substr(i, 2).c_str(), nullptr, 16));
    }
    return true;
}

std::string query_get(const std::string& q, const std::string& key) {
    size_t i = 0;
    while (i <= q.size()) {
        size_t j = q.find('&', i);
        if (j == std::string::npos) j = q.size();
        std::string kv = q.substr(i, j - i);
        size_t eq = kv.find('=');
        if (kv.substr(0, eq) == key) return eq == std::string::npos ? "" : kv.substr(eq + 1);
        i = j + 1;
    }
    return "";
}

bool private_addr(uint32_t a) {  // host order
    return (a >> 24) == 127 || (a >> 24) == 10 || (a >> 20) == 0xAC1 || (a >> 16) == 0xC0A8 || (a >> 16) == 0xA9FE;
}

void mkdirs(const std::string& path) {
    for (size_t i = 1; i <= path.size(); i++)
        if (i == path.size() || path[i] == '/') mkdir(path.substr(0, i).c_str(), 0755);
}

const char* status_text(int s) {
    switch (s) {
        case 200: return "OK";
        case 400: return "Bad Request";
        case 401: return "Unauthorized";
        case 403: return "Forbidden";
        case 404: return "Not Found";
        case 405: return "Method Not Allowed";
        case 409: return "Conflict";
        case 413: return "Payload Too Large";
        case 503: return "Service Unavailable";
        default: return "Error";
    }
}

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

bool send_all(int fd, const char* p, size_t n) {
    while (n > 0) {
        ssize_t w = send(fd, p, n, MSG_NOSIGNAL);
        if (w <= 0) {
            if (w < 0 && errno == EINTR) continue;
            return false;
        }
        p += w;
        n -= (size_t)w;
    }
    return true;
}


// Wall-clock time: the backend's clock may be a test's virtual one.
uint64_t real_ms() {
    return (uint64_t)std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

void nap(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

}  // namespace

std::string query_param(const std::string& query, const std::string& key) { return query_get(query, key); }

bool config_load(const std::string& path, Config& out) {
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) return false;
    std::string text;
    char buf[1024];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0 && text.size() < 65536) text.append(buf, n);
    fclose(f);
    Json j;
    if (!Json::parse(text, j) || !j.is_object()) return false;
    if (!j["enabled"].boolean(true)) return false;
    out.token = j["token"].str();
    out.port = (int)j["port"].integer(kDefaultPort);
    if (out.port <= 0 || out.port > 65535) out.port = kDefaultPort;
    out.lan = j["lan"].boolean(false);
    const Json& w = j["web"];
    out.web_port = w["on"].boolean(false) ? (int)w["port"].integer(0) : 0;
    if (out.web_port < 0 || out.web_port > 65535 || out.web_port == out.port) out.web_port = 0;
    out.web_open = w["open"].boolean(false);
    out.web_agent = w["agent"].boolean(true);
    if (j["frame_tap"].is_string()) out.frame_tap = j["frame_tap"].str();
    return out.token.size() >= 16;
}

Server::Server(Backend& be, std::string data_dir, std::string sd_root)
    : be_(be), data_dir_(std::move(data_dir)), sd_root_(std::move(sd_root)), input_(be),
      search_(be, data_dir_ + "/sysmodule") {
    mkdirs(data_dir_ + "/sysmodule");
    // Its log is with the others in logs/; an older sysmodule kept it in
    // sysmodule/web.log.
    mkdirs(data_dir_ + "/logs");
    for (const char* ext : {"", ".1"}) {
        std::string from = data_dir_ + "/sysmodule/web.log" + ext, to = data_dir_ + "/logs/sysmodule.log" + ext;
        struct stat st;
        if (stat(from.c_str(), &st) != 0) continue;
        if (stat(to.c_str(), &st) == 0 || rename(from.c_str(), to.c_str()) != 0) remove(from.c_str());
    }
    started_ = be_.now_ms();
    input_.note = [this](const std::string& t) { note(t); };
}

Server::~Server() {
    stop();
    if (dot_layer_) be_.dot_close();
    if (listen_fd_ >= 0) close(listen_fd_);
    if (web_fd_ >= 0) close(web_fd_);
    {
        std::lock_guard<std::mutex> g(q_mu_);
        quit_ = true;
    }
    q_cv_.notify_all();
    for (pthread_t t : workers_) pthread_join(t, nullptr);
    while (conns_ > 0) nap(10);
    if (close_th_on_) pthread_join(close_th_, nullptr);
    if (vid_started_) {
        {
            std::lock_guard<std::mutex> g(vid_mu_);
            vid_quit_ = true;
        }
        vid_cv_.notify_all();
        // On the console a read from grc:d may wait for a game without end:
        // then the thread is left to the end of the process.
        for (int i = 0; i < 200 && !vid_exited_; i++) nap(10);
        if (vid_exited_) pthread_join(vid_thread_, nullptr);
    }
    for (auto& h : held_) close(h.fd);
    held_.clear();
    std::lock_guard<std::mutex> g(closing_mu_);
    for (int fd : closing_in_) close(fd);
    closing_in_.clear();
}

void Server::done_with(int fd) {
    shutdown(fd, SHUT_WR);
    std::lock_guard<std::mutex> g(closing_mu_);
    closing_in_.push_back(fd);
}

void Server::reject(int fd, int status) {
    std::string m = "HTTP/1.1 " + std::to_string(status) + " " + status_text(status) +
                    "\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
    send_all(fd, m.data(), m.size());
    done_with(fd);
}

namespace {
bool local_post(int port, const std::string& path, const std::string& body, const std::string& token);
std::string mb1(uint64_t b) {
    char t[32];
    snprintf(t, sizeof t, "%.1f MB", (double)b / 1048576.0);
    return t;
}
// How low the shared memory is, for the log: 0 with 16 MB free, one more
// each time that halves, down to 1 MB.
int memory_low(uint64_t free) {
    int n = 0;
    for (uint64_t m = 16ull << 20; m >= 1ull << 20 && free < m; m >>= 1) n++;
    return n;
}
}  // namespace

void Server::reason_file(const std::string& name, const std::string& text) {
    std::string dir = data_dir_ + "/sysmodule";
    mkdir(dir.c_str(), 0777);
    std::string path = dir + "/" + name;
    if (text.empty()) {
        remove(path.c_str());
        return;
    }
    remove(path.c_str());   // the SD card's FAT replaces nothing in place
    if (FILE* f = fopen(path.c_str(), "wb")) {
        fwrite(text.data(), 1, text.size(), f);
        fclose(f);
    }
}

// Started at boot (the console on for under kBootMs) kBootTries times in a
// row without running kHealthyMs after: the console likely crashed each time
// it started (with too little system memory, say), so it turns itself off
// rather than crash it at every start until someone deletes it.
bool Server::boot_guard() {
    if (be_.uptime_ms() >= kBootMs) return true;   // started by the app, not at boot
    std::string path = data_dir_ + "/sysmodule/boot-guard";
    int n = 0;
    if (FILE* f = fopen(path.c_str(), "rb")) {
        if (fscanf(f, "%d", &n) != 1) n = 0;
        fclose(f);
    }
    if (n >= kBootTries) {
        remove((sd_root_ + "/atmosphere/contents/420000000000C0DE/flags/boot2.flag").c_str());
        std::string why = "the console restarted " + std::to_string(n) + " times in a row within " + std::to_string(kHealthyMs / 60000) +
                          " minutes of starting the OpenCodeNX sysmodule, so it turned itself off and no longer starts with the console. "
                          "Restart the sysmodule in OpenCodeNX's + \xE2\x80\xBA Console control to turn it on again";
        reason_file("disabled.txt", why);
        reason_file("boot-guard", "0");
        note("turned off: " + why);
        return false;
    }
    reason_file("boot-guard", std::to_string(n + 1));
    guard_armed_ = true;
    guard_since_ = be_.now_ms();
    return true;
}

// Once a second: the system memory every sysmodule shares must never run
// out (system services and Atmosphere's fatal handler then fail, and the
// console crashes). Under kChatStopBelow the chat agent ends at once. At
// start, under kQuitBelow the sysmodule doesn't run; once running, it ends
// only under kEmergencyBelow for kEmergencyChecks checks in a row (its own
// memory never grows, so ending sooner would only lose console control).
// false: it ends.
bool Server::memory_step(bool force) {
    uint64_t t = real_ms();
    if (guard_armed_ && be_.now_ms() - guard_since_ >= kHealthyMs) {
        guard_armed_ = false;
        reason_file("boot-guard", "0");   // it ran fine: the count starts again
    }
    if (!force && mem_checked_ && t - mem_checked_ < 1000) return true;
    mem_checked_ = t;
    bool agent = be_.program_running(kChatAgent);
    // The chat agent gave the port back (it quit) and its process is still
    // here: something kept it from ending, with its memory and threads, and
    // the console froze when a game started next. It is stopped.
    if (agent && web_fd_ >= 0) {
        uint64_t started;
        {
            std::lock_guard<std::mutex> g(agent_mu_);
            started = agent_started_;
        }
        if (started && t - started < 60000) {
            agent_orphan_since_ = 0;
        } else if (!agent_orphan_since_) {
            agent_orphan_since_ = t;
        } else if (t - agent_orphan_since_ >= 30000) {
            agent_orphan_since_ = 0;
            be_.program_stop(kChatAgent);
            agent = be_.program_running(kChatAgent);
            note(agent ? "chat agent: still here after it gave the port back, and it didn't stop"
                       : "chat agent: still here 30 s after it gave the port back, so it was stopped");
        }
    } else {
        agent_orphan_since_ = 0;
    }
    uint64_t free = 0;
    if (!be_.system_memory(free)) return true;
    low_memory_ = free < kChatStopBelow;
    // Threads, events and sessions: shared too, and as fatal to run out of.
    // The log says what is left at the start, every 10 minutes, when one runs
    // short and when the memory gets low; and a minute after the start, or
    // when it's low, what each sysmodule takes.
    Backend::Limits lim;
    std::string short_of;
    bool known = be_.system_limits(lim);
    if (known) {
        if (lim.threads >= 0 && lim.threads < kStopLeft) short_of = "threads";
        else if (lim.events >= 0 && lim.events < kStopLeft) short_of = "events";
        else if (lim.sessions >= 0 && lim.sessions < kStopLeft) short_of = "IPC sessions";
    }
    int low = memory_low(free);
    std::string left = (known ? limits_text(lim) : std::string("threads, events and IPC sessions unknown")) + ", " + mb1(free) + " of memory free";
    bool due = !limits_logged_ || t - limits_logged_ >= 600000;
    if (due || short_of != limits_short_ || low > low_logged_) {
        bool lower = low > low_logged_;
        if (due || lower) low_logged_ = low;
        limits_logged_ = t;
        note("limits: " + left + (agent ? " (the chat agent is running)" : ""));
        if (lower || !short_of.empty()) mods_logged_ = false;
    }
    limits_short_ = short_of;
    if (!mods_logged_ && (low || !short_of.empty() || be_.now_ms() - started_ >= 60000)) {
        mods_logged_ = true;
        std::string mods = sysmodules_text();
        if (!mods.empty()) note("sysmodules: " + mods);
    }
    // The game or app on the screen changed: the virtual controller doesn't
    // stay plugged in from one to the next, unless what uses it pressed
    // something just now (it started that app).
    {
        uint64_t prog = 0, pid = 0;
        std::string e;
        if (be_.running(prog, pid, e) && (!app_seen_ || pid != app_pid_)) {
            if (app_seen_) {
                char b[40];
                snprintf(b, sizeof b, "%016llx", (unsigned long long)prog);
                note(std::string("app: ") + (prog ? b : "none (the HOME menu)") + "; " + left);
                input_.app_changed();
                dot_stale_ = true;
            }
            app_pid_ = pid;
            app_seen_ = true;
        }
    }
    if (!short_of.empty() && agent) {
        note("limits: the system is short of " + short_of + " (" + limits_text(lim) + "); the chat agent ends to give its own back");
        std::string token;
        int web;
        {
            std::lock_guard<std::mutex> c(cfg_mu_);
            token = cfg_.token;
            web = cfg_.web_port;
        }
        if (web > 0) local_post(web, "/agentd/quit", "{\"give_back\":false}", token);
        for (int i = 0; i < 30 && be_.program_running(kChatAgent); i++) nap(50);
        if (be_.program_running(kChatAgent)) be_.program_stop(kChatAgent);
        std::lock_guard<std::mutex> g(agent_mu_);
        agent_started_ = 0;
        agent_error_ = "stopped: the console was short of " + short_of + " for its own services";
        agent_retry_ = t + 60000;
        return true;
    }
    if (free < kChatStopBelow && agent) {
        note("memory: the system had " + mb1(free) + " free; the chat agent ends to give its memory back");
        std::string token;
        int web;
        {
            std::lock_guard<std::mutex> c(cfg_mu_);
            token = cfg_.token;
            web = cfg_.web_port;
        }
        // At once: it saves what it can in a moment, then it is stopped.
        if (web > 0) local_post(web, "/agentd/quit", "{\"give_back\":false}", token);
        for (int i = 0; i < 30 && be_.program_running(kChatAgent); i++) nap(50);
        if (be_.program_running(kChatAgent)) be_.program_stop(kChatAgent);
        std::lock_guard<std::mutex> g(agent_mu_);
        agent_started_ = 0;
        agent_error_ = "stopped: the console needed its memory back (" + mb1(free) + " free)";
        agent_retry_ = t + 60000;
        return true;
    }
    bool first = !mem_started_;
    mem_started_ = true;
    if (agent) return true;
    mem_low_checks_ = free < kEmergencyBelow ? mem_low_checks_ + 1 : 0;
    if (first ? free < kQuitBelow : mem_low_checks_ >= kEmergencyChecks) {
        std::string why = first ? "the console had only " + mb1(free) +
                                      " of system memory free, so the OpenCodeNX sysmodule didn't start (it needs about 2 MB and leaves 1 MB). "
                                      "OpenCodeNX starts it again when there is room"
                                : "the console had under " + mb1(kEmergencyBelow) + " of system memory free for " +
                                      std::to_string(kEmergencyChecks) +
                                      " seconds, so the OpenCodeNX sysmodule ended to give its own back. OpenCodeNX starts it again "
                                      "when there is room";
        note("memory: " + why);
        reason_file("stopped.txt", why);
        stop_ = true;
        return false;
    }
    return true;
}

std::string Server::limits_text(const Backend::Limits& l) {
    auto one = [](int64_t v) { return v < 0 ? std::string("?") : std::to_string(v); };
    return one(l.threads) + " threads, " + one(l.events) + " events and " + one(l.sessions) + " IPC sessions left";
}

void Server::note(const std::string& line) {
    std::lock_guard<std::mutex> g(note_mu_);
    if (line == note_last_) {
        note_repeats_++;
        return;
    }
    std::string path = data_dir_ + "/logs/sysmodule.log";
    struct stat st;
    if (stat(path.c_str(), &st) == 0 && st.st_size > 64 * 1024) {
        remove((path + ".1").c_str());   // the SD card won't rename onto a file
        rename(path.c_str(), (path + ".1").c_str());
    }
    FILE* f = fopen(path.c_str(), "ab");
    if (!f) return;
    if (note_repeats_) fprintf(f, "  (%d more times)\n", note_repeats_);
    fprintf(f, "%8.1f  %s\n", (double)(be_.now_ms() - started_) / 1000.0, line.c_str());
    fclose(f);
    note_last_ = line;
    note_repeats_ = 0;
}

void Server::start_workers() {
    if (!workers_.empty()) return;
    for (int i = 0; i < kWorkers; i++) {
        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_setstacksize(&attr, kWorkerStack);
        pthread_t th;
        if (pthread_create(&th, &attr, [](void* p) -> void* {
                ((Server*)p)->worker();
                return nullptr;
            }, this) == 0)
            workers_.push_back(th);
        pthread_attr_destroy(&attr);
    }
}

void Server::worker() {
    be_.prompt_thread(true);
    for (;;) {
        std::pair<int, bool> c;
        {
            std::unique_lock<std::mutex> g(q_mu_);
            q_cv_.wait(g, [&] { return quit_ || !queue_.empty(); });
            if (queue_.empty()) return;   // quitting, and nothing left
            c = queue_.front();
            queue_.pop_front();
        }
        connection(c.first, c.second);
    }
}

bool Server::listen(const Config& cfg, std::string& err) {
    {
        std::lock_guard<std::mutex> g(cfg_mu_);
        cfg_ = cfg;
    }
    if (listen_fd_ >= 0) { close(listen_fd_); listen_fd_ = -1; }
    int fd = open_listener(cfg.port, cfg.lan, 8, err);
    if (fd < 0) return false;
    sockaddr_in a{};
    socklen_t len = sizeof a;
    getsockname(fd, (sockaddr*)&a, &len);
    port_ = ntohs(a.sin_port);
    listen_fd_ = fd;
    accept_health_[0] = oc::AcceptHealth();
    stop_ = false;
    return true;
}

int Server::open_listener(int port, bool any, int backlog, std::string& err) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) { err = "socket: " + std::string(strerror(errno)); return -1; }
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
    a.sin_addr.s_addr = htonl(any ? INADDR_ANY : INADDR_LOOPBACK);
    if (bind(fd, (sockaddr*)&a, sizeof a) != 0 || ::listen(fd, backlog) != 0) {
        int e = errno;
        err = "port " + std::to_string(port) + ": " + strerror(e);
        close(fd);
        errno = e;
        return -1;
    }
    return fd;
}

void Server::stop() { stop_ = true; }

bool Server::reload_config() {
    if (config_path_.empty()) return false;
    struct stat st;
    int64_t mt = stat(config_path_.c_str(), &st) == 0 ? (int64_t)st.st_mtime * 1000 + (int64_t)st.st_size : -2;
    if (mt == config_mtime_) return false;
    config_mtime_ = mt;
    Config c;
    bool on = config_load(config_path_, c);
    std::lock_guard<std::mutex> g(cfg_mu_);
    if (!on) { cfg_.token.clear(); return true; }
    bool moved = c.port != cfg_.port || c.lan != cfg_.lan;
    cfg_.token = c.token;
    cfg_.web_port = c.web_port;
    cfg_.web_open = c.web_open;
    cfg_.web_agent = c.web_agent;
    cfg_.frame_tap = c.frame_tap;
    if (moved) { cfg_.port = c.port; cfg_.lan = c.lan; }
    return moved;
}

// The Web UI's port: the app takes it when it opens (it asks, /v1/web/release,
// and the sysmodule keeps off it for a while), and it is free again when the
// app closes, which the sysmodule notices by trying every few seconds.
// Whether OpenCodeNX or its chat agent said within the last 90 s (they say
// it every minute) that it answers on that port, and still runs: opening the
// port then only fails, over and over.
bool Server::web_taken(int port, uint64_t now) {
    const std::string here = "http://127.0.0.1:" + std::to_string(port) + "/";
    uint64_t pid = 0;
    {
        std::lock_guard<std::mutex> g(agents_mu_);
        for (const auto& a : agents_)
            if (a.url == here && now - a.seen < 90000) {
                if (a.kind == "chat") pid = ~0ull;
                else pid = a.pid;
            }
    }
    if (!pid) return false;
    return pid == ~0ull ? be_.program_running(kChatAgent) : app_seen_ && pid == app_pid_;
}

void Server::web_step() {
    int want;
    {
        std::lock_guard<std::mutex> g(cfg_mu_);
        want = cfg_.token.empty() ? 0 : cfg_.web_port;
    }
    uint64_t t = real_ms();
    if (web_fd_ >= 0 && (web_release_ || want != web_bound_port_)) {
        close(web_fd_);
        web_fd_ = -1;
        note(web_release_ ? "port " + std::to_string(web_bound_port_) + ": given to the app"
                          : "port " + std::to_string(web_bound_port_) + ": closed (the settings changed)");
        web_bound_port_ = 0;
        web_bind_errno_ = -1;
        // A browser's spare connections to the sysmodule: closed, so its next
        // request opens one to the app.
        for (size_t i = 0; i < held_.size();)
            if (held_[i].web && !held_[i].closing) {
                close(held_[i].fd);
                held_.erase(held_.begin() + (long)i);
            } else i++;
    }
    if (web_release_ && web_reopening_) {   // the app takes it meanwhile
        web_reopening_ = false;
        web_reopen_at_ = 0;
    }
    web_release_ = false;
    // OpenCodeNX was closed for the overlay (/v1/agent/close) and the port
    // is the sysmodule's (or never was the app's): the chat agent answers.
    if (web_fd_ >= 0 && wake_after_close_.exchange(false)) {
        note("starting the chat agent in place of the OpenCodeNX that was closed");
        wake_agent();
    }
    if (web_fd_ >= 0 && t < live_until_ && t - live_checked_ >= 2000) {
        live_checked_ = t;
        if (take_live_note()) {
            live_until_ = 0;
            note("OpenCodeNX was ended in the middle of a task: starting the chat agent to carry it on");
            wake_agent();
        }
    }
    if (web_fd_ >= 0 || want <= 0 || t < web_held_until_ || t < web_reopen_at_) return;
    if (t - web_tried_ < 3000 && !(web_reopening_ && web_tried_ < web_reopen_at_)) return;
    web_tried_ = t;
    if (web_taken(want, t)) return;
    std::string err;
    int fd = open_listener(want, true, 16, err);
    if (fd < 0) {
        int e = errno;   // the app has it
        if (e != web_bind_errno_)
            note("port " + std::to_string(want) + ": not free yet (" + strerror(e) + "), trying every 3 s");
        web_bind_errno_ = e;
        return;
    }
    web_bound_port_ = want;
    web_bind_errno_ = 0;
    web_fd_ = fd;
    if (web_reopening_) {   // after it stopped working: nothing else changed
        web_reopening_ = false;
        note("web port: open again");
        return;
    }
    accept_health_[1] = oc::AcceptHealth();
    live_until_ = t + 60000;
    live_checked_ = 0;
    note("port " + std::to_string(want) + ": answering while OpenCodeNX is closed");
    // Whoever said it was on this port is gone (an app that closed without
    // saying so): the overlay shouldn't keep asking it for sessions.
    {
        const std::string here = "http://127.0.0.1:" + std::to_string(want) + "/";
        std::lock_guard<std::mutex> g(agents_mu_);
        agents_.erase(std::remove_if(agents_.begin(), agents_.end(), [&](const Agent& ag) { return ag.url == here; }), agents_.end());
    }
    // OpenCodeNX closed in the middle of a task (it wrote resume.json): the
    // chat agent carries it on, if it's on and there's room for it.
    struct stat st;
    if (wake_after_close_.exchange(false)) {
        note("starting the chat agent in place of the OpenCodeNX that was closed");
        wake_agent();
    } else if (stat((data_dir_ + "/resume.json").c_str(), &st) == 0) {
        note("a task was running when OpenCodeNX closed: starting the chat agent to carry it on");
        wake_agent();
    }
}

// OpenCodeNX and the chat agent note the turns they run as they go
// (Engine::note_working). When that note's process is gone, or the console
// went off since, it becomes resume.json, as a clean exit leaves it. A task
// that already took the console down after it was carried on waits for
// OpenCodeNX to open instead.
bool Server::take_live_note() {
    std::string live = data_dir_ + "/resume-live.json", path = data_dir_ + "/resume.json", text;
    struct stat st;
    if (stat(live.c_str(), &st) != 0 || stat(path.c_str(), &st) == 0) return false;
    if (FILE* f = fopen(live.c_str(), "rb")) {
        char b[1024];
        size_t n;
        while ((n = fread(b, 1, sizeof b, f)) > 0 && text.size() < 16384) text.append(b, n);
        fclose(f);
    }
    Json j;
    if (!Json::parse(text, j) || !j["pid"].is_number()) return false;
    if ((uint64_t)j["up"].number(0) * 1000 > be_.uptime_ms()) {   // the console was off, or crashed
        for (const auto& id : j["sessions"].elements())
            if (j["tries"][id.str()].integer(0) > 0) return false;
    } else {
        uint64_t pid = (uint64_t)j["pid"].number(0);
        if (!pid || be_.process_alive(pid)) return false;
    }
    return rename(live.c_str(), path.c_str()) == 0;
}

// The picker lists the users left to right and keeps the cursor where it
// was: all the way left, then right to the one wanted, then A. Tried three
// times at most, each after the picker has been up for a moment; done once
// it closes.
void Server::through(bool to_overlay) {
    std::unique_lock<std::mutex> g(ovl_mu_);
    through_last_ = be_.now_ms();
    through_ = !to_overlay;
    // An overlay that said nothing for 5 s is closed (or an older one).
    if (!ovl_state_ || through_last_ - ovl_seen_ > 5000) return;
    int want = to_overlay ? 1 : 2;
    if (ovl_state_ == want) return;
    if (!ovl_cv_.wait_for(g, std::chrono::milliseconds(2000), [&] { return ovl_state_ == want || ovl_state_ == 0; }))
        ovl_state_ = 0;   // it didn't answer: not waited for again until it says something
}

bool Server::close_app(std::string& err) {
    std::unique_lock<std::mutex> one(close_mu_, std::try_to_lock);
    if (!one.owns_lock()) { err = "it is closing already"; return false; }
    uint64_t prog = 0, pid = 0;
    if (!be_.running(prog, pid, err)) return false;
    if (!prog) { err = "no game or app is running"; return false; }
    auto gone = [&](int ms) {
        for (;; ms -= 250) {
            uint64_t p = 0, id = 0;
            std::string e;
            if (be_.running(p, id, e) && id != pid) return true;
            if (ms <= 0 || stop_) return false;
            be_.sleep_ms(250);
        }
    };
    auto press = [&](const char* button, int wait_ms) {
        Json steps = Json::array(), rep;
        steps.push_back(Json::object().set("press", button));
        steps.push_back(Json::object().set("wait", wait_ms));
        through(false);
        bool ok = input_.run(steps, rep, err, {kCloseUser});
        controlled();
        return ok;
    };
    struct Unplug {
        Input& in;
        ~Unplug() { in.done(kCloseUser, true); }
    } unplug{input_};
    note("closing " + tid(prog) + " from the HOME menu");
    // When the console doesn't say what is on the screen, the first HOME may
    // have brought the app back from behind the HOME menu: a second try then
    // starts from it.
    // The same when what it says stays as it was through two presses of HOME.
    int same = 0;
    for (int tries = 0; tries < 2; tries++) {
        // On the HOME menu with the cursor on the app. HOME gets there from
        // the app; from the menu it goes back to the app first.
        bool there = false;
        bool knows = false;
        for (int i = 0; i < 5 && !there; i++) {
            int front = same < 2 ? be_.app_front(prog) : -1;
            knows = front >= 0;
            if (!press("HOME", 1800)) return false;
            if (gone(0)) return true;
            int after = knows ? be_.app_front(prog) : -1;
            same = knows && after == front ? same + 1 : knows ? 0 : same;
            there = !knows || (front == 1 && after == 0);
        }
        if (!there) {
            err = "HOME didn't bring up the HOME menu";
            return false;
        }
        // X: "Close the software?", with the cursor on Close.
        if (!press("X", 1200) || !press("A", 0)) return false;
        if (gone(knows || tries ? 20000 : 8000)) return true;
        if (!press("B", 600)) return false;   // a question that stayed on the screen
        if (knows) break;
    }
    err = "it is still open: the HOME menu didn't close it";
    return false;
}

void Server::close_stuck(uint64_t pid) {
    if (close_busy_.exchange(true)) return;   // on its way
    if (close_th_on_) pthread_join(close_th_, nullptr);
    struct Arg { Server* s; uint64_t pid; };
    Arg* a = new Arg{this, pid};
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 32 * 1024);
    close_th_on_ = pthread_create(&close_th_, &attr, [](void* p) -> void* {
        Arg a = *(Arg*)p;
        delete (Arg*)p;
        std::string err;
        if (!a.s->close_app(err)) {
            a.s->note("OpenCodeNX didn't close from the HOME menu (" + err + "): its process is ended");
            if (!a.s->be_.process_stop(a.pid, err)) a.s->note("it didn't end: " + err);
        }
        a.s->close_busy_ = false;
        return nullptr;
    }, a) == 0;
    pthread_attr_destroy(&attr);
    if (!close_th_on_) {
        delete a;
        close_busy_ = false;
    }
}

void Server::through_step() {
    std::lock_guard<std::mutex> g(ovl_mu_);
    if (!through_ || be_.now_ms() - through_last_ < 2000 || input_.busy() || input_.live_held()) return;
    through_ = false;
}

void Server::pick_step() {
    Pick p;
    {
        std::lock_guard<std::mutex> g(pick_mu_);
        if (!pick_.until) return;
        p = pick_;
    }
    auto save = [&](bool done) {
        std::lock_guard<std::mutex> g(pick_mu_);
        if (pick_.until != p.until) return;   // armed again meanwhile
        pick_ = done ? Pick() : p;
        if (done && p.tries) input_.done(kPickUser, true);
    };
    uint64_t now = be_.now_ms();
    if (!be_.program_running(kPlayerSelect)) {
        if (p.seen || now > p.until) save(true);   // picked, or the game didn't ask
        return;
    }
    if (!p.seen) {
        p.seen = now;
        save(false);
        return;
    }
    if (now - p.seen < 1500 || now < p.next) return;
    if (p.tries >= 3) {
        save(true);
        return;
    }
    Json steps = Json::array();
    for (int i = 0; i < p.count; i++) steps.push_back(Json::object().set("press", "LEFT"));
    for (int i = 0; i < p.target; i++) steps.push_back(Json::object().set("press", "RIGHT"));
    steps.push_back(Json::object().set("press", "A"));
    Json report;
    std::string err;
    input_.run(steps, report, err, {kPickUser});
    controlled();
    p.tries++;
    p.next = be_.now_ms() + 2500;
    save(false);
}

// The dot on the screen follows what controls or watches the console: on
// (or a colour up) at once, down or off once what held it has been gone
// for a while (kDotInputMs, kDotHoldMs); its layer goes back after
// kDotReleaseMs off, and is made again when the display may have lost it.
void Server::dot_step() {
    uint64_t now = be_.now_ms();
    Dot want = input_.busy() || be_.pad_attached() || now < ctl_until_ ? Dot::controlled
               : live_video_open_ > 0 || now < look_until_            ? Dot::watched
                                                                     : Dot::off;
    Dot cur = (Dot)dot_.load();
    if (want == Dot::off && cur == Dot::off) {
        if (dot_layer_ && now - dot_off_since_ >= kDotReleaseMs) {
            be_.dot_close();
            dot_layer_ = false;
        }
        return;
    }
    if (now < dot_retry_) return;
    if (dot_layer_ && want != Dot::off && (dot_stale_ || (dot_early_ && now - dot_made_ >= kDotRemakeMs))) {
        be_.dot_close();
        dot_layer_ = false;
    } else if (want == cur && now - dot_drawn_ < kDotAgainMs) {
        return;
    }
    std::string err;
    if (be_.dot(want, err)) {
        dot_ = (int)want;
        dot_drawn_ = now;
        if (want == Dot::off) {
            dot_off_since_ = now;
        } else if (!dot_layer_) {
            dot_layer_ = true;
            dot_made_ = now;
            dot_early_ = be_.uptime_ms() < kDotBootMs;
            dot_stale_ = false;
            std::string info = be_.dot_info();
            if (info != dot_info_) note("the dot on the screen: " + info);
            dot_info_ = info;
        }
        std::lock_guard<std::mutex> g(dot_mu_);
        dot_err_.clear();
        return;
    }
    // It couldn't show (the screen's services, or the memory for its
    // layer): off, and tried again later.
    be_.dot_close();
    dot_layer_ = false;
    dot_ = (int)Dot::off;
    dot_retry_ = now + kDotRetryMs;
    bool again;
    {
        std::lock_guard<std::mutex> g(dot_mu_);
        again = dot_err_ == err;
        dot_err_ = err;
    }
    if (!again) note("the dot on the screen: " + err);
}

void Server::serve() {
    bool first = workers_.empty();
    start_workers();
    if (first) note_heap(true);
    uint64_t checked = real_ms();
    std::vector<pollfd> p;
    auto dispatch = [&](int fd, bool web) {
        conns_++;
        if (workers_.empty()) {
            connection(fd, web);   // no thread could start: serve it here
            return;
        }
        {
            std::lock_guard<std::mutex> g(q_mu_);
            queue_.push_back({fd, web});
        }
        q_cv_.notify_one();
    };
    // A slow pass of this loop (nothing is accepted meanwhile) goes in the
    // log with the step that took the time.
    uint64_t pass_t = real_ms();
    const char* slow_step = nullptr;
    uint64_t slow_ms = 0;
    auto timed = [&](const char* name, uint64_t t) {
        uint64_t d = real_ms() - t;
        if (d > slow_ms) { slow_ms = d; slow_step = name; }
    };
    while (!stop_ && !relisten_) {
        {
            uint64_t now = real_ms();
            if (now - pass_t > 5000)
                note("main loop: a pass took " + std::to_string((now - pass_t) / 1000) + " s (the slowest step: " +
                     (slow_step ? slow_step : "?") + ", " + std::to_string(slow_ms / 1000) + " s)");
            pass_t = now;
            slow_step = nullptr;
            slow_ms = 0;
        }
        uint64_t t = real_ms();
        web_step();
        timed("taking the web port", t);
        // The control port, closed after every accept() on it failed: open
        // again once its wait is over.
        if (listen_fd_ < 0 && real_ms() >= ctl_reopen_at_) {
            bool lan;
            {
                std::lock_guard<std::mutex> g(cfg_mu_);
                lan = cfg_.lan;
            }
            std::string err;
            int fd = open_listener(port_, lan, 8, err);
            if (fd >= 0) {
                listen_fd_ = fd;
                ctl_reopen_errno_ = 0;
                note("control port: open again");
            } else {
                int e = errno, delay = accept_health_[0].reopen_delay_ms();
                if (e != ctl_reopen_errno_)
                    note("control port: can't open it again (" + err + "), trying again in " + std::to_string(delay ? delay / 1000 : 1) + " s and later");
                ctl_reopen_errno_ = e;
                ctl_reopen_at_ = real_ms() + (uint64_t)(delay ? delay : 1000);
            }
        }
        {
            std::lock_guard<std::mutex> g(closing_mu_);
            for (int fd : closing_in_) held_.push_back({fd, false, true, real_ms()});
            closing_in_.clear();
        }
        int wfd = web_fd_;
        p.clear();
        bool ports_web[2];
        if (listen_fd_ >= 0) {
            ports_web[p.size()] = false;
            p.push_back({listen_fd_, POLLIN, 0});
        }
        if (wfd >= 0) {
            ports_web[p.size()] = true;
            p.push_back({wfd, POLLIN, 0});
        }
        size_t base = p.size();
        for (auto& h : held_) p.push_back({h.fd, POLLIN, 0});
        t = real_ms();
        int r = 0;
        if (p.empty()) nap(200);   // nothing to wait on (both ports closed a moment)
        else r = poll(p.data(), p.size(), 200);
        timed("waiting for connections", t);
        t = real_ms();
        pick_step();
        timed("answering the user picker", t);
        t = real_ms();
        dot_step();
        timed("showing the dot on the screen", t);
        t = real_ms();
        if (!memory_step()) break;
        timed("checking the system's memory", t);
        t = real_ms();
        input_.settle();
        through_step();
        timed("letting go of the virtual controller", t);
        if (!config_path_.empty() && real_ms() - checked > 2000) {
            checked = real_ms();
            if (reload_config()) { relisten_ = true; break; }
            std::lock_guard<std::mutex> g(cfg_mu_);
            if (cfg_.token.empty()) { relisten_ = true; break; }
        }
        uint64_t now = real_ms();
        // The connections kept here: a request starting goes to a worker; an
        // answered one is read until the browser closes it.
        std::vector<Held> keep;
        for (size_t i = 0; i < held_.size(); i++) {
            Held h = held_[i];
            short ev = r > 0 ? p[base + i].revents : 0;
            if (h.closing) {
                bool done = now - h.since > kDrainMs;
                if (!done && ev) {
                    char scratch[2048];
                    if (recv(h.fd, scratch, sizeof scratch, 0) <= 0) done = true;
                }
                if (done) close(h.fd);
                else keep.push_back(h);
            } else if (ev & POLLIN) {
                dispatch(h.fd, h.web);
            } else if ((ev & (POLLHUP | POLLERR | POLLNVAL)) || now - h.since > kIdleMs) {
                close(h.fd);
            } else {
                keep.push_back(h);
            }
        }
        held_.swap(keep);
        if (r <= 0) continue;
        for (size_t k = 0; k < base; k++) {
            if (!(p[k].revents & POLLIN)) continue;
            bool web = ports_web[k];
            const char* name = web ? "web" : "control";
            oc::AcceptHealth& health = accept_health_[web ? 1 : 0];
            sockaddr_in peer{};
            socklen_t len = sizeof peer;
            int fd = be_.accept_conn(p[k].fd, (sockaddr*)&peer, &len);
            if (fd < 0) {
                int e = errno;
                oc::AcceptHealth::Act act = health.fail(e);
                if (act == oc::AcceptHealth::kRetry) {
                    if (health.fails == 1) note(std::string(name) + " port: a connection failed (" + strerror(e) + ")");
                    continue;
                }
                if (act == oc::AcceptHealth::kWait) {
                    if (health.fails == 1 || health.fails == 10 || health.fails == 100 || health.fails % 1000 == 0)
                        note(std::string(name) + " port: couldn't accept a connection (" + strerror(e) + "), " +
                             std::to_string(health.fails) + " in a row: out of sockets, it waits");
                    nap(50);   // the connection waits in the backlog
                    continue;
                }
                // Every accept() fails: the console's network went down or
                // came back (sleep, Wi-Fi) and the socket was aborted. It is
                // made again (accept_health.hpp).
                int fails = health.fails;
                int delay = health.reopen_delay_ms();
                dot_stale_ = true;
                note(std::string(name) + " port: every connection fails (" + strerror(e) + ", " + std::to_string(fails) +
                     " in a row; the network went down or came back?), so it is opened again" +
                     (delay ? " in " + std::to_string(delay / 1000) + " s" : ""));
                if (web) {
                    close(web_fd_);
                    web_fd_ = -1;
                    web_bound_port_ = 0;
                    web_reopening_ = true;
                    web_reopen_at_ = real_ms() + (uint64_t)delay;
                } else {
                    close(listen_fd_);
                    listen_fd_ = -1;
                    ctl_reopen_at_ = real_ms() + (uint64_t)delay;
                }
                continue;
            }
            if (uint64_t failed = health.accepted())
                note(std::string(name) + " port: connections come in again (" + std::to_string(failed) + " had failed)");
            bool lan;
            {
                std::lock_guard<std::mutex> g(cfg_mu_);
                lan = cfg_.lan || web;   // the Web UI's port is for the local network
            }
            uint32_t ip = ntohl(peer.sin_addr.s_addr);
            size_t busy = held_.size() + (size_t)conns_.load();
            if (busy >= 2 * kMaxHeld) {
                close(fd);
                continue;
            }
            // 0.0.0.0: a peer this console doesn't name (a connection from
            // this console itself; none comes from that address on a network).
            bool here = (ip >> 24) == 127 || ip == 0;
            char who[24];
            snprintf(who, sizeof who, "%u.%u.%u.%u", ip >> 24, (ip >> 16) & 255, (ip >> 8) & 255, ip & 255);
            const char* port_name = web ? "web" : "control";
            if (!here && (!private_addr(ip) || !lan)) {
                note(std::string(port_name) + " port: refused " + who + (lan ? ": not on the local network" : ": the local network is off"));
                reject(fd, 403);
                continue;
            }
            if (busy >= kMaxHeld) {
                note(std::string(port_name) + " port: busy, " + std::to_string(busy) + " connections open, answered " + who + " with 503");
                reject(fd, 503);
                continue;
            }
            if (!web && ctl_logged_ < kCtlLogFirst) {
                ctl_logged_++;
                note(std::string("control port: connection from ") + who);
            }
            held_.push_back({fd, web, false, now});
        }
    }
    if (web_fd_ >= 0) {
        close(web_fd_);
        web_fd_ = -1;
        web_bound_port_ = 0;
    }
    // Spare connections: closed. Answered ones are read a little longer by
    // the next serve(), or closed with the server.
    std::vector<Held> keep;
    for (auto& h : held_)
        if (h.closing) keep.push_back(h);
        else close(h.fd);
    held_.swap(keep);
}

void Server::run(const std::string& config_path) {
    config_path_ = config_path;
    note(std::string("started, version ") + kVersion + ", build " + kBuild);
    if (!start_note_.empty()) note(start_note_);
    if (!boot_guard() || !memory_step()) return;   // its memory goes back to the system
    reason_file("stopped.txt", "");
    while (!stop_) {
        if (!memory_step()) return;   // also while it waits for its settings
        relisten_ = false;
        config_mtime_ = -1;
        reload_config();
        Config c;
        {
            std::lock_guard<std::mutex> g(cfg_mu_);
            c = cfg_;
        }
        if (c.token.empty()) {
            if (listen_fd_ >= 0) { close(listen_fd_); listen_fd_ = -1; }
            input_.release();
            note("off: " + config_path + " is missing, turned off or has no token");
            nap(1000);
            continue;
        }
        if (c.port <= 0) c.port = kDefaultPort;
        std::string err;
        if (!listen(c, err)) {
            note("can't listen: " + err + " (trying again every 3 s)");
            nap(3000);
            continue;
        }
        note("listening on port " + std::to_string(port_) + (c.lan ? " (local network too)" : ""));
        serve();
    }
}

bool Server::authorized(const std::string& auth, const std::string& query) {
    std::string tok;
    {
        std::lock_guard<std::mutex> g(cfg_mu_);
        tok = cfg_.token;
    }
    if (tok.empty()) return false;
    std::string given;
    if (auth.compare(0, 7, "Bearer ") == 0) given = auth.substr(7);
    else given = query_get(query, "token");
    if (given.size() != tok.size()) return false;
    unsigned char d = 0;
    for (size_t i = 0; i < tok.size(); i++) d |= (unsigned char)(given[i] ^ tok[i]);
    return d == 0;
}

void Server::connection(int fd, bool web_port) {
    std::string req;
    char buf[4096];
    size_t head_end = std::string::npos;
    uint64_t t0 = real_ms();
    auto readsome = [&]() {
        pollfd p{fd, POLLIN, 0};
        // Short waits: each poll holds one of the few network sessions.
        if (poll(&p, 1, 100) <= 0) return real_ms() - t0 < 15000;
        ssize_t n = recv(fd, buf, sizeof buf, 0);
        if (n <= 0) return false;
        req.append(buf, (size_t)n);
        return true;
    };
    while ((head_end = req.find("\r\n\r\n")) == std::string::npos && req.size() < 16384)
        if (!readsome()) break;
    if (req.empty()) {   // the browser closed a connection it didn't use
        if (!web_port && ctl_answered_ < kCtlLogFirst) {
            ctl_answered_++;
            note("control port: a connection closed or waited 15 s without a request");
        }
        close(fd);
        conns_--;
        return;
    }
    int status = 400;
    std::string type = "application/json", out;
    std::string method, path;
    if (head_end != std::string::npos) {
        std::string head = req.substr(0, head_end);
        size_t sp1 = head.find(' '), sp2 = head.find(' ', sp1 + 1);
        method = head.substr(0, sp1);
        std::string target = sp1 == std::string::npos ? "" : head.substr(sp1 + 1, sp2 - sp1 - 1);
        path = target.substr(0, target.find('?'));
        std::string query = target.find('?') == std::string::npos ? "" : target.substr(target.find('?') + 1);
        std::string auth, upgrade, ws_key;
        size_t clen = 0;
        size_t i = head.find("\r\n");
        while (i != std::string::npos && i < head.size()) {
            size_t e = head.find("\r\n", i + 2);
            std::string line = head.substr(i + 2, (e == std::string::npos ? head.size() : e) - i - 2);
            size_t colon = line.find(':');
            if (colon != std::string::npos) {
                std::string k = line.substr(0, colon), v = line.substr(colon + 1);
                while (!v.empty() && v[0] == ' ') v.erase(0, 1);
                for (auto& c : k) c = (char)tolower((unsigned char)c);
                if (k == "content-length") clen = (size_t)strtoull(v.c_str(), nullptr, 10);
                else if (k == "authorization") auth = v;
                else if (k == "upgrade") upgrade = v;
                else if (k == "sec-websocket-key") ws_key = v;
            }
            i = e;
        }
        // The live controller and picture (ctl_live.cpp): WebSockets that
        // keep this thread until the browser leaves.
        std::string live_path = web_port ? (path.compare(0, 12, "/console/v1/") == 0 ? "/v1/" + path.substr(12) : "") : path;
        bool live_route = live_path == "/v1/live" || live_path == "/v1/live/video";
        std::string lower_up = upgrade;
        for (auto& c : lower_up) c = (char)tolower((unsigned char)c);
        auto allowed_here = [&] {
            if (!web_port) return authorized(auth, query);
            bool open;
            {
                std::lock_guard<std::mutex> g(cfg_mu_);
                open = cfg_.web_open;
            }
            std::string token = auth.compare(0, 7, "Bearer ") == 0 ? auth.substr(7) : query_get(query, "password");
            return open || device_allowed(token);
        };
        if (live_route && method == "GET" && lower_up == "websocket" && !ws_key.empty() && allowed_here()) {
            live(fd, ws_key, live_path == "/v1/live/video", query);
            done_with(fd);
            conns_--;
            note_heap(false);
            return;
        }
        // The report for help goes out from the SD card, a piece at a time.
        if (live_path == "/v1/report.zip" && method == "GET" && allowed_here()) {
            send_report(fd);
            done_with(fd);
            conns_--;
            note_heap(false);
            return;
        }
        // A screenshot goes out from its own buffer: however little of the
        // heap is free.
        if (live_path == "/v1/screen.jpg" && method == "GET" && allowed_here()) {
            send_screen(fd, query);
            done_with(fd);
            conns_--;
            note_heap(false);
            return;
        }
        size_t hsize = 0, hfree = 0, hpeak = 0;
        bool known = be_.heap(hsize, hfree, hpeak);
        if (clen > kMaxBody) {
            status = 413;
            out = "{\"ok\":false,\"error\":\"the body is over 512 KB\"}";
        } else if (known && hfree < kMinFree + clen) {
            status = 503;
            out = "{\"ok\":false,\"error\":\"the sysmodule is short of memory right now (" + std::to_string(hfree / 1024) +
                  " KB free); try again in a moment\"}";
        } else {
            req.reserve(head_end + 4 + clen);
            while (req.size() - head_end - 4 < clen)
                if (!readsome()) break;
            // The body is read where it is, not copied.
            std::string_view body(req.data() + head_end + 4, std::min(clen, req.size() - head_end - 4));
            if (web_port) {
                web(method, path, query, body, auth, status, type, out);
            } else if (path == "/v1/ping") {
                Json j = Json::object();
                j["ok"] = true;
                j["name"] = "OpenCodeNX";
                j["version"] = kVersion;
                j["build"] = kBuild;
                status = 200;
                out = j.dump();
            } else if (!authorized(auth, query)) {
                status = 401;
                out = "{\"ok\":false,\"error\":\"a token is needed (Authorization: Bearer ...)\"}";
            } else {
                handle(method, path, query, body, status, type, out);
            }
        }
    }
    std::string resp = "HTTP/1.1 " + std::to_string(status) + " " + status_text(status) +
                       "\r\nContent-Type: " + type + "\r\nContent-Length: " + std::to_string(out.size()) +
                       "\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n";
    bool sent = send_all(fd, resp.data(), resp.size()) && send_all(fd, out.data(), out.size());
    if (web_port ? (status != 200 || path == "/" || !sent) : (status != 200 || !sent || ctl_answered_ < kCtlLogFirst)) {
        if (!web_port) ctl_answered_++;
        note(std::string(web_port ? "" : "control port: ") + (method.empty() ? std::string("(no request)") : method + " " + path) + ": " +
             std::to_string(status) + (sent ? "" : web_port ? ", the browser left before the answer was sent" : ", the answer couldn't be sent"));
    }
    done_with(fd);
    conns_--;
    note_heap(false);
}

Json Server::status_json() {
    Json res = be_.info();
    res["version"] = kVersion;
    res["build"] = kBuild;
    res["uptime_s"] = (double)((be_.now_ms() - started_) / 1000);
    uint64_t prog = 0, pid = 0;
    std::string e;
    if (be_.running(prog, pid, e) && prog) {
        Json app = Json::object();
        app["program_id"] = tid(prog);
        app["pid"] = (double)pid;
        std::vector<AppInfo> apps;
        if (be_.apps(apps, e))
            for (auto& a : apps)
                if (a.id == prog) { app["name"] = a.name; app["version"] = a.version; }
        ProcInfo p;
        if (be_.process(p, e)) app["build_id"] = build_id_hex(p);
        res["app"] = app;
    } else res["app"] = nullptr;
    res["controller"] = be_.pad_attached();
    std::string users = input_.users();
    if (!users.empty()) res["controller_for"] = users;
    res["search"] = search_.state();
    res["dot"] = dot_name((Dot)dot_.load());
    std::lock_guard<std::mutex> g(dot_mu_);
    if (!dot_err_.empty()) res["dot_error"] = dot_err_;
    return res;
}

std::string Server::report_info() {
    std::string t = std::string("Sysmodule: OpenCodeNX's, version ") + kVersion + ", build " + kBuild + ", running for " +
                    std::to_string((be_.now_ms() - started_) / 1000) + " s\n";
    t += "The console has been on for " + std::to_string(be_.uptime_ms() / 60000) + " min\n";
    std::string st = agent_state();
    t += "Chat agent: " + std::string(be_.program_running(kChatAgent) ? "running" : "not running") + (st.empty() ? "" : " (" + st + ")") + "\n";
    size_t hsize = 0, hfree = 0, hpeak = 0;
    if (be_.heap(hsize, hfree, hpeak))
        t += "Sysmodule heap: " + std::to_string((hsize - hfree) / 1024) + " KB of " + std::to_string(hsize / 1024) + " KB in use, " +
             std::to_string(hpeak / 1024) + " KB at most\n";
    uint64_t sys_free = 0;
    if (be_.system_memory(sys_free)) t += "System pool: " + std::to_string(sys_free / 1024) + " KB free\n";
    Backend::Limits lim;
    if (be_.system_limits(lim))
        t += "Left in the System resource limit: " + std::to_string(lim.threads) + " threads, " + std::to_string(lim.events) +
             " events, " + std::to_string(lim.sessions) + " sessions\n";
    std::string mods = sysmodules_text();
    if (!mods.empty()) t += "Sysmodules: " + mods + "\n";
    t += "\nSysmodule status (GET /v1/status):\n" + status_json().dump(2) + "\n";
    return t;
}

// One flat colour from edge to edge: each block of the picture is coded as
// the one before it, so its bytes repeat.
bool jpeg_is_flat(const char* p, size_t n) {
    constexpr size_t kPart = 256, kLongest = 64;
    if (n < 16 * (kPart + kLongest)) return false;
    for (int part = 2; part < 8; part++) {
        const char* a = p + n / 8 * (size_t)part;
        bool repeats = false;
        for (size_t step = 1; step <= kLongest && !repeats; step++) repeats = memcmp(a, a + step, kPart) == 0;
        if (!repeats) return false;
    }
    return true;
}

bool take_picture(Backend& be, char* buf, size_t cap, size_t& n, bool overlays, bool look, std::string& err) {
    bool ok = be.screen_jpeg(buf, cap, n, overlays, err);
    if (ok && (!look || !jpeg_is_flat(buf, n))) return true;
    size_t other = 0;
    std::string e2;
    if (be.screen_jpeg(buf, cap, other, !overlays, e2) && (!ok || !jpeg_is_flat(buf, other))) {
        n = other;
        return true;
    }
    // The screen is that colour: its picture was written over.
    if (ok) return be.screen_jpeg(buf, cap, n, overlays, err);
    if (err.find("2206-0112") != std::string::npos)
        err += ": the console gives no picture of this screen. Its own error messages do that, and a screen that is just changing: "
               "try again in a moment, then press A or HOME to get past a message";
    return false;
}

void Server::send_screen(int fd, const std::string& query) {
    looked();
    std::string err;
    size_t n = 0;
    PictureBuffer pic(false, 15000);
    if (!pic) err = "another picture of the screen is still on its way; try again in a moment";
    else if (take_picture(be_, pic.data(), PictureBuffer::kSize, n, query_get(query, "overlays") == "1", true, err)) err.clear();
    int status = err.empty() ? 200 : 503;
    std::string body;
    if (!err.empty()) {
        Json j = Json::object();
        j["ok"] = false;
        j["error"] = err;
        body = j.dump();
        n = body.size();
    }
    std::string head = "HTTP/1.1 " + std::to_string(status) + " " + status_text(status) + "\r\nContent-Type: " +
                       (err.empty() ? "image/jpeg" : "application/json") + "\r\nContent-Length: " + std::to_string(n) +
                       "\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n";
    bool sent = send_all(fd, head.data(), head.size()) && send_all(fd, err.empty() ? pic.data() : body.data(), n);
    if (!err.empty()) note("screenshot: " + err);
    else if (!sent) note("screenshot: it couldn't be sent (" + std::to_string(n / 1024) + " KB)");
}

void Server::send_report(int fd) {
    std::lock_guard<std::mutex> g(report_mu_);
    auto fail = [&](int code, const std::string& why) {
        Json j = Json::object();
        j["ok"] = false;
        j["error"] = why;
        std::string body = j.dump();
        std::string head = "HTTP/1.1 " + std::to_string(code) + " " + status_text(code) + "\r\nContent-Type: application/json\r\nContent-Length: " +
                           std::to_string(body.size()) + "\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n";
        send_all(fd, head.data(), head.size()) && send_all(fd, body.data(), body.size());
        note("report: " + why);
    };
    // Making it takes about 64 KB (a 16 KB piece, the file lists and the
    // files' buffers): kept clear of the margin, like the other requests.
    size_t hsize = 0, hfree = 0, hpeak = 0;
    if (be_.heap(hsize, hfree, hpeak) && hfree < kMinFree + 96 * 1024)
        return fail(503, "the sysmodule is short of memory right now (" + std::to_string(hfree / 1024) + " KB free); try again in a moment");
    oc::report::Options o;
    o.data_dir = data_dir_;
    o.sd_root = sd_root_;
    o.out = data_dir_ + "/logs/report.zip";
    o.made_by = std::string("the sysmodule (the app was closed), OpenCodeNX ") + kBuild;
    int64_t now = (int64_t)time(nullptr);
    o.now = now > 946684800 ? now : 0;
    o.info = report_info();
    std::vector<AppInfo> apps;
    bool listed = false;
    o.name_of = [&](const std::string& id) {
        std::string e;
        if (!listed) listed = be_.apps(apps, e) || true;
        for (const auto& a : apps)
            if (tid(a.id) == id) return a.name;
        return std::string();
    };
    oc::report::Result r = oc::report::write(o);
    FILE* f = r.ok ? fopen(o.out.c_str(), "rb") : nullptr;
    if (!f) return fail(500, r.ok ? std::string("the report couldn't be read back") : r.error);
    std::string head = "HTTP/1.1 200 OK\r\nContent-Type: application/zip\r\nContent-Length: " + std::to_string(r.size) +
                       "\r\nContent-Disposition: attachment; filename=\"" + oc::report::download_name(o.now) +
                       "\"\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n";
    bool sent = send_all(fd, head.data(), head.size());
    char buf[8192];
    size_t n;
    while (sent && (n = fread(buf, 1, sizeof buf, f)) > 0) sent = send_all(fd, buf, n);
    fclose(f);
    note("report: " + std::to_string(r.files.size()) + " files, " + std::to_string(r.size / 1024) + " KB" +
         (sent ? "" : ", the browser left before it was all sent"));
}

void Server::note_heap(bool start) {
    size_t size = 0, free = 0, peak = 0;
    if (!be_.heap(size, free, peak)) return;
    size_t logged = heap_logged_;
    if (!start && peak < logged + 64 * 1024) return;
    if (!heap_logged_.compare_exchange_strong(logged, peak)) return;
    note("memory: " + std::to_string((size - free) / 1024) + " KB of the heap's " + std::to_string(size / 1024) +
         " KB in use" + (start ? "" : ", " + std::to_string(peak / 1024) + " KB at most so far"));
}

bool Server::proc(ProcInfo& p, std::string& err) { return be_.process(p, err); }

// The browsers the app allowed: devices.json keeps a SHA-256 of each token.
bool Server::device_allowed(const std::string& token) {
    if (token.size() != 48) return false;
    std::string path = data_dir_ + "/devices.json";
    struct stat st;
    int64_t mt = stat(path.c_str(), &st) == 0 ? (int64_t)st.st_mtime * 1000 + (int64_t)st.st_size : -2;
    std::lock_guard<std::mutex> g(dev_mu_);
    if (mt != dev_mtime_) {
        dev_mtime_ = mt;
        dev_hashes_.clear();
        std::string text;
        if (FILE* f = fopen(path.c_str(), "rb")) {
            char buf[2048];
            size_t n;
            while ((n = fread(buf, 1, sizeof buf, f)) > 0 && text.size() < (1u << 20)) text.append(buf, n);
            fclose(f);
        }
        Json j;
        if (Json::parse(text, j) && j.is_array())
            for (size_t i = 0; i < j.size(); i++) {
                std::string h = j[i]["token_sha256"].str();
                if (h.size() == 64) dev_hashes_.push_back(h);
            }
    }
    std::string h = sha256_hex(token);
    for (const auto& x : dev_hashes_)
        if (x == h) return true;
    return false;
}

namespace {
// Something listens on this port of the console itself.
bool local_port_open(int port) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return false;
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = htons((uint16_t)port);
    int fl = fcntl(fd, F_GETFL, 0);
    fcntl(fd, F_SETFL, fl | O_NONBLOCK);
    bool ok = connect(fd, (struct sockaddr*)&a, sizeof a) == 0;
    if (!ok && errno == EINPROGRESS) {
        struct pollfd p = {fd, POLLOUT, 0};
        int err = 0;
        socklen_t len = sizeof err;
        ok = poll(&p, 1, 300) == 1 && getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len) == 0 && err == 0;
    }
    close(fd);
    return ok;
}
}  // namespace

namespace {
// A POST to a port of the console itself; true on a 200.
bool local_post(int port, const std::string& path, const std::string& body, const std::string& token) {
    if (port <= 0) return false;
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return false;
    struct timeval tv = {2, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = htons((uint16_t)port);
    bool ok = false;
    if (connect(fd, (struct sockaddr*)&a, sizeof a) == 0) {
        std::string rq = "POST " + path + " HTTP/1.1\r\nHost: 127.0.0.1\r\nAuthorization: Bearer " + token +
                         "\r\nContent-Type: application/json\r\nContent-Length: " + std::to_string(body.size()) +
                         "\r\nConnection: close\r\n\r\n" + body;
        if (send(fd, rq.data(), rq.size(), MSG_NOSIGNAL) == (ssize_t)rq.size()) {
            char buf[64];
            ssize_t n = recv(fd, buf, sizeof buf - 1, 0);
            if (n > 12) {
                buf[n] = 0;
                ok = strncmp(buf + 8, " 200", 4) == 0;
            }
        }
    }
    close(fd);
    return ok;
}
}  // namespace

namespace {
// Something on this port of the console answers an HTTP request within ms
// (any answer: a paused program takes the connection and writes nothing).
bool local_answers(int port, int ms) {
    if (port <= 0) return false;
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return true;   // can't tell: it isn't closed on a guess
    struct timeval tv = {ms / 1000, (ms % 1000) * 1000};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = htons((uint16_t)port);
    bool answers = false;
    if (connect(fd, (struct sockaddr*)&a, sizeof a) == 0) {
        const std::string rq = "GET /global/health HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n";
        char buf[16];
        answers = send(fd, rq.data(), rq.size(), MSG_NOSIGNAL) == (ssize_t)rq.size() && recv(fd, buf, sizeof buf, 0) > 0;
    }
    // Reset, not closed: a program that never reads would keep it.
    struct linger l = {1, 0};
    setsockopt(fd, SOL_SOCKET, SO_LINGER, &l, sizeof l);
    close(fd);
    return answers;
}
}  // namespace

void Server::wake_agent() {
    int web;
    {
        std::lock_guard<std::mutex> c(cfg_mu_);
        if (!cfg_.web_agent) return;
        web = cfg_.web_port;
    }
    uint64_t t = real_ms();
    if (web <= 0 || t < web_held_until_) return;   // off, or the app is opening
    std::lock_guard<std::mutex> g(agent_mu_);
    if (t < agent_retry_) return;
    if (be_.program_running(kChatAgent)) return;   // running, or taking the port in a moment
    // It ran and stopped without the port, saying why (not enough memory).
    std::string why;
    if (agent_started_) {
        if (FILE* f = fopen((data_dir_ + "/agentd/error.txt").c_str(), "rb")) {
            char b[300];
            size_t n = fread(b, 1, sizeof b - 1, f);
            fclose(f);
            why.assign(b, n);
        }
    }
    agent_started_ = 0;
    if (!why.empty()) {
        agent_error_ = why;
        agent_retry_ = t + 60000;
        note("chat agent: " + why);
        return;
    }
    // Loading it takes about 3.5 MB of system memory before it can check for
    // itself, so the room is checked here first: its heap (6 MB at least)
    // and 10 MB left for games and the system.
    uint64_t sys_free = 0;
    const uint64_t need = 20ull << 20;
    if (be_.system_memory(sys_free) && sys_free < need) {
        agent_error_ = "not enough system memory for the chat: " + std::to_string(sys_free >> 20) + " MB free, and it needs " +
                       std::to_string(need >> 20) + " MB (about 10 MB for itself, 10 MB left for games and the system)";
        agent_retry_ = t + 30000;
        note("chat agent: " + agent_error_);
        return;
    }
    // Its threads, events and IPC sessions come out of what every system
    // program shares; the console's own services keep their share.
    Backend::Limits lim;
    if (be_.system_limits(lim) && ((lim.threads >= 0 && lim.threads < kStartLeft) || (lim.events >= 0 && lim.events < kStartLeft) ||
                                   (lim.sessions >= 0 && lim.sessions < kStartLeft))) {
        agent_error_ = "the console's system services are near their limits (" + limits_text(lim) + "), so the chat doesn't start";
        agent_retry_ = t + 30000;
        note("chat agent: " + agent_error_);
        return;
    }
    struct stat st;
    if (stat((sd_root_ + "/atmosphere/contents/420000000000C0DF/exefs.nsp").c_str(), &st) != 0) {
        agent_error_ = "the chat isn't installed yet: open OpenCodeNX once";
        agent_retry_ = t + 30000;
        return;
    }
    std::string err;
    if (!be_.program_start(kChatAgent, err)) {
        agent_error_ = err;
        agent_retry_ = t + 60000;
        note("chat agent: " + err);
        return;
    }
    agent_started_ = t;
    agent_error_.clear();
    note("chat agent: started");
}

bool Server::stop_agent() {
    if (!be_.program_running(kChatAgent)) return true;
    std::string token;
    int web;
    {
        std::lock_guard<std::mutex> c(cfg_mu_);
        token = cfg_.token;
        web = cfg_.web_port;
    }
    int mv = moved_port();
    // It saves its sessions and goes, leaving the port to the app.
    const std::string body = "{\"give_back\":false}";
    bool asked = local_post(web, "/agentd/quit", body, token) || (mv && local_post(mv, "/agentd/quit", body, token));
    for (int i = 0; asked && i < 160 && be_.program_running(kChatAgent); i++) nap(50);
    bool gone = !be_.program_running(kChatAgent);
    if (!gone) {
        be_.program_stop(kChatAgent);
        for (int i = 0; i < 40 && be_.program_running(kChatAgent); i++) nap(50);
        gone = !be_.program_running(kChatAgent);
    }
    note(gone ? (asked ? "chat agent: stopped, OpenCodeNX is opening" : "chat agent: ended (it didn't answer), OpenCodeNX is opening")
              : "chat agent: still running after being told to end");
    std::lock_guard<std::mutex> g(agent_mu_);
    agent_started_ = 0;
    return gone;
}

std::string Server::agent_state() {
    {
        std::lock_guard<std::mutex> c(cfg_mu_);
        if (!cfg_.web_agent) return "off";
    }
    std::lock_guard<std::mutex> g(agent_mu_);
    if (!agent_error_.empty()) return agent_error_;
    if (agent_started_ && real_ms() - agent_started_ < 20000) return "starting";
    return be_.program_running(kChatAgent) ? "running" : "stopped";
}

int Server::moved_port() {
    uint64_t t = real_ms();
    std::lock_guard<std::mutex> g(moved_mu_);
    if (moved_at_ && t - moved_at_ < 2000) return moved_;
    moved_at_ = t;
    moved_ = 0;
    int web;
    {
        std::lock_guard<std::mutex> c(cfg_mu_);
        web = cfg_.web_port;
    }
    std::vector<int> ports;
    {
        const std::string local = "http://127.0.0.1:";
        std::lock_guard<std::mutex> a(agents_mu_);
        for (auto& ag : agents_)
            if (ag.url.compare(0, local.size(), local) == 0 && t - ag.seen < 150000) ports.push_back(atoi(ag.url.c_str() + local.size()));
    }
    for (int p : ports)
        if (p > 0 && p < 65536 && p != web && p != port_ && local_port_open(p)) {
            moved_ = p;
            break;
        }
    return moved_;
}

void Server::web(const std::string& method, const std::string& path, const std::string& query, std::string_view body,
                 const std::string& auth, int& status, std::string& type, std::string& out) {
    bool open;
    {
        std::lock_guard<std::mutex> g(cfg_mu_);
        open = cfg_.web_open;
    }
    type = "application/json";
    auto closed = [&](int st, const char* msg) {
        status = st;
        Json j = Json::object();
        j["ok"] = false;
        j["closed"] = true;
        j["error"] = msg;
        out = j.dump();
    };
    const std::string pre = "/console/v1/";
    // OpenCodeNX is open on another port (this one was taken when it
    // started): browsers go there.
    if (path.compare(0, pre.size(), pre) != 0)
        if (int mv = moved_port()) {
            if (method == "GET" && (path == "/" || path == "/index.html")) {
                status = 200;
                type = "text/html; charset=utf-8";
                out = moved_page(mv);
            } else if (path == "/app") {
                status = 200;
                out = "{\"ok\":false,\"moved\":" + std::to_string(mv) + "}";
            } else {
                status = 503;
                out = "{\"ok\":false,\"moved\":" + std::to_string(mv) + ",\"error\":\"OpenCodeNX is open on port " + std::to_string(mv) + "\"}";
            }
            return;
        }
    if (method == "GET" && (path == "/" || path == "/index.html")) {
        status = 200;
        type = "text/html; charset=utf-8";
        out = web_page();
        return;
    }
    if (method == "GET" && path == "/pair") {
        Json j = Json::object();
        j["required"] = !open;
        j["password"] = false;
        j["closed"] = true;
        status = 200;
        out = j.dump();
        return;
    }
    if (path.compare(0, 6, "/pair/") == 0)
        return closed(503, "OpenCodeNX is closed on the console: open it there to allow this browser");
    std::string token = auth.compare(0, 7, "Bearer ") == 0 ? auth.substr(7) : query_get(query, "password");
    // The chat agent starts only when asked (the console page's "Start the
    // chat"): it takes several MB of the memory every system module shares,
    // and a forgotten browser tab polling the WebUI kept it running, leaving
    // too little for a game to start (Atmosphere's fatal error).
    if (method == "POST" && path == "/console/chat") {
        if (!open && !device_allowed(token)) {
            status = 401;
            out = "{\"ok\":false,\"error\":\"this browser isn't allowed yet: open OpenCodeNX on the console to allow it\"}";
            return;
        }
        wake_agent();
        Json j = Json::object();
        j["ok"] = true;
        j["agent"] = agent_state();
        status = 200;
        out = j.dump();
        return;
    }
    // Everything else is the app's (/app, /event, /session...): the chat
    // agent answers it once started, or the app once it is open.
    if (path.compare(0, pre.size(), pre) != 0) {
        closed(503, "OpenCodeNX is closed on the console");
        std::string st = agent_state();
        if (!st.empty()) {
            Json j = Json::parse_or(out);
            j["agent"] = st;
            out = j.dump();
        }
        return;
    }
    if (!open && !device_allowed(token)) {
        status = 401;
        out = "{\"ok\":false,\"error\":\"this browser isn't allowed yet: open OpenCodeNX on the console to allow it\"}";
        return;
    }
    std::string api = "/v1/" + path.substr(pre.size());
    if (api == "/v1/agent" || api.compare(0, 8, "/v1/web/") == 0) {
        status = 404;
        out = "{\"ok\":false,\"error\":\"no such route\"}";
        return;
    }
    handle(method, api, query, body, status, type, out);
}

namespace {

Json proc_json(const ProcInfo& p) {
    Json j = Json::object();
    j["pid"] = (double)p.pid;
    j["program_id"] = tid(p.program_id);
    j["build_id"] = build_id_hex(p);
    auto ext = [&](const char* k, uint64_t b, uint64_t s) {
        Json e = Json::object();
        e["base"] = hex(b);
        e["size"] = hex(s);
        j[k] = e;
    };
    ext("main", p.main_base, p.main_size);
    ext("heap", p.heap_base, p.heap_size);
    ext("alias", p.alias_base, p.alias_size);
    ext("aslr", p.aslr_base, p.aslr_size);
    return j;
}

const char* region_kind(const ProcInfo& p, const MemRegion& r) {
    if (r.base >= p.main_base && r.base < p.main_base + p.main_size) return "main";
    if (r.base >= p.heap_base && r.base < p.heap_base + p.heap_size) return "heap";
    if (r.base >= p.alias_base && r.base < p.alias_base + p.alias_size) return "alias";
    return "other";
}

std::string perm_str(uint32_t p) {
    std::string s;
    s += p & 1 ? 'r' : '-';
    s += p & 2 ? 'w' : '-';
    s += p & 4 ? 'x' : '-';
    return s;
}

}  // namespace

void Server::handle(const std::string& method, const std::string& path, const std::string& query,
                    std::string_view body, int& status, std::string& type, std::string& out) {
    Json req = Json::object(), res = Json::object();
    std::string err;
    type = "application/json";
    status = 200;
    bool post = method == "POST", get = method == "GET";
    // Deep nesting would take more stack than the request threads have.
    if (json_depth(body) > kMaxDepth) {
        status = 400;
        out = "{\"ok\":false,\"error\":\"the body nests lists and objects over " + std::to_string(kMaxDepth) + " deep\"}";
        return;
    }
    // Steps stay text and are built one at a time (a recording can be
    // thousands of them); every other body is small.
    std::string_view steps_text;
    bool bad_body = false;
    if (post && path == "/v1/input") bad_body = !body.empty() && !json_member(body, "steps", steps_text);
    else bad_body = !body.empty() && (!Json::parse(body, req) || !req.is_object());
    if (bad_body) {
        status = 400;
        out = "{\"ok\":false,\"error\":\"the body is a JSON object\"}";
        return;
    }
    auto fail = [&](int st, const std::string& e) {
        status = st;
        Json j = Json::object();
        j["ok"] = false;
        j["error"] = e;
        out = j.dump();
    };
    auto addr_of = [&](const Json& v, const ProcInfo& p, uint64_t& a) {
        if (v.is_number()) { a = (uint64_t)v.number(); return true; }
        if (v.is_string()) return address_eval(be_, p, v.string_ref(), a, err);
        err = "address is a number or an expression like \"main+0x1234\" or \"[heap+0x10]+0x8\"";
        return false;
    };
    bool ok = true;

    if (path == "/v1/status" && get) {
        res = status_json();
    } else if (path == "/v1/overlay" && get) {
        // The overlay, every half second while its panel is open.
        std::lock_guard<std::mutex> g(ovl_mu_);
        int st = std::atoi(query_get(query, "state").c_str());
        uint64_t now = be_.now_ms();
        // Opened again: input that has ended (a macro it played as it hid)
        // doesn't make it let go of the controller.
        if (st == 1 && (ovl_state_ == 0 || now - ovl_seen_ > 5000) && !input_.busy() && !input_.live_held()) through_ = false;
        ovl_state_ = st;
        ovl_seen_ = now;
        ovl_cv_.notify_all();
        res["through"] = through_;
    } else if (path == "/v1/input" && post) {
        Json rep;
        std::string_view to_ovl;
        through(json_member(body, "overlay", to_ovl) && to_ovl == "true");
        controlled();
        // Who presses, and how long the controller stays plugged in after.
        Input::By by;
        std::string_view v;
        Json j;
        if (json_member(body, "who", v) && !v.empty() && Json::parse(v, j, nullptr, false)) by.who = j.str().substr(0, kMaxWho);
        if (json_member(body, "keep_ms", v) && !v.empty() && Json::parse(v, j, nullptr, false) && j.is_number())
            by.keep_ms = (int)std::max(0.0, std::min((double)kKeepAskedMs, j.number()));
        bool ran = input_.run_text(steps_text, rep, err, by);
        controlled();
        if (!ran) return fail(err.find("stopped") != std::string::npos ? 409 : 400, err);
        res = rep;
    } else if (path == "/v1/input/release" && post) {
        input_.release();
    } else if (path == "/v1/input/controller" && post) {
        // The controller itself: plugged in to stay, or who is done with it.
        std::string who = req["who"].str().substr(0, kMaxWho), state = req["state"].str();
        if (state == "on") {
            int ms = req["keep_ms"].is_number() ? (int)std::max(1000.0, std::min((double)kKeepAskedMs, req["keep_ms"].number())) : kKeepAskedMs;
            controlled();
            ok = input_.plug(who, ms, err);
        } else if (state == "idle") input_.leave(who, kKeepElsewhereMs);
        else if (state == "done") input_.done(who, false);
        else if (state == "off") input_.done(who, true);
        else return fail(400, "state is on, idle, done or off");
        res["controller"] = be_.pad_attached();
    } else if (path == "/v1/input/record" && post) {
        double secs = req["seconds"].number(5);
        out = "{\"steps\":";
        if (!input_.record((int)(secs * 1000), out, err)) return fail(400, err);
        out += ",\"ok\":true}";
        return;
    } else if (path.compare(0, 11, "/v1/memory/") == 0 || path.compare(0, 12, "/v1/process/") == 0 ||
               path.compare(0, 10, "/v1/cheats") == 0) {
        ProcInfo p;
        if (!proc(p, err)) return fail(409, err);
        if (path == "/v1/process/info" && get) {
            res = proc_json(p);
        } else if (path == "/v1/process/pause" && post) {
            ok = be_.pause(true, err);
        } else if (path == "/v1/process/resume" && post) {
            ok = be_.pause(false, err);
        } else if (path == "/v1/memory/regions" && get) {
            std::vector<MemRegion> rs;
            ok = be_.regions(rs, err);
            Json arr = Json::array();
            for (auto& r : rs) {
                if (!r.perm) continue;
                Json j = Json::object();
                j["base"] = hex(r.base);
                j["size"] = hex(r.size);
                j["perm"] = perm_str(r.perm);
                j["type"] = (double)r.type;
                j["in"] = region_kind(p, r);
                arr.push_back(j);
            }
            res["process"] = proc_json(p);
            res["regions"] = arr;
        } else if (path == "/v1/memory/read" && post) {
            uint64_t a;
            if (!addr_of(req["address"], p, a)) return fail(400, err);
            res["address"] = hex(a);
            if (req.has("type")) {
                VType t;
                if (!vtype_parse(req["type"].str(), t)) return fail(400, "type is u8 s8 u16 s16 u32 s32 u64 s64 f32 or f64");
                uint64_t v = 0;
                if (!be_.read(a, &v, vtype_size(t), err)) return fail(400, err);
                res["type"] = vtype_name(t);
                res["value"] = value_decode(t, v);
                res["hex"] = hex(v);
            } else {
                size_t n = (size_t)req["size"].integer(16);
                if (n == 0 || n > kMaxRead) return fail(400, "size is 1 to 65536 bytes");
                std::vector<uint8_t> b(n);
                if (!be_.read(a, b.data(), n, err)) return fail(400, err);
                res["hex"] = to_hex(b.data(), n);
            }
        } else if (path == "/v1/memory/write" && post) {
            uint64_t a;
            if (!addr_of(req["address"], p, a)) return fail(400, err);
            std::vector<uint8_t> b;
            if (req.has("hex")) {
                if (!from_hex(req["hex"].str(), b) || b.empty() || b.size() > kMaxRead) return fail(400, "hex is 1 to 65536 bytes of hex digits");
            } else {
                VType t;
                if (!vtype_parse(req["type"].str(), t)) return fail(400, "write takes hex, or a type (u8 s8 u16 s16 u32 s32 u64 s64 f32 f64) and a value");
                uint64_t raw;
                if (!value_encode(t, req["value"], raw, err)) return fail(400, err);
                b.resize(vtype_size(t));
                memcpy(b.data(), &raw, b.size());
            }
            if (!be_.write(a, b.data(), b.size(), err)) return fail(400, err);
            res["address"] = hex(a);
            res["bytes"] = (double)b.size();
        } else if (path == "/v1/memory/search" && post) {
            struct Long {   // seconds of work: behind whatever else runs
                Backend& be;
                Long(Backend& b) : be(b) { be.prompt_thread(false); }
                ~Long() { be.prompt_thread(true); }
            } in_no_hurry{be_};
            std::string cmp = req["cmp"].str("eq");
            if (req["new"].boolean(false) || !search_.state()["active"].boolean()) {
                VType t;
                if (!vtype_parse(req["type"].str("u32"), t)) return fail(400, "type is u8 s8 u16 s16 u32 s32 u64 s64 f32 or f64");
                if (!search_.start(t, cmp, req["value"], req["where"].str("all"), res, err)) return fail(400, err);
            } else if (!search_.next(cmp, req["value"], res, err)) return fail(400, err);
            Json list;
            search_.results(0, 20, list, err);
            res["results"] = list;
            Json st = search_.state();
            res["type"] = st["type"];
        } else if (path == "/v1/memory/results" && get) {
            Json list;
            size_t off = (size_t)strtoull(query_get(query, "offset").c_str(), nullptr, 10);
            std::string ls = query_get(query, "limit");
            size_t lim = ls.empty() ? 100 : (size_t)strtoull(ls.c_str(), nullptr, 10);
            if (!search_.results(off, lim, list, err)) return fail(400, err);
            res = search_.state();
            res["results"] = list;
        } else if (path == "/v1/memory/clear" && post) {
            search_.clear();
        } else if (path == "/v1/memory/freeze" && post) {
            uint64_t a;
            if (!addr_of(req["address"], p, a)) return fail(400, err);
            VType t;
            if (!vtype_parse(req["type"].str("u32"), t)) return fail(400, "type is u8 s8 u16 s16 u32 s32 u64 s64 f32 or f64");
            if (req.has("value")) {
                uint64_t raw;
                if (!value_encode(t, req["value"], raw, err)) return fail(400, err);
                if (!be_.write(a, &raw, vtype_size(t), err)) return fail(400, err);
            }
            uint64_t v = 0;
            if (!be_.freeze(a, vtype_size(t), v, err)) return fail(400, err);
            res["address"] = hex(a);
            res["value"] = value_decode(t, v);
        } else if (path == "/v1/memory/unfreeze" && post) {
            uint64_t a;
            if (!addr_of(req["address"], p, a)) return fail(400, err);
            ok = be_.unfreeze(a, err);
        } else if (path == "/v1/memory/frozen" && get) {
            std::vector<Frozen> fs;
            ok = be_.frozen(fs, err);
            Json arr = Json::array();
            for (auto& f : fs) {
                Json j = Json::object();
                j["address"] = hex(f.address);
                j["width"] = f.width;
                j["value"] = hex(f.value);
                arr.push_back(j);
            }
            res["frozen"] = arr;
        } else if (path == "/v1/cheats" && get) {
            std::vector<Cheat> cs;
            ok = be_.cheats(cs, err);
            Json arr = Json::array();
            for (auto& c : cs) {
                Json j = Json::object();
                j["id"] = (double)c.id;
                j["name"] = c.name;
                j["enabled"] = c.enabled;
                j["words"] = (double)c.opcodes.size();
                arr.push_back(j);
            }
            res["cheats"] = arr;
            res["file"] = "/atmosphere/contents/" + tid(p.program_id) + "/cheats/" + build_id_hex(p) + ".txt";
        } else if (path == "/v1/cheats/add" && post) {
            std::vector<Cheat> cs;
            std::vector<bool> master;
            if (!cheats_parse(req["text"].str(), cs, master, err)) return fail(400, err);
            if (cs.empty()) return fail(400, "text holds cheats in Atmosphere's format: [Name] then 8-digit hex words");
            Json ids = Json::array();
            bool en = req["enabled"].boolean(true);
            for (size_t i = 0; i < cs.size(); i++) {
                if (cs[i].opcodes.empty()) continue;
                uint32_t id = 0;
                if (!be_.cheat_add(cs[i], master[i], id, err)) return fail(400, "\"" + cs[i].name + "\": " + err);
                if (!master[i] && !en) be_.cheat_toggle(id, err);
                ids.push_back((double)id);
            }
            res["ids"] = ids;
        } else if (path == "/v1/cheats/toggle" && post) {
            ok = be_.cheat_toggle((uint32_t)req["id"].integer(), err);
        } else if (path == "/v1/cheats/remove" && post) {
            ok = be_.cheat_remove((uint32_t)req["id"].integer(), err);
        } else if (path == "/v1/cheats/save" && post) {
            std::vector<Cheat> cs;
            if (!be_.cheats(cs, err)) return fail(400, err);
            std::string dir = sd_root_ + "/atmosphere/contents/" + tid(p.program_id) + "/cheats";
            mkdirs(dir);
            std::string file = dir + "/" + build_id_hex(p) + ".txt";
            FILE* f = fopen(file.c_str(), "wb");
            if (!f) return fail(400, "can't write " + file);
            std::string text = cheats_format(cs);
            fwrite(text.data(), 1, text.size(), f);
            fclose(f);
            res["file"] = file.substr(sd_root_.size());
            res["cheats"] = (double)cs.size();
        } else {
            return fail(404, "no such route: " + method + " " + path);
        }
    } else if (path == "/v1/agent" && get) {
        // Newest first, with how long ago each said it was there.
        std::lock_guard<std::mutex> g(agents_mu_);
        Json arr = Json::array();
        for (auto& a : agents_) {
            Json j = Json::object();
            j["url"] = a.url;
            j["token"] = a.token;
            j["name"] = a.name;
            j["age_s"] = (double)((real_ms() - a.seen) / 1000);
            if (!a.kind.empty()) j["kind"] = a.kind;
            if (a.pid) j["pid"] = (double)a.pid;
            if (a.pauses) j["pauses"] = true;
            arr.push_back(j);
        }
        res["agents"] = arr;
        // The chat agent: "stopped", "starting", "running", "off" or why it can't run.
        res["chat"] = agent_state();
    } else if (path == "/v1/agent/start" && post) {
        wake_agent();
        res["chat"] = agent_state();
    } else if (path == "/v1/agent/close" && post) {
        // OpenCodeNX paused behind the HOME menu (started from the album, it
        // can't keep running there) keeps its port and answers nothing. The
        // overlay asks to close it: only an OpenCodeNX on this console that
        // said which process it is, and only while it still doesn't answer.
        // Its sessions are on the SD card already; the chat agent starts once
        // the port is free and answers in its place.
        const std::string url = req["url"].str(), local = "http://127.0.0.1:";
        Agent found;
        {
            std::lock_guard<std::mutex> g(agents_mu_);
            for (auto& a : agents_)
                if (a.url == url) found = a;
        }
        if (found.url.empty()) return fail(404, "nothing said it is at " + url);
        if (url.compare(0, local.size(), local) != 0 || !found.pid || found.kind == "chat")
            return fail(400, "only an OpenCodeNX app on this console that said which process it is can be closed from here");
        int port = atoi(url.c_str() + local.size());
        if (local_answers(port, 1500)) return fail(409, "OpenCodeNX answers now: there's nothing to close");
        uint64_t prog = 0, pid = 0;
        if (be_.running(prog, pid, err) && pid == found.pid) {
            note("closing OpenCodeNX: it is paused and answers nothing; the chat agent answers in its place");
            close_stuck(pid);
        } else {
            // Started from the album: no HOME menu closes it.
            if (!be_.process_stop(found.pid, err)) return fail(400, "it didn't close: " + err);
            note("closed OpenCodeNX (process " + std::to_string(found.pid) +
                 "): it was paused and answered nothing; the chat agent answers in its place");
        }
        {
            std::lock_guard<std::mutex> g(agents_mu_);
            agents_.erase(std::remove_if(agents_.begin(), agents_.end(), [&](const Agent& ag) { return ag.url == url; }), agents_.end());
        }
        wake_after_close_ = true;
        res["closed"] = true;
        res["chat"] = agent_state();
    } else if (path == "/v1/agent" && post) {
        std::string url = req["url"].str();
        if (url.compare(0, 7, "http://") != 0 || url.size() > 200) return fail(400, "url is the agent's http:// address");
        {
            std::lock_guard<std::mutex> g(agents_mu_);
            for (size_t i = 0; i < agents_.size(); i++)
                if (agents_[i].url == url) { agents_.erase(agents_.begin() + (long)i); break; }
            if (!req["gone"].boolean(false)) {
                Agent a;
                a.url = url;
                a.token = req["token"].str().substr(0, 128);
                a.name = req["name"].str().substr(0, 60);
                a.kind = req["kind"].str().substr(0, 8);
                a.pid = (uint64_t)req["pid"].integer();
                a.pauses = req["pauses"].boolean(false);
                a.seen = real_ms();
                agents_.insert(agents_.begin(), a);
                if (agents_.size() > 4) agents_.resize(4);
            }
        }
        std::lock_guard<std::mutex> m(moved_mu_);
        moved_at_ = 0;   // checked again at the next request
    } else if (path == "/v1/users" && get) {
        std::vector<UserInfo> us;
        int last = -1;
        ok = be_.users(us, last, err);
        Json arr = Json::array();
        for (size_t i = 0; i < us.size(); i++)
            arr.push_back(Json::object().set("uid", us[i].uid).set("name", us[i].name).set("last", (int)i == last));
        res["users"] = arr;
    } else if (path == "/v1/apps/pick_user" && post) {
        // The game about to start may ask who is playing: answer for it.
        if (req["cancel"].boolean(false)) {
            std::lock_guard<std::mutex> g(pick_mu_);
            pick_ = Pick();
            res["armed"] = false;
        } else {
            std::vector<UserInfo> us;
            int last = -1;
            if (!be_.users(us, last, err)) return fail(400, err);
            if (us.empty()) return fail(409, "the console has no users");
            int target = last >= 0 ? last : 0;
            const Json& u = req["user"];
            std::string names;
            for (const auto& x : us) names += (names.empty() ? "" : ", ") + x.name;
            if (u.is_number()) {
                int i = (int)u.number();
                if (i < 0 || i >= (int)us.size()) return fail(400, "user is a name (" + names + ") or a number from 0 to " + std::to_string(us.size() - 1));
                target = i;
            } else if (u.is_string() && !u.str().empty()) {
                auto low = [](std::string x) {
                    for (auto& c : x) c = (char)tolower((unsigned char)c);
                    return x;
                };
                int found = -1;
                for (size_t i = 0; i < us.size() && found < 0; i++)
                    if (low(us[i].name) == low(u.str()) || us[i].uid == low(u.str())) found = (int)i;
                if (found < 0) return fail(400, "no user named \"" + u.str() + "\" (the users: " + names + ")");
                target = found;
            }
            int within = req["within_ms"].is_number() ? std::max(5000, std::min(600000, (int)req["within_ms"].number())) : 90000;
            Pick p;
            p.until = be_.now_ms() + (uint64_t)within;
            p.target = target;
            p.count = (int)us.size();
            p.name = us[target].name;
            {
                std::lock_guard<std::mutex> g(pick_mu_);
                pick_ = p;
            }
            res["armed"] = true;
            res["user"] = us[target].name;
            res["index"] = target;
            res["within_ms"] = within;
        }
    } else if (path == "/v1/apps" && get) {
        std::vector<AppInfo> apps;
        ok = be_.apps(apps, err);
        Json arr = Json::array();
        for (auto& a : apps) {
            Json j = Json::object();
            j["id"] = tid(a.id);
            j["name"] = a.name;
            j["publisher"] = a.publisher;
            j["version"] = a.version;
            arr.push_back(j);
        }
        res["apps"] = arr;
    } else if (path == "/v1/web/release" && post) {
        // The app is opening and takes the Web UI's port, from the chat
        // agent if it has it.
        web_held_until_ = real_ms() + 20000;
        if (req["by"].str() != "agent") stop_agent();
        web_held_until_ = real_ms() + 20000;
        web_release_ = true;
        for (int i = 0; i < 40 && web_fd_ >= 0; i++) nap(50);
        res["released"] = web_fd_ < 0;
    } else if (path == "/v1/web/take" && post) {
        // The app is closing: the port is free in a moment.
        web_held_until_ = 0;
        web_tried_ = 0;
    } else if (path == "/v1/apps/close" && post) {
        uint64_t prog = 0, pid = 0;
        if (!be_.running(prog, pid, err)) return fail(400, err);
        if (!prog) return fail(409, "no game or app is running");
        // OpenCodeNX's own agent, asking to close the app it runs in.
        bool ours = false;
        {
            std::lock_guard<std::mutex> g(agents_mu_);
            for (const auto& a : agents_) ours = ours || (a.pid && a.pid == pid && a.kind != "chat");
        }
        if (ours && !req["self"].boolean(false))
            return fail(409, "the app on the screen is OpenCodeNX itself: closing it ends the agent's turn. HOME brings up the HOME menu, and "
                             "OpenCodeNX keeps working behind it");
        if (req["force"].boolean(false)) {
            input_.release();
            ok = be_.app_kill(err);
            if (ok) note("ended " + tid(prog) + " at once, as asked");
        } else {
            ok = close_app(err);
            note(ok ? tid(prog) + " closed" : tid(prog) + " didn't close: " + err);
        }
        res["program_id"] = tid(prog);
    } else if (path == "/v1/sysmodules" && get) {
        ok = sysmodules(query.find("all=1") != std::string::npos, res, err);
    } else if (path == "/v1/sysmodules" && post) {
        std::string id = req["id"].str();
        uint64_t v = strtoull(id.c_str(), nullptr, 16);
        if (id.size() != 16 || !v) return fail(400, "id is the sysmodule's 16-digit id, as the list has it");
        if (!req["on"].is_bool()) return fail(400, "on is true or false");
        ok = sysmodule_set(v, req["on"].boolean(), res, err);
    } else if (path == "/v1/apps/remove" && post) {
        std::string id = req["id"].str();
        uint64_t v = strtoull(id.c_str(), nullptr, 16);
        if (id.size() != 16 || !v) return fail(400, "id is the 16-digit program id, like 0100000000010000");
        if (v < 0x0100000000010000ull) return fail(400, "that id is part of the console's system, not a game or app");
        if (req["confirm"].str() != id) return fail(400, "set confirm to the same id to remove the app and its data");
        ok = be_.app_remove(v, err);
    } else {
        return fail(404, "no such route: " + method + " " + path);
    }
    if (!ok) return fail(400, err);
    res["ok"] = true;
    out = res.dump();
}

}  // namespace ocnxd
