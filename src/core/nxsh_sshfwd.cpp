// nxsh_sshfwd.cpp — ssh's port forwarding: -L, -R and -D, and the config's
// LocalForward, RemoteForward and DynamicForward (src/core/nxsh_ssh.cpp runs
// them from ssh's loop).
//
// -L listens here and opens a direct-tcpip channel to host:hostport for each
// connection. -D listens here too and answers SOCKS4, SOCKS4a and SOCKS5
// CONNECT requests the same way. -R asks the server to listen
// (tcpip-forward); each forwarded-tcpip channel it opens is connected to
// host:hostport from here, or, for -R with a port only, answered as a SOCKS
// proxy. The specifications, the listening addresses (GatewayPorts) and the
// messages are OpenSSH's; Unix-domain sockets are not forwarded.
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>

#include "nxsh_cmd.hpp"
#include "nxsh_ssh.hpp"
#include "util.hpp"

namespace oc::nxsh::ssh {

namespace {

std::string lower_s(std::string s) {
    for (auto& ch : s) ch = (char)tolower((unsigned char)ch);
    return s;
}

bool yes(const std::string& v) {
    std::string l = lower_s(v);
    return l == "yes" || l == "true" || l == "on" || l == "1";
}

// A port as ssh reads one: 0-65535 (leading zeros allowed), or a service
// name. -1 when it is neither.
int a2port(const std::string& s) {
    if (s.empty()) return -1;
    if (s.find_first_not_of("0123456789") == std::string::npos) {
        size_t nz = s.find_first_not_of('0');
        if (nz != std::string::npos && s.size() - nz > 5) return -1;
        long v = atol(s.c_str());
        return v <= 65535 ? (int)v : -1;
    }
    static const struct {
        const char* name;
        int port;
    } services[] = {{"ftp", 21},    {"ssh", 22},     {"telnet", 23},    {"smtp", 25},     {"domain", 53},
                    {"http", 80},   {"www", 80},     {"pop3", 110},     {"imap", 143},    {"imap2", 143},
                    {"ldap", 389},  {"https", 443},  {"submission", 587}, {"imaps", 993}, {"pop3s", 995},
                    {"socks", 1080}, {"openvpn", 1194}, {"mysql", 3306}, {"postgresql", 5432},
                    {"http-alt", 8080}};
    for (auto& sv : services)
        if (s == sv.name) return sv.port;
    return -1;
}

struct Field {
    std::string arg;
    bool path = false;   // has a '/': a Unix-domain socket
};

// Splits at ':' as ssh does: a field in [ ] is taken as it is (IPv6
// addresses), and a backslash keeps the next character. False when a [ ]
// field is not closed, or is followed by more than a ':'.
bool fwd_fields(const std::string& spec, std::vector<Field>& out) {
    std::string s = trim(spec);
    size_t i = 0;
    while (i < s.size() && out.size() < 5) {
        Field f;
        if (s[i] == '[') {
            size_t e = i + 1;
            while (e < s.size() && s[e] != ']') {
                if (s[e] == '/') f.path = true;
                e++;
            }
            if (e >= s.size() || (e + 1 < s.size() && s[e + 1] != ':')) return false;
            f.arg = s.substr(i + 1, e - i - 1);
            i = e + 1 < s.size() ? e + 2 : e + 1;
        } else {
            size_t j = i;
            while (j < s.size() && s[j] != ':') {
                if (s[j] == '\\') {
                    if (++j >= s.size()) return false;
                } else if (s[j] == '/') {
                    f.path = true;
                }
                f.arg += s[j++];
            }
            i = j < s.size() ? j + 1 : j;
        }
        out.push_back(f);
    }
    return i >= s.size() && out.size() <= 4;
}

std::string port_s(int p) { return std::to_string(p); }

// What ssh's messages call the address a forward listens on.
std::string listen_name(const Forward& f, bool gateway) {
    if (f.bind_given) return f.bind;
    if (f.kind == 'R') return "LOCALHOST";
    return gateway ? "*" : "LOCALHOST";
}

std::string target_name(const Forward& f) {
    return f.host.empty() ? "socks:0" : f.host + ":" + port_s(f.hostport);
}

void set_nonblock(int fd) { fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK); }

std::string addr_text(const struct sockaddr* sa, int* port) {
    char buf[INET6_ADDRSTRLEN] = "";
    if (sa->sa_family == AF_INET) {
        auto* in = (const struct sockaddr_in*)sa;
        inet_ntop(AF_INET, &in->sin_addr, buf, sizeof buf);
        if (port) *port = ntohs(in->sin_port);
    } else if (sa->sa_family == AF_INET6) {
        auto* in6 = (const struct sockaddr_in6*)sa;
        inet_ntop(AF_INET6, &in6->sin6_addr, buf, sizeof buf);
        if (port) *port = ntohs(in6->sin6_port);
    }
    return buf;
}

// Writes all of data to a non-blocking socket (a SOCKS reply: a few bytes).
bool fd_write_all(Cmd& c, int fd, const std::string& data) {
    size_t off = 0;
    int64_t until = now_ms() + 10000;
    while (off < data.size()) {
        ssize_t n = ::send(fd, data.data() + off, data.size() - off, MSG_NOSIGNAL);
        if (n > 0) {
            off += (size_t)n;
            continue;
        }
        if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) return false;
        if (!c.alive()) throw Stop{};
        if (now_ms() > until) return false;
        struct pollfd p = {fd, POLLOUT, 0};
        poll(&p, 1, 50);
    }
    return true;
}

