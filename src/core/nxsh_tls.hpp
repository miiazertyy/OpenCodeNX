// Server-side TLS on a socket, for builtins (serve --tls-cert). The same
// Mbed TLS as node's tls (nxsh_tls.cpp), without JS in between.
#pragma once

#include <sys/types.h>

#include <memory>
#include <string>
#include <vector>

namespace oc::nxsh::tls {

// The process's random generator (Mbed TLS's CTR-DRBG on the console's
// entropy), seeded on first use: ready() false if it can't be. random() has
// Mbed TLS's f_rng signature.
bool ready();
int random(void* unused, unsigned char* out, size_t len);

// A certificate chain and its key, as Python's
// ssl.create_default_context(Purpose.CLIENT_AUTH) with load_cert_chain():
// TLS 1.2 and 1.3, no client certificates asked for.
class ServerContext {
public:
    // `chain` and `key` are the files' contents (PEM or DER); `password`
    // decrypts the key, if given. nullptr, with `err` saying why, if they
    // can't be used.
    static std::shared_ptr<ServerContext> load(const std::string& chain, const std::string& key,
                                               const std::string* password, const std::vector<std::string>& alpn,
                                               std::string& err);
    ~ServerContext();
    struct Impl;
    std::unique_ptr<Impl> impl;
};

// One connection on a nonblocking socket. read() and write() go through the
// handshake first.
class ServerConn {
public:
    ServerConn(std::shared_ptr<ServerContext> ctx, int fd);
    ~ServerConn();
    ServerConn(const ServerConn&) = delete;
    ServerConn& operator=(const ServerConn&) = delete;
    // As recv() and send(): the bytes read or written; 0 from read() once the
    // peer is done (its close_notify, or the socket's end); -1 with errno
    // EAGAIN to wait for the socket (wants_write() says which way), or
    // another errno (EPROTO: the handshake or a record failed).
    ssize_t read(void* buf, size_t n);
    ssize_t write(const void* buf, size_t n);
    bool handshake_done() const;
    bool wants_write() const;   // the last call waits for the socket to take more
    bool pending() const;       // read but not taken yet
    void close_notify();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace oc::nxsh::tls
