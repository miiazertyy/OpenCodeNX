/* OpenCodeNX's additions to libssh2's Mbed TLS backend, compiled as the end
 * of mbedtls.c (so in crypto.c). The same license as libssh2 (COPYING,
 * BSD-3-Clause).
 *
 * - aes128-gcm@openssh.com and aes256-gcm@openssh.com (RFC 5647 as OpenSSH
 *   does it: the packet length is the additional data, the invocation counter
 *   goes up by one a packet) on Mbed TLS's cipher layer, and CBC that works
 *   (the backend set the direction backwards and left PKCS#7 padding on).
 * - ssh-ed25519 keys and signatures and curve25519-sha256 key exchange, on
 *   TweetNaCl (src/third_party/tweetnacl).
 * - Private keys in OpenSSH's own format (what ssh-keygen writes, encrypted
 *   or not) for RSA as well as ECDSA and Ed25519, Ed25519 keys in PKCS#8 PEM,
 *   and the public key of any private key, which the backend only worked
 *   out for RSA keys in PEM (and wrote wrongly).
 * - Key files read with stdio: Mbed TLS is built without its file functions.
 */

#ifdef LIBSSH2_CRYPTO_C /* Compiled through mbedtls.c */

#include "../../tweetnacl/tweetnacl.h"
#include <mbedtls/pem.h>
#include <stdio.h>

/*******************************************************************/
/* TweetNaCl's randomness: Mbed TLS's generator, or a given seed (a key made
   from a seed, so that a key pair comes from its 32-byte private half). */

#if defined(__GNUC__)
static __thread const unsigned char *oc_nacl_seed;
#else
static const unsigned char *oc_nacl_seed;
#endif

void oc_nacl_randombytes(unsigned char *buf, unsigned long long n);
void
oc_nacl_randombytes(unsigned char *buf, unsigned long long n)
{
    if(oc_nacl_seed) {
        memcpy(buf, oc_nacl_seed, (size_t)n);
        return;
    }
    _libssh2_mbedtls_random(buf, (size_t)n);
}

/* The Ed25519 public key of a 32-byte private key (for ssh-keygen). */
int oc_ed25519_public_key(const unsigned char seed[32],
                          unsigned char pub[32]);
int
oc_ed25519_public_key(const unsigned char seed[32], unsigned char pub[32])
{
    unsigned char sk[64];
    oc_nacl_seed = seed;
    crypto_sign_keypair(pub, sk);
    oc_nacl_seed = NULL;
    _libssh2_explicit_zero(sk, sizeof(sk));
    return 0;
}

/* An Ed25519 signature of msg with a 32-byte private key (for ssh-keygen -Y
   and tests): sig gets 64 bytes. */
int oc_ed25519_sign(const unsigned char seed[32], const unsigned char *msg,
                    size_t msg_len, unsigned char sig[64]);
int
oc_ed25519_sign(const unsigned char seed[32], const unsigned char *msg,
                size_t msg_len, unsigned char sig[64])
{
    unsigned char pub[32], sk[64];
    unsigned long long smlen = 0;
    unsigned char *sm = mbedtls_calloc(1, msg_len + 64);
    if(!sm)
        return -1;
    oc_nacl_seed = seed;
    crypto_sign_keypair(pub, sk);
    oc_nacl_seed = NULL;
    crypto_sign(sm, &smlen, msg, msg_len, sk);
    memcpy(sig, sm, 64);
    _libssh2_explicit_zero(sk, sizeof(sk));
    mbedtls_free(sm);
    return 0;
}

/*******************************************************************/
/* Ciphers. In GCM mode the context's iv field, which Mbed TLS leaves alone
   then, keeps the nonce of the next packet. */

static int
oc_is_gcm(mbedtls_cipher_type_t type)
{
    return type == MBEDTLS_CIPHER_AES_128_GCM ||
           type == MBEDTLS_CIPHER_AES_256_GCM;
}

int
_libssh2_oc_cipher_init(_libssh2_cipher_ctx *ctx,
                        _libssh2_cipher_type(type),
                        unsigned char *iv,
                        unsigned char *secret,
                        int encrypt)
{
    const mbedtls_cipher_info_t *info = mbedtls_cipher_info_from_type(type);

    mbedtls_cipher_init(ctx);
    if(!info || mbedtls_cipher_setup(ctx, info) ||
       mbedtls_cipher_setkey(ctx, secret,
                             (int)mbedtls_cipher_info_get_key_bitlen(info),
                             encrypt ? MBEDTLS_ENCRYPT : MBEDTLS_DECRYPT))
        goto fail;
    if(oc_is_gcm(type)) {
        memcpy(ctx->MBEDTLS_PRIVATE(iv), iv, 12);
        ctx->MBEDTLS_PRIVATE(iv_size) = 12;
        return 0;
    }
#if defined(MBEDTLS_CIPHER_MODE_WITH_PADDING)
    if(mbedtls_cipher_info_get_mode(info) == MBEDTLS_MODE_CBC &&
       mbedtls_cipher_set_padding_mode(ctx, MBEDTLS_PADDING_NONE))
        goto fail;
#endif
    if(mbedtls_cipher_set_iv(ctx, iv, mbedtls_cipher_info_get_iv_size(info)))
        goto fail;
    return 0;

fail:
    mbedtls_cipher_free(ctx);
    return -1;
}

