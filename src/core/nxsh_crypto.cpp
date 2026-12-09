// The natives under node's crypto, on Mbed TLS.
//
// Node's lib/internal/crypto runs as it is (romfs/js/node/internal_crypto_*);
// its C++ binding, internalBinding('crypto'), is
// romfs/js/node/internal_crypto_binding.js, which does OpenSSL's part with
// these: the arithmetic and the primitives, while the formats (PKCS#8, JWK,
// PEM), the checks and OpenSSL's words stay in JS.
//
// nx.mdNew(name)            a digest (update, digest, copy); null if unknown
// nx.hmacNew(name, key)     an HMAC (update, digest)
// nx.pbkdf2(md, pw, salt, iterations, length)
// nx.hkdf(md, key, salt, info, length)
// nx.cipherNew(algo, mode, encrypt, key, iv, tagLength)
//                           a cipher (update, final, setPadding, setAAD,
//                           getTag, setTag); a negative number if it can't be
// nx.pkParse(bytes, kind, passphrase)
//                           an RSA or EC key from PEM or DER ('private',
//                           'public' or 'any'); Mbed TLS's error if it isn't
// nx.pkRsa(parts), nx.pkEc(group, d, point)
//                           a key from its numbers (JWK, raw EC keys)
// nx.pkGenRsa(bits, e), nx.pkGenEc(group)
// nx.ecMul(group, scalar, point)    scalar × point (or the generator): ECDH,
//                           X25519 and X448, public keys from private ones
// nx.ecPoint(group, point, compressed)  a point, written again
// nx.bnModExp(b, e, m), nx.bnIsPrime(n, rounds), nx.bnGenPrime(bits, safe)
//                           big numbers, big-endian bytes: Diffie-Hellman and
//                           primes

#include "mbedtls/aes.h"
#include "mbedtls/bignum.h"
#include "mbedtls/ccm.h"
#include "mbedtls/chacha20.h"
#include "mbedtls/chachapoly.h"
#include "mbedtls/constant_time.h"
#include "mbedtls/des.h"
#include "mbedtls/ecdsa.h"
#include "mbedtls/ecp.h"
#include "mbedtls/gcm.h"
#include "mbedtls/hkdf.h"
#include "mbedtls/md.h"
#include "mbedtls/pem.h"
#include "mbedtls/pk.h"
#include "mbedtls/pkcs5.h"
#include "mbedtls/platform_util.h"
#include "mbedtls/rsa.h"

#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "../third_party/quickjs/quickjs.h"
#include "nxsh_tls.hpp"

namespace oc::nxsh {

namespace {

#define CR_FN(name) JSValue name(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
#define ARG(i) ((i) < argc ? argv[i] : JS_UNDEFINED)

int rng(void* p, unsigned char* out, size_t len) { return tls::random(p, out, len); }

// ── bytes in and out ──

bool bytes_of(JSContext* ctx, JSValueConst v, std::string& out) {
    out.clear();
    if (JS_IsString(v)) {
        size_t n;
        const char* s = JS_ToCStringLen(ctx, &n, v);
        if (!s) return false;
        out.assign(s, n);
        JS_FreeCString(ctx, s);
        return true;
    }
    size_t size = 0;
    uint8_t* p = JS_GetArrayBuffer(ctx, &size, v);
    if (p) {
        out.assign((const char*)p, size);
        return true;
    }
    JS_FreeValue(ctx, JS_GetException(ctx));
    size_t off = 0, len = 0, per = 0;
    JSValue ab = JS_GetTypedArrayBuffer(ctx, v, &off, &len, &per);
    if (JS_IsException(ab)) {
        JS_FreeValue(ctx, JS_GetException(ctx));
        return false;
    }
    p = JS_GetArrayBuffer(ctx, &size, ab);
    JS_FreeValue(ctx, ab);
    if (!p || off + len > size) return false;
    out.assign((const char*)p + off, len);
    return true;
}

std::string arg_bytes(JSContext* ctx, int argc, JSValueConst* argv, int i) {
    std::string s;
    if (i < argc) bytes_of(ctx, argv[i], s);
    return s;
}

bool arg_present(int argc, JSValueConst* argv, int i) {
    return i < argc && !JS_IsUndefined(argv[i]) && !JS_IsNull(argv[i]);
}

int64_t arg_i64(JSContext* ctx, int argc, JSValueConst* argv, int i, int64_t def) {
    if (!arg_present(argc, argv, i)) return def;
    int64_t v = def;
    if (JS_ToInt64(ctx, &v, argv[i]) < 0) {
        JS_FreeValue(ctx, JS_GetException(ctx));
        return def;
    }
    return v;
}

std::string arg_str(JSContext* ctx, int argc, JSValueConst* argv, int i) {
    if (i >= argc || !JS_IsString(argv[i])) return {};
    size_t n;
    const char* s = JS_ToCStringLen(ctx, &n, argv[i]);
    if (!s) return {};
    std::string r(s, n);
    JS_FreeCString(ctx, s);
    return r;
}

JSValue ab(JSContext* ctx, const void* p, size_t n) { return JS_NewArrayBufferCopy(ctx, (const uint8_t*)p, n); }
JSValue ab(JSContext* ctx, const std::string& s) { return ab(ctx, s.data(), s.size()); }

// A big number, big-endian, as short as it goes (zero is one 0 byte).
std::string mpi_bytes(const mbedtls_mpi* x) {
    size_t n = mbedtls_mpi_size(x);
    if (n == 0) n = 1;
    std::string s(n, '\0');
    mbedtls_mpi_write_binary(x, (unsigned char*)&s[0], n);
    return s;
}

struct Mpi {
    mbedtls_mpi v;
    Mpi() { mbedtls_mpi_init(&v); }
    ~Mpi() { mbedtls_mpi_free(&v); }
    Mpi(const Mpi&) = delete;
    Mpi& operator=(const Mpi&) = delete;
    int read(const std::string& s) { return mbedtls_mpi_read_binary(&v, (const unsigned char*)s.data(), s.size()); }
};

// ── classes ──

JSClassID g_md_class = 0, g_cipher_class = 0, g_pk_class = 0;
std::once_flag g_class_once;

struct Method {
    const char* name;
    int len;
    JSCFunction* fn;
};

void set_proto(JSContext* ctx, JSClassID id, const Method* m, size_t n) {
    JSValue proto = JS_NewObject(ctx);
    for (size_t i = 0; i < n; i++) JS_SetPropertyStr(ctx, proto, m[i].name, JS_NewCFunction(ctx, m[i].fn, m[i].name, m[i].len));
    JS_SetClassProto(ctx, id, proto);
}

// ── digests and HMAC ──

struct MdName {
    const char* name;
    mbedtls_md_type_t type;
};
const MdName kMds[] = {
    {"md5", MBEDTLS_MD_MD5},           {"sha1", MBEDTLS_MD_SHA1},         {"sha224", MBEDTLS_MD_SHA224},
    {"sha256", MBEDTLS_MD_SHA256},     {"sha384", MBEDTLS_MD_SHA384},     {"sha512", MBEDTLS_MD_SHA512},
    {"ripemd160", MBEDTLS_MD_RIPEMD160}, {"sha3-224", MBEDTLS_MD_SHA3_224}, {"sha3-256", MBEDTLS_MD_SHA3_256},
    {"sha3-384", MBEDTLS_MD_SHA3_384}, {"sha3-512", MBEDTLS_MD_SHA3_512},
};

const mbedtls_md_info_t* md_info(const std::string& name) {
    for (auto& m : kMds)
        if (name == m.name) return mbedtls_md_info_from_type(m.type);
    return nullptr;
}

struct Md {
    mbedtls_md_context_t ctx;
    bool hmac = false, done = false;
    Md() { mbedtls_md_init(&ctx); }
    ~Md() { mbedtls_md_free(&ctx); }
    Md(const Md&) = delete;
    Md& operator=(const Md&) = delete;
};

void md_finalizer(JSRuntime*, JSValue v) { delete (Md*)JS_GetOpaque(v, g_md_class); }
Md* md_of(JSValueConst v) { return (Md*)JS_GetOpaque(v, g_md_class); }

JSValue md_wrap(JSContext* ctx, Md* m) {
    JSValue o = JS_NewObjectClass(ctx, g_md_class);
    JS_SetOpaque(o, m);
    return o;
}

CR_FN(n_md_new) {
    const mbedtls_md_info_t* info = md_info(arg_str(ctx, argc, argv, 0));
    if (!info || !tls::ready()) return JS_NULL;
    auto* m = new Md;
    if (mbedtls_md_setup(&m->ctx, info, 0) != 0 || mbedtls_md_starts(&m->ctx) != 0) {
        delete m;
        return JS_NULL;
    }
    return md_wrap(ctx, m);
}

CR_FN(n_hmac_new) {
    const mbedtls_md_info_t* info = md_info(arg_str(ctx, argc, argv, 0));
    if (!info || !tls::ready()) return JS_NULL;
    std::string key = arg_bytes(ctx, argc, argv, 1);
    auto* m = new Md;
    m->hmac = true;
    if (mbedtls_md_setup(&m->ctx, info, 1) != 0 ||
        mbedtls_md_hmac_starts(&m->ctx, (const unsigned char*)key.data(), key.size()) != 0) {
        delete m;
        return JS_NULL;
    }
    return md_wrap(ctx, m);
}

CR_FN(md_update) {
    Md* m = md_of(this_val);
    if (!m || m->done) return JS_FALSE;
    std::string d = arg_bytes(ctx, argc, argv, 0);
    int r = m->hmac ? mbedtls_md_hmac_update(&m->ctx, (const unsigned char*)d.data(), d.size())
                    : mbedtls_md_update(&m->ctx, (const unsigned char*)d.data(), d.size());
    return JS_NewBool(ctx, r == 0);
}

CR_FN(md_digest) {
    Md* m = md_of(this_val);
    if (!m || m->done) return JS_NULL;
    unsigned char out[MBEDTLS_MD_MAX_SIZE];
    int r = m->hmac ? mbedtls_md_hmac_finish(&m->ctx, out) : mbedtls_md_finish(&m->ctx, out);
    m->done = true;
    if (r != 0) return JS_NULL;
    return ab(ctx, out, mbedtls_md_get_size(mbedtls_md_info_from_ctx(&m->ctx)));
}

CR_FN(md_copy) {
    Md* m = md_of(this_val);
    if (!m || m->done || m->hmac) return JS_NULL;
    auto* c = new Md;
    if (mbedtls_md_setup(&c->ctx, mbedtls_md_info_from_ctx(&m->ctx), 0) != 0 || mbedtls_md_clone(&c->ctx, &m->ctx) != 0) {
        delete c;
        return JS_NULL;
    }
    return md_wrap(ctx, c);
}

const Method kMdProto[] = {{"update", 1, md_update}, {"digest", 0, md_digest}, {"copy", 0, md_copy}};

// pbkdf2(md, password, salt, iterations, length)
CR_FN(n_pbkdf2) {
    const mbedtls_md_info_t* info = md_info(arg_str(ctx, argc, argv, 0));
    if (!info || !tls::ready()) return JS_NULL;
    std::string pw = arg_bytes(ctx, argc, argv, 1), salt = arg_bytes(ctx, argc, argv, 2);
    int64_t iter = arg_i64(ctx, argc, argv, 3, 1), len = arg_i64(ctx, argc, argv, 4, 0);
    if (iter < 1 || iter > 0xffffffffLL || len < 0 || len > (1LL << 31)) return JS_NULL;
    std::string out((size_t)len, '\0');
    if (len > 0 &&
        mbedtls_pkcs5_pbkdf2_hmac_ext(mbedtls_md_get_type(info), (const unsigned char*)pw.data(), pw.size(),
                                      (const unsigned char*)salt.data(), salt.size(), (unsigned int)iter, (uint32_t)len,
                                      (unsigned char*)&out[0]) != 0)
        return JS_NULL;
    return ab(ctx, out);
}

// hkdf(md, key, salt, info, length)
CR_FN(n_hkdf) {
    const mbedtls_md_info_t* info = md_info(arg_str(ctx, argc, argv, 0));
    if (!info || !tls::ready()) return JS_NULL;
    std::string key = arg_bytes(ctx, argc, argv, 1), salt = arg_bytes(ctx, argc, argv, 2),
                inf = arg_bytes(ctx, argc, argv, 3);
    int64_t len = arg_i64(ctx, argc, argv, 4, 0);
    if (len < 0 || len > 255 * (int64_t)mbedtls_md_get_size(info)) return JS_NULL;
    std::string out((size_t)len, '\0');
    if (len > 0 && mbedtls_hkdf(info, (const unsigned char*)salt.data(), salt.size(), (const unsigned char*)key.data(),
                                key.size(), (const unsigned char*)inf.data(), inf.size(), (unsigned char*)&out[0],
                                (size_t)len) != 0)
        return JS_NULL;
    return ab(ctx, out);
}

// ── ciphers ──
//
// The block modes are written here, as OpenSSL runs them (what each update()
// gives back, how padding is checked); Mbed TLS gives the block functions,
// GCM, CCM, ChaCha20 and Poly1305, and XTS.

enum Mode {
    kEcb = 1, kCbc, kCfb, kCfb8, kCfb1, kOfb, kCtr, kXts, kGcm, kCcm, kWrap, kWrapPad, kStream, kChaChaPoly,
};
enum CipherError {
    kBadDecrypt = -1,       // the padding is wrong
    kWrongFinalBlock = -2,  // not a whole number of blocks
    kAuthFailed = -3,       // the tag doesn't match, or there is none
    kBadState = -4,         // AAD after the data, a second update in CCM or key wrap
    kBadLength = -5,        // too short for XTS or key wrap, or not a multiple of 8
    kBadSetup = -6,         // the key or the IV can't be used
};

struct Cipher {
    int mode = 0;
    bool aes = true, encrypt = true, padding = true, started = false, finished = false, tag_set = false;
    bool ccm_failed = false;
    size_t bs = 16, tag_len = 16, num = 0;
    unsigned char iv[16] = {0}, ks[16] = {0};
    std::string buf, aad, tag, key, wrap_iv;
    int64_t ccm_length = -1;   // the plaintext length setAAD() gave
    mbedtls_aes_context aenc, adec;
    mbedtls_des3_context denc, ddec;
    mbedtls_aes_xts_context xts;
    mbedtls_gcm_context gcm;
    mbedtls_ccm_context ccm;
    mbedtls_chacha20_context cc;
    mbedtls_chachapoly_context cp;

