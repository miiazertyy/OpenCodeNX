// Mbed TLS connections for node's tls, both sides.
//
// Node's TLSWrap (src/crypto/crypto_tls.cc) runs OpenSSL on two memory BIOs
// between a stream and JS. romfs/js/node/internal_tls_binding.js does what
// TLSWrap does in JS, on the connections of this file: Mbed TLS with its
// records going through two byte queues. The script feeds in what the
// socket read, takes out what is to be written, and reads and writes the
// clear text in between.
//
// nx.tlsContext()       a context, Node's SecureContext: certificates with
//                       their keys, the trusted CAs and CRLs, the server's
//                       ticket keys and session cache.
// nx.tlsRoots(pem)      a set of trusted roots that contexts can share (the
//                       default ones: tls.rootCertificates and
//                       NODE_EXTRA_CA_CERTS, or setDefaultCACertificates').
// nx.tlsConn(context, isServer)
//                       a connection, set up (setup()) once the script has
//                       said how: what to verify, the server name, ALPN,
//                       ciphers, a session to resume.
// nx.tlsCiphers()       the cipher suites this build has, as IANA numbers.
// nx.tlsStrerror(code)  Mbed TLS's words for an error code.
//
// The end of the file is a server on a socket for builtins (nxsh_tls.hpp):
// `serve --tls-cert`.

#include <ctime>

#include "mbedtls/ctr_drbg.h"
#include "mbedtls/entropy.h"
#include "mbedtls/error.h"
#include "mbedtls/net_sockets.h"
#include "mbedtls/oid.h"
#include "mbedtls/pk.h"
#include "mbedtls/platform_time.h"
#include "mbedtls/ssl.h"
#include "mbedtls/ssl_cache.h"
#include "mbedtls/ssl_ciphersuites.h"
#include "mbedtls/ssl_ticket.h"
#include "mbedtls/x509_crl.h"
#include "mbedtls/x509_crt.h"
#include "psa/crypto.h"

#include <arpa/inet.h>
#include <sys/socket.h>

#include <cerrno>
#include <climits>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "../platform/platform.hpp"
#include "../third_party/quickjs/quickjs.h"
#include "nxsh_tls.hpp"

