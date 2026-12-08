// nxsh_ping.cpp — ping as iputils 20250605 does it, tcping, and procps-ng
// 4.0.4's watch (Phase 6.1b).
//
// ping follows ping.c and ping_common.c: the same options and messages, the
// same schedule (a probe every interval, a wait for late replies after the
// last one, -w deadlines), the same reply lines and the same statistics,
// rounding included. It sends ICMP echo requests on an ICMP datagram socket
// where the system allows one, else on a raw socket. Where neither is
// allowed (the console, a locked-down container) it times TCP connections
// instead and says so: a host that answers, even with "connection refused",
// is up.
//
// tcping times TCP connections to one port, in ping's format: is the port
// open, closed or silent, and how long does the answer take.
//
// watch runs a command every few seconds as procps-ng's watch does: its
// options, its title line ("Every 2.0s: cmd   host: date") and its exit
// codes. Output here is a stream rather than a screen, so it prints the
// first screen and then each screen that differs from the one before.
//
// The code ping follows carries this notice:
//
// Copyright (c) 1989 The Regents of the University of California.
// All rights reserved.
//
// This code is derived from software contributed to Berkeley by
// Mike Muuss.
//
// Redistribution and use in source and binary forms, with or without
// modification, are permitted provided that the following conditions
// are met:
// 1. Redistributions of source code must retain the above copyright
//    notice, this list of conditions and the following disclaimer.
// 2. Redistributions in binary form must reproduce the above copyright
//    notice, this list of conditions and the following disclaimer in the
//    documentation and/or other materials provided with the distribution.
// 3. Neither the name of the University nor the names of its contributors
//    may be used to endorse or promote products derived from this software
//    without specific prior written permission.
//
// THIS SOFTWARE IS PROVIDED BY THE REGENTS AND CONTRIBUTORS ``AS IS'' AND
// ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
// IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
// ARE DISCLAIMED.  IN NO EVENT SHALL THE REGENTS OR CONTRIBUTORS BE LIABLE
// FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
// DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS
// OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
// HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
// LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
// OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
// SUCH DAMAGE.
//
// watch follows procps-ng's watch.c (LGPL 2.1 or later): Copyright ©
// 2010-2023 Jim Warner, © 2015-2023 Craig Small, © 2011-2012 Sami Kerola,
// © 2002-2007 Albert Cahalan, © 1999 Mike Coleman; based on the original
// 1991 watch by Tony Rems.
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <climits>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <random>
#include <string>
#include <vector>

#ifdef __linux__
#include <linux/errqueue.h>
#endif

#include "../platform/platform.hpp"
#include "nxsh.hpp"
#include "nxsh_cmd.hpp"
#include "util.hpp"

#ifndef IPPROTO_ICMP
#define IPPROTO_ICMP 1
#endif
#ifndef IPPROTO_ICMPV6
#define IPPROTO_ICMPV6 58
#endif