    Cipher() {
        mbedtls_aes_init(&aenc);
        mbedtls_aes_init(&adec);
        mbedtls_des3_init(&denc);
        mbedtls_des3_init(&ddec);
        mbedtls_aes_xts_init(&xts);
        mbedtls_gcm_init(&gcm);
        mbedtls_ccm_init(&ccm);
        mbedtls_chacha20_init(&cc);
        mbedtls_chachapoly_init(&cp);
    }
    ~Cipher() {
        mbedtls_aes_free(&aenc);
        mbedtls_aes_free(&adec);
        mbedtls_des3_free(&denc);
        mbedtls_des3_free(&ddec);
        mbedtls_aes_xts_free(&xts);
        mbedtls_gcm_free(&gcm);
        mbedtls_ccm_free(&ccm);
        mbedtls_chacha20_free(&cc);
        mbedtls_chachapoly_free(&cp);
        mbedtls_platform_zeroize(&key[0], key.size());
    }
    Cipher(const Cipher&) = delete;
    Cipher& operator=(const Cipher&) = delete;

    void enc_block(const unsigned char* in, unsigned char* out) {
        if (aes) mbedtls_aes_crypt_ecb(&aenc, MBEDTLS_AES_ENCRYPT, in, out);
        else mbedtls_des3_crypt_ecb(&denc, in, out);
    }
    void dec_block(const unsigned char* in, unsigned char* out) {
        if (aes) mbedtls_aes_crypt_ecb(&adec, MBEDTLS_AES_DECRYPT, in, out);
        else mbedtls_des3_crypt_ecb(&ddec, in, out);
    }

    // ECB and CBC: whole blocks.
    void blocks(const unsigned char* in, size_t n, std::string& out) {
        size_t at = out.size();
        out.resize(at + n);
        unsigned char* o = (unsigned char*)&out[at];
        unsigned char tmp[16];
        for (size_t i = 0; i < n; i += bs) {
            if (mode == kEcb) {
                if (encrypt) enc_block(in + i, o + i);
                else dec_block(in + i, o + i);
            } else if (encrypt) {
                for (size_t j = 0; j < bs; j++) tmp[j] = in[i + j] ^ iv[j];
                enc_block(tmp, o + i);
                memcpy(iv, o + i, bs);
            } else {
                dec_block(in + i, tmp);
                for (size_t j = 0; j < bs; j++) tmp[j] ^= iv[j];
                memcpy(iv, in + i, bs);
                memcpy(o + i, tmp, bs);
            }
        }
        mbedtls_platform_zeroize(tmp, sizeof tmp);
    }