int
_libssh2_oc_cipher_crypt(_libssh2_cipher_ctx *ctx,
                         _libssh2_cipher_type(type),
                         int encrypt,
                         unsigned char *block,
                         size_t blocklen, int firstlast)
{
    size_t aadlen, taglen, cryptlen, olen = 0;
    int i;

    if(!oc_is_gcm(type)) {
        /* Whole blocks go through at once (no padding), in place. */
        if(mbedtls_cipher_update(ctx, block, blocklen, block, &olen) ||
           olen != blocklen)
            return -1;
        return 0;
    }

    aadlen = IS_FIRST(firstlast) ? 4 : 0;
    taglen = IS_LAST(firstlast) ? 16 : 0;
    if(blocklen < aadlen + taglen)
        return -1;
    cryptlen = blocklen - aadlen - taglen;

    if(IS_FIRST(firstlast)) {
        unsigned char *nonce = ctx->MBEDTLS_PRIVATE(iv);
        if(mbedtls_cipher_set_iv(ctx, nonce, 12) ||
           mbedtls_cipher_update_ad(ctx, block, 4))
            return -1;
        /* The 64-bit invocation counter, big-endian, after 4 fixed bytes. */
        for(i = 11; i >= 4; i--)
            if(++nonce[i])
                break;
    }
    if(cryptlen &&
       (mbedtls_cipher_update(ctx, block + aadlen, cryptlen, block + aadlen,
                              &olen) || olen != cryptlen))
        return -1;
    if(IS_LAST(firstlast)) {
        unsigned char *tag = block + blocklen - 16;
        if(encrypt)
            return mbedtls_cipher_write_tag(ctx, tag, 16) ? -1 : 0;
        return mbedtls_cipher_check_tag(ctx, tag, 16) ? -1 : 0;
    }
    return 0;
}

/*******************************************************************/
/* Ed25519 and curve25519 */

void
_libssh2_oc_ed25519_free(libssh2_ed25519_ctx *ctx)
{
    if(ctx) {
        _libssh2_explicit_zero(ctx, sizeof(*ctx));
        mbedtls_free(ctx);
    }
}

static libssh2_ed25519_ctx *
oc_ed25519_from_seed(const unsigned char seed[32])
{
    libssh2_ed25519_ctx *ctx = mbedtls_calloc(1, sizeof(*ctx));
    if(!ctx)
        return NULL;
    oc_nacl_seed = seed;
    crypto_sign_keypair(ctx->pub, ctx->priv);
    oc_nacl_seed = NULL;
    ctx->has_priv = 1;
    return ctx;
}

int
_libssh2_curve25519_new(LIBSSH2_SESSION *session, uint8_t **out_public_key,
                        uint8_t **out_private_key)
{
    unsigned char priv[32], pub[32];

    if(_libssh2_mbedtls_random(priv, sizeof(priv)))
        return -1;
    crypto_scalarmult_base(pub, priv);

    if(out_private_key) {
        *out_private_key = LIBSSH2_ALLOC(session, 32);
        if(!*out_private_key)
            goto fail;
        memcpy(*out_private_key, priv, 32);
    }
    if(out_public_key) {
        *out_public_key = LIBSSH2_ALLOC(session, 32);
        if(!*out_public_key) {
            if(out_private_key) {
                _libssh2_explicit_zero(*out_private_key, 32);
                LIBSSH2_FREE(session, *out_private_key);
                *out_private_key = NULL;
            }
            goto fail;
        }
        memcpy(*out_public_key, pub, 32);
    }
    _libssh2_explicit_zero(priv, sizeof(priv));
    return 0;

fail:
    _libssh2_explicit_zero(priv, sizeof(priv));
    return -1;
}

int
_libssh2_curve25519_gen_k(_libssh2_bn **k,
                          uint8_t private_key[LIBSSH2_ED25519_KEY_LEN],
                          uint8_t server_public_key[LIBSSH2_ED25519_KEY_LEN])
{
    unsigned char shared[32], any = 0;
    int i, rc;

    if(!k || !*k)
        return -1;
    crypto_scalarmult(shared, private_key, server_public_key);
    /* A point of small order gives zero, which OpenSSL (and OpenSSH)
       refuse. */
    for(i = 0; i < 32; i++)
        any |= shared[i];
    if(!any)
        return -1;
    rc = mbedtls_mpi_read_binary(*k, shared, sizeof(shared)) ? -1 : 0;
    _libssh2_explicit_zero(shared, sizeof(shared));
    return rc;
}

