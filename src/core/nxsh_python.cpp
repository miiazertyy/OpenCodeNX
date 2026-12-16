// nxsh_python.cpp — python3: CPython for WASI on wasm3, through nxsh_wasi.
//
// tools/python_wasi.sh builds the runtime in CI as python-wasi.zip:
// python.wasm, the standard library as lib/python315.zip, and
// lib/python3.15/site-packages for what pip puts there. The NRO carries it
// after its assets (tools/nro_python.py). The first python3 unpacks it into
// /switch/OpenCodeNX/python: from /switch/OpenCodeNX/python-wasi.zip when
// that is on the SD card, else from the NRO once the person says yes (at a
// terminal, or the session's permission prompt), else (a build without it)
// from the newest release that has it, checked against GitHub's digest.
//
// nxsh's own modules (romfs/python) go to python/nxsh, first on sys.path:
// sitecustomize starts the guest in the shell's directory, and turns
// subprocess, os.system, socket and ssl towards the devices below, which the
// guest opens under /dev/nxsh/:
//
//   run                 a command: the guest writes a JSON request (a line),
//                       then reads the answer (a line): its status, and its
//                       stdout and stderr when they were asked for (or,
//                       with "check", whether there is such a command)
//   socket              a TCP socket, not connected yet
//   connect/FD/HOST/PORT[?timeout=S]
//                       connects FD's socket (the fd opened is closed again)
//   bind/FD/HOST/PORT, listen/FD/BACKLOG, accept/FD[?timeout=S|nonblock=1]
//                       a server: accept's fd is the new connection's
//   addr/FD             "PEERHOST PEERPORT LOCALHOST LOCALPORT"
//   resolve/HOST        the addresses, a line each: "4 1.2.3.4" or "6 ::1"
//   name/ADDRESS        the name of an IPv4 or IPv6 address (reverse DNS)
//   tls/FD              TLS on FD's connection: the guest writes the settings
//                       (JSON, a line) and reads how the handshake went

#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "../platform/platform.hpp"
#include "http.hpp"
#include "json.hpp"
#include "nxsh_cmd.hpp"
#include "nxsh_python.hpp"
#include "nxsh_tls.hpp"
#include "nxsh_tty.hpp"
#include "nxsh_wasi.hpp"
#include "updater.hpp"
#include "util.hpp"
#include "vfs.hpp"
#include "zip.hpp"