    // The stream modes, a byte (or a bit) at a time from the keystream.
    void stream(const unsigned char* in, size_t n, unsigned char* out) {
        unsigned char tmp[16];
        switch (mode) {
        case kCfb:
            for (size_t i = 0; i < n; i++) {
                if (num == 0) enc_block(iv, iv);
                unsigned char c = in[i] ^ iv[num];
                iv[num] = encrypt ? c : in[i];
                out[i] = c;
                num = (num + 1) % bs;
            }
            break;
        case kCfb8:
            for (size_t i = 0; i < n; i++) {
                enc_block(iv, tmp);
                unsigned char c = in[i] ^ tmp[0];
                memmove(iv, iv + 1, bs - 1);
                iv[bs - 1] = encrypt ? c : in[i];
                out[i] = c;
            }
            break;
        case kCfb1:
            for (size_t i = 0; i < n; i++) {
                unsigned char o = 0;
                for (int bit = 7; bit >= 0; bit--) {
                    enc_block(iv, tmp);
                    unsigned b = (in[i] >> bit) & 1, c = b ^ (tmp[0] >> 7);
                    // The register moves a bit left, the cipher text bit in.
                    for (size_t j = 0; j < bs; j++) iv[j] = (unsigned char)((iv[j] << 1) | (j + 1 < bs ? iv[j + 1] >> 7 : 0));
                    iv[bs - 1] |= (unsigned char)(encrypt ? c : b);
                    o |= (unsigned char)(c << bit);
                }
                out[i] = o;
            }
            break;
        case kOfb:
            for (size_t i = 0; i < n; i++) {
                if (num == 0) enc_block(iv, iv);
                out[i] = in[i] ^ iv[num];
                num = (num + 1) % bs;
            }
            break;
        case kCtr:
            for (size_t i = 0; i < n; i++) {
                if (num == 0) {
                    enc_block(iv, ks);
                    for (int j = (int)bs - 1; j >= 0 && ++iv[j] == 0; j--) {
                    }
                }
                out[i] = in[i] ^ ks[num];
                num = (num + 1) % bs;
            }
            break;
        default:
            break;
        }
        mbedtls_platform_zeroize(tmp, sizeof tmp);
    }
};

void cipher_finalizer(JSRuntime*, JSValue v) { delete (Cipher*)JS_GetOpaque(v, g_cipher_class); }
Cipher* cipher_of(JSValueConst v) { return (Cipher*)JS_GetOpaque(v, g_cipher_class); }

// RFC 3394 key wrap (and RFC 5649 with padding) on AES, with the IV given:
// what OpenSSL's id-aesN-wrap and id-aesN-wrap-pad do.
int key_wrap(Cipher* c, const std::string& in, std::string& out) {
    const unsigned char kDefault[8] = {0xa6, 0xa6, 0xa6, 0xa6, 0xa6, 0xa6, 0xa6, 0xa6};
    const unsigned char kPad[4] = {0xa6, 0x59, 0x59, 0xa6};
    bool pad = c->mode == kWrapPad;
    unsigned char a[8], b[16];
    std::vector<unsigned char> r;
    if (c->encrypt) {
        size_t len = in.size();
        if (pad) {
            if (len == 0) return kBadLength;
            memcpy(a, c->wrap_iv.size() == 4 ? (const unsigned char*)c->wrap_iv.data() : kPad, 4);
            for (int i = 0; i < 4; i++) a[4 + i] = (unsigned char)(len >> (24 - 8 * i));
            r.assign(in.begin(), in.end());
            r.resize((len + 7) / 8 * 8, 0);
            if (r.size() == 8) {   // one block: a single AES block, no rounds
                memcpy(b, a, 8);
                memcpy(b + 8, r.data(), 8);
                c->enc_block(b, b);
                out.assign((const char*)b, 16);
                return 0;
            }
        } else {
            if (len < 16 || len % 8) return kBadLength;
            memcpy(a, c->wrap_iv.size() == 8 ? (const unsigned char*)c->wrap_iv.data() : kDefault, 8);
            r.assign(in.begin(), in.end());
        }
        size_t n = r.size() / 8;
        for (size_t j = 0; j < 6; j++)
            for (size_t i = 0; i < n; i++) {
                memcpy(b, a, 8);
                memcpy(b + 8, &r[8 * i], 8);
                c->enc_block(b, b);
                uint64_t t = (uint64_t)n * j + i + 1;
                memcpy(a, b, 8);
                for (int k = 0; k < 8; k++) a[7 - k] ^= (unsigned char)(t >> (8 * k));
                memcpy(&r[8 * i], b + 8, 8);
            }
        out.assign((const char*)a, 8);
        out.append((const char*)r.data(), r.size());
        return 0;
    }
    size_t len = in.size();
    if (len < 16 || len % 8) return kBadLength;
    size_t n = len / 8 - 1;
    memcpy(a, in.data(), 8);
    r.assign(in.begin() + 8, in.end());
    if (pad && n == 1) {
        memcpy(b, in.data(), 16);
        c->dec_block(b, b);
        memcpy(a, b, 8);
        memcpy(r.data(), b + 8, 8);
    } else {
        for (int j = 5; j >= 0; j--)
            for (size_t i = n; i-- > 0;) {
                uint64_t t = (uint64_t)n * j + i + 1;
                for (int k = 0; k < 8; k++) a[7 - k] ^= (unsigned char)(t >> (8 * k));
                memcpy(b, a, 8);
                memcpy(b + 8, &r[8 * i], 8);
                c->dec_block(b, b);
                memcpy(a, b, 8);
                memcpy(&r[8 * i], b + 8, 8);
            }
    }
    if (pad) {
        const unsigned char* want = c->wrap_iv.size() == 4 ? (const unsigned char*)c->wrap_iv.data() : kPad;
        size_t mli = ((size_t)a[4] << 24) | ((size_t)a[5] << 16) | ((size_t)a[6] << 8) | a[7];
        if (memcmp(a, want, 4) != 0 || mli > 8 * n || mli <= 8 * (n - 1)) return kBadDecrypt;
        for (size_t i = mli; i < r.size(); i++)
            if (r[i]) return kBadDecrypt;
        out.assign((const char*)r.data(), mli);
        return 0;
    }
    const unsigned char* want = c->wrap_iv.size() == 8 ? (const unsigned char*)c->wrap_iv.data() : kDefault;
    if (memcmp(a, want, 8) != 0) return kBadDecrypt;
    out.assign((const char*)r.data(), r.size());
    return 0;
}

// cipherNew(algo, mode, encrypt, key, iv, tagLength): the key and IV lengths
// are checked by the caller.
CR_FN(n_cipher_new) {
    if (!tls::ready()) return JS_NewInt32(ctx, kBadSetup);
    std::string algo = arg_str(ctx, argc, argv, 0);
    int mode = (int)arg_i64(ctx, argc, argv, 1, 0);
    bool encrypt = JS_ToBool(ctx, ARG(2));
    std::string key = arg_bytes(ctx, argc, argv, 3), iv = arg_bytes(ctx, argc, argv, 4);
    int64_t tag_len = arg_i64(ctx, argc, argv, 5, -1);
    auto c = std::make_unique<Cipher>();
    c->mode = mode;
    c->encrypt = encrypt;
    c->key = key;
    const unsigned char* k = (const unsigned char*)key.data();
    unsigned kbits = (unsigned)key.size() * 8;
    int r = 0;
    if (algo == "aes") {
        c->bs = 16;
        if (mode == kXts) {
            r = encrypt ? mbedtls_aes_xts_setkey_enc(&c->xts, k, kbits) : mbedtls_aes_xts_setkey_dec(&c->xts, k, kbits);
        } else if (mode == kGcm) {
            r = mbedtls_gcm_setkey(&c->gcm, MBEDTLS_CIPHER_ID_AES, k, kbits);
            if (r == 0) r = mbedtls_gcm_starts(&c->gcm, encrypt ? MBEDTLS_GCM_ENCRYPT : MBEDTLS_GCM_DECRYPT,
                                               (const unsigned char*)iv.data(), iv.size());
        } else if (mode == kCcm) {
            r = mbedtls_ccm_setkey(&c->ccm, MBEDTLS_CIPHER_ID_AES, k, kbits);
        } else {
            r = mbedtls_aes_setkey_enc(&c->aenc, k, kbits);
            bool needs_dec = !encrypt && (mode == kEcb || mode == kCbc || mode == kWrap || mode == kWrapPad);
            if (r == 0 && needs_dec) r = mbedtls_aes_setkey_dec(&c->adec, k, kbits);
        }
    } else if (algo == "des-ede" || algo == "des-ede3") {
        c->aes = false;
        c->bs = 8;
        bool three = algo == "des-ede3";
        if (key.size() != (three ? 24u : 16u)) return JS_NewInt32(ctx, kBadSetup);
        r = three ? mbedtls_des3_set3key_enc(&c->denc, k) : mbedtls_des3_set2key_enc(&c->denc, k);
        if (r == 0) r = three ? mbedtls_des3_set3key_dec(&c->ddec, k) : mbedtls_des3_set2key_dec(&c->ddec, k);
    } else if (algo == "chacha20") {
        if (key.size() != 32) return JS_NewInt32(ctx, kBadSetup);
        if (mode == kStream) {
            if (iv.size() != 16) return JS_NewInt32(ctx, kBadSetup);
            // OpenSSL's IV: the block counter (little-endian), then the nonce.
            uint32_t counter = (uint32_t)(unsigned char)iv[0] | ((uint32_t)(unsigned char)iv[1] << 8) |
                               ((uint32_t)(unsigned char)iv[2] << 16) | ((uint32_t)(unsigned char)iv[3] << 24);
            r = mbedtls_chacha20_setkey(&c->cc, k);
            if (r == 0) r = mbedtls_chacha20_starts(&c->cc, (const unsigned char*)iv.data() + 4, counter);
        } else {
            if (iv.size() != 12) return JS_NewInt32(ctx, kBadSetup);
            r = mbedtls_chachapoly_setkey(&c->cp, k);
            if (r == 0) r = mbedtls_chachapoly_starts(&c->cp, (const unsigned char*)iv.data(),
                                                      encrypt ? MBEDTLS_CHACHAPOLY_ENCRYPT : MBEDTLS_CHACHAPOLY_DECRYPT);
        }
    } else {
        return JS_NewInt32(ctx, kBadSetup);
    }
    if (r != 0) return JS_NewInt32(ctx, kBadSetup);
    if (mode == kWrap || mode == kWrapPad) c->wrap_iv = iv;
    else if (mode == kCcm) c->wrap_iv = iv;   // the nonce, for the one pass
    else if (mode == kXts) memcpy(c->iv, iv.data(), iv.size() < 16 ? iv.size() : 16);
    else if (mode != kGcm && mode != kStream && mode != kChaChaPoly) memcpy(c->iv, iv.data(), iv.size() < 16 ? iv.size() : 16);
    if (tag_len > 0) c->tag_len = (size_t)tag_len;
    JSValue o = JS_NewObjectClass(ctx, g_cipher_class);
    JS_SetOpaque(o, c.release());
    return o;
}

// update(data): what comes out now, or an error (a negative number).
CR_FN(cipher_update) {
    Cipher* c = cipher_of(this_val);
    if (!c || c->finished) return JS_NewInt32(ctx, kBadState);
    std::string in = arg_bytes(ctx, argc, argv, 0), out;
    const unsigned char* ip = (const unsigned char*)in.data();
    switch (c->mode) {
    case kEcb:
    case kCbc: {
        c->buf += in;
        size_t n = c->buf.size() / c->bs * c->bs;
        // A decrypt with padding keeps its last block back for final().
        if (!c->encrypt && c->padding && n == c->buf.size() && n > 0) n -= c->bs;
        c->blocks((const unsigned char*)c->buf.data(), n, out);
        c->buf.erase(0, n);
        break;
    }
    case kCfb:
    case kCfb8:
    case kCfb1:
    case kOfb:
    case kCtr:
        out.resize(in.size());
        if (!in.empty()) c->stream(ip, in.size(), (unsigned char*)&out[0]);
        break;
    case kXts:
        if (in.empty()) break;
        if (in.size() < 16) return JS_NewInt32(ctx, kBadLength);
        out.resize(in.size());
        if (mbedtls_aes_crypt_xts(&c->xts, c->encrypt ? MBEDTLS_AES_ENCRYPT : MBEDTLS_AES_DECRYPT, in.size(), c->iv, ip,
                                  (unsigned char*)&out[0]) != 0)
            return JS_NewInt32(ctx, kBadLength);
        break;
    case kGcm: {
        out.resize(in.size());
        size_t olen = 0;
        if (mbedtls_gcm_update(&c->gcm, ip, in.size(), in.empty() ? nullptr : (unsigned char*)&out[0], out.size(),
                               &olen) != 0)
            return JS_NewInt32(ctx, kBadState);
        out.resize(olen);
        break;
    }
    case kCcm: {
        if (c->started) return JS_NewInt32(ctx, kBadState);
        c->started = true;
        if (c->ccm_length >= 0 && (size_t)c->ccm_length != in.size()) {
            // OpenSSL's update fails: an error for a cipher, the failed
            // check final() gives for a decipher (as Node's).
            if (c->encrypt) return JS_NewInt32(ctx, kBadState);
            c->ccm_failed = true;
            break;
        }
        out.resize(in.size());
        unsigned char* op = in.empty() ? nullptr : (unsigned char*)&out[0];
        const unsigned char* nonce = (const unsigned char*)c->wrap_iv.data();
        if (c->encrypt) {
            unsigned char t[16];
            if (mbedtls_ccm_encrypt_and_tag(&c->ccm, in.size(), nonce, c->wrap_iv.size(), (const unsigned char*)c->aad.data(),
                                            c->aad.size(), ip, op, t, c->tag_len) != 0)
                return JS_NewInt32(ctx, kBadState);
            c->tag.assign((const char*)t, c->tag_len);
        } else if (!c->tag_set || mbedtls_ccm_auth_decrypt(&c->ccm, in.size(), nonce, c->wrap_iv.size(),
                                                           (const unsigned char*)c->aad.data(), c->aad.size(), ip, op,
                                                           (const unsigned char*)c->tag.data(), c->tag.size()) != 0) {
            c->ccm_failed = true;   // final() says so, as Node does
            out.clear();
        }
        break;
    }
    case kWrap:
    case kWrapPad: {
        if (c->started) return JS_NewInt32(ctx, kBadState);
        c->started = true;
        int r = key_wrap(c, in, out);
        if (r != 0) return JS_NewInt32(ctx, r);
        break;
    }
    case kStream:
        out.resize(in.size());
        if (!in.empty() && mbedtls_chacha20_update(&c->cc, in.size(), ip, (unsigned char*)&out[0]) != 0)
            return JS_NewInt32(ctx, kBadState);
        break;
    case kChaChaPoly:
        out.resize(in.size());
        if (!in.empty() && mbedtls_chachapoly_update(&c->cp, in.size(), ip, (unsigned char*)&out[0]) != 0)
            return JS_NewInt32(ctx, kBadState);
        break;
    default:
        return JS_NewInt32(ctx, kBadState);
    }
    c->started = true;
    return ab(ctx, out);
}

// final(): the rest, or an error.
CR_FN(cipher_final) {
    Cipher* c = cipher_of(this_val);
    if (!c || c->finished) return JS_NewInt32(ctx, kBadState);
    c->finished = true;
    std::string out;
    switch (c->mode) {
    case kEcb:
    case kCbc:
        if (c->encrypt) {
            if (c->padding) {
                size_t p = c->bs - c->buf.size();
                c->buf.append(p, (char)p);
            } else if (!c->buf.empty()) {
                return JS_NewInt32(ctx, kWrongFinalBlock);
            }
            c->blocks((const unsigned char*)c->buf.data(), c->buf.size(), out);
        } else {
            if (!c->padding) {
                if (!c->buf.empty()) return JS_NewInt32(ctx, kWrongFinalBlock);
                break;
            }
            if (c->buf.size() != c->bs) return JS_NewInt32(ctx, kWrongFinalBlock);
            c->blocks((const unsigned char*)c->buf.data(), c->bs, out);
            unsigned p = (unsigned char)out.back();
            bool bad = p == 0 || p > c->bs;
            for (size_t i = 0; !bad && i < p; i++) bad = (unsigned char)out[out.size() - 1 - i] != p;
            if (bad || p > out.size()) return JS_NewInt32(ctx, kBadDecrypt);
            out.erase(out.size() - p);
        }
        c->buf.clear();
        break;
    case kGcm: {
        unsigned char t[16];
        size_t olen = 0;
        unsigned char rest[16];
        if (mbedtls_gcm_finish(&c->gcm, rest, sizeof rest, &olen, t, 16) != 0) return JS_NewInt32(ctx, kBadState);
        out.assign((const char*)rest, olen);
        if (c->encrypt) {
            c->tag.assign((const char*)t, c->tag_len);
        } else {
            if (!c->tag_set || c->tag.size() > 16 ||
                mbedtls_ct_memcmp(t, c->tag.data(), c->tag.size()) != 0)
                return JS_NewInt32(ctx, kAuthFailed);
        }
        break;
    }
    case kCcm:
        if (c->ccm_failed || (!c->encrypt && !c->started)) return JS_NewInt32(ctx, kAuthFailed);
        if (!c->started && c->encrypt) {   // no data at all: the tag of nothing
            unsigned char t[16];
            if (mbedtls_ccm_encrypt_and_tag(&c->ccm, 0, (const unsigned char*)c->wrap_iv.data(), c->wrap_iv.size(),
                                            (const unsigned char*)c->aad.data(), c->aad.size(), nullptr, nullptr, t,
                                            c->tag_len) != 0)
                return JS_NewInt32(ctx, kBadState);
            c->tag.assign((const char*)t, c->tag_len);
        }
        break;
    case kChaChaPoly: {
        unsigned char t[16];
        if (mbedtls_chachapoly_finish(&c->cp, t) != 0) return JS_NewInt32(ctx, kBadState);
        if (c->encrypt) {
            c->tag.assign((const char*)t, c->tag_len);
        } else if (!c->tag_set || c->tag.size() > 16 || mbedtls_ct_memcmp(t, c->tag.data(), c->tag.size()) != 0) {
            return JS_NewInt32(ctx, kAuthFailed);
        }
        break;
    }
    case kWrap:
    case kWrapPad:
        break;
    default:
        break;   // the stream modes have nothing held back
    }
    return ab(ctx, out);
}

CR_FN(cipher_set_padding) {
    Cipher* c = cipher_of(this_val);
    if (!c || c->finished) return JS_FALSE;
    c->padding = JS_ToBool(ctx, ARG(0));
    return JS_TRUE;
}

// setAAD(aad, plaintextLength): before any data.
CR_FN(cipher_set_aad) {
    Cipher* c = cipher_of(this_val);
    if (!c || c->finished) return JS_FALSE;
    std::string a = arg_bytes(ctx, argc, argv, 0);
    switch (c->mode) {
    case kGcm:
        if (c->started) return JS_FALSE;
        return JS_NewBool(ctx, mbedtls_gcm_update_ad(&c->gcm, (const unsigned char*)a.data(), a.size()) == 0);
    case kCcm:
        if (c->started) return JS_FALSE;
        c->aad += a;
        c->ccm_length = arg_i64(ctx, argc, argv, 1, -1);
        return JS_TRUE;
    case kChaChaPoly:
        if (c->started) return JS_FALSE;
        return JS_NewBool(ctx, mbedtls_chachapoly_update_aad(&c->cp, (const unsigned char*)a.data(), a.size()) == 0);
    default:
        return JS_FALSE;
    }
}

CR_FN(cipher_get_tag) {
    Cipher* c = cipher_of(this_val);
    if (!c || !c->encrypt || !c->finished || c->tag.empty()) return JS_UNDEFINED;
    return ab(ctx, c->tag);
}

CR_FN(cipher_set_tag) {
    Cipher* c = cipher_of(this_val);
    if (!c || c->encrypt || c->finished || c->tag_set) return JS_FALSE;
    c->tag = arg_bytes(ctx, argc, argv, 0);
    c->tag_set = true;
    return JS_TRUE;
}

const Method kCipherProto[] = {
    {"update", 1, cipher_update},       {"final", 0, cipher_final}, {"setPadding", 1, cipher_set_padding},
    {"setAAD", 2, cipher_set_aad},      {"getTag", 0, cipher_get_tag}, {"setTag", 1, cipher_set_tag},
};

// ── keys: RSA and EC ──

struct Pk {
    mbedtls_pk_context pk;
    bool priv = false;
    Pk() { mbedtls_pk_init(&pk); }
    ~Pk() { mbedtls_pk_free(&pk); }
    Pk(const Pk&) = delete;
    Pk& operator=(const Pk&) = delete;
    bool rsa() const { return mbedtls_pk_get_type(&pk) == MBEDTLS_PK_RSA; }
    bool ec() const { return mbedtls_pk_can_do(&pk, MBEDTLS_PK_ECKEY) != 0; }
};

void pk_finalizer(JSRuntime*, JSValue v) { delete (Pk*)JS_GetOpaque(v, g_pk_class); }
Pk* pk_of(JSValueConst v) { return (Pk*)JS_GetOpaque(v, g_pk_class); }

JSValue pk_wrap(JSContext* ctx, std::unique_ptr<Pk> k) {
    JSValue o = JS_NewObjectClass(ctx, g_pk_class);
    JS_SetOpaque(o, k.release());
    return o;
}

bool is_pem(const std::string& s) { return s.find("-----BEGIN") != std::string::npos; }

// Mbed TLS's parsers want a PEM to end in a NUL.
std::string parse_input(const std::string& s) {
    std::string z = s;
    if (is_pem(z)) z.push_back('\0');
    return z;
}

// pkParse(bytes, kind, passphrase): kind 'private', 'public' (a public key,
// or a certificate's) or 'any' (a private key without a passphrase, else a
// public one).
CR_FN(n_pk_parse) {
    if (!tls::ready()) return JS_NewInt32(ctx, -1);
    std::string data = parse_input(arg_bytes(ctx, argc, argv, 0)), kind = arg_str(ctx, argc, argv, 1);
    bool has_pw = arg_present(argc, argv, 2);
    std::string pw = arg_bytes(ctx, argc, argv, 2);
    const unsigned char* d = (const unsigned char*)data.data();
    auto k = std::make_unique<Pk>();
    int r = -1;
    if (kind == "private" || kind == "any") {
        r = mbedtls_pk_parse_key(&k->pk, d, data.size(), has_pw ? (const unsigned char*)pw.data() : nullptr,
                                 has_pw ? pw.size() : 0, rng, nullptr);
        if (r == 0) {
            k->priv = true;
            return pk_wrap(ctx, std::move(k));
        }
        if (kind == "private") return JS_NewInt32(ctx, r);
        mbedtls_pk_free(&k->pk);
        mbedtls_pk_init(&k->pk);
    }
    int first = r;
    r = mbedtls_pk_parse_public_key(&k->pk, d, data.size());
    if (r == 0) return pk_wrap(ctx, std::move(k));
    if (kind == "any" && first != MBEDTLS_ERR_PK_KEY_INVALID_FORMAT && first != MBEDTLS_ERR_PEM_NO_HEADER_FOOTER_PRESENT &&
        first != -1)
        r = first;
    return JS_NewInt32(ctx, r);
}

// info(): { type: 'rsa' | 'ec', bits, group (EC), private }
CR_FN(pk_info) {
    Pk* k = pk_of(this_val);
    if (!k) return JS_UNDEFINED;
    JSValue o = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, o, "type", JS_NewString(ctx, k->rsa() ? "rsa" : k->ec() ? "ec" : "unknown"));
    JS_SetPropertyStr(ctx, o, "bits", JS_NewInt64(ctx, (int64_t)mbedtls_pk_get_bitlen(&k->pk)));
    if (k->ec()) JS_SetPropertyStr(ctx, o, "group", JS_NewInt32(ctx, mbedtls_ecp_keypair_get_group_id(mbedtls_pk_ec(k->pk))));
    JS_SetPropertyStr(ctx, o, "private", JS_NewBool(ctx, k->priv));
    return o;
}

// der(kind): 'private' (PKCS#1 RSAPrivateKey, or SEC1 ECPrivateKey),
// 'pkcs1' (RSAPublicKey) or 'spki'.
CR_FN(pk_der) {
    Pk* k = pk_of(this_val);
    if (!k) return JS_NULL;
    std::string kind = arg_str(ctx, argc, argv, 0);
    std::vector<unsigned char> buf(16384);
    int n = -1;
    if (kind == "private") {
        if (!k->priv) return JS_NULL;
        n = mbedtls_pk_write_key_der(&k->pk, buf.data(), buf.size());
    } else if (kind == "spki") {
        n = mbedtls_pk_write_pubkey_der(&k->pk, buf.data(), buf.size());
    } else if (kind == "pkcs1" && k->rsa()) {
        unsigned char* p = buf.data() + buf.size();
        n = mbedtls_pk_write_pubkey(&p, buf.data(), &k->pk);
    }
    if (n <= 0) return JS_NULL;
    JSValue v = ab(ctx, buf.data() + buf.size() - n, (size_t)n);
    mbedtls_platform_zeroize(buf.data(), buf.size());
    return v;
}

void set_mpi(JSContext* ctx, JSValue o, const char* name, const mbedtls_mpi* x) {
    JS_SetPropertyStr(ctx, o, name, ab(ctx, mpi_bytes(x)));
}

// rsa(): n, e, and with a private key d, p, q, dp, dq, qi (big-endian).
CR_FN(pk_rsa) {
    Pk* k = pk_of(this_val);
    if (!k || !k->rsa()) return JS_UNDEFINED;
    mbedtls_rsa_context* rsa = mbedtls_pk_rsa(k->pk);
    Mpi n, p, q, d, e, dp, dq, qi;
    if (mbedtls_rsa_export(rsa, &n.v, k->priv ? &p.v : nullptr, k->priv ? &q.v : nullptr, k->priv ? &d.v : nullptr,
                           &e.v) != 0)
        return JS_UNDEFINED;
    JSValue o = JS_NewObject(ctx);
    set_mpi(ctx, o, "n", &n.v);
    set_mpi(ctx, o, "e", &e.v);
    if (k->priv && mbedtls_rsa_export_crt(rsa, &dp.v, &dq.v, &qi.v) == 0) {
        set_mpi(ctx, o, "d", &d.v);
        set_mpi(ctx, o, "p", &p.v);
        set_mpi(ctx, o, "q", &q.v);
        set_mpi(ctx, o, "dp", &dp.v);
        set_mpi(ctx, o, "dq", &dq.v);
        set_mpi(ctx, o, "qi", &qi.v);
    }
    return o;
}

// ec(): group, the public point (uncompressed) and d with a private key.
CR_FN(pk_ec) {
    Pk* k = pk_of(this_val);
    if (!k || !k->ec()) return JS_UNDEFINED;
    const mbedtls_ecp_keypair* kp = mbedtls_pk_ec(k->pk);
    unsigned char buf[2 * MBEDTLS_ECP_MAX_BYTES + 1];
    size_t olen = 0;
    if (mbedtls_ecp_write_public_key(kp, MBEDTLS_ECP_PF_UNCOMPRESSED, &olen, buf, sizeof buf) != 0) return JS_UNDEFINED;
    JSValue o = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, o, "group", JS_NewInt32(ctx, mbedtls_ecp_keypair_get_group_id(kp)));
    JS_SetPropertyStr(ctx, o, "point", ab(ctx, buf, olen));
    if (k->priv) {
        size_t dlen = 0;
        if (mbedtls_ecp_write_key_ext(kp, &dlen, buf, sizeof buf) == 0) JS_SetPropertyStr(ctx, o, "d", ab(ctx, buf, dlen));
        mbedtls_platform_zeroize(buf, sizeof buf);
    }
    return o;
}