int
_libssh2_ed25519_new_public(libssh2_ed25519_ctx **ed_ctx,
                            LIBSSH2_SESSION *session,
                            const unsigned char *raw_pub_key,
                            const size_t key_len)
{
    libssh2_ed25519_ctx *ctx;

    if(key_len != LIBSSH2_ED25519_KEY_LEN)
        return _libssh2_error(session, LIBSSH2_ERROR_PROTO,
                              "Invalid ED25519 public key length");
    ctx = mbedtls_calloc(1, sizeof(*ctx));
    if(!ctx)
        return _libssh2_error(session, LIBSSH2_ERROR_ALLOC,
                              "Unable to allocate an ED25519 key");
    memcpy(ctx->pub, raw_pub_key, LIBSSH2_ED25519_KEY_LEN);
    *ed_ctx = ctx;
    return 0;
}

int
_libssh2_ed25519_verify(libssh2_ed25519_ctx *ctx, const uint8_t *s,
                        size_t s_len, const uint8_t *m, size_t m_len)
{
    /* The group's order, little-endian: S must be below it (RFC 8032). */
    static const unsigned char order[32] = {
        0xed, 0xd3, 0xf5, 0x5c, 0x1a, 0x63, 0x12, 0x58,
        0xd6, 0x9c, 0xf7, 0xa2, 0xde, 0xf9, 0xde, 0x14,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x10
    };
    unsigned char *sm, *out;
    unsigned long long out_len = 0;
    int i, rc;

    if(!ctx || s_len != LIBSSH2_ED25519_SIG_LEN)
        return -1;
    for(i = 31; i >= 0; i--) {
        if(s[32 + i] < order[i])
            break;
        if(s[32 + i] > order[i] || i == 0)
            return -1;
    }
    sm = mbedtls_calloc(1, m_len + 64);
    out = mbedtls_calloc(1, m_len + 64);
    if(!sm || !out) {
        mbedtls_free(sm);
        mbedtls_free(out);
        return -1;
    }
    memcpy(sm, s, 64);
    if(m_len)
        memcpy(sm + 64, m, m_len);
    rc = crypto_sign_open(out, &out_len, sm, m_len + 64, ctx->pub) ? -1 : 0;
    mbedtls_free(sm);
    mbedtls_free(out);
    return rc;
}

int
_libssh2_ed25519_sign(libssh2_ed25519_ctx *ctx, LIBSSH2_SESSION *session,
                      uint8_t **out_sig, size_t *out_sig_len,
                      const uint8_t *message, size_t message_len)
{
    unsigned char *sm, *sig;
    unsigned long long smlen = 0;

    *out_sig = NULL;
    *out_sig_len = 0;
    if(!ctx || !ctx->has_priv)
        return -1;
    sm = mbedtls_calloc(1, message_len + 64);
    if(!sm)
        return -1;
    crypto_sign(sm, &smlen, message, message_len, ctx->priv);
    sig = LIBSSH2_ALLOC(session, LIBSSH2_ED25519_SIG_LEN);
    if(!sig) {
        mbedtls_free(sm);
        return -1;
    }
    memcpy(sig, sm, LIBSSH2_ED25519_SIG_LEN);
    mbedtls_free(sm);
    *out_sig = sig;
    *out_sig_len = LIBSSH2_ED25519_SIG_LEN;
    return 0;
}

/*******************************************************************/
/* Key files */

#define OC_OPENSSH_BEGIN "-----BEGIN OPENSSH PRIVATE KEY-----"

static int
oc_has(const char *data, size_t len, const char *what)
{
    size_t n = strlen(what), i;
    for(i = 0; i + n <= len; i++)
        if(data[i] == what[0] && memcmp(data + i, what, n) == 0)
            return 1;
    return 0;
}

/* The whole of a file, NUL-terminated (the length leaves the NUL out). */
static int
oc_read_file(LIBSSH2_SESSION *session, const char *filename,
             char **data, size_t *len)
{
    FILE *fp = fopen(filename, "rb");
    char *buf = NULL, *tmp;
    size_t n = 0, cap = 0, got;

    *data = NULL;
    *len = 0;
    if(!fp)
        return _libssh2_error(session, LIBSSH2_ERROR_FILE,
                              "Unable to open private key file");
    for(;;) {
        if(cap - n < 4096) {
            cap = cap ? cap * 2 : 8192;
            tmp = mbedtls_calloc(1, cap + 1);
            if(!tmp) {
                fclose(fp);
                if(buf) {
                    _libssh2_explicit_zero(buf, n);
                    mbedtls_free(buf);
                }
                return _libssh2_error(session, LIBSSH2_ERROR_ALLOC,
                                      "Unable to read private key file");
            }
            if(buf) {
                memcpy(tmp, buf, n);
                _libssh2_explicit_zero(buf, n);
                mbedtls_free(buf);
            }
            buf = tmp;
        }
        got = fread(buf + n, 1, cap - n, fp);
        n += got;
        if(got == 0)
            break;
    }
    fclose(fp);
    buf[n] = '\0';
    *data = buf;
    *len = n;
    return 0;
}

static void
oc_free_file(char *data, size_t len)
{
    if(data) {
        _libssh2_explicit_zero(data, len);
        mbedtls_free(data);
    }
}

/* An OpenSSH private key, decrypted: *decrypted is left after the key type,
   which *type gets (not NUL-terminated: *type_len). */
