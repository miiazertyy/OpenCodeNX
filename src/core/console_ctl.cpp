// console_ctl.cpp: see console_ctl.hpp.
#include "console_ctl.hpp"

#include <arpa/inet.h>
#include <netdb.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <thread>
#include <vector>

#include "lang.hpp"
#include "engine.hpp"
#include "http.hpp"
#include "util.hpp"
#include "vfs.hpp"
#include "zip.hpp"
#include "../platform/platform.hpp"

namespace oc {
namespace console {

namespace {

std::string conf_path(Engine& e) { return e.data_dir() + "/console-control.json"; }

Json read_conf(Engine& e) {
    std::string text;
    Json j;
    if (vfs::read_file(conf_path(e), text) && Json::parse(text, j) && j.is_object()) return j;
    return Json::object();
}

bool write_if_changed(const std::string& path, const std::string& data, bool& changed, std::string& err) {
    std::string old;
    changed = !vfs::read_file(path, old) || old != data;
    if (!changed) return true;
    vfs::mkdirs(vfs::dirname(path));
    if (!vfs::write_file(path, data)) { err = "can't write " + path; return false; }
    return true;
}

// A file another program loads while it may be read (the overlay, which
// nx-ovlloader loads when the Tesla menu opens): written beside it, then put
// in its place, so it's never read half written (error 2347-0004: the
// loader read a short file). Only when it changed.
bool install_whole(const std::string& path, const std::string& data) {
    std::string old;
    if (vfs::read_file(path, old) && old == data) return true;
    vfs::mkdirs(vfs::dirname(path));
    std::string tmp = path + ".new";
    if (!vfs::write_file(tmp, data)) return false;
    std::string back;
    if (!vfs::read_file(tmp, back) || back != data) {   // the SD card was full
        vfs::remove_file(tmp);
        return false;
    }
    // Renamed over it on the card itself (vfs::rename would copy into it).
    std::string err;
    if (!vfs::is_file(path)) {
        if (vfs::rename(tmp, path, &err)) return true;
    } else {
        std::string from = vfs::real(tmp), to = vfs::real(path);
        if (!from.empty() && !to.empty() && vfs::rename_real(from, to) == 0) return true;
    }
    vfs::remove_file(tmp);
    return false;
}

// Console control (the sysmodule, its chat agent, the overlay) runs on
// firmware 23.0.1 or later. Older: none of it is installed, and what was is
// taken away. "" when it may run, else why not.
std::string firmware_refusal() {
    std::string fw;
    if (platform::firmware_at_least(23, 0, 1, &fw)) return "";
    return "console control needs firmware 23.0.1 or later" + (fw.empty() ? std::string() : " (this console has " + fw + ")");
}

void take_away(Engine& e) {
    vfs::remove_file(std::string(kProgramDir) + "/flags/boot2.flag");
    vfs::remove_file(std::string(kOverlayDir) + "/opencodenx.ovl");
    if (!platform::is_switch()) return;
    if (platform::program_running(kAgentId)) platform::stop_program(kAgentId);
    if (platform::program_running(kProgramId)) platform::stop_program(kProgramId);
    (void)e;
}

// What went wrong the last time the app started the sysmodule ("" if it
// started), for diagnose().
std::mutex g_start_mu;
std::string g_start_error;
void set_start_error(const std::string& e) {
    std::lock_guard<std::mutex> g(g_start_mu);
    g_start_error = e;
}

// The newest crash report Atmosphere wrote for the sysmodule
// (/atmosphere/crash_reports/<time>_420000000000c0de.log), or "".
std::string newest_crash() {
    std::vector<vfs::Entry> files;
    if (!vfs::list_dir("/atmosphere/crash_reports", files)) return "";
    std::string best;
    for (const auto& f : files)
        if (!f.is_dir && ends_with(to_lower(f.name), "_420000000000c0de.log") && f.name > best) best = f.name;
    return best.empty() ? "" : "/atmosphere/crash_reports/" + best;
}

// The last line the sysmodule wrote to its log, or "".
std::string last_log_line(Engine& e) {
    std::string text;
    // logs/sysmodule.log; an older sysmodule, still running, writes sysmodule/web.log.
    if (!vfs::read_file(e.data_dir() + "/logs/sysmodule.log", text, 1u << 20) &&
        !vfs::read_file(e.data_dir() + "/sysmodule/web.log", text, 1u << 20))
        return "";
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) text.pop_back();
    size_t nl = text.rfind('\n');
    return trim(nl == std::string::npos ? text : text.substr(nl + 1));
}

// The Web UI's settings: the sysmodule looks there whether the app is
// open, and its chat agent answers there while the app is closed.
void put_web(Engine& e, Json& c) {
    const Config& cfg = e.config();
    Json w = Json::object();
    w["on"] = cfg.server_enabled;
    w["port"] = (double)cfg.server_port;
    w["agent"] = cfg.chat_when_closed;
    c["web"] = w;
}

// The chat agent, and copies of what it reads from the app's bundle (the
// WebUI's fonts and scripts, the model list): it runs without the app, so
// it reads them from the SD card. Copied again when the app changes.
void install_agent(Engine& e) {
    std::string nsp;
    if (!zip::read_bundled("romfs:/sysmodule/agentd.nsp", nsp, 16u << 20) || nsp.empty()) return;
    bool ch;
    std::string err;
    if (!write_if_changed(std::string(kAgentDir) + "/exefs.nsp", nsp, ch, err)) return;
    std::string dir = e.config().data_dir + "/agentd/romfs", stamp;
    if (vfs::read_file(dir + "/version", stamp) && stamp == APP_VERSION) return;
    vfs::mkdirs(dir + "/web");
    std::vector<vfs::Entry> files;
    vfs::list_dir("romfs:/web", files);
    for (const auto& f : files) {
        std::string data;
        if (!f.is_dir && vfs::read_file("romfs:/web/" + f.name, data, 16u << 20)) write_if_changed(dir + "/web/" + f.name, data, ch, err);
    }
    std::string tsv, gz;
    if (zip::read_bundled("romfs:/models.tsv", tsv, 16u << 20) && zip::gzip(tsv, gz)) write_if_changed(dir + "/models.tsv.gz", gz, ch, err);
    if (zip::read_bundled("romfs:/lang.tsv", tsv) && zip::gzip(tsv, gz)) write_if_changed(dir + "/lang.tsv.gz", gz, ch, err);
    vfs::write_file(dir + "/version", APP_VERSION);
}

uint64_t mono_ms() {
    return (uint64_t)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// Waits for fd in short steps (each wait holds one of the app's few network
// sessions): 1 when it is ready, 0 at the deadline, -1 on an error, -2 when
// cancel was set.
int wait_fd(int fd, short ev, uint64_t deadline, const std::atomic<bool>* cancel = nullptr) {
    for (;;) {
        if (cancel && cancel->load()) return -2;
        uint64_t n = mono_ms();
        if (n >= deadline) return 0;
        pollfd p{fd, ev, 0};
        int r = poll(&p, 1, (int)std::min<uint64_t>(100, deadline - n));
        if (r < 0 && errno == EINTR) continue;
        if (r < 0) return -1;
        if (r > 0) return 1;
    }
}

std::string header_value(const std::string& head, const char* name) {
    std::string low = head;
    for (auto& c : low) c = (char)tolower((unsigned char)c);
    std::string key = std::string("\r\n") + name + ":";
    size_t i = low.find(key);
    if (i == std::string::npos) return "";
    i += key.size();
    size_t e = head.find("\r\n", i);
    std::string v = head.substr(i, e == std::string::npos ? std::string::npos : e - i);
    while (!v.empty() && (v[0] == ' ' || v[0] == '\t')) v.erase(0, 1);
    while (!v.empty() && (v.back() == ' ' || v.back() == '\t')) v.pop_back();
    return v;
}

constexpr const char* kStopped = "stopped";   // by Target::cancel

// One HTTP/1.0 exchange with the sysmodule over a plain socket. No curl in
// between, and a failure says how far it got. connected: whether the
// connection was made (when it wasn't, another address may work).
Reply raw_call(const std::string& host, int port, const std::string& method, const std::string& path, const std::string& token,
               const std::string& body, long timeout_sec, bool& connected, const std::atomic<bool>* cancel) {
    Reply r;
    connected = false;
    std::string where = host + ":" + std::to_string(port);
    auto fail = [&](const std::string& why) {
        r.cause = why;
        return r;
    };
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
    if (inet_pton(AF_INET, host.c_str(), &a.sin_addr) != 1) return fail("the address " + host + " isn't an IPv4 address");
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return fail(std::string("the app got no socket (") + strerror(errno) + ")");
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
    uint64_t t0 = mono_ms();
    uint64_t deadline = t0 + (uint64_t)(timeout_sec > 0 ? timeout_sec : 30) * 1000;
    if (connect(fd, (sockaddr*)&a, sizeof a) != 0) {
        if (errno != EINPROGRESS && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
            std::string e = strerror(errno);
            close(fd);
            return fail("connecting to " + where + " failed: " + e);
        }
        int w = wait_fd(fd, POLLOUT, std::min(deadline, t0 + 3000));
        int soerr = 0;
        socklen_t sl = sizeof soerr;
        if (w > 0 && getsockopt(fd, SOL_SOCKET, SO_ERROR, &soerr, &sl) != 0) soerr = errno;
        if (w <= 0 || soerr) {
            close(fd);
            return fail(w == 0 ? "connecting to " + where + " took over 3 s"
                               : "connecting to " + where + " failed: " + strerror(soerr ? soerr : errno));
        }
    }
    connected = true;
    std::string req = method + " " + path + " HTTP/1.0\r\nHost: " + where + "\r\nConnection: close\r\n";
    if (!token.empty()) req += "Authorization: Bearer " + token + "\r\n";
    if (!body.empty() || method == "POST" || method == "PUT")
        req += "Content-Type: application/json\r\nContent-Length: " + std::to_string(body.size()) + "\r\n";
    req += "\r\n";
    req += body;
#ifdef MSG_NOSIGNAL
    const int flags = MSG_NOSIGNAL;
#else
    const int flags = 0;
#endif
    for (size_t off = 0; off < req.size();) {
        ssize_t n = send(fd, req.data() + off, req.size() - off, flags);
        if (n > 0) {
            off += (size_t)n;
            continue;
        }
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) && wait_fd(fd, POLLOUT, deadline) > 0) continue;
        std::string e = n < 0 ? strerror(errno) : "timed out";
        close(fd);
        return fail("connected to " + where + ", but sending the request failed (" + e + ")");
    }
    std::string in;
    size_t head = std::string::npos, want = std::string::npos;
    std::string stopped;
    for (;;) {
        if (head != std::string::npos && want != std::string::npos && in.size() >= head + 4 + want) break;
        char buf[16384];
        ssize_t n = recv(fd, buf, sizeof buf, 0);
        if (n > 0) {
            in.append(buf, (size_t)n);
            if (head == std::string::npos && (head = in.find("\r\n\r\n")) != std::string::npos) {
                std::string cl = header_value(in.substr(0, head + 2), "content-length");
                if (!cl.empty()) want = (size_t)strtoull(cl.c_str(), nullptr, 10);
            }
            if (in.size() > (size_t)(16u << 20)) {
                stopped = "the answer is over 16 MB";
                break;
            }
            continue;
        }
        if (n == 0) break;   // closed: the end of the answer
        if ((errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
            int w = wait_fd(fd, POLLIN, deadline, cancel);
            if (w > 0) continue;
            if (w == -2) {
                close(fd);
                return fail(kStopped);
            }
            stopped = w == 0 ? "timed out" : strerror(errno);
            break;
        }
        stopped = strerror(errno);
        break;
    }
    close(fd);
    long secs = (long)((mono_ms() - t0 + 500) / 1000);
    if (head == std::string::npos) {
        if (in.empty())
            return fail("connected to " + where + " and sent the request, but " +
                        (stopped.empty() ? std::string("it closed the connection without answering")
                         : stopped == "timed out" ? "no answer came in " + std::to_string(secs) + " s"
                                                  : "the connection failed (" + stopped + ")"));
        return fail("connected to " + where + ", but the answer stopped after " + std::to_string(in.size()) + " bytes" +
                    (stopped.empty() ? "" : " (" + stopped + ")"));
    }
    if (in.compare(0, 5, "HTTP/") != 0) return fail("connected to " + where + ", but what came back isn't HTTP");
    size_t sp = in.find(' ');
    r.status = sp == std::string::npos ? 0 : strtol(in.c_str() + sp + 1, nullptr, 10);
    std::string hd = in.substr(0, head + 2);
    r.type = header_value(hd, "content-type");
    r.body = in.substr(head + 4, want == std::string::npos ? std::string::npos : want);
    if (want != std::string::npos && r.body.size() < want)
        return fail("connected to " + where + ", but the answer stopped after " + std::to_string(r.body.size()) + " of " +
                    std::to_string(want) + " bytes" + (stopped.empty() ? "" : " (" + stopped + ")"));
    return r;
}

// The address that answered last: 127.0.0.1 normally, the console's own
// address on the local network when this console doesn't let the app reach
// the sysmodule on 127.0.0.1.
std::mutex g_via_mu;
std::string g_via;
std::string g_last_cause;   // what the last failed request to it got

}  // namespace

std::string Reply::message() const {
    if (!error.empty()) return error;
    std::string m = json["error"].str();
    if (!m.empty()) return m;
    return "the OpenCodeNX sysmodule answered " + std::to_string(status);
}

bool target(Engine& e, Target& t, std::string& err) {
    t = Target();
    const char* env = getenv("OCNXD_URL");
    std::string url = env && *env ? env : e.config().raw["console"]["url"].str();
    if (!url.empty()) {
        while (!url.empty() && url.back() == '/') url.pop_back();
        if (url.find("://") == std::string::npos) url = "http://" + url;
        if (url.find(':', url.find("://") + 3) == std::string::npos) url += ":" + std::to_string(kPort);
        const char* tok = getenv("OCNXD_TOKEN");
        t.base = url;
        t.token = tok && *tok ? tok : e.config().raw["console"]["token"].str();
        return true;
    }
    Json c = read_conf(e);
    if (!c["enabled"].boolean(true) || c["token"].str().size() < 16) {
        err = platform::is_switch()
                  ? "Console control is off. Turn it on in Settings, Console control (it installs and starts the OpenCodeNX sysmodule)."
                  : "No console is set up. Turn on Console control on the console (Settings, Console control, Local network), then put "
                    "its address and token in opencodenx.json: \"console\": {\"url\": \"http://CONSOLE-IP:4097\", \"token\": \"...\"}.";
        return false;
    }
    t.port = (int)c["port"].integer(kPort);
    t.lan = c["lan"].boolean(false);
    {
        std::lock_guard<std::mutex> g(g_via_mu);
        t.host = t.lan && !g_via.empty() ? g_via : "127.0.0.1";
    }
    t.base = "http://" + t.host + ":" + std::to_string(t.port);
    t.token = c["token"].str();
    t.local = true;
    t.engine = &e;
    return true;
}

int open_websocket(const Target& t, const std::string& path, const std::string& ws_key, std::string& err) {
    std::string host = t.host;
    int port = t.port;
    if (host.empty()) {
        // A console on the network: http://ADDRESS:PORT
        std::string b = t.base;
        if (b.compare(0, 7, "http://") != 0) { err = "the live view needs an http:// address for the console"; return -1; }
        b = b.substr(7);
        b = b.substr(0, b.find('/'));
        size_t colon = b.rfind(':');
        host = b.substr(0, colon);
        port = colon == std::string::npos ? 80 : atoi(b.c_str() + colon + 1);
    }
    std::vector<std::string> hosts{host};
    if (t.local && t.lan && platform::is_switch()) {
        std::string ip = platform::local_ip();
        if (!ip.empty() && ip != host && ip != "0.0.0.0") hosts.push_back(ip);
    }
    for (const auto& h : hosts) {
        addrinfo hints{}, *res = nullptr;
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_STREAM;
        if (getaddrinfo(h.c_str(), std::to_string(port).c_str(), &hints, &res) != 0 || !res) {
            err = "the console's address " + h + " can't be found";
            continue;
        }
        int fd = socket(AF_INET, SOCK_STREAM, 0);
        if (fd < 0) {
            freeaddrinfo(res);
            err = std::string("the app got no socket (") + strerror(errno) + ")";
            return -1;
        }
        fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
        bool ok = connect(fd, res->ai_addr, res->ai_addrlen) == 0;
        freeaddrinfo(res);
        if (!ok && (errno == EINPROGRESS || errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
            int soerr = 0;
            socklen_t sl = sizeof soerr;
            ok = wait_fd(fd, POLLOUT, mono_ms() + 3000) > 0 && getsockopt(fd, SOL_SOCKET, SO_ERROR, &soerr, &sl) == 0 && !soerr;
        }
        if (!ok) {
            close(fd);
            err = "connecting to " + h + ":" + std::to_string(port) + " failed";
            continue;
        }
        fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) & ~O_NONBLOCK);
        std::string req = "GET " + path + (path.find('?') == std::string::npos ? "?" : "&") + "token=" + t.token +
                          " HTTP/1.1\r\nHost: " + h + ":" + std::to_string(port) +
                          "\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Version: 13\r\nSec-WebSocket-Key: " + ws_key +
                          "\r\n\r\n";
#ifdef MSG_NOSIGNAL
        const int flags = MSG_NOSIGNAL;
#else
        const int flags = 0;
#endif
        size_t off = 0;
        while (off < req.size()) {
            ssize_t n = send(fd, req.data() + off, req.size() - off, flags);
            if (n <= 0 && errno != EINTR) break;
            if (n > 0) off += (size_t)n;
        }
        if (off < req.size()) {
            close(fd);
            err = "the request to the sysmodule couldn't be sent";
            continue;
        }
        return fd;
    }
    return -1;
}