// A TCP connection from here, for -R: the non-blocking socket, or -1.
int connect_tcp(Cmd& c, const std::string& host, int port, std::string& addr_out) {
    struct addrinfo hints = {}, *res = nullptr;
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    std::string ps = port_s(port);
    if (getaddrinfo(host.c_str(), ps.c_str(), &hints, &res) != 0 || !res) return -1;
    int fd = -1;
    for (struct addrinfo* ai = res; ai && fd < 0; ai = ai->ai_next) {
        int s = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (s < 0) continue;
        set_nonblock(s);
        int e = ::connect(s, ai->ai_addr, ai->ai_addrlen);
        if (e != 0 && errno == EINPROGRESS) {
            int64_t until = now_ms() + 30000;
            struct pollfd p = {s, POLLOUT, 0};
            for (;;) {
                if (!c.alive()) {
                    close(s);
                    freeaddrinfo(res);
                    throw Stop{};
                }
                int r = poll(&p, 1, 50);
                if (r > 0) {
                    int soerr = 0;
                    socklen_t len = sizeof soerr;
                    getsockopt(s, SOL_SOCKET, SO_ERROR, &soerr, &len);
                    e = soerr ? -1 : 0;
                    break;
                }
                if (r < 0 || now_ms() > until) {
                    e = -1;
                    break;
                }
            }
        }
        if (e != 0) {
            close(s);
            continue;
        }
        fd = s;
        addr_out = addr_text(ai->ai_addr, nullptr);
    }
    freeaddrinfo(res);
    if (fd >= 0) {
        int one = 1;
        setsockopt(fd, IPPROTO_TCP, 1 /* TCP_NODELAY */, &one, sizeof one);
    }
    return fd;
}

// ─── SOCKS ───────────────────────────────────────────────────────────────────

// The SOCKS server's replies.
std::string socks_reply(int version, bool ok, int code5 = 1) {
    if (version == 4) return std::string("\0", 1) + (char)(ok ? 0x5a : 0x5b) + std::string(6, '\0');
    std::string r = {5, (char)(ok ? 0 : code5), 0, 1};
    return r + std::string(6, '\0');
}

}  // namespace

// ─── Specifications ──────────────────────────────────────────────────────────

bool parse_forward(char kind, const std::string& spec, Forward& f) {
    f = Forward();
    f.kind = kind;
    f.spec = spec;
    std::vector<Field> a;
    if (!fwd_fields(spec, a)) return false;
    size_t n = a.size();
    for (auto& x : a) f.path = f.path || x.path;
    if (f.path) return true;   // a Unix-domain socket: the caller says no
    switch (n) {
    case 1:   // port: -D, or a SOCKS proxy for -R
        f.port = a2port(a[0].arg);
        break;
    case 2:   // bind:port, the same
        f.bind = a[0].arg;
        f.bind_given = true;
        f.port = a2port(a[1].arg);
        break;
    case 3:   // port:host:hostport
        f.port = a2port(a[0].arg);
        f.host = a[1].arg;
        f.hostport = a2port(a[2].arg);
        break;
    case 4:   // bind:port:host:hostport
        f.bind = a[0].arg;
        f.bind_given = true;
        f.port = a2port(a[1].arg);
        f.host = a[2].arg;
        f.hostport = a2port(a[3].arg);
        break;
    default: return false;
    }
    if (kind == 'D' && n > 2) return false;
    if (kind == 'L' && n < 3) return false;
    if (n >= 3 && (f.hostport <= 0 || f.host.empty())) return false;
    if (f.port < 0 || (kind != 'R' && f.port == 0)) return false;
    return true;
}

std::string forward_text(const Forward& f) {
    std::string listen = (f.bind_given ? "[" + f.bind + "]:" : "") + port_s(f.port);
    if (f.kind == 'D') return "dynamicforward " + listen;
    std::string to = f.host.empty() ? "[socks]:0" : "[" + f.host + "]:" + port_s(f.hostport);
    return (f.kind == 'L' ? "localforward " : "remoteforward ") + listen + " " + to;
}

