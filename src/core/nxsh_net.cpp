// nxsh_net.cpp — nc, as OpenBSD netcat does it (Phase 6.1b), in the build
// Debian and Ubuntu ship (netcat-openbsd): TCP and UDP, connect and listen
// (-l, -k), port lists and ranges (-z scans), -v reports, -w and -q timers,
// -N, -C, -d, -i, -W, -t (telnet answers), -s and -p, -n, -4/-6, -T, -I/-O,
// -M/-m, -b, SOCKS 4 and 5 and HTTP CONNECT proxies (-x, -X), and GNU
// getopt's and netcat's messages.
//
// The program follows netcat.c and socks.c: the same option checks, the
// same order of messages, the same readwrite() loop (here on the command's
// stdin and stdout), and the same exit status. What a console can't do (unix
// sockets, passing a socket with -F, DCCP, routing tables) says so.
//
// The code it follows carries these notices (also in
// src/third_party/netcat/LICENSE):
//
// Copyright (c) 2001 Eric Jackson <ericj@monkey.org>
// Copyright (c) 2015 Bob Beck.  All rights reserved.
//
// Redistribution and use in source and binary forms, with or without
// modification, are permitted provided that the following conditions
// are met:
//
// 1. Redistributions of source code must retain the above copyright
//   notice, this list of conditions and the following disclaimer.
// 2. Redistributions in binary form must reproduce the above copyright
//   notice, this list of conditions and the following disclaimer in the
//   documentation and/or other materials provided with the distribution.
// 3. The name of the author may not be used to endorse or promote products
//   derived from this software without specific prior written permission.
//
// THIS SOFTWARE IS PROVIDED BY THE AUTHOR ``AS IS'' AND ANY EXPRESS OR
// IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES
// OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED.
// IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR ANY DIRECT, INDIRECT,
// INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT
// NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
// DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
// THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
// (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF
// THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
//
// Copyright (c) 1999 Niklas Hallqvist.  All rights reserved.
// Copyright (c) 2004, 2005 Damien Miller.  All rights reserved.
//
// Redistribution and use in source and binary forms, with or without
// modification, are permitted provided that the following conditions
// are met:
// 1. Redistributions of source code must retain the above copyright
//    notice, this list of conditions and the following disclaimer.
// 2. Redistributions in binary form must reproduce the above copyright
//    notice, this list of conditions and the following disclaimer in the
//    documentation and/or other materials provided with the distribution.
//
// THIS SOFTWARE IS PROVIDED BY THE AUTHOR ``AS IS'' AND ANY EXPRESS OR
// IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES
// OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED.
// IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR ANY DIRECT, INDIRECT,
// INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT
// NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
// DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
// THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
// (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF
// THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <strings.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <climits>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "../platform/platform.hpp"
#include "nxsh.hpp"
#include "nxsh_cmd.hpp"

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

namespace oc::nxsh {
namespace {

constexpr size_t kBufSize = 16384;
constexpr int kUdpScanTimeout = 3;   // seconds

enum { CONNECTION_SUCCESS, CONNECTION_FAILED, CONNECTION_TIMEOUT };

// Services by name, for a console that has no /etc/services.
struct Service {
    const char* name;
    int port;
    bool tcp, udp;
};
const Service kServices[] = {
    {"echo", 7, true, true},          {"discard", 9, true, true},       {"daytime", 13, true, true},
    {"ftp-data", 20, true, false},    {"ftp", 21, true, false},         {"ssh", 22, true, false},
    {"telnet", 23, true, false},      {"smtp", 25, true, false},        {"time", 37, true, true},
    {"whois", 43, true, false},       {"domain", 53, true, true},       {"bootps", 67, false, true},
    {"bootpc", 68, false, true},      {"tftp", 69, false, true},        {"gopher", 70, true, false},
    {"finger", 79, true, false},      {"http", 80, true, false},        {"www", 80, true, false},
    {"kerberos", 88, true, true},     {"pop3", 110, true, false},       {"sunrpc", 111, true, true},
    {"auth", 113, true, false},       {"nntp", 119, true, false},       {"ntp", 123, false, true},
    {"netbios-ssn", 139, true, false}, {"imap2", 143, true, false},     {"imap", 143, true, false},
    {"snmp", 161, true, true},        {"ldap", 389, true, false},       {"https", 443, true, true},
    {"microsoft-ds", 445, true, false}, {"submissions", 465, true, false}, {"syslog", 514, false, true},
    {"submission", 587, true, false}, {"ldaps", 636, true, false},      {"rsync", 873, true, false},
    {"imaps", 993, true, false},      {"pop3s", 995, true, false},      {"socks", 1080, true, false},
    {"openvpn", 1194, true, true},    {"mysql", 3306, true, false},     {"postgresql", 5432, true, false},
    {"mdns", 5353, false, true},      {"x11", 6000, true, false},       {"http-alt", 8080, true, false},
    {"git", 9418, true, false},
};

// getservbyname / getservbyport, with the table when the system has none.
int service_port(const std::string& name, const char* proto) {
#ifndef __SWITCH__
    if (struct servent* sv = getservbyname(name.c_str(), proto)) return ntohs((uint16_t)sv->s_port);
    return -1;
#else
    bool tcp = strcmp(proto, "tcp") == 0;
    for (const auto& s : kServices)
        if (name == s.name && (tcp ? s.tcp : s.udp)) return s.port;
    return -1;
#endif
}
std::string service_name(int port, const char* proto) {
#ifndef __SWITCH__
    if (struct servent* sv = getservbyport(htons((uint16_t)port), proto)) return sv->s_name;
    return "";
#else
    bool tcp = strcmp(proto, "tcp") == 0;
    for (const auto& s : kServices)
        if (s.port == port && (tcp ? s.tcp : s.udp)) return s.name;
    return "";
#endif
}

// OpenBSD's strtonum, as libbsd has it: "invalid", "too small", "too large".
long long strtonum(const std::string& s, long long minval, long long maxval, const char*& errstr) {
    errstr = nullptr;
    errno = 0;
    char* end = nullptr;
    long long v = strtoll(s.c_str(), &end, 10);
    if (end == s.c_str() || *end != '\0') {
        errstr = "invalid";
        return 0;
    }
    if (errno == ERANGE || v < minval || v > maxval) {
        errstr = (errno == ERANGE ? v == LLONG_MAX : v > maxval) ? "too large" : "too small";
        return 0;
    }
    return v;
}

void set_nonblock(int fd) {
    int fl = fcntl(fd, F_GETFL, 0);
    if (fl != -1) fcntl(fd, F_SETFL, fl | O_NONBLOCK);
}

class Nc {
public:
    explicit Nc(Cmd& c) : c_(c) {}
    int main(const std::vector<std::string>& args);

private:
    struct Exit {
        int code;
    };
    Cmd& c_;
    std::string prog = "nc";

