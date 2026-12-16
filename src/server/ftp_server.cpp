// ftp_server.cpp — see ftp_server.hpp. One thread per connection; the data
// connection of a transfer is opened, used and closed by that thread, which
// keeps an eye on the control connection for ABOR meanwhile.
#include "ftp_server.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <memory>
#include <thread>
#include <vector>

#include "core/util.hpp"
#include "core/vfs.hpp"
#include "platform/platform.hpp"

namespace oc::ftp {

namespace {
constexpr size_t kChunk = 128 * 1024;
constexpr int kDataWaitMs = 20000;           // for the client to open a data connection
constexpr int64_t kIdleMs = 15 * 60 * 1000;  // a silent control connection is closed
constexpr int kMaxClients = 8;

std::string upper(std::string s) {
    for (auto& c : s) c = (char)toupper((unsigned char)c);
    return s;
}

// "a b" → "\"a b\"" with quotes doubled, for 257 replies.
std::string quoted(const std::string& p) {
    std::string o = "\"";
    for (char c : p) {
        if (c == '"') o += '"';
        o += c;
    }
    return o + "\"";
}

std::string fmt_time(int64_t t, const char* f) {
    time_t tt = (time_t)t;
    struct tm tmv;
    gmtime_r(&tt, &tmv);
    char b[32];
    strftime(b, sizeof b, f, &tmv);
    return b;
}

// "YYYYMMDDHHMMSS" (UTC) → seconds, or -1.
int64_t parse_time(const std::string& s) {
    if (s.size() < 14) return -1;
    for (int i = 0; i < 14; i++)
        if (!isdigit((unsigned char)s[i])) return -1;
    auto num = [&](int at, int n) { return atoi(s.substr(at, n).c_str()); };
    int y = num(0, 4), mo = num(4, 2), d = num(6, 2), h = num(8, 2), mi = num(10, 2), se = num(12, 2);
    if (mo < 1 || mo > 12 || d < 1 || d > 31) return -1;
    // Days from 1970 (civil to days, Howard Hinnant's method).
    y -= mo <= 2;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    int64_t yoe = y - era * 400;
    int64_t doy = (153 * (mo + (mo > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    int64_t days = era * 146097 + doe - 719468;
    return days * 86400 + h * 3600 + mi * 60 + se;
}

void set_sock_opts(int fd) {
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    int buf = 256 * 1024;
    setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &buf, sizeof buf);
    setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &buf, sizeof buf);
}
}  // namespace

struct Server::Conn {
    Server& srv;
    int ctrl;
    std::string in;           // what the control connection sent, not yet handled
    bool logged_in = false;
    std::string user;
    std::string cwd = "/";    // as the client sees it
    int pasv_fd = -1;         // listening for the next data connection
    struct sockaddr_in active {};
    bool has_active = false;
    uint64_t rest = 0;
    std::string rename_from;
    bool aborted = false;
    bool quit = false;
    int64_t last = now_ms();

    Conn(Server& s, int fd) : srv(s), ctrl(fd) {}
    ~Conn() { close_pasv(); }

    void reply(const std::string& r) {
        std::string s = r + "\r\n";
        size_t off = 0;
        while (off < s.size()) {
            ssize_t n = send(ctrl, s.data() + off, s.size() - off, 0);
            if (n <= 0) {
                quit = true;
                return;
            }
            off += (size_t)n;
        }
    }

    void close_pasv() {
        if (pasv_fd >= 0) {
            srv.untrack(pasv_fd);
            close(pasv_fd);
            pasv_fd = -1;
        }
    }

    // The next command line, or false when the connection ends.
    bool read_line(std::string& line) {
        for (;;) {
            size_t nl = in.find('\n');
            if (nl != std::string::npos) {
                line = in.substr(0, nl);
                in.erase(0, nl + 1);
                if (!line.empty() && line.back() == '\r') line.pop_back();
                // Telnet bytes some clients put before ABOR.
                std::string clean;
                for (unsigned char c : line)
                    if (c >= 0x20 || c == '\t') clean += (char)c;
                line = clean;
                return true;
            }
            if (in.size() > 8192) return false;
            struct pollfd p = {ctrl, POLLIN, 0};
            int r = poll(&p, 1, 500);
            if (!srv.running()) return false;
            if (r == 0) {
                if (now_ms() - last > kIdleMs) {
                    reply("421 Idle for too long, closing.");
                    return false;
                }
                continue;
            }
            if (r < 0) return false;
            char b[1024];
            ssize_t n = recv(ctrl, b, sizeof b, 0);
            if (n <= 0) return false;
            in.append(b, (size_t)n);
            last = now_ms();
        }
    }