bool forward_option(const std::string& key, const std::vector<std::string>& args, std::string& value,
                    std::string& err) {
    char kind = key == "localforward" ? 'L' : key == "remoteforward" ? 'R' : 'D';
    if (kind == 'L' && args.size() < 2) {
        err = "Missing target argument.";
        return false;
    }
    size_t max = kind == 'D' ? 1 : 2;
    if (args.size() > max) {
        err = "keyword " + key + " extra arguments at end of line";
        return false;
    }
    value = args.size() == 2 ? args[0] + ":" + args[1] : args[0];
    Forward f;
    if (!parse_forward(kind, value, f)) {
        err = "Bad forwarding specification.";
        return false;
    }
    return true;
}

// ─── Forwarder ───────────────────────────────────────────────────────────────

struct Forwarder::Listener {
    Forward f;
    int fd = -1;                          // a socket here (-L, -D)
    LIBSSH2_LISTENER* remote = nullptr;   // the server's (-R)
    int bound = 0;                        // the port it listens on
    int no = -1;                          // its channel number in messages
};

struct Forwarder::Relay {
    Forward f;
    int no = 0;
    int fd = -1;
    LIBSSH2_CHANNEL* ch = nullptr;
    std::string from_ip;                  // who connected
    int from_port = 0;
    std::string to_ip;                    // and to which address here
    int listen_port = 0;
    // A SOCKS request still being read: from the socket (-D), or from the
    // channel (-R port).
    bool socks = false, remote_socks = false;
    bool agent = false;                   // an auth-agent channel (ssh -A)
    int socks_version = 0;
    bool socks_greeted = false;
    bool socks_decoding = false;          // "decode socksN" not said yet
    std::string socks_in;
    std::string to_ch, to_fd;             // read from one side, not yet written to the other
    bool fd_eof = false, ch_eof = false, eof_sent = false, shut = false, dead = false;
};

Forwarder::Forwarder(Client& client) : cl(client) {}

Forwarder::~Forwarder() {
    for (auto& r : relays) close_relay(*r);
    relays.clear();
    for (auto& l : listeners) {
        if (l->fd >= 0) {
            cl.debug(1, "channel " + port_s(l->no) + ": free: port listener, nchannels " + port_s((int)used.size()));
            used.erase(l->no);
            close(l->fd);
        }
        if (l->remote && cl.s)
            for (int i = 0; i < 50 && libssh2_channel_forward_cancel(l->remote) == LIBSSH2_ERROR_EAGAIN; i++) {
                struct pollfd p = {cl.fd, POLLIN, 0};
                poll(&p, 1, 10);
            }
    }
    for (auto* ch : closing)
        for (int i = 0; i < 50 && libssh2_channel_free(ch) == LIBSSH2_ERROR_EAGAIN; i++) {
            struct pollfd p = {cl.fd, POLLIN, 0};
            poll(&p, 1, 10);
        }
}

int Forwarder::take_no() {
    int n = 0;
    while (used.count(n)) n++;
    used.insert(n);
    return n;
}

bool Forwarder::active() const { return !listeners.empty() || !relays.empty(); }

