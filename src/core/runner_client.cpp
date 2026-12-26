// runner_client.cpp — `opencodenx runner`, the PC's side of a paired PC
// (runner.hpp): it pairs with the console, connects to it and stays
// connected, runs the commands its agent sends in the PC's own shell, and
// reads and writes the files a sync needs, under its workspace folder. Not in
// the Switch build.
#ifndef __SWITCH__
#include "runner.hpp"

#include <arpa/inet.h>
#include <dirent.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

#include <algorithm>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <thread>

#include "../platform/platform.hpp"
#include "http.hpp"
#include "screenshot.hpp"
#include "util.hpp"

namespace oc::runner {

namespace {

using Lock = std::lock_guard<std::mutex>;

std::string home() {
    const char* h = getenv("HOME");
    return h && *h ? h : ".";
}

std::string config_path() {
    const char* x = getenv("XDG_CONFIG_HOME");
    return std::string(x && *x ? x : (home() + "/.config").c_str()) + "/opencodenx/runner.json";
}

bool read_all(const std::string& path, std::string& out) {
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) return false;
    out.clear();
    char buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) out.append(buf, n);
    bool ok = !ferror(f);
    fclose(f);
    return ok;
}

bool mkdirs(const std::string& path) {
    for (size_t i = 1; i <= path.size(); i++)
        if (i == path.size() || path[i] == '/') {
            std::string p = path.substr(0, i);
            if (mkdir(p.c_str(), 0755) != 0 && errno != EEXIST) return false;
        }
    return true;
}

// Through a temporary file, so a reader never sees half of it.
bool write_all(const std::string& path, std::string_view data, mode_t mode, std::string* err) {
    size_t slash = path.rfind('/');
    if (slash != std::string::npos && slash > 0) mkdirs(path.substr(0, slash));
    std::string tmp = path + ".runner-tmp";
    int fd = open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC, mode);
    bool ok = fd >= 0;
    for (size_t at = 0; ok && at < data.size();) {
        ssize_t n = write(fd, data.data() + at, data.size() - at);
        if (n < 0 && errno == EINTR) continue;
        ok = n > 0;
        if (ok) at += (size_t)n;
    }
    if (fd >= 0 && close(fd) != 0) ok = false;
    if (ok && rename(tmp.c_str(), path.c_str()) != 0) ok = false;
    if (!ok) {
        if (err) *err = strerror(errno);
        unlink(tmp.c_str());
    }
    return ok;
}

int64_t mtime_us(const struct stat& st) {
#ifdef __APPLE__
    return (int64_t)st.st_mtimespec.tv_sec * 1000000 + st.st_mtimespec.tv_nsec / 1000;
#else
    return (int64_t)st.st_mtim.tv_sec * 1000000 + st.st_mtim.tv_nsec / 1000;
#endif
}

// ── Saved consoles: ~/.config/opencodenx/runner.json, readable by the user only ──

struct Saved {
    std::string url, console, id, key, name;
};

std::vector<Saved> load_saved() {
    std::vector<Saved> out;
    std::string text;
    if (!read_all(config_path(), text)) return out;
    Json j = Json::parse_or(text, Json::object());   // kept: a loop over a temporary's member reads freed memory
    for (const auto& c : j["consoles"].elements()) {
        Saved s{c["url"].str(), c["console"].str(), c["id"].str(), base64_decode(c["key"].str()), c["name"].str()};
        if (!s.url.empty() && !s.id.empty() && s.key.size() == 32) out.push_back(s);
    }
    return out;
}

bool store_saved(const std::vector<Saved>& all) {
    Json arr = Json::array();
    for (const auto& s : all) {
        Json j = Json::object();
        j["url"] = s.url;
        j["console"] = s.console;
        j["name"] = s.name;
        j["id"] = s.id;
        j["key"] = base64_encode(s.key);
        arr.push_back(j);
    }
    std::string err;
    std::string path = config_path();
    bool ok = write_all(path, Json::object().set("consoles", arr).dump(2) + "\n", 0600, &err);
    if (ok) chmod(path.c_str(), 0600);
    else fprintf(stderr, "Couldn't save %s: %s\n", path.c_str(), err.c_str());
    return ok;
}

// ── Finding the console: a question on each network the PC is on ──

struct Found {
    std::string url, console, name;
};