    // Options.
    int family = AF_UNSPEC;
    bool bflag = false, dflag = false, Fflag = false, kflag = false, lflag = false, Nflag = false, nflag = false;
    bool rflag = false, tflag = false, uflag = false, vflag = false, xflag = false, zflag = false, Dflag = false;
    bool Cflag = false, has_p = false, has_s = false;
    unsigned iflag = 0;
    int qflag = -1, Tflag = -1, Iflag = 0, Oflag = 0, ttl = -1, minttl = -1;
    int recvlimit = 0, recvcount = 0;
    int timeout = -1;   // ms
    int socksv = 5;
    std::string pflag, sflag, Pflag, proxy, proxyport;
    bool has_proxyport = false;

    // stdin, shared by every connection (with -k, the later ones see its end).
    size_t in_pos = 0;
    int closed_fd = -1;   // readwrite() already closed it (-q)
    // Sockets this nc has open: a real process loses them when it exits,
    // so whatever is left (an error halfway) is closed when nc returns.
    std::vector<int> open_fds;
    int track(int fd) {
        if (fd >= 0) open_fds.push_back(fd);
        return fd;
    }
    void drop(int fd) {
        auto it = std::find(open_fds.begin(), open_fds.end(), fd);
        if (it != open_fds.end()) {
            open_fds.erase(it);
            close(fd);
        }
    }

    // ── Messages (err.h) ──
    void say(const std::string& s) { live_err(c_, s); }
    [[noreturn]] void errx(const std::string& m) {
        say(prog + ": " + m + "\n");
        throw Exit{1};
    }
    [[noreturn]] void err(const std::string& m, int e) {
        say(prog + ": " + (m.empty() ? "" : m + ": ") + strerror(e) + "\n");
        throw Exit{1};
    }
    void warn(const std::string& m, int e) { say(prog + ": " + m + ": " + strerror(e) + "\n"); }
    void warnx(const std::string& m) { say(prog + ": " + m + "\n"); }
    void usage(bool fail) {
        say("usage: nc [-46CDdFhklNnrStUuvZz] [-I length] [-i interval] [-M ttl]\n"
            "\t  [-m minttl] [-O length] [-P proxy_username] [-p source_port]\n"
            "\t  [-q seconds] [-s sourceaddr] [-T keyword] [-V rtable] [-W recvlimit]\n"
            "\t  [-w timeout] [-X proxy_protocol] [-x proxy_address[:port]]\n"
            "\t  [destination] [port]\n");
        if (fail) throw Exit{1};
    }
    [[noreturn]] void help();
    void check() {
        if (!c_.alive()) throw Exit{130};
    }
    // Sleeps, waking up for a cancel.
    void nap(int ms) {
        while (ms > 0) {
            check();
            int n = std::min(ms, 100);
            std::this_thread::sleep_for(std::chrono::milliseconds(n));
            ms -= n;
        }
    }
    // poll() in short slices so that a cancel is seen; timeout_ms < 0 waits
    // for ever. Returns poll()'s result.
    int poll_wait(struct pollfd* pfd, int n, int timeout_ms) {
        auto start = std::chrono::steady_clock::now();
        for (;;) {
            check();
            int slice = 100;
            if (timeout_ms >= 0) {
                long long left = timeout_ms - std::chrono::duration_cast<std::chrono::milliseconds>(
                                                  std::chrono::steady_clock::now() - start).count();
                if (left <= 0) slice = 0;
                else if (left < slice) slice = (int)left;
            }
            int r = poll(pfd, (nfds_t)n, slice);
            if (r != 0) return r;
            if (timeout_ms >= 0 && slice < 100) {
                long long spent = std::chrono::duration_cast<std::chrono::milliseconds>(
                                      std::chrono::steady_clock::now() - start).count();
                if (spent >= timeout_ms) return 0;
            }
        }
    }
    void close_fd(int fd) {
        if (fd >= 0 && fd != closed_fd) drop(fd);
        if (fd == closed_fd) closed_fd = -1;
    }
    const char* proto_name() const { return uflag ? "udp" : "tcp"; }