Reply call(const Target& t, const std::string& method, const std::string& path, const std::string& body, long timeout) {
    if (t.local && !t.host.empty()) {
        // The sysmodule on this console: a plain socket, then (when that
        // address can't be reached and it listens on the local network) the
        // console's own address.
        bool connected = false;
        Reply r = raw_call(t.host, t.port, method, path, t.token, body, timeout, connected, t.cancel);
        if (!r.cause.empty() && !connected && r.cause.find("reset") != std::string::npos) {
            // Turned away while it was out of sockets for a moment: once more.
            std::this_thread::sleep_for(std::chrono::milliseconds(300));
            Reply again = raw_call(t.host, t.port, method, path, t.token, body, timeout, connected, t.cancel);
            if (again.cause.empty() || connected) r = std::move(again);
        }
        std::string host = t.host;
        if (!r.cause.empty() && !connected && t.lan && platform::is_switch()) {
            std::string ip = platform::local_ip();
            if (!ip.empty() && ip != host && ip != "0.0.0.0") {
                bool c2 = false;
                Reply r2 = raw_call(ip, t.port, method, path, t.token, body, timeout, c2, t.cancel);
                if (r2.cause.empty() || c2) {
                    r2.cause = r2.cause.empty() ? "" : r2.cause + "; before that, " + r.cause;
                    r = std::move(r2);
                    host = ip;
                } else {
                    r.cause += "; and " + r2.cause;
                }
            }
        }
        if (r.cause == kStopped) {
            r.error = "Stopped.";
            return r;
        }
        {
            std::lock_guard<std::mutex> g(g_via_mu);
            if (r.cause.empty()) {
                g_via = host == "127.0.0.1" ? "" : host;
                g_last_cause.clear();
            } else {
                g_last_cause = r.cause;
            }
        }
        if (!r.cause.empty()) {
            r.error = "the OpenCodeNX sysmodule isn't answering: " + r.cause;
            if (t.engine) {
                std::string why = diagnose(*t.engine);
                if (!why.empty()) r.error += " (" + why + ")";
            }
            return r;
        }
        if (r.type.find("json") != std::string::npos) Json::parse(r.body, r.json);
        if (r.status == 401) r.json["error"] = "the OpenCodeNX sysmodule turned the token down (check the token in Settings, Console control)";
        return r;
    }
    http::Request rq;
    rq.method = method;
    rq.url = t.base + path;
    rq.body = body;
    rq.timeout_sec = timeout;
    rq.connect_timeout_sec = 5;
    rq.follow_redirects = false;
    rq.max_body = 8u << 20;
    rq.cancel = t.cancel;
    if (!t.token.empty()) rq.headers.push_back({"Authorization", "Bearer " + t.token});
    if (!body.empty()) rq.headers.push_back({"Content-Type", "application/json"});
    http::Response rs = http::perform(rq);
    Reply r;
    if (!rs.error.empty()) {
        r.cause = rs.error;
        if (t.cancel && t.cancel->load()) {
            r.error = "Stopped.";
            return r;
        }
        r.error = "the OpenCodeNX sysmodule isn't answering at " + t.base + " (" + rs.error +
                  (t.local ? "; Settings, Console control: is it on? It needs Atmosphere.)" : ")");
        if (t.local && t.engine) {
            std::string why = diagnose(*t.engine);
            if (!why.empty()) r.error = "the OpenCodeNX sysmodule isn't answering at " + t.base + " (" + rs.error + "): " + why;
        }
        return r;
    }
    r.status = rs.status;
    r.body = std::move(rs.body);
    r.type = rs.header("Content-Type");
    if (r.type.find("json") != std::string::npos) Json::parse(r.body, r.json);
    if (r.status == 401) r.json["error"] = "the OpenCodeNX sysmodule turned the token down (check the token in Settings, Console control)";
    return r;
}