// publicKey(): the public half, a key of its own.
CR_FN(pk_public) {
    Pk* k = pk_of(this_val);
    if (!k) return JS_NULL;
    std::vector<unsigned char> buf(16384);
    int n = mbedtls_pk_write_pubkey_der(&k->pk, buf.data(), buf.size());
    if (n <= 0) return JS_NULL;
    auto pub = std::make_unique<Pk>();
    if (mbedtls_pk_parse_public_key(&pub->pk, buf.data() + buf.size() - n, (size_t)n) != 0) return JS_NULL;
    return pk_wrap(ctx, std::move(pub));
}

// check(): 0 if the key's numbers hold together, else Mbed TLS's error.
CR_FN(pk_check) {
    Pk* k = pk_of(this_val);
    if (!k) return JS_NewInt32(ctx, -1);
    if (k->rsa()) {
        mbedtls_rsa_context* rsa = mbedtls_pk_rsa(k->pk);
        return JS_NewInt32(ctx, k->priv ? mbedtls_rsa_check_privkey(rsa) : mbedtls_rsa_check_pubkey(rsa));
    }
    if (k->ec()) {
        mbedtls_ecp_keypair* kp = mbedtls_pk_ec(k->pk);
        Mpi d;
        mbedtls_ecp_group grp;
        mbedtls_ecp_point q;
        mbedtls_ecp_group_init(&grp);
        mbedtls_ecp_point_init(&q);
        int r = mbedtls_ecp_export(kp, &grp, &d.v, &q);
        if (r == 0) r = mbedtls_ecp_check_pubkey(&grp, &q);
        if (r == 0 && k->priv) r = mbedtls_ecp_check_privkey(&grp, &d.v);
        mbedtls_ecp_group_free(&grp);
        mbedtls_ecp_point_free(&q);
        return JS_NewInt32(ctx, r);
    }
    return JS_NewInt32(ctx, -1);
}