namespace oc::nxsh {

namespace {

const char kRuntimeAsset[] = "python-wasi.zip";

std::string py_home() { return vfs::join(vfs::home(), "python"); }

// The installed runtime's version ("3.15.3"), or "" when there is none.
std::string runtime_version() {
    std::string home = py_home(), v;
    if (!vfs::is_file(vfs::join(home, "python.wasm"))) return "";
    if (!vfs::read_file(vfs::join(home, "VERSION"), v, 64)) return "";
    return trim(v);
}

// lib/python3XY.zip's version ("3.15").
std::string stdlib_version() {
    std::vector<vfs::Entry> list;
    vfs::list_dir(vfs::join(py_home(), "lib"), list);
    for (auto& e : list)
        if (!e.is_dir && starts_with(e.name, "python3") && ends_with(e.name, ".zip"))
            return "3." + e.name.substr(7, e.name.size() - 11);
    return "3.15";
}

// ── Installing the runtime ──

// Unpacks a python-wasi.zip (its python/ folder) over the runtime folder.
// The site-packages pip filled stay.
bool install_zip(const std::string& zip_vpath, std::string& err) {
    zip::Reader z;
    if (!z.open(zip_vpath, &err)) return false;
    bool has_wasm = false;
    for (auto& e : z.entries())
        if (e.name == "python/python.wasm") has_wasm = true;
    if (!has_wasm) {
        err = "not a python-wasi.zip (no python/python.wasm in it)";
        return false;
    }
    std::string dest = py_home();
    if (!vfs::mkdirs(dest, &err)) return false;
    // The runtime's own files: python.wasm last, so a runtime cut short by a
    // failure isn't taken for an installed one.
    vfs::remove_file(vfs::join(dest, "python.wasm"));
    std::vector<std::string> written;
    bool ok = z.extract_all(dest, &written, [](const zip::Entry& e) -> std::string {
        if (!starts_with(e.name, "python/") || e.name == "python/python.wasm") return "";
        return e.name.substr(7);
    }, &err);
    if (!ok) return false;
    for (auto& e : z.entries())
        if (e.name == "python/python.wasm" && !z.extract_to(e, vfs::join(dest, "python.wasm"), &err)) return false;
    // Directories getpath and site look for.
    std::string lib = vfs::join(dest, "lib/python" + stdlib_version());
    vfs::mkdirs(vfs::join(lib, "site-packages"));
    vfs::mkdirs(vfs::join(lib, "lib-dynload"));
    return true;
}

// The runtime the NRO carries after its assets:
//   [python-wasi.zip][u64 unpacked size][u64 zip size]["OCNXPY01"]
struct Bundled {
    std::string file;   // the NRO's real path
    uint64_t offset = 0, size = 0, unpacked = 0;
};

uint64_t le64_at(const unsigned char* p) {
    uint64_t v = 0;
    for (int i = 7; i >= 0; i--) v = (v << 8) | p[i];
    return v;
}

std::string bundle_stamp(const Bundled& b) { return std::to_string(b.size) + " " + std::to_string(b.unpacked) + "\n"; }

bool bundled_runtime(Bundled& b) {
    std::string self = updater::self_path();
    if (self.empty()) return false;
    b.file = vfs::real(self);
    FILE* f = fopen(b.file.c_str(), "rb");
    if (!f) return false;
    unsigned char foot[24];
    bool ok = fseeko(f, 0, SEEK_END) == 0;
    off_t end = ok ? ftello(f) : -1;
    ok = ok && end >= 24 && fseeko(f, end - 24, SEEK_SET) == 0 && fread(foot, 1, 24, f) == 24 &&
         memcmp(foot + 16, "OCNXPY01", 8) == 0;
    fclose(f);
    if (!ok) return false;
    b.unpacked = le64_at(foot);
    b.size = le64_at(foot + 8);
    if (b.size == 0 || b.size > (uint64_t)end - 24) return false;
    b.offset = (uint64_t)end - 24 - b.size;
    return true;
}

// Copies the NRO's runtime out to a zip on the SD card and unpacks that.
bool install_bundled(Cmd& c, const Bundled& b, std::string& err) {
    std::string tmp = vfs::join(vfs::join(vfs::home(), "tmp"), kRuntimeAsset);
    vfs::mkdirs(vfs::dirname(tmp));
    FILE* in = fopen(b.file.c_str(), "rb");
    FILE* out = in ? fopen(vfs::real(tmp).c_str(), "wb") : nullptr;
    bool ok = in && out && fseeko(in, (off_t)b.offset, SEEK_SET) == 0;
    std::vector<char> buf(1u << 20);
    for (uint64_t left = b.size; ok && left > 0;) {
        size_t n = (size_t)std::min<uint64_t>(left, buf.size());
        ok = fread(buf.data(), 1, n, in) == n && fwrite(buf.data(), 1, n, out) == n && c.alive();
        left -= n;
    }
    if (in) fclose(in);
    if (out && fclose(out) != 0) ok = false;
    if (!ok) {
        vfs::remove_file(tmp);
        err = c.alive() ? "couldn't copy it out of " + b.file + " (is the SD card full?)" : "stopped";
        return false;
    }
    ok = install_zip(tmp, err);
    vfs::remove_file(tmp);
    // Which runtime this is, so a newer app's can be offered over it.
    if (ok) vfs::write_file(vfs::join(py_home(), "BUNDLE"), bundle_stamp(b));
    return ok;
}

// Whether to unpack the NRO's runtime: asked at a terminal, else through the
// shell's confirm (the session's permission prompt). Nobody to ask: no.
bool ask_install(Cmd& c, const Bundled& b, bool update = false) {
    std::string what = update ? "this OpenCodeNX comes with a newer Python 3: unpack it over the one on the SD card (" + size_str(b.unpacked, true) + ")?"
                              : "Python 3 comes with OpenCodeNX: unpack it onto the SD card (" + size_str(b.unpacked, true) + ")?";
    if (Tty* t = c.sh->opt.tty) {
        std::string line;
        Tty::LineOpts lo;
        if (!t->read_line("python3: " + what + " [Y/n] ", line, lo)) return false;
        line = trim(line);
        return line.empty() || line[0] == 'y' || line[0] == 'Y';
    }
    if (c.sh->opt.confirm)
        return c.sh->opt.confirm("python", std::string(update ? "Update Python 3" : "Install Python 3") +
                                               ": unpack it from the app onto the SD card (" + size_str(b.unpacked, true) + ")");
    return false;
}

// The newest release with python-wasi.zip: its URL, size and digest.
bool find_release(std::string& url, uint64_t& size, std::string& sha256, std::string& tag, std::string& err) {
    http::Request req;
    req.url = std::string("https://api.github.com/repos/") + updater::kRepo + "/releases?per_page=30";
    req.headers = {{"Accept", "application/vnd.github+json"}};
    req.timeout_sec = 30;
    req.max_body = 4u << 20;
    http::Response res = http::perform(req);
    if (!res.error.empty()) {
        err = "network error: " + res.error;
        return false;
    }
    if (res.status != 200) {
        err = "GitHub answered HTTP " + std::to_string(res.status);
        return false;
    }
    Json list = Json::parse_or(res.body, Json());
    for (const Json& r : list.elements()) {
        if (r["draft"].boolean(false)) continue;
        for (const Json& a : r["assets"].elements()) {
            if (a["name"].str() != kRuntimeAsset) continue;
            url = a["browser_download_url"].str();
            size = (uint64_t)std::max<int64_t>(0, a["size"].integer());
            std::string d = a["digest"].str();
            sha256 = starts_with(d, "sha256:") ? to_lower(d.substr(7)) : "";
            tag = r["tag_name"].str();
            return !url.empty();
        }
    }
    err = "no release of " + std::string(updater::kRepo) + " has " + kRuntimeAsset + " yet";
    return false;
}

bool download_runtime(Cmd& c, std::string& err) {
    std::string url, sha, tag;
    uint64_t size = 0;
    if (!find_release(url, size, sha, tag, err)) return false;
    std::string part = vfs::join(vfs::home(), kRuntimeAsset);
    live_err(c, "python3: downloading CPython (" + size_str(size, true) + ", " + tag + ")...\n");
    bool tty = c.sh->opt.tty != nullptr;
    int last = -1;
    std::atomic<bool> stop{false};
    http::Response res = http::download(url, part, [&](uint64_t now, uint64_t total) {
        uint64_t want = size ? size : total;
        int pct = want ? (int)(now * 100 / want) : 0;
        if (tty && pct != last) {
            last = pct;
            live_err(c, "\r" + std::to_string(pct) + "%");
        }
        return c.alive();
    }, &stop);
    if (tty) live_err(c, "\r\033[K");
    if (!c.alive()) {
        vfs::remove_file(part);
        err = "stopped";
        return false;
    }
    if (!res.ok()) {
        vfs::remove_file(part);
        err = res.error.empty() ? "GitHub answered HTTP " + std::to_string(res.status) : "network error: " + res.error;
        return false;
    }
    std::string data;
    if (!vfs::read_file(part, data, 256u << 20) || (size && data.size() != size) || (!sha.empty() && sha256_hex(data) != sha)) {
        vfs::remove_file(part);
        err = "the download does not match the release";
        return false;
    }
    data.clear();
    bool ok = install_zip(part, err);
    vfs::remove_file(part);
    return ok;
}

// The runtime, installed first when it isn't yet. False (and a message)
// when it can't be.
bool ensure_runtime(Cmd& c) {
    if (!runtime_version().empty()) {
        // Unpacked from an older app: this one's is offered, once.
        Bundled b;
        std::string stamp, err, path = vfs::join(py_home(), "BUNDLE");
        if (!vfs::read_file(path, stamp, 64) || !bundled_runtime(b) || stamp == bundle_stamp(b)) return true;
        if (!ask_install(c, b, true)) {
            vfs::write_file(path, bundle_stamp(b));
            live_err(c, "python3: keeping the Python installed (`python3 --runtime install` updates it)\n");
            return true;
        }
        live_err(c, "python3: unpacking Python from the app...\n");
        if (!install_bundled(c, b, err)) live_err(c, "python3: " + err + "\n");
        return !runtime_version().empty();
    }
    std::string err, offline = vfs::join(vfs::home(), kRuntimeAsset);
    if (vfs::is_file(offline)) {
        live_err(c, "python3: installing CPython from " + offline + "...\n");
        if (install_zip(offline, err)) {
            vfs::remove_file(offline);
            return true;
        }
        live_err(c, "python3: " + offline + ": " + err + "\n");
        return false;
    }
    Bundled b;
    if (bundled_runtime(b)) {
        if (!ask_install(c, b)) {
            live_err(c, "python3: Python isn't installed yet: `python3 --runtime install` unpacks it from the app (" +
                            size_str(b.unpacked, true) + " on the SD card)\n");
            return false;
        }
        live_err(c, "python3: unpacking Python from the app...\n");
        if (install_bundled(c, b, err)) return true;
        live_err(c, "python3: " + err + "\n");
        return false;
    }
    if (download_runtime(c, err)) return true;
    live_err(c, "python3: CPython isn't installed, and it couldn't be downloaded: " + err +
                    "\npython3: put " + kRuntimeAsset + " from a release at " + offline + " to install it offline\n");
    return false;
}

// nxsh's modules (romfs/python) in python/nxsh, rewritten when they changed.
void sync_modules() {
    std::string dir = vfs::join(py_home(), "nxsh");
    vfs::mkdirs(dir);
    static const char* kModules[] = {"sitecustomize.py", "_nxsh.py", "ssl.py"};
    for (const char* name : kModules) {
        std::string src, cur, dst = vfs::join(dir, name);
        if (!zip::read_bundled(std::string("romfs:/python/") + name, src)) continue;
        if (vfs::read_file(dst, cur) && cur == src) continue;
        vfs::write_file(dst, src);
    }
}

// ── Devices ──

void set_nonblock(int fd) {
    int fl = fcntl(fd, F_GETFL, 0);
    if (fl >= 0) fcntl(fd, F_SETFL, fl | O_NONBLOCK);
}

// Waits for fd (POLLIN or POLLOUT) in slices, stopping with the command.
// 1 ready, 0 timed out, -1 stopped.
int wait_fd(int fd, short events, int timeout_ms) {
    auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms < 0 ? 0 : timeout_ms);
    while (true) {
        if (wasi_should_stop()) return -1;
        int slice = 50;
        if (timeout_ms >= 0) {
            auto left = std::chrono::duration_cast<std::chrono::milliseconds>(end - std::chrono::steady_clock::now()).count();
            if (left <= 0) return 0;
            slice = (int)std::min<long long>(left, 50);
        }
        pollfd p{fd, events, 0};
        int r = poll(&p, 1, slice);
        if (r > 0) return 1;
        if (r < 0 && errno != EINTR) return 1;   // the call that follows says what is wrong
    }
}

std::string addr_str(const sockaddr* sa, std::string& port) {
    char host[NI_MAXHOST] = "", serv[NI_MAXSERV] = "";
    socklen_t len = sa->sa_family == AF_INET6 ? sizeof(sockaddr_in6) : sizeof(sockaddr_in);
    getnameinfo(sa, len, host, sizeof host, serv, sizeof serv, NI_NUMERICHOST | NI_NUMERICSERV);
    port = serv;
    return host;
}

// A TCP socket, with TLS on it once the guest asks.
struct TcpStream : WasiStream {
    int fd = -1;
    std::unique_ptr<tls::ClientConn> tls;
    Json tls_info;          // how the handshake went (tls/FD's answer)
    ~TcpStream() override {
        tls.reset();
        if (fd >= 0) ::close(fd);
    }
    long read(char* buf, size_t n, bool nonblock) override {
        if (fd < 0) return -ENOTCONN;
        while (true) {
            ssize_t k = tls ? tls->read(buf, n) : ::recv(fd, buf, n, 0);
            if (k >= 0) return (long)k;
            if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) return -errno;
            if (nonblock) return -EAGAIN;
            if (wait_fd(fd, tls && tls->wants_write() ? POLLOUT : POLLIN, -1) < 0) return -EINTR;
        }
    }
    long write(const char* buf, size_t n) override {
        if (fd < 0) return -ENOTCONN;
        size_t done = 0;
        while (done < n) {
            ssize_t k = tls ? tls->write(buf + done, n - done) : ::send(fd, buf + done, n - done, MSG_NOSIGNAL);
            if (k >= 0) {
                done += (size_t)k;
                continue;
            }
            if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) return done ? (long)done : -errno;
            if (wait_fd(fd, tls && !tls->wants_write() ? POLLIN : POLLOUT, -1) < 0) return done ? (long)done : -EINTR;
        }
        return (long)done;
    }
    bool wait_readable(int timeout_ms) override {
        if (fd < 0) return true;
        if (tls && tls->pending()) return true;
        pollfd p{fd, POLLIN, 0};
        return poll(&p, 1, timeout_ms) != 0;
    }
    void shutdown(int how) override {
        if (fd < 0) return;
        if (tls && (how & 2)) tls->close_notify();
        ::shutdown(fd, how == 1 ? SHUT_RD : how == 2 ? SHUT_WR : SHUT_RDWR);
    }
};