static int
oc_openssh_open(LIBSSH2_SESSION *session, const char *data, size_t len,
                const unsigned char *passphrase,
                struct string_buf **decrypted,
                unsigned char **type, size_t *type_len)
{
    int rc;

    *decrypted = NULL;
    rc = _libssh2_openssh_pem_parse_memory(session, passphrase, data, len,
                                           decrypted);
    if(rc)
        return rc;
    if(_libssh2_get_string(*decrypted, type, type_len)) {
        _libssh2_string_buf_free(session, *decrypted);
        *decrypted = NULL;
        return _libssh2_error(session, LIBSSH2_ERROR_PROTO,
                              "Public key type in decrypted key data "
                              "not found");
    }
    return 0;
}

static int
oc_type_is(const unsigned char *type, size_t type_len, const char *name)
{
    return type_len == strlen(name) && memcmp(type, name, type_len) == 0;
}

/* The comment and the padding (1, 2, 3...) after an OpenSSH key's fields. */
static int
oc_openssh_tail(LIBSSH2_SESSION *session, struct string_buf *decrypted)
{
    unsigned char *comment;
    size_t comment_len;
    unsigned char i = 1;

    if(_libssh2_get_string(decrypted, &comment, &comment_len))
        return _libssh2_error(session, LIBSSH2_ERROR_PROTO,
                              "Unable to read comment");
    while(decrypted->dataptr < decrypted->data + decrypted->len) {
        if(*decrypted->dataptr != i)
            return _libssh2_error(session, LIBSSH2_ERROR_PROTO,
                                  "Wrong padding");
        i++;
        decrypted->dataptr++;
    }
    return 0;
}

static libssh2_rsa_ctx *
oc_rsa_from_openssh(LIBSSH2_SESSION *session, struct string_buf *decrypted)
{
    unsigned char *n, *e, *d, *iqmp, *p, *q;
    size_t nlen, elen, dlen, iqmplen, plen, qlen;
    libssh2_rsa_ctx *rsa;

    if(_libssh2_get_bignum_bytes(decrypted, &n, &nlen) ||
       _libssh2_get_bignum_bytes(decrypted, &e, &elen) ||
       _libssh2_get_bignum_bytes(decrypted, &d, &dlen) ||
       _libssh2_get_bignum_bytes(decrypted, &iqmp, &iqmplen) ||
       _libssh2_get_bignum_bytes(decrypted, &p, &plen) ||
       _libssh2_get_bignum_bytes(decrypted, &q, &qlen)) {
        _libssh2_error(session, LIBSSH2_ERROR_PROTO,
                       "Invalid RSA private key");
        return NULL;
    }
    (void)iqmp;
    (void)iqmplen;
    if(oc_openssh_tail(session, decrypted))
        return NULL;

    rsa = mbedtls_calloc(1, sizeof(*rsa));
    if(!rsa)
        return NULL;
    mbedtls_rsa_init(rsa);
    if(mbedtls_rsa_import_raw(rsa, n, nlen, p, plen, q, qlen, d, dlen,
                              e, elen) ||
       mbedtls_rsa_complete(rsa) || mbedtls_rsa_check_privkey(rsa)) {
        _libssh2_mbedtls_rsa_free(rsa);
        _libssh2_error(session, LIBSSH2_ERROR_PROTO,
                       "Invalid RSA private key");
        return NULL;
    }
    return rsa;
}

static libssh2_ecdsa_ctx *
oc_ecdsa_from_openssh(LIBSSH2_SESSION *session, libssh2_curve_type curve,
                      struct string_buf *decrypted)
{
    unsigned char *name, *point, *exponent;
    size_t name_len, point_len, exponent_len;
    libssh2_ecdsa_ctx *ctx;

    if(_libssh2_get_string(decrypted, &name, &name_len) ||
       _libssh2_get_string(decrypted, &point, &point_len) ||
       _libssh2_get_bignum_bytes(decrypted, &exponent, &exponent_len)) {
        _libssh2_error(session, LIBSSH2_ERROR_PROTO,
                       "Invalid ECDSA private key");
        return NULL;
    }
    if(oc_openssh_tail(session, decrypted))
        return NULL;

    ctx = mbedtls_calloc(1, sizeof(*ctx));
    if(!ctx)
        return NULL;
    mbedtls_ecdsa_init(ctx);
    if(mbedtls_ecp_group_load(&ctx->MBEDTLS_PRIVATE(grp),
                              (mbedtls_ecp_group_id)curve) ||
       mbedtls_mpi_read_binary(&ctx->MBEDTLS_PRIVATE(d), exponent,
                               exponent_len) ||
       mbedtls_ecp_check_privkey(&ctx->MBEDTLS_PRIVATE(grp),
                                 &ctx->MBEDTLS_PRIVATE(d)) ||
       mbedtls_ecp_point_read_binary(&ctx->MBEDTLS_PRIVATE(grp),
                                     &ctx->MBEDTLS_PRIVATE(Q),
                                     point, point_len) ||
       mbedtls_ecp_check_pub_priv(ctx, ctx, mbedtls_ctr_drbg_random,
                                  &_libssh2_mbedtls_ctr_drbg)) {
        mbedtls_ecdsa_free(ctx);
        mbedtls_free(ctx);
        _libssh2_error(session, LIBSSH2_ERROR_PROTO,
                       "Invalid ECDSA private key");
        return NULL;
    }
    return ctx;
}