// equals(other): the same public key (and, both private, the same private).
CR_FN(pk_equals) {
    Pk* a = pk_of(this_val);
    Pk* b = pk_of(ARG(0));
    if (!a || !b || a->priv != b->priv || mbedtls_pk_get_type(&a->pk) != mbedtls_pk_get_type(&b->pk)) return JS_FALSE;
    std::vector<unsigned char> x(16384), y(16384);
    int n = a->priv ? mbedtls_pk_write_key_der(&a->pk, x.data(), x.size())
                    : mbedtls_pk_write_pubkey_der(&a->pk, x.data(), x.size());
    int m = b->priv ? mbedtls_pk_write_key_der(&b->pk, y.data(), y.size())
                    : mbedtls_pk_write_pubkey_der(&b->pk, y.data(), y.size());
    bool same = n > 0 && n == m && memcmp(x.data() + x.size() - n, y.data() + y.size() - m, (size_t)n) == 0;
    mbedtls_platform_zeroize(x.data(), x.size());
    mbedtls_platform_zeroize(y.data(), y.size());
    return JS_NewBool(ctx, same);
}

mbedtls_md_type_t md_type_of(JSContext* ctx, int argc, JSValueConst* argv, int i) {
    const mbedtls_md_info_t* info = md_info(arg_str(ctx, argc, argv, i));
    return info ? mbedtls_md_get_type(info) : MBEDTLS_MD_NONE;
}