// Text to read, then the end: what resolve/ and addr/ give.
struct TextStream : WasiStream {
    std::string text;
    size_t pos = 0;
    explicit TextStream(std::string t) : text(std::move(t)) {}
    long read(char* buf, size_t n, bool) override {
        size_t k = std::min(n, text.size() - pos);
        memcpy(buf, text.data() + pos, k);
        pos += k;
        return (long)k;
    }
    long write(const char*, size_t) override { return -EBADF; }
    bool wait_readable(int) override { return true; }
    uint8_t filetype() const override { return 2; }   // not a socket: a character device
};

// A request written, then its answer read: run/ and tls/.
struct ExchangeStream : WasiStream {
    std::string req, answer;
    size_t pos = 0;
    bool answered = false;
    std::function<std::string(const std::string&)> handle;
    long write(const char* buf, size_t n) override {
        if (answered) return -EBADF;
        req.append(buf, n);
        return (long)n;
    }
    long read(char* buf, size_t n, bool) override {
        if (!answered) {
            if (req.empty() || req.back() != '\n') return -EINVAL;
            answered = true;
            answer = handle(req) + "\n";
        }
        size_t k = std::min(n, answer.size() - pos);
        memcpy(buf, answer.data() + pos, k);
        pos += k;
        return (long)k;
    }
    bool wait_readable(int) override { return true; }
    uint8_t filetype() const override { return 2; }
};

