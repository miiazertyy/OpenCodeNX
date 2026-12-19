// accept_health.hpp: noticing a listening socket that stopped working, and
// when to make it again.
//
// When the console's network goes down or comes back (sleep, Wi-Fi
// reconnecting, airplane mode, at boot before it connects), the listening
// sockets made before can be aborted: poll() says each one has a connection
// waiting, and every accept() on it fails at once ("Software caused
// connection abort", ECONNABORTED) until the socket is made again. A server
// that only retries spins on it and answers nobody (the sysmodule's web.log
// had ten such lines a second). The servers count accept()'s failures here
// and, after kFailsToReopen in a row, close the socket and open it again:
// at once the first time, then after 1, 2, 5, 10 and 30 s while it keeps
// failing. A connection accepted starts the count again.
//
// Header-only: the app, the chat agent (src/server/server.cpp) and the
// sysmodule (sysmodule/source/ctl_server.cpp) share it.
#pragma once

#include <cerrno>
#include <cstdint>

namespace oc {

struct AcceptHealth {
    static constexpr int kFailsToReopen = 5;   // accept() failing this many times in a row
    enum Act {
        kRetry,    // a connection that went away, or interrupted: try the next
        kWait,     // out of sockets: the connection waits in the backlog meanwhile
        kReopen,   // every accept() fails: close the socket and open it again
    };
    int fails = 0;          // in a row
    int reopens = 0;        // made again since the last connection accepted
    uint64_t failed = 0;    // since the last connection accepted
    int last_errno = 0;

    // accept() failed with errno e.
    Act fail(int e) {
        if (e == EINTR || e == EAGAIN || e == EWOULDBLOCK) return kRetry;
        fails++;
        failed++;
        last_errno = e;
        if (e == EMFILE || e == ENFILE || e == ENOBUFS || e == ENOMEM) return kWait;
        return fails >= kFailsToReopen ? kReopen : kRetry;
    }
    // A connection came in: how many had failed since the last one (0: none).
    uint64_t accepted() {
        uint64_t n = failed;
        fails = 0;
        reopens = 0;
        failed = 0;
        return n;
    }
    // Before it is made again (and again after each try that fails): how
    // long to wait. 0, then 1, 2, 5, 10 and 30 s.
    int reopen_delay_ms() {
        static const int kDelays[] = {0, 1000, 2000, 5000, 10000, 30000};
        int i = reopens < 5 ? reopens : 5;
        reopens++;
        fails = 0;
        return kDelays[i];
    }
};

}  // namespace oc