// sign(md, hash, scheme, saltLength): scheme 'pkcs1', 'pss' (saltLength -1
// for the most there is room for) or 'ecdsa' (DER). The signature, or Mbed
// TLS's error.
CR_FN(pk_sign) {
    Pk* k = pk_of(this_val);
    if (!k || !k->priv) return JS_NewInt32(ctx, -1);
    mbedtls_md_type_t md = md_type_of(ctx, argc, argv, 0);
    std::string hash = arg_bytes(ctx, argc, argv, 1), scheme = arg_str(ctx, argc, argv, 2);
    int64_t salt = arg_i64(ctx, argc, argv, 3, -1);
    const unsigned char* h = (const unsigned char*)hash.data();
    std::vector<unsigned char> sig(MBEDTLS_PK_SIGNATURE_MAX_SIZE > 1024 ? MBEDTLS_PK_SIGNATURE_MAX_SIZE : 1024);
    int r;
    size_t slen = 0;
    if (k->rsa()) {
        mbedtls_rsa_context* rsa = mbedtls_pk_rsa(k->pk);
        slen = mbedtls_rsa_get_len(rsa);
        if (slen > sig.size()) sig.resize(slen);
        if (scheme == "pss") {
            r = mbedtls_rsa_set_padding(rsa, MBEDTLS_RSA_PKCS_V21, md);
            if (r == 0)
                r = mbedtls_rsa_rsassa_pss_sign_ext(rsa, rng, nullptr, md, (unsigned)hash.size(), h,
                                                    salt < 0 ? MBEDTLS_RSA_SALT_LEN_ANY : (int)salt, sig.data());
        } else {
            r = mbedtls_rsa_set_padding(rsa, MBEDTLS_RSA_PKCS_V15, MBEDTLS_MD_NONE);
            if (r == 0) r = mbedtls_rsa_pkcs1_sign(rsa, rng, nullptr, md, (unsigned)hash.size(), h, sig.data());
        }
    } else if (k->ec()) {
        // The digest only picks the HMAC of the deterministic k (RFC 6979):
        // one of ours (made in JavaScript) takes SHA-256's.
        if (md == MBEDTLS_MD_NONE) md = MBEDTLS_MD_SHA256;
        r = mbedtls_ecdsa_write_signature(mbedtls_pk_ec(k->pk), md, h, hash.size(), sig.data(), sig.size(), &slen, rng,
                                          nullptr);
    } else {
        r = -1;
    }
    if (r != 0) return JS_NewInt32(ctx, r);
    return ab(ctx, sig.data(), slen);
}

// verify(md, hash, signature, scheme, saltLength): true, false, or Mbed TLS's
// error when the signature can't be read.
CR_FN(pk_verify) {
    Pk* k = pk_of(this_val);
    if (!k) return JS_FALSE;
    mbedtls_md_type_t md = md_type_of(ctx, argc, argv, 0);
    std::string hash = arg_bytes(ctx, argc, argv, 1), sig = arg_bytes(ctx, argc, argv, 2),
                scheme = arg_str(ctx, argc, argv, 3);
    int64_t salt = arg_i64(ctx, argc, argv, 4, -1);
    const unsigned char* h = (const unsigned char*)hash.data();
    const unsigned char* sp = (const unsigned char*)sig.data();
    if (k->rsa()) {
        mbedtls_rsa_context* rsa = mbedtls_pk_rsa(k->pk);
        if (sig.size() != mbedtls_rsa_get_len(rsa)) return JS_FALSE;
        if (scheme == "pss") {
            mbedtls_rsa_set_padding(rsa, MBEDTLS_RSA_PKCS_V21, md);
            return JS_NewBool(ctx, mbedtls_rsa_rsassa_pss_verify_ext(rsa, md, (unsigned)hash.size(), h, md,
                                                                     salt < 0 ? MBEDTLS_RSA_SALT_LEN_ANY : (int)salt,
                                                                     sp) == 0);
        }
        mbedtls_rsa_set_padding(rsa, MBEDTLS_RSA_PKCS_V15, MBEDTLS_MD_NONE);
        return JS_NewBool(ctx, mbedtls_rsa_pkcs1_verify(rsa, md, (unsigned)hash.size(), h, sp) == 0);
    }
    if (k->ec()) {
        int r = mbedtls_ecdsa_read_signature(mbedtls_pk_ec(k->pk), h, hash.size(), sp, sig.size());
        if (r == 0) return JS_TRUE;
        if (r == MBEDTLS_ERR_ECP_VERIFY_FAILED || r == MBEDTLS_ERR_ECP_SIG_LEN_MISMATCH) return JS_FALSE;
        return JS_NewInt32(ctx, r);
    }
    return JS_FALSE;
}

