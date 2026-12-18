// ctl_frame_tap.cpp: a viewer of Switch Frame Tap's stream (frame_tap.hpp).
#include "frame_tap.hpp"

#include <arpa/inet.h>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

namespace ocnxd {

namespace {

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

constexpr uint32_t kMagic = 0x52544653;          // "SFTR"
constexpr uint32_t kMaxPacket = 32u << 20;       // a picture, at most
constexpr int kWaitMs = 2000;                    // the rest of a packet, at most
constexpr size_t kPiece = 16 * 1024;

uint32_t le32(const unsigned char* p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

std::string text_of(const std::string& s, size_t at, size_t n) {
    std::string t = s.substr(at, n);
    t = t.substr(0, strnlen(t.c_str(), t.size()));
    for (char& c : t)
        if ((unsigned char)c < 32) c = ' ';
    return t;
}

}  // namespace

bool tap_header(const unsigned char* p, TapPacket& out) {
    if (le32(p) != kMagic) return false;
    out.version = (uint16_t)(p[4] | p[5] << 8);
    out.flags = (uint16_t)(p[6] | p[7] << 8);
    out.width = le32(p + 8);
    out.height = le32(p + 12);
    out.age_us = le32(p + 16);
    out.length = le32(p + 20);
    out.crop = le32(p + 24);
    out.number = le32(p + 28);
    return out.length <= kMaxPacket;
}

std::string tap_status(const std::string& payload) {
    // u32 version, u32 reason (0: none), char head[64], char detail[120].
    if (payload.size() < 8 + 64 + 120 || le32((const unsigned char*)payload.data() + 4) == 0) return "";
    std::string head = text_of(payload, 8, 64), detail = text_of(payload, 72, 120);
    if (head.empty()) return detail;
    return detail.empty() ? head : head + ": " + detail;
}

bool FrameTap::open(const std::string& addr, std::string& err) {
    close();
    size_t colon = addr.rfind(':');
    sockaddr_in a{};
    a.sin_family = AF_INET;
    int port = colon == std::string::npos ? 0 : atoi(addr.c_str() + colon + 1);
    if (port <= 0 || port > 65535 || inet_pton(AF_INET, addr.substr(0, colon).c_str(), &a.sin_addr) != 1) {
        err = "not an address: " + addr;
        return false;
    }
    a.sin_port = htons((uint16_t)port);
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) {
        err = std::string("no socket: ") + strerror(errno);
        return false;
    }
    int fl = fcntl(s, F_GETFL, 0);
    fcntl(s, F_SETFL, fl | O_NONBLOCK);
    int r = connect(s, (sockaddr*)&a, sizeof a);
    if (r < 0 && errno == EINPROGRESS) {
        pollfd p{s, POLLOUT, 0};
        int e = 0;
        socklen_t el = sizeof e;
        r = poll(&p, 1, 1000) == 1 && getsockopt(s, SOL_SOCKET, SO_ERROR, &e, &el) == 0 && e == 0 ? 0 : -1;
        if (r < 0) errno = e ? e : ETIMEDOUT;
    }
    if (r < 0) {
        err = std::string("can't connect to ") + addr + ": " + strerror(errno);
        ::close(s);
        return false;
    }
    fcntl(s, F_SETFL, fl);
    int one = 1;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    fd_ = s;
    left_ = 0;
    buf_.resize(kPiece);
    return true;
}

void FrameTap::close() {
    if (fd_ >= 0) ::close(fd_);
    fd_ = -1;
    left_ = 0;
    buf_ = std::string();
}

bool FrameTap::ask_key() {
    return fd_ >= 0 && send(fd_, "SFTK", 4, MSG_NOSIGNAL) == 4;
}

bool FrameTap::recv_all(char* p, size_t n, std::string& err) {
    while (n > 0) {
        pollfd pf{fd_, POLLIN, 0};
        int r = poll(&pf, 1, kWaitMs);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) {
            err = r == 0 ? "the stream stopped in the middle of a packet" : strerror(errno);
            return false;
        }
        ssize_t k = recv(fd_, p, n, 0);
        if (k < 0 && errno == EINTR) continue;
        if (k <= 0) {
            err = k == 0 ? "Switch Frame Tap closed the stream" : strerror(errno);
            return false;
        }
        p += k;
        n -= (size_t)k;
    }
    return true;
}

bool FrameTap::next(TapPacket& out, std::string& err) {
    if (fd_ < 0) {
        err = "not connected";
        return false;
    }
    if (left_ > 0 && !payload(nullptr, err)) return false;
    unsigned char h[32];
    if (!recv_all((char*)h, sizeof h, err)) return false;
    if (!tap_header(h, out)) {
        err = "that isn't Switch Frame Tap's stream";
        return false;
    }
    left_ = out.length;
    return true;
}

bool FrameTap::payload(const std::function<bool(const char*, size_t)>& each, std::string& err) {
    while (left_ > 0) {
        size_t n = left_ < buf_.size() ? left_ : buf_.size();
        if (!recv_all(&buf_[0], n, err)) return false;
        left_ -= (uint32_t)n;
        if (each && !each(buf_.data(), n)) {
            err = "the browser left";
            return false;
        }
    }
    return true;
}

}  // namespace ocnxd