    // While data flows: true when the client asked to abort.
    bool abort_asked() {
        struct pollfd p = {ctrl, POLLIN, 0};
        if (poll(&p, 1, 0) > 0) {
            char b[512];
            ssize_t n = recv(ctrl, b, sizeof b, 0);
            if (n <= 0) {
                quit = true;
                return true;
            }
            in.append(b, (size_t)n);
        }
        size_t at = upper(in).find("ABOR");
        if (at == std::string::npos) return !srv.running();
        size_t nl = in.find('\n', at);
        in.erase(0, nl == std::string::npos ? in.size() : nl + 1);
        aborted = true;
        return true;
    }

    // Client path → the path the client sees ("/a/b"), "" if it leaves the tree.
    std::string ftp_path(const std::string& arg) const {
        std::string p = arg.empty() ? cwd : arg[0] == '/' ? arg : (cwd == "/" ? "/" : cwd + "/") + arg;
        std::vector<std::string> parts;
        size_t i = 0;
        while (i <= p.size()) {
            size_t j = p.find('/', i);
            if (j == std::string::npos) j = p.size();
            std::string c = p.substr(i, j - i);
            if (c == "..") {
                if (!parts.empty()) parts.pop_back();
            } else if (!c.empty() && c != ".") {
                parts.push_back(c);
            }
            i = j + 1;
        }
        std::string out;
        for (auto& c : parts) out += "/" + c;
        return out.empty() ? "/" : out;
    }

    // The client's path on the card, or "" (with a 550 sent) when it's outside it.
    std::string vpath(const std::string& arg) {
        std::string f = ftp_path(arg);
        std::string root = srv.opt_.root;
        std::string v = root == "/" ? f : (f == "/" ? root : root + f);
        if (v.rfind("/@", 0) == 0) {
            reply("550 Only the SD card is shared.");
            return "";
        }
        return v;
    }

    // ── data connections ──
    int open_data() {
        if (pasv_fd >= 0) {
            int lfd = pasv_fd;
            struct pollfd p = {lfd, POLLIN, 0};
            int waited = 0;
            while (waited < kDataWaitMs && srv.running()) {
                int r = poll(&p, 1, 200);
                if (r > 0) break;
                if (r < 0) return -1;
                waited += 200;
            }
            if (waited >= kDataWaitMs || !srv.running()) return -1;
            int fd = accept(lfd, nullptr, nullptr);
            close_pasv();
            if (fd < 0) return -1;
            srv.track(fd);
            set_sock_opts(fd);
            return fd;
        }
        if (has_active) {
            has_active = false;
            int fd = socket(AF_INET, SOCK_STREAM, 0);
            if (fd < 0) return -1;
            srv.track(fd);
            if (connect(fd, (struct sockaddr*)&active, sizeof active) < 0) {
                srv.untrack(fd);
                close(fd);
                return -1;
            }
            set_sock_opts(fd);
            return fd;
        }
        return -1;
    }

    void close_data(int fd) {
        if (fd < 0) return;
        srv.untrack(fd);
        shutdown(fd, SHUT_WR);
        close(fd);
    }

    bool send_all(int fd, const char* d, size_t n) {
        size_t off = 0;
        while (off < n) {
            if (abort_asked()) return false;
            struct pollfd p = {fd, POLLOUT, 0};
            int r = poll(&p, 1, 1000);
            if (r == 0) continue;
            if (r < 0) return false;
            ssize_t w = send(fd, d + off, n - off, 0);
            if (w <= 0) return false;
            off += (size_t)w;
            last = now_ms();
        }
        return true;
    }

    // Sends text (a listing) over a new data connection.
    void send_text(const std::string& text) {
        reply("150 Here comes the listing.");
        int fd = open_data();
        if (fd < 0) {
            reply("425 The data connection didn't open.");
            return;
        }
        bool ok = send_all(fd, text.data(), text.size());
        close_data(fd);
        finish(ok);
    }