extern "C" {
int oc_tls_hs_resumed(mbedtls_ssl_context* ssl);
int oc_tls_hs_group(mbedtls_ssl_context* ssl);
int oc_tls_last_alert(mbedtls_ssl_context* ssl);
int oc_tls_post_hs_pending(mbedtls_ssl_context* ssl);
int oc_tls_sent_alert(mbedtls_ssl_context* ssl);
size_t oc_tls_finished(mbedtls_ssl_context* ssl, int peer, const unsigned char** data);
int oc_tls_session_version(const mbedtls_ssl_session* s);

// Mbed TLS's entropy source (MBEDTLS_ENTROPY_HARDWARE_ALT): the console's
// csrng, or the host's.
int mbedtls_hardware_poll(void*, unsigned char* output, size_t len, size_t* olen) {
    oc::platform::random_bytes(output, len);
    *olen = len;
    return 0;
}

#if defined(MBEDTLS_PLATFORM_MS_TIME_ALT)
// Its millisecond clock (the Switch's: Mbed TLS knows none there), for the
// age of TLS 1.3 tickets.
mbedtls_ms_time_t mbedtls_ms_time(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return (mbedtls_ms_time_t)time(nullptr) * 1000;
    return (mbedtls_ms_time_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}
#endif
}

namespace oc::nxsh {

std::string default_ca_pem();   // nxsh_js.cpp

namespace {

// ── randomness, for every context and connection of the process ──

std::once_flag g_init_once;
bool g_ready = false;
mbedtls_entropy_context g_entropy;
mbedtls_ctr_drbg_context g_drbg;

bool global_init() {
    std::call_once(g_init_once, [] {
        if (psa_crypto_init() != PSA_SUCCESS) return;
        mbedtls_entropy_init(&g_entropy);
        mbedtls_ctr_drbg_init(&g_drbg);
        static const unsigned char pers[] = "opencodenx node tls";
        g_ready = mbedtls_ctr_drbg_seed(&g_drbg, mbedtls_entropy_func, &g_entropy, pers, sizeof pers - 1) == 0;
    });
    return g_ready;
}

int rng(void*, unsigned char* out, size_t len) {
    return mbedtls_ctr_drbg_random(&g_drbg, out, len);   // locks: MBEDTLS_THREADING_C
}

// ── bytes from JS: a string, an ArrayBuffer or a view ──

struct Bytes {
    std::string data;
    bool ok = false;
};

Bytes bytes_of(JSContext* ctx, JSValueConst v) {
    Bytes b;
    if (JS_IsString(v)) {
        size_t n;
        const char* s = JS_ToCStringLen(ctx, &n, v);
        if (!s) return b;
        b.data.assign(s, n);
        JS_FreeCString(ctx, s);
        b.ok = true;
        return b;
    }
    size_t size = 0;
    uint8_t* p = JS_GetArrayBuffer(ctx, &size, v);
    if (p) {
        b.data.assign((const char*)p, size);
        b.ok = true;
        return b;
    }
    JS_FreeValue(ctx, JS_GetException(ctx));
    size_t off = 0, len = 0, per = 0;
    JSValue ab = JS_GetTypedArrayBuffer(ctx, v, &off, &len, &per);
    if (JS_IsException(ab)) {
        JS_FreeValue(ctx, JS_GetException(ctx));
        return b;
    }
    p = JS_GetArrayBuffer(ctx, &size, ab);
    JS_FreeValue(ctx, ab);
    if (p && off + len <= size) {
        b.data.assign((const char*)p + off, len);
        b.ok = true;
    }
    return b;
}

JSValue u8(JSContext* ctx, const void* p, size_t n) {
    JSValue ab = JS_NewArrayBufferCopy(ctx, (const uint8_t*)p, n);
    JSValue args[3] = {ab, JS_UNDEFINED, JS_UNDEFINED};
    JSValue v = JS_NewTypedArray(ctx, 3, args, JS_TYPED_ARRAY_UINT8);
    JS_FreeValue(ctx, ab);
    return v;
}

int32_t i32(JSContext* ctx, int argc, JSValueConst* argv, int i, int32_t def = 0) {
    if (i >= argc || JS_IsUndefined(argv[i]) || JS_IsNull(argv[i])) return def;
    int32_t v = def;
    JS_ToInt32(ctx, &v, argv[i]);
    return v;
}

bool is_pem(const std::string& s) { return s.find("-----BEGIN") != std::string::npos; }

// Certificates, PEM (one or more) or DER: 0, or Mbed TLS's error.
int parse_certs(mbedtls_x509_crt* chain, const std::string& s) {
    if (is_pem(s)) {
        std::string z = s;
        z.push_back('\0');
        int r = mbedtls_x509_crt_parse(chain, (const unsigned char*)z.data(), z.size());
        return r < 0 ? r : 0;   // >0: some were not certificates, the rest are in
    }
    return mbedtls_x509_crt_parse_der(chain, (const unsigned char*)s.data(), s.size());
}

// ── trusted roots, shared ──

struct Chain {
    mbedtls_x509_crt crt;
    int count = 0;
    Chain() { mbedtls_x509_crt_init(&crt); }
    ~Chain() { mbedtls_x509_crt_free(&crt); }
    Chain(const Chain&) = delete;
    Chain& operator=(const Chain&) = delete;
    // Each certificate of another chain, again (their DER).
    void add_all(const mbedtls_x509_crt* from) {
        for (const mbedtls_x509_crt* c = from; c && c->raw.p; c = c->next)
            if (mbedtls_x509_crt_parse_der(&crt, c->raw.p, c->raw.len) == 0) count++;
    }
};

JSClassID g_roots_class = 0, g_ctx_class = 0, g_conn_class = 0;
std::once_flag g_class_once;

struct RootsHolder {
    std::shared_ptr<Chain> chain;
};

// ── contexts ──

struct CertKey {
    mbedtls_x509_crt crt;
    mbedtls_pk_context pk;
    bool has_crt = false, has_key = false;
    CertKey() {
        mbedtls_x509_crt_init(&crt);
        mbedtls_pk_init(&pk);
    }
    ~CertKey() {
        mbedtls_x509_crt_free(&crt);
        mbedtls_pk_free(&pk);
    }
};

struct Ctx {
    std::vector<std::unique_ptr<CertKey>> certs;
    std::shared_ptr<Chain> ca;   // the trusted CAs: this context's own, or shared roots
    bool own_ca = false;
    mbedtls_x509_crl crl;
    bool has_crl = false;
    std::mutex mu;   // the server state below, which connections set up
    bool tickets_ready = false;
    mbedtls_ssl_ticket_context ticket;
    unsigned char ticket_keys[48] = {0};
    bool ticket_keys_set = false;
    uint32_t session_timeout = 300;
    bool cache_ready = false;
    mbedtls_ssl_cache_context cache;

    Ctx() {
        mbedtls_x509_crl_init(&crl);
        mbedtls_ssl_ticket_init(&ticket);
        mbedtls_ssl_cache_init(&cache);
    }
    ~Ctx() {
        mbedtls_x509_crl_free(&crl);
        mbedtls_ssl_ticket_free(&ticket);
        mbedtls_ssl_cache_free(&cache);
    }
    Ctx(const Ctx&) = delete;
    Ctx& operator=(const Ctx&) = delete;

    // The CA list to add to: this context's own (a copy of the shared roots
    // it used until now).
    Chain& own_chain() {
        if (!own_ca) {
            auto mine = std::make_shared<Chain>();
            if (ca) mine->add_all(&ca->crt);
            ca = mine;
            own_ca = true;
        }
        return *ca;
    }

    // A server's tickets and cache, made when a first connection needs them.
    bool server_state() {
        std::lock_guard<std::mutex> lock(mu);
        if (!cache_ready) {
            mbedtls_ssl_cache_set_timeout(&cache, (int)session_timeout);
            cache_ready = true;
        }
        if (tickets_ready) return true;
        if (mbedtls_ssl_ticket_setup(&ticket, rng, nullptr, MBEDTLS_CIPHER_AES_256_GCM, session_timeout) != 0) return false;
        if (!ticket_keys_set) {
            rng(nullptr, ticket_keys, sizeof ticket_keys);
            ticket_keys_set = true;
        }
        mbedtls_ssl_ticket_rotate(&ticket, ticket_keys, MBEDTLS_SSL_TICKET_KEY_NAME_BYTES, ticket_keys + 16, 32, session_timeout);
        tickets_ready = true;
        return true;
    }
};

struct CtxHolder {
    std::shared_ptr<Ctx> ctx;
};

Ctx* ctx_of(JSValueConst v) {
    auto* h = (CtxHolder*)JS_GetOpaque(v, g_ctx_class);
    return h ? h->ctx.get() : nullptr;
}

// ── connections ──

constexpr int kKeyMismatch = -0x7f01;   // a key that is no certificate's

struct Conn {
    std::shared_ptr<Ctx> ctx;   // the context it was made with
    std::shared_ptr<Ctx> sni;   // the one a server's SNICallback chose
    bool server = false;
    bool setup_done = false, hs_over = false, failed = false, eof = false;
    mbedtls_ssl_config conf;
    mbedtls_ssl_context ssl;
    std::string in;   // what the peer sent, not read yet
    size_t in_off = 0;
    std::string out;   // what is to be sent
    std::vector<int> suites;
    std::vector<uint16_t> groups;
    std::vector<std::string> alpn_names;
    std::vector<const char*> alpn;
    std::string servername;   // what a client asked a server for (SNI)
    int resumed = 0, group = 0;
    int last_err = 0, last_alert = -1, sent_alert = -1;
    struct Verified {
        int depth;
        uint32_t flags;
        std::string der;
    };
    std::vector<Verified> verified;
    bool required = false;     // the peer's certificate is required (and checked)
    mbedtls_ssl_ticket_context* ticket = nullptr;   // a server's ticket keys
    std::vector<std::string> new_sessions;          // a server's TLS 1.3 tickets: 32-byte id, then the session

    Conn() {
        mbedtls_ssl_config_init(&conf);
        mbedtls_ssl_init(&ssl);
    }
    ~Conn() {
        mbedtls_ssl_free(&ssl);
        mbedtls_ssl_config_free(&conf);
    }
    Conn(const Conn&) = delete;
    Conn& operator=(const Conn&) = delete;

    int fail(int r) {
        failed = true;
        last_err = r;
        last_alert = r == MBEDTLS_ERR_SSL_FATAL_ALERT_MESSAGE ? oc_tls_last_alert(&ssl) : -1;
        sent_alert = oc_tls_sent_alert(&ssl);
        return -1;
    }
};

int bio_send(void* p, const unsigned char* buf, size_t len) {
    ((Conn*)p)->out.append((const char*)buf, len);
    return (int)len;
}

int bio_recv(void* p, unsigned char* buf, size_t len) {
    Conn* c = (Conn*)p;
    size_t avail = c->in.size() - c->in_off;
    if (avail == 0) return MBEDTLS_ERR_SSL_WANT_READ;
    size_t n = avail < len ? avail : len;
    memcpy(buf, c->in.data() + c->in_off, n);
    c->in_off += n;
    if (c->in_off == c->in.size()) {
        c->in.clear();
        c->in_off = 0;
    }
    return (int)n;
}

// Every certificate the check looked at, with what it found: the script
// decides, as Node's VerifyCallback lets OpenSSL go on whatever it finds.
int verify_cb(void* p, mbedtls_x509_crt* crt, int depth, uint32_t* flags) {
    Conn* c = (Conn*)p;
    c->verified.push_back({depth, *flags, std::string((const char*)crt->raw.p, crt->raw.len)});
    // With the check optional the handshake goes on anyway, and what it
    // found stays with the session (a resumed one has no check of its own);
    // a required one would stop at the first finding.
    if (c->required) *flags = 0;
    return 0;
}

int sni_cb(void* p, mbedtls_ssl_context*, const unsigned char* name, size_t len) {
    ((Conn*)p)->servername.assign((const char*)name, len);
    return 0;
}

// ── JS classes ──

void roots_finalizer(JSRuntime*, JSValue v) { delete (RootsHolder*)JS_GetOpaque(v, g_roots_class); }
void ctx_finalizer(JSRuntime*, JSValue v) { delete (CtxHolder*)JS_GetOpaque(v, g_ctx_class); }
void conn_finalizer(JSRuntime*, JSValue v) { delete (Conn*)JS_GetOpaque(v, g_conn_class); }

bool classes_ready(JSContext* ctx) {
    std::call_once(g_class_once, [] {
        JS_NewClassID(&g_roots_class);
        JS_NewClassID(&g_ctx_class);
        JS_NewClassID(&g_conn_class);
    });
    JSRuntime* rt = JS_GetRuntime(ctx);
    if (JS_IsRegisteredClass(rt, g_conn_class)) return true;
    JSClassDef roots = {"TlsRoots", roots_finalizer, nullptr, nullptr, nullptr};
    JSClassDef cdef = {"TlsContext", ctx_finalizer, nullptr, nullptr, nullptr};
    JSClassDef conn = {"TlsConnection", conn_finalizer, nullptr, nullptr, nullptr};
    return JS_NewClass(rt, g_roots_class, &roots) == 0 && JS_NewClass(rt, g_ctx_class, &cdef) == 0 &&
           JS_NewClass(rt, g_conn_class, &conn) == 0;
}

#define TLS_FN(name) JSValue name(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
#define ARG(i) ((i) < argc ? argv[i] : JS_UNDEFINED)

// ── nx.tlsRoots(pem) ──

TLS_FN(n_tls_roots) {
    if (!classes_ready(ctx)) return JS_EXCEPTION;
    auto* h = new RootsHolder{std::make_shared<Chain>()};
    Bytes b = bytes_of(ctx, ARG(0));
    if (b.ok && !b.data.empty()) {
        std::string z = b.data;
        z.push_back('\0');
        mbedtls_x509_crt_parse(&h->chain->crt, (const unsigned char*)z.data(), z.size());
        for (mbedtls_x509_crt* c = &h->chain->crt; c && c->raw.p; c = c->next) h->chain->count++;
    }
    JSValue obj = JS_NewObjectClass(ctx, g_roots_class);
    JS_SetOpaque(obj, h);
    return obj;
}

// ── nx.tlsContext() and its methods ──

TLS_FN(n_tls_context) {
    if (!classes_ready(ctx) || !global_init()) return JS_ThrowInternalError(ctx, "TLS is not available");
    JSValue obj = JS_NewObjectClass(ctx, g_ctx_class);
    JS_SetOpaque(obj, new CtxHolder{std::make_shared<Ctx>()});
    return obj;
}

// setCert(pem): the certificate and the chain to send with it. 0, or an error.
TLS_FN(ctx_set_cert) {
    Ctx* c = ctx_of(this_val);
    if (!c) return JS_NewInt32(ctx, -1);
    Bytes b = bytes_of(ctx, ARG(0));
    auto ck = std::make_unique<CertKey>();
    int r = parse_certs(&ck->crt, b.data);
    if (r != 0) return JS_NewInt32(ctx, r);
    // A key given first waits for its certificate.
    for (auto& e : c->certs) {
        if (e->has_key && !e->has_crt && mbedtls_pk_check_pair(&ck->crt.pk, &e->pk, rng, nullptr) == 0) {
            mbedtls_x509_crt_free(&e->crt);
            e->crt = ck->crt;
            mbedtls_x509_crt_init(&ck->crt);
            e->has_crt = true;
            return JS_NewInt32(ctx, 0);
        }
    }
    ck->has_crt = true;
    c->certs.push_back(std::move(ck));
    return JS_NewInt32(ctx, 0);
}

// setKey(pem, passphrase): the private key of a certificate. 0, or an error.
TLS_FN(ctx_set_key) {
    Ctx* c = ctx_of(this_val);
    if (!c) return JS_NewInt32(ctx, -1);
    Bytes b = bytes_of(ctx, ARG(0));
    Bytes pass;
    if (!JS_IsUndefined(ARG(1)) && !JS_IsNull(ARG(1))) pass = bytes_of(ctx, ARG(1));
    std::string z = b.data;
    if (is_pem(z)) z.push_back('\0');
    auto ck = std::make_unique<CertKey>();
    int r = mbedtls_pk_parse_key(&ck->pk, (const unsigned char*)z.data(), z.size(),
                                 pass.ok ? (const unsigned char*)pass.data.data() : nullptr, pass.ok ? pass.data.size() : 0,
                                 rng, nullptr);
    if (r != 0) return JS_NewInt32(ctx, r);
    // As OpenSSL keeps a key per type: one whose certificate (of its type)
    // it does not match is an error; one of another type waits for its own.
    bool any_crt = false;
    for (auto& e : c->certs) {
        if (!e->has_crt || e->has_key) continue;
        if (mbedtls_pk_get_type(&e->crt.pk) != mbedtls_pk_get_type(&ck->pk)) continue;
        any_crt = true;
        if (mbedtls_pk_check_pair(&e->crt.pk, &ck->pk, rng, nullptr) == 0) {
            mbedtls_pk_free(&e->pk);
            e->pk = ck->pk;
            mbedtls_pk_init(&ck->pk);
            e->has_key = true;
            return JS_NewInt32(ctx, 0);
        }
    }
    if (any_crt) return JS_NewInt32(ctx, kKeyMismatch);
    ck->has_key = true;
    c->certs.push_back(std::move(ck));
    return JS_NewInt32(ctx, 0);
}

// addCA(pem): trusted CAs, added to this context's own list. How many.
TLS_FN(ctx_add_ca) {
    Ctx* c = ctx_of(this_val);
    if (!c) return JS_NewInt32(ctx, -1);
    Bytes b = bytes_of(ctx, ARG(0));
    Chain& ch = c->own_chain();
    int before = 0;
    for (mbedtls_x509_crt* x = &ch.crt; x && x->raw.p; x = x->next) before++;
    int r = parse_certs(&ch.crt, b.data);
    int after = 0;
    for (mbedtls_x509_crt* x = &ch.crt; x && x->raw.p; x = x->next) after++;
    ch.count = after;
    return JS_NewInt32(ctx, after > before ? after - before : r);
}

// useRoots(roots): trust these too (shared while nothing else is added).
TLS_FN(ctx_use_roots) {
    Ctx* c = ctx_of(this_val);
    auto* h = (RootsHolder*)JS_GetOpaque(ARG(0), g_roots_class);
    if (!c || !h) return JS_UNDEFINED;
    if (c->own_ca || (c->ca && c->ca != h->chain)) c->own_chain().add_all(&h->chain->crt);
    else c->ca = h->chain;
    return JS_UNDEFINED;
}

TLS_FN(ctx_add_crl) {
    Ctx* c = ctx_of(this_val);
    if (!c) return JS_NewInt32(ctx, -1);
    Bytes b = bytes_of(ctx, ARG(0));
    std::string z = b.data;
    if (is_pem(z)) z.push_back('\0');
    int r = mbedtls_x509_crl_parse(&c->crl, (const unsigned char*)z.data(), z.size());
    if (r == 0) c->has_crl = true;
    return JS_NewInt32(ctx, r);
}

// setTicketKeys(48 bytes) / getTicketKeys(): the keys a server's tickets
// are sealed with.
TLS_FN(ctx_set_ticket_keys) {
    Ctx* c = ctx_of(this_val);
    if (!c) return JS_UNDEFINED;
    Bytes b = bytes_of(ctx, ARG(0));
    if (b.data.size() != 48) return JS_UNDEFINED;
    std::lock_guard<std::mutex> lock(c->mu);
    memcpy(c->ticket_keys, b.data.data(), 48);
    c->ticket_keys_set = true;
    if (c->tickets_ready)
        mbedtls_ssl_ticket_rotate(&c->ticket, c->ticket_keys, MBEDTLS_SSL_TICKET_KEY_NAME_BYTES, c->ticket_keys + 16, 32, c->session_timeout);
    return JS_UNDEFINED;
}

TLS_FN(ctx_get_ticket_keys) {
    Ctx* c = ctx_of(this_val);
    if (!c) return JS_UNDEFINED;
    std::lock_guard<std::mutex> lock(c->mu);
    if (!c->ticket_keys_set) {
        rng(nullptr, c->ticket_keys, sizeof c->ticket_keys);
        c->ticket_keys_set = true;
    }
    return u8(ctx, c->ticket_keys, 48);
}

TLS_FN(ctx_set_session_timeout) {
    Ctx* c = ctx_of(this_val);
    if (c) c->session_timeout = (uint32_t)i32(ctx, argc, argv, 0, 300);
    return JS_UNDEFINED;
}

// getCertificate(): the first certificate's DER, or null.
TLS_FN(ctx_get_certificate) {
    Ctx* c = ctx_of(this_val);
    if (!c) return JS_NULL;
    for (auto& e : c->certs)
        if (e->has_crt) return u8(ctx, e->crt.raw.p, e->crt.raw.len);
    return JS_NULL;
}

// ── nx.tlsConn(context, isServer) and its methods ──

Conn* conn_of(JSValueConst v) { return (Conn*)JS_GetOpaque(v, g_conn_class); }

TLS_FN(n_tls_conn) {
    if (!classes_ready(ctx) || !global_init()) return JS_ThrowInternalError(ctx, "TLS is not available");
    auto* h = (CtxHolder*)JS_GetOpaque(ARG(0), g_ctx_class);
    if (!h) return JS_ThrowTypeError(ctx, "not a TLS context");
    Conn* c = new Conn();
    c->ctx = h->ctx;
    c->server = JS_ToBool(ctx, ARG(1));
    JSValue obj = JS_NewObjectClass(ctx, g_conn_class);
    JS_SetOpaque(obj, c);
    return obj;
}

JSValue prop(JSContext* ctx, JSValueConst o, const char* name) { return JS_GetPropertyStr(ctx, o, name); }

int prop_int(JSContext* ctx, JSValueConst o, const char* name, int def) {
    JSValue v = prop(ctx, o, name);
    int32_t r = def;
    if (!JS_IsUndefined(v) && !JS_IsNull(v)) JS_ToInt32(ctx, &r, v);
    JS_FreeValue(ctx, v);
    return r;
}

std::vector<int> prop_ints(JSContext* ctx, JSValueConst o, const char* name) {
    std::vector<int> out;
    JSValue v = prop(ctx, o, name);
    if (JS_IsArray(ctx, v)) {
        JSValue lv = prop(ctx, v, "length");
        int32_t n = 0;
        JS_ToInt32(ctx, &n, lv);
        JS_FreeValue(ctx, lv);
        for (int32_t i = 0; i < n; i++) {
            JSValue e = JS_GetPropertyUint32(ctx, v, (uint32_t)i);
            int32_t x = 0;
            JS_ToInt32(ctx, &x, e);
            JS_FreeValue(ctx, e);
            out.push_back(x);
        }
    }
    JS_FreeValue(ctx, v);
    return out;
}

// A server's tickets go through these, so that each TLS 1.3 ticket written
// is also a session for node's 'newSession' (OpenSSL's new-session callback).
int conn_ticket_write(void* p, const mbedtls_ssl_session* s, unsigned char* start, const unsigned char* end,
                      size_t* tlen, uint32_t* lifetime) {
    Conn* c = (Conn*)p;
    int r = mbedtls_ssl_ticket_write(c->ticket, s, start, end, tlen, lifetime);
    if (r || mbedtls_ssl_get_version_number(&c->ssl) != MBEDTLS_SSL_VERSION_TLS1_3) return r;
    std::string e(32, '\0');
    oc::platform::random_bytes((unsigned char*)e.data(), e.size());
    size_t n = 0;
    mbedtls_ssl_session_save(s, nullptr, 0, &n);
    std::string data(n, '\0');
    if (n && mbedtls_ssl_session_save(s, (unsigned char*)data.data(), n, &n) == 0) e += data;
    else e.append((const char*)start, *tlen);
    c->new_sessions.push_back(std::move(e));
    return 0;
}

int conn_ticket_parse(void* p, mbedtls_ssl_session* s, unsigned char* buf, size_t len) {
    return mbedtls_ssl_ticket_parse(((Conn*)p)->ticket, s, buf, len);
}

// setup({verify, servername, alpn, suites, groups, minVersion, maxVersion,
// serverPreference, session, sniContext, caList, tickets}): 0, or an error.
//   verify: 0 none, 1 look and go on, 2 a server that wants a certificate
//   come what may (Node's SSL_VERIFY_FAIL_IF_NO_PEER_CERT).
TLS_FN(conn_setup) {
    Conn* c = conn_of(this_val);
    if (!c || c->setup_done) return JS_NewInt32(ctx, -1);
    JSValueConst o = ARG(0);
    JSValue sv0 = prop(ctx, o, "sniContext");
    if (auto* sh = (CtxHolder*)JS_GetOpaque(sv0, g_ctx_class)) c->sni = sh->ctx;
    JS_FreeValue(ctx, sv0);
    Ctx* src = c->sni ? c->sni.get() : c->ctx.get();
    mbedtls_ssl_config* conf = &c->conf;
    int r = mbedtls_ssl_config_defaults(conf, c->server ? MBEDTLS_SSL_IS_SERVER : MBEDTLS_SSL_IS_CLIENT,
                                        MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT);
    if (r) return JS_NewInt32(ctx, r);
    mbedtls_ssl_conf_rng(conf, rng, nullptr);
    int minv = prop_int(ctx, o, "minVersion", 0x0303), maxv = prop_int(ctx, o, "maxVersion", 0x0304);
    if (minv < 0x0303) minv = 0x0303;
    if (maxv > 0x0304) maxv = 0x0304;
    mbedtls_ssl_conf_min_tls_version(conf, (mbedtls_ssl_protocol_version)minv);
    mbedtls_ssl_conf_max_tls_version(conf, (mbedtls_ssl_protocol_version)maxv);
    c->suites = prop_ints(ctx, o, "suites");
    if (!c->suites.empty()) {
        c->suites.push_back(0);
        mbedtls_ssl_conf_ciphersuites(conf, c->suites.data());
    }
    for (int g : prop_ints(ctx, o, "groups")) c->groups.push_back((uint16_t)g);
    if (!c->groups.empty()) {
        c->groups.push_back(0);
        mbedtls_ssl_conf_groups(conf, c->groups.data());
    }
    mbedtls_ssl_conf_tls13_key_exchange_modes(
        conf, MBEDTLS_SSL_TLS1_3_KEY_EXCHANGE_MODE_EPHEMERAL | MBEDTLS_SSL_TLS1_3_KEY_EXCHANGE_MODE_PSK_EPHEMERAL);

    int verify = prop_int(ctx, o, "verify", c->server ? 0 : 1);
    mbedtls_ssl_conf_authmode(conf, verify == 0 ? MBEDTLS_SSL_VERIFY_NONE
                                    : verify == 2 ? MBEDTLS_SSL_VERIFY_REQUIRED
                                                  : MBEDTLS_SSL_VERIFY_OPTIONAL);
    c->required = verify == 2;
    mbedtls_ssl_conf_verify(conf, verify_cb, c);
    if (src->ca) mbedtls_ssl_conf_ca_chain(conf, &src->ca->crt, src->has_crl ? &src->crl : nullptr);
    for (auto& e : src->certs)
        if (e->has_crt && e->has_key) mbedtls_ssl_conf_own_cert(conf, &e->crt, &e->pk);

    JSValue alpn = prop(ctx, o, "alpn");
    if (JS_IsArray(ctx, alpn)) {
        JSValue lv = prop(ctx, alpn, "length");
        int32_t n = 0;
        JS_ToInt32(ctx, &n, lv);
        JS_FreeValue(ctx, lv);
        for (int32_t i = 0; i < n; i++) {
            JSValue e = JS_GetPropertyUint32(ctx, alpn, (uint32_t)i);
            Bytes b = bytes_of(ctx, e);
            JS_FreeValue(ctx, e);
            if (b.ok && !b.data.empty()) c->alpn_names.push_back(b.data);
        }
        for (auto& s : c->alpn_names) c->alpn.push_back(s.c_str());
        c->alpn.push_back(nullptr);
        if (c->alpn.size() > 1) mbedtls_ssl_conf_alpn_protocols(conf, c->alpn.data());
    }
    JS_FreeValue(ctx, alpn);

    if (c->server) {
        JSValue pref = prop(ctx, o, "serverPreference");
        mbedtls_ssl_conf_preference_order(conf, JS_ToBool(ctx, pref) ? MBEDTLS_SSL_SRV_CIPHERSUITE_ORDER_SERVER
                                                                      : MBEDTLS_SSL_SRV_CIPHERSUITE_ORDER_CLIENT);
        JS_FreeValue(ctx, pref);
        if (src->server_state()) {
            c->ticket = &src->ticket;
            mbedtls_ssl_conf_session_tickets_cb(conf, conn_ticket_write, conn_ticket_parse, c);
            mbedtls_ssl_conf_session_cache(conf, &src->cache, mbedtls_ssl_cache_get, mbedtls_ssl_cache_set);
        }
        mbedtls_ssl_conf_new_session_tickets(conf, (uint16_t)prop_int(ctx, o, "tickets", 2));
        mbedtls_ssl_conf_sni(conf, sni_cb, c);
        JSValue cal = prop(ctx, o, "caList");
        mbedtls_ssl_conf_cert_req_ca_list(conf, JS_ToBool(ctx, cal) ? MBEDTLS_SSL_CERT_REQ_CA_LIST_ENABLED
                                                                    : MBEDTLS_SSL_CERT_REQ_CA_LIST_DISABLED);
        JS_FreeValue(ctx, cal);
    } else {
        mbedtls_ssl_conf_session_tickets(conf, MBEDTLS_SSL_SESSION_TICKETS_ENABLED);
        mbedtls_ssl_conf_tls13_enable_signal_new_session_tickets(conf, MBEDTLS_SSL_TLS1_3_SIGNAL_NEW_SESSION_TICKETS_ENABLED);
    }

    r = mbedtls_ssl_setup(&c->ssl, conf);
    if (r) return JS_NewInt32(ctx, r);
    if (!c->server) {
        JSValue sn = prop(ctx, o, "servername");
        Bytes b;
        if (JS_IsString(sn)) b = bytes_of(ctx, sn);
        JS_FreeValue(ctx, sn);
        // The name goes out for SNI; the check of the certificate's names is
        // the script's (checkServerIdentity), so no name at all is fine.
        r = mbedtls_ssl_set_hostname(&c->ssl, b.ok && !b.data.empty() ? b.data.c_str() : nullptr);
        if (r) return JS_NewInt32(ctx, r);
        JSValue sv = prop(ctx, o, "session");
        if (!JS_IsUndefined(sv) && !JS_IsNull(sv)) {
            Bytes sb = bytes_of(ctx, sv);
            mbedtls_ssl_session sess;
            mbedtls_ssl_session_init(&sess);
            // A session of a version this client no longer allows is not
            // offered (Mbed TLS would offer that version alone), as OpenSSL.
            if (sb.ok && mbedtls_ssl_session_load(&sess, (const unsigned char*)sb.data.data(), sb.data.size()) == 0) {
                int v = oc_tls_session_version(&sess);
                if (v >= minv && v <= maxv) mbedtls_ssl_set_session(&c->ssl, &sess);
            }
            mbedtls_ssl_session_free(&sess);
        }
        JS_FreeValue(ctx, sv);
    }
    mbedtls_ssl_set_bio(&c->ssl, c, bio_send, bio_recv, nullptr);
    c->setup_done = true;
    return JS_NewInt32(ctx, 0);
}

// feed(bytes): what the peer sent.
TLS_FN(conn_feed) {
    Conn* c = conn_of(this_val);
    if (!c) return JS_UNDEFINED;
    Bytes b = bytes_of(ctx, ARG(0));
    if (c->in_off > 65536 && c->in_off * 2 > c->in.size()) {
        c->in.erase(0, c->in_off);
        c->in_off = 0;
    }
    c->in.append(b.data);
    return JS_UNDEFINED;
}

constexpr int kWant = 0, kHandshakeDone = 1, kEof = 2, kNewSession = 3, kError = -1;

// read(): clear text (a Uint8Array), or what happened instead: 0 nothing
// until more comes, 1 the handshake just ended, 2 the peer closed (its
// close_notify), 3 a new session ticket came, -1 an error (lastError()).
TLS_FN(conn_read) {
    Conn* c = conn_of(this_val);
    if (!c || !c->setup_done) return JS_NewInt32(ctx, kWant);
    if (c->failed) return JS_NewInt32(ctx, kError);
    if (c->eof) return JS_NewInt32(ctx, kEof);
    if (!c->hs_over) {
        while (!mbedtls_ssl_is_handshake_over(&c->ssl)) {
            int res = oc_tls_hs_resumed(&c->ssl);
            if (res >= 0) c->resumed = res;
            int g = oc_tls_hs_group(&c->ssl);
            if (g) c->group = g;
            int r = mbedtls_ssl_handshake_step(&c->ssl);
            if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) return JS_NewInt32(ctx, kWant);
            if (r != 0) return JS_NewInt32(ctx, c->fail(r));
        }
        c->hs_over = true;
        return JS_NewInt32(ctx, kHandshakeDone);
    }
    unsigned char buf[16384];
    int r = mbedtls_ssl_read(&c->ssl, buf, sizeof buf);
    // A TLS 1.3 NewSessionTicket is first only noted (the read says "want
    // more" with the record already here); the next read takes it in. So
    // "want" while a post-handshake message waits is not "want" yet.
    for (int tries = 0; r == MBEDTLS_ERR_SSL_WANT_READ && oc_tls_post_hs_pending(&c->ssl) && tries < 4; tries++)
        r = mbedtls_ssl_read(&c->ssl, buf, sizeof buf);
    if (r > 0) return u8(ctx, buf, (size_t)r);
    if (r == 0 || r == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY) {
        c->eof = true;
        return JS_NewInt32(ctx, kEof);
    }
    if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) return JS_NewInt32(ctx, kWant);
    if (r == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET) return JS_NewInt32(ctx, kNewSession);
    return JS_NewInt32(ctx, c->fail(r));
}

// write(bytes): how many went in (all of them), -2 before the handshake
// ended, -1 an error.
TLS_FN(conn_write) {
    Conn* c = conn_of(this_val);
    if (!c || !c->setup_done) return JS_NewInt32(ctx, -2);
    if (c->failed) return JS_NewInt32(ctx, kError);
    if (!c->hs_over) return JS_NewInt32(ctx, -2);
    Bytes b = bytes_of(ctx, ARG(0));
    size_t off = 0;
    while (off < b.data.size()) {
        int r = mbedtls_ssl_write(&c->ssl, (const unsigned char*)b.data.data() + off, b.data.size() - off);
        if (r > 0) {
            off += (size_t)r;
            continue;
        }
        if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) break;
        return JS_NewInt32(ctx, c->fail(r));
    }
    return JS_NewInt32(ctx, (int32_t)off);
}