    int strtoport(const std::string& s) {
        const char* errstr;
        int port = (int)strtonum(s, 1, 65535, errstr);
        if (!errstr) return port;
        errx(std::string("port number ") + errstr + ": " + s);
    }
    std::vector<std::string> build_ports(const std::vector<std::string>& p);
    std::string numeric_host(const struct sockaddr* sa, socklen_t len);
    void set_common_sockopts(int s, const struct sockaddr* sa);
    int connect_with_timeout(int fd, const struct sockaddr* sa, socklen_t salen, int ctimeout);
    int remote_connect(const std::string& host, const std::string& port, struct addrinfo hints, std::string* ipaddr);
    int local_listen(const char* host, const std::string& port, struct addrinfo hints);
    void report_sock(const char* msg, const struct sockaddr* sa, socklen_t salen);
    void connection_info(const std::string& host, const std::string& port, const std::string& ipaddr);
    int udptest(int s);
    void readwrite(int net_fd);
    void atelnet(int fd, const std::string& buf);
    // socks.c
    int socks_connect(const std::string& host, const std::string& port, const std::string& proxyhost,
                      const char* proxyport_or_null, struct addrinfo proxyhints);
    void write_all(int fd, const void* data, size_t n, const char* what_fmt);
    size_t read_n(int fd, void* data, size_t n);
    std::string proxy_read_line(int fd);
};

void Nc::help() {
    say("nc (nxsh) works like OpenBSD netcat (Debian patchlevel 1.234-1)\n");
    usage(false);
    say("\tCommand Summary:\n"
        "\t\t-4\t\tUse IPv4\n"
        "\t\t-6\t\tUse IPv6\n"
        "\t\t-b\t\tAllow broadcast\n"
        "\t\t-C\t\tSend CRLF as line-ending\n"
        "\t\t-D\t\tEnable the debug socket option\n"
        "\t\t-d\t\tDetach from stdin\n"
        "\t\t-F\t\tPass socket fd\n"
        "\t\t-h\t\tThis help text\n"
        "\t\t-I length\tTCP receive buffer length\n"
        "\t\t-i interval\tDelay interval for lines sent, ports scanned\n"
        "\t\t-k\t\tKeep inbound sockets open for multiple connects\n"
        "\t\t-l\t\tListen mode, for inbound connects\n"
        "\t\t-M ttl\t\tOutgoing TTL / Hop Limit\n"
        "\t\t-m minttl\tMinimum incoming TTL / Hop Limit\n"
        "\t\t-N\t\tShutdown the network socket after EOF on stdin\n"
        "\t\t-n\t\tSuppress name/port resolutions\n"
        "\t\t-O length\tTCP send buffer length\n"
        "\t\t-P proxyuser\tUsername for proxy authentication\n"
        "\t\t-p port\t\tSpecify local port for remote connects\n"
        "\t\t-q secs\t\tquit after EOF on stdin and delay of secs\n"
        "\t\t-r\t\tRandomize remote ports\n"
        "\t\t-S\t\tEnable the TCP MD5 signature option\n"
        "\t\t-s sourceaddr\tLocal source address\n"
        "\t\t-T keyword\tTOS value\n"
        "\t\t-t\t\tAnswer TELNET negotiation\n"
        "\t\t-U\t\tUse UNIX domain socket\n"
        "\t\t-u\t\tUDP mode\n"
        "\t\t-V rtable\tSpecify alternate routing table\n"
        "\t\t-v\t\tVerbose\n"
        "\t\t-W recvlimit\tTerminate after receiving a number of packets\n"
        "\t\t-w timeout\tTimeout for connects and final net reads\n"
        "\t\t-X proto\tProxy protocol: \"4\", \"4A\", \"5\" (SOCKS) or \"connect\"\n"
        "\t\t-x addr[:port]\tSpecify proxy address and port\n"
        "\t\t-Z\t\tDCCP mode\n"
        "\t\t-z\t\tZero-I/O mode [used for scanning]\n"
        "\tPort numbers can be individual or ranges: lo-hi [inclusive]\n");
    throw Exit{0};
}

std::vector<std::string> Nc::build_ports(const std::vector<std::string>& p) {
    std::vector<std::string> list;
    for (const auto& a : p) {
        int sv = service_port(a, proto_name());
        size_t dash;
        if (sv >= 0) {
            list.push_back(std::to_string(sv));
        } else if (!a.empty() && isdigit((unsigned char)a[0]) && (dash = a.find('-')) != std::string::npos) {
            int hi = strtoport(a.substr(dash + 1));
            int lo = strtoport(a.substr(0, dash));
            if (lo > hi) std::swap(lo, hi);
            for (int cp = lo; cp <= hi; cp++) list.push_back(std::to_string(cp));
        } else {
            list.push_back(std::to_string(strtoport(a)));
        }
    }
    if (rflag && list.size() > 1) {
        uint64_t seed;
        platform::random_bytes(&seed, sizeof seed);
        std::mt19937_64 rng(seed);
        for (size_t i = list.size() - 1; i > 0; i--) {
            size_t cp = (size_t)(rng() % (i + 1));
            if (cp != i) std::swap(list[i], list[cp]);
        }
    }
    return list;
}

std::string Nc::numeric_host(const struct sockaddr* sa, socklen_t len) {
    char host[NI_MAXHOST];
    int herr = getnameinfo(sa, len, host, sizeof host, nullptr, 0, NI_NUMERICHOST);
    if (herr == EAI_SYSTEM) err("getnameinfo", errno);
    if (herr != 0) errx(std::string("getnameinfo: ") + gai_strerror(herr));
    return host;
}

void Nc::set_common_sockopts(int s, const struct sockaddr* sa) {
    int x = 1;
    int af = sa->sa_family;
    if (bflag && setsockopt(s, SOL_SOCKET, SO_BROADCAST, &x, sizeof x) == -1) err("", errno);
    if (Dflag && setsockopt(s, SOL_SOCKET, SO_DEBUG, &x, sizeof x) == -1) err("", errno);
    if (Tflag != -1) {
        if (af == AF_INET && setsockopt(s, IPPROTO_IP, IP_TOS, &Tflag, sizeof Tflag) == -1) err("set IP ToS", errno);
#ifdef IPV6_TCLASS
        else if (af == AF_INET6 && setsockopt(s, IPPROTO_IPV6, IPV6_TCLASS, &Tflag, sizeof Tflag) == -1)
            err("set IPv6 traffic class", errno);
#else
        else if (af == AF_INET6)
            errx("can't set IPv6 traffic class (unavailable)");
#endif
    }
    if (Iflag && setsockopt(s, SOL_SOCKET, SO_RCVBUF, &Iflag, sizeof Iflag) == -1)
        err("set TCP receive buffer size", errno);
    if (Oflag && setsockopt(s, SOL_SOCKET, SO_SNDBUF, &Oflag, sizeof Oflag) == -1)
        err("set TCP send buffer size", errno);
    if (ttl != -1) {
        if (af == AF_INET && setsockopt(s, IPPROTO_IP, IP_TTL, &ttl, sizeof ttl)) err("set IP TTL", errno);
        else if (af == AF_INET6 && setsockopt(s, IPPROTO_IPV6, IPV6_UNICAST_HOPS, &ttl, sizeof ttl))
            err("set IPv6 unicast hops", errno);
    }
    if (minttl != -1) {
        if (af == AF_INET && setsockopt(s, IPPROTO_IP, IP_MINTTL, &minttl, sizeof minttl)) err("set IP min TTL", errno);
#ifdef IPV6_MINHOPCOUNT
        else if (af == AF_INET6 && setsockopt(s, IPPROTO_IPV6, IPV6_MINHOPCOUNT, &minttl, sizeof minttl))
            err("set IPv6 min hop count", errno);
#else
        else if (af == AF_INET6)
            errx("can't set IPv6 min hop count (unavailable)");
#endif
    }
}

int Nc::connect_with_timeout(int fd, const struct sockaddr* sa, socklen_t salen, int ctimeout) {
    set_nonblock(fd);
    int e = connect(fd, sa, salen);
    if (e != 0 && errno == EINPROGRESS) {
        struct pollfd pfd = {fd, POLLOUT, 0};
        // select() with whole seconds, as netcat sets it up.
        int r = poll_wait(&pfd, 1, ctimeout > 0 ? ctimeout / 1000 * 1000 : -1);
        if (r < 0) errx(std::string("select error: ") + strerror(errno));
        if (r == 0) {
            errno = EINPROGRESS;
            return CONNECTION_TIMEOUT;
        }
        int soerr = 0;
        socklen_t len = sizeof soerr;
        if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &soerr, &len) < 0)
            errx(std::string("getsockopt error: ") + strerror(errno));
        e = soerr;
        if (soerr != 0) errno = soerr;
    }
    return e != 0 ? CONNECTION_FAILED : CONNECTION_SUCCESS;
}