std::string url_decode(const std::string& s) {
    std::string o;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '%' && i + 2 < s.size() && isxdigit((unsigned char)s[i + 1]) && isxdigit((unsigned char)s[i + 2])) {
            o += (char)std::stoi(s.substr(i + 1, 2), nullptr, 16);
            i += 2;
        } else {
            o += s[i];
        }
    }
    return o;
}

int resolve(const std::string& host, const std::string& port, bool passive, addrinfo** out) {
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    if (passive) hints.ai_flags = AI_PASSIVE;
    int r = getaddrinfo(host.empty() ? nullptr : host.c_str(), port.c_str(), &hints, out);
    if (r == 0) return 0;
#ifdef EAI_SYSTEM
    if (r == EAI_SYSTEM) return errno ? errno : EIO;
#endif
    return EHOSTUNREACH;
}

int do_connect(TcpStream& s, const std::string& host, const std::string& port, int timeout_ms) {
    if (s.fd >= 0) return EISCONN;
    addrinfo* res = nullptr;
    int e = resolve(host, port, false, &res);
    if (e) return e;
    e = ECONNREFUSED;
    for (addrinfo* a = res; a; a = a->ai_next) {
        int fd = ::socket(a->ai_family, a->ai_socktype, a->ai_protocol);
        if (fd < 0) {
            e = errno;
            continue;
        }
        set_nonblock(fd);
        int one = 1;
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
        if (::connect(fd, a->ai_addr, a->ai_addrlen) == 0) {
            s.fd = fd;
            e = 0;
            break;
        }
        if (errno != EINPROGRESS) {
            e = errno;
            ::close(fd);
            continue;
        }
        int w = wait_fd(fd, POLLOUT, timeout_ms);
        if (w <= 0) {
            ::close(fd);
            e = w < 0 ? EINTR : ETIMEDOUT;
            if (w < 0) break;
            continue;
        }
        int err = 0;
        socklen_t len = sizeof err;
        getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len);
        if (err) {
            e = err;
            ::close(fd);
            continue;
        }
        s.fd = fd;
        e = 0;
        break;
    }
    freeaddrinfo(res);
    return e;
}