    void finish(bool ok) {
        if (aborted) {
            aborted = false;
            reply("426 Transfer aborted.");
            reply("226 Abort done.");
        } else if (ok) {
            reply("226 Transfer complete.");
        } else {
            reply("426 The connection closed; transfer aborted.");
        }
    }

    // ── listings ──
    static std::string ls_line(const vfs::Entry& e) {
        int64_t now = (int64_t)time(nullptr);
        bool recent = e.mtime > now - 180LL * 86400 && e.mtime < now + 86400;
        std::string when = fmt_time(e.mtime, recent ? "%b %d %H:%M" : "%b %d  %Y");
        char b[96];
        snprintf(b, sizeof b, "%s 1 switch switch %13llu %s ", e.is_dir ? "drwxr-xr-x" : "-rw-r--r--",
                 (unsigned long long)(e.is_dir ? 0 : e.size), when.c_str());
        return b + e.name + "\r\n";
    }

    static std::string mlsx_facts(const vfs::Entry& e) {
        std::string f = std::string("type=") + (e.is_dir ? "dir" : "file") + ";";
        if (!e.is_dir) f += "size=" + std::to_string(e.size) + ";";
        f += "modify=" + fmt_time(e.mtime, "%Y%m%d%H%M%S") + ";";
        f += std::string("perm=") + (e.is_dir ? "flcdmpe" : "adfrw") + ";";
        return f;
    }

    bool entries(const std::string& v, std::vector<vfs::Entry>& out, bool* is_file) {
        vfs::Stat st = vfs::stat(v);
        if (!st.exists) return false;
        if (!st.is_dir) {
            vfs::Entry e;
            e.name = vfs::basename(v);
            e.size = st.size;
            e.mtime = st.mtime;
            out.push_back(e);
            if (is_file) *is_file = true;
            return true;
        }
        if (!vfs::list_dir(v, out)) return false;
        std::sort(out.begin(), out.end(), [](const vfs::Entry& a, const vfs::Entry& b) { return a.name < b.name; });
        return true;
    }

    // LIST/NLST take ls options ("-la") before the path.
    static std::string strip_options(const std::string& arg) {
        std::string a = arg;
        while (!a.empty() && a[0] == '-') {
            size_t sp = a.find(' ');
            a = sp == std::string::npos ? "" : trim(a.substr(sp + 1));
        }
        return a;
    }

    void list(const std::string& arg, int kind) {   // 0 LIST, 1 NLST, 2 MLSD
        std::string v = vpath(kind == 2 ? arg : strip_options(arg));
        if (v.empty()) return;
        std::vector<vfs::Entry> es;
        bool file = false;
        if (!entries(v, es, &file) || (kind == 2 && file)) {
            close_pasv();
            reply(kind == 2 && file ? "501 Not a folder." : "550 No such file or folder.");
            return;
        }
        std::string text;
        for (const auto& e : es) {
            if (kind == 0) text += ls_line(e);
            else if (kind == 1) text += e.name + "\r\n";
            else text += mlsx_facts(e) + " " + e.name + "\r\n";
        }
        send_text(text);
    }

    // ── files ──
    void retr(const std::string& arg) {
        std::string v = vpath(arg);
        if (v.empty()) return;
        vfs::Stat st = vfs::stat(v);
        if (!st.exists || st.is_dir) {
            close_pasv();
            reply("550 No such file.");
            rest = 0;
            return;
        }
        FILE* f = fopen(vfs::real(v).c_str(), "rb");
        if (!f) {
            close_pasv();
            reply("550 The file didn't open.");
            rest = 0;
            return;
        }
        uint64_t from = rest;
        rest = 0;
        if (from && fseeko(f, (off_t)from, SEEK_SET) != 0) {
            fclose(f);
            close_pasv();
            reply("554 Can't start from there.");
            return;
        }
        reply("150 Sending " + vfs::basename(v) + " (" + std::to_string(st.size - std::min<uint64_t>(from, st.size)) + " bytes).");
        int fd = open_data();
        if (fd < 0) {
            fclose(f);
            reply("425 The data connection didn't open.");
            return;
        }
        std::unique_ptr<char[]> buf(new char[kChunk]);
        bool ok = true;
        for (;;) {
            size_t n = fread(buf.get(), 1, kChunk, f);
            if (n == 0) {
                ok = !ferror(f);
                break;
            }
            if (!send_all(fd, buf.get(), n)) {
                ok = false;
                break;
            }
        }
        fclose(f);
        close_data(fd);
        finish(ok);
    }