// takeOut(): what is to be sent (a Uint8Array), or null.
TLS_FN(conn_take_out) {
    Conn* c = conn_of(this_val);
    if (!c || c->out.empty()) return JS_NULL;
    JSValue v = u8(ctx, c->out.data(), c->out.size());
    c->out.clear();
    return v;
}

TLS_FN(conn_pending_out) {
    Conn* c = conn_of(this_val);
    return JS_NewInt32(ctx, c ? (int32_t)c->out.size() : 0);
}

TLS_FN(conn_pending_in) {
    Conn* c = conn_of(this_val);
    return JS_NewInt32(ctx, c ? (int32_t)(c->in.size() - c->in_off) : 0);
}

// shutdown(): a close_notify, after the handshake.
TLS_FN(conn_shutdown) {
    Conn* c = conn_of(this_val);
    if (c && c->setup_done && c->hs_over && !c->failed) mbedtls_ssl_close_notify(&c->ssl);
    return JS_UNDEFINED;
}

void set_str(JSContext* ctx, JSValue o, const char* name, const char* s) {
    if (s) JS_SetPropertyStr(ctx, o, name, JS_NewString(ctx, s));
}

// info(): {established, protocol, cipher, alpn, servername, resumed, group}
TLS_FN(conn_info) {
    Conn* c = conn_of(this_val);
    if (!c) return JS_UNDEFINED;
    JSValue o = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, o, "established", JS_NewBool(ctx, c->hs_over));
    if (c->setup_done && c->hs_over) {
        set_str(ctx, o, "protocol", mbedtls_ssl_get_version(&c->ssl));
        JS_SetPropertyStr(ctx, o, "cipher", JS_NewInt32(ctx, mbedtls_ssl_get_ciphersuite_id_from_ssl(&c->ssl)));
        set_str(ctx, o, "alpn", mbedtls_ssl_get_alpn_protocol(&c->ssl));
    }
    if (!c->servername.empty()) JS_SetPropertyStr(ctx, o, "servername", JS_NewStringLen(ctx, c->servername.data(), c->servername.size()));
    JS_SetPropertyStr(ctx, o, "resumed", JS_NewBool(ctx, c->resumed == 1));
    JS_SetPropertyStr(ctx, o, "group", JS_NewInt32(ctx, c->group));
    if (c->setup_done && c->hs_over)
        JS_SetPropertyStr(ctx, o, "verifyResult", JS_NewUint32(ctx, mbedtls_ssl_get_verify_result(&c->ssl)));
    return o;
}

