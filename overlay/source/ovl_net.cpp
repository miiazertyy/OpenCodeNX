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

int connect_to(const std::string& host, int port, int timeout_ms, std::string& err) {
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
    if (inet_pton(AF_INET, host.c_str(), &a.sin_addr) != 1) {
        struct addrinfo hints, *res = nullptr;
        memset(&hints, 0, sizeof hints);
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_STREAM;
        if (getaddrinfo(host.c_str(), nullptr, &hints, &res) != 0 || !res) {
            err = "can't find " + host;
            return -1;
        }
        a.sin_addr = ((struct sockaddr_in*)res->ai_addr)->sin_addr;
        freeaddrinfo(res);
    }
    // A socket still closing holds its buffers for a moment: wait for one.
    int fd = -1;
    for (int i = 0; i < 10 && (fd = socket(AF_INET, SOCK_STREAM, 0)) < 0; i++) usleep(100 * 1000);
    if (fd < 0) { err = "no socket free (the overlay's network buffers are in use)"; return -1; }
    int fl = fcntl(fd, F_GETFL, 0);
    fcntl(fd, F_SETFL, fl | O_NONBLOCK);
    int r = connect(fd, (struct sockaddr*)&a, sizeof a);
    if (r < 0) {
        struct pollfd p = {fd, POLLOUT, 0};
        int soerr = 0;
        socklen_t sl = sizeof soerr;
        if (poll(&p, 1, timeout_ms) <= 0 || getsockopt(fd, SOL_SOCKET, SO_ERROR, &soerr, &sl) < 0 || soerr) {
            close(fd);
            err = "nothing answers at " + host + ":" + std::to_string(port);
            return -1;
        }
    }
    fcntl(fd, F_SETFL, fl);
    return fd;
}

}  // namespace

Reply http(const std::string& method, const std::string& url, const std::string& body,
           const std::string& bearer, int timeout_ms) {
    Reply r;
    std::string host, path;
    int port = 0;
    if (!parse_url(url, host, port, path)) { r.error = "bad address " + url; return r; }
    int fd = connect_to(host, port, timeout_ms, r.error);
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
        if (n <= 0) { close(fd); r.error = "the connection broke"; return r; }
        off += (size_t)n;
    }
    std::string in;
    char buf[4096];
    const size_t kMax = 1 << 20;   // the overlay has a few MB in all
    for (;;) {
        uint64_t now = mono_ms();
        if (now >= deadline) { r.error = "no answer in time"; break; }
        struct pollfd p = {fd, POLLIN, 0};
        if (poll(&p, 1, (int)(deadline - now)) <= 0) { r.error = "no answer in time"; break; }
        ssize_t n = recv(fd, buf, sizeof buf, 0);
        if (n <= 0) break;
        in.append(buf, (size_t)n);
        if (in.size() > kMax) { r.error = "the answer is too big"; break; }
    }
    close(fd);
    size_t he = in.find("\r\n\r\n");
    if (he == std::string::npos || in.compare(0, 5, "HTTP/") != 0) {
        if (r.error.empty()) r.error = "not an HTTP answer";
        return r;
    }
    r.error.clear();
    size_t sp = in.find(' ');
    r.status = atoi(in.c_str() + sp + 1);
    std::string head = in.substr(0, he);
    for (auto& ch : head) ch = (char)tolower((unsigned char)ch);
    r.body = in.substr(he + 4);
    if (head.find("transfer-encoding: chunked") != std::string::npos) {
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
    if (!r.body.empty() && (r.body[0] == '{' || r.body[0] == '[')) Json::parse(r.body, r.json);
    if (!r.ok()) {
        std::string e = r.json["error"].is_string() ? r.json["error"].str()
                       : r.json["error"]["message"].is_string() ? r.json["error"]["message"].str() : "";
        r.error = e.empty() ? "HTTP " + std::to_string(r.status) : e;
    }
    return r;
}

}  // namespace ovl