static libssh2_ed25519_ctx *
oc_ed25519_from_openssh(LIBSSH2_SESSION *session,
                        struct string_buf *decrypted)
{
    unsigned char *pub, *priv;
    size_t pub_len, priv_len;
    libssh2_ed25519_ctx *ctx;

    if(_libssh2_get_string(decrypted, &pub, &pub_len) ||
       pub_len != LIBSSH2_ED25519_KEY_LEN ||
       _libssh2_get_string(decrypted, &priv, &priv_len) ||
       priv_len != LIBSSH2_ED25519_PRIVATE_KEY_LEN) {
        _libssh2_error(session, LIBSSH2_ERROR_PROTO,
                       "Invalid ED25519 private key");
        return NULL;
    }
    if(oc_openssh_tail(session, decrypted))
        return NULL;
    ctx = oc_ed25519_from_seed(priv);
    if(ctx && memcmp(ctx->pub, pub, 32) != 0) {
        _libssh2_oc_ed25519_free(ctx);
        _libssh2_error(session, LIBSSH2_ERROR_PROTO,
                       "ED25519 public key does not match the private key");
        return NULL;
    }
    return ctx;
}

/* An Ed25519 key in PKCS#8 PEM ("BEGIN PRIVATE KEY", as OpenSSL writes it):
   0 and the context, or -1 if it is not one. */
static int
oc_ed25519_from_pkcs8(const char *data, size_t len,
                      libssh2_ed25519_ctx **out)
{
    static const unsigned char prefix[16] = {
        0x30, 0x2e, 0x02, 0x01, 0x00, 0x30, 0x05, 0x06,
        0x03, 0x2b, 0x65, 0x70, 0x04, 0x22, 0x04, 0x20
    };
    mbedtls_pem_context pem;
    size_t used = 0, der_len = 0;
    const unsigned char *der;
    char *copy;
    int rc = -1;

    *out = NULL;
    if(!oc_has(data, len, "-----BEGIN PRIVATE KEY-----"))
        return -1;
    copy = mbedtls_calloc(1, len + 1);
    if(!copy)
        return -1;
    memcpy(copy, data, len);
    mbedtls_pem_init(&pem);
    if(mbedtls_pem_read_buffer(&pem, "-----BEGIN PRIVATE KEY-----",
                               "-----END PRIVATE KEY-----",
                               (const unsigned char *)copy, NULL, 0,
                               &used) == 0) {
        der = mbedtls_pem_get_buffer(&pem, &der_len);
        if(der_len == 48 && memcmp(der, prefix, 16) == 0) {
            *out = oc_ed25519_from_seed(der + 16);
            rc = *out ? 0 : -1;
        }
    }
    mbedtls_pem_free(&pem);
    oc_free_file(copy, len);
    return rc;
}

int
_libssh2_ed25519_new_private_frommemory(libssh2_ed25519_ctx **ed_ctx,
                                        LIBSSH2_SESSION *session,
                                        const char *filedata,
                                        size_t filedata_len,
                                        unsigned const char *passphrase)
{
    struct string_buf *decrypted = NULL;
    unsigned char *type;
    size_t type_len;
    int rc;

    *ed_ctx = NULL;
    if(oc_ed25519_from_pkcs8(filedata, filedata_len, ed_ctx) == 0)
        return 0;
    rc = oc_openssh_open(session, filedata, filedata_len, passphrase,
                         &decrypted, &type, &type_len);
    if(rc)
        return rc;
    if(oc_type_is(type, type_len, "ssh-ed25519"))
        *ed_ctx = oc_ed25519_from_openssh(session, decrypted);
    else
        _libssh2_error(session, LIBSSH2_ERROR_PROTO,
                       "Private key is not an ED25519 key");
    _libssh2_string_buf_free(session, decrypted);
    return *ed_ctx ? 0 : -1;
}

int
_libssh2_ed25519_new_private(libssh2_ed25519_ctx **ed_ctx,
                             LIBSSH2_SESSION *session,
                             const char *filename, const uint8_t *passphrase)
{
    char *data;
    size_t len;
    int rc = oc_read_file(session, filename, &data, &len);
    if(rc)
        return rc;
    rc = _libssh2_ed25519_new_private_frommemory(ed_ctx, session, data, len,
                                                 passphrase);
    oc_free_file(data, len);
    return rc;
}

int
_libssh2_ed25519_new_private_sk(libssh2_ed25519_ctx **ed_ctx,
                                unsigned char *flags,
                                const char **application,
                                const unsigned char **key_handle,
                                size_t *handle_len,
                                LIBSSH2_SESSION *session,
                                const char *filename,
                                const uint8_t *passphrase)
{
    (void)ed_ctx;
    (void)flags;
    (void)application;
    (void)key_handle;
    (void)handle_len;
    (void)filename;
    (void)passphrase;
    return _libssh2_error(session, LIBSSH2_ERROR_FILE,
                          "Security keys are not supported");
}