// peerChain(): the peer's certificates as it sent them (DER), leaf first.
TLS_FN(conn_peer_chain) {
    Conn* c = conn_of(this_val);
    JSValue arr = JS_NewArray(ctx);
    if (!c || !c->setup_done) return arr;
    uint32_t i = 0;
    for (const mbedtls_x509_crt* x = mbedtls_ssl_get_peer_cert(&c->ssl); x && x->raw.p; x = x->next)
        JS_SetPropertyUint32(ctx, arr, i++, u8(ctx, x->raw.p, x->raw.len));
    return arr;
}

// verified(): [[depth, flags, der], ...] as the check went, root first.
TLS_FN(conn_verified) {
    Conn* c = conn_of(this_val);
    JSValue arr = JS_NewArray(ctx);
    if (!c) return arr;
    uint32_t i = 0;
    for (auto& v : c->verified) {
        JSValue e = JS_NewArray(ctx);
        JS_SetPropertyUint32(ctx, e, 0, JS_NewInt32(ctx, v.depth));
        JS_SetPropertyUint32(ctx, e, 1, JS_NewUint32(ctx, v.flags));
        JS_SetPropertyUint32(ctx, e, 2, u8(ctx, v.der.data(), v.der.size()));
        JS_SetPropertyUint32(ctx, arr, i++, e);
    }
    return arr;
}