    void stor(const std::string& arg, bool append) {
        std::string v = vpath(arg);
        if (v.empty()) return;
        if (vfs::is_dir(v)) {
            close_pasv();
            reply("553 That is a folder.");
            rest = 0;
            return;
        }
        uint64_t from = rest;
        rest = 0;
        std::string real = vfs::real(v);
        FILE* f = nullptr;
        if (append) f = fopen(real.c_str(), "ab");
        else if (from) {
            f = fopen(real.c_str(), "r+b");
            if (f && fseeko(f, (off_t)from, SEEK_SET) != 0) {
                fclose(f);
                f = nullptr;
            }
        } else f = fopen(real.c_str(), "wb");
        if (!f) {
            close_pasv();
            reply("553 The file can't be written there.");
            return;
        }
        reply("150 Ready for " + vfs::basename(v) + ".");
        int fd = open_data();
        if (fd < 0) {
            fclose(f);
            reply("425 The data connection didn't open.");
            return;
        }
        std::unique_ptr<char[]> buf(new char[kChunk]);
        bool ok = true, disk = true;
        for (;;) {
            if (abort_asked()) {
                ok = false;
                break;
            }
            struct pollfd p = {fd, POLLIN, 0};
            int r = poll(&p, 1, 1000);
            if (r == 0) {
                if (now_ms() - last > kIdleMs) {
                    ok = false;
                    break;
                }
                continue;
            }
            if (r < 0) {
                ok = false;
                break;
            }
            ssize_t n = recv(fd, buf.get(), kChunk, 0);
            if (n == 0) break;   // the client is done
            if (n < 0) {
                ok = false;
                break;
            }
            last = now_ms();
            if (fwrite(buf.get(), 1, (size_t)n, f) != (size_t)n) {
                ok = disk = false;
                break;
            }
        }
        if (fclose(f) != 0) disk = false;
        close_data(fd);
        if (!disk) {
            aborted = false;
            reply("452 The SD card is full or the write failed.");
            return;
        }
        finish(ok);
    }

    // ── commands ──
    void pasv(bool extended) {
        close_pasv();
        has_active = false;
        int fd = socket(AF_INET, SOCK_STREAM, 0);
        if (fd < 0) {
            reply("425 No socket for the data connection.");
            return;
        }
        struct sockaddr_in a {};
        socklen_t al = sizeof a;
        getsockname(ctrl, (struct sockaddr*)&a, &al);   // the address the client reached
        a.sin_port = 0;
        int one = 1;
        setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
        if (bind(fd, (struct sockaddr*)&a, sizeof a) < 0 || listen(fd, 1) < 0) {
            close(fd);
            reply("425 No port for the data connection.");
            return;
        }
        al = sizeof a;
        getsockname(fd, (struct sockaddr*)&a, &al);
        pasv_fd = fd;
        srv.track(fd);
        unsigned port = ntohs(a.sin_port);
        if (extended) {
            reply("229 Entering Extended Passive Mode (|||" + std::to_string(port) + "|)");
            return;
        }
        uint32_t ip = ntohl(a.sin_addr.s_addr);
        char b[96];
        snprintf(b, sizeof b, "227 Entering Passive Mode (%u,%u,%u,%u,%u,%u).", (ip >> 24) & 255, (ip >> 16) & 255,
                 (ip >> 8) & 255, ip & 255, port >> 8, port & 255);
        reply(b);
    }

    void port_cmd(const std::string& arg, bool extended) {
        close_pasv();
        struct sockaddr_in a {};
        a.sin_family = AF_INET;
        if (extended) {
            // |1|192.168.1.2|5282|
            if (arg.size() < 2) {
                reply("501 Bad address.");
                return;
            }
            char d = arg[0];
            std::vector<std::string> f;
            size_t i = 1;
            while (i < arg.size()) {
                size_t j = arg.find(d, i);
                if (j == std::string::npos) break;
                f.push_back(arg.substr(i, j - i));
                i = j + 1;
            }
            if (f.size() < 3 || f[0] != "1") {
                reply("522 Only IPv4 here, use (1)");
                return;
            }
            if (inet_pton(AF_INET, f[1].c_str(), &a.sin_addr) != 1) {
                reply("501 Bad address.");
                return;
            }
            a.sin_port = htons((uint16_t)atoi(f[2].c_str()));
        } else {
            unsigned v[6];
            if (sscanf(arg.c_str(), "%u,%u,%u,%u,%u,%u", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]) != 6) {
                reply("501 Bad address.");
                return;
            }
            a.sin_addr.s_addr = htonl((v[0] << 24) | (v[1] << 16) | (v[2] << 8) | v[3]);
            a.sin_port = htons((uint16_t)((v[4] << 8) | v[5]));
        }
        // Only back to the client itself.
        struct sockaddr_in peer {};
        socklen_t pl = sizeof peer;
        getpeername(ctrl, (struct sockaddr*)&peer, &pl);
        if (peer.sin_addr.s_addr != a.sin_addr.s_addr) {
            reply("504 Data connections go back to the client only.");
            return;
        }
        active = a;
        has_active = true;
        reply(std::string(extended ? "200 EPRT" : "200 PORT") + " command successful.");
    }

