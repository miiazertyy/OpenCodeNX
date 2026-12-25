// ovl_net.cpp: a small HTTP/1.1 client over plain sockets, for ocnxd on the
// console and the agent's server on the local network.
#include "ovl.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>

namespace ovl {

namespace {

uint64_t mono_ms() {
    return (uint64_t)std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch()).count();
}

bool parse_url(const std::string& url, std::string& host, int& port, std::string& path) {
    if (url.compare(0, 7, "http://") != 0) return false;
    size_t hs = 7, slash = url.find('/', hs);
    std::string hp = url.substr(hs, slash == std::string::npos ? std::string::npos : slash - hs);
    path = slash == std::string::npos ? "/" : url.substr(slash);
    size_t colon = hp.rfind(':');
    port = 80;
    if (colon != std::string::npos) {
        port = atoi(hp.c_str() + colon + 1);
        hp = hp.substr(0, colon);
    }
    host = hp;
    return !host.empty() && port > 0 && port < 65536;
}

std::string errno_text(int e) { return std::to_string(e) + " " + strerror(e); }

// connect_to's detail, for the overlay's log: how it failed.
int connect_to(const std::string& host, int port, int timeout_ms, std::string& err, std::string& detail) {
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
    if (inet_pton(AF_INET, host.c_str(), &a.sin_addr) != 1) {
        struct addrinfo hints, *res = nullptr;
        memset(&hints, 0, sizeof hints);
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_STREAM;
        int gr = getaddrinfo(host.c_str(), nullptr, &hints, &res);
        if (gr != 0 || !res) {
            err = "can't find " + host;
            detail = "getaddrinfo " + std::to_string(gr);
            return -1;
        }
        a.sin_addr = ((struct sockaddr_in*)res->ai_addr)->sin_addr;
        freeaddrinfo(res);
    }
    // A socket still closing holds its buffers for a moment: wait for one.
    int fd = -1;
    int tries = 0;
    for (; tries < 10 && (fd = socket(AF_INET, SOCK_STREAM, 0)) < 0; tries++) usleep(100 * 1000);
    if (fd < 0) {
        err = "no socket free (the overlay's network buffers are in use)";
        detail = "socket(): " + errno_text(errno) + ", 10 tries";
        return -1;
    }
    if (tries) detail = "waited " + std::to_string(tries * 100) + " ms for a socket";
    int fl = fcntl(fd, F_GETFL, 0);
    fcntl(fd, F_SETFL, fl | O_NONBLOCK);
    int r = connect(fd, (struct sockaddr*)&a, sizeof a);
    if (r < 0) {
        int ce = errno;
        struct pollfd p = {fd, POLLOUT, 0};
        int soerr = 0;
        socklen_t sl = sizeof soerr;
        int pr = ce == EINPROGRESS || ce == EAGAIN ? poll(&p, 1, timeout_ms) : -1;
        if (pr <= 0 || getsockopt(fd, SOL_SOCKET, SO_ERROR, &soerr, &sl) < 0 || soerr) {
            close(fd);
            err = "nothing answers at " + host + ":" + std::to_string(port);
            detail = pr == 0                                ? "connecting: no answer in " + std::to_string(timeout_ms) + " ms"
                     : pr < 0                               ? "connecting: " + errno_text(ce)
                     : soerr == ECONNREFUSED               ? "connecting: refused (nothing listens on that port)"
                     : soerr                                ? "connecting: " + errno_text(soerr)
                                                            : "connecting failed";
            return -1;
        }
    }
    fcntl(fd, F_SETFL, fl);
    return fd;
}

// Closes a connection that is still open at our end. Closed the usual way,
// a request that got no answer (the server took it and never wrote back)
// keeps its socket and buffers until the server closes too, which may be
// never: a few of those used up the overlay's buffers ("no socket free").
// A reset frees them at once, at both ends.
void drop(int fd) {
    struct linger l = {1, 0};
    setsockopt(fd, SOL_SOCKET, SO_LINGER, &l, sizeof l);
    close(fd);
}

}  // namespace