// session(): the session to resume later (Mbed TLS's own bytes), or null.
TLS_FN(conn_session) {
    Conn* c = conn_of(this_val);
    if (!c || !c->setup_done || !c->hs_over) return JS_NULL;
    mbedtls_ssl_session sess;
    mbedtls_ssl_session_init(&sess);
    JSValue out = JS_NULL;
    if (mbedtls_ssl_get_session(&c->ssl, &sess) == 0) {
        size_t n = 0;
        mbedtls_ssl_session_save(&sess, nullptr, 0, &n);
        std::vector<unsigned char> buf(n);
        if (n && mbedtls_ssl_session_save(&sess, buf.data(), n, &n) == 0) out = u8(ctx, buf.data(), n);
    }
    mbedtls_ssl_session_free(&sess);
    return out;
}

// finished(peer): the verify_data of the last Finished message this side
// sent (peer false) or received (peer true), or null before there is one.
TLS_FN(conn_finished) {
    Conn* c = conn_of(this_val);
    if (!c || !c->setup_done) return JS_NULL;
    const unsigned char* d = nullptr;
    size_t n = oc_tls_finished(&c->ssl, JS_ToBool(ctx, ARG(0)), &d);
    return n ? u8(ctx, d, n) : JS_NULL;
}

// takeSessions(): the TLS 1.3 sessions a server made since the last call,
// as [id, session] pairs, or null.
TLS_FN(conn_take_sessions) {
    Conn* c = conn_of(this_val);
    if (!c || c->new_sessions.empty()) return JS_NULL;
    JSValue arr = JS_NewArray(ctx);
    uint32_t i = 0;
    for (auto& e : c->new_sessions) {
        JSValue pair = JS_NewArray(ctx);
        JS_SetPropertyUint32(ctx, pair, 0, u8(ctx, (const unsigned char*)e.data(), 32));
        JS_SetPropertyUint32(ctx, pair, 1, u8(ctx, (const unsigned char*)e.data() + 32, e.size() - 32));
        JS_SetPropertyUint32(ctx, arr, i++, pair);
    }
    c->new_sessions.clear();
    return arr;
}

// exportKeyingMaterial(length, label, context|undefined): bytes, or an error.
TLS_FN(conn_export_keying_material) {
    Conn* c = conn_of(this_val);
    if (!c || !c->hs_over) return JS_NewInt32(ctx, -1);
    int32_t len = i32(ctx, argc, argv, 0);
    Bytes label = bytes_of(ctx, ARG(1));
    bool use_ctx = !JS_IsUndefined(ARG(2)) && !JS_IsNull(ARG(2));
    Bytes context;
    if (use_ctx) context = bytes_of(ctx, ARG(2));
    if (len <= 0) return JS_NewInt32(ctx, -1);
    std::vector<unsigned char> out((size_t)len);
    int r = mbedtls_ssl_export_keying_material(&c->ssl, out.data(), out.size(), label.data.data(), label.data.size(),
                                               (const unsigned char*)context.data.data(), context.data.size(), use_ctx);
    if (r) return JS_NewInt32(ctx, r);
    return u8(ctx, out.data(), out.size());
}

// lastError(): [code, alert it received or -1, alert it sent or -1]
TLS_FN(conn_last_error) {
    Conn* c = conn_of(this_val);
    JSValue e = JS_NewArray(ctx);
    if (!c) return e;
    JS_SetPropertyUint32(ctx, e, 0, JS_NewInt32(ctx, c->last_err));
    JS_SetPropertyUint32(ctx, e, 1, JS_NewInt32(ctx, c->last_alert));
    JS_SetPropertyUint32(ctx, e, 2, JS_NewInt32(ctx, c->sent_alert));
    return e;
}

TLS_FN(conn_destroy) {
    Conn* c = conn_of(this_val);
    if (!c) return JS_UNDEFINED;
    JS_SetOpaque(this_val, nullptr);
    delete c;
    return JS_UNDEFINED;
}

TLS_FN(ctx_close) { return JS_UNDEFINED; }

// ── statics ──

TLS_FN(n_tls_ciphers) {
    JSValue arr = JS_NewArray(ctx);
    uint32_t i = 0;
    for (const int* p = mbedtls_ssl_list_ciphersuites(); p && *p; p++) JS_SetPropertyUint32(ctx, arr, i++, JS_NewInt32(ctx, *p));
    return arr;
}

TLS_FN(n_tls_strerror) {
    char buf[256];
    mbedtls_strerror(i32(ctx, argc, argv, 0), buf, sizeof buf);
    return JS_NewString(ctx, buf);
}

struct Method {
    const char* name;
    int len;
    JSCFunction* fn;
};

const Method kCtxProto[] = {
    {"setCert", 1, ctx_set_cert},           {"setKey", 2, ctx_set_key},
    {"addCA", 1, ctx_add_ca},               {"useRoots", 1, ctx_use_roots},
    {"addCRL", 1, ctx_add_crl},             {"setTicketKeys", 1, ctx_set_ticket_keys},
    {"getTicketKeys", 0, ctx_get_ticket_keys}, {"setSessionTimeout", 1, ctx_set_session_timeout},
    {"getCertificate", 0, ctx_get_certificate}, {"close", 0, ctx_close},
};

const Method kConnProto[] = {
    {"setup", 1, conn_setup},           {"feed", 1, conn_feed},
    {"read", 0, conn_read},             {"write", 1, conn_write},
    {"takeOut", 0, conn_take_out},      {"pendingOut", 0, conn_pending_out},
    {"pendingIn", 0, conn_pending_in},  {"shutdown", 0, conn_shutdown},
    {"info", 0, conn_info},             {"peerChain", 0, conn_peer_chain},
    {"verified", 0, conn_verified},     {"session", 0, conn_session},
    {"exportKeyingMaterial", 3, conn_export_keying_material}, {"finished", 1, conn_finished},
    {"takeSessions", 0, conn_take_sessions},
    {"lastError", 0, conn_last_error},  {"destroy", 0, conn_destroy},
};