int Nc::remote_connect(const std::string& host, const std::string& port, struct addrinfo hints, std::string* ipaddr) {
    struct addrinfo *res0 = nullptr, *res;
    int error = getaddrinfo(host.c_str(), port.c_str(), &hints, &res0);
    if (error)
        errx("getaddrinfo for host \"" + host + "\" port " + port + ": " + gai_strerror(error));
    int s = -1;
    for (res = res0; res; res = res->ai_next) {
        if ((s = track(socket(res->ai_family, res->ai_socktype, res->ai_protocol))) == -1) continue;
        set_nonblock(s);
        if (has_s || has_p) {
            struct addrinfo ahints, *ares = nullptr;
            memset(&ahints, 0, sizeof ahints);
            ahints.ai_family = res->ai_family;
            ahints.ai_socktype = uflag ? SOCK_DGRAM : SOCK_STREAM;
            ahints.ai_protocol = uflag ? IPPROTO_UDP : IPPROTO_TCP;
            ahints.ai_flags = AI_PASSIVE;
            if ((error = getaddrinfo(has_s ? sflag.c_str() : nullptr, has_p ? pflag.c_str() : nullptr, &ahints, &ares))) {
                drop(s);
                freeaddrinfo(res0);
                errx(std::string("getaddrinfo: ") + gai_strerror(error));
            }
            if (bind(s, ares->ai_addr, ares->ai_addrlen) == -1) {
                int e = errno;
                freeaddrinfo(ares);
                drop(s);
                freeaddrinfo(res0);
                err("bind failed", e);
            }
            freeaddrinfo(ares);
        }
        set_common_sockopts(s, res->ai_addr);
        if (ipaddr) *ipaddr = numeric_host(res->ai_addr, res->ai_addrlen);
        if ((error = connect_with_timeout(s, res->ai_addr, res->ai_addrlen, timeout)) == CONNECTION_SUCCESS) break;
        int save = errno;
        if (vflag) {
            const char* what = error == CONNECTION_TIMEOUT ? "timed out" : "failed";
            if (nflag || !ipaddr || host == *ipaddr)
                warn("connect to " + host + " port " + port + " (" + proto_name() + ") " + what, save);
            else
                warn("connect to " + host + " (" + *ipaddr + ") port " + port + " (" + proto_name() + ") " + what, save);
        }
        drop(s);
        errno = save;
        s = -1;
    }
    freeaddrinfo(res0);
    return s;
}

int Nc::local_listen(const char* host, const std::string& port, struct addrinfo hints) {
    hints.ai_flags |= AI_PASSIVE;
    if (!host && hints.ai_family == AF_UNSPEC) hints.ai_family = AF_INET;
    struct addrinfo *res0 = nullptr, *res;
    int error = getaddrinfo(host, port.c_str(), &hints, &res0);
    if (error) errx(std::string("getaddrinfo: ") + gai_strerror(error));
    int s = -1, x = 1;
    for (res = res0; res; res = res->ai_next) {
        if ((s = track(socket(res->ai_family, res->ai_socktype, res->ai_protocol))) == -1) continue;
        if (setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &x, sizeof x) == -1) warn("Couldn't set SO_REUSEADDR", errno);
#ifdef SO_REUSEPORT
        if (setsockopt(s, SOL_SOCKET, SO_REUSEPORT, &x, sizeof x) == -1) warn("Couldn't set SO_REUSEPORT", errno);
#endif
        set_common_sockopts(s, res->ai_addr);
        if (bind(s, res->ai_addr, res->ai_addrlen) == 0) break;
        int save = errno;
        drop(s);
        errno = save;
        s = -1;
    }
    if (!uflag && s != -1 && listen(s, 1) == -1) {
        int e = errno;
        freeaddrinfo(res0);
        err("listen", e);
    }
    if (vflag && s != -1) {
        struct sockaddr_storage ss;
        socklen_t len = sizeof ss;
        if (getsockname(s, (struct sockaddr*)&ss, &len) == -1) err("getsockname", errno);
        report_sock(uflag ? "Bound" : "Listening", (struct sockaddr*)&ss, len);
    }
    int save = errno;
    freeaddrinfo(res0);
    errno = save;
    return s;
}

void Nc::report_sock(const char* msg, const struct sockaddr* sa, socklen_t salen) {
    char host[NI_MAXHOST], port[NI_MAXSERV];
    int flags = NI_NUMERICSERV | (nflag ? NI_NUMERICHOST : 0);
    int herr = getnameinfo(sa, salen, host, sizeof host, port, sizeof port, flags);
    if (herr == EAI_SYSTEM) {
        warn("getnameinfo", errno);
        return;
    }
    if (herr != 0) {
        warnx(std::string("getnameinfo: ") + gai_strerror(herr));
        return;
    }
    say(std::string(msg) + " on " + host + " " + port + "\n");
}

void Nc::connection_info(const std::string& host, const std::string& port, const std::string& ipaddr) {
    std::string service = "*";
    if (!nflag) {
        std::string n = service_name(atoi(port.c_str()), proto_name());
        if (!n.empty()) service = n;
    }
    std::string m = "Connection to " + host;
    if (!nflag && !xflag && host != ipaddr) m += " (" + ipaddr + ")";
    m += " " + port + " port [" + proto_name() + "/" + service + "] succeeded!\n";
    say(m);
}

// A few writes to see if the UDP port is there (only when scanning: stdin
// is never a terminal here).
int Nc::udptest(int s) {
    if (!zflag) return 0;
    if (send(s, "X", 1, MSG_NOSIGNAL) != 1 || (send(s, "X", 1, MSG_NOSIGNAL) != 1 && errno == ECONNREFUSED)) return -1;
    int t = timeout == -1 ? kUdpScanTimeout : timeout / 1000;
    for (int i = 0; i < t; i++) {
        nap(1000);
        if (send(s, "X", 1, MSG_NOSIGNAL) != 1 && errno == ECONNREFUSED) return -1;
    }
    return 1;
}

void Nc::atelnet(int fd, const std::string& buf) {
    const unsigned char IAC = 255, DONT = 254, DO = 253, WONT = 252, WILL = 251;
    if (buf.size() < 3) return;
    size_t end = buf.size() - 2;
    for (size_t p = 0; p < end; p++) {
        if ((unsigned char)buf[p] != IAC) continue;
        unsigned char obuf[3] = {IAC, 0, 0};
        p++;
        unsigned char c = (unsigned char)buf[p];
        if (c == WILL || c == WONT)
            obuf[1] = DONT;
        else if (c == DO || c == DONT)
            obuf[1] = WONT;
        else
            continue;
        p++;
        obuf[2] = (unsigned char)buf[p];
        if (send(fd, obuf, 3, MSG_NOSIGNAL) != 3) warn("Write Error!", errno);
    }
}