namespace {
std::mutex g_pad_mu;
std::map<std::string, bool> g_pad;   // sessions that used the virtual controller; true: told it's elsewhere

void pad_say(Engine& e, const std::string& session, const char* state) {
    Target t;
    std::string err;
    if (!target(e, t, err)) return;
    call(t, "POST", "/v1/input/controller", Json::object().set("who", session).set("state", state).dump(), 3);
}
}  // namespace

void pad_used(const std::string& session) {
    std::lock_guard<std::mutex> g(g_pad_mu);
    g_pad[session] = false;
}

void pad_elsewhere(Engine& e, const std::string& session) {
    {
        std::lock_guard<std::mutex> g(g_pad_mu);
        auto it = g_pad.find(session);
        if (it == g_pad.end() || it->second) return;
        it->second = true;
    }
    pad_say(e, session, "idle");
}

void pad_done(Engine& e, const std::string& session, bool stopped) {
    {
        std::lock_guard<std::mutex> g(g_pad_mu);
        if (!g_pad.erase(session)) return;
    }
    pad_say(e, session, stopped ? "off" : "done");
}

Json state(Engine& e) {
    Json s = Json::object();
    Json c = read_conf(e);
    s["here"] = platform::is_switch();
    std::string old_fw = firmware_refusal();
    if (!old_fw.empty()) {
        s["firmware_ok"] = false;
        s["problem"] = std::string(1, (char)toupper((unsigned char)old_fw[0])) + old_fw.substr(1) + ".";
        s["enabled"] = false;
        s["running"] = false;
        s["app_build"] = APP_VERSION;
        return s;
    }
    s["firmware_ok"] = true;
    s["installed"] = vfs::is_file(std::string(kProgramDir) + "/exefs.nsp");
    s["boot"] = vfs::is_file(std::string(kProgramDir) + "/flags/boot2.flag");
    // The overlay, and what loads it: nx-ovlloader and a menu for overlays.
    s["overlay"] = vfs::is_file(std::string(kOverlayDir) + "/opencodenx.ovl");
    s["overlay_loader"] = vfs::is_dir("/atmosphere/contents/420000000007E51A") && vfs::is_file(std::string(kOverlayDir) + "/ovlmenu.ovl");
    s["enabled"] = c["enabled"].boolean(true) && c["token"].str().size() >= 16;
    s["lan"] = c["lan"].boolean(false);
    s["port"] = (double)c["port"].integer(kPort);
    s["token"] = c["token"].str();
    Target t;
    std::string err;
    s["running"] = false;
    std::string got;   // what the app's request to it got
    if (target(e, t, err)) {
        Reply r = call(t, "GET", "/v1/ping", "", 3);
        if (t.local) target(e, t, err);   // the address that answered
        s["url"] = t.base;
        s["remote"] = !t.local;
        if (r.ok()) {
            s["running"] = true;
            s["version"] = r.json["version"].str();
            s["build"] = r.json["build"].str();
        } else {
            got = !r.cause.empty() ? r.cause : "an answer with HTTP " + std::to_string(r.status) + (r.body.empty() ? "" : ": " + r.body.substr(0, 120));
        }
    }
    if (!s["running"].boolean() && s["enabled"].boolean() && platform::is_switch()) {
        // In sentences, for the menu, and kept in a file to send.
        std::string why = diagnose(e);
        if (!why.empty()) why[0] = (char)toupper((unsigned char)why[0]);
        std::string p = why + ".";
        if (!got.empty()) p += " The app's request to it: " + got + ".";
        s["problem"] = p;
        std::string log = e.data_dir() + "/logs/console-control.log";
        std::string old;
        vfs::read_file(log, old);
        if (old.size() > 32 * 1024) old = old.substr(old.size() - 16 * 1024);
        if (old.find(p) == std::string::npos) {
            old += local_time_string(now_ms()) + "  " + p + "\n";
            vfs::write_file(log, old);
        }
    }
    if (platform::is_switch()) s["address"] = platform::local_ip();
    s["app_build"] = APP_VERSION;
    return s;
}