void set_proto(JSContext* ctx, JSClassID id, const Method* m, size_t n) {
    JSValue proto = JS_NewObject(ctx);
    for (size_t i = 0; i < n; i++) JS_SetPropertyStr(ctx, proto, m[i].name, JS_NewCFunction(ctx, m[i].fn, m[i].name, m[i].len));
    JS_SetClassProto(ctx, id, proto);
}

}  // namespace

// Adds tlsContext, tlsRoots, tlsConn, tlsCiphers and tlsStrerror to `nx`.
void register_tls(JSContext* ctx, JSValue nx) {
    if (!classes_ready(ctx)) return;
    set_proto(ctx, g_ctx_class, kCtxProto, sizeof kCtxProto / sizeof kCtxProto[0]);
    set_proto(ctx, g_conn_class, kConnProto, sizeof kConnProto / sizeof kConnProto[0]);
    JS_SetPropertyStr(ctx, nx, "tlsContext", JS_NewCFunction(ctx, n_tls_context, "tlsContext", 0));
    JS_SetPropertyStr(ctx, nx, "tlsRoots", JS_NewCFunction(ctx, n_tls_roots, "tlsRoots", 1));
    JS_SetPropertyStr(ctx, nx, "tlsConn", JS_NewCFunction(ctx, n_tls_conn, "tlsConn", 2));
    JS_SetPropertyStr(ctx, nx, "tlsCiphers", JS_NewCFunction(ctx, n_tls_ciphers, "tlsCiphers", 0));
    JS_SetPropertyStr(ctx, nx, "tlsStrerror", JS_NewCFunction(ctx, n_tls_strerror, "tlsStrerror", 1));
}

// ── a server on a socket, for builtins ──

namespace {

// The socket under a connection; the last send that the socket refused.
struct FdBio {
    int fd = -1;
    bool want_write = false;
};

int fd_send(void* p, const unsigned char* buf, size_t len) {
    FdBio* b = (FdBio*)p;
    ssize_t n = ::send(b->fd, buf, len, MSG_NOSIGNAL);
    if (n >= 0) return (int)n;
    if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
        b->want_write = true;
        return MBEDTLS_ERR_SSL_WANT_WRITE;
    }
    return MBEDTLS_ERR_NET_SEND_FAILED;
}

int fd_recv(void* p, unsigned char* buf, size_t len) {
    FdBio* b = (FdBio*)p;
    ssize_t n = ::recv(b->fd, buf, len, 0);
    if (n >= 0) return (int)n;   // 0: the end, which Mbed TLS reports as such
    if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) return MBEDTLS_ERR_SSL_WANT_READ;
    return MBEDTLS_ERR_NET_RECV_FAILED;
}

}  // namespace

namespace tls {

bool ready() { return global_init(); }

int random(void* p, unsigned char* out, size_t len) { return rng(p, out, len); }

struct ServerContext::Impl {
    std::shared_ptr<Ctx> ctx;   // the chain and its key, the tickets, the session cache
    std::vector<std::string> alpn_names;
    std::vector<const char*> alpn;
    mbedtls_ssl_config conf;
    Impl() { mbedtls_ssl_config_init(&conf); }
    ~Impl() { mbedtls_ssl_config_free(&conf); }
};

ServerContext::~ServerContext() = default;

std::shared_ptr<ServerContext> ServerContext::load(const std::string& chain, const std::string& key,
                                                   const std::string* password, const std::vector<std::string>& alpn,
                                                   std::string& err) {
    if (!global_init()) {
        err = "no randomness for TLS";
        return nullptr;
    }
    auto sc = std::make_shared<ServerContext>();
    sc->impl = std::make_unique<Impl>();
    Impl& im = *sc->impl;
    im.ctx = std::make_shared<Ctx>();
    auto ck = std::make_unique<CertKey>();
    if (parse_certs(&ck->crt, chain) != 0 || !ck->crt.raw.p) {
        err = "cert: no certificate in it";
        return nullptr;
    }
    // The key, from the chain's file when it has no file of its own.
    std::string z = key;
    if (is_pem(z)) z.push_back('\0');
    int r = mbedtls_pk_parse_key(&ck->pk, (const unsigned char*)z.data(), z.size(),
                                 password ? (const unsigned char*)password->data() : nullptr,
                                 password ? password->size() : 0, rng, nullptr);
    if (r == MBEDTLS_ERR_PK_PASSWORD_REQUIRED) {
        err = "key: the key is encrypted, and there is no password for it";
        return nullptr;
    }
    if (r == MBEDTLS_ERR_PK_PASSWORD_MISMATCH) {
        err = "key: bad decrypt (wrong password?)";
        return nullptr;
    }
    if (r != 0) {
        err = "key: no private key in it";
        return nullptr;
    }
    if (mbedtls_pk_check_pair(&ck->crt.pk, &ck->pk, rng, nullptr) != 0) {
        err = "key: key values mismatch";
        return nullptr;
    }
    ck->has_crt = ck->has_key = true;
    im.ctx->certs.push_back(std::move(ck));
    CertKey& e = *im.ctx->certs.back();

    mbedtls_ssl_config* conf = &im.conf;
    r = mbedtls_ssl_config_defaults(conf, MBEDTLS_SSL_IS_SERVER, MBEDTLS_SSL_TRANSPORT_STREAM,
                                    MBEDTLS_SSL_PRESET_DEFAULT);
    if (r == 0) {
        mbedtls_ssl_conf_rng(conf, rng, nullptr);
        mbedtls_ssl_conf_min_tls_version(conf, MBEDTLS_SSL_VERSION_TLS1_2);
        mbedtls_ssl_conf_max_tls_version(conf, MBEDTLS_SSL_VERSION_TLS1_3);
        mbedtls_ssl_conf_tls13_key_exchange_modes(
            conf, MBEDTLS_SSL_TLS1_3_KEY_EXCHANGE_MODE_EPHEMERAL | MBEDTLS_SSL_TLS1_3_KEY_EXCHANGE_MODE_PSK_EPHEMERAL);
        mbedtls_ssl_conf_authmode(conf, MBEDTLS_SSL_VERIFY_NONE);
        r = mbedtls_ssl_conf_own_cert(conf, &e.crt, &e.pk);
    }
    if (r == 0 && !alpn.empty()) {
        im.alpn_names = alpn;
        for (auto& s : im.alpn_names) im.alpn.push_back(s.c_str());
        im.alpn.push_back(nullptr);
        r = mbedtls_ssl_conf_alpn_protocols(conf, im.alpn.data());
    }
    if (r != 0) {
        char buf[160];
        mbedtls_strerror(r, buf, sizeof buf);
        err = std::string("tls: ") + buf;
        return nullptr;
    }
    if (im.ctx->server_state()) {
        mbedtls_ssl_conf_session_tickets_cb(conf, mbedtls_ssl_ticket_write, mbedtls_ssl_ticket_parse, &im.ctx->ticket);
        mbedtls_ssl_conf_session_cache(conf, &im.ctx->cache, mbedtls_ssl_cache_get, mbedtls_ssl_cache_set);
    }
    mbedtls_ssl_conf_new_session_tickets(conf, 2);   // OpenSSL's two
    return sc;
}

struct ServerConn::Impl {
    std::shared_ptr<ServerContext> ctx;
    mbedtls_ssl_context ssl;
    FdBio bio;
    bool failed = false, eof = false, want_write = false;
    size_t pending_write = 0;   // the length of a write the socket took only part of
    Impl() { mbedtls_ssl_init(&ssl); }
    ~Impl() { mbedtls_ssl_free(&ssl); }

    // What a call that gave no bytes means, as recv() and send() say it.
    ssize_t result(int r) {
        want_write = r == MBEDTLS_ERR_SSL_WANT_WRITE;
        if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) {
            errno = EAGAIN;
            return -1;
        }
        if (r == 0 || r == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY || r == MBEDTLS_ERR_SSL_CONN_EOF) {
            eof = true;
            return 0;
        }
        failed = true;
        errno = r == MBEDTLS_ERR_NET_SEND_FAILED || r == MBEDTLS_ERR_NET_RECV_FAILED ? ECONNRESET : EPROTO;
        return -1;
    }
};

ServerConn::ServerConn(std::shared_ptr<ServerContext> ctx, int fd) : impl_(new Impl) {
    impl_->ctx = std::move(ctx);
    impl_->bio.fd = fd;
    if (!impl_->ctx || mbedtls_ssl_setup(&impl_->ssl, &impl_->ctx->impl->conf) != 0) impl_->failed = true;
    else mbedtls_ssl_set_bio(&impl_->ssl, &impl_->bio, fd_send, fd_recv, nullptr);
}

ServerConn::~ServerConn() = default;

ssize_t ServerConn::read(void* buf, size_t n) {
    Impl& m = *impl_;
    if (m.failed) {
        errno = EPROTO;
        return -1;
    }
    if (m.eof) return 0;
    m.bio.want_write = false;
    size_t len = n < (size_t)INT_MAX ? n : (size_t)INT_MAX;
    int r = mbedtls_ssl_read(&m.ssl, (unsigned char*)buf, len);
    // A post-handshake message is first only noted (as in conn_read).
    for (int tries = 0; r == MBEDTLS_ERR_SSL_WANT_READ && oc_tls_post_hs_pending(&m.ssl) && tries < 4; tries++)
        r = mbedtls_ssl_read(&m.ssl, (unsigned char*)buf, len);
    if (r > 0) {
        m.want_write = false;
        return r;
    }
    return m.result(r);
}