// netcat's readwrite(): stdin to the network and the network to stdout,
// until both sides are done (or -w passes with nothing happening).
void Nc::readwrite(int net_fd) {
    static const std::string kNone;
    const std::string& in = c_.has_in && c_.in ? *c_.in : kNone;
    bool stdin_open = !dflag, netin = true, netout = true, out_open = true;
    bool netout_poll = false, netin_poll = true, stdin_poll = true;
    std::string stdinbuf, netinbuf;
    for (;;) {
        bool inputs_gone = !stdin_open && !netin && stdinbuf.empty() && netinbuf.empty();
        bool outputs_gone = !netout && !out_open;
        bool listen_done = lflag && !netin && stdinbuf.empty() && netinbuf.empty();
        if (inputs_gone || outputs_gone || listen_done) {
            if (qflag <= 0) return;
            // delay_exit: close, and quit (status 0) when the -q timer
            // goes off, unless -w comes first.
            drop(net_fd);
            closed_fd = net_fd;
            if (timeout >= 0 && timeout < qflag * 1000) {
                nap(timeout);
                return;
            }
            nap(qflag * 1000);
            throw Exit{0};
        }
        // Stdin (a file or a pipe) and stdout are always ready: poll the
        // network alone, without waiting when there is something to do.
        bool ready_local = (stdin_open && stdin_poll) || (out_open && !netinbuf.empty());
        struct pollfd pfd = {net_fd, 0, 0};
        if (netin && netin_poll) pfd.events |= POLLIN;
        if (netout && netout_poll) pfd.events |= POLLOUT;
        short rev = 0;
        if (netin || netout) {
            int n = ready_local ? poll(&pfd, 1, 0) : poll_wait(&pfd, 1, timeout);
            if (n == -1) err("polling error", errno);
            if (n == 0 && !ready_local) return;   // -w: nothing happened
            check();
            rev = n > 0 ? pfd.revents : 0;
        } else if (!ready_local) {
            // Nothing to wait for but a -w timeout (both net sides gone).
            if (timeout < 0) {
                for (;;) nap(1000);
            }
            nap(timeout);
            return;
        }
        if (rev & (POLLERR | POLLNVAL)) {
            netin = false;
            netout = false;
        }
        if (netin && netin_poll && (rev & POLLHUP) && !(rev & POLLIN)) netin = false;
        if (rev & POLLHUP) {
            if (netout && Nflag) shutdown(net_fd, SHUT_WR);
            netout = false;
        }
        if (!netout) stdin_open = false;
        if (!out_open) {
            if (netin) shutdown(net_fd, SHUT_RD);
            netin = false;
        }
        // Read from stdin.
        if (stdin_open && stdin_poll && stdinbuf.size() < kBufSize) {
            size_t n = std::min(kBufSize - stdinbuf.size(), in.size() > in_pos ? in.size() - in_pos : 0);
            if (n == 0) {
                stdin_open = false;
            } else {
                stdinbuf.append(in, in_pos, n);
                in_pos += n;
            }
            if (!stdinbuf.empty()) netout_poll = true;
            if (stdinbuf.size() == kBufSize) stdin_poll = false;
        }
        // Write to the network.
        if (netout && (rev & POLLOUT) && !stdinbuf.empty()) {
            bool oneline = iflag || Cflag;
            size_t lf = oneline ? stdinbuf.find('\n') : std::string::npos;
            size_t n;
            int crlf = 0;
            if (lf == std::string::npos) {
                n = stdinbuf.size();
                oneline = false;
            } else if (Cflag && (lf == 0 || stdinbuf[lf - 1] != '\r')) {
                n = lf;
                crlf = 2;
            } else {
                n = lf + 1;
            }
            ssize_t w = n > 0 ? send(net_fd, stdinbuf.data(), n, MSG_NOSIGNAL) : 0;
            if (w == -1 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) w = -2;
            if (crlf == 2 && w >= 0) w++;
            if (w == -1) {
                netout = false;
            } else if (w > 0) {
                if (crlf == 2) {
                    if (send(net_fd, "\r\n", 2, MSG_NOSIGNAL) != 2) err("write failed (0/2)", errno);
                }
                if (oneline && iflag) nap((int)std::min<unsigned>(iflag, INT_MAX / 1000) * 1000);
                stdinbuf.erase(0, (size_t)w);
            }
            if (stdinbuf.empty()) netout_poll = false;
            if (stdinbuf.size() < kBufSize) stdin_poll = true;
        }
        // Read from the network.
        if (netin && (rev & POLLIN) && netinbuf.size() < kBufSize) {
            char buf[kBufSize];
            ssize_t r = recv(net_fd, buf, kBufSize - netinbuf.size(), 0);
            if (r == -1 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) r = -2;
            if (r == -1) netin = false;
            if (r == 0) {
                shutdown(net_fd, SHUT_RD);
                netin = false;
            }
            if (r > 0) netinbuf.append(buf, (size_t)r);
            if (recvlimit > 0 && ++recvcount >= recvlimit) {
                if (netin) shutdown(net_fd, SHUT_RD);
                netin = false;
                stdin_open = false;
            }
            if (netinbuf.size() == kBufSize) netin_poll = false;
            if (netin && tflag) atelnet(net_fd, netinbuf);
        }
        // Write to stdout.
        if (out_open && !netinbuf.empty()) {
            live_out(c_) += netinbuf;
            live_out(c_);
            netinbuf.clear();
            netin_poll = true;
        }
        // Stdin done and its queue empty?
        if (!stdin_open && stdinbuf.empty()) {
            if (netout && Nflag) shutdown(net_fd, SHUT_WR);
            netout = false;
            if ((lflag || uflag) && netin && qflag >= 0 && netinbuf.empty()) {
                shutdown(net_fd, SHUT_RD);
                netin = false;
                kflag = false;
            }
        }
        // Net in done and its queue empty?
        if (!netin && netinbuf.empty()) out_open = false;
    }
}

// ── socks.c ──

void Nc::write_all(int fd, const void* data, size_t n, const char* what_fmt) {
    const char* p = (const char*)data;
    size_t done = 0;
    while (done < n) {
        struct pollfd pfd = {fd, POLLOUT, 0};
        poll_wait(&pfd, 1, -1);
        ssize_t w = send(fd, p + done, n - done, MSG_NOSIGNAL);
        if (w == -1 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) continue;
        if (w <= 0) {
            char m[64];
            snprintf(m, sizeof m, what_fmt, done, n);
            err(m, w == 0 ? EPIPE : errno);
        }
        done += (size_t)w;
    }
}

size_t Nc::read_n(int fd, void* data, size_t n) {
    char* p = (char*)data;
    size_t done = 0;
    while (done < n) {
        struct pollfd pfd = {fd, POLLIN, 0};
        poll_wait(&pfd, 1, -1);
        ssize_t r = recv(fd, p + done, n - done, 0);
        if (r == -1 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) continue;
        if (r <= 0) {
            if (r == 0) errno = EPIPE;
            break;
        }
        done += (size_t)r;
    }
    return done;
}

std::string Nc::proxy_read_line(int fd) {
    std::string line;
    for (;;) {
        if (line.size() >= 1024) errx("proxy read too long");
        char ch;
        if (read_n(fd, &ch, 1) != 1) err("proxy read", errno);
        if (ch == '\r') continue;
        if (ch == '\n') break;
        line.push_back(ch);
    }
    return line;
}