std::vector<Found> discover(int wait_ms) {
    std::vector<Found> out;
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s < 0) return out;
    int one = 1;
    setsockopt(s, SOL_SOCKET, SO_BROADCAST, &one, sizeof one);
    std::vector<in_addr> to;
    in_addr a;
    a.s_addr = htonl(INADDR_BROADCAST);
    to.push_back(a);
    a.s_addr = htonl(INADDR_LOOPBACK);   // the host build serving on this PC
    to.push_back(a);
    struct ifaddrs* ifs = nullptr;
    if (getifaddrs(&ifs) == 0) {
        for (auto* i = ifs; i; i = i->ifa_next)
            if (i->ifa_addr && i->ifa_addr->sa_family == AF_INET && (i->ifa_flags & IFF_BROADCAST) && i->ifa_broadaddr)
                to.push_back(((struct sockaddr_in*)i->ifa_broadaddr)->sin_addr);
        freeifaddrs(ifs);
    }
    const char* q = "OpenCodeNX discover 1";
    int64_t end = now_ms() + wait_ms;
    for (int round = 0; round < 2; round++) {
        for (const auto& addr : to) {
            struct sockaddr_in sa;
            memset(&sa, 0, sizeof sa);
            sa.sin_family = AF_INET;
            sa.sin_port = htons(4096);
            sa.sin_addr = addr;
            sendto(s, q, strlen(q), 0, (struct sockaddr*)&sa, sizeof sa);
        }
        int64_t round_end = round == 0 ? now_ms() + wait_ms / 2 : end;
        for (;;) {
            int64_t left = round_end - now_ms();
            if (left <= 0) break;
            struct pollfd pf{s, POLLIN, 0};
            if (poll(&pf, 1, (int)left) <= 0) continue;
            char buf[512];
            struct sockaddr_in from;
            socklen_t fl = sizeof from;
            ssize_t n = recvfrom(s, buf, sizeof buf - 1, 0, (struct sockaddr*)&from, &fl);
            if (n <= 0) continue;
            auto w = split(std::string(buf, (size_t)n), ' ', false);
            if (w.size() < 5 || w[0] != "OpenCodeNX" || w[1] != "console" || w[2] != "1") continue;
            Found f;
            char ip[INET_ADDRSTRLEN];
            inet_ntop(AF_INET, &from.sin_addr, ip, sizeof ip);
            f.url = std::string("http://") + ip + ":" + w[3];
            f.console = w[4];
            for (size_t i = 5; i < w.size(); i++) f.name += (f.name.empty() ? "" : " ") + w[i];
            bool dup = false;
            for (const auto& o : out) dup = dup || o.console == f.console;
            if (!dup) out.push_back(f);
        }
    }
    close(s);
    return out;
}

// "http://host:port/auth/connect/CODE" (the console's link), the older
// "http://host:port/#pair=CODE", "host:port" or "host" → base URL, host, port.
bool parse_url(const std::string& in, std::string& base, std::string& host, int& port) {
    std::string s = in;
    size_t hash = s.find('#');
    if (hash != std::string::npos) s.erase(hash);
    if (starts_with(s, "http://")) s.erase(0, 7);
    else if (s.find("://") != std::string::npos) return false;
    size_t slash = s.find('/');
    if (slash != std::string::npos) s.erase(slash);
    port = 4096;
    host = s;
    size_t colon = s.rfind(':');
    if (colon != std::string::npos && s.find(']') == std::string::npos) {
        host = s.substr(0, colon);
        port = atoi(s.c_str() + colon + 1);
    }
    if (host.size() > 2 && host[0] == '[') host = host.substr(1, host.size() - 2);
    if (host.empty() || port <= 0 || port > 65535) return false;
    base = "http://" + (host.find(':') != std::string::npos ? "[" + host + "]" : host) + ":" + std::to_string(port);
    return true;
}

std::string code_from(const std::string& url) {
    size_t link = url.find("/auth/connect/");
    if (link != std::string::npos) {
        std::string c = url.substr(link + 14);
        size_t end = c.find_first_of("?#/");
        return end == std::string::npos ? c : c.substr(0, end);
    }
    size_t at = url.find("pair=");
    if (at == std::string::npos) return "";
    std::string c = url.substr(at + 5);
    size_t amp = c.find('&');
    return amp == std::string::npos ? c : c.substr(0, amp);
}

bool pair_with(const std::string& base, const std::string& code, const std::string& name, Saved& out, std::string* err) {
    std::string priv = x25519_private(), pub = x25519_public(priv);
    Json body = Json::object();
    body["name"] = name;
    body["pub"] = base64_encode(pub);
    body["proof"] = base64_encode(pair_proof(code, pub));
    http::Request rq;
    rq.method = "POST";
    rq.url = base + "/runner/pair";
    rq.headers = {{"Content-Type", "application/json"}};
    rq.body = body.dump();
    rq.timeout_sec = 20;
    rq.connect_timeout_sec = 5;
    http::Response rs = http::perform(rq);
    Json r = Json::parse_or(rs.body, Json::object());
    if (!rs.ok()) {
        *err = !rs.error.empty() ? rs.error : r["error"].str("the console answered " + std::to_string(rs.status));
        return false;
    }
    std::string console_pub = base64_decode(r["pub"].str()), shared = x25519_shared(priv, console_pub);
    std::string key = shared.empty() ? "" : pair_key(shared, code, pub, console_pub);
    if (key.empty() || !same(base64_decode(r["proof"].str()), console_proof(key, pub, console_pub))) {
        *err = "the console's answer doesn't check out (is something else on the network answering for it?)";
        return false;
    }
    out = {base, r["console"].str(), r["id"].str(), key, r["name"].str("the console")};
    return !out.id.empty();
}