// The python3 run.
struct PyRun {
    Cmd* c = nullptr;
};

std::string q(const std::string& s) { return shell_quote(s); }

// What run/ does with a request (on the shell's thread).
std::string run_request(Wasi& w, const std::string& line) {
    Cmd& c = wasi_cmd(w);
    Json req = Json::parse_or(line, Json());
    Json ans = Json::object();
    std::string script;
    std::vector<std::string> argv;
    if (req["shell"].boolean(false)) {
        script = req["cmd"].str();
    } else {
        for (const Json& a : req["argv"].elements()) argv.push_back(a.str());
        if (argv.empty()) {
            ans.set("error", "EINVAL");
            return ans.dump();
        }
        // CPython itself, as sys.executable names it.
        std::string base = vfs::basename(argv[0]);
        if (base == "python.wasm" || base == "python" || base == "python3" || starts_with(base, "python3.")) argv[0] = "python3";
        bool found = builtins().count(argv[0]) || c.sh->has_function(argv[0]);
        if (!found && argv[0].find('/') != std::string::npos)
            found = vfs::is_file(vfs::normalize(req["cwd"].str(c.sh->cwd), argv[0]));
        if (!found) {
            ans.set("error", "ENOENT");
            return ans.dump();
        }
        if (req["check"].boolean(false)) {
            ans.set("ok", true);
            return ans.dump();
        }
        for (size_t i = 0; i < argv.size(); i++) script += (i ? " " : "") + q(argv[i]);
    }
    std::string pre;
    if (req["env"].is_object()) {
        std::map<std::string, std::string> env;
        for (auto& m : req["env"].items()) env[m.first] = m.second.str();
        for (auto& n : std::vector<std::string>(c.sh->exported.begin(), c.sh->exported.end()))
            if (!env.count(n) && n != "PWD") pre += "unset " + q(n) + " 2>/dev/null\n";
        for (auto& kv : env)
            if (kv.first != "PWD" && !kv.first.empty() && kv.first.find('=') == std::string::npos)
                pre += "export " + q(kv.first) + "=" + q(kv.second) + "\n";
    }
    std::string cwd = req["cwd"].str();
    if (!cwd.empty()) pre += "cd -- " + q(cwd) + " || exit 1\n";
    std::string in;
    bool has_in = req["stdin"].is_string();
    if (has_in) in = base64_decode(req["stdin"].str());
    std::string out_mode = req["stdout"].str("inherit"), err_mode = req["stderr"].str("inherit");
    std::string out, err, sink_null;
    std::string* saved = c.sh->err_sink;
    if (err_mode == "pipe") c.sh->err_sink = &err;
    else if (err_mode == "stdout") c.sh->err_sink = &out;
    else if (err_mode == "devnull") c.sh->err_sink = &sink_null;
    int st;
    try {
        if (out_mode == "inherit") {
            // What the guest printed comes first.
            live_out(c);
            c.flush();
        }
        st = c.sh->subshell(pre + script, has_in ? &in : nullptr, has_in, out);
    } catch (...) {
        c.sh->err_sink = saved;
        throw;
    }
    c.sh->err_sink = saved;
    if (out_mode == "inherit") {
        live_out(c) += out;
        c.flush();
        out.clear();
    }
    ans.set("status", st);
    if (out_mode == "pipe") ans.set("stdout", base64_encode(out));
    if (err_mode == "pipe") ans.set("stderr", base64_encode(err));
    return ans.dump();
}