int Nc::socks_connect(const std::string& host, const std::string& port, const std::string& proxyhost,
                      const char* pport, struct addrinfo proxyhints) {
    static const char* const s4err[] = {"Succeeded", "Request rejected or failed",
                                        "SOCKS server cannot connect to identd on the client",
                                        "Client program and identd report different user-ids"};
    static const char* const s5err[] = {"Succeeded", "General SOCKS server failure", "Connection not allowed by ruleset",
                                        "Network unreachable", "Host unreachable", "Connection refused",
                                        "TTL expired", "Command not supported", "Address type not supported"};
    std::string ppt = pport ? pport : (socksv == -1 ? "3128" : "1080");
    // decode_addrport(): an address and port from text.
    auto decode = [&](const std::string& h, const std::string& p, struct sockaddr_storage& addr, bool v4only,
                      bool numeric) -> bool {
        struct addrinfo hints, *res = nullptr;
        memset(&hints, 0, sizeof hints);
        hints.ai_family = v4only ? PF_INET : PF_UNSPEC;
        hints.ai_flags = numeric ? AI_NUMERICHOST : 0;
        hints.ai_socktype = SOCK_STREAM;
        int r = getaddrinfo(h.c_str(), p.c_str(), &hints, &res);
        if (r != 0) {
            if (!numeric)
                errx("getaddrinfo(\"" + h.substr(0, 64) + "\", \"" + p.substr(0, 64) + "\"): " + gai_strerror(r));
            return false;
        }
        memcpy(&addr, res->ai_addr, std::min((size_t)res->ai_addrlen, sizeof addr));
        freeaddrinfo(res);
        return true;
    };
    struct sockaddr_storage addr;
    memset(&addr, 0, sizeof addr);
    if (!decode("0.0.0.0", port, addr, true, true)) errx("unknown port \"" + port.substr(0, 64) + "\"");
    uint16_t serverport = ((struct sockaddr_in*)&addr)->sin_port;
    int authretry = 0;
    for (;;) {
        if (authretry++ > 3) errx("Too many authentication failures");
        int fd = remote_connect(proxyhost, ppt, proxyhints, nullptr);
        if (fd < 0) return -1;
        unsigned char buf[1024];
        if (socksv == 5) {
            memset(&addr, 0, sizeof addr);
            if (!decode(host, port, addr, false, true)) addr.ss_family = 0;
            buf[0] = 5;
            buf[1] = 1;
            buf[2] = 0;
            write_all(fd, buf, 3, "write failed (%zu/%zu)");
            if (read_n(fd, buf, 2) != 2) err("read failed (" + std::to_string(0) + "/3)", errno);
            if (buf[1] == 0xff) errx("authentication method negotiation failed");
            size_t wlen;
            if (addr.ss_family == 0) {
                if (host.size() > 255) errx("host name too long for SOCKS5");
                buf[0] = 5; buf[1] = 1; buf[2] = 0; buf[3] = 3;
                buf[4] = (unsigned char)host.size();
                memcpy(buf + 5, host.data(), host.size());
                memcpy(buf + 5 + host.size(), &serverport, 2);
                wlen = 7 + host.size();
            } else if (addr.ss_family == AF_INET) {
                auto* in4 = (struct sockaddr_in*)&addr;
                buf[0] = 5; buf[1] = 1; buf[2] = 0; buf[3] = 1;
                memcpy(buf + 4, &in4->sin_addr, 4);
                memcpy(buf + 8, &in4->sin_port, 2);
                wlen = 10;
            } else {
                auto* in6 = (struct sockaddr_in6*)&addr;
                buf[0] = 5; buf[1] = 1; buf[2] = 0; buf[3] = 4;
                memcpy(buf + 4, &in6->sin6_addr, 16);
                memcpy(buf + 20, &in6->sin6_port, 2);
                wlen = 22;
            }
            write_all(fd, buf, wlen, "write failed (%zu/%zu)");
            size_t cnt = read_n(fd, buf, 4);
            if (cnt != 4) err("read failed (" + std::to_string(cnt) + "/4)", errno);
            if (buf[1] != 0) errx(std::string("connection failed, SOCKSv5 error: ") + (buf[1] < 9 ? s5err[buf[1]] : "Unknown error"));
            if (buf[3] == 1) {
                cnt = read_n(fd, buf + 4, 6);
                if (cnt != 6) err("read failed (" + std::to_string(cnt) + "/6)", errno);
            } else if (buf[3] == 4) {
                cnt = read_n(fd, buf + 4, 18);
                if (cnt != 18) err("read failed (" + std::to_string(cnt) + "/18)", errno);
            } else {
                errx("connection failed, unsupported address type");
            }
        } else if (socksv == 4 || socksv == 44) {
            // SOCKS 4 sends the address; 4A sends 0.0.0.1 and the host name
            // after the (empty) user, for the proxy to look up.
            auto* in4 = (struct sockaddr_in*)&addr;
            if (socksv == 4) {
                memset(&addr, 0, sizeof addr);
                decode(host, port, addr, true, false);
            }
            buf[0] = 4;
            buf[1] = 1;
            memcpy(buf + 2, &in4->sin_port, 2);
            if (socksv == 4) memcpy(buf + 4, &in4->sin_addr, 4);
            else { buf[4] = buf[5] = buf[6] = 0; buf[7] = 1; }
            buf[8] = 0;
            size_t wlen = 9;
            if (socksv == 44) {
                if (host.size() >= sizeof buf - 9) errx("hostname too big");
                memcpy(buf + 9, host.c_str(), host.size() + 1);
                wlen = 9 + host.size() + 1;
            }
            write_all(fd, buf, wlen, "write failed (%zu/%zu)");
            size_t cnt = read_n(fd, buf, 8);
            if (cnt != 8) err("read failed (" + std::to_string(cnt) + "/8)", errno);
            if (buf[1] != 90)
                errx(std::string("connection failed, SOCKSv4 error: ") +
                     (buf[1] >= 90 && buf[1] <= 93 ? s4err[buf[1] - 90] : "Unknown error"));
        } else {
            if (host.find_first_of("\r\n\t []") != std::string::npos) errx("Invalid hostname");
            std::string req = host.find(':') != std::string::npos
                                  ? "CONNECT [" + host + "]:" + std::to_string(ntohs(serverport)) + " HTTP/1.0\r\n"
                                  : "CONNECT " + host + ":" + std::to_string(ntohs(serverport)) + " HTTP/1.0\r\n";
            if (req.size() >= sizeof buf) errx("hostname too long");
            write_all(fd, req.data(), req.size(), "write failed (%zu/%zu)");
            if (authretry > 1) errx("Unable to read proxy passphrase");   // no terminal to ask on
            write_all(fd, "\r\n", 2, "write failed (%zu/%zu)");
            std::string line = proxy_read_line(fd);
            if (!Pflag.empty() && (line.compare(0, 12, "HTTP/1.0 407") == 0 || line.compare(0, 12, "HTTP/1.1 407") == 0) &&
                line.size() > 12 && line[12] == ' ') {
                drop(fd);
                continue;
            }
            if (!((line.compare(0, 12, "HTTP/1.0 200") == 0 || line.compare(0, 12, "HTTP/1.1 200") == 0) &&
                  line.size() > 12 && line[12] == ' '))
                errx("Proxy error: \"" + line + "\"");
            int r;
            for (r = 0; r < 64; r++) {
                line = proxy_read_line(fd);
                if (line.empty()) break;
            }
            if (!line.empty()) errx("Too many proxy headers received");
        }
        return fd;
    }
}