int dial(const std::string& host, int port, int timeout_ms) {
    struct addrinfo hints, *res = nullptr;
    memset(&hints, 0, sizeof hints);
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &res) != 0) return -1;
    int fd = -1;
    for (auto* ai = res; ai && fd < 0; ai = ai->ai_next) {
        fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (fd < 0) continue;
        int fl = fcntl(fd, F_GETFL, 0);
        fcntl(fd, F_SETFL, fl | O_NONBLOCK);
        int rc = connect(fd, ai->ai_addr, ai->ai_addrlen);
        if (rc != 0 && errno == EINPROGRESS) {
            struct pollfd pf{fd, POLLOUT, 0};
            int soerr = 0;
            socklen_t sl = sizeof soerr;
            if (poll(&pf, 1, timeout_ms) == 1 && getsockopt(fd, SOL_SOCKET, SO_ERROR, &soerr, &sl) == 0 && soerr == 0) rc = 0;
        }
        if (rc != 0) {
            close(fd);
            fd = -1;
            continue;
        }
        fcntl(fd, F_SETFL, fl);
        int one = 1;
        setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &one, sizeof one);
#ifdef SO_NOSIGPIPE
        setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif
    }
    freeaddrinfo(res);
    return fd;
}

// What the agent may want to know the PC has.
// The program NAME on PATH, or "".
std::string in_path(const std::string& name) {
    const char* path = getenv("PATH");
    for (const auto& d : split(path && *path ? path : "/usr/local/bin:/usr/bin:/bin", ':', false)) {
        if (d.empty()) continue;
        std::string f = d + "/" + name;
        struct stat st;
        if (stat(f.c_str(), &st) == 0 && S_ISREG(st.st_mode) && access(f.c_str(), X_OK) == 0) return f;
    }
    return "";
}

// The first line `EXE ARG` prints, given 3 s at most.
std::string version_line(const std::string& exe, const char* arg) {
    int fds[2];
    if (pipe(fds) != 0) return "";
    pid_t pid = fork();
    if (pid < 0) {
        close(fds[0]);
        close(fds[1]);
        return "";
    }
    if (pid == 0) {
        setpgid(0, 0);
        int nul = open("/dev/null", O_RDWR);
        if (nul >= 0) dup2(nul, 0);
        dup2(fds[1], 1);
        dup2(fds[1], 2);
        close(fds[0]);
        close(fds[1]);
        execl(exe.c_str(), exe.c_str(), arg, (char*)nullptr);
        _exit(127);
    }
    setpgid(pid, pid);
    close(fds[1]);
    std::string out;
    int64_t end = now_ms() + 3000;
    while (out.find('\n') == std::string::npos && out.size() < 4096) {
        int left = (int)(end - now_ms());
        if (left <= 0) break;
        pollfd pfd{fds[0], POLLIN, 0};
        if (poll(&pfd, 1, left) <= 0) break;
        char buf[512];
        ssize_t n = read(fds[0], buf, sizeof buf);
        if (n <= 0) break;
        out.append(buf, (size_t)n);
    }
    close(fds[0]);
    kill(-pid, SIGKILL);   // only the first line is wanted
    waitpid(pid, nullptr, 0);
    return utf8_truncate(trim(out.substr(0, out.find('\n'))), 80);
}

// What the PC has, for the agent: each tool asked for its version, all at once.
Json find_tools() {
    struct Probe {
        const char* name;
        const char* arg;
        std::string exe, line;
    };
    std::vector<Probe> probes;
    for (const char* n : {"bash", "python3", "git", "node", "npm", "gcc", "clang", "make", "cmake", "cargo", "go", "docker"})
        probes.push_back(Probe{n, strcmp(n, "go") == 0 ? "version" : "--version", "", ""});
    std::vector<std::thread> threads;
    for (auto& p : probes) {
        p.exe = in_path(p.name);
        if (!p.exe.empty()) threads.emplace_back([&p] { p.line = version_line(p.exe, p.arg); });
    }
    for (auto& t : threads) t.join();
    Json t = Json::object();
    for (const auto& p : probes)
        if (!p.exe.empty()) t[p.name] = p.line;
    std::string dkp = getenv("DEVKITPRO") ? getenv("DEVKITPRO") : "";
    struct stat st;
    if (dkp.empty() && stat("/opt/devkitpro", &st) == 0) dkp = "/opt/devkitpro";
    if (!dkp.empty()) t["devkitpro"] = dkp;
    for (const char* b : {"chromium", "chromium-browser", "google-chrome", "firefox"})
        if (!in_path(b).empty()) {
            t["browser"] = b;
            break;
        }
    // The browser tool's screenshots: `$OPENCODENX screenshot` with this Chrome.
    std::string chrome = screenshot::find_chrome();
    if (!chrome.empty()) t["screenshot"] = chrome;
    if (!chrome.empty()) t["show"] = chrome;   // `$OPENCODENX show`: windows for sign-ins
    return t;
}

