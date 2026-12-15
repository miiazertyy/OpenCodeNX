// screenshot.cpp — `opencodenx screenshot`: a page as Chrome (or Chromium,
// Edge, Brave) shows it, saved as a PNG. It runs on the paired PC, where the
// console's browser tool asks for it through the runner: Chrome starts
// headless with a profile of its own, takes the console browser's cookies,
// loads the page and captures it, all over the DevTools protocol on a pipe
// (--remote-debugging-pipe: JSON messages ended by NUL bytes on fds 3 and 4).
// Not in the Switch build.
#ifndef __SWITCH__

#include <fcntl.h>
#include <ftw.h>
#include <glob.h>
#include <poll.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "json.hpp"
#include "screenshot.hpp"
#include "util.hpp"

namespace oc::screenshot {
namespace {

bool executable(const std::string& p) {
    struct stat st;
    return !p.empty() && stat(p.c_str(), &st) == 0 && S_ISREG(st.st_mode) && access(p.c_str(), X_OK) == 0;
}

std::string on_path(const std::string& name) {
    const char* path = getenv("PATH");
    for (const auto& d : split(path && *path ? path : "/usr/local/bin:/usr/bin:/bin", ':', false))
        if (!d.empty() && executable(d + "/" + name)) return d + "/" + name;
    return "";
}

std::string first_glob(const std::string& pattern) {
    glob_t g{};
    std::string found;
    if (glob(pattern.c_str(), 0, nullptr, &g) == 0)
        for (size_t i = g.gl_pathc; i-- > 0;)   // the newest version sorts last
            if (executable(g.gl_pathv[i])) { found = g.gl_pathv[i]; break; }
    globfree(&g);
    return found;
}

int remove_entry(const char* path, const struct stat*, int, struct FTW*) { return ::remove(path); }

// Reads one NUL-ended message from Chrome, waiting until `deadline`.
bool read_message(int fd, std::string& buf, std::string& msg, int64_t deadline) {
    while (true) {
        size_t z = buf.find('\0');
        if (z != std::string::npos) {
            msg = buf.substr(0, z);
            buf.erase(0, z + 1);
            return true;
        }
        int left = (int)(deadline - now_ms());
        if (left <= 0) return false;
        pollfd p{fd, POLLIN, 0};
        if (poll(&p, 1, left) <= 0) return false;
        char tmp[65536];
        ssize_t n = read(fd, tmp, sizeof tmp);
        if (n <= 0) return false;
        buf.append(tmp, (size_t)n);
    }
}

struct Chrome {
    pid_t pid = -1;
    int to = -1, from = -1;
    std::string buf, profile, session;
    int next_id = 1;
    std::vector<Json> events;