// tls/FD's handshake, on the module's thread.
std::string tls_request(TcpStream& s, const std::string& line) {
    Json req = Json::parse_or(line, Json());
    Json ans = Json::object();
    if (s.fd < 0) {
        ans.set("error", "the socket is not connected");
        ans.set("errno", ENOTCONN);
        return ans.dump();
    }
    if (s.tls) {
        ans.set("error", "TLS is on already");
        return ans.dump();
    }
    tls::ClientConn::Options o;
    o.server_name = req["host"].str();
    o.verify = req["verify"].boolean(true);
    o.check_hostname = req["check_hostname"].boolean(true);
    o.default_roots = req["default_roots"].boolean(true);
    if (req["cafile"].is_string()) {
        std::string pem;
        if (!vfs::read_file(req["cafile"].str(), pem, 16u << 20)) {
            ans.set("error", "No such file or directory");
            ans.set("errno", ENOENT);
            return ans.dump();
        }
        o.ca_pem += pem + "\n";
    }
    if (req["cadata"].is_string()) o.ca_pem += req["cadata"].str() + "\n";
    for (const Json& a : req["alpn"].elements()) o.alpn.push_back(a.str());
    o.min_version = (int)req["min"].integer(0);
    o.max_version = (int)req["max"].integer(0);
    double timeout = req["timeout"].number(-1);
    std::string err;
    auto conn = std::make_unique<tls::ClientConn>(s.fd, o, err);
    if (!err.empty()) {
        ans.set("error", err);
        return ans.dump();
    }
    auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds((long long)(timeout * 1000));
    while (true) {
        int r = conn->handshake();
        if (r == 0) break;
        if (errno != EAGAIN) {
            ans.set("error", conn->error());
            ans.set("reason", conn->reason());
            if (conn->verify_code()) ans.set("verify_code", conn->verify_code());
            return ans.dump();
        }
        int left = -1;
        if (timeout >= 0) {
            left = (int)std::chrono::duration_cast<std::chrono::milliseconds>(end - std::chrono::steady_clock::now()).count();
            if (left <= 0) {
                ans.set("error", "The handshake operation timed out");
                ans.set("errno", ETIMEDOUT);
                return ans.dump();
            }
        }
        int wr = wait_fd(s.fd, conn->wants_write() ? POLLOUT : POLLIN, left);
        if (wr < 0) {
            ans.set("error", "interrupted");
            ans.set("errno", EINTR);
            return ans.dump();
        }
    }
    ans.set("ok", true);
    ans.set("version", conn->version());
    ans.set("cipher", conn->cipher());
    ans.set("bits", conn->cipher_bits());
    if (!conn->alpn().empty()) ans.set("alpn", conn->alpn());
    std::string der = conn->peer_der();
    if (!der.empty()) ans.set("cert", base64_encode(der));
    ans.set("peer", Json::parse_or(conn->peer_json(), Json::object()));
    s.tls = std::move(conn);
    return ans.dump();
}