std::string os_name() {
    std::string text;
    if (read_all("/etc/os-release", text))
        for (const auto& l : split(text, '\n', false))
            if (starts_with(l, "PRETTY_NAME=")) {
                std::string v = l.substr(12);
                if (v.size() >= 2 && v[0] == '"') v = v.substr(1, v.size() - 2);
                return v;
            }
    struct utsname u;
    if (uname(&u) == 0) return std::string(u.sysname) + " " + u.release + " " + u.machine;
    return "unknown";
}

// ── One connection ──

struct Job {
    pid_t pid = 0;
    std::atomic<bool> kill{false};
    std::atomic<int> master{-1};   // a terminal's: what is typed goes there
};

struct Session {
    std::unique_ptr<Conn> conn;
    std::string ws;   // the workspace folder
    std::mutex mu;
    std::map<int64_t, std::shared_ptr<Job>> jobs;
    std::atomic<int> running{0};
};

// A path the console names, inside the workspace ("" when it isn't one).
std::string inside(const std::string& ws, const std::string& rel) {
    if (rel.empty()) return ws;
    if (rel[0] == '/' || rel.find('\0') != std::string::npos) return "";
    for (const auto& part : split(rel, '/', false))
        if (part == "..") return "";
    return ws + "/" + rel;
}

void list_into(const std::string& root, const std::string& rel, const std::vector<std::string>& pats, Json& files, size_t& count) {
    std::string dir = rel.empty() ? root : root + "/" + rel;
    DIR* d = opendir(dir.c_str());
    if (!d) return;
    while (struct dirent* e = readdir(d)) {
        std::string name = e->d_name;
        if (name == "." || name == ".." || ends_with(name, ".runner-tmp")) continue;
        std::string r = rel.empty() ? name : rel + "/" + name, full = dir + "/" + name;
        struct stat st;
        if (lstat(full.c_str(), &st) != 0 || S_ISLNK(st.st_mode)) continue;   // the SD card has no links
        bool is_dir = S_ISDIR(st.st_mode);
        if (ignored(r, is_dir, pats) || ++count > 60000) continue;
        if (is_dir) list_into(root, r, pats, files, count);
        else if (S_ISREG(st.st_mode)) {
            Json f = Json::array();
            f.push_back(r);
            f.push_back((double)st.st_size);
            f.push_back((double)mtime_us(st));
            files.push_back(f);
        }
    }
    closedir(d);
}

void run_job(std::shared_ptr<Session> s, std::shared_ptr<Job> job, int64_t rid, std::string dir, std::string cmd, int64_t timeout_ms) {
    auto reply = [&](Json h, std::string_view data = {}) {
        h["re"] = (double)rid;
        s->conn->send(h, data);
    };
    std::string cwd = inside(s->ws, dir);
    int p[2] = {-1, -1};
    if (cwd.empty() || !mkdirs(cwd) || pipe(p) != 0) {
        reply(Json::object().set("done", true).set("code", -1).set("error", cwd.empty() ? "not a folder in the workspace: " + dir : strerror(errno)));
        return;
    }
    const char* sh = access("/bin/bash", X_OK) == 0 ? "/bin/bash" : "/bin/sh";
    int devnull = open("/dev/null", O_RDONLY);
    printf("$ %s%s\n", utf8_truncate(cmd, 200).c_str(), dir.empty() ? "" : ("   (in " + dir + ")").c_str());
    fflush(stdout);
    int64_t t0 = now_ms();
    pid_t pid = fork();
    if (pid == 0) {
        setsid();
        signal(SIGPIPE, SIG_DFL);
        dup2(devnull, 0);
        dup2(p[1], 1);
        dup2(p[1], 2);
        for (int fd = 3; fd < 1024; fd++) close(fd);
        if (chdir(cwd.c_str()) != 0) _exit(126);
        execl(sh, sh, "-c", cmd.c_str(), (char*)nullptr);
        _exit(127);
    }
    close(p[1]);
    if (devnull >= 0) close(devnull);
    if (pid < 0) {
        close(p[0]);
        reply(Json::object().set("done", true).set("code", -1).set("error", std::string("fork: ") + strerror(errno)));
        return;
    }
    job->pid = pid;
    std::string chunk;
    int64_t last_send = now_ms(), term_at = 0, stop_at = 0, exited_at = 0;
    bool timed_out = false, eof = false;
    int status = 0;
    pid_t done = 0;
    auto flush = [&] {
        if (!chunk.empty()) reply(Json::object().set("out", true), chunk);
        chunk.clear();
        last_send = now_ms();
    };
    while (!eof || !done) {
        int64_t now = now_ms();
        if (!term_at && ((timeout_ms > 0 && now - t0 > timeout_ms) || job->kill)) {
            timed_out = !job->kill;
            kill(-pid, SIGTERM);
            term_at = now;
        }
        if (term_at && !stop_at && now - term_at > 2000) {
            kill(-pid, SIGKILL);
            stop_at = now;
        }
        if (!done) {
            done = waitpid(pid, &status, WNOHANG);
            if (done) exited_at = now;
        }
        // Something it started may keep the output open: stop reading soon after it ends.
        if (done && !eof && now - exited_at > 300) break;
        if (eof) {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            continue;
        }
        struct pollfd pf{p[0], POLLIN, 0};
        if (poll(&pf, 1, 50) > 0) {
            char buf[32768];
            ssize_t n = read(p[0], buf, sizeof buf);
            if (n > 0) chunk.append(buf, (size_t)n);
            else if (n == 0 || errno != EINTR) eof = true;
        }
        if (chunk.size() >= 32768 || (!chunk.empty() && now_ms() - last_send > 100)) flush();
    }
    close(p[0]);
    flush();
    int code = WIFEXITED(status) ? WEXITSTATUS(status) : WIFSIGNALED(status) ? 128 + WTERMSIG(status) : -1;
    reply(Json::object().set("done", true).set("code", code).set("timed_out", timed_out));
    printf("  exit %d, %.1f s%s\n", code, (now_ms() - t0) / 1000.0, timed_out ? " (timed out)" : job->kill ? " (stopped)" : "");
    fflush(stdout);
}