namespace {
const uint64_t kStartNeeds = 9ull << 20;
std::string mb1(uint64_t b) {
    char t[32];
    snprintf(t, sizeof t, "%.1f MB", (double)b / 1048576.0);
    return t;
}
}  // namespace

void share_language(Engine& e) {
    std::string code = lang::resolve(e.config().menu_language), err;
    bool ch;
    write_if_changed(e.data_dir() + "/console/language.txt", code + "\n" + lang::table(code, 'o'), ch, err);
}

bool enable(Engine& e, bool lan, std::string& err) {
    err = firmware_refusal();
    if (!err.empty()) {
        take_away(e);
        return false;
    }
    std::string dir = kProgramDir;
    bool updated = false;
    std::string nsp;
    if (zip::read_bundled("romfs:/sysmodule/exefs.nsp", nsp, 16u << 20) && !nsp.empty()) {
        if (!write_if_changed(dir + "/exefs.nsp", nsp, updated, err)) return false;
        std::string tb;
        bool ch;
        if (zip::read_bundled("romfs:/sysmodule/toolbox.json", tb)) write_if_changed(dir + "/toolbox.json", tb, ch, err);
    } else if (platform::is_switch() && !vfs::is_file(dir + "/exefs.nsp")) {
        err = "this build of OpenCodeNX doesn't carry its sysmodule";
        return false;
    }
    install_agent(e);
    // The in-game overlay, for nx-ovlloader (the Tesla menu or Ultrahand).
    std::string ovl;
    if (zip::read_bundled("romfs:/sysmodule/opencodenx.ovl", ovl, 8u << 20) && !ovl.empty()) {
        install_whole(std::string(kOverlayDir) + "/opencodenx.ovl", ovl);
    }
    // Turned on again (or restarted): what it wrote when it turned itself off
    // or ended goes.
    vfs::remove_file(e.data_dir() + "/sysmodule/disabled.txt");
    vfs::remove_file(e.data_dir() + "/sysmodule/stopped.txt");
    vfs::write_file(e.data_dir() + "/sysmodule/boot-guard", "0");
    vfs::mkdirs(dir + "/flags");
    if (!vfs::is_file(dir + "/flags/boot2.flag") && !vfs::write_file(dir + "/flags/boot2.flag", "")) {
        err = "can't write " + dir + "/flags/boot2.flag";
        return false;
    }
    Json c = read_conf(e);
    if (c["token"].str().size() < 16) c["token"] = platform::random_hex(16);
    c["enabled"] = true;
    c["lan"] = lan;
    if (!c["port"].is_number()) c["port"] = kPort;
    put_web(e, c);
    if (!vfs::write_file(conf_path(e), c.dump(2) + "\n")) { err = "can't write " + conf_path(e); return false; }
    if (!platform::is_switch()) return true;
    // Running, but not the build this app carries (an older one kept
    // running): replaced too.
    if (!updated && platform::program_running(kProgramId)) {
        Target t;
        std::string e2;
        if (target(e, t, e2)) {
            Reply r = call(t, "GET", "/v1/ping", "", 2);
            if (r.ok() && r.json["build"].str() != APP_VERSION) updated = true;
        }
    }
    if (updated && platform::program_running(kProgramId)) {
        platform::stop_program(kProgramId);
        for (int i = 0; i < 30 && platform::program_running(kProgramId); i++) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    // It takes about 2.5 MB of the memory every sysmodule shares, and leaves
    // 6 MB: at 0 the console crashes.
    uint64_t sys_free = 0, sys_total = 0;
    if (!platform::program_running(kProgramId) && platform::system_memory(sys_free, sys_total) && sys_free < kStartNeeds) {
        err = "the console has " + mb1(sys_free) + " of system memory free (other sysmodules use the rest), and the OpenCodeNX "
              "sysmodule starts only with " + mb1(kStartNeeds) + " free: about 2.5 MB for itself and 6 MB left for games and the "
              "system. Remove a sysmodule you don't use, or restart the console";
        set_start_error(err);
        return false;
    }
    if (!platform::start_program(kProgramId, &err)) {
        set_start_error(err);
        err = "the OpenCodeNX sysmodule is installed and starts with the console; starting it now: " + err;
        return false;
    }
    set_start_error("");
    // It looks at its settings every two seconds.
    Target t;
    std::string e2;
    if (target(e, t, e2)) {
        auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (std::chrono::steady_clock::now() < until) {
            if (call(t, "GET", "/v1/ping", "", 2).ok()) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
    }
    return true;
}

bool disable(Engine& e, std::string& err) {
    Json c = read_conf(e);
    c["enabled"] = false;
    if (!vfs::write_file(conf_path(e), c.dump(2) + "\n")) { err = "can't write " + conf_path(e); return false; }
    vfs::remove_file(std::string(kProgramDir) + "/flags/boot2.flag");
    vfs::remove_file(std::string(kOverlayDir) + "/opencodenx.ovl");
    if (platform::is_switch()) platform::stop_program(kProgramId);
    return true;
}

bool stop_agent(Engine& e) {
    if (!platform::is_switch() || !platform::program_running(kAgentId)) return true;
    std::string tok = control_token(e);
    if (!tok.empty()) {
        Target t;
        t.base = "http://127.0.0.1:" + std::to_string(e.config().server_port);
        t.token = tok;
        if (call(t, "POST", "/agentd/quit", "{\"give_back\":false}", 3).ok())
            for (int i = 0; i < 50 && platform::program_running(kAgentId); i++) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    if (platform::program_running(kAgentId)) {
        platform::stop_program(kAgentId);
        for (int i = 0; i < 20 && platform::program_running(kAgentId); i++) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    return !platform::program_running(kAgentId);
}

void startup(Engine& e) {
    bool fresh = !vfs::is_file(conf_path(e));
    Json c = read_conf(e);
    if (!fresh && !(c["enabled"].boolean(true) && c["token"].str().size() >= 16)) return;   // turned off
    // It turned itself off after the console crashed as it started: only
    // Restart the sysmodule (or turning it off and on) starts it again.
    std::string off;
    if (vfs::read_file(e.data_dir() + "/sysmodule/disabled.txt", off) && !off.empty()) {
        set_start_error("it turned itself off: " + off);
        return;
    }
    // A chat agent left running without its sysmodule: its memory and port go.
    {
        Target t;
        std::string e1;
        if (platform::is_switch() && platform::program_running(kAgentId) && (!target(e, t, e1) || !call(t, "GET", "/v1/ping", "", 3).ok()))
            stop_agent(e);
    }
    std::string err;
    if (!enable(e, c["lan"].boolean(false), err)) {
        if (!err.empty()) {
            std::lock_guard<std::mutex> g(g_start_mu);
            if (g_start_error.empty()) g_start_error = err;
        }
        return;
    }
    // Running but not answering (stuck): started again, once.
    Target t;
    std::string e2;
    if (!platform::is_switch() || !target(e, t, e2) || call(t, "GET", "/v1/ping", "", 3).ok()) return;
    if (!platform::program_running(kProgramId)) return;
    if (!restart(e, err)) set_start_error("it was running without answering, and after a restart: " + err);
}

std::string diagnose(Engine& e) {
    if (!platform::is_switch()) return "";
    std::string dir = kProgramDir;
    if (!vfs::is_file(dir + "/exefs.nsp")) return "it isn't installed (" + dir + "/exefs.nsp is missing): turn Console control off and on";
    std::string start;
    {
        std::lock_guard<std::mutex> g(g_start_mu);
        start = g_start_error;
    }
    std::string crash = newest_crash();
    if (!platform::program_running(kProgramId)) {
        std::string why = "it isn't running";
        std::string own;   // it ended for lack of memory, and wrote why
        vfs::read_file(e.data_dir() + "/sysmodule/stopped.txt", own);
        if (!start.empty() && (start.rfind("it turned itself off", 0) == 0 || start.rfind("the console has", 0) == 0)) why += ": " + start;
        else if (!start.empty()) why += ": the console wouldn't start it (" + start + ")";
        else if (!own.empty()) why += ": " + own;
        else if (!crash.empty()) why += ": it stopped with an error (Atmosphere's report: " + crash + ")";
        if (!vfs::is_file(dir + "/flags/boot2.flag")) why += "; it isn't set to start with the console";
        return why;
    }
    std::string last = last_log_line(e);
    return "it is running but doesn't answer" + (last.empty() ? std::string(" and wrote no log") : " (its log ends with: " + last + ")") +
           (crash.empty() ? "" : "; Atmosphere has a crash report: " + crash);
}

bool restart(Engine& e, std::string& err) {
    if (platform::is_switch() && platform::program_running(kProgramId)) {
        platform::stop_program(kProgramId);
        for (int i = 0; i < 30 && platform::program_running(kProgramId); i++) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    Json c = read_conf(e);
    if (!enable(e, c["lan"].boolean(false), err)) return false;
    Target t;
    std::string e2;
    if (platform::is_switch() && target(e, t, e2) && !call(t, "GET", "/v1/ping", "", 3).ok()) {
        err = diagnose(e);
        if (err.empty()) err = "it started but doesn't answer yet";
        return false;
    }
    return true;
}

void sync_web(Engine& e) {
    if (!vfs::is_file(conf_path(e))) return;
    Json c = read_conf(e);
    std::string before = c.dump();
    put_web(e, c);
    if (c.dump() != before) vfs::write_file(conf_path(e), c.dump(2) + "\n");
}

std::string control_token(Engine& e) {
    Json c = read_conf(e);
    std::string t = c["token"].str();
    return c["enabled"].boolean(true) && t.size() >= 16 ? t : std::string();
}

bool release_web(Engine& e, bool by_agent) {
    Target t;
    std::string err;
    if (!target(e, t, err) || !t.local) return false;
    // The sysmodule may first have to stop the headless agent (chat while the
    // app was closed), which saves its sessions before it goes.
    Reply r = call(t, "POST", "/v1/web/release", by_agent ? "{\"by\":\"agent\"}" : "", 15);
    return r.ok() && r.json["released"].boolean(false);
}

void return_web(Engine& e) {
    Target t;
    std::string err;
    if (target(e, t, err) && t.local) call(t, "POST", "/v1/web/take", "", 1);
}

}  // namespace console
}  // namespace oc