// The guest's opens under /dev/nxsh/.
int device(PyRun& run, Wasi& w, const std::string& path, int oflags) {
    (void)oflags;
    std::string p = path, query;
    size_t qm = p.find('?');
    if (qm != std::string::npos) {
        query = p.substr(qm + 1);
        p = p.substr(0, qm);
    }
    std::map<std::string, std::string> qs;
    for (auto& kv : split(query, '&', false)) {
        size_t eq = kv.find('=');
        qs[url_decode(kv.substr(0, eq))] = eq == std::string::npos ? "" : url_decode(kv.substr(eq + 1));
    }
    int timeout_ms = qs.count("timeout") && !qs["timeout"].empty() ? (int)(atof(qs["timeout"].c_str()) * 1000) : -1;
    std::vector<std::string> parts = split(p, '/');
    for (auto& s : parts) s = url_decode(s);
    if (parts.empty()) return -ENOENT;
    const std::string& kind = parts[0];
    std::shared_ptr<WasiStream> held;   // the socket, while this open uses it
    auto sock_of = [&](const std::string& n) -> TcpStream* {
        held = wasi_stream(w, atoi(n.c_str()));
        return dynamic_cast<TcpStream*>(held.get());
    };
    if (kind == "socket") return wasi_add_stream(w, std::make_shared<TcpStream>());
    if (kind == "run") {
        auto s = std::make_shared<ExchangeStream>();
        Wasi* wp = &w;
        s->handle = [wp](const std::string& line) {
            std::string ans;
            wasi_on_shell(*wp, [&] { ans = run_request(*wp, line); });
            return ans;
        };
        return wasi_add_stream(w, s);
    }
    if (kind == "resolve" && parts.size() == 2) {
        addrinfo* res = nullptr;
        int e = resolve(parts[1], "0", false, &res);
        if (e) return -e;
        std::string text, port;
        for (addrinfo* a = res; a; a = a->ai_next) {
            std::string line = (a->ai_family == AF_INET6 ? "6 " : "4 ") + addr_str(a->ai_addr, port) + "\n";
            if (text.find(line) == std::string::npos) text += line;
        }
        freeaddrinfo(res);
        return wasi_add_stream(w, std::make_shared<TextStream>(text));
    }
    if (kind == "name" && parts.size() == 2) {
        sockaddr_storage sa{};
        socklen_t len = 0;
        auto* v4 = (sockaddr_in*)&sa;
        auto* v6 = (sockaddr_in6*)&sa;
        if (inet_pton(AF_INET, parts[1].c_str(), &v4->sin_addr) == 1) {
            v4->sin_family = AF_INET;
            len = sizeof *v4;
        } else if (inet_pton(AF_INET6, parts[1].c_str(), &v6->sin6_addr) == 1) {
            v6->sin6_family = AF_INET6;
            len = sizeof *v6;
        } else {
            return -EINVAL;
        }
        char host[1025];
        if (getnameinfo((sockaddr*)&sa, len, host, sizeof host, nullptr, 0, NI_NAMEREQD) != 0) return -ENOENT;
        return wasi_add_stream(w, std::make_shared<TextStream>(std::string(host) + "\n"));
    }
    if (parts.size() < 2) return -ENOENT;
    TcpStream* s = sock_of(parts[1]);
    if (!s) return -ENOTSOCK;
    if (kind == "connect" && parts.size() == 4) {
        int e = do_connect(*s, parts[2], parts[3], timeout_ms);
        if (e) return -e;
        return wasi_add_stream(w, std::make_shared<TextStream>(""));
    }
    if (kind == "bind" && parts.size() == 4) {
        if (s->fd >= 0) return -EINVAL;
        addrinfo* res = nullptr;
        int e = resolve(parts[2] == "0.0.0.0" || parts[2].empty() ? "" : parts[2], parts[3], true, &res);
        if (e) return -e;
        e = EADDRNOTAVAIL;
        for (addrinfo* a = res; a; a = a->ai_next) {
            int fd = ::socket(a->ai_family, SOCK_STREAM, 0);
            if (fd < 0) continue;
            int one = 1;
            setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
            if (::bind(fd, a->ai_addr, a->ai_addrlen) != 0) {
                e = errno;
                ::close(fd);
                continue;
            }
            s->fd = fd;
            e = 0;
            break;
        }
        freeaddrinfo(res);
        if (e) return -e;
        return wasi_add_stream(w, std::make_shared<TextStream>(""));
    }
    if (kind == "listen") {
        if (s->fd < 0) {
            // listen() before bind(): any address, a port of the system's choosing.
            int fd = ::socket(AF_INET, SOCK_STREAM, 0);
            if (fd < 0) return -errno;
            s->fd = fd;
        }
        if (::listen(s->fd, parts.size() > 2 ? std::max(1, atoi(parts[2].c_str())) : 16) != 0) return -errno;
        set_nonblock(s->fd);
        return wasi_add_stream(w, std::make_shared<TextStream>(""));
    }
    if (kind == "accept") {
        if (s->fd < 0) return -EINVAL;
        while (true) {
            int fd = ::accept(s->fd, nullptr, nullptr);
            if (fd >= 0) {
                set_nonblock(fd);
                auto n = std::make_shared<TcpStream>();
                n->fd = fd;
                return wasi_add_stream(w, n);
            }
            if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) return -errno;
            if (qs.count("nonblock")) return -EAGAIN;
            int r = wait_fd(s->fd, POLLIN, timeout_ms);
            if (r < 0) return -EINTR;
            if (r == 0) return -ETIMEDOUT;
        }
    }
    if (kind == "addr") {
        if (s->fd < 0) return -ENOTCONN;
        sockaddr_storage peer{}, self{};
        socklen_t pl = sizeof peer, sl = sizeof self;
        std::string pp = "0", sp = "0", ph, sh;
        if (getpeername(s->fd, (sockaddr*)&peer, &pl) == 0) ph = addr_str((sockaddr*)&peer, pp);
        if (getsockname(s->fd, (sockaddr*)&self, &sl) == 0) sh = addr_str((sockaddr*)&self, sp);
        std::string fam = self.ss_family == AF_INET6 ? "6" : "4";
        return wasi_add_stream(w, std::make_shared<TextStream>(fam + " " + (ph.empty() ? "-" : ph) + " " + pp + " " +
                                                                (sh.empty() ? "-" : sh) + " " + sp + "\n"));
    }
    if (kind == "tls") {
        auto x = std::make_shared<ExchangeStream>();
        x->handle = [s](const std::string& line) { return tls_request(*s, line); };
        return wasi_add_stream(w, x);
    }
    return -ENOENT;
}

// python's options that take a value, as CPython's getopt has them.
bool takes_value(char ch) { return ch == 'W' || ch == 'X'; }

// The script's index in args (0 when there is none: -c, -m, -, or none).
size_t script_index(const std::vector<std::string>& a) {
    for (size_t i = 1; i < a.size(); i++) {
        const std::string& s = a[i];
        if (s == "--") return i + 1 < a.size() ? i + 1 : 0;
        if (s == "-") return 0;
        if (starts_with(s, "--")) {
            if (s == "--check-hash-based-pycs") i++;
            continue;
        }
        if (s.size() > 1 && s[0] == '-') {
            for (size_t k = 1; k < s.size(); k++) {
                if (s[k] == 'c' || s[k] == 'm') return 0;
                if (takes_value(s[k])) {
                    if (k + 1 == s.size()) i++;
                    break;
                }
            }
            continue;
        }
        return i;
    }
    return 0;
}

}  // namespace