// A command with a terminal of its own (bash -l when there is none), as
// sshd runs one: its output goes to the console as it comes.
void run_term(std::shared_ptr<Session> s, std::shared_ptr<Job> job, int64_t rid, std::string dir, std::string cmd, int rows, int cols) {
    auto reply = [&](Json h, std::string_view data = {}) {
        h["re"] = (double)rid;
        s->conn->send(h, data);
    };
    std::string cwd = inside(s->ws, dir);
    int m = cwd.empty() || !mkdirs(cwd) ? -1 : posix_openpt(O_RDWR | O_NOCTTY);
    const char* name = m >= 0 && grantpt(m) == 0 && unlockpt(m) == 0 ? ptsname(m) : nullptr;
    if (!name) {
        std::string why = cwd.empty() ? "not a folder in the workspace: " + dir : std::string("no terminal: ") + strerror(errno);
        if (m >= 0) close(m);
        reply(Json::object().set("done", true).set("error", why));
        return;
    }
    std::string slave = name;
    struct winsize wsz{};
    wsz.ws_row = (unsigned short)std::clamp(rows, 2, 1000);
    wsz.ws_col = (unsigned short)std::clamp(cols, 10, 1000);
    ioctl(m, TIOCSWINSZ, &wsz);
    const char* sh = access("/bin/bash", X_OK) == 0 ? "/bin/bash" : "/bin/sh";
    printf("$ %s   (a terminal%s)\n", cmd.empty() ? "bash" : utf8_truncate(cmd, 200).c_str(), dir.empty() ? "" : (", in " + dir).c_str());
    fflush(stdout);
    int64_t t0 = now_ms();
    pid_t pid = fork();
    if (pid == 0) {
        setsid();
        int fd = open(slave.c_str(), O_RDWR);
        if (fd < 0) _exit(127);
        ioctl(fd, TIOCSCTTY, 0);
        dup2(fd, 0);
        dup2(fd, 1);
        dup2(fd, 2);
        for (int i = 3; i < 1024; i++) close(i);
        for (int sig : {SIGPIPE, SIGINT, SIGQUIT, SIGTERM, SIGHUP, SIGCHLD}) signal(sig, SIG_DFL);
        setenv("TERM", "xterm-256color", 1);
        if (chdir(cwd.c_str()) != 0) _exit(126);
        if (cmd.empty()) execl(sh, sh, "-l", (char*)nullptr);
        else execl(sh, sh, "-lc", cmd.c_str(), (char*)nullptr);
        _exit(127);
    }
    if (pid < 0) {
        close(m);
        reply(Json::object().set("done", true).set("error", std::string("fork: ") + strerror(errno)));
        return;
    }
    job->pid = pid;
    job->master = m;
    int status = 0;
    pid_t done = 0;
    int64_t hup_at = 0, eof_at = 0, exit_at = 0;
    for (;;) {
        int64_t now = now_ms();
        if (job->kill && !hup_at) {
            kill(-pid, SIGHUP);   // the terminal was closed
            hup_at = now;
        }
        if (!done && (done = waitpid(pid, &status, WNOHANG)) != 0) exit_at = now;
        if (done && (eof_at || now - exit_at > 300)) break;   // something it started may hold the terminal
        if ((eof_at && now - eof_at > 2000) || (hup_at && now - hup_at > 2000)) {
            kill(-pid, SIGKILL);
            if (!done) waitpid(pid, &status, 0);
            break;
        }
        struct pollfd pf{m, POLLIN, 0};
        if (!eof_at && poll(&pf, 1, 20) > 0) {
            char buf[32768];
            ssize_t n = read(m, buf, sizeof buf);
            if (n > 0) reply(Json::object().set("out", true), std::string_view(buf, (size_t)n));
            else if (n == 0 || (errno != EINTR && errno != EAGAIN)) eof_at = now;   // EIO: the last one left the terminal
        } else if (eof_at) {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
    }
    job->master = -1;
    // What it wrote just before it ended.
    for (;;) {
        struct pollfd pf{m, POLLIN, 0};
        char buf[32768];
        ssize_t n = poll(&pf, 1, 0) > 0 ? read(m, buf, sizeof buf) : 0;
        if (n <= 0) break;
        reply(Json::object().set("out", true), std::string_view(buf, (size_t)n));
    }
    close(m);
    int code = WIFEXITED(status) ? WEXITSTATUS(status) : WIFSIGNALED(status) ? 128 + WTERMSIG(status) : -1;
    reply(Json::object().set("done", true).set("code", code));
    printf("  exit %d, %.1f s\n", code, (now_ms() - t0) / 1000.0);
    fflush(stdout);
}

void handle(std::shared_ptr<Session> s, const Json& h, std::string& data) {
    std::string op = h["op"].str();
    int64_t rid = h["rid"].integer();
    auto reply = [&](Json r, std::string_view d = {}) {
        r["re"] = (double)rid;
        r["done"] = true;
        s->conn->send(r, d);
    };
    auto fail = [&](const std::string& msg) { reply(Json::object().set("error", msg)); };
    if (op == "ping") {
        s->conn->send(Json::object().set("op", "pong"));
    } else if (op == "list") {
        std::string root = inside(s->ws, h["dir"].str());
        if (root.empty()) return fail("not a folder in the workspace");
        mkdirs(root);
        std::vector<std::string> pats;
        for (const auto& p : h["ignore"].elements()) pats.push_back(p.str());
        Json files = Json::array();
        size_t count = 0;
        list_into(root, "", pats, files, count);
        reply(Json::object().set("files", files));
    } else if (op == "hash") {
        Json out = Json::array();
        for (const auto& p : h["paths"].elements()) {
            std::string path = inside(s->ws, p.str()), text;
            out.push_back(!path.empty() && read_all(path, text) ? sha1_hex(text) : "");
        }
        reply(Json::object().set("sha", out));
    } else if (op == "get") {
        std::string path = inside(s->ws, h["path"].str()), text;
        struct stat st;
        if (path.empty() || stat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode) || !read_all(path, text))
            return fail("can't read " + h["path"].str() + (path.empty() ? "" : std::string(": ") + strerror(errno)));
        reply(Json::object().set("mtime", (double)mtime_us(st)), text);
    } else if (op == "put") {
        std::string path = inside(s->ws, h["path"].str()), err;
        struct stat st;
        if (path.empty() || !write_all(path, data, 0644, &err) || stat(path.c_str(), &st) != 0)
            return fail("can't write " + h["path"].str() + (err.empty() ? "" : ": " + err));
        reply(Json::object().set("mtime", (double)mtime_us(st)));
    } else if (op == "rm") {
        for (const auto& p : h["paths"].elements()) {
            std::string path = inside(s->ws, p.str());
            if (!path.empty()) unlink(path.c_str());
        }
        reply(Json::object());
    } else if (op == "exec") {
        auto job = std::make_shared<Job>();
        {
            Lock lk(s->mu);
            s->jobs[rid] = job;
        }
        s->running++;
        std::string dir = h["dir"].str(), cmd = h["cmd"].str();
        int64_t timeout = h["timeout"].integer(120000);
        std::thread([s, job, rid, dir, cmd, timeout] {
            run_job(s, job, rid, dir, cmd, timeout);
            {
                Lock lk(s->mu);
                s->jobs.erase(rid);
            }
            s->running--;
        }).detach();
    } else if (op == "term") {
        auto job = std::make_shared<Job>();
        {
            Lock lk(s->mu);
            s->jobs[rid] = job;
        }
        s->running++;
        std::string dir = h["dir"].str(), cmd = h["cmd"].str();
        int rows = (int)h["rows"].integer(24), cols = (int)h["cols"].integer(80);
        std::thread([s, job, rid, dir, cmd, rows, cols] {
            run_term(s, job, rid, dir, cmd, rows, cols);
            {
                Lock lk(s->mu);
                s->jobs.erase(rid);
            }
            s->running--;
        }).detach();
    } else if (op == "kill" || op == "term_in" || op == "term_size") {
        std::shared_ptr<Job> job;
        {
            Lock lk(s->mu);
            auto it = s->jobs.find(h["target"].integer());
            if (it != s->jobs.end()) job = it->second;
        }
        if (!job) return;
        int m = job->master;
        if (op == "kill") {
            job->kill = true;
        } else if (m >= 0 && op == "term_in") {
            for (size_t off = 0; off < data.size();) {
                ssize_t n = write(m, data.data() + off, data.size() - off);
                if (n > 0) off += (size_t)n;
                else if (n < 0 && errno == EAGAIN) std::this_thread::sleep_for(std::chrono::milliseconds(5));
                else if (n < 0 && errno != EINTR) break;
            }
        } else if (m >= 0) {
            struct winsize wsz{};
            wsz.ws_row = (unsigned short)std::clamp((int)h["rows"].integer(24), 2, 1000);
            wsz.ws_col = (unsigned short)std::clamp((int)h["cols"].integer(80), 10, 1000);
            ioctl(m, TIOCSWINSZ, &wsz);   // the program hears SIGWINCH
        }
    } else if (rid) {
        fail("this runner doesn't know \"" + op + "\": update OpenCodeNX on the PC");
    }
}