namespace oc::nxsh {
namespace {

constexpr int kMaxDupChk = 0x10000;
constexpr int kDefDatalen = 64 - 8;
constexpr int kMaxWait = 10;               // seconds to wait for a reply
constexpr int kMinUserIntervalMs = 2;
constexpr int kMinIntervalMs = 10;
constexpr long kIcmpMaxDatalen = 65535 - 20 - 8;
constexpr long kIcmp6MaxDatalen = 65535 - 8;
constexpr int kTimevalSize = 16;           // the timestamp in each probe

int64_t mono_us() {
    return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

bool user_is_root() {
#ifdef __SWITCH__
    return true;   // one user, who owns the console
#else
    return geteuid() == 0;
#endif
}

// glibc's texts, which the console's resolver doesn't have.
std::string gai_text(int e) {
    switch (e) {
        case EAI_AGAIN: return "Temporary failure in name resolution";
        case EAI_BADFLAGS: return "Bad value for ai_flags";
        case EAI_FAIL: return "Non-recoverable failure in name resolution";
        case EAI_FAMILY: return "ai_family not supported";
        case EAI_MEMORY: return "Memory allocation failure";
        case EAI_NONAME: return "Name or service not known";
        case EAI_SERVICE: return "Servname not supported for ai_socktype";
        case EAI_SOCKTYPE: return "ai_socktype not supported";
#ifdef EAI_ADDRFAMILY
        case EAI_ADDRFAMILY: return "Address family for hostname not supported";
#endif
#ifdef EAI_NODATA
        case EAI_NODATA: return "No address associated with hostname";
#endif
        default: return gai_strerror(e);
    }
}

uint16_t in_cksum(const uint8_t* p, size_t n) {
    uint32_t sum = 0;
    for (size_t i = 0; i + 1 < n; i += 2) sum += (uint32_t)(p[i] << 8 | p[i + 1]);
    if (n & 1) sum += (uint32_t)(p[n - 1] << 8);
    while (sum >> 16) sum = (sum & 0xffff) + (sum >> 16);
    return (uint16_t)~sum;
}

std::string str_interval(int interval) {
    char buf[32];
    if (interval % 1000) snprintf(buf, sizeof buf, "%1i.%03i", interval / 1000, interval % 1000);
    else snprintf(buf, sizeof buf, "%i", interval / 1000);
    return buf;
}

long llsqrt(long long a) {
    long long prev = LLONG_MAX, x = a;
    if (x > 0)
        while (x < prev) {
            prev = x;
            x = (x + (a / x)) / 2;
        }
    return (long)x;
}

// Thrown by the option checks and the setup: the message is out, the status is in.
struct Exit {
    int code;
};

// GNU getopt over a command's arguments: options and operands may mix
// (operands are gathered), "--" ends the options, `+` at the start of the
// option string stops at the first operand.
struct GetOpt {
    std::vector<std::string> args;
    std::string spec;
    bool stop_at_operand = false;
    size_t i = 1, pos = 0;
    std::vector<std::string> operands;
    std::string optarg;
    char bad = 0;
    bool missing = false;
    // Long options: name → (short letter, takes a value: 0 no, 1 yes, 2 optional).
    std::vector<std::pair<std::string, std::pair<char, int>>> longs;
    std::string bad_long;

    GetOpt(const std::vector<std::string>& a, std::string s) : args(a), spec(std::move(s)) {
        if (!spec.empty() && spec[0] == '+') {
            stop_at_operand = true;
            spec.erase(0, 1);
        }
    }
    // The next option, 0 at the end, '?' for a bad one.
    int next() {
        optarg.clear();
        bad = 0;
        missing = false;
        bad_long.clear();
        while (true) {
            if (pos == 0) {
                if (i >= args.size()) return 0;
                const std::string& a = args[i];
                if (a == "--") {
                    for (i++; i < args.size(); i++) operands.push_back(args[i]);
                    return 0;
                }
                if (a.size() < 2 || a[0] != '-') {
                    if (stop_at_operand) {
                        for (; i < args.size(); i++) operands.push_back(args[i]);
                        return 0;
                    }
                    operands.push_back(a);
                    i++;
                    continue;
                }
                if (a[1] == '-' && !longs.empty()) return long_opt();
                pos = 1;
            }
            const std::string& a = args[i];
            char ch = a[pos++];
            size_t at = spec.find(ch);
            if (ch == ':' || at == std::string::npos) {
                if (pos >= a.size()) { i++; pos = 0; }
                bad = ch;
                return '?';
            }
            bool takes = at + 1 < spec.size() && spec[at + 1] == ':';
            bool optional = takes && at + 2 < spec.size() && spec[at + 2] == ':';
            if (takes) {
                if (pos < a.size()) optarg = a.substr(pos);
                else if (!optional) {
                    if (i + 1 >= args.size()) {
                        i++;
                        pos = 0;
                        bad = ch;
                        missing = true;
                        return '?';
                    }
                    optarg = args[++i];
                }
                i++;
                pos = 0;
                return ch;
            }
            if (pos >= a.size()) { i++; pos = 0; }
            return ch;
        }
    }
    int long_opt() {
        std::string a = args[i++].substr(2), val;
        bool has_val = false;
        size_t eq = a.find('=');
        if (eq != std::string::npos) {
            val = a.substr(eq + 1);
            a = a.substr(0, eq);
            has_val = true;
        }
        const std::pair<std::string, std::pair<char, int>>* hit = nullptr;
        int hits = 0;
        for (auto& l : longs) {
            if (l.first == a) { hit = &l; hits = 1; break; }
            if (l.first.compare(0, a.size(), a) == 0) { hit = &l; hits++; }
        }
        if (hits != 1) {
            bad_long = "--" + a;
            return '?';
        }
        int kind = hit->second.second;
        if (kind == 1) {
            if (!has_val) {
                if (i >= args.size()) {
                    bad_long = "--" + hit->first;
                    missing = true;
                    return '?';
                }
                val = args[i++];
            }
            optarg = val;
        } else if (kind == 2) {
            optarg = val;
        } else if (has_val) {
            bad_long = "--" + hit->first;
            return '?';
        }
        return hit->second.first;
    }
};

// ─── ping ────────────────────────────────────────────────────────────────────

const char* kPingUsage =
    "\nUsage\n"
    "  ping [options] <destination>\n"
    "\nOptions:\n"
    "  <destination>      DNS name or IP address\n"
    "  -3                 RTT precision (do not round up the result time)\n"
    "  -a                 use audible ping\n"
    "  -A                 use adaptive ping\n"
    "  -B                 sticky source address\n"
    "  -c <count>         stop after <count> replies\n"
    "  -C                 call connect() syscall on socket creation\n"
    "  -D                 print timestamps\n"
    "  -d                 use SO_DEBUG socket option\n"
    "  -e <identifier>    define identifier for ping session, default is random for\n"
    "                     SOCK_RAW and kernel defined for SOCK_DGRAM\n"
    "                     Imply using SOCK_RAW (for IPv4 only for identifier 0)\n"
    "  -f                 flood ping\n"
    "  -h                 print help and exit\n"
    "  -H                 force reverse DNS name resolution (useful for numeric\n"
    "                     destinations or for -f), override -n\n"
    "  -I <interface>     either interface name or address\n"
    "  -i <interval>      seconds between sending each packet\n"
    "  -L                 suppress loopback of multicast packets\n"
    "  -l <preload>       send <preload> number of packages while waiting replies\n"
    "  -m <mark>          tag the packets going out\n"
    "  -M <pmtud opt>     define path MTU discovery, can be one of <do|dont|want|probe>\n"
    "  -n                 no reverse DNS name resolution, override -H\n"
    "  -O                 report outstanding replies\n"
    "  -p <pattern>       contents of padding byte\n"
    "  -q                 quiet output\n"
    "  -Q <tclass>        use quality of service <tclass> bits\n"
    "  -s <size>          use <size> as number of data bytes to be sent\n"
    "  -S <size>          use <size> as SO_SNDBUF socket option value\n"
    "  -t <ttl>           define time to live\n"
    "  -U                 print user-to-user latency\n"
    "  -v                 verbose output\n"
    "  -V                 print version and exit\n"
    "  -w <deadline>      reply wait <deadline> in seconds\n"
    "  -W <timeout>       time to wait for response\n"
    "\nIPv4 options:\n"
    "  -4                 use IPv4\n"
    "  -b                 allow pinging broadcast\n"
    "  -R                 record route\n"
    "  -T <timestamp>     define timestamp, can be one of <tsonly|tsandaddr|tsprespec>\n"
    "\nIPv6 options:\n"
    "  -6                 use IPv6\n"
    "  -F <flowlabel>     define flow label, default is random\n"
    "  -N <nodeinfo opt>  use IPv6 node info query, try <help> as argument\n"
    "\nFor more details see ping(8).\n";

enum class Mode { Icmp, Tcp };

class Ping {
public:
    Ping(Cmd& c, bool tcping) : c_(c), tcping_(tcping), prog_(tcping ? "tcping" : "ping") {}
    ~Ping() {
        if (fd_ >= 0) close(fd_);
        for (auto& p : pending_) close(p.fd);
    }
    int run();

private:
    struct Pending {
        int fd;
        uint16_t seq;
        int64_t sent;
    };

    Cmd& c_;
    bool tcping_;
    std::string prog_;

    // Options.
    int family_ = AF_UNSPEC;
    long npackets_ = 0;
    int interval_ = 1000;   // ms
    bool opt_interval_ = false;
    long deadline_ = 0;     // s
    uint32_t lingertime_ = kMaxWait * 1000000u;   // us
    long datalen_ = kDefDatalen;
    int ttl_ = -1;
    long preload_ = 1;
    int ident_ = -1;
    bool quiet_ = false, numeric_ = false, force_lookup_ = false, outstanding_ = false, timestamps_ = false;
    bool audible_ = false, adaptive_ = false, flood_ = false, verbose_ = false, rtt_precision_ = false;
    bool broadcast_ = false, pattern_ = false;
    std::vector<uint8_t> fill_;
    std::string source_, device_;
    int port_ = 80;   // TCP mode
    bool port_given_ = false;

    // State.
    Mode mode_ = Mode::Icmp;
    int fd_ = -1;
    bool raw_ = false;
    sockaddr_storage to_{};
    socklen_t to_len_ = 0;
    std::string hostname_, to_text_;
    bool multicast_ = false;
    std::vector<Pending> pending_;

    long ntransmitted_ = 0, nreceived_ = 0, nrepeats_ = 0, nchecksum_ = 0, nerrors_ = 0;
    long nclosed_ = 0;   // tcping: refused connections
    long tmin_ = LONG_MAX, tmax_ = 0;
    double tsum_ = 0, tsum2_ = 0;
    uint64_t rtt_ = 0;   // EWMA, times 8
    int rtt_addend_ = 0;
    std::vector<uint8_t> rcvd_ = std::vector<uint8_t>(kMaxDupChk / 8, 0);
    int64_t start_time_ = 0, cur_time_ = 0;
    bool timing_ = false;
    std::string last_addr_key_, last_addr_text_;

    std::string& out() { return live_out(c_); }
    void flush() { live_out(c_); }
    void warn(const std::string& m) { live_err(c_, prog_ + ": " + m + "\n"); }
    [[noreturn]] void die(int code, const std::string& m) {
        warn(m);
        throw Exit{code};
    }
    [[noreturn]] void usage() {
        live_err(c_, tcping_ ? tcping_usage() : kPingUsage);
        throw Exit{2};
    }
    static std::string tcping_usage() {
        return "\nUsage\n"
               "  tcping [options] <destination> [port]\n"
               "\nOptions:\n"
               "  <destination>      DNS name or IP address\n"
               "  [port]             TCP port, default 80 (or -p)\n"
               "  -c <count>         stop after <count> probes (default 4; 0 for no end)\n"
               "  -D                 print timestamps\n"
               "  -i <interval>      seconds between probes (default 1)\n"
               "  -n                 no reverse DNS name resolution\n"
               "  -p <port>          TCP port\n"
               "  -q                 quiet output: only the summary\n"
               "  -w <deadline>      stop after <deadline> seconds\n"
               "  -W <timeout>       seconds to wait for each answer (default 2)\n"
               "  -4                 use IPv4\n"
               "  -6                 use IPv6\n"
               "\nExit status: 0 when the port answered open at least once, 1 when it\n"
               "never did, 2 on errors.\n";
    }

    long strtol_or_err(const std::string& s, const std::string& msg, long min, long max) {
        errno = 0;
        char* end = nullptr;
        if (s.empty()) die(1, msg + ": '" + s + "'");
        long n = strtol(s.c_str(), &end, 10);
        if (errno || end == s.c_str() || *end) {
            int e = errno;
            die(1, msg + ": '" + s + "'" + (e ? std::string(": ") + strerror(e) : std::string()));
        }
        if (n < min || max < n)
            die(1, msg + ": '" + s + "': out of range: " + std::to_string(min) + " <= value <= " + std::to_string(max));
        return n;
    }
    unsigned long strtoul_or_err(const std::string& s, const std::string& msg, unsigned long min, unsigned long max) {
        errno = 0;
        char* end = nullptr;
        if (s.empty()) die(1, msg + ": '" + s + "'");
        unsigned long n = strtoul(s.c_str(), &end, 10);
        if (errno || end == s.c_str() || *end) {
            int e = errno;
            die(1, msg + ": '" + s + "'" + (e ? std::string(": ") + strerror(e) : std::string()));
        }
        if (n < min || max < n)
            die(1, msg + ": '" + s + "': out of range: " + std::to_string(min) + " <= value <= " + std::to_string(max));
        return n;
    }
    double ping_strtod(const std::string& s, const std::string& msg) {
        if (s.empty()) die(2, msg + ": " + s);
        errno = 0;
        char* end = nullptr;
        double num = strtod(s.c_str(), &end);
        int e = errno;
        if (e || end == s.c_str() || (end && *end)) {
            warn(std::string("option argument contains garbage: ") + (end ? end : ""));
            warn("this will become fatal error in the future");
        }
        int cls = std::fpclassify(num);
        if (cls != FP_NORMAL && cls != FP_ZERO) die(2, msg + ": " + s + ": " + strerror(ERANGE));
        return num;
    }

    void parse(std::vector<std::string>& targets);
    void resolve(const std::string& target);
    bool open_icmp(int family);
    void setup_socket();
    void header();
    void main_loop();
    int finish();

    int send_probe();
    void receive(int timeout_ms);
    void receive_icmp(bool err_ready);
    void receive_tcp(int timeout_ms);
#ifdef __linux__
    bool receive_error_msg();
#endif
    void gather(int cc, uint16_t seq, int hops, int64_t triptime, bool have_time, const std::string& from,
                const std::string& extra, bool csfailed = false, bool wrong_source = false);
    bool rcvd_test(uint16_t seq) const { return rcvd_[(seq % kMaxDupChk) >> 3] & (1 << (seq & 7)); }
    void rcvd_set(uint16_t seq) { rcvd_[(seq % kMaxDupChk) >> 3] |= (uint8_t)(1 << (seq & 7)); }
    void rcvd_clear(uint16_t seq) { rcvd_[(seq % kMaxDupChk) >> 3] &= (uint8_t)~(1 << (seq & 7)); }
    long in_flight() const { return mode_ == Mode::Tcp ? (long)pending_.size() : ntransmitted_ - nreceived_ - nerrors_; }
    void update_interval();
    std::string pr_addr(const sockaddr* sa, socklen_t len, bool resolve = true);
    std::string timestamp();
    std::string time_text(long triptime);
};

std::string Ping::timestamp() {
    if (!timestamps_) return "";
    struct timeval tv;
    gettimeofday(&tv, nullptr);
    char buf[48];
    snprintf(buf, sizeof buf, "[%lu.%06lu] ", (unsigned long)tv.tv_sec, (unsigned long)tv.tv_usec);
    return buf;
}

std::string Ping::time_text(long triptime) {
    char buf[64];
    if (rtt_precision_) snprintf(buf, sizeof buf, " time=%ld.%03ld ms", triptime / 1000, triptime % 1000);
    else if (triptime >= 100000 - 50) snprintf(buf, sizeof buf, " time=%ld ms", (triptime + 500) / 1000);
    else if (triptime >= 10000 - 5)
        snprintf(buf, sizeof buf, " time=%ld.%01ld ms", (triptime + 50) / 1000, ((triptime + 50) % 1000) / 100);
    else if (triptime >= 1000)
        snprintf(buf, sizeof buf, " time=%ld.%02ld ms", (triptime + 5) / 1000, ((triptime + 5) % 1000) / 10);
    else snprintf(buf, sizeof buf, " time=%ld.%03ld ms", triptime / 1000, triptime % 1000);
    return buf;
}

std::string Ping::pr_addr(const sockaddr* sa, socklen_t len, bool resolve) {
    std::string key((const char*)sa, len);
    key += resolve ? '1' : '0';
    if (key == last_addr_key_) return last_addr_text_;
    char address[NI_MAXHOST] = "", name[NI_MAXHOST] = "";
    getnameinfo(sa, len, address, sizeof address, nullptr, 0, NI_NUMERICHOST);
    if (resolve && (force_lookup_ || !numeric_) && c_.alive()) getnameinfo(sa, len, name, sizeof name, nullptr, 0, 0);
    std::string r = (*name && strcmp(name, address) != 0) ? std::string(name) + " (" + address + ")" : std::string(address);
    last_addr_key_ = key;
    last_addr_text_ = r;
    return r;
}

void Ping::parse(std::vector<std::string>& targets) {
    const char* spec = tcping_ ? "46c:Dhi:np:qvVw:W:" : "h?4bRT:6F:N:3aABc:CdDe:fHi:I:l:Lm:M:nOp:qQ:rs:S:t:UvVw:W:";
    GetOpt g(c_.args, spec);
    const std::string& a0 = c_.args[0];
    if (!tcping_ && !a0.empty() && a0.back() == '4') family_ = AF_INET;
    if (!tcping_ && !a0.empty() && a0.back() == '6') family_ = AF_INET6;
    if (tcping_) {
        npackets_ = 4;
        lingertime_ = 2000000;
    }
    int ch;
    while ((ch = g.next()) != 0) {
        switch (ch) {
            case '4':
                if (family_ == AF_INET6) die(2, "only one -4 or -6 option may be specified");
                family_ = AF_INET;
                break;
            case '6':
                if (family_ == AF_INET) die(2, "only one -4 or -6 option may be specified");
                family_ = AF_INET6;
                break;
            case '3': rtt_precision_ = true; break;
            case 'b': broadcast_ = true; break;
            case 'e': ident_ = (int)strtoul_or_err(g.optarg, "invalid argument", 0, 0xFFFF); break;
            case 'R':
            case 'T':
                die(2, std::string("-") + (char)ch + ": IP options (record route, timestamps) aren't supported here");
            case 'F':
            case 'N':
                die(2, std::string("-") + (char)ch + ": IPv6 flow labels and node info queries aren't supported here");
            case 'a': audible_ = true; break;
            case 'A': adaptive_ = true; break;
            case 'B': case 'C': case 'd': case 'L': case 'r': case 'U': break;
            case 'c':
                npackets_ = tcping_ ? strtol_or_err(g.optarg, "invalid argument", 0, LONG_MAX)
                                    : strtol_or_err(g.optarg, "invalid argument", 1, LONG_MAX);
                break;
            case 'D': timestamps_ = true; break;
            case 'H': force_lookup_ = true; break;
            case 'i': {
                double v = ping_strtod(g.optarg, "bad timing interval");
                if (v < 0 || v > (double)INT_MAX / 1000) die(2, "bad timing interval: " + g.optarg);
                interval_ = (int)(v * 1000);
                opt_interval_ = true;
                break;
            }
            case 'I': {
                unsigned char buf[16];
                if (inet_pton(AF_INET, g.optarg.c_str(), buf) == 1 || inet_pton(AF_INET6, g.optarg.c_str(), buf) == 1)
                    source_ = g.optarg;
                else device_ = g.optarg;
                break;
            }
            case 'l':
                preload_ = strtol_or_err(g.optarg, "invalid argument", 1, kMaxDupChk);
                if (!user_is_root() && preload_ > 3) die(2, "cannot set preload to value greater than 3: " + std::to_string(preload_));
                break;
            case 'm': strtoul_or_err(g.optarg, "invalid argument", 0, UINT_MAX); break;
            case 'M':
                if (g.optarg != "do" && g.optarg != "dont" && g.optarg != "want" && g.optarg != "probe")
                    die(2, "invalid -M argument: " + g.optarg);
                break;
            case 'n':
                numeric_ = true;
                force_lookup_ = false;
                break;
            case 'O': outstanding_ = true; break;
            case 'f':
                flood_ = true;
                numeric_ = true;
                break;
            case 'p':
                if (tcping_) {
                    port_ = (int)strtol_or_err(g.optarg, "invalid port", 1, 65535);
                    port_given_ = true;
                    break;
                }
                pattern_ = true;
                for (size_t k = 0; k < g.optarg.size(); k++)
                    if (!isxdigit((unsigned char)g.optarg[k])) die(2, "patterns must be specified as hex digits: " + g.optarg.substr(k));
                fill_.clear();
                for (size_t k = 0; k + 1 <= g.optarg.size() && fill_.size() < 16; k += 2)
                    fill_.push_back((uint8_t)strtoul(g.optarg.substr(k, 2).c_str(), nullptr, 16));
                break;
            case 'q': quiet_ = true; break;
            case 'Q': break;
            case 's': datalen_ = strtol_or_err(g.optarg, "invalid argument", 0, INT_MAX); break;
            case 'S': strtol_or_err(g.optarg, "invalid argument", 1, INT_MAX); break;
            case 't':
                ttl_ = (int)strtol_or_err(g.optarg, "invalid argument", 0, 255);
                break;
            case 'v': verbose_ = true; break;
            case 'V':
                out() += tcping_ ? "tcping from nxsh (iputils ping 20250605's format)\n" : "ping from iputils 20250605 (nxsh)\n";
                throw Exit{0};
            case 'w': deadline_ = strtol_or_err(g.optarg, "invalid argument", 0, INT_MAX); break;
            case 'W': {
                double v = ping_strtod(g.optarg, "bad linger time");
                if (v < 0 || v > (double)UINT_MAX / 1000000) die(2, "bad linger time: " + g.optarg);
                lingertime_ = (uint32_t)(v * 1000000);
                break;
            }
            case 'h': usage();
            case '?':
                if (g.bad == 0) usage();   // -? itself
                if (g.missing) warn(std::string("option requires an argument -- '") + g.bad + "'");
                else warn(std::string("invalid option -- '") + g.bad + "'");
                usage();
            default: usage();
        }
    }
    targets = g.operands;
}

bool Ping::open_icmp(int family) {
    int proto = family == AF_INET ? (int)IPPROTO_ICMP : (int)IPPROTO_ICMPV6;
    int fd = -1;
    raw_ = false;
    if (ident_ != 0) fd = socket(family, SOCK_DGRAM, proto);
    if (fd < 0) {
        fd = socket(family, SOCK_RAW, proto);
        raw_ = fd >= 0;
    }
    if (fd < 0) return false;
    fd_ = fd;
    return true;
}

void Ping::resolve(const std::string& target) {
    unsigned char buf[16];
    bool v4 = inet_pton(AF_INET, target.c_str(), buf) == 1;
    long max_s = family_ == AF_INET || v4 ? kIcmpMaxDatalen : kIcmp6MaxDatalen;
    if (!tcping_ && datalen_ > max_s)
        die(1, "invalid -s value: '" + std::to_string(datalen_) + "': out of range: 0 <= value <= " + std::to_string(max_s));

    struct addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_DGRAM;
    hints.ai_protocol = IPPROTO_UDP;
    hints.ai_flags = AI_CANONNAME;
    struct addrinfo* res = nullptr;
    int e = getaddrinfo(target.c_str(), nullptr, &hints, &res);
    if (e) die(2, target + ": " + gai_text(e));
    struct addrinfo* pick = nullptr;
    for (struct addrinfo* ai = res; ai; ai = ai->ai_next) {
        if (ai->ai_family != AF_INET && ai->ai_family != AF_INET6) continue;
        if (family_ != AF_UNSPEC && ai->ai_family != family_) continue;
        pick = ai;
        break;
    }
    if (!pick) {
        freeaddrinfo(res);
#ifdef EAI_ADDRFAMILY
        die(2, target + ": " + gai_text(EAI_ADDRFAMILY));
#else
        die(2, target + ": Address family for hostname not supported");
#endif
    }
    memcpy(&to_, pick->ai_addr, pick->ai_addrlen);
    to_len_ = pick->ai_addrlen;
    if (pick->ai_family == AF_INET) {
        if (v4) {
            hostname_ = target;
            numeric_ = true;
        } else {
            hostname_ = pick->ai_canonname && *pick->ai_canonname ? pick->ai_canonname : target;
        }
    } else {
        hostname_ = target;
        if (target.find(':') != std::string::npos) numeric_ = true;
    }
    freeaddrinfo(res);
    char text[NI_MAXHOST] = "";
    getnameinfo((sockaddr*)&to_, to_len_, text, sizeof text, nullptr, 0, NI_NUMERICHOST);
    to_text_ = text;
    if (to_.ss_family == AF_INET) {
        uint32_t a = ntohl(((sockaddr_in*)&to_)->sin_addr.s_addr);
        multicast_ = broadcast_ || (a >> 28) == 14;
    }
}

void Ping::setup_socket() {
    int family = to_.ss_family;
    if (mode_ == Mode::Icmp) {
#ifdef __linux__
        int on = 1;
        if (family == AF_INET) {
            setsockopt(fd_, IPPROTO_IP, IP_RECVERR, &on, sizeof on);
            setsockopt(fd_, IPPROTO_IP, IP_RECVTTL, &on, sizeof on);
        } else {
            setsockopt(fd_, IPPROTO_IPV6, IPV6_RECVERR, &on, sizeof on);
#ifdef IPV6_RECVHOPLIMIT
            setsockopt(fd_, IPPROTO_IPV6, IPV6_RECVHOPLIMIT, &on, sizeof on);
#endif
        }
#endif
        if (ttl_ >= 0) {
            if (family == AF_INET) {
                if (multicast_) {
                    unsigned char t = (unsigned char)ttl_;
                    if (setsockopt(fd_, IPPROTO_IP, IP_MULTICAST_TTL, &t, sizeof t) < 0)
                        die(2, std::string("cannot set multicast time-to-live: ") + strerror(errno));
                }
                if (setsockopt(fd_, IPPROTO_IP, IP_TTL, &ttl_, sizeof ttl_) < 0)
                    die(2, std::string("cannot set unicast time-to-live: ") + strerror(errno));
            } else {
                setsockopt(fd_, IPPROTO_IPV6, IPV6_UNICAST_HOPS, &ttl_, sizeof ttl_);
                setsockopt(fd_, IPPROTO_IPV6, IPV6_MULTICAST_HOPS, &ttl_, sizeof ttl_);
            }
        }
        if (broadcast_ && family == AF_INET) {
            int on1 = 1;
            if (setsockopt(fd_, SOL_SOCKET, SO_BROADCAST, &on1, sizeof on1) < 0)
                die(2, std::string("cannot set broadcasting: ") + strerror(errno));
        }
        if (!source_.empty()) {
            sockaddr_storage src{};
            socklen_t sl;
            if (family == AF_INET) {
                auto* s4 = (sockaddr_in*)&src;
                s4->sin_family = AF_INET;
                if (inet_pton(AF_INET, source_.c_str(), &s4->sin_addr) != 1) die(2, "invalid source address: " + source_);
                sl = sizeof *s4;
            } else {
                auto* s6 = (sockaddr_in6*)&src;
                s6->sin6_family = AF_INET6;
                if (inet_pton(AF_INET6, source_.c_str(), &s6->sin6_addr) != 1) die(2, "invalid source address: " + source_);
                sl = sizeof *s6;
            }
            if (bind(fd_, (sockaddr*)&src, sl) < 0) die(2, std::string("bind: ") + strerror(errno));
        }
        if (!device_.empty()) {
#if defined(__linux__) && defined(SO_BINDTODEVICE)
            if (setsockopt(fd_, SOL_SOCKET, SO_BINDTODEVICE, device_.c_str(), (socklen_t)device_.size() + 1) < 0)
                die(2, "SO_BINDTODEVICE " + device_ + ": " + strerror(errno));
#else
            die(2, "unknown iface: " + device_);
#endif
        }
        fcntl(fd_, F_SETFL, fcntl(fd_, F_GETFL, 0) | O_NONBLOCK);
        if (raw_ && ident_ < 0) {
            std::random_device rd;
            ident_ = (int)(rd() & 0xFFFF);
        }
    }
    // What each probe carries: a timestamp, then 0, 1, 2… or the -p pattern.
    if (datalen_ >= kTimevalSize) timing_ = true;
}

void Ping::header() {
    std::string& o = out();
    if (mode_ == Mode::Tcp) {
        if (tcping_) o += "TCPING " + hostname_ + " (" + to_text_ + ") port " + std::to_string(port_) + "\n";
        else o += "PING " + hostname_ + " (" + to_text_ + ") via TCP port " + std::to_string(port_) + "\n";
        return;
    }
    if (pattern_ && !quiet_) {
        char b[8];
        o += "PATTERN: 0x";
        for (uint8_t v : fill_) {
            snprintf(b, sizeof b, "%02x", v);
            o += b;
        }
        o += "\n";
    }
    o += "PING " + hostname_ + " (" + to_text_ + ") ";
    if (!source_.empty() || !device_.empty()) o += "from " + (source_.empty() ? std::string("?") : source_) + " " + device_ + ": ";
    if (to_.ss_family == AF_INET) o += std::to_string(datalen_) + "(" + std::to_string(datalen_ + 8 + 20) + ") bytes of data.\n";
    else o += std::to_string(datalen_) + " data bytes\n";
}

int Ping::send_probe() {
    uint16_t seq = (uint16_t)(ntransmitted_ + 1);
    int64_t now = mono_us();
    if (mode_ == Mode::Tcp) {
        int fd = socket(to_.ss_family, SOCK_STREAM, 0);
        if (fd < 0) return -1;
        fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
        sockaddr_storage dst = to_;
        if (dst.ss_family == AF_INET) ((sockaddr_in*)&dst)->sin_port = htons((uint16_t)port_);
        else ((sockaddr_in6*)&dst)->sin6_port = htons((uint16_t)port_);
        int r = connect(fd, (sockaddr*)&dst, to_len_);
        if (r < 0 && errno != EINPROGRESS) {
            int e = errno;
            if (e == ECONNREFUSED) {
                // Refused at once (a local port): that is the answer.
                pending_.push_back({fd, seq, now});
                return 0;
            }
            close(fd);
            errno = e;
            return -1;
        }
        pending_.push_back({fd, seq, now});
        return 0;
    }
    std::vector<uint8_t> pkt(8 + (size_t)datalen_);
    bool v6 = to_.ss_family == AF_INET6;
    pkt[0] = v6 ? 128 : 8;   // echo request
    pkt[1] = 0;
    pkt[4] = (uint8_t)((ident_ >= 0 ? ident_ : 0) >> 8);
    pkt[5] = (uint8_t)(ident_ >= 0 ? ident_ : 0);
    pkt[6] = (uint8_t)(seq >> 8);
    pkt[7] = (uint8_t)seq;
    for (long i = 0; i < datalen_; i++)
        pkt[8 + (size_t)i] = pattern_ && !fill_.empty() ? fill_[(size_t)i % fill_.size()] : (uint8_t)i;
    if (timing_) {
        // Microseconds of the steady clock, in the space iputils gives a timeval.
        uint64_t t = (uint64_t)now;
        for (int k = 0; k < 8; k++) pkt[8 + k] = (uint8_t)(t >> (8 * k));
        for (int k = 8; k < kTimevalSize; k++) pkt[8 + k] = 0;
    }
    if (!v6) {
        uint16_t ck = in_cksum(pkt.data(), pkt.size());
        pkt[2] = (uint8_t)(ck >> 8);
        pkt[3] = (uint8_t)ck;
    }
    ssize_t n = sendto(fd_, pkt.data(), pkt.size(), 0, (sockaddr*)&to_, to_len_);
    if (n == (ssize_t)pkt.size()) return 0;
    return -1;
}

void Ping::update_interval() {
    int est = rtt_ ? (int)(rtt_ / 8) : interval_ * 1000;
    interval_ = (est + rtt_addend_ + 500) / 1000;
    if (!user_is_root() && interval_ < kMinUserIntervalMs) interval_ = kMinUserIntervalMs;
}

void Ping::gather(int cc, uint16_t seq, int hops, int64_t triptime64, bool have_time, const std::string& from,
                  const std::string& extra, bool csfailed, bool wrong_source) {
    bool dupflag = false;
    long triptime = 0;
    ++nreceived_;
    if (timing_ && have_time) {
        if (triptime64 < 0) triptime64 = 0;
        triptime = (long)triptime64;
        if (!csfailed) {
            tsum_ += (double)triptime;
            tsum2_ += (double)((long long)triptime * (long long)triptime);
            if (triptime < tmin_) tmin_ = triptime;
            if (triptime > tmax_) tmax_ = triptime;
            if (!rtt_) rtt_ = (uint64_t)triptime * 8;
            else rtt_ += (uint64_t)((int64_t)triptime - (int64_t)(rtt_ / 8));
            if (adaptive_) update_interval();
        }
    }
    if (csfailed) {
        ++nchecksum_;
        --nreceived_;
    } else if (rcvd_test(seq)) {
        ++nrepeats_;
        --nreceived_;
        dupflag = true;
    } else {
        rcvd_set(seq);
    }
    if (quiet_) return;
    std::string& o = out();
    if (flood_) {
        o += csfailed ? "\bC" : "\b \b";
        return;
    }
    o += timestamp();
    if (mode_ == Mode::Tcp) o += from + extra;
    else {
        o += std::to_string(cc) + " bytes from " + from + ":";
        o += " icmp_seq=" + std::to_string(seq);
        if (verbose_ && ident_ != -1) o += " ident=" + std::to_string(ident_);
        if (hops >= 0) o += " ttl=" + std::to_string(hops);
        if (cc < datalen_ + 8) {
            o += " (truncated)\n";
            return;
        }
    }
    if (timing_ && have_time) o += time_text(triptime);
    if (dupflag && (!multicast_ || verbose_)) o += " (DUP!)";
    if (csfailed) o += " (BAD CHECKSUM!)";
    if (wrong_source) o += " (DIFFERENT ADDRESS!)";
    if (audible_) o += "\a";
    o += "\n";
}

std::string icmp4_text(int type, int code, uint32_t info) {
    switch (type) {
        case 0: return "Echo Reply";
        case 3:
            switch (code) {
                case 0: return "Destination Net Unreachable";
                case 1: return "Destination Host Unreachable";
                case 2: return "Destination Protocol Unreachable";
                case 3: return "Destination Port Unreachable";
                case 4: return "Frag needed and DF set (mtu = " + std::to_string(info) + ")";
                case 5: return "Source Route Failed";
                case 6: return "Destination Net Unknown";
                case 7: return "Destination Host Unknown";
                case 8: return "Source Host Isolated";
                case 9: return "Destination Net Prohibited";
                case 10: return "Destination Host Prohibited";
                case 11: return "Destination Net Unreachable for Type of Service";
                case 12: return "Destination Host Unreachable for Type of Service";
                case 13: return "Packet filtered";
                case 14: return "Precedence Violation";
                case 15: return "Precedence Cutoff";
                default: return "Dest Unreachable, Bad Code: " + std::to_string(code);
            }
        case 4: return "Source Quench";
        case 5: return "Redirect";
        case 8: return "Echo Request";
        case 11:
            if (code == 0) return "Time to live exceeded";
            if (code == 1) return "Frag reassembly time exceeded";
            return "Time exceeded, Bad Code: " + std::to_string(code);
        case 12: return "Parameter problem: pointer = " + std::to_string(info >> 24);
        default: return "Bad ICMP type: " + std::to_string(type);
    }
}

[[maybe_unused]] std::string icmp6_text(int type, int code, uint32_t info) {
    switch (type) {
        case 1: {
            std::string s = "Destination unreachable: ";
            switch (code) {
                case 0: return s + "No route";
                case 1: return s + "Administratively prohibited";
                case 2: return s + "Beyond scope of source address";
                case 3: return s + "Address unreachable";
                case 4: return s + "Port unreachable";
                case 5: return s + "Source address failed ingress/egress policy";
                case 6: return s + "Reject route to destination";
                default: return s + "Unknown code " + std::to_string(code);
            }
        }
        case 2: return "Packet too big: mtu=" + std::to_string(info) + (code ? ", code=" + std::to_string(code) : std::string());
        case 3:
            if (code == 0) return "Time exceeded: Hop limit";
            if (code == 1) return "Time exceeded: Defragmentation failure";
            return "Time exceeded: code " + std::to_string(code);
        case 4: return "Parameter problem: code " + std::to_string(code) + " at " + std::to_string(info);
        case 128: return "Echo request";
        case 129: return "Echo reply";
        default: return "unknown icmp type: " + std::to_string(type);
    }
}

#ifdef __linux__
// An ICMP error about one of our probes (unreachable, TTL exceeded), from the
// socket's error queue as iputils reads it.
bool Ping::receive_error_msg() {
    uint8_t icmph[8];
    char cbuf[512];
    sockaddr_storage target{};
    struct iovec iov = {icmph, sizeof icmph};
    struct msghdr msg{};
    msg.msg_name = &target;
    msg.msg_namelen = sizeof target;
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    msg.msg_control = cbuf;
    msg.msg_controllen = sizeof cbuf;
    ssize_t res = recvmsg(fd_, &msg, MSG_ERRQUEUE | MSG_DONTWAIT);
    if (res < 0) return false;
    struct sock_extended_err* e = nullptr;
    for (struct cmsghdr* ch = CMSG_FIRSTHDR(&msg); ch; ch = CMSG_NXTHDR(&msg, ch)) {
        if ((ch->cmsg_level == IPPROTO_IP && ch->cmsg_type == IP_RECVERR) ||
            (ch->cmsg_level == IPPROTO_IPV6 && ch->cmsg_type == IPV6_RECVERR))
            e = (struct sock_extended_err*)CMSG_DATA(ch);
    }
    if (!e) return true;
    if (e->ee_origin == SO_EE_ORIGIN_LOCAL) {
        if (!quiet_) {
            if (flood_) out() += "E";
            else if (e->ee_errno != EMSGSIZE) warn(std::string("local error: ") + strerror((int)e->ee_errno));
            else warn("local error: message too long, mtu=" + std::to_string(e->ee_info));
        }
        nerrors_++;
        return true;
    }
    bool v6 = to_.ss_family == AF_INET6;
    if ((!v6 && e->ee_origin == SO_EE_ORIGIN_ICMP) || (v6 && e->ee_origin == SO_EE_ORIGIN_ICMP6)) {
        if (res < 8 || icmph[0] != (v6 ? 128 : 8)) return true;
        uint16_t seq = (uint16_t)(icmph[6] << 8 | icmph[7]);
        nerrors_++;
        if (quiet_) return true;
        if (flood_) {
            out() += "\bE";
            return true;
        }
        const sockaddr* from = SO_EE_OFFENDER(e);
        socklen_t fl = v6 ? sizeof(sockaddr_in6) : sizeof(sockaddr_in);
        std::string& o = out();
        o += timestamp();
        o += "From " + pr_addr(from, fl) + " icmp_seq=" + std::to_string(seq) + " ";
        o += (v6 ? icmp6_text(e->ee_type, e->ee_code, e->ee_info) : icmp4_text(e->ee_type, e->ee_code, e->ee_info)) + "\n";
    }
    return true;
}
#endif

void Ping::receive_icmp(bool err_ready) {
#ifdef __linux__
    if (err_ready) receive_error_msg();
#else
    (void)err_ready;
#endif
    while (c_.alive()) {
        uint8_t buf[65536 + 128];
        char cbuf[512];
        sockaddr_storage from{};
        struct iovec iov = {buf, sizeof buf};
        struct msghdr msg{};
        msg.msg_name = &from;
        msg.msg_namelen = sizeof from;
        msg.msg_iov = &iov;
        msg.msg_iovlen = 1;
        msg.msg_control = cbuf;
        msg.msg_controllen = sizeof cbuf;
        ssize_t cc = recvmsg(fd_, &msg, MSG_DONTWAIT);
        int64_t now = mono_us();
        if (cc < 0) {
#ifdef __linux__
            if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
                if (receive_error_msg()) continue;
            }
#endif
            return;
        }
        bool v6 = to_.ss_family == AF_INET6;
        int hlen = 0, hops = -1;
        if (!v6 && raw_) {
            if (cc < 20) continue;
            hlen = (buf[0] & 0x0f) * 4;
            if (cc < hlen + 8 || hlen < 20) continue;
            hops = buf[8];
        } else {
#ifdef __linux__
            for (struct cmsghdr* ch = CMSG_FIRSTHDR(&msg); ch; ch = CMSG_NXTHDR(&msg, ch)) {
                if (!v6 && ch->cmsg_level == IPPROTO_IP && ch->cmsg_type == IP_TTL) memcpy(&hops, CMSG_DATA(ch), sizeof hops);
                if (v6 && ch->cmsg_level == IPPROTO_IPV6 && ch->cmsg_type == IPV6_HOPLIMIT) memcpy(&hops, CMSG_DATA(ch), sizeof hops);
            }
#endif
            if (!v6 && !raw_ && hops < 0) hops = 0;
        }
        const uint8_t* icp = buf + hlen;
        int len = (int)cc - hlen;
        if (len < 8) continue;
        int type = icp[0];
        uint16_t id = (uint16_t)(icp[4] << 8 | icp[5]);
        uint16_t seq = (uint16_t)(icp[6] << 8 | icp[7]);
        bool ours_id = !raw_ || id == (uint16_t)ident_;
        if (type == (v6 ? 129 : 0)) {
            if (!ours_id) continue;
            bool wrong_source = false;
            if (!v6 && !multicast_ && ((sockaddr_in*)&from)->sin_addr.s_addr != ((sockaddr_in*)&to_)->sin_addr.s_addr)
                wrong_source = true;
            bool csfailed = !v6 && raw_ && in_cksum(icp, (size_t)len) != 0;
            bool have_time = false;
            int64_t trip = 0;
            if (timing_ && len >= 8 + kTimevalSize) {
                uint64_t t = 0;
                for (int k = 0; k < 8; k++) t |= (uint64_t)icp[8 + k] << (8 * k);
                trip = now - (int64_t)t;
                have_time = true;
            }
            socklen_t fl = v6 ? sizeof(sockaddr_in6) : sizeof(sockaddr_in);
            std::string fromtxt = pr_addr((sockaddr*)&from, fl);
            gather(len, seq, hops, trip, have_time, fromtxt, "", csfailed, wrong_source);
        } else if (raw_ && !v6 && (type == 3 || type == 11 || type == 12)) {
            // On a raw socket the error arrives as a packet too; the error
            // queue reports it, so only count it here when there is no queue.
#ifndef __linux__
            if (len >= 8 + 20 + 8) {
                const uint8_t* iph = icp + 8;
                int ihl = (iph[0] & 0x0f) * 4;
                if (len >= 8 + ihl + 8) {
                    const uint8_t* inner = iph + ihl;
                    uint16_t iid = (uint16_t)(inner[4] << 8 | inner[5]);
                    uint16_t iseq = (uint16_t)(inner[6] << 8 | inner[7]);
                    if (inner[0] == 8 && iid == (uint16_t)ident_) {
                        nerrors_++;
                        if (!quiet_) {
                            std::string& o = out();
                            o += timestamp() + "From " + pr_addr((sockaddr*)&from, sizeof(sockaddr_in)) + " icmp_seq=" +
                                 std::to_string(iseq) + " " + icmp4_text(type, icp[1], 0) + "\n";
                        }
                    }
                }
            }
#endif
        }
    }
}

void Ping::receive_tcp(int timeout_ms) {
    if (pending_.empty()) {
        if (timeout_ms > 0) {
            struct timespec ts = {timeout_ms / 1000, (long)(timeout_ms % 1000) * 1000000L};
            nanosleep(&ts, nullptr);
        }
        return;
    }
    std::vector<struct pollfd> fds;
    for (auto& p : pending_) fds.push_back({p.fd, POLLOUT, 0});
    int r = poll(fds.data(), (nfds_t)fds.size(), timeout_ms);
    int64_t now = mono_us();
    std::vector<Pending> keep;
    for (size_t k = 0; k < pending_.size(); k++) {
        Pending p = pending_[k];
        bool done = r > 0 && (fds[k].revents & (POLLOUT | POLLERR | POLLHUP));
        if (!done) {
            if ((uint64_t)(now - p.sent) >= lingertime_) {
                close(p.fd);   // no answer: lost
                if (outstanding_ && !quiet_) {}
                continue;
            }
            keep.push_back(p);
            continue;
        }
        int err = 0;
        socklen_t el = sizeof err;
        if (getsockopt(p.fd, SOL_SOCKET, SO_ERROR, &err, &el) < 0) err = errno;
        close(p.fd);
        std::string from = pr_addr((sockaddr*)&to_, to_len_);
        if (err == 0 || err == ECONNREFUSED || err == ECONNRESET) {
            bool open = err == 0;
            if (tcping_ && !open) {
                // A closed port answers, but it isn't what tcping looks for.
                nclosed_++;
                if (!quiet_) {
                    std::string& o = out();
                    o += timestamp() + "port " + std::to_string(port_) + " closed on " + from + ": tcp_seq=" + std::to_string(p.seq) +
                         time_text(now - p.sent) + "\n";
                }
                continue;
            }
            std::string extra = tcping_ ? std::string(": tcp_seq=") + std::to_string(p.seq)
                                        : std::string(" port ") + std::to_string(port_) + (open ? " (open)" : " (closed)") +
                                              ": tcp_seq=" + std::to_string(p.seq);
            std::string what = tcping_ ? "port " + std::to_string(port_) + " open on " + from : "reply from " + from;
            gather(0, p.seq, -1, now - p.sent, true, what, extra);
        } else {
            nerrors_++;
            if (!quiet_) {
                std::string& o = out();
                o += timestamp() + "From " + from + " tcp_seq=" + std::to_string(p.seq) + " " + strerror(err) + "\n";
            }
        }
    }
    pending_.swap(keep);
}

void Ping::receive(int timeout_ms) {
    if (mode_ == Mode::Tcp) {
        receive_tcp(timeout_ms);
        return;
    }
    struct pollfd p = {fd_, POLLIN, 0};
    int r = poll(&p, 1, timeout_ms);
    if (r <= 0) return;
    receive_icmp((p.revents & POLLERR) != 0);
}

void Ping::main_loop() {
    start_time_ = mono_us();
    int64_t deadline_at = deadline_ ? start_time_ + deadline_ * 1000000LL : 0;
    int64_t exit_at = 0;
    int64_t next_send = start_time_;
    long tokens_burst = preload_ - 1;   // probes sent at once at the start
    while (true) {
        if (!c_.alive()) break;
        if (npackets_ && nreceived_ + nerrors_ + nclosed_ >= npackets_) break;
        if (deadline_ && nerrors_) break;
        int64_t now = mono_us();
        if (deadline_at && now >= deadline_at) break;
        if (exit_at && now >= exit_at) break;

        bool done_sending = npackets_ && ntransmitted_ >= npackets_ && !deadline_;
        if (!done_sending && now >= next_send) {
            if (outstanding_ && ntransmitted_ > 0 && !rcvd_test((uint16_t)ntransmitted_) && !quiet_) {
                out() += timestamp() + "no answer yet for icmp_seq=" + std::to_string(ntransmitted_ % kMaxDupChk) + "\n";
            }
            int r = send_probe();
            int e = errno;
            ntransmitted_++;
            rcvd_clear((uint16_t)ntransmitted_);
            cur_time_ = now;
            if (r < 0) {
                if (e == EMSGSIZE) nerrors_++;
                else {
                    nerrors_++;
                    if (!quiet_) {
                        if (flood_) out() += "E";
                        else warn(std::string(mode_ == Mode::Tcp ? "connect" : "sendmsg") + ": " + strerror(e));
                    }
                }
            } else if (flood_ && !quiet_) {
                out() += ".";
            }
            if (tokens_burst > 0) tokens_burst--;
            else next_send = std::max(next_send + (int64_t)interval_ * 1000, now - (int64_t)interval_ * 1000);
            // A flood with no replies coming back slows to 100 probes a second.
            if (!interval_ && in_flight() >= preload_) next_send = now + kMinIntervalMs * 1000;
            flush();
            continue;
        }
        if (npackets_ && ntransmitted_ >= npackets_ && !deadline_ && !exit_at) {
            uint64_t waittime;
            if (nreceived_) {
                waittime = 2 * (uint64_t)tmax_;
                if (waittime < 1000ull * (uint64_t)interval_) waittime = 1000ull * (uint64_t)interval_;
            } else {
                waittime = lingertime_;
            }
            exit_at = now + (int64_t)waittime;
        }
        int64_t until = INT64_MAX;
        if (!done_sending) until = std::min(until, next_send);
        if (exit_at) until = std::min(until, exit_at);
        if (deadline_at) until = std::min(until, deadline_at);
        int64_t wait_us = until == INT64_MAX ? 200000 : until - now;
        if (wait_us < 0) wait_us = 0;
        int wait_ms = (int)std::min<int64_t>((wait_us + 999) / 1000, 200);   // wake up to notice Ctrl+C
        receive(wait_ms);
        flush();
    }
}

int Ping::finish() {
    int64_t tv_us = cur_time_ - start_time_;
    if (tv_us < 0) tv_us = 0;
    std::string& o = out();
    char buf[256];
    o += "\n";
    o += "--- " + hostname_ + (tcping_ ? " tcping" : " ping") + " statistics ---\n";
    if (tcping_) {
        long lost = ntransmitted_ - nreceived_ - nclosed_ - nerrors_;
        o += std::to_string(ntransmitted_) + " probes sent, " + std::to_string(nreceived_) + " open, " + std::to_string(nclosed_) +
             " closed, " + std::to_string(lost < 0 ? 0 : lost) + " unanswered";
        if (nerrors_) o += ", +" + std::to_string(nerrors_) + " errors";
        snprintf(buf, sizeof buf, ", time %llums", (unsigned long long)((tv_us + 500) / 1000));
        o += buf;
    } else {
        o += std::to_string(ntransmitted_) + " packets transmitted, " + std::to_string(nreceived_) + " received";
        if (nrepeats_) o += ", +" + std::to_string(nrepeats_) + " duplicates";
        if (nchecksum_) o += ", +" + std::to_string(nchecksum_) + " corrupted";
        if (nerrors_) o += ", +" + std::to_string(nerrors_) + " errors";
        if (ntransmitted_) {
            snprintf(buf, sizeof buf, ", %g%% packet loss",
                     (float)((((long long)(ntransmitted_ - nreceived_)) * 100.0) / ntransmitted_));
            o += buf;
            snprintf(buf, sizeof buf, ", time %llums", (unsigned long long)((tv_us + 500) / 1000));
            o += buf;
        }
    }
    o += "\n";
    std::string comma;
    if (nreceived_ && timing_) {
        long total = nreceived_ + nrepeats_;
        long tmavg = (long)(tsum_ / total);
        long long tmvar;
        if (tsum_ < INT_MAX) tmvar = (long long)((tsum2_ - ((tsum_ * tsum_) / total)) / total);
        else tmvar = (long long)((tsum2_ / total) - (double)tmavg * (double)tmavg);
        long tmdev = llsqrt(tmvar);
        snprintf(buf, sizeof buf, "rtt min/avg/max/mdev = %ld.%03ld/%lu.%03ld/%ld.%03ld/%ld.%03ld ms", tmin_ / 1000, tmin_ % 1000,
                 (unsigned long)(tmavg / 1000), tmavg % 1000, tmax_ / 1000, tmax_ % 1000, tmdev / 1000, tmdev % 1000);
        o += buf;
        comma = ", ";
    }
    if (nreceived_ && (!interval_ || flood_ || adaptive_) && ntransmitted_ > 1) {
        int ipg = (int)(tv_us / (ntransmitted_ - 1));
        snprintf(buf, sizeof buf, "%sipg/ewma %d.%03d/%d.%03d ms", comma.c_str(), ipg / 1000, ipg % 1000, (int)(rtt_ / 8000),
                 (int)((rtt_ / 8) % 1000));
        o += buf;
    }
    o += "\n";
    flush();
    if (tcping_) return nreceived_ ? 0 : 1;
    return (!nreceived_ || (deadline_ && nreceived_ < npackets_)) ? 1 : 0;
}

int Ping::run() {
    try {
        std::vector<std::string> targets;
        parse(targets);
        if (targets.empty()) {
            if (tcping_) usage();
            die(2, "usage error: Destination address required");
        }
        std::string target = targets.back();
        if (tcping_ && targets.size() >= 2) {
            target = targets[targets.size() - 2];
            port_ = (int)strtol_or_err(targets.back(), "invalid port", 1, 65535);
            port_given_ = true;
        }
        if (tcping_) {
            mode_ = Mode::Tcp;
            timing_ = true;
        } else {
            // The sockets come first, as in iputils: they decide which
            // address families can be pinged.
            bool v4 = false, v6 = false;
            int fd4 = -1;
            if (family_ != AF_INET6) {
                v4 = open_icmp(AF_INET);
                if (v4) {
                    fd4 = fd_;
                    fd_ = -1;
                }
            }
            bool raw4 = raw_;
            int fd6 = -1;
            if (family_ != AF_INET) {
                v6 = open_icmp(AF_INET6);
                if (v6) {
                    fd6 = fd_;
                    fd_ = -1;
                }
            }
            bool raw6 = raw_;
            if (!v4 && !v6) {
                mode_ = Mode::Tcp;
            }
            if (mode_ == Mode::Icmp) {
                int want = family_;
                if (want == AF_UNSPEC) want = !v4 ? AF_INET6 : !v6 ? AF_INET : AF_UNSPEC;
                int saved = family_;
                family_ = want;
                try {
                    resolve(target);
                } catch (...) {
                    if (fd4 >= 0) close(fd4);
                    if (fd6 >= 0) close(fd6);
                    throw;
                }
                family_ = saved;
                if (to_.ss_family == AF_INET) {
                    fd_ = fd4;
                    raw_ = raw4;
                    if (fd6 >= 0) close(fd6);
                } else {
                    fd_ = fd6;
                    raw_ = raw6;
                    if (fd4 >= 0) close(fd4);
                }
            }
        }
        if (mode_ == Mode::Tcp) {
            if (to_len_ == 0) resolve(target);
            timing_ = true;
            if (!tcping_)
                warn("ICMP isn't allowed here; timing TCP connections to port " + std::to_string(port_) +
                     " instead (a refused connection still means the host is up)");
        }
        if (flood_ && !opt_interval_) interval_ = 0;
        if (!user_is_root() && interval_ < kMinUserIntervalMs)
            die(2, "cannot flood, minimal interval for user must be >= " + std::to_string(kMinUserIntervalMs) + " ms, use -i " +
                       str_interval(kMinUserIntervalMs) + " (or higher)");
        if (preload_ > 0 && interval_ >= INT_MAX / preload_) die(2, "illegal preload and/or interval: " + std::to_string(interval_));
        if (multicast_ && !broadcast_ && to_.ss_family == AF_INET && mode_ == Mode::Icmp) {
            uint32_t a = ntohl(((sockaddr_in*)&to_)->sin_addr.s_addr);
            if ((a & 0xff) == 0xff) die(2, "Do you want to ping broadcast? Then -b. If not, check your local firewall rules");
        }
        setup_socket();
        if (mode_ == Mode::Tcp) timing_ = true;
        header();
        flush();
        main_loop();
        return finish();
    } catch (const Exit& e) {
        return e.code;
    }
}

// ─── watch ───────────────────────────────────────────────────────────────────

const char* kWatchUsage =
    "\nUsage:\n"
    " watch [options] command\n"
    "\nOptions:\n"
    "  -b, --beep             beep if command has a non-zero exit\n"
    "  -c, --color            interpret ANSI color and style sequences\n"
    "  -C, --no-color         do not interpret ANSI color and style sequences\n"
    "  -d, --differences[=<permanent>]\n"
    "                         highlight changes between updates\n"
    "  -e, --errexit          exit if command has a non-zero exit\n"
    "  -g, --chgexit          exit when output from command changes\n"
    "  -q, --equexit <cycles>\n"
    "                         exit when output from command does not change\n"
    "  -n, --interval <secs>  seconds to wait between updates\n"
    "  -p, --precise          attempt run command in precise intervals\n"
    "  -r, --no-rerun         do not rerun program on window resize\n"
    "  -t, --no-title         turn off header\n"
    "  -w, --no-wrap          turn off line wrapping\n"
    "  -x, --exec             pass command to exec instead of \"sh -c\"\n"
    "\n"
    " -h, --help     display this help and exit\n"
    " -v, --version  output version information and exit\n"
    "\nFor more details see watch(1).\n";

const std::string kNoInput;

// procps' strtod_nol_or_err: a number in the C locale, or "<msg>: '<str>'".
bool watch_number(const std::string& s, double& out) {
    if (s.empty()) return false;
    errno = 0;
    char* end = nullptr;
    out = strtod(s.c_str(), &end);
    return !(errno || end == s.c_str() || (end && *end));
}

int watch_main(Cmd& c) {
    GetOpt g(c.args, "+bCced::ghq:n:prtwvx");
    g.longs = {{"color", {'c', 0}},     {"no-color", {'C', 0}},  {"differences", {'d', 2}}, {"help", {'h', 0}},
               {"interval", {'n', 1}},  {"beep", {'b', 0}},      {"errexit", {'e', 0}},     {"chgexit", {'g', 0}},
               {"equexit", {'q', 1}},   {"exec", {'x', 0}},      {"precise", {'p', 0}},     {"no-rerun", {'r', 0}},
               {"no-title", {'t', 0}},  {"no-wrap", {'w', 0}},   {"version", {'v', 0}}};
    double interval = 2;
    int max_cycles = 1;
    bool errexit = false, chgexit = false, equexit = false, exec = false, precise = false, title = true, beep = false;
    std::string env = c.sh->get("WATCH_INTERVAL");
    if (!env.empty()) {
        if (!watch_number(env, interval)) {
            live_err(c, "watch: Could not parse interval from WATCH_INTERVAL: '" + env + "'\n");
            return 1;
        }
    }
    int ch;
    while ((ch = g.next()) != 0) {
        switch (ch) {
            case 'b': beep = true; break;
            case 'c': case 'C': case 'd': case 'r': case 'w': break;
            case 'e': errexit = true; break;
            case 'g': chgexit = true; break;
            case 'q': {
                double v;
                if (!watch_number(g.optarg, v)) {
                    live_err(c, "watch: failed to parse argument: '" + g.optarg + "'\n");
                    return 1;
                }
                equexit = true;
                max_cycles = (int)v;
                break;
            }
            case 't': title = false; break;
            case 'x': exec = true; break;
            case 'n':
                if (!watch_number(g.optarg, interval)) {
                    live_err(c, "watch: failed to parse argument: '" + g.optarg + "'\n");
                    return 1;
                }
                break;
            case 'p': precise = true; break;
            case 'h':
                live_out(c) += kWatchUsage;
                return 0;
            case 'v':
                live_out(c) += "watch from procps-ng 4.0.4\n";
                return 0;
            default:
                if (!g.bad_long.empty()) {
                    if (g.missing) live_err(c, "watch: option '" + g.bad_long + "' requires an argument\n");
                    else live_err(c, "watch: unrecognized option '" + g.bad_long + "'\n");
                } else if (g.missing) {
                    live_err(c, std::string("watch: option requires an argument -- '") + g.bad + "'\n");
                } else {
                    live_err(c, std::string("watch: invalid option -- '") + g.bad + "'\n");
                }
                live_err(c, kWatchUsage);
                return 1;
        }
    }
    if (interval < 0.1) interval = 0.1;
    if (interval > UINT_MAX) interval = UINT_MAX;
    if (g.operands.empty()) {
        live_err(c, kWatchUsage);
        return 1;
    }
    std::string command;
    for (size_t k = 0; k < g.operands.size(); k++) command += (k ? " " : "") + g.operands[k];
    std::string host = platform::is_switch() ? "nintendo-switch" : "nxsh-host";
    int width = 80;
    std::string cols = c.sh->get("COLUMNS");
    if (!cols.empty() && atoi(cols.c_str()) > 0) width = atoi(cols.c_str());

    char ibuf[32];
    snprintf(ibuf, sizeof ibuf, "Every %.1fs: ", interval);
    const std::string left = ibuf;
    auto header_line = [&]() {
        time_t t = time(nullptr);
        struct tm tmv;
        int off;
        broken_down((int64_t)t, false, tmv, off);
        char ts[64];
        strftime(ts, sizeof ts, "%a %b %e %H:%M:%S %Y", &tmv);
        // ctime's newline counts in watch's width sums, so the date ends one
        // column short of the edge.
        std::string right = host + ": " + ts;
        int hlen = (int)left.size(), rhlen = (int)right.size() + 1;
        if (width < rhlen) return std::string();
        std::string line(width, ' ');
        auto put = [&](int at, const std::string& s) {
            for (size_t k = 0; k < s.size() && at + (int)k < width; k++) line[at + k] = s[k];
        };
        if (rhlen + hlen + 1 <= width) {
            put(0, left);
            if (rhlen + hlen + 2 <= width) {
                if (width < rhlen + hlen + 4) put(width - rhlen - 4, "... ");
                else if (width < rhlen + hlen + (int)command.size()) {
                    put(hlen, command.substr(0, (size_t)(width - rhlen - hlen - 4)));
                    put(width - rhlen - 4, "... ");
                } else {
                    put(hlen, command);
                }
            }
        }
        put(width - rhlen, right);
        line.resize((size_t)width - 1 > line.size() ? line.size() : (size_t)width - 1);
        while (!line.empty() && line.back() == ' ') line.pop_back();
        return line;
    };

    std::string last;
    bool first = true;
    int cycle_count = 0;
    int64_t next_loop = now_ms();
    while (c.alive()) {
        std::string screen;
        int st;
        if (exec) {
            std::vector<std::string> args = {"sh"};
            args.insert(args.end(), g.operands.begin(), g.operands.end());
            st = c.sh->run_script("exec 2>&1\n\"$@\"", args, &kNoInput, false, screen, true);
        } else {
            st = c.sh->run_script("exec 2>&1\n" + command, {"sh"}, &kNoInput, false, screen, true);
        }
        if (!c.alive()) break;
        bool unchanged = !first && screen == last;
        if (!unchanged) {
            std::string& o = live_out(c);
            if (!first) o += "\n";
            if (title) o += header_line() + "\n\n";
            o += screen;
            if (!screen.empty() && screen.back() != '\n') o += "\n";
            live_out(c);
        }
        if (st != 0) {
            if (beep) live_out(c) += "\a";
            if (errexit) {
                live_out(c) += "command exit with a non-zero status, press a key to exit\n";
                live_out(c);
                return 8;
            }
        }
        if (chgexit && !first && !unchanged) return 0;
        if (equexit) {
            if (cycle_count == max_cycles && unchanged) break;
            else if (unchanged) cycle_count++;
            else cycle_count = 0;
        }
        last = screen;
        first = false;
        int64_t wait_ms;
        if (precise) {
            next_loop += (int64_t)(interval * 1000);
            wait_ms = next_loop - now_ms();
        } else {
            wait_ms = (int64_t)(interval * 1000);
        }
        int64_t until = now_ms() + std::max<int64_t>(wait_ms, 0);
        while (c.alive() && now_ms() < until) {
            int64_t left_ms = until - now_ms();
            struct timespec ts = {0, (long)std::min<int64_t>(left_ms, 50) * 1000000L};
            nanosleep(&ts, nullptr);
        }
    }
    return 0;
}

}  // namespace

int c_ping(Cmd& c) {
    Ping p(c, false);
    return p.run();
}

int c_tcping(Cmd& c) {
    Ping p(c, true);
    return p.run();
}

int c_watch(Cmd& c) { return watch_main(c); }

}  // namespace oc::nxsh