std::string python_home() { return py_home(); }
std::string python_version() { return runtime_version(); }
std::string python_site_packages() { return vfs::join(py_home(), "lib/python" + stdlib_version() + "/site-packages"); }
bool python_ensure_runtime(Cmd& c) { return ensure_runtime(c); }

int c_python(Cmd& c) {
    // python3 -m pip: nxsh's pip (nxsh_pip.cpp), as CPython here has none.
    if (c.args.size() >= 3 && c.args[1] == "-m" && c.args[2] == "pip") {
        c.args.erase(c.args.begin(), c.args.begin() + 2);
        c.args[0] = "pip";
        return c_pip(c);
    }
    // python3 --runtime install [ZIP] | remove | version
    if (c.args.size() >= 2 && c.args[1] == "--runtime") {
        std::string what = c.args.size() > 2 ? c.args[2] : "version";
        std::string err;
        if (what == "version") {
            std::string v = runtime_version();
            if (v.empty()) return c.fail("CPython isn't installed (python3 --runtime install)");
            c.out += "CPython " + v + " for WASI in " + py_home() + "\n";
            return 0;
        }
        if (what == "install") {
            Bundled b;
            if (c.args.size() > 3) {
                if (!install_zip(c.path(c.args[3]), err)) return c.fail(c.args[3] + ": " + err);
            } else if (bundled_runtime(b)) {   // the one the app carries
                if (!install_bundled(c, b, err)) return c.fail(err);
            } else if (!download_runtime(c, err)) {
                return c.fail(err);
            }
            c.out += "CPython " + runtime_version() + " installed in " + py_home() + "\n";
            return 0;
        }
        if (what == "remove") {
            std::string home = py_home();
            if (!vfs::exists(home)) return 0;
            // The runtime's files; what pip installed goes with it.
            if (!vfs::remove_tree(home, &err)) return c.fail(err);
            return 0;
        }
        return c.fail("usage: python3 --runtime install [ZIP] | remove | version", 2);
    }
    if (!ensure_runtime(c)) return 1;
    sync_modules();
    std::string home = py_home(), wasm, why;
    if (!vfs::read_file(vfs::join(home, "python.wasm"), wasm, 256u << 20, &why)) return c.fail(why);

    WasiOptions o;
    o.args = c.args;
    o.args[0] = "python3";
    std::map<std::string, std::string> env;
    for (auto& n : c.sh->exported)
        if (c.sh->vars.count(n)) env[n] = c.sh->vars[n];
    env["PWD"] = c.sh->cwd;
    env["PYTHONHOME"] = home;
    std::string pp = vfs::join(home, "nxsh");
    if (env.count("PYTHONPATH") && !env["PYTHONPATH"].empty()) pp += ":" + env["PYTHONPATH"];
    env["PYTHONPATH"] = pp;
    if (!env.count("TMPDIR")) env["TMPDIR"] = vfs::join(vfs::home(), "tmp");
    vfs::mkdirs(env["TMPDIR"]);
    if (!env.count("HOME")) env["HOME"] = vfs::home();
    if (c.sh->opt.tty && !env.count("TERM")) env["TERM"] = "xterm-256color";
    // WASI has no termios for the new REPL: the basic one, without saying so.
    if (!env.count("PYTHON_BASIC_REPL")) env["PYTHON_BASIC_REPL"] = "1";
    // wasi-libc starts in "/": the script's path is made absolute here, and
    // sitecustomize goes to $PWD and gives sys.argv[0] back as it was typed.
    size_t si = script_index(o.args);
    if (si && o.args[si].compare(0, 1, "/") != 0) {
        env["_NXSH_ARGV0"] = o.args[si];
        o.args[si] = c.path(o.args[si]);
    }
    for (auto& kv : env) o.env.push_back(kv.first + "=" + kv.second);
    // CPython raises RecursionError by how much of its own C stack (in its
    // memory) it used; wasm3's stacks hold far more for each C call. 1 MB
    // of the first keeps 16 MB of each of the others from running out
    // first (repr, pickle, json of structures nested 40,000 deep).
    o.c_stack = 1u << 20;
    o.stack_bytes = 16u << 20;
    o.native_stack = 16u << 20;
    // Threads: wasm3's stacks for each, and the memory they share, which
    // is allocated once (a quarter of the console's memory, at most 1 GiB).
    o.thread_stack_bytes = 8u << 20;
    o.thread_native_stack = 8u << 20;
    uint64_t used = 0, total = 0;
    o.shared_memory = platform::memory_info(&used, &total) && total
                          ? (size_t)std::min<uint64_t>(1ull << 30, std::max<uint64_t>(total / 4, 128u << 20))
                          : (size_t)1 << 30;
    PyRun run;
    run.c = &c;
    o.device = [&run](Wasi& w, const std::string& path, int oflags) { return device(run, w, path, oflags); };
    std::string err;
    int st = run_wasi(c, wasm, o, &err);
    if (contains(err, "stack overflow")) err += " (C code went too deep: data nested deeper than CPython checks for here)";
    if (!err.empty()) live_err(c, "python3: " + err + "\n");
    return st;
}

}  // namespace oc::nxsh