ssize_t ServerConn::write(const void* buf, size_t n) {
    Impl& m = *impl_;
    if (m.failed) {
        errno = EPROTO;
        return -1;
    }
    // A record at a time; after "wait", the same length again, as Mbed TLS
    // wants (it sends what it has already sealed and says it took that much).
    size_t len = n < 16384 ? n : 16384;
    if (m.pending_write && m.pending_write <= len) len = m.pending_write;
    m.bio.want_write = false;
    int r = mbedtls_ssl_write(&m.ssl, (const unsigned char*)buf, len);
    if (r > 0) {
        m.pending_write = 0;
        m.want_write = false;
        return r;
    }
    if (r == MBEDTLS_ERR_SSL_WANT_WRITE && mbedtls_ssl_is_handshake_over(&m.ssl)) m.pending_write = len;
    return m.result(r);
}

bool ServerConn::handshake_done() const { return mbedtls_ssl_is_handshake_over(&impl_->ssl) != 0; }

bool ServerConn::wants_write() const { return impl_->want_write; }

bool ServerConn::pending() const {
    if (impl_->failed || impl_->eof) return false;
    return mbedtls_ssl_get_bytes_avail(&impl_->ssl) > 0 || mbedtls_ssl_check_pending(&impl_->ssl) != 0;
}

void ServerConn::close_notify() {
    Impl& m = *impl_;
    if (m.failed || !handshake_done()) return;
    mbedtls_ssl_close_notify(&m.ssl);   // as much as the socket takes now
}

}  // namespace tls

// ── the client side (python3's ssl) ──

namespace {

// The default roots, parsed once.
std::mutex g_roots_mu;
std::shared_ptr<Chain> g_default_roots;

std::shared_ptr<Chain> default_roots() {
    std::lock_guard<std::mutex> l(g_roots_mu);
    if (!g_default_roots) {
        g_default_roots = std::make_shared<Chain>();
        std::string pem = default_ca_pem();
        if (!pem.empty() && parse_certs(&g_default_roots->crt, pem) == 0) g_default_roots->count = 1;
    }
    return g_default_roots;
}

// "TLS-ECDHE-RSA-WITH-AES-128-GCM-SHA256" and "TLS1-3-AES-128-GCM-SHA256",
// Mbed TLS's names, as IANA writes them.
std::string iana_name(const char* n) {
    std::string s = n ? n : "";
    if (s.compare(0, 7, "TLS1-3-") == 0) s = "TLS-" + s.substr(7);
    for (char& ch : s)
        if (ch == '-') ch = '_';
    return s;
}

std::string json_str(const std::string& v) {
    std::string o = "\"";
    for (unsigned char ch : v) {
        if (ch == '"' || ch == '\\') {
            o += '\\';
            o += (char)ch;
        } else if (ch < 0x20) {
            char b[8];
            snprintf(b, sizeof b, "\\u%04x", ch);
            o += b;
        } else {
            o += (char)ch;
        }
    }
    return o + "\"";
}

// A name's attributes as Python's getpeercert() lists them:
// [[["countryName", "US"]], [["commonName", "x"]]].
std::string dn_json(const mbedtls_x509_name* dn) {
    std::string o = "[";
    for (const mbedtls_x509_name* n = dn; n; n = n->next) {
        if (!n->oid.p) continue;
        const char* short_name = nullptr;
        std::string name;
        if (mbedtls_oid_get_attr_short_name(&n->oid, &short_name) == 0 && short_name) name = short_name;
        static const std::pair<const char*, const char*> kNames[] = {
            {"CN", "commonName"}, {"C", "countryName"}, {"O", "organizationName"}, {"OU", "organizationalUnitName"},
            {"L", "localityName"}, {"ST", "stateOrProvinceName"}, {"emailAddress", "emailAddress"},
            {"serialNumber", "serialNumber"}, {"DC", "domainComponent"}, {"street", "streetAddress"},
            {"postalCode", "postalCode"}, {"title", "title"}, {"GN", "givenName"}, {"SN", "surname"}};
        for (auto& k : kNames)
            if (name == k.first) name = k.second;
        if (name.empty()) continue;
        if (o.size() > 1) o += ",";
        o += "[[" + json_str(name) + "," + json_str(std::string((const char*)n->val.p, n->val.len)) + "]]";
    }
    return o + "]";
}

// "Jan  5 12:00:00 2026 GMT", as OpenSSL prints a time.
std::string x509_time(const mbedtls_x509_time& t) {
    static const char* kMon[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    char b[40];
    snprintf(b, sizeof b, "%s %2d %02d:%02d:%02d %d GMT", kMon[(t.mon >= 1 && t.mon <= 12) ? t.mon - 1 : 0], t.day, t.hour,
             t.min, t.sec, t.year);
    return b;
}

// What the chain's check found, for OpenSSL's words when it fails.
struct VerifyNote {
    bool check_hostname = true;
    int top_depth = -1;         // the deepest certificate seen
    bool top_self_signed = false;
};

int verify_note(void* p, mbedtls_x509_crt* crt, int depth, uint32_t* flags) {
    VerifyNote* n = (VerifyNote*)p;
    if (!n->check_hostname) *flags &= ~(uint32_t)MBEDTLS_X509_BADCERT_CN_MISMATCH;
    if (depth >= n->top_depth) {
        n->top_depth = depth;
        n->top_self_signed = crt->issuer_raw.len == crt->subject_raw.len &&
                             memcmp(crt->issuer_raw.p, crt->subject_raw.p, crt->issuer_raw.len) == 0;
    }
    return 0;
}

}  // namespace

namespace tls {

struct ClientConn::Impl {
    mbedtls_ssl_config conf;
    mbedtls_ssl_context ssl;
    std::shared_ptr<Chain> roots;   // the default ones, or a chain of its own
    std::unique_ptr<Chain> own;
    std::vector<std::string> alpn_names;
    std::vector<const char*> alpn;
    FdBio bio;
    std::string server_name;
    bool verify = true;
    bool failed = false, eof = false, want_write = false;
    size_t pending_write = 0;
    std::string error, reason;
    int verify_code = 0;
    VerifyNote note;
    Impl() {
        mbedtls_ssl_config_init(&conf);
        mbedtls_ssl_init(&ssl);
    }
    ~Impl() {
        mbedtls_ssl_free(&ssl);
        mbedtls_ssl_config_free(&conf);
    }
    ssize_t result(int r) {
        want_write = r == MBEDTLS_ERR_SSL_WANT_WRITE;
        if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) {
            errno = EAGAIN;
            return -1;
        }
        if (r == 0 || r == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY || r == MBEDTLS_ERR_SSL_CONN_EOF) {
            eof = true;
            return 0;
        }
        failed = true;
        errno = r == MBEDTLS_ERR_NET_SEND_FAILED || r == MBEDTLS_ERR_NET_RECV_FAILED ? ECONNRESET : EPROTO;
        return -1;
    }
};

ClientConn::ClientConn(int fd, const Options& o, std::string& err) : impl_(new Impl) {
    Impl& m = *impl_;
    m.bio.fd = fd;
    m.server_name = o.server_name;
    m.verify = o.verify;
    if (!global_init()) {
        err = "no randomness for TLS";
        return;
    }
    mbedtls_ssl_config* conf = &m.conf;
    int r = mbedtls_ssl_config_defaults(conf, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT);
    if (r == 0) {
        mbedtls_ssl_conf_rng(conf, rng, nullptr);
        mbedtls_ssl_conf_min_tls_version(conf, o.min_version == 0x0304 ? MBEDTLS_SSL_VERSION_TLS1_3 : MBEDTLS_SSL_VERSION_TLS1_2);
        mbedtls_ssl_conf_max_tls_version(conf, o.max_version == 0x0303 ? MBEDTLS_SSL_VERSION_TLS1_2 : MBEDTLS_SSL_VERSION_TLS1_3);
        mbedtls_ssl_conf_authmode(conf, o.verify ? MBEDTLS_SSL_VERIFY_REQUIRED : MBEDTLS_SSL_VERIFY_NONE);
        if (o.verify) {
            if (o.default_roots && o.ca_pem.find("-----BEGIN") == std::string::npos) {
                m.roots = default_roots();
            } else {
                m.own = std::make_unique<Chain>();
                if (o.default_roots) m.own->add_all(&default_roots()->crt);
                if (!o.ca_pem.empty()) parse_certs(&m.own->crt, o.ca_pem);
            }
            mbedtls_x509_crt* ca = m.own ? &m.own->crt : &m.roots->crt;
            mbedtls_ssl_conf_ca_chain(conf, ca, nullptr);
            m.note.check_hostname = o.check_hostname;
            mbedtls_ssl_conf_verify(conf, verify_note, &m.note);
        }
        if (!o.alpn.empty()) {
            m.alpn_names = o.alpn;
            for (auto& a : m.alpn_names) m.alpn.push_back(a.c_str());
            m.alpn.push_back(nullptr);
            r = mbedtls_ssl_conf_alpn_protocols(conf, m.alpn.data());
        }
    }
    if (r == 0) r = mbedtls_ssl_setup(&m.ssl, conf);
    if (r == 0 && !o.server_name.empty()) r = mbedtls_ssl_set_hostname(&m.ssl, o.server_name.c_str());
    if (r != 0) {
        char buf[160];
        mbedtls_strerror(r, buf, sizeof buf);
        err = buf;
        m.failed = true;
        return;
    }
    mbedtls_ssl_set_bio(&m.ssl, &m.bio, fd_send, fd_recv, nullptr);
}

ClientConn::~ClientConn() = default;

int ClientConn::handshake() {
    Impl& m = *impl_;
    if (m.failed) {
        errno = EPROTO;
        return -1;
    }
    m.bio.want_write = false;
    int r = mbedtls_ssl_handshake(&m.ssl);
    if (r == 0) return 0;
    if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) {
        m.want_write = r == MBEDTLS_ERR_SSL_WANT_WRITE;
        errno = EAGAIN;
        return -1;
    }
    m.failed = true;
    errno = EPROTO;
    uint32_t flags = m.verify ? mbedtls_ssl_get_verify_result(&m.ssl) : 0;
    if (r == MBEDTLS_ERR_X509_CERT_VERIFY_FAILED || (flags && flags != (uint32_t)-1)) {
        m.reason = "CERTIFICATE_VERIFY_FAILED";
        std::string why;
        if (flags & MBEDTLS_X509_BADCERT_CN_MISMATCH) {
            m.verify_code = 62;
            why = "Hostname mismatch, certificate is not valid for '" + m.server_name + "'.";
        } else if (flags & MBEDTLS_X509_BADCERT_EXPIRED) {
            m.verify_code = 10;
            why = "certificate has expired";
        } else if (flags & MBEDTLS_X509_BADCERT_FUTURE) {
            m.verify_code = 9;
            why = "certificate is not yet valid";
        } else if (flags & MBEDTLS_X509_BADCERT_REVOKED) {
            m.verify_code = 23;
            why = "certificate revoked";
        } else if ((flags & MBEDTLS_X509_BADCERT_NOT_TRUSTED) && m.note.top_self_signed) {
            m.verify_code = m.note.top_depth == 0 ? 18 : 19;
            why = m.note.top_depth == 0 ? "self-signed certificate" : "self-signed certificate in certificate chain";
        } else if (flags & MBEDTLS_X509_BADCERT_NOT_TRUSTED) {
            m.verify_code = 20;
            why = "unable to get local issuer certificate";
        } else {
            why = "certificate verify failed";
        }
        m.error = "certificate verify failed: " + why;
        if (why == "certificate verify failed") m.error = why;
        return -1;
    }
    if (r == MBEDTLS_ERR_NET_SEND_FAILED || r == MBEDTLS_ERR_NET_RECV_FAILED || r == MBEDTLS_ERR_SSL_CONN_EOF) {
        errno = ECONNRESET;
        m.reason = "UNEXPECTED_EOF_WHILE_READING";
        m.error = "EOF occurred in violation of protocol";
        return -1;
    }
    char buf[160];
    mbedtls_strerror(r, buf, sizeof buf);
    m.error = buf;
    if (r == MBEDTLS_ERR_SSL_FATAL_ALERT_MESSAGE) m.reason = "TLSV1_ALERT";
    else if (r == MBEDTLS_ERR_SSL_BAD_PROTOCOL_VERSION) m.reason = "UNSUPPORTED_PROTOCOL";
    else if (r == MBEDTLS_ERR_SSL_HANDSHAKE_FAILURE) m.reason = "SSLV3_ALERT_HANDSHAKE_FAILURE";
    else m.reason = "SSL";
    return -1;
}