    void handle(const std::string& line) {
        std::string cmd = line, arg;
        size_t sp = line.find(' ');
        if (sp != std::string::npos) {
            cmd = line.substr(0, sp);
            arg = line.substr(sp + 1);
        }
        cmd = upper(cmd);
        // Before signing in.
        if (cmd == "USER") {
            user = arg;
            logged_in = false;
            if (srv.opt_.password.empty() && (srv.opt_.user.empty() || arg == srv.opt_.user)) {
                logged_in = true;
                reply("230 Signed in.");
            } else {
                reply("331 Password, please.");
            }
            return;
        }
        if (cmd == "PASS") {
            if (logged_in) {
                reply("230 Already signed in.");
                return;
            }
            bool name_ok = srv.opt_.user.empty() || user == srv.opt_.user;
            if (name_ok && (srv.opt_.password.empty() || arg == srv.opt_.password)) {
                logged_in = true;
                reply("230 Signed in.");
            } else {
                std::this_thread::sleep_for(std::chrono::milliseconds(800));
                reply("530 Wrong name or password.");
            }
            return;
        }
        if (cmd == "QUIT") {
            reply("221 Goodbye.");
            quit = true;
            return;
        }
        if (cmd == "SYST") return reply("215 UNIX Type: L8");
        if (cmd == "FEAT") {
            reply("211-Features:");
            for (const char* f : {" EPRT", " EPSV", " MDTM", " MFMT", " MLST type*;size*;modify*;perm*;", " PASV",
                                  " REST STREAM", " SIZE", " TVFS", " UTF8"})
                reply(f);
            reply("211 End");
            return;
        }
        if (cmd == "OPTS") {
            std::string a = upper(arg);
            if (a.rfind("UTF8", 0) == 0 || a.rfind("MLST", 0) == 0) return reply("200 OK.");
            return reply("501 Option not understood.");
        }
        if (cmd == "NOOP") return reply("200 OK.");
        if (cmd == "HELP") return reply("214 Commands as in RFC 959, 2428, 3659.");
        if (cmd == "AUTH" || cmd == "PBSZ" || cmd == "PROT" || cmd == "CCC") return reply("502 Plain FTP only.");
        if (!logged_in) return reply("530 Sign in first.");

        if (cmd == "PWD" || cmd == "XPWD") return reply("257 " + quoted(cwd) + " is the current folder.");
        if (cmd == "CWD" || cmd == "XCWD" || cmd == "CDUP" || cmd == "XCUP") {
            std::string target = cmd == "CDUP" || cmd == "XCUP" ? ".." : arg;
            std::string v = vpath(target);
            if (v.empty()) return;
            if (!vfs::is_dir(v)) return reply("550 No such folder.");
            cwd = ftp_path(target);
            return reply("250 Folder changed to " + cwd + ".");
        }
        if (cmd == "TYPE") {
            std::string a = upper(arg);
            if (a.empty() || (a[0] != 'A' && a[0] != 'I' && a[0] != 'L')) return reply("504 Type not understood.");
            return reply(std::string("200 Type set to ") + (a[0] == 'A' ? "A." : "I."));
        }
        if (cmd == "MODE") return reply(upper(arg) == "S" ? "200 Mode S." : "504 Stream mode only.");
        if (cmd == "STRU") return reply(upper(arg) == "F" ? "200 Structure F." : "504 File structure only.");
        if (cmd == "ALLO") return reply("202 No need.");
        if (cmd == "CLNT") return reply("200 Hello.");
        if (cmd == "PASV") return pasv(false);
        if (cmd == "EPSV") {
            if (upper(arg) == "ALL") return reply("200 EPSV ALL ok.");
            if (!arg.empty() && arg != "1") return reply("522 Only IPv4 here, use (1)");
            return pasv(true);
        }
        if (cmd == "PORT") return port_cmd(arg, false);
        if (cmd == "EPRT") return port_cmd(arg, true);
        if (cmd == "REST") {
            char* end = nullptr;
            unsigned long long n = strtoull(arg.c_str(), &end, 10);
            if (arg.empty() || (end && *end)) return reply("501 Bad offset.");
            rest = n;
            return reply("350 Restarting at " + std::to_string(n) + ".");
        }
        if (cmd == "LIST") return list(arg, 0);
        if (cmd == "NLST") return list(arg, 1);
        if (cmd == "MLSD") return list(arg, 2);
        if (cmd == "MLST") {
            std::string v = vpath(arg);
            if (v.empty()) return;
            vfs::Stat st = vfs::stat(v);
            if (!st.exists) return reply("550 No such file or folder.");
            vfs::Entry e;
            e.is_dir = st.is_dir;
            e.size = st.size;
            e.mtime = st.mtime;
            reply("250-Listing " + ftp_path(arg));
            reply(" " + mlsx_facts(e) + " " + ftp_path(arg));
            return reply("250 End");
        }
        if (cmd == "STAT") {
            if (arg.empty()) {
                reply("211-OpenCodeNX FTP server");
                reply(" Signed in as " + (user.empty() ? std::string("anonymous") : user));
                return reply("211 End");
            }
            std::string v = vpath(strip_options(arg));
            if (v.empty()) return;
            std::vector<vfs::Entry> es;
            if (!entries(v, es, nullptr)) return reply("550 No such file or folder.");
            reply("213-Status of " + ftp_path(strip_options(arg)) + ":");
            for (const auto& e : es) {
                std::string l = ls_line(e);
                reply(l.substr(0, l.size() - 2));
            }
            return reply("213 End");
        }
        if (cmd == "SIZE") {
            std::string v = vpath(arg);
            if (v.empty()) return;
            vfs::Stat st = vfs::stat(v);
            if (!st.exists || st.is_dir) return reply("550 No such file.");
            return reply("213 " + std::to_string(st.size));
        }
        if (cmd == "MDTM") {
            std::string v = vpath(arg);
            if (v.empty()) return;
            vfs::Stat st = vfs::stat(v);
            if (!st.exists) return reply("550 No such file.");
            return reply("213 " + fmt_time(st.mtime, "%Y%m%d%H%M%S"));
        }
        if (cmd == "MFMT") {
            size_t s2 = arg.find(' ');
            if (s2 == std::string::npos) return reply("501 MFMT time path");
            int64_t t = parse_time(arg.substr(0, s2));
            if (t < 0) return reply("501 Bad time.");
            std::string v = vpath(arg.substr(s2 + 1));
            if (v.empty()) return;
            if (!vfs::exists(v)) return reply("550 No such file.");
            if (!vfs::set_mtime(v, t)) return reply("550 The time didn't change.");
            return reply("213 Modify=" + fmt_time(t, "%Y%m%d%H%M%S") + "; " + ftp_path(arg.substr(s2 + 1)));
        }
        if (cmd == "RETR") return retr(arg);
        if (cmd == "STOR") return stor(arg, false);
        if (cmd == "APPE") return stor(arg, true);
        if (cmd == "DELE") {
            std::string v = vpath(arg);
            if (v.empty()) return;
            if (!vfs::is_file(v)) return reply("550 No such file.");
            std::string e;
            if (!vfs::remove_file(v, &e)) return reply("550 " + (e.empty() ? std::string("The file stays.") : e));
            return reply("250 Deleted.");
        }
        if (cmd == "MKD" || cmd == "XMKD") {
            std::string v = vpath(arg);
            if (v.empty()) return;
            if (vfs::exists(v)) return reply("550 It exists already.");
            std::string e;
            if (!vfs::mkdirs(v, &e)) return reply("550 " + (e.empty() ? std::string("The folder wasn't made.") : e));
            return reply("257 " + quoted(ftp_path(arg)) + " created.");
        }
        if (cmd == "RMD" || cmd == "XRMD") {
            std::string v = vpath(arg);
            if (v.empty()) return;
            if (v == "/" || ftp_path(arg) == "/") return reply("550 The top folder stays.");
            if (!vfs::is_dir(v)) return reply("550 No such folder.");
            std::vector<vfs::Entry> es;
            vfs::list_dir(v, es);
            if (!es.empty()) return reply("550 The folder isn't empty.");
            if (::rmdir(vfs::real(v).c_str()) != 0) return reply(std::string("550 ") + strerror(errno));
            return reply("250 Folder removed.");
        }
        if (cmd == "RNFR") {
            std::string v = vpath(arg);
            if (v.empty()) return;
            if (!vfs::exists(v)) return reply("550 No such file or folder.");
            rename_from = v;
            return reply("350 Ready for RNTO.");
        }
        if (cmd == "RNTO") {
            if (rename_from.empty()) return reply("503 RNFR first.");
            std::string v = vpath(arg);
            std::string from = rename_from;
            rename_from.clear();
            if (v.empty()) return;
            std::string e;
            if (!vfs::rename(from, v, &e)) return reply("553 " + (e.empty() ? std::string("The rename failed.") : e));
            return reply("250 Renamed.");
        }
        if (cmd == "ABOR") {
            close_pasv();
            return reply("225 No transfer to abort.");
        }
        if (cmd == "SITE") return reply("202 Nothing to do.");
        reply("502 " + cmd + " isn't available.");
    }
};

Server::~Server() { stop(); }

void Server::track(int fd) {
    std::lock_guard<std::mutex> lk(mu_);
    fds_.insert(fd);
}

void Server::untrack(int fd) {
    std::lock_guard<std::mutex> lk(mu_);
    fds_.erase(fd);
}

std::string Server::url() const { return "ftp://" + platform::local_ip() + ":" + std::to_string(opt_.port); }

bool Server::start(const Options& opt, std::string* err) {
    if (running_) return true;
    opt_ = opt;
    if (opt_.root.empty()) opt_.root = "/";
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        if (err) *err = "no socket for the FTP server";
        return false;
    }
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in a {};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    a.sin_port = htons((uint16_t)opt_.port);
    if (bind(fd, (struct sockaddr*)&a, sizeof a) < 0 || listen(fd, 8) < 0) {
        close(fd);
        if (err) *err = "port " + std::to_string(opt_.port) + " is in use";
        return false;
    }
    if (opt_.port == 0) {
        socklen_t al = sizeof a;
        getsockname(fd, (struct sockaddr*)&a, &al);
        opt_.port = ntohs(a.sin_port);
    }
    listen_fd_ = fd;
    running_ = true;
    threads_++;
    platform::spawn_thread([this, fd] {
        accept_loop(fd);
        threads_--;
    }, 64 * 1024);
    return true;
}