int
_libssh2_ed25519_new_private_frommemory_sk(libssh2_ed25519_ctx **ed_ctx,
                                           unsigned char *flags,
                                           const char **application,
                                           const unsigned char **key_handle,
                                           size_t *handle_len,
                                           LIBSSH2_SESSION *session,
                                           const char *filedata,
                                           size_t filedata_len,
                                           unsigned const char *passphrase)
{
    (void)ed_ctx;
    (void)flags;
    (void)application;
    (void)key_handle;
    (void)handle_len;
    (void)filedata;
    (void)filedata_len;
    (void)passphrase;
    return _libssh2_error(session, LIBSSH2_ERROR_FILE,
                          "Security keys are not supported");
}

int _libssh2_oc_rsa_new_private_frommemory(libssh2_rsa_ctx **rsa,
                                           LIBSSH2_SESSION *session,
                                           const char *filedata,
                                           size_t filedata_len,
                                           unsigned const char *passphrase);
int
_libssh2_oc_rsa_new_private_frommemory(libssh2_rsa_ctx **rsa,
                                       LIBSSH2_SESSION *session,
                                       const char *filedata,
                                       size_t filedata_len,
                                       unsigned const char *passphrase)
{
    struct string_buf *decrypted = NULL;
    unsigned char *type;
    size_t type_len;
    int rc;

    *rsa = NULL;
    if(!oc_has(filedata, filedata_len, OC_OPENSSH_BEGIN))
        return _libssh2_mbedtls_rsa_new_private_frommemory(
            rsa, session, filedata, filedata_len, passphrase);
    rc = oc_openssh_open(session, filedata, filedata_len, passphrase,
                         &decrypted, &type, &type_len);
    if(rc)
        return rc;
    if(oc_type_is(type, type_len, "ssh-rsa"))
        *rsa = oc_rsa_from_openssh(session, decrypted);
    else
        _libssh2_error(session, LIBSSH2_ERROR_PROTO,
                       "Private key is not an RSA key");
    _libssh2_string_buf_free(session, decrypted);
    return *rsa ? 0 : -1;
}

int _libssh2_oc_rsa_new_private(libssh2_rsa_ctx **rsa,
                                LIBSSH2_SESSION *session,
                                const char *filename,
                                const unsigned char *passphrase);
int
_libssh2_oc_rsa_new_private(libssh2_rsa_ctx **rsa,
                            LIBSSH2_SESSION *session,
                            const char *filename,
                            const unsigned char *passphrase)
{
    char *data;
    size_t len;
    int rc = oc_read_file(session, filename, &data, &len);
    *rsa = NULL;
    if(rc)
        return rc;
    rc = _libssh2_oc_rsa_new_private_frommemory(rsa, session, data, len,
                                                passphrase);
    oc_free_file(data, len);
    return rc;
}

int _libssh2_oc_ecdsa_new_private(libssh2_ecdsa_ctx **ctx,
                                  LIBSSH2_SESSION *session,
                                  const char *filename,
                                  const unsigned char *passphrase);
int
_libssh2_oc_ecdsa_new_private(libssh2_ecdsa_ctx **ctx,
                              LIBSSH2_SESSION *session,
                              const char *filename,
                              const unsigned char *passphrase)
{
    char *data;
    size_t len;
    int rc = oc_read_file(session, filename, &data, &len);
    *ctx = NULL;
    if(rc)
        return rc;
    rc = _libssh2_mbedtls_ecdsa_new_private_frommemory(ctx, session, data,
                                                       len, passphrase);
    oc_free_file(data, len);
    return rc;
}

/*******************************************************************/
/* Public keys of private keys */

/* Gives the caller the method name and the key blob. */
static int
oc_give_public(LIBSSH2_SESSION *session, const char *name,
               unsigned char *blob, size_t blob_len,
               unsigned char **method, size_t *method_len,
               unsigned char **pubkeydata, size_t *pubkeydata_len)
{
    size_t name_len = strlen(name);
    unsigned char *m = LIBSSH2_ALLOC(session, name_len);
    if(!m) {
        LIBSSH2_FREE(session, blob);
        return _libssh2_error(session, LIBSSH2_ERROR_ALLOC,
                              "Unable to allocate memory for public key");
    }
    memcpy(m, name, name_len);
    *method = m;
    *method_len = name_len;
    *pubkeydata = blob;
    *pubkeydata_len = blob_len;
    return 0;
}

static int
oc_mpi_bytes(const mbedtls_mpi *x, unsigned char **out, size_t *len)
{
    *len = mbedtls_mpi_size(x);
    *out = mbedtls_calloc(1, *len ? *len : 1);
    if(!*out)
        return -1;
    return mbedtls_mpi_write_binary(x, *out, *len) ? -1 : 0;
}