// ── main ──

int Nc::main(const std::vector<std::string>& args) {
    const std::string argv0 = args.empty() ? "nc" : args[0];
    prog = argv0.substr(argv0.rfind('/') == std::string::npos ? 0 : argv0.rfind('/') + 1);
    int s = -1;
    try {
        // getopt(argc, argv, "46bCDdFhI:i:klM:m:NnO:P:p:q:rSs:T:tUuV:vW:w:X:x:Zz"),
        // GNU's: operands may come between the options.
        static const char kOpts[] = "46bCDdFhI:i:klM:m:NnO:P:p:q:rSs:T:tUuV:vW:w:X:x:Zz";
        auto it = c_.sh->vars.find("POSIXLY_CORRECT");
        const bool posixly = it != c_.sh->vars.end();
        std::vector<std::string> operands;
        size_t k = 1;
        const char* errstr;
        auto opt = [&](char ch, const std::string& optarg) {
            switch (ch) {
                case '4': family = AF_INET; break;
                case '6': family = AF_INET6; break;
                case 'b': bflag = true; break;
                case 'U': family = AF_UNIX; break;
                case 'X':
                    if (strcasecmp(optarg.c_str(), "connect") == 0) socksv = -1;
                    else if (optarg == "4") socksv = 4;
                    else if (strcasecmp(optarg.c_str(), "4A") == 0) socksv = 44;   // SOCKS 4A
                    else if (optarg == "5") socksv = 5;
                    else errx("unsupported proxy protocol");
                    break;
                case 'C': Cflag = true; break;
                case 'd': dflag = true; break;
                case 'F': Fflag = true; break;
                case 'h': help();
                case 'i':
                    iflag = (unsigned)strtonum(optarg, 0, UINT_MAX, errstr);
                    if (errstr) errx(std::string("interval ") + errstr + ": " + optarg);
                    break;
                case 'k': kflag = true; break;
                case 'l': lflag = true; break;
                case 'M':
                    ttl = (int)strtonum(optarg, 0, 255, errstr);
                    if (errstr) errx(std::string("ttl is ") + errstr);
                    break;
                case 'm':
                    minttl = (int)strtonum(optarg, 0, 255, errstr);
                    if (errstr) errx(std::string("minttl is ") + errstr);
                    break;
                case 'N': Nflag = true; break;
                case 'n': nflag = true; break;
                case 'P': Pflag = optarg; break;
                case 'p': pflag = optarg; has_p = true; break;
                case 'q':
                    qflag = (int)strtonum(optarg, INT_MIN, INT_MAX, errstr);
                    if (errstr) errx(std::string("quit timer ") + errstr + ": " + optarg);
                    if (qflag >= 0) Nflag = true;
                    break;
                case 'r': rflag = true; break;
                case 's': sflag = optarg; has_s = true; break;
                case 't': tflag = true; break;
                case 'u': uflag = true; break;
                case 'Z': errx("no DCCP support available");
                case 'V': errx("no alternate routing table support available");
                case 'v': vflag = true; break;
                case 'W':
                    recvlimit = (int)strtonum(optarg, 1, INT_MAX, errstr);
                    if (errstr) errx(std::string("receive limit ") + errstr + ": " + optarg);
                    break;
                case 'w':
                    timeout = (int)strtonum(optarg, 0, INT_MAX / 1000, errstr);
                    if (errstr) errx(std::string("timeout ") + errstr + ": " + optarg);
                    timeout *= 1000;
                    break;
                case 'x': xflag = true; proxy = optarg; break;
                case 'z': zflag = true; break;
                case 'D': Dflag = true; break;
                case 'I':
                    Iflag = (int)strtonum(optarg, 1, 65536 << 14, errstr);
                    if (errstr) errx(std::string("TCP receive window ") + errstr + ": " + optarg);
                    break;
                case 'O':
                    Oflag = (int)strtonum(optarg, 1, 65536 << 14, errstr);
                    if (errstr) errx(std::string("TCP send window ") + errstr + ": " + optarg);
                    break;
                case 'S': errx("Unable to read TCP MD5SIG password");   // it asks on a terminal
                case 'T': {
                    static const struct { const char* k; int v; } tos[] = {
                        {"af11", 0x28}, {"af12", 0x30}, {"af13", 0x38}, {"af21", 0x48}, {"af22", 0x50},
                        {"af23", 0x58}, {"af31", 0x68}, {"af32", 0x70}, {"af33", 0x78}, {"af41", 0x88},
                        {"af42", 0x90}, {"af43", 0x98}, {"critical", 0xa0}, {"cs0", 0x00}, {"cs1", 0x20},
                        {"cs2", 0x40}, {"cs3", 0x60}, {"cs4", 0x80}, {"cs5", 0xa0}, {"cs6", 0xc0},
                        {"cs7", 0xe0}, {"ef", 0xb8}, {"inetcontrol", 0xc0}, {"lowcost", 0x02},
                        {"lowdelay", 0x10}, {"netcontrol", 0xe0}, {"reliability", 0x04}, {"throughput", 0x08}};
                    for (const auto& t : tos)
                        if (optarg == t.k) {
                            Tflag = t.v;
                            return;
                        }
                    errstr = nullptr;
                    errno = 0;
                    if (optarg.size() > 1 && optarg[0] == '0' && optarg[1] == 'x')
                        Tflag = (int)strtol(optarg.c_str(), nullptr, 16);
                    else
                        Tflag = (int)strtonum(optarg, 0, 255, errstr);
                    if (Tflag < 0 || Tflag > 255 || errstr || errno) errx("illegal tos value " + optarg);
                    break;
                }
            }
        };
        for (; k < args.size(); k++) {
            const std::string& a = args[k];
            if (a == "--") {
                k++;
                break;
            }
            if (a.size() < 2 || a[0] != '-') {
                if (posixly) break;
                operands.push_back(a);
                continue;
            }
            for (size_t j = 1; j < a.size(); j++) {
                char ch = a[j];
                const char* p = ch == ':' ? nullptr : strchr(kOpts, ch);
                if (!p) {
                    say(argv0 + ": invalid option -- '" + std::string(1, ch) + "'\n");
                    usage(true);
                }
                std::string optarg;
                if (p[1] == ':') {
                    if (j + 1 < a.size()) {
                        optarg = a.substr(j + 1);
                    } else if (k + 1 < args.size()) {
                        optarg = args[++k];
                    } else {
                        say(argv0 + ": option requires an argument -- '" + std::string(1, ch) + "'\n");
                        usage(true);
                    }
                    j = a.size();
                }
                opt(ch, optarg);
            }
        }
        for (; k < args.size(); k++) operands.push_back(args[k]);

        // Cruft to make sure options are clean, and used properly.
        std::string host;
        bool has_host = false;
        std::vector<std::string> uport;
        size_t argc = operands.size();
        if (argc == 0 && lflag) {
            if (has_p) uport.push_back(pflag);
            host = sflag;
            has_host = has_s;
        } else if (argc == 1 && !has_p && (!has_s || (family == AF_UNIX && uflag && !lflag))) {
            if (family == AF_UNIX) {
                host = operands[0];
                has_host = true;
            } else if (lflag) {
                uport = operands;
            }
        } else if (argc >= 2) {
            if (lflag && (has_p || has_s || argc > 2)) usage(true);
            host = operands[0];
            has_host = true;
            uport.assign(operands.begin() + 1, operands.end());
        } else {
            usage(true);
        }
        if (family == AF_UNIX) {
            if (!uport.empty()) errx("cannot use port with -U");
            if (!has_host) errx("missing socket pathname");
        } else if (uport.empty()) {
            errx("missing port number");
        }
        if (lflag && zflag) errx("cannot use -z and -l");
        if (!lflag && kflag) errx("must use -l with -k");
        if (family == AF_UNIX && Fflag) errx("cannot use -F and -U");
        if (family == AF_UNIX) errx("UNIX domain sockets are not available here");
        if (Fflag) errx("passing a socket with -F is not possible here");

        struct addrinfo hints;
        memset(&hints, 0, sizeof hints);
        hints.ai_family = family;
        hints.ai_socktype = uflag ? SOCK_DGRAM : SOCK_STREAM;
        hints.ai_protocol = uflag ? IPPROTO_UDP : IPPROTO_TCP;
        if (nflag) hints.ai_flags |= AI_NUMERICHOST;

        std::string proxyhost;
        struct addrinfo proxyhints;
        memset(&proxyhints, 0, sizeof proxyhints);
        if (xflag) {
            if (uflag) errx("no proxy support for UDP mode");
            if (lflag) errx("no proxy support for listen");
            if (has_s) errx("no proxy support for local source address");
            proxyhost = proxy;
            if (!proxyhost.empty() && proxyhost[0] == '[') {
                proxyhost.erase(0, 1);
                size_t rb = proxyhost.find(']');
                if (rb == std::string::npos) errx("missing closing bracket in proxy");
                std::string rest = proxyhost.substr(rb + 1);
                proxyhost.resize(rb);
                if (!rest.empty()) {
                    if (rest[0] != ':') errx("garbage proxy port delimiter");
                    proxyport = rest.substr(1);
                    has_proxyport = true;
                }
            } else {
                size_t colon = proxyhost.rfind(':');
                if (colon != std::string::npos) {
                    proxyport = proxyhost.substr(colon + 1);
                    proxyhost.resize(colon);
                    has_proxyport = true;
                }
            }
            proxyhints.ai_family = family;
            proxyhints.ai_socktype = SOCK_STREAM;
            proxyhints.ai_protocol = IPPROTO_TCP;
            if (nflag) proxyhints.ai_flags |= AI_NUMERICHOST;
        }

        int ret = 1;
        if (lflag) {
            ret = 0;
            s = local_listen(has_host ? host.c_str() : nullptr, uport[0], hints);
            if (s < 0) err("", errno);
            set_nonblock(s);
            // Allow only one connection at a time, but stay alive.
            for (;;) {
                if (uflag && kflag) {
                    readwrite(s);
                } else if (uflag) {
                    // Wait for a caller, then talk to it alone.
                    struct pollfd pfd = {s, POLLIN, 0};
                    poll_wait(&pfd, 1, -1);
                    char buf[2048];
                    struct sockaddr_storage z;
                    socklen_t len = sizeof z;
                    if (recvfrom(s, buf, sizeof buf, MSG_PEEK, (struct sockaddr*)&z, &len) == -1) err("recvfrom", errno);
                    if (connect(s, (struct sockaddr*)&z, len) == -1) err("connect", errno);
                    if (vflag) report_sock("Connection received", (struct sockaddr*)&z, len);
                    readwrite(s);
                } else {
                    struct pollfd pfd = {s, POLLIN, 0};
                    poll_wait(&pfd, 1, -1);
                    struct sockaddr_storage cliaddr;
                    socklen_t len = sizeof cliaddr;
                    int connfd = track(accept(s, (struct sockaddr*)&cliaddr, &len));
                    if (connfd == -1) {
                        if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) continue;
                        err("accept", errno);
                    }
                    set_nonblock(connfd);
                    if (vflag) report_sock("Connection received", (struct sockaddr*)&cliaddr, len);
                    try {
                        readwrite(connfd);
                    } catch (...) {
                        close_fd(connfd);
                        throw;
                    }
                    close_fd(connfd);
                }
                if (!kflag) {
                    close_fd(s);
                    s = -1;
                    break;
                }
            }
        } else {
            std::vector<std::string> portlist = build_ports(uport);
            for (size_t i = 0; i < portlist.size(); i++) {
                check();
                if (s != -1) close_fd(s);
                std::string ipaddr;
                if (xflag)
                    s = socks_connect(host, portlist[i], proxyhost, has_proxyport ? proxyport.c_str() : nullptr, proxyhints);
                else
                    s = remote_connect(host, portlist[i], hints, &ipaddr);
                if (s == -1) continue;
                ret = 0;
                if (vflag || zflag) {
                    int print_info = 1;
                    if (uflag) {
                        if ((print_info = udptest(s)) == -1) {
                            ret = 1;
                            continue;
                        }
                    }
                    if (print_info == 1) connection_info(host, portlist[i], xflag ? host : ipaddr);
                }
                if (!zflag) readwrite(s);
            }
        }
        if (s != -1) close_fd(s);
        for (int fd : open_fds) close(fd);
        return ret;
    } catch (const Exit& e) {
        for (int fd : open_fds) close(fd);
        return e.code;
    } catch (...) {
        for (int fd : open_fds) close(fd);
        throw;
    }
}

}  // namespace

int c_nc(Cmd& c) {
    Nc nc(c);
    return nc.main(c.args);
}

}  // namespace oc::nxsh