void Server::accept_loop(int lfd) {
    while (running_) {
        struct pollfd p = {lfd, POLLIN, 0};
        int r = poll(&p, 1, 200);
        if (r <= 0 || !running_) continue;
        int fd = accept(lfd, nullptr, nullptr);
        if (fd < 0) continue;
        if (clients_.load() >= kMaxClients) {
            const char* busy = "421 Too many connections, try again later.\r\n";
            send(fd, busy, strlen(busy), 0);
            close(fd);
            continue;
        }
        track(fd);
        clients_++;
        threads_++;
        platform::spawn_thread([this, fd] {
            serve(fd);
            untrack(fd);
            close(fd);
            clients_--;
            threads_--;
        }, 96 * 1024);
    }
}

void Server::serve(int fd) {
    set_sock_opts(fd);
    Conn c(*this, fd);
    c.reply("220 OpenCodeNX FTP server ready.");
    std::string line;
    while (!c.quit && running_ && c.read_line(line)) {
        if (line.empty()) continue;
        c.handle(line);
    }
}

void Server::stop() {
    if (!running_.exchange(false)) return;
    {
        std::lock_guard<std::mutex> lk(mu_);
        for (int fd : fds_) shutdown(fd, SHUT_RDWR);
    }
    for (int i = 0; i < 300 && threads_.load() > 0; i++) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    if (listen_fd_ >= 0) {
        close(listen_fd_);
        listen_fd_ = -1;
    }
}

Server& shared() {
    static Server s;
    return s;
}

}  // namespace oc::ftp