static int
oc_rsa_public(LIBSSH2_SESSION *session, mbedtls_rsa_context *rsa,
              unsigned char **method, size_t *method_len,
              unsigned char **pubkeydata, size_t *pubkeydata_len)
{
    mbedtls_mpi n, e;
    unsigned char *nb = NULL, *eb = NULL, *blob = NULL, *p;
    size_t nlen = 0, elen = 0;
    int rc = -1;

    mbedtls_mpi_init(&n);
    mbedtls_mpi_init(&e);
    if(mbedtls_rsa_export(rsa, &n, NULL, NULL, NULL, &e) ||
       oc_mpi_bytes(&n, &nb, &nlen) || oc_mpi_bytes(&e, &eb, &elen))
        goto out;
    blob = LIBSSH2_ALLOC(session, 4 + 7 + 4 + elen + 1 + 4 + nlen + 1);
    if(!blob)
        goto out;
    p = blob;
    _libssh2_store_str(&p, "ssh-rsa", 7);
    _libssh2_store_bignum2_bytes(&p, eb, elen);
    _libssh2_store_bignum2_bytes(&p, nb, nlen);
    rc = oc_give_public(session, "ssh-rsa", blob, (size_t)(p - blob),
                        method, method_len, pubkeydata, pubkeydata_len);
out:
    mbedtls_free(nb);
    mbedtls_free(eb);
    mbedtls_mpi_free(&n);
    mbedtls_mpi_free(&e);
    return rc ? _libssh2_error(session, LIBSSH2_ERROR_FILE,
                               "Unable to make the RSA public key") : 0;
}

static int
oc_ecdsa_public(LIBSSH2_SESSION *session, mbedtls_ecp_keypair *ec,
                unsigned char **method, size_t *method_len,
                unsigned char **pubkeydata, size_t *pubkeydata_len)
{
    const char *curve;
    char name[24];
    unsigned char point[EC_MAX_POINT_LEN], *blob, *p;
    size_t point_len = 0;

    switch(ec->MBEDTLS_PRIVATE(grp).id) {
    case MBEDTLS_ECP_DP_SECP256R1:
        curve = "nistp256";
        break;
    case MBEDTLS_ECP_DP_SECP384R1:
        curve = "nistp384";
        break;
    case MBEDTLS_ECP_DP_SECP521R1:
        curve = "nistp521";
        break;
    default:
        return _libssh2_error(session, LIBSSH2_ERROR_FILE,
                              "Key type not supported");
    }
    snprintf(name, sizeof(name), "ecdsa-sha2-%s", curve);
    if(mbedtls_ecp_point_write_binary(&ec->MBEDTLS_PRIVATE(grp),
                                      &ec->MBEDTLS_PRIVATE(Q),
                                      MBEDTLS_ECP_PF_UNCOMPRESSED,
                                      &point_len, point, sizeof(point)))
        return _libssh2_error(session, LIBSSH2_ERROR_FILE,
                              "Unable to make the ECDSA public key");
    blob = LIBSSH2_ALLOC(session, 4 + strlen(name) + 4 + 8 + 4 + point_len);
    if(!blob)
        return _libssh2_error(session, LIBSSH2_ERROR_ALLOC,
                              "Unable to allocate memory for public key");
    p = blob;
    _libssh2_store_str(&p, name, strlen(name));
    _libssh2_store_str(&p, curve, 8);
    _libssh2_store_str(&p, (const char *)point, point_len);
    return oc_give_public(session, name, blob, (size_t)(p - blob),
                          method, method_len, pubkeydata, pubkeydata_len);
}

static int
oc_ed25519_public(LIBSSH2_SESSION *session, libssh2_ed25519_ctx *ctx,
                  unsigned char **method, size_t *method_len,
                  unsigned char **pubkeydata, size_t *pubkeydata_len)
{
    unsigned char *blob = LIBSSH2_ALLOC(session, 4 + 11 + 4 + 32), *p;
    if(!blob)
        return _libssh2_error(session, LIBSSH2_ERROR_ALLOC,
                              "Unable to allocate memory for public key");
    p = blob;
    _libssh2_store_str(&p, "ssh-ed25519", 11);
    _libssh2_store_str(&p, (const char *)ctx->pub, 32);
    return oc_give_public(session, "ssh-ed25519", blob, (size_t)(p - blob),
                          method, method_len, pubkeydata, pubkeydata_len);
}

int _libssh2_oc_pub_priv_keyfilememory(LIBSSH2_SESSION *session,
                                       unsigned char **method,
                                       size_t *method_len,
                                       unsigned char **pubkeydata,
                                       size_t *pubkeydata_len,
                                       const char *privatekeydata,
                                       size_t privatekeydata_len,
                                       const char *passphrase);