bool Forwarder::listen_local(const Forward& f, bool gateway) {
    // Where: the loopback addresses, all of them (GatewayPorts, "*" or an
    // empty address), or the one given.
    bool wildcard = false;
    std::string addr;
    if (!f.bind_given) wildcard = gateway;
    else if (f.bind.empty() || f.bind == "*") wildcard = true;
    else if (f.bind != "localhost") addr = f.bind;
    std::string af = lower_s(cl.cfg.get("addressfamily", "any"));
    std::vector<struct sockaddr_storage> addrs;
    auto add4 = [&](uint32_t a) {
        struct sockaddr_storage ss = {};
        auto* in = (struct sockaddr_in*)&ss;
        in->sin_family = AF_INET;
        in->sin_port = htons((uint16_t)f.port);
        in->sin_addr.s_addr = htonl(a);
        addrs.push_back(ss);
    };
    auto add6 = [&](bool any) {
        struct sockaddr_storage ss = {};
        auto* in6 = (struct sockaddr_in6*)&ss;
        in6->sin6_family = AF_INET6;
        in6->sin6_port = htons((uint16_t)f.port);
        in6->sin6_addr = any ? in6addr_any : in6addr_loopback;
        addrs.push_back(ss);
    };
    if (addr.empty()) {
        if (af != "inet6") add4(wildcard ? INADDR_ANY : INADDR_LOOPBACK);
        if (af != "inet") add6(wildcard);
    } else {
        struct addrinfo hints = {}, *res = nullptr;
        hints.ai_family = af == "inet" ? AF_INET : af == "inet6" ? AF_INET6 : AF_UNSPEC;
        hints.ai_socktype = SOCK_STREAM;
        hints.ai_flags = AI_PASSIVE;
        std::string ps = port_s(f.port);
        int r = getaddrinfo(addr.c_str(), ps.c_str(), &hints, &res);
        if (r != 0 || !res) {
            cl.error("channel_setup_fwd_listener_tcpip: getaddrinfo(" + addr + "): " + gai_strerror(r));
            return false;
        }
        for (struct addrinfo* ai = res; ai; ai = ai->ai_next) {
            struct sockaddr_storage ss = {};
            memcpy(&ss, ai->ai_addr, std::min<size_t>(ai->ai_addrlen, sizeof ss));
            addrs.push_back(ss);
        }
        freeaddrinfo(res);
    }
    int bound = 0;
    for (auto& ss : addrs) {
        auto* sa = (struct sockaddr*)&ss;
        socklen_t len = sa->sa_family == AF_INET6 ? sizeof(struct sockaddr_in6) : sizeof(struct sockaddr_in);
        std::string ip = addr_text(sa, nullptr);
        int s = socket(sa->sa_family, SOCK_STREAM, 0);
        if (s < 0) continue;   // no IPv6 here
        int one = 1;
        setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
#ifdef IPV6_V6ONLY
        if (sa->sa_family == AF_INET6) setsockopt(s, IPPROTO_IPV6, IPV6_V6ONLY, &one, sizeof one);
#endif
        if (bind(s, sa, len) != 0 || listen(s, 128) != 0) {
            // ssh says this at LogLevel VERBOSE (-v).
            if (cl.st.verbose > 0) live_err(cl.c, "bind [" + ip + "]:" + port_s(f.port) + ": " + strerror(errno) + "\n");
            close(s);
            continue;
        }
        set_nonblock(s);
        cl.debug(1, "Local forwarding listening on " + ip + " port " + port_s(f.port) + ".");
        auto l = std::make_unique<Listener>();
        l->f = f;
        l->fd = s;
        l->bound = f.port;
        l->no = take_no();
        cl.debug(1, "channel " + port_s(l->no) + ": new port-listener [port listener] (inactive timeout: 0)");
        listeners.push_back(std::move(l));
        bound++;
    }
    if (!bound) cl.error("channel_setup_fwd_listener_tcpip: cannot listen to port: " + port_s(f.port));
    return bound > 0;
}

bool Forwarder::listen_remote(const Forward& f, bool exit_fail) {
    cl.debug(1, "Remote connections from " + listen_name(f, false) + ":" + port_s(f.port) +
                    " forwarded to local address " + target_name(f));
    // The server's names: "localhost" unless one is given, "" for all.
    std::string bh = !f.bind_given ? "localhost" : (f.bind.empty() || f.bind == "*") ? "" : f.bind;
    int bound = 0;
    LIBSSH2_LISTENER* li = cl.call_ptr(
        [&] { return libssh2_channel_forward_listen_ex(cl.s, bh.c_str(), f.port, &bound, 16); });
    std::string listen = (f.bind_given ? f.bind + ":" : "") + port_s(f.port);
    if (!li) {
        cl.debug(1, "remote forward failure for: listen " + listen + ", connect " + target_name(f));
        if (exit_fail) {
            cl.error("Error: remote port forwarding failed for listen port " + port_s(f.port));
            return false;
        }
        cl.say("Warning: remote port forwarding failed for listen port " + port_s(f.port));
        return true;
    }
    cl.debug(1, "remote forward success for: listen " + listen + ", connect " + target_name(f));
    if (f.port == 0) {
        cl.say("Allocated port " + port_s(bound) + " for remote forward to " + target_name(f));
        cl.debug(1, "Updating allowed port " + port_s(bound) + " for forwarding to host " +
                        (f.host.empty() ? "socks" : f.host) + " port " + port_s(f.hostport));
    }
    auto l = std::make_unique<Listener>();
    l->f = f;
    l->remote = li;
    l->bound = bound;
    listeners.push_back(std::move(l));
    return true;
}

bool Forwarder::start(const std::vector<Forward>& list, bool session_channel) {
    bool gateway = yes(cl.cfg.get("gatewayports", "no"));
    bool exit_fail = yes(cl.cfg.get("exitonforwardfailure", "no"));
    int nlocal = 0, local_ok = 0;
    for (auto& f : list) {
        if (f.kind == 'R') continue;
        nlocal++;
        cl.debug(1, "Local connections to " + listen_name(f, gateway) + ":" + port_s(f.port) +
                        " forwarded to remote address " + target_name(f));
        if (listen_local(f, gateway)) local_ok++;
    }
    if (nlocal && local_ok != nlocal && exit_fail) {
        cl.error("Could not request local forwarding.");
        return false;
    }
    if (nlocal && local_ok == 0) cl.error("Could not request local forwarding.");
    if (session_channel) session_no = take_no();
    for (auto& f : list)
        if (f.kind == 'R' && !listen_remote(f, exit_fail)) return false;
    return true;
}