enum class Outcome { Lost, Unreachable, Refused, Stopped };

// Connects, serves until the connection ends, and says how it ended.
Outcome serve_once(const Saved& c, const std::string& ws, const Json& hello, const std::atomic<bool>* stop, bool& announced) {
    std::string base, host;
    int port;
    if (!parse_url(c.url, base, host, port)) return Outcome::Unreachable;
    int fd = dial(host, port, 5000);
    if (fd < 0) return Outcome::Unreachable;
    std::string nonce = platform::random_hex(16);
    std::string req = "GET /runner/connect?id=" + c.id + "&nonce=" + nonce + " HTTP/1.1\r\nHost: " + host + ":" + std::to_string(port) +
                      "\r\nUpgrade: opencodenx-runner\r\nConnection: Upgrade\r\n\r\n";
    std::string head;
    bool ok = ::send(fd, req.data(), req.size(), 0) == (ssize_t)req.size();
    int64_t end = now_ms() + 10000;
    while (ok && head.find("\r\n\r\n") == std::string::npos && head.size() < 16384) {   // a byte at a time: frames follow
        struct pollfd pf{fd, POLLIN, 0};
        char ch;
        if (now_ms() > end || poll(&pf, 1, 500) < 0) ok = false;
        else if (pf.revents & (POLLIN | POLLHUP)) {
            ok = ::recv(fd, &ch, 1, 0) == 1;
            if (ok) head += ch;
        }
    }
    if (!ok) {
        close(fd);
        return Outcome::Unreachable;
    }
    std::string console_nonce;
    for (const auto& l : split(head, '\n', false))
        if (starts_with(to_lower(l), "x-runner-nonce:")) console_nonce = trim(l.substr(15));
    if (!starts_with(head, "HTTP/1.1 101") || console_nonce.size() != 32) {
        bool refused = starts_with(head, "HTTP/1.1 403");
        close(fd);
        return refused ? Outcome::Refused : Outcome::Unreachable;
    }
    auto s = std::make_shared<Session>();
    s->ws = ws;
    s->conn = std::make_unique<Conn>(fd, session_key(c.key, nonce, console_nonce), false);
    Json h;
    std::string data;
    if (!s->conn->send(hello) || s->conn->recv(h, data, 15000) != 1 || h["op"].str() != "welcome") {
        s->conn->close();
        close(fd);
        return Outcome::Unreachable;   // the console couldn't open what we sealed: not our key any more?
    }
    if (!announced) {
        struct passwd* pw = getpwuid(getuid());
        printf("Connected to %s at %s. Commands its agent sends run here as %s, in %s.\n"
               "Stop with Ctrl+C.\n", c.name.c_str(), c.url.c_str(), pw ? pw->pw_name : "you", ws.c_str());
        announced = true;
    } else {
        printf("Connected again.\n");
    }
    fflush(stdout);
    int64_t last_rx = now_ms();
    Outcome how = Outcome::Lost;
    for (;;) {
        if (stop && stop->load()) {
            how = Outcome::Stopped;
            break;
        }
        int r = s->conn->recv(h, data, 500);
        if (r < 0) break;
        if (r == 0) {
            if (now_ms() - last_rx > 45000) break;   // the console pings every 15 s
            continue;
        }
        last_rx = now_ms();
        handle(s, h, data);
    }
    {
        Lock lk(s->mu);
        for (auto& j : s->jobs) j.second->kill = true;
    }
    s->conn->close();
    for (int i = 0; i < 100 && s->running > 0; i++) std::this_thread::sleep_for(std::chrono::milliseconds(50));
    close(fd);
    return how;
}