    bool send(const std::string& method, const Json& params, bool in_session) {
        Json m = Json::object();
        m["id"] = (double)next_id++;
        m["method"] = method;
        m["params"] = params.is_object() ? params : Json::object();
        if (in_session && !session.empty()) m["sessionId"] = session;
        std::string s = m.dump();
        s.push_back('\0');
        size_t off = 0;
        while (off < s.size()) {
            ssize_t n = write(to, s.data() + off, s.size() - off);
            if (n <= 0) return false;
            off += (size_t)n;
        }
        return true;
    }
    // Sends a command and waits for its answer; events that come first are kept.
    bool call(const std::string& method, const Json& params, Json& result, std::string& err, int64_t deadline, bool in_session = true) {
        int id = next_id;
        if (!send(method, params, in_session)) { err = "Chrome stopped"; return false; }
        std::string msg;
        while (read_message(from, buf, msg, deadline)) {
            Json j;
            if (!Json::parse(msg, j, nullptr, false)) continue;
            if (j.has("id") && j["id"].integer() == id) {
                if (j.has("error")) {
                    err = method + ": " + j["error"]["message"].str("failed");
                    return false;
                }
                result = j["result"];
                return true;
            }
            if (j.has("method")) events.push_back(j);
        }
        err = method + ": Chrome did not answer in time";
        return false;
    }
    // Waits for an event of the page; true when it came before `deadline`.
    bool wait_event(const std::string& method, int64_t deadline) {
        for (size_t i = 0; i < events.size(); i++)
            if (events[i]["method"].str() == method) {
                events.erase(events.begin() + (long)i);
                return true;
            }
        std::string msg;
        while (read_message(from, buf, msg, deadline)) {
            Json j;
            if (Json::parse(msg, j, nullptr, false) && j["method"].str() == method) return true;
        }
        return false;
    }
    ~Chrome() {
        if (to >= 0) close(to);
        if (from >= 0) close(from);
        if (pid > 0) {
            for (int i = 0; i < 30; i++) {
                if (waitpid(pid, nullptr, WNOHANG) == pid) { pid = -1; break; }
                usleep(100000);
            }
            if (pid > 0) {
                kill(-pid, SIGKILL);
                waitpid(pid, nullptr, 0);
            }
        }
        if (!profile.empty()) nftw(profile.c_str(), remove_entry, 16, FTW_DEPTH | FTW_PHYS);
    }
};

// A cookie-file line (curl's format) as a DevTools cookie.
bool cookie_of(const std::string& line, Json& c) {
    std::string l = line;
    bool http_only = false;
    if (starts_with(l, "#HttpOnly_")) { l = l.substr(10); http_only = true; }
    else if (l.empty() || l[0] == '#') return false;
    auto f = split(l, '\t', true);
    if (f.size() < 7) return false;
    c = Json::object();
    std::string domain = f[0];
    c["domain"] = domain;
    c["path"] = f[2].empty() ? "/" : f[2];
    c["secure"] = f[3] == "TRUE";
    c["httpOnly"] = http_only;
    c["name"] = f[5];
    c["value"] = f[6];
    int64_t exp = atoll(f[4].c_str());
    if (exp > 0) c["expires"] = (double)exp;
    return true;
}

}  // namespace

std::string find_chrome() {
    if (const char* e = getenv("CHROME_PATH"); e && executable(e)) return e;
    for (const char* n : {"google-chrome", "google-chrome-stable", "chromium", "chromium-browser", "microsoft-edge", "microsoft-edge-stable", "brave-browser", "chrome"}) {
        std::string p = on_path(n);
        if (!p.empty()) return p;
    }
    for (const char* p : {"/Applications/Google Chrome.app/Contents/MacOS/Google Chrome", "/Applications/Chromium.app/Contents/MacOS/Chromium",
                          "/Applications/Microsoft Edge.app/Contents/MacOS/Microsoft Edge", "/Applications/Brave Browser.app/Contents/MacOS/Brave Browser"})
        if (executable(p)) return p;
    // Playwright's browsers.
    std::string home = getenv("HOME") ? getenv("HOME") : "";
    std::vector<std::string> dirs;
    if (const char* pw = getenv("PLAYWRIGHT_BROWSERS_PATH")) dirs.push_back(pw);
    if (!home.empty()) dirs.push_back(home + "/.cache/ms-playwright"), dirs.push_back(home + "/Library/Caches/ms-playwright");
    dirs.push_back("/opt/pw-browsers");
    for (const auto& d : dirs)
        for (const char* tail : {"/chromium-*/chrome-linux/chrome", "/chromium-*/chrome-linux64/chrome", "/chromium-*/chrome-mac/Chromium.app/Contents/MacOS/Chromium"}) {
            std::string p = first_glob(d + tail);
            if (!p.empty()) return p;
        }
    return "";
}

bool capture(const Options& o, std::string& png, std::string& err) {
    std::string exe = o.chrome.empty() ? find_chrome() : o.chrome;
    if (exe.empty()) {
        err = "no Chrome, Chromium or Edge was found on this PC (install one, or set CHROME_PATH)";
        return false;
    }
    char tmpl[] = "/tmp/opencodenx-shot-XXXXXX";
    if (!mkdtemp(tmpl)) { err = std::string("no temporary folder: ") + strerror(errno); return false; }
    Chrome ch;
    ch.profile = tmpl;
    int in_pipe[2], out_pipe[2];   // in: Chrome reads (fd 3); out: Chrome writes (fd 4)
    if (pipe(in_pipe) != 0 || pipe(out_pipe) != 0) { err = strerror(errno); return false; }
    std::vector<std::string> args = {exe, "--headless=new", "--remote-debugging-pipe", "--user-data-dir=" + ch.profile, "--no-first-run",
                                     "--no-default-browser-check", "--disable-gpu", "--hide-scrollbars", "--mute-audio",
                                     "--disable-extensions", "--disable-background-networking", "--disable-sync",
                                     "--window-size=" + std::to_string(o.width) + "," + std::to_string(o.height)};
    if (geteuid() == 0) args.push_back("--no-sandbox");   // Chrome refuses to start as root otherwise
    if (!o.user_agent.empty()) args.push_back("--user-agent=" + o.user_agent);
    args.push_back("about:blank");
    ch.pid = fork();
    if (ch.pid < 0) { err = strerror(errno); return false; }
    if (ch.pid == 0) {
        setsid();
        int nul = open("/dev/null", O_RDWR);
        // Chrome's ends of the pipes go to fds 3 and 4, wherever they are now.
        int r = fcntl(in_pipe[0], F_DUPFD, 10), w = fcntl(out_pipe[1], F_DUPFD, 10);
        dup2(r, 3);
        dup2(w, 4);
        if (nul >= 0) { dup2(nul, 0); dup2(nul, 1); dup2(nul, 2); }
        for (int fd = 5; fd < 1024; fd++) close(fd);
        std::vector<char*> argv;
        for (auto& a : args) argv.push_back(a.data());
        argv.push_back(nullptr);
        execv(exe.c_str(), argv.data());
        _exit(127);
    }
    close(in_pipe[0]);
    close(out_pipe[1]);
    ch.to = in_pipe[1];
    ch.from = out_pipe[0];
    signal(SIGPIPE, SIG_IGN);

    int64_t deadline = now_ms() + (int64_t)o.timeout_ms;
    Json res;
    if (!ch.call("Target.createTarget", Json::object().set("url", "about:blank"), res, err, deadline, false)) return false;
    std::string target = res["targetId"].str();
    if (!ch.call("Target.attachToTarget", Json::object().set("targetId", target).set("flatten", true), res, err, deadline, false)) return false;
    ch.session = res["sessionId"].str();
    Json cookies = Json::array();
    for (const auto& line : o.cookies) {
        Json c;
        if (cookie_of(line, c)) cookies.push_back(c);
    }
    if (!ch.call("Network.enable", Json::object(), res, err, deadline)) return false;
    if (!cookies.elements().empty() && !ch.call("Network.setCookies", Json::object().set("cookies", cookies), res, err, deadline)) return false;
    Json metrics = Json::object();
    metrics["width"] = (double)o.width;
    metrics["height"] = (double)o.height;
    metrics["deviceScaleFactor"] = 1.0;
    metrics["mobile"] = false;
    if (!ch.call("Emulation.setDeviceMetricsOverride", metrics, res, err, deadline)) return false;
    if (!ch.call("Page.enable", Json::object(), res, err, deadline)) return false;
    if (!ch.call("Page.navigate", Json::object().set("url", o.url), res, err, deadline)) return false;
    if (!res["errorText"].str().empty()) {
        err = "Chrome could not open " + o.url + ": " + res["errorText"].str();
        return false;
    }
    if (!ch.wait_event("Page.loadEventFired", deadline)) {
        // A page that never finishes loading is captured as it stands.
    }
    // Late rendering: fonts, images and scripts that run after load.
    int64_t settle = std::min<int64_t>(now_ms() + o.wait_ms, deadline);
    while (now_ms() < settle) {
        std::string msg;
        if (!read_message(ch.from, ch.buf, msg, settle)) break;
    }
    if (o.full_page) {
        if (ch.call("Page.getLayoutMetrics", Json::object(), res, err, deadline)) {
            Json size = res.has("cssContentSize") ? res["cssContentSize"] : res["contentSize"];
            int h = (int)std::min<double>(size["height"].number(o.height), 16000);
            if (h > o.height) {
                metrics["height"] = (double)h;
                ch.call("Emulation.setDeviceMetricsOverride", metrics, res, err, deadline);
            }
        }
        err.clear();
    }
    Json shot = Json::object();
    shot["format"] = "png";
    if (o.full_page) shot["captureBeyondViewport"] = true;
    if (!ch.call("Page.captureScreenshot", shot, res, err, deadline)) return false;
    png = base64_decode(res["data"].str());
    ch.send("Browser.close", Json::object(), false);
    if (png.size() < 8) { err = "Chrome gave no image"; return false; }
    return true;
}

int main_command(const std::vector<std::string>& args) {
    Options o;
    std::string out, cookie_file, cookies_b64;
    for (size_t i = 0; i < args.size(); i++) {
        const std::string& a = args[i];
        auto val = [&]() -> std::string { return i + 1 < args.size() ? args[++i] : ""; };
        if (a == "--out" || a == "-o") out = val();
        else if (a == "--cookies") cookie_file = val();
        else if (a == "--cookies-b64") cookies_b64 = val();
        else if (a == "--width") o.width = std::max(200, atoi(val().c_str()));
        else if (a == "--height") o.height = std::max(200, atoi(val().c_str()));
        else if (a == "--full") o.full_page = true;
        else if (a == "--wait") o.wait_ms = std::max(0, atoi(val().c_str()));
        else if (a == "--timeout") o.timeout_ms = std::max(1000, atoi(val().c_str()) * 1000);
        else if (a == "--user-agent") o.user_agent = val();
        else if (a == "--chrome") o.chrome = val();
        else if (a == "--find") {
            std::string c = find_chrome();
            printf("%s\n", c.empty() ? "(none)" : c.c_str());
            return c.empty() ? 1 : 0;
        } else if (o.url.empty() && !starts_with(a, "-")) o.url = a;
        else {
            fprintf(stderr, "screenshot: unknown option %s\n", a.c_str());
            return 2;
        }
    }
    if (o.url.empty() || out.empty()) {
        fprintf(stderr, "Usage: opencodenx screenshot URL --out FILE.png [--width W] [--height H] [--full] [--cookies FILE]\n"
                        "                             [--wait MS] [--timeout S] [--user-agent UA] [--chrome PATH]\n"
                        "       opencodenx screenshot --find\n");
        return 2;
    }
    std::string text;
    if (!cookie_file.empty()) {
        FILE* f = fopen(cookie_file.c_str(), "rb");
        if (!f) { fprintf(stderr, "screenshot: %s: %s\n", cookie_file.c_str(), strerror(errno)); return 1; }
        char buf[65536];
        size_t n;
        while ((n = fread(buf, 1, sizeof buf, f)) > 0) text.append(buf, n);
        fclose(f);
    }
    if (!cookies_b64.empty()) text += "\n" + base64_decode(cookies_b64);
    for (const auto& l : split_lines(text))
        if (!trim(l).empty()) o.cookies.push_back(l);
    std::string png, err;
    if (!capture(o, png, err)) {
        fprintf(stderr, "screenshot: %s\n", err.c_str());
        return 1;
    }
    FILE* f = fopen(out.c_str(), "wb");
    if (!f || fwrite(png.data(), 1, png.size(), f) != png.size()) {
        fprintf(stderr, "screenshot: %s: %s\n", out.c_str(), strerror(errno));
        if (f) fclose(f);
        return 1;
    }
    fclose(f);
    printf("%s: %zu bytes\n", out.c_str(), png.size());
    return 0;
}

}  // namespace oc::screenshot

#endif