// rsaRaw(bytes, usePrivate): the bare RSA operation on a key-sized number.
CR_FN(pk_rsa_raw) {
    Pk* k = pk_of(this_val);
    if (!k || !k->rsa()) return JS_NewInt32(ctx, -1);
    mbedtls_rsa_context* rsa = mbedtls_pk_rsa(k->pk);
    std::string in = arg_bytes(ctx, argc, argv, 0);
    bool use_priv = JS_ToBool(ctx, ARG(1));
    size_t len = mbedtls_rsa_get_len(rsa);
    if (in.size() != len || (use_priv && !k->priv)) return JS_NewInt32(ctx, MBEDTLS_ERR_RSA_BAD_INPUT_DATA);
    std::string out(len, '\0');
    int r = use_priv ? mbedtls_rsa_private(rsa, rng, nullptr, (const unsigned char*)in.data(), (unsigned char*)&out[0])
                     : mbedtls_rsa_public(rsa, (const unsigned char*)in.data(), (unsigned char*)&out[0]);
    if (r != 0) return JS_NewInt32(ctx, r);
    return ab(ctx, out);
}

const Method kPkProto[] = {
    {"info", 0, pk_info},       {"der", 1, pk_der},         {"rsa", 0, pk_rsa},
    {"ec", 0, pk_ec},           {"publicKey", 0, pk_public}, {"check", 0, pk_check},
    {"equals", 1, pk_equals},   {"sign", 4, pk_sign},       {"verify", 5, pk_verify},
    {"rsaRaw", 2, pk_rsa_raw},
};

std::string prop_bytes(JSContext* ctx, JSValueConst o, const char* name, bool* has = nullptr) {
    JSValue v = JS_GetPropertyStr(ctx, o, name);
    std::string s;
    bool ok = !JS_IsUndefined(v) && !JS_IsNull(v) && bytes_of(ctx, v, s);
    JS_FreeValue(ctx, v);
    if (has) *has = ok;
    return s;
}

// pkRsa({ n, e, d?, p?, q? }): a key from its numbers; the CRT ones are
// worked out again.
CR_FN(n_pk_rsa) {
    if (!tls::ready()) return JS_NewInt32(ctx, -1);
    JSValueConst o = ARG(0);
    bool has_d = false;
    std::string n = prop_bytes(ctx, o, "n"), e = prop_bytes(ctx, o, "e"), d = prop_bytes(ctx, o, "d", &has_d),
                p = prop_bytes(ctx, o, "p"), q = prop_bytes(ctx, o, "q");
    auto k = std::make_unique<Pk>();
    int r = mbedtls_pk_setup(&k->pk, mbedtls_pk_info_from_type(MBEDTLS_PK_RSA));
    if (r) return JS_NewInt32(ctx, r);
    mbedtls_rsa_context* rsa = mbedtls_pk_rsa(k->pk);
    auto ptr = [](const std::string& s) { return s.empty() ? nullptr : (const unsigned char*)s.data(); };
    r = mbedtls_rsa_import_raw(rsa, ptr(n), n.size(), has_d ? ptr(p) : nullptr, has_d ? p.size() : 0,
                               has_d ? ptr(q) : nullptr, has_d ? q.size() : 0, has_d ? ptr(d) : nullptr,
                               has_d ? d.size() : 0, ptr(e), e.size());
    if (r == 0) r = mbedtls_rsa_complete(rsa);
    if (r == 0) r = has_d ? mbedtls_rsa_check_privkey(rsa) : mbedtls_rsa_check_pubkey(rsa);
    if (r) return JS_NewInt32(ctx, r);
    k->priv = has_d;
    return pk_wrap(ctx, std::move(k));
}

bool montgomery(mbedtls_ecp_group_id g) { return g == MBEDTLS_ECP_DP_CURVE25519 || g == MBEDTLS_ECP_DP_CURVE448; }

// pkEc(group, d, point): an EC key from d (the point worked out) or the
// point, or both (checked against each other).
CR_FN(n_pk_ec) {
    if (!tls::ready()) return JS_NewInt32(ctx, -1);
    auto g = (mbedtls_ecp_group_id)arg_i64(ctx, argc, argv, 0, 0);
    bool has_d = arg_present(argc, argv, 1), has_q = arg_present(argc, argv, 2);
    std::string d = arg_bytes(ctx, argc, argv, 1), q = arg_bytes(ctx, argc, argv, 2);
    auto k = std::make_unique<Pk>();
    int r = mbedtls_pk_setup(&k->pk, mbedtls_pk_info_from_type(MBEDTLS_PK_ECKEY));
    if (r) return JS_NewInt32(ctx, r);
    mbedtls_ecp_keypair* kp = mbedtls_pk_ec(k->pk);
    if (has_d) {
        r = mbedtls_ecp_read_key(g, kp, (const unsigned char*)d.data(), d.size());
        if (r == 0 && !has_q) r = mbedtls_ecp_keypair_calc_public(kp, rng, nullptr);
    }
    if (r == 0 && has_q) {
        mbedtls_ecp_group grp;
        mbedtls_ecp_point pt;
        mbedtls_ecp_group_init(&grp);
        mbedtls_ecp_point_init(&pt);
        r = mbedtls_ecp_group_load(&grp, g);
        if (r == 0) r = mbedtls_ecp_point_read_binary(&grp, &pt, (const unsigned char*)q.data(), q.size());
        if (r == 0) r = mbedtls_ecp_check_pubkey(&grp, &pt);
        if (r == 0) r = mbedtls_ecp_set_public_key(g, kp, &pt);
        mbedtls_ecp_group_free(&grp);
        mbedtls_ecp_point_free(&pt);
        if (r == 0 && has_d) {
            // The point must be d's.
            mbedtls_ecp_keypair pub;
            mbedtls_ecp_keypair_init(&pub);
            r = mbedtls_ecp_read_key(g, &pub, (const unsigned char*)d.data(), d.size());
            if (r == 0) r = mbedtls_ecp_keypair_calc_public(&pub, rng, nullptr);
            if (r == 0) r = mbedtls_ecp_check_pub_priv(kp, &pub, rng, nullptr);
            mbedtls_ecp_keypair_free(&pub);
        }
    }
    if (r) return JS_NewInt32(ctx, r);
    k->priv = has_d;
    return pk_wrap(ctx, std::move(k));
}

// pkGenRsa(bits, exponent)
CR_FN(n_pk_gen_rsa) {
    if (!tls::ready()) return JS_NewInt32(ctx, -1);
    int64_t bits = arg_i64(ctx, argc, argv, 0, 2048), e = arg_i64(ctx, argc, argv, 1, 65537);
    auto k = std::make_unique<Pk>();
    int r = mbedtls_pk_setup(&k->pk, mbedtls_pk_info_from_type(MBEDTLS_PK_RSA));
    if (r == 0) r = mbedtls_rsa_gen_key(mbedtls_pk_rsa(k->pk), rng, nullptr, (unsigned)bits, (int)e);
    if (r) return JS_NewInt32(ctx, r);
    k->priv = true;
    return pk_wrap(ctx, std::move(k));
}

// pkGenEc(group)
CR_FN(n_pk_gen_ec) {
    if (!tls::ready()) return JS_NewInt32(ctx, -1);
    auto g = (mbedtls_ecp_group_id)arg_i64(ctx, argc, argv, 0, 0);
    auto k = std::make_unique<Pk>();
    int r = mbedtls_pk_setup(&k->pk, mbedtls_pk_info_from_type(MBEDTLS_PK_ECKEY));
    if (r == 0) r = mbedtls_ecp_gen_key(g, mbedtls_pk_ec(k->pk), rng, nullptr);
    if (r) return JS_NewInt32(ctx, r);
    k->priv = true;
    return pk_wrap(ctx, std::move(k));
}

// ── points and big numbers ──