ssize_t ClientConn::read(void* buf, size_t n) {
    Impl& m = *impl_;
    if (m.failed) {
        errno = EPROTO;
        return -1;
    }
    if (m.eof) return 0;
    m.bio.want_write = false;
    size_t len = n < (size_t)INT_MAX ? n : (size_t)INT_MAX;
    int r = mbedtls_ssl_read(&m.ssl, (unsigned char*)buf, len);
    for (int tries = 0; r == MBEDTLS_ERR_SSL_WANT_READ && oc_tls_post_hs_pending(&m.ssl) && tries < 4; tries++)
        r = mbedtls_ssl_read(&m.ssl, (unsigned char*)buf, len);
    // A TLS 1.3 ticket is not data.
    for (int tries = 0; r == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET && tries < 8; tries++)
        r = mbedtls_ssl_read(&m.ssl, (unsigned char*)buf, len);
    if (r > 0) {
        m.want_write = false;
        return r;
    }
    return m.result(r);
}

ssize_t ClientConn::write(const void* buf, size_t n) {
    Impl& m = *impl_;
    if (m.failed) {
        errno = EPROTO;
        return -1;
    }
    size_t len = n < 16384 ? n : 16384;
    if (m.pending_write && m.pending_write <= len) len = m.pending_write;
    m.bio.want_write = false;
    int r = mbedtls_ssl_write(&m.ssl, (const unsigned char*)buf, len);
    if (r > 0) {
        m.pending_write = 0;
        m.want_write = false;
        return r;
    }
    if (r == MBEDTLS_ERR_SSL_WANT_WRITE) m.pending_write = len;
    return m.result(r);
}

bool ClientConn::wants_write() const { return impl_->want_write; }

bool ClientConn::pending() const {
    if (impl_->failed || impl_->eof) return false;
    return mbedtls_ssl_get_bytes_avail(&impl_->ssl) > 0 || mbedtls_ssl_check_pending(&impl_->ssl) != 0;
}

void ClientConn::close_notify() {
    Impl& m = *impl_;
    if (m.failed || !mbedtls_ssl_is_handshake_over(&m.ssl)) return;
    mbedtls_ssl_close_notify(&m.ssl);
}

std::string ClientConn::error() const { return impl_->error; }
std::string ClientConn::reason() const { return impl_->reason; }
int ClientConn::verify_code() const { return impl_->verify_code; }

std::string ClientConn::version() const {
    const char* v = mbedtls_ssl_get_version(&impl_->ssl);
    return v ? v : "";
}

std::string ClientConn::cipher() const { return iana_name(mbedtls_ssl_get_ciphersuite(&impl_->ssl)); }

int ClientConn::cipher_bits() const {
    int id = mbedtls_ssl_get_ciphersuite_id_from_ssl(&impl_->ssl);
    const mbedtls_ssl_ciphersuite_t* cs = mbedtls_ssl_ciphersuite_from_id(id);
    return cs ? (int)mbedtls_ssl_ciphersuite_get_cipher_key_bitlen(cs) : 0;
}

std::string ClientConn::alpn() const {
    const char* a = mbedtls_ssl_get_alpn_protocol(&impl_->ssl);
    return a ? a : "";
}

std::string ClientConn::peer_der() const {
    const mbedtls_x509_crt* c = mbedtls_ssl_get_peer_cert(&impl_->ssl);
    return c && c->raw.p ? std::string((const char*)c->raw.p, c->raw.len) : std::string();
}

std::string ClientConn::peer_json() const {
    const mbedtls_x509_crt* c = mbedtls_ssl_get_peer_cert(&impl_->ssl);
    if (!c || !c->raw.p) return "{}";
    std::string serial;
    for (size_t i = 0; i < c->serial.len; i++) {
        char b[4];
        snprintf(b, sizeof b, "%02X", c->serial.p[i]);
        serial += b;
    }
    std::string san = "[";
    for (const mbedtls_x509_sequence* s = &c->subject_alt_names; s && s->buf.p; s = s->next) {
        mbedtls_x509_subject_alternative_name n;
        if (mbedtls_x509_parse_subject_alt_name(&s->buf, &n) != 0) continue;
        std::string kind, val;
        if (n.type == MBEDTLS_X509_SAN_DNS_NAME) {
            kind = "DNS";
            val.assign((const char*)n.san.unstructured_name.p, n.san.unstructured_name.len);
        } else if (n.type == MBEDTLS_X509_SAN_IP_ADDRESS) {
            kind = "IP Address";
            const unsigned char* p = n.san.unstructured_name.p;
            char b[64];
            if (n.san.unstructured_name.len == 4) {
                snprintf(b, sizeof b, "%u.%u.%u.%u", p[0], p[1], p[2], p[3]);
                val = b;
            } else if (n.san.unstructured_name.len == 16) {
                inet_ntop(AF_INET6, p, b, sizeof b);
                val = b;
            }
        } else if (n.type == MBEDTLS_X509_SAN_RFC822_NAME) {
            kind = "email";
            val.assign((const char*)n.san.unstructured_name.p, n.san.unstructured_name.len);
        } else if (n.type == MBEDTLS_X509_SAN_UNIFORM_RESOURCE_IDENTIFIER) {
            kind = "URI";
            val.assign((const char*)n.san.unstructured_name.p, n.san.unstructured_name.len);
        }
        mbedtls_x509_free_subject_alt_name(&n);
        if (kind.empty()) continue;
        if (san.size() > 1) san += ",";
        san += "[" + json_str(kind) + "," + json_str(val) + "]";
    }
    san += "]";
    return "{\"subject\":" + dn_json(&c->subject) + ",\"issuer\":" + dn_json(&c->issuer) +
           ",\"version\":" + std::to_string(c->version) + ",\"serialNumber\":" + json_str(serial) +
           ",\"notBefore\":" + json_str(x509_time(c->valid_from)) + ",\"notAfter\":" + json_str(x509_time(c->valid_to)) +
           ",\"subjectAltName\":" + san + "}";
}

}  // namespace tls

}  // namespace oc::nxsh