void sleep_unless(const std::atomic<bool>* stop, int ms) {
    for (int t = 0; t < ms && !(stop && stop->load()); t += 100) std::this_thread::sleep_for(std::chrono::milliseconds(100));
}

}  // namespace

int client_main(const std::vector<std::string>& args, const std::atomic<bool>* stop) {
    // The commands the console runs here can call this program back
    // ($OPENCODENX screenshot ...).
    char self[4096];
#ifdef __APPLE__
    uint32_t sl = sizeof self;
    if (_NSGetExecutablePath(self, &sl) == 0) setenv("OPENCODENX", self, 0);
#else
    ssize_t sl = readlink("/proc/self/exe", self, sizeof self - 1);
    if (sl > 0) {
        self[sl] = 0;
        setenv("OPENCODENX", self, 0);
    }
#endif
    std::string target, ws = home() + "/OpenCodeNX", name;
    bool forget = false;
    for (size_t i = 0; i < args.size(); i++) {
        const std::string& a = args[i];
        if ((a == "--workspace" || a == "--name") && i + 1 < args.size()) (a == "--name" ? name : ws) = args[++i];
        else if (a == "--forget") forget = true;
        else if (!a.empty() && a[0] == '-') {
            fprintf(stderr, "runner: unknown option %s\nUsage: opencodenx runner [URL | CODE] [--workspace DIR] [--name NAME] [--forget]\n", a.c_str());
            return 2;
        } else target = a;
    }
    if (forget) {
        store_saved({});
        printf("Forgot the consoles this PC was paired with (%s).\n", config_path().c_str());
        return 0;
    }
    if (name.empty()) {
        char h[256] = {0};
        gethostname(h, sizeof h - 1);
        name = h[0] ? h : "PC";
    }
    char real[4096];
    if (!mkdirs(ws) || !realpath(ws.c_str(), real)) {
        fprintf(stderr, "runner: can't use %s as the workspace: %s\n", ws.c_str(), strerror(errno));
        return 1;
    }
    ws = real;

    std::vector<Saved> saved = load_saved();
    if (!target.empty() || saved.empty()) {
        // Pairing: the URL in the console's QR code, or its code and a console found on the network.
        std::string code, base, host;
        int port;
        std::vector<Found> found;
        bool is_url = target.find("://") != std::string::npos || target.find('#') != std::string::npos || target.find('.') != std::string::npos ||
                      target.find(':') != std::string::npos;
        if (is_url) {
            code = code_from(target);
            if (!parse_url(target, base, host, port)) {
                fprintf(stderr, "runner: %s is not the console's address\n", target.c_str());
                return 2;
            }
            found.push_back({base, "", ""});
        } else {
            code = target;
            printf("Looking for the console on the network...\n");
            fflush(stdout);
            found = discover(1500);
            if (found.empty()) {
                fprintf(stderr, "No console answered. Is OpenCodeNX's Phone & PC server on? Or run\n"
                                "  opencodenx runner http://CONSOLE-IP:4096/auth/connect/CODE\nwith the link under its QR code.\n");
                return 1;
            }
        }
        if (code.empty()) {
            printf("Type the code shown on the console (Settings › Phone & PC): ");
            fflush(stdout);
            char line[128];
            if (!fgets(line, sizeof line, stdin)) return 1;
            code = trim(line);
        }
        printf("This lets the console's agent run commands on this PC, as you, and read and write\n"
               "files in %s. Pair only with a console you own.\n", ws.c_str());
        Saved got;
        std::string err;
        bool paired = false;
        for (const auto& f : found) {   // the code is good on one console only
            if (pair_with(f.url, code, name, got, &err)) {
                paired = true;
                break;
            }
        }
        if (!paired) {
            fprintf(stderr, "Pairing failed: %s\n", err.c_str());
            return 1;
        }
        std::vector<Saved> keep = {got};
        for (const auto& s : saved)
            if (s.console != got.console) keep.push_back(s);
        saved = keep;
        store_saved(saved);
        printf("Paired with %s as \"%s\".\n", got.name.c_str(), name.c_str());
        fflush(stdout);
    }

    Saved c = saved[0];
    Json hello = Json::object();
    hello["op"] = "hello";
    hello["os"] = os_name();
    char hn[256] = {0};
    gethostname(hn, sizeof hn - 1);
    hello["host"] = hn;
    hello["workspace"] = ws;
    hello["tools"] = find_tools();
    bool announced = false;
    int fails = 0;
    printf("Connecting to %s at %s...\n", c.name.c_str(), c.url.c_str());
    fflush(stdout);
    while (!(stop && stop->load())) {
        Outcome o = serve_once(c, ws, hello, stop, announced);
        if (o == Outcome::Stopped) break;
        if (o == Outcome::Refused) {
            fprintf(stderr, "The console doesn't know this PC any more (it was removed there). Pair again with\n"
                            "  opencodenx runner CODE\n");
            return 1;
        }
        if (o == Outcome::Lost) {
            printf("The connection ended; trying again...\n");
            fflush(stdout);
            fails = 0;
        } else if (++fails % 3 == 0) {
            // The console may have a new address: ask the network for it.
            for (const auto& f : discover(1500))
                if (f.console == c.console && f.url != c.url) {
                    c.url = f.url;
                    saved[0] = c;
                    store_saved(saved);
                    printf("The console is at %s now.\n", c.url.c_str());
                }
        }
        sleep_unless(stop, std::min(30000, 1000 << std::min(fails, 5)));
    }
    printf("Stopped.\n");
    return 0;
}

}  // namespace oc::runner
#endif