// ecMul(group, scalar, point): scalar × point (the generator if no point),
// written uncompressed; X25519 and X448 take and give little-endian
// u-coordinates, the scalar clamped as RFC 7748 says.
CR_FN(n_ec_mul) {
    if (!tls::ready()) return JS_NewInt32(ctx, -1);
    auto g = (mbedtls_ecp_group_id)arg_i64(ctx, argc, argv, 0, 0);
    std::string sc = arg_bytes(ctx, argc, argv, 1), pt = arg_bytes(ctx, argc, argv, 2);
    bool has_pt = arg_present(argc, argv, 2);
    mbedtls_ecp_group grp;
    mbedtls_ecp_point P, R;
    Mpi m;
    mbedtls_ecp_group_init(&grp);
    mbedtls_ecp_point_init(&P);
    mbedtls_ecp_point_init(&R);
    int r = mbedtls_ecp_group_load(&grp, g);
    if (r == 0) {
        if (montgomery(g)) {
            std::string c = sc;
            if (g == MBEDTLS_ECP_DP_CURVE25519 && c.size() == 32) {
                c[0] &= (char)248;
                c[31] = (char)((c[31] & 127) | 64);
            } else if (g == MBEDTLS_ECP_DP_CURVE448 && c.size() == 56) {
                c[0] &= (char)252;
                c[55] |= (char)128;
            } else {
                r = MBEDTLS_ERR_ECP_INVALID_KEY;
            }
            if (r == 0) r = mbedtls_mpi_read_binary_le(&m.v, (const unsigned char*)c.data(), c.size());
            mbedtls_platform_zeroize(&c[0], c.size());
        } else {
            r = m.read(sc);
            if (r == 0) r = mbedtls_ecp_check_privkey(&grp, &m.v);
        }
    }
    if (r == 0) {
        if (has_pt) {
            r = mbedtls_ecp_point_read_binary(&grp, &P, (const unsigned char*)pt.data(), pt.size());
            if (r == 0) r = mbedtls_ecp_check_pubkey(&grp, &P);
            if (r == 0) r = mbedtls_ecp_mul(&grp, &R, &m.v, &P, rng, nullptr);
        } else {
            r = mbedtls_ecp_mul(&grp, &R, &m.v, &grp.G, rng, nullptr);
        }
    }
    unsigned char out[2 * MBEDTLS_ECP_MAX_BYTES + 1];
    size_t olen = 0;
    if (r == 0) r = mbedtls_ecp_point_write_binary(&grp, &R, MBEDTLS_ECP_PF_UNCOMPRESSED, &olen, out, sizeof out);
    mbedtls_ecp_group_free(&grp);
    mbedtls_ecp_point_free(&P);
    mbedtls_ecp_point_free(&R);
    if (r) return JS_NewInt32(ctx, r);
    return ab(ctx, out, olen);
}

// ecPoint(group, point, compressed): the point, checked and written again.
CR_FN(n_ec_point) {
    auto g = (mbedtls_ecp_group_id)arg_i64(ctx, argc, argv, 0, 0);
    std::string pt = arg_bytes(ctx, argc, argv, 1);
    bool compressed = JS_ToBool(ctx, ARG(2));
    mbedtls_ecp_group grp;
    mbedtls_ecp_point P;
    mbedtls_ecp_group_init(&grp);
    mbedtls_ecp_point_init(&P);
    int r = mbedtls_ecp_group_load(&grp, g);
    if (r == 0) r = mbedtls_ecp_point_read_binary(&grp, &P, (const unsigned char*)pt.data(), pt.size());
    if (r == 0) r = mbedtls_ecp_check_pubkey(&grp, &P);
    unsigned char out[2 * MBEDTLS_ECP_MAX_BYTES + 1];
    size_t olen = 0;
    if (r == 0)
        r = mbedtls_ecp_point_write_binary(&grp, &P, compressed ? MBEDTLS_ECP_PF_COMPRESSED : MBEDTLS_ECP_PF_UNCOMPRESSED,
                                           &olen, out, sizeof out);
    mbedtls_ecp_group_free(&grp);
    mbedtls_ecp_point_free(&P);
    if (r) return JS_NewInt32(ctx, r);
    return ab(ctx, out, olen);
}

// bnModExp(base, exponent, modulus): base^exponent mod modulus (an odd one).
CR_FN(n_bn_mod_exp) {
    Mpi b, e, m, x;
    int r = b.read(arg_bytes(ctx, argc, argv, 0));
    if (r == 0) r = e.read(arg_bytes(ctx, argc, argv, 1));
    if (r == 0) r = m.read(arg_bytes(ctx, argc, argv, 2));
    if (r == 0) r = mbedtls_mpi_exp_mod(&x.v, &b.v, &e.v, &m.v, nullptr);
    if (r) return JS_NewInt32(ctx, r);
    return ab(ctx, mpi_bytes(&x.v));
}

// bnIsPrime(n, rounds): Miller-Rabin.
CR_FN(n_bn_is_prime) {
    if (!tls::ready()) return JS_FALSE;
    Mpi n;
    if (n.read(arg_bytes(ctx, argc, argv, 0)) != 0) return JS_FALSE;
    int64_t rounds = arg_i64(ctx, argc, argv, 1, 0);
    if (rounds <= 0) rounds = mbedtls_mpi_bitlen(&n.v) >= 1300 ? 2 : mbedtls_mpi_bitlen(&n.v) >= 850 ? 3 : 12;
    return JS_NewBool(ctx, mbedtls_mpi_is_prime_ext(&n.v, (int)rounds, rng, nullptr) == 0);
}

// bnGenPrime(bits, safe): a random prime of that many bits; a safe one is
// (p-1)/2 prime too.
CR_FN(n_bn_gen_prime) {
    if (!tls::ready()) return JS_NewInt32(ctx, -1);
    int64_t bits = arg_i64(ctx, argc, argv, 0, 0);
    bool safe = JS_ToBool(ctx, ARG(1));
    Mpi x;
    int r = mbedtls_mpi_gen_prime(&x.v, (size_t)bits, safe ? MBEDTLS_MPI_GEN_PRIME_FLAG_DH : 0, rng, nullptr);
    if (r) return JS_NewInt32(ctx, r);
    return ab(ctx, mpi_bytes(&x.v));
}

// ── registration ──

bool classes_ready(JSContext* ctx) {
    std::call_once(g_class_once, [] {
        JS_NewClassID(&g_md_class);
        JS_NewClassID(&g_cipher_class);
        JS_NewClassID(&g_pk_class);
    });
    JSRuntime* rt = JS_GetRuntime(ctx);
    if (JS_IsRegisteredClass(rt, g_pk_class)) return true;
    JSClassDef md = {"CryptoDigest", md_finalizer, nullptr, nullptr, nullptr};
    JSClassDef ci = {"CryptoCipher", cipher_finalizer, nullptr, nullptr, nullptr};
    JSClassDef pk = {"CryptoKey", pk_finalizer, nullptr, nullptr, nullptr};
    return JS_NewClass(rt, g_md_class, &md) == 0 && JS_NewClass(rt, g_cipher_class, &ci) == 0 &&
           JS_NewClass(rt, g_pk_class, &pk) == 0;
}

const Method kFunctions[] = {
    {"mdNew", 1, n_md_new},         {"hmacNew", 2, n_hmac_new},     {"pbkdf2", 5, n_pbkdf2},
    {"hkdf", 5, n_hkdf},            {"cipherNew", 6, n_cipher_new}, {"pkParse", 3, n_pk_parse},
    {"pkRsa", 1, n_pk_rsa},         {"pkEc", 3, n_pk_ec},           {"pkGenRsa", 2, n_pk_gen_rsa},
    {"pkGenEc", 1, n_pk_gen_ec},    {"ecMul", 3, n_ec_mul},         {"ecPoint", 3, n_ec_point},
    {"bnModExp", 3, n_bn_mod_exp},  {"bnIsPrime", 2, n_bn_is_prime}, {"bnGenPrime", 2, n_bn_gen_prime},
};

}  // namespace

// Adds crypto's natives (the list at the top of this file) to `nx`.
void register_crypto(JSContext* ctx, JSValue nx) {
    if (!classes_ready(ctx)) return;
    set_proto(ctx, g_md_class, kMdProto, sizeof kMdProto / sizeof kMdProto[0]);
    set_proto(ctx, g_cipher_class, kCipherProto, sizeof kCipherProto / sizeof kCipherProto[0]);
    set_proto(ctx, g_pk_class, kPkProto, sizeof kPkProto / sizeof kPkProto[0]);
    for (auto& f : kFunctions) JS_SetPropertyStr(ctx, nx, f.name, JS_NewCFunction(ctx, f.fn, f.name, f.len));
}

}  // namespace oc::nxsh