int
_libssh2_oc_pub_priv_keyfilememory(LIBSSH2_SESSION *session,
                                   unsigned char **method,
                                   size_t *method_len,
                                   unsigned char **pubkeydata,
                                   size_t *pubkeydata_len,
                                   const char *privatekeydata,
                                   size_t privatekeydata_len,
                                   const char *passphrase)
{
    const unsigned char *pass = (const unsigned char *)passphrase;
    int rc;

    if(oc_has(privatekeydata, privatekeydata_len, OC_OPENSSH_BEGIN)) {
        struct string_buf *decrypted = NULL;
        unsigned char *type;
        size_t type_len;
        libssh2_curve_type curve;
        char name[32];

        rc = oc_openssh_open(session, privatekeydata, privatekeydata_len,
                             pass, &decrypted, &type, &type_len);
        if(rc)
            return rc;
        rc = _libssh2_error(session, LIBSSH2_ERROR_FILE,
                            "Key type not supported");
        if(type_len < sizeof(name)) {
            memcpy(name, type, type_len);
            name[type_len] = '\0';
        }
        else {
            name[0] = '\0';
        }
        if(strcmp(name, "ssh-ed25519") == 0) {
            libssh2_ed25519_ctx *ctx =
                oc_ed25519_from_openssh(session, decrypted);
            rc = ctx ? oc_ed25519_public(session, ctx, method, method_len,
                                         pubkeydata, pubkeydata_len) : -1;
            _libssh2_oc_ed25519_free(ctx);
        }
        else if(strcmp(name, "ssh-rsa") == 0) {
            libssh2_rsa_ctx *rsa = oc_rsa_from_openssh(session, decrypted);
            rc = rsa ? oc_rsa_public(session, rsa, method, method_len,
                                     pubkeydata, pubkeydata_len) : -1;
            if(rsa)
                _libssh2_mbedtls_rsa_free(rsa);
        }
        else if(_libssh2_mbedtls_ecdsa_curve_type_from_name(name,
                                                           &curve) == 0) {
            libssh2_ecdsa_ctx *ec =
                oc_ecdsa_from_openssh(session, curve, decrypted);
            rc = ec ? oc_ecdsa_public(session, ec, method, method_len,
                                      pubkeydata, pubkeydata_len) : -1;
            if(ec)
                _libssh2_mbedtls_ecdsa_free(ec);
        }
        _libssh2_string_buf_free(session, decrypted);
        return rc;
    }

    {
        libssh2_ed25519_ctx *ed = NULL;
        if(oc_ed25519_from_pkcs8(privatekeydata, privatekeydata_len,
                                 &ed) == 0) {
            rc = oc_ed25519_public(session, ed, method, method_len,
                                   pubkeydata, pubkeydata_len);
            _libssh2_oc_ed25519_free(ed);
            return rc;
        }
    }

    {
        mbedtls_pk_context pkey;
        char *copy = mbedtls_calloc(1, privatekeydata_len + 1);
        char err[128];

        if(!copy)
            return _libssh2_error(session, LIBSSH2_ERROR_ALLOC,
                                  "Unable to allocate memory for the key");
        memcpy(copy, privatekeydata, privatekeydata_len);
        mbedtls_pk_init(&pkey);
        rc = mbedtls_pk_parse_key(&pkey, (const unsigned char *)copy,
                                  privatekeydata_len + 1, pass,
                                  pass ? strlen(passphrase) : 0,
                                  mbedtls_ctr_drbg_random,
                                  &_libssh2_mbedtls_ctr_drbg);
        oc_free_file(copy, privatekeydata_len);
        if(rc) {
            mbedtls_strerror(rc, err, sizeof(err));
            mbedtls_pk_free(&pkey);
            return _libssh2_error(session,
                                  rc == MBEDTLS_ERR_PK_PASSWORD_MISMATCH ||
                                  rc == MBEDTLS_ERR_PK_PASSWORD_REQUIRED ?
                                  LIBSSH2_ERROR_KEYFILE_AUTH_FAILED :
                                  LIBSSH2_ERROR_FILE, err);
        }
        if(mbedtls_pk_get_type(&pkey) == MBEDTLS_PK_RSA)
            rc = oc_rsa_public(session, mbedtls_pk_rsa(pkey), method,
                               method_len, pubkeydata, pubkeydata_len);
        else if(mbedtls_pk_get_type(&pkey) == MBEDTLS_PK_ECKEY)
            rc = oc_ecdsa_public(session, mbedtls_pk_ec(pkey), method,
                                 method_len, pubkeydata, pubkeydata_len);
        else
            rc = _libssh2_error(session, LIBSSH2_ERROR_FILE,
                                "Key type not supported");
        mbedtls_pk_free(&pkey);
        return rc;
    }
}

int _libssh2_oc_pub_priv_keyfile(LIBSSH2_SESSION *session,
                                 unsigned char **method,
                                 size_t *method_len,
                                 unsigned char **pubkeydata,
                                 size_t *pubkeydata_len,
                                 const char *privatekey,
                                 const char *passphrase);
int
_libssh2_oc_pub_priv_keyfile(LIBSSH2_SESSION *session,
                             unsigned char **method,
                             size_t *method_len,
                             unsigned char **pubkeydata,
                             size_t *pubkeydata_len,
                             const char *privatekey,
                             const char *passphrase)
{
    char *data;
    size_t len;
    int rc = oc_read_file(session, privatekey, &data, &len);
    if(rc)
        return rc;
    rc = _libssh2_oc_pub_priv_keyfilememory(session, method, method_len,
                                            pubkeydata, pubkeydata_len,
                                            data, len, passphrase);
    oc_free_file(data, len);
    return rc;
}

#endif /* LIBSSH2_CRYPTO_C */