bool Forwarder::accept_local(Listener& l) {
    struct sockaddr_storage ss = {};
    socklen_t len = sizeof ss;
    int nfd = accept(l.fd, (struct sockaddr*)&ss, &len);
    if (nfd < 0) return false;
    set_nonblock(nfd);
    int one = 1;
    setsockopt(nfd, IPPROTO_TCP, 1 /* TCP_NODELAY */, &one, sizeof one);
    auto r = std::make_unique<Relay>();
    r->f = l.f;
    r->fd = nfd;
    r->from_ip = addr_text((struct sockaddr*)&ss, &r->from_port);
    struct sockaddr_storage here = {};
    socklen_t hlen = sizeof here;
    if (getsockname(nfd, (struct sockaddr*)&here, &hlen) == 0) r->to_ip = addr_text((struct sockaddr*)&here, nullptr);
    r->listen_port = l.bound;
    r->no = take_no();
    if (l.f.host.empty()) {
        cl.debug(1, "Connection to port " + port_s(l.bound) + " forwarding to socks port 0 requested.");
        cl.debug(1, "channel " + port_s(r->no) + ": new dynamic-tcpip [dynamic-tcpip] (inactive timeout: 0)");
        r->socks = true;
        relays.push_back(std::move(r));
        return true;
    }
    cl.debug(1, "Connection to port " + port_s(l.bound) + " forwarding to " + l.f.host + " port " +
                    port_s(l.f.hostport) + " requested.");
    cl.debug(1, "channel " + port_s(r->no) + ": new direct-tcpip [direct-tcpip] (inactive timeout: 0)");
    r->ch = cl.forward(l.f.host, l.f.hostport, r->no, r->from_ip, r->from_port);
    if (!r->ch) {
        close(nfd);
        used.erase(r->no);
        return true;
    }
    libssh2_channel_handle_extended_data2(r->ch, LIBSSH2_CHANNEL_EXTENDED_DATA_IGNORE);
    relays.push_back(std::move(r));
    return true;
}

bool Forwarder::accept_remote(Listener& l) {
    LIBSSH2_CHANNEL* ch = libssh2_channel_forward_accept(l.remote);
    if (!ch) {
        int e = libssh2_session_last_errno(cl.s);
        if (e == LIBSSH2_ERROR_SOCKET_DISCONNECT || e == LIBSSH2_ERROR_SOCKET_RECV || e == LIBSSH2_ERROR_SOCKET_SEND)
            lost = true;
        return false;
    }
    libssh2_channel_handle_extended_data2(ch, LIBSSH2_CHANNEL_EXTENDED_DATA_IGNORE);
    auto r = std::make_unique<Relay>();
    r->f = l.f;
    r->ch = ch;
    r->no = take_no();
    cl.debug(1, "client_request_forwarded_tcpip: listen " + (l.f.bind_given ? l.f.bind : std::string("localhost")) +
                    " port " + port_s(l.bound));
    if (l.f.host.empty()) {
        cl.debug(1, "channel " + port_s(r->no) + ": new dynamic-tcpip [dynamic-tcpip] (inactive timeout: 0)");
        r->socks = r->remote_socks = true;
        relays.push_back(std::move(r));
        return true;
    }
    cl.debug(1, "connect_next: start for host " + l.f.host + " port " + port_s(l.f.hostport));
    cl.debug(1, "channel " + port_s(r->no) + ": new forwarded-tcpip [forwarded-tcpip] (inactive timeout: 0)");
    cl.debug(1, "confirm forwarded-tcpip");
    std::string addr;
    r->fd = connect_tcp(cl.c, l.f.host, l.f.hostport, addr);
    if (r->fd < 0) {
        cl.error("connect_to " + l.f.host + " port " + port_s(l.f.hostport) + ": failed.");
        r->dead = true;
        close_relay(*r);
        return true;
    }
    cl.debug(1, "channel " + port_s(r->no) + ": connected to " + l.f.host + " port " + port_s(l.f.hostport));
    relays.push_back(std::move(r));
    return true;
}

