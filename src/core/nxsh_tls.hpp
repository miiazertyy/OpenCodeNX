// TLS on a socket, for builtins: the server side (serve --tls-cert) and the
// client side (python3's ssl). The same Mbed TLS as node's tls
// (nxsh_tls.cpp), without JS in between.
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

// The client side, on a nonblocking socket: TLS 1.2 and 1.3, checking the
// server's chain against the default roots (node's) or the ones given, and
// its name. handshake() is called until it is done; read() and write() then
// go as ServerConn's do.
class ClientConn {
public:
    struct Options {
        std::string server_name;     // SNI, and the name checked
        bool verify = true;          // the chain
        bool check_hostname = true;
        bool default_roots = true;   // trust the default roots, and ca_pem's
        std::string ca_pem;          // more trusted certificates (PEM)
        std::vector<std::string> alpn;
        int min_version = 0, max_version = 0;   // 0x0303 TLS 1.2, 0x0304 TLS 1.3; 0: either
    };
    // `err` says why, when the connection can't be set up.
    ClientConn(int fd, const Options& o, std::string& err);
    ~ClientConn();
    ClientConn(const ClientConn&) = delete;
    ClientConn& operator=(const ClientConn&) = delete;
    // 0 once done; -1 with errno EAGAIN to wait for the socket (wants_write()
    // says which way), or another (error() and reason() say what went wrong).
    int handshake();
    ssize_t read(void* buf, size_t n);
    ssize_t write(const void* buf, size_t n);
    bool wants_write() const;
    bool pending() const;
    void close_notify();
    // Why the handshake failed, as OpenSSL's words go ("certificate verify
    // failed: unable to get local issuer certificate"), and its reason code
    // ("CERTIFICATE_VERIFY_FAILED") and X509 verify code (20) when it has them.
    std::string error() const;
    std::string reason() const;
    int verify_code() const;
    std::string version() const;   // "TLSv1.3"
    std::string cipher() const;    // IANA's name: "TLS_AES_128_GCM_SHA256"
    int cipher_bits() const;
    std::string alpn() const;
    std::string peer_der() const;  // the server's certificate
    // The server's certificate as Python's getpeercert() has it, as JSON:
    // subject, issuer, version, serialNumber, notBefore, notAfter,
    // subjectAltName.
    std::string peer_json() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace oc::nxsh::tls