namespace {
Reply http_once(const std::string& method, const std::string& url, const std::string& body,
                const std::string& bearer, int timeout_ms) {
    Reply r;
    uint64_t t0 = mono_ms();
    struct Took { Reply& r; uint64_t t0; ~Took() { r.ms = (int)(mono_ms() - t0); } } took{r, t0};
    std::string host, path;
    int port = 0;
    if (!parse_url(url, host, port, path)) { r.error = "bad address " + url; return r; }
    int fd = connect_to(host, port, timeout_ms, r.error, r.detail);
    if (fd < 0) return r;
    std::string req = method + " " + path + " HTTP/1.1\r\nHost: " + host + ":" + std::to_string(port) +
                      "\r\nConnection: close\r\nUser-Agent: OpenCodeNX-overlay\r\n";
    if (!bearer.empty()) req += "Authorization: Bearer " + bearer + "\r\n";
    if (method != "GET" || !body.empty())
        req += "Content-Type: application/json\r\nContent-Length: " + std::to_string(body.size()) + "\r\n";
    req += "\r\n" + body;
    uint64_t deadline = mono_ms() + (uint64_t)timeout_ms;
    for (size_t off = 0; off < req.size();) {
        ssize_t n = send(fd, req.data() + off, req.size() - off, 0);
        if (n <= 0) {
            int e = errno;
            drop(fd);
            r.error = "the connection broke";
            r.detail = "sending the request: " + (n < 0 ? errno_text(e) : std::string("closed"));
            return r;
        }
        off += (size_t)n;
    }
    // The answer, read until the server closes the connection or, with a
    // Content-Length or chunks, until all of it is in.
    std::string in, head;
    size_t he = std::string::npos, want = std::string::npos;
    bool chunked = false, closed = false;
    char buf[4096];
    const size_t kMax = 1 << 20;   // the overlay has a few MB in all
    auto stage = [&] {
        return in.empty() ? std::string("connected and sent the request; nothing came")
                          : "got " + std::to_string(in.size()) + " bytes" + (he == std::string::npos ? " (not all of the headers)" : "") + ", then nothing";
    };
    for (;;) {
        if (he != std::string::npos) {
            if (want != std::string::npos && in.size() >= want) break;
            size_t bs = in.size() - (he + 4);   // the last chunk: "0", then an empty line
            if (chunked && ((bs == 5 && in.compare(he + 4, 5, "0\r\n\r\n") == 0) ||
                            (bs >= 7 && in.compare(in.size() - 7, 7, "\r\n0\r\n\r\n") == 0)))
                break;
        }
        uint64_t now = mono_ms();
        struct pollfd p = {fd, POLLIN, 0};
        if (now >= deadline || poll(&p, 1, (int)(deadline - now)) <= 0) {
            r.error = "no answer in time";
            r.detail = stage();
            break;
        }
        ssize_t n = recv(fd, buf, sizeof buf, 0);
        if (n < 0) {
            r.error = "the connection broke";
            r.detail = "reading the answer: " + errno_text(errno) + ", after " + std::to_string(in.size()) + " bytes";
            break;
        }
        if (n == 0) { closed = true; break; }
        in.append(buf, (size_t)n);
        if (in.size() > kMax) { r.error = "the answer is too big"; break; }
        if (he == std::string::npos && (he = in.find("\r\n\r\n")) != std::string::npos) {
            head = in.substr(0, he);
            for (auto& ch : head) ch = (char)tolower((unsigned char)ch);
            size_t cl = head.find("\r\ncontent-length:");
            if (cl != std::string::npos) want = he + 4 + strtoul(head.c_str() + cl + 17, nullptr, 10);
            chunked = head.find("transfer-encoding: chunked") != std::string::npos;
        }
    }
    // The server closed first (it was asked to): nothing is left to wait
    // for. Otherwise (no answer in time, or all of it in by its length
    // before the server closed) it's reset.
    if (closed) close(fd);
    else drop(fd);
    if (he == std::string::npos || in.compare(0, 5, "HTTP/") != 0) {
        if (r.error.empty()) {
            r.error = in.empty() ? "the connection closed without an answer" : "not an HTTP answer";
            r.detail = in.empty() ? "connected and sent the request; it closed" : "got " + std::to_string(in.size()) + " bytes, then it closed";
        }
        return r;
    }
    size_t sp = in.find(' ');
    r.status = atoi(in.c_str() + sp + 1);
    if (want != std::string::npos && in.size() < want) {
        r.error = "the answer was cut short";
        r.detail = std::to_string(in.size() - he - 4) + " of " + std::to_string(want - he - 4) + " bytes" +
                   (closed ? ", then it closed" : r.detail.empty() ? "" : "; " + r.detail);
        r.status = 0;
        return r;
    }
    r.error.clear();
    r.body = in.substr(he + 4);
    r.bytes = r.body.size();
    if (chunked) {
        std::string out;
        size_t i = 0;
        while (i < r.body.size()) {
            size_t le = r.body.find("\r\n", i);
            if (le == std::string::npos) break;
            size_t n = strtoul(r.body.c_str() + i, nullptr, 16);
            if (n == 0) break;
            out.append(r.body, le + 2, n);
            i = le + 2 + n + 2;
        }
        r.body.swap(out);
    }
    r.hash = 1469598103934665603ull;
    for (unsigned char c : r.body) r.hash = (r.hash ^ c) * 1099511628211ull;
    if (!r.body.empty() && (r.body[0] == '{' || r.body[0] == '[')) Json::parse(r.body, r.json);
    if (!r.ok()) {
        std::string e = r.json["error"].is_string() ? r.json["error"].str()
                       : r.json["error"]["message"].is_string() ? r.json["error"]["message"].str() : "";
        r.error = e.empty() ? "HTTP " + std::to_string(r.status) : e;
    }
    return r;
}
}  // namespace

// A read the server dropped (busy, its buffers in use, or a socket closing
// at either end) is asked once more before it counts as failed: a poll lost
// now and then is no reason to show an error. Only reads: a message sent
// twice would be answered twice (the overlay sends those again itself).
Reply http(const std::string& method, const std::string& url, const std::string& body,
           const std::string& bearer, int timeout_ms) {
    Reply r = http_once(method, url, body, bearer, timeout_ms);
    if (method != "GET" || r.ok()) return r;
    bool dropped = r.status == 503 || r.error == "the connection broke" || r.error == "the connection closed without an answer" ||
                   r.error.compare(0, 12, "no socket fr") == 0;
    if (!dropped) return r;
    usleep(150 * 1000);
    Reply again = http_once(method, url, body, bearer, timeout_ms);
    again.ms += r.ms + 150;
    return again;
}

}  // namespace ovl