// Reads a SOCKS request: 1 when it is complete (host and port set), 0 for
// more, -1 for a request this server can't take (reply set).
static int socks_request(Forwarder::Relay& r, std::string& reply, std::string& host, int& port) {
    std::string& in = r.socks_in;
    if (in.empty()) return 0;
    int v = (unsigned char)in[0];
    if (!r.socks_version) r.socks_decoding = true;
    r.socks_version = v;
    if (v == 4) {
        if (in.size() < 9) return 0;
        size_t user_end = in.find('\0', 8);
        if (user_end == std::string::npos) return in.size() > 1024 ? -1 : 0;
        const unsigned char* b = (const unsigned char*)in.data();
        if (b[1] != 1) {
            reply = socks_reply(4, false);
            return -1;
        }
        port = b[2] << 8 | b[3];
        size_t used_n = user_end + 1;
        if (b[4] == 0 && b[5] == 0 && b[6] == 0 && b[7] != 0) {   // SOCKS4a: a name follows
            size_t name_end = in.find('\0', used_n);
            if (name_end == std::string::npos) return in.size() > 1024 ? -1 : 0;
            host = in.substr(used_n, name_end - used_n);
            used_n = name_end + 1;
        } else {
            char buf[INET_ADDRSTRLEN];
            inet_ntop(AF_INET, b + 4, buf, sizeof buf);
            host = buf;
        }
        in.erase(0, used_n);
        return 1;
    }
    if (v != 5) return -1;
    if (!r.socks_greeted) {
        if (in.size() < 2) return 0;
        size_t nm = (unsigned char)in[1];
        if (in.size() < 2 + nm) return 0;
        bool noauth = false;
        for (size_t i = 0; i < nm; i++) noauth = noauth || in[2 + i] == 0;
        in.erase(0, 2 + nm);
        if (!noauth) {
            reply = std::string("\x05\xff", 2);
            return -1;
        }
        reply = std::string("\x05\x00", 2);
        r.socks_greeted = true;
        if (in.empty()) return 0;
    }
    if (in.size() < 5) return 0;
    const unsigned char* b = (const unsigned char*)in.data();
    if (b[0] != 5) return -1;
    size_t need = 0;
    if (b[3] == 1) need = 4 + 4 + 2;
    else if (b[3] == 3) need = 4 + 1 + b[4] + 2;
    else if (b[3] == 4) need = 4 + 16 + 2;
    else {
        reply += socks_reply(5, false, 8);   // address type not supported
        return -1;
    }
    if (in.size() < need) return 0;
    if (b[1] != 1) {
        reply += socks_reply(5, false, 7);   // command not supported
        return -1;
    }
    char buf[INET6_ADDRSTRLEN] = "";
    if (b[3] == 1) host = inet_ntop(AF_INET, b + 4, buf, sizeof buf) ? buf : "";
    else if (b[3] == 4) host = inet_ntop(AF_INET6, b + 4, buf, sizeof buf) ? buf : "";
    else host = in.substr(5, b[4]);
    port = b[need - 2] << 8 | b[need - 1];
    in.erase(0, need);
    return 1;
}

bool Forwarder::ch_write_all(LIBSSH2_CHANNEL* ch, const std::string& data) {
    size_t off = 0;
    while (off < data.size()) {
        ssize_t w = cl.call([&] { return libssh2_channel_write(ch, data.data() + off, data.size() - off); });
        if (w < 0) return false;
        off += (size_t)w;
    }
    return true;
}

bool Forwarder::socks_step(Relay& r) {
    char buf[2048];
    bool got = false;
    if (r.remote_socks) {
        ssize_t n = libssh2_channel_read(r.ch, buf, sizeof buf);
        if (n > 0) {
            r.socks_in.append(buf, (size_t)n);
            got = true;
        } else if ((n == 0 || n == LIBSSH2_ERROR_EAGAIN) && libssh2_channel_eof(r.ch)) {
            r.dead = true;
            return true;
        } else if (n < 0 && n != LIBSSH2_ERROR_EAGAIN) {
            r.dead = true;
            return true;
        }
    } else {
        ssize_t n = ::recv(r.fd, buf, sizeof buf, 0);
        if (n > 0) {
            r.socks_in.append(buf, (size_t)n);
            got = true;
        } else if (n == 0 || (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
            r.dead = true;
            return true;
        }
    }
    if (!got) return false;
    std::string reply, host;
    int port = 0;
    bool greeted = r.socks_greeted;
    int st = socks_request(r, reply, host, port);
    if (r.socks_decoding && (r.socks_version == 4 || r.socks_version == 5)) {
        cl.debug(2, "channel " + port_s(r.no) + ": decode socks" + port_s(r.socks_version));
        r.socks_decoding = false;
    }
    if (!greeted && r.socks_greeted) cl.debug(2, "channel " + port_s(r.no) + ": socks5 auth done");
    auto send_back = [&](const std::string& s) {
        if (s.empty()) return true;
        return r.remote_socks ? ch_write_all(r.ch, s) : fd_write_all(cl.c, r.fd, s);
    };
    if (!send_back(reply) || st < 0) {
        if (st < 0 && r.socks_version != 4 && r.socks_version != 5)
            cl.debug(2, "channel " + port_s(r.no) + ": pre_dynamic: unknown SOCKS version " + port_s(r.socks_version));
        r.dead = true;
        return true;
    }
    if (st == 0) return true;
    cl.debug(2, "channel " + port_s(r.no) + ": dynamic request: socks" + port_s(r.socks_version) + " host " + host +
                    " port " + port_s(port) + " command 1");
    r.socks = false;
    if (!r.remote_socks) {
        r.ch = cl.forward(host, port, r.no, r.from_ip, r.from_port);
        if (!r.ch) {
            fd_write_all(cl.c, r.fd, socks_reply(r.socks_version, false, 5));
            r.dead = true;
            return true;
        }
        libssh2_channel_handle_extended_data2(r.ch, LIBSSH2_CHANNEL_EXTENDED_DATA_IGNORE);
        if (!fd_write_all(cl.c, r.fd, socks_reply(r.socks_version, true))) {
            r.dead = true;
            return true;
        }
        r.to_ch = r.socks_in;
    } else {
        std::string addr;
        r.fd = connect_tcp(cl.c, host, port, addr);
        if (r.fd < 0) {
            cl.error("connect_to " + host + " port " + port_s(port) + ": failed.");
            ch_write_all(r.ch, socks_reply(r.socks_version, false, 5));
            r.dead = true;
            return true;
        }
        if (!ch_write_all(r.ch, socks_reply(r.socks_version, true))) {
            r.dead = true;
            return true;
        }
        r.to_fd = r.socks_in;
    }
    r.socks_in.clear();
    return true;
}

// The forwarded agent: requests come in on the channel, each answered by
// the agent ssh -A named.
bool Forwarder::agent_step(Relay& r) {
    char buf[8192];
    bool moved = false;
    for (;;) {
        ssize_t n = libssh2_channel_read(r.ch, buf, sizeof buf);
        if (n > 0) {
            r.socks_in.append(buf, (size_t)n);
            moved = true;
            continue;
        }
        if (n == LIBSSH2_ERROR_EAGAIN && !libssh2_channel_eof(r.ch)) break;
        if (n < 0 && n != LIBSSH2_ERROR_EAGAIN) r.dead = true;
        else if (libssh2_channel_eof(r.ch)) r.dead = true;
        break;
    }
    while (r.socks_in.size() >= 4) {
        const unsigned char* b = (const unsigned char*)r.socks_in.data();
        uint32_t len = (uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | b[3];
        if (len > 256 * 1024) {
            r.dead = true;
            break;
        }
        if (r.socks_in.size() < 4 + (size_t)len) break;
        std::string msg = r.socks_in.substr(4, len);
        r.socks_in.erase(0, 4 + (size_t)len);
        std::string err, ans = "\x05";
        if (auto a = agent_at(cl.c, cl.forward_agent, err)) ans = agent_request(*a, msg);
        std::string out;
        for (int sh = 24; sh >= 0; sh -= 8) out += (char)((ans.size() >> sh) & 0xff);
        out += ans;
        if (!ch_write_all(r.ch, out)) {
            r.dead = true;
            break;
        }
        moved = true;
    }
    return moved;
}

bool Forwarder::move(Relay& r) {
    if (r.agent) return agent_step(r);
    if (r.socks) return socks_step(r);
    bool moved = false;
    char buf[16384];
    const size_t kHigh = 256 * 1024;
    // Here → the channel.
    if (!r.fd_eof && r.to_ch.size() < kHigh) {
        ssize_t n = ::recv(r.fd, buf, sizeof buf, 0);
        if (n > 0) {
            r.to_ch.append(buf, (size_t)n);
            moved = true;
        } else if (n == 0) {
            r.fd_eof = true;
            moved = true;
        } else if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
            r.dead = true;
            return true;
        }
    }
    while (!r.to_ch.empty()) {
        ssize_t w = libssh2_channel_write(r.ch, r.to_ch.data(), std::min<size_t>(r.to_ch.size(), 32768));
        if (w > 0) {
            r.to_ch.erase(0, (size_t)w);
            moved = true;
            continue;
        }
        if (w == LIBSSH2_ERROR_EAGAIN) break;
        r.dead = true;
        return true;
    }
    if (r.fd_eof && r.to_ch.empty() && !r.eof_sent) {
        int e = libssh2_channel_send_eof(r.ch);
        if (e != LIBSSH2_ERROR_EAGAIN) {
            r.eof_sent = true;
            moved = true;
        }
    }
    // The channel → here.
    if (!r.ch_eof && r.to_fd.size() < kHigh) {
        ssize_t n = libssh2_channel_read(r.ch, buf, sizeof buf);
        if (n > 0) {
            r.to_fd.append(buf, (size_t)n);
            moved = true;
        } else if (n == 0 || n == LIBSSH2_ERROR_EAGAIN) {
            if (libssh2_channel_eof(r.ch)) {
                r.ch_eof = true;
                moved = true;
            }
        } else {
            r.dead = true;
            return true;
        }
    }
    while (!r.to_fd.empty()) {
        ssize_t w = ::send(r.fd, r.to_fd.data(), r.to_fd.size(), MSG_NOSIGNAL);
        if (w > 0) {
            r.to_fd.erase(0, (size_t)w);
            moved = true;
            continue;
        }
        if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) break;
        r.dead = true;
        return true;
    }
    if (r.ch_eof && r.to_fd.empty() && !r.shut) {
        shutdown(r.fd, SHUT_WR);
        r.shut = true;
        moved = true;
    }
    if (r.fd_eof && r.eof_sent && r.ch_eof && r.to_fd.empty()) r.dead = true;
    return moved;
}

void Forwarder::close_relay(Relay& r) {
    std::string what = r.agent           ? "authentication agent connection"
                       : r.f.host.empty() ? "dynamic-tcpip"
                       : r.f.kind == 'R'  ? "forwarded-tcpip"
                                          : "direct-tcpip";
    if (r.f.kind == 'L')
        what += ": listening port " + port_s(r.listen_port) + " for " + r.f.host + " port " + port_s(r.f.hostport) +
                ", connect from " + r.from_ip + " port " + port_s(r.from_port) + " to " + r.to_ip + " port " +
                port_s(r.listen_port);
    cl.debug(1, "channel " + port_s(r.no) + ": free: " + what + ", nchannels " + port_s((int)used.size()));
    if (r.ch) {
        if (libssh2_channel_free(r.ch) == LIBSSH2_ERROR_EAGAIN) closing.push_back(r.ch);
        r.ch = nullptr;
    }
    if (r.fd >= 0) close(r.fd);
    r.fd = -1;
    used.erase(r.no);
}

bool Forwarder::pump() {
    bool moved = false;
    for (size_t i = 0; i < closing.size();) {
        if (libssh2_channel_free(closing[i]) != LIBSSH2_ERROR_EAGAIN) closing.erase(closing.begin() + (long)i);
        else i++;
    }
    int rc = libssh2_session_pump(cl.s);
    if (rc < 0) {
        lost = true;
        return false;
    }
    for (auto* ch : cl.agent_channels) {
        cl.debug(1, "client_input_channel_open: ctype auth-agent@openssh.com");
        if (cl.forward_agent.empty()) {   // not asked for: refused
            cl.error("Warning: ssh server tried agent forwarding.");
            cl.error("Warning: this is probably a break-in attempt by a malicious server.");
            if (libssh2_channel_free(ch) == LIBSSH2_ERROR_EAGAIN) closing.push_back(ch);
            continue;
        }
        auto r = std::make_unique<Relay>();
        r->ch = ch;
        r->agent = true;
        r->f.kind = 'A';
        r->no = take_no();
        cl.debug(1, "channel " + port_s(r->no) +
                        ": new authentication agent connection [authentication agent connection] (inactive timeout: 0)");
        relays.push_back(std::move(r));
        moved = true;
    }
    cl.agent_channels.clear();
    for (auto& l : listeners) {
        for (int k = 0; k < 16; k++) {
            bool got = l->fd >= 0 ? accept_local(*l) : accept_remote(*l);
            if (!got) break;
            moved = true;
        }
    }
    for (size_t i = 0; i < relays.size();) {
        Relay& r = *relays[i];
        if (move(r)) moved = true;
        if (r.dead) {
            close_relay(r);
            relays.erase(relays.begin() + (long)i);
            moved = true;
        } else {
            i++;
        }
    }
    return moved;
}

bool Forwarder::busy() const { return !relays.empty(); }

void Forwarder::wait(int max_ms) {
    if (!cl.c.alive()) throw Stop{};
    // What libssh2 has read already shows on no socket.
    for (auto& r : relays)
        if (r->ch && !r->ch_eof && (libssh2_poll_channel_read(r->ch, 0) || libssh2_channel_eof(r->ch))) return;
    if (cl.tunnel && (libssh2_poll_channel_read(cl.tunnel, 0) || libssh2_channel_eof(cl.tunnel))) return;
    std::vector<struct pollfd> p;
    short ev = POLLIN;
    int dir = libssh2_session_block_directions(cl.s);
    if (dir & LIBSSH2_SESSION_BLOCK_OUTBOUND) ev |= POLLOUT;
    p.push_back({cl.fd, ev, 0});
    for (auto& l : listeners)
        if (l->fd >= 0) p.push_back({l->fd, POLLIN, 0});
    for (auto& r : relays) {
        if (r->fd < 0) continue;
        short e = 0;
        if (!r->fd_eof && r->to_ch.size() < 256 * 1024 && !(r->socks && r->remote_socks)) e |= POLLIN;
        if (!r->to_fd.empty()) e |= POLLOUT;
        if (e) p.push_back({r->fd, e, 0});
    }
    int slice = std::min(max_ms, cl.tunnel ? 20 : 100);
    poll(p.data(), (nfds_t)p.size(), std::max(0, slice));
}

}  // namespace oc::nxsh::ssh
