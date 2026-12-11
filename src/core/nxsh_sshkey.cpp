// nxsh_sshkey.cpp — ssh-keygen (Phase 6.5): makes Ed25519, ECDSA and RSA keys
// in OpenSSH's own private key format (passphrases with bcrypt_pbkdf and
// aes256-ctr, as OpenSSH writes them), and does -l, -y, -p, -c, -e, -i, -F,
// -R and -H with OpenSSH's messages. Reads OpenSSH keys and PEM/PKCS#8 ones.
//
// Questions (the file, passphrases, "Overwrite (y/n)?") read lines from
// stdin as ssh-keygen does when there is no terminal. With nothing piped in
// at all, each question takes its default as if Enter were pressed: the
// default file, no passphrase, and no to overwriting.
#include <mbedtls/aes.h>
#include <mbedtls/bignum.h>
#include <mbedtls/ecdsa.h>
#include <mbedtls/ecp.h>
#include <mbedtls/md.h>
#include <mbedtls/pk.h>
#include <mbedtls/rsa.h>

#include <algorithm>
#include <cstring>

#include "nxsh_cmd.hpp"
#include "nxsh_ssh.hpp"
#include "platform/platform.hpp"
#include "util.hpp"
#include "vfs.hpp"

extern "C" {
int _libssh2_bcrypt_pbkdf(const char* pass, size_t passlen, const uint8_t* salt, size_t saltlen, uint8_t* key,
                          size_t keylen, unsigned int rounds);
int oc_ed25519_public_key(const unsigned char seed[32], unsigned char pub[32]);
int crypto_sign_ed25519_tweet(unsigned char*, unsigned long long*, const unsigned char*, unsigned long long,
                              const unsigned char*);
int crypto_sign_ed25519_tweet_open(unsigned char*, unsigned long long*, const unsigned char*, unsigned long long,
                                   const unsigned char*);
}

namespace oc::nxsh {

using namespace ssh;

namespace {

// ─── SSH wire format ─────────────────────────────────────────────────────────

void put_u32(std::string& o, uint32_t v) {
    o += (char)(v >> 24);
    o += (char)(v >> 16);
    o += (char)(v >> 8);
    o += (char)v;
}
void put_str(std::string& o, const std::string& s) {
    put_u32(o, (uint32_t)s.size());
    o += s;
}
// An mpint from big-endian magnitude bytes.
void put_mpint(std::string& o, const std::string& be) {
    size_t i = 0;
    while (i < be.size() && be[i] == 0) i++;
    std::string v = be.substr(i);
    if (!v.empty() && ((unsigned char)v[0] & 0x80)) v.insert(v.begin(), '\0');
    put_str(o, v);
}
std::string mpi_bytes(const mbedtls_mpi& m) {
    std::string s(mbedtls_mpi_size(&m), '\0');
    if (!s.empty()) mbedtls_mpi_write_binary(&m, (unsigned char*)&s[0], s.size());
    return s;
}

struct Reader {
    const std::string& d;
    size_t p = 0;
    bool ok = true;
    explicit Reader(const std::string& s) : d(s) {}
    uint32_t u32() {
        if (p + 4 > d.size()) {
            ok = false;
            return 0;
        }
        uint32_t v = ((uint32_t)(unsigned char)d[p] << 24) | ((uint32_t)(unsigned char)d[p + 1] << 16) |
                     ((uint32_t)(unsigned char)d[p + 2] << 8) | (uint32_t)(unsigned char)d[p + 3];
        p += 4;
        return v;
    }
    std::string str() {
        uint32_t n = u32();
        if (!ok || p + n > d.size()) {
            ok = false;
            return "";
        }
        std::string s = d.substr(p, n);
        p += n;
        return s;
    }
    void skip_byte() {
        if (p + 1 > d.size()) ok = false;
        else p++;
    }
};

int rng(void*, unsigned char* out, size_t n) {
    platform::random_bytes(out, n);
    return 0;
}

std::string random_string(size_t n) {
    std::string s(n, '\0');
    platform::random_bytes(&s[0], n);
    return s;
}

std::string md_raw(mbedtls_md_type_t t, const std::string& data) {
    const mbedtls_md_info_t* info = mbedtls_md_info_from_type(t);
    unsigned char out[64];
    mbedtls_md(info, (const unsigned char*)data.data(), data.size(), out);
    return std::string((const char*)out, mbedtls_md_get_size(info));
}

// ─── Keys ────────────────────────────────────────────────────────────────────

struct Key {
    std::string type;      // ssh-ed25519, ecdsa-sha2-nistp256, ssh-rsa, ...
    std::string pub;       // public key blob
    std::string priv;      // the private fields, as OpenSSH's format has them after the type
    std::string comment;
    bool has_priv = false;
    bool openssh = true;   // came from (or goes to) OpenSSH's format; false: PEM
};

const char* curve_name(mbedtls_ecp_group_id g) {
    switch (g) {
    case MBEDTLS_ECP_DP_SECP256R1: return "nistp256";
    case MBEDTLS_ECP_DP_SECP384R1: return "nistp384";
    case MBEDTLS_ECP_DP_SECP521R1: return "nistp521";
    default: return nullptr;
    }
}

bool ecdsa_key(const mbedtls_ecp_keypair* kp, Key& k) {
    mbedtls_ecp_group grp;
    mbedtls_mpi d;
    mbedtls_ecp_point Q;
    mbedtls_ecp_group_init(&grp);
    mbedtls_mpi_init(&d);
    mbedtls_ecp_point_init(&Q);
    bool ok = mbedtls_ecp_export(kp, &grp, &d, &Q) == 0;
    const char* cn = ok ? curve_name(grp.id) : nullptr;
    if (cn) {
        unsigned char buf[200];
        size_t olen = 0;
        ok = mbedtls_ecp_point_write_binary(&grp, &Q, MBEDTLS_ECP_PF_UNCOMPRESSED, &olen, buf, sizeof buf) == 0;
        std::string q((const char*)buf, olen);
        k.type = std::string("ecdsa-sha2-") + cn;
        k.pub.clear();
        put_str(k.pub, k.type);
        put_str(k.pub, cn);
        put_str(k.pub, q);
        k.priv.clear();
        put_str(k.priv, cn);
        put_str(k.priv, q);
        put_mpint(k.priv, mpi_bytes(d));
        k.has_priv = true;
    } else {
        ok = false;
    }
    mbedtls_ecp_group_free(&grp);
    mbedtls_mpi_free(&d);
    mbedtls_ecp_point_free(&Q);
    return ok;
}

bool rsa_key(mbedtls_rsa_context* rsa, Key& k) {
    mbedtls_mpi N, P, Q, D, E, QP;
    mbedtls_mpi* all[] = {&N, &P, &Q, &D, &E, &QP};
    for (auto* m : all) mbedtls_mpi_init(m);
    bool ok = mbedtls_rsa_export(rsa, &N, &P, &Q, &D, &E) == 0 && mbedtls_rsa_export_crt(rsa, nullptr, nullptr, &QP) == 0;
    if (ok) {
        k.type = "ssh-rsa";
        k.pub.clear();
        put_str(k.pub, k.type);
        put_mpint(k.pub, mpi_bytes(E));
        put_mpint(k.pub, mpi_bytes(N));
        k.priv.clear();
        put_mpint(k.priv, mpi_bytes(N));
        put_mpint(k.priv, mpi_bytes(E));
        put_mpint(k.priv, mpi_bytes(D));
        put_mpint(k.priv, mpi_bytes(QP));
        put_mpint(k.priv, mpi_bytes(P));
        put_mpint(k.priv, mpi_bytes(Q));
        k.has_priv = true;
    }
    for (auto* m : all) mbedtls_mpi_free(m);
    return ok;
}

void ed25519_from_seed(const unsigned char seed[32], Key& k) {
    unsigned char pub[32];
    oc_ed25519_public_key(seed, pub);
    std::string p((const char*)pub, 32), sk = std::string((const char*)seed, 32) + p;
    k.type = "ssh-ed25519";
    k.pub.clear();
    put_str(k.pub, k.type);
    put_str(k.pub, p);
    k.priv.clear();
    put_str(k.priv, p);
    put_str(k.priv, sk);
    k.has_priv = true;
}

// Generates a key; err is OpenSSH's message on bad bits.
bool generate(const std::string& type, int bits, Key& k, std::string& err) {
    if (type == "ed25519") {
        unsigned char seed[32];
        platform::random_bytes(seed, sizeof seed);
        ed25519_from_seed(seed, k);
        return true;
    }
    if (type == "ecdsa") {
        mbedtls_ecp_group_id g = bits == 256   ? MBEDTLS_ECP_DP_SECP256R1
                                 : bits == 384 ? MBEDTLS_ECP_DP_SECP384R1
                                 : bits == 521 ? MBEDTLS_ECP_DP_SECP521R1
                                               : MBEDTLS_ECP_DP_NONE;
        if (g == MBEDTLS_ECP_DP_NONE) {
            err = "Invalid ECDSA key length: valid lengths are 256, 384 or 521 bits";
            return false;
        }
        mbedtls_ecp_keypair kp;
        mbedtls_ecp_keypair_init(&kp);
        bool ok = mbedtls_ecp_gen_key(g, &kp, rng, nullptr) == 0 && ecdsa_key(&kp, k);
        mbedtls_ecp_keypair_free(&kp);
        if (!ok) err = "sshkey_generate failed";
        return ok;
    }
    if (type == "rsa") {
        if (bits < 1024) {
            err = "Invalid RSA key length: minimum is 1024 bits";
            return false;
        }
        if (bits > 16384) {
            err = "Invalid RSA key length: maximum is 16384 bits";
            return false;
        }
        mbedtls_rsa_context rsa;
        mbedtls_rsa_init(&rsa);
        bool ok = mbedtls_rsa_gen_key(&rsa, rng, nullptr, (unsigned)bits, 65537) == 0 && rsa_key(&rsa, k);
        mbedtls_rsa_free(&rsa);
        if (!ok) err = "sshkey_generate failed";
        return ok;
    }
    err = "unknown key type " + type;
    return false;
}

// Reads the private fields of a key type; false if the type is unknown.
bool read_priv_fields(Reader& r, const std::string& type, std::string& pubblob) {
    size_t start = r.p;
    pubblob.clear();
    put_str(pubblob, type);
    if (type == "ssh-ed25519") {
        std::string pk = r.str();
        r.str();
        put_str(pubblob, pk);
    } else if (type.compare(0, 11, "ecdsa-sha2-") == 0) {
        std::string cn = r.str(), q = r.str();
        r.str();
        put_str(pubblob, cn);
        put_str(pubblob, q);
    } else if (type == "ssh-rsa") {
        std::string n = r.str(), e = r.str();
        for (int i = 0; i < 4; i++) r.str();
        put_str(pubblob, e);
        put_str(pubblob, n);
    } else if (type == "ssh-dss") {
        std::string p = r.str(), q = r.str(), g = r.str(), y = r.str();
        r.str();
        put_str(pubblob, p);
        put_str(pubblob, q);
        put_str(pubblob, g);
        put_str(pubblob, y);
    } else if (type == "sk-ssh-ed25519@openssh.com") {
        std::string pk = r.str(), app = r.str();
        r.skip_byte();
        r.str();
        r.str();
        put_str(pubblob, pk);
        put_str(pubblob, app);
    } else if (type == "sk-ecdsa-sha2-nistp256@openssh.com") {
        std::string cn = r.str(), q = r.str(), app = r.str();
        r.skip_byte();
        r.str();
        r.str();
        put_str(pubblob, cn);
        put_str(pubblob, q);
        put_str(pubblob, app);
    } else {
        return false;
    }
    (void)start;
    return r.ok;
}

const char* kArmorBegin = "-----BEGIN OPENSSH PRIVATE KEY-----";
const char* kArmorEnd = "-----END OPENSSH PRIVATE KEY-----";
const char* kWrongPass = "incorrect passphrase supplied to decrypt private key";

// Strips PEM armor: the base64 between the BEGIN and END lines, decoded.
bool unarmor(const std::string& text, const std::string& begin, const std::string& end, std::string& out) {
    size_t b = text.find(begin);
    if (b == std::string::npos) return false;
    size_t e = text.find(end, b);
    if (e == std::string::npos) return false;
    std::string b64;
    for (char ch : text.substr(b + begin.size(), e - b - begin.size()))
        if (!isspace((unsigned char)ch)) b64 += ch;
    out = base64_decode(b64);
    return !out.empty();
}

bool aes_ctr(const std::string& key, const std::string& iv, std::string& data) {
    mbedtls_aes_context aes;
    mbedtls_aes_init(&aes);
    unsigned char nonce[16], stream[16];
    memcpy(nonce, iv.data(), 16);
    size_t off = 0;
    bool ok = mbedtls_aes_setkey_enc(&aes, (const unsigned char*)key.data(), (unsigned)key.size() * 8) == 0 &&
              mbedtls_aes_crypt_ctr(&aes, data.size(), &off, nonce, stream, (const unsigned char*)data.data(),
                                    (unsigned char*)&data[0]) == 0;
    mbedtls_aes_free(&aes);
    return ok;
}

bool aes_cbc_decrypt(const std::string& key, const std::string& iv, std::string& data) {
    if (data.size() % 16) return false;
    mbedtls_aes_context aes;
    mbedtls_aes_init(&aes);
    unsigned char v[16];
    memcpy(v, iv.data(), 16);
    std::string out(data.size(), '\0');
    bool ok = mbedtls_aes_setkey_dec(&aes, (const unsigned char*)key.data(), (unsigned)key.size() * 8) == 0 &&
              mbedtls_aes_crypt_cbc(&aes, MBEDTLS_AES_DECRYPT, data.size(), v, (const unsigned char*)data.data(),
                                    (unsigned char*)&out[0]) == 0;
    mbedtls_aes_free(&aes);
    data = out;
    return ok;
}

struct CipherInfo {
    const char* name;
    int keylen;
    bool ctr;
};
const CipherInfo* cipher_info(const std::string& n) {
    static const CipherInfo t[] = {{"aes128-ctr", 16, true},  {"aes192-ctr", 24, true},  {"aes256-ctr", 32, true},
                                   {"aes128-cbc", 16, false}, {"aes192-cbc", 24, false}, {"aes256-cbc", 32, false}};
    for (auto& c : t)
        if (n == c.name) return &c;
    return nullptr;
}

std::string wrap(const std::string& s, size_t width) {
    std::string out;
    for (size_t i = 0; i < s.size(); i += width) out += s.substr(i, width) + "\n";
    return out;
}

// OpenSSH's private key file ("openssh-key-v1").
std::string write_openssh(const Key& k, const std::string& pass, int rounds, const std::string& cipher) {
    std::string body;
    uint32_t check;
    platform::random_bytes(&check, sizeof check);
    put_u32(body, check);
    put_u32(body, check);
    put_str(body, k.type);
    body += k.priv;
    put_str(body, k.comment);
    const CipherInfo* ci = pass.empty() ? nullptr : cipher_info(cipher);
    size_t bs = ci ? 16 : 8;
    for (int i = 1; body.size() % bs; i++) body += (char)i;
    std::string kdf;
    if (ci) {
        std::string salt = random_string(16);
        put_str(kdf, salt);
        put_u32(kdf, (uint32_t)rounds);
        std::string km(ci->keylen + 16, '\0');
        _libssh2_bcrypt_pbkdf(pass.data(), pass.size(), (const uint8_t*)salt.data(), salt.size(), (uint8_t*)&km[0],
                              km.size(), (unsigned)rounds);
        std::string key = km.substr(0, ci->keylen), iv = km.substr(ci->keylen, 16);
        if (ci->ctr) aes_ctr(key, iv, body);
        else {
            mbedtls_aes_context aes;
            mbedtls_aes_init(&aes);
            unsigned char v[16];
            memcpy(v, iv.data(), 16);
            std::string out(body.size(), '\0');
            mbedtls_aes_setkey_enc(&aes, (const unsigned char*)key.data(), (unsigned)key.size() * 8);
            mbedtls_aes_crypt_cbc(&aes, MBEDTLS_AES_ENCRYPT, body.size(), v, (const unsigned char*)body.data(),
                                  (unsigned char*)&out[0]);
            mbedtls_aes_free(&aes);
            body = out;
        }
    }
    std::string blob = std::string("openssh-key-v1") + '\0';
    put_str(blob, ci ? ci->name : "none");
    put_str(blob, ci ? "bcrypt" : "none");
    put_str(blob, kdf);
    put_u32(blob, 1);
    put_str(blob, k.pub);
    put_str(blob, body);
    return std::string(kArmorBegin) + "\n" + wrap(base64_encode(blob), 70) + kArmorEnd + "\n";
}

enum class Load { ok, not_key, need_pass, wrong_pass, bad };

// Reads a private key. encrypted: it needs a passphrase (also set on ok).
Load read_openssh(const std::string& text, const std::string& pass, bool have_pass, Key& k, bool& encrypted,
                  std::string& err) {
    std::string blob;
    if (!unarmor(text, kArmorBegin, kArmorEnd, blob)) return Load::not_key;
    const std::string magic = std::string("openssh-key-v1") + '\0';
    if (blob.compare(0, magic.size(), magic) != 0) {
        err = "invalid format";
        return Load::bad;
    }
    Reader r(blob);
    r.p = magic.size();
    std::string cipher = r.str(), kdfname = r.str(), kdf = r.str();
    uint32_t nkeys = r.u32();
    std::string pubblob = r.str(), body = r.str();
    if (!r.ok || nkeys != 1) {
        err = "invalid format";
        return Load::bad;
    }
    k = Key();
    k.pub = pubblob;
    Reader pr(pubblob);
    k.type = pr.str();
    encrypted = cipher != "none";
    if (encrypted) {
        const CipherInfo* ci = cipher_info(cipher);
        if (!ci || kdfname != "bcrypt") {
            err = "unknown or unsupported cipher";
            return Load::bad;
        }
        if (!have_pass) return Load::need_pass;
        Reader kr(kdf);
        std::string salt = kr.str();
        uint32_t rounds = kr.u32();
        if (!kr.ok) {
            err = "invalid format";
            return Load::bad;
        }
        std::string km(ci->keylen + 16, '\0');
        _libssh2_bcrypt_pbkdf(pass.data(), pass.size(), (const uint8_t*)salt.data(), salt.size(), (uint8_t*)&km[0],
                              km.size(), rounds);
        std::string key = km.substr(0, ci->keylen), iv = km.substr(ci->keylen, 16);
        if (ci->ctr ? !aes_ctr(key, iv, body) : !aes_cbc_decrypt(key, iv, body)) {
            err = "invalid format";
            return Load::bad;
        }
    }
    Reader b(body);
    uint32_t c1 = b.u32(), c2 = b.u32();
    if (!b.ok || c1 != c2) {
        err = kWrongPass;
        return encrypted ? Load::wrong_pass : Load::bad;
    }
    std::string type = b.str();
    size_t start = b.p;
    std::string derived;
    if (!read_priv_fields(b, type, derived)) {
        err = b.ok ? "unknown or unsupported key type" : "invalid format";
        return Load::bad;
    }
    k.type = type;
    k.priv = body.substr(start, b.p - start);
    k.comment = b.str();
    k.has_priv = true;
    k.openssh = true;
    return Load::ok;
}

// PEM and PKCS#8 keys (RSA, ECDSA; Ed25519 in PKCS#8).
Load read_pem(const std::string& text, const std::string& pass, bool have_pass, Key& k, bool& encrypted,
              std::string& err) {
    if (text.find("-----BEGIN ") == std::string::npos || text.find("PRIVATE KEY-----") == std::string::npos)
        return Load::not_key;
    k = Key();
    k.openssh = false;
    encrypted = text.find("ENCRYPTED") != std::string::npos;
    std::string der;
    if (unarmor(text, "-----BEGIN PRIVATE KEY-----", "-----END PRIVATE KEY-----", der) && der.size() == 48) {
        static const unsigned char prefix[16] = {0x30, 0x2e, 0x02, 0x01, 0x00, 0x30, 0x05, 0x06,
                                                 0x03, 0x2b, 0x65, 0x70, 0x04, 0x22, 0x04, 0x20};
        if (memcmp(der.data(), prefix, 16) == 0) {
            ed25519_from_seed((const unsigned char*)der.data() + 16, k);
            k.openssh = false;
            return Load::ok;
        }
    }
    if (encrypted && !have_pass) return Load::need_pass;
    mbedtls_pk_context pk;
    mbedtls_pk_init(&pk);
    int rc = mbedtls_pk_parse_key(&pk, (const unsigned char*)text.c_str(), text.size() + 1,
                                  (const unsigned char*)pass.data(), pass.size(), rng, nullptr);
    Load res = Load::ok;
    if (rc == MBEDTLS_ERR_PK_PASSWORD_REQUIRED) res = have_pass ? Load::wrong_pass : Load::need_pass;
    else if (rc == MBEDTLS_ERR_PK_PASSWORD_MISMATCH) res = Load::wrong_pass;
    else if (rc != 0) res = Load::bad;
    else if (mbedtls_pk_get_type(&pk) == MBEDTLS_PK_RSA) {
        if (!rsa_key(mbedtls_pk_rsa(pk), k)) res = Load::bad;
    } else if (mbedtls_pk_get_type(&pk) == MBEDTLS_PK_ECKEY) {
        if (!ecdsa_key(mbedtls_pk_ec(pk), k)) res = Load::bad;
    } else {
        res = Load::bad;
    }
    mbedtls_pk_free(&pk);
    if (res == Load::wrong_pass) err = kWrongPass;
    else if (res == Load::bad) err = "invalid format";
    if (res == Load::ok) {
        k.openssh = false;
        if (rc == 0 && !pass.empty()) encrypted = true;
    }
    return res;
}

Load read_private(const std::string& text, const std::string& pass, bool have_pass, Key& k, bool& encrypted,
                  std::string& err) {
    encrypted = false;
    Load l = read_openssh(text, pass, have_pass, k, encrypted, err);
    if (l != Load::not_key) return l;
    return read_pem(text, pass, have_pass, k, encrypted, err);
}

// Public key lines ("type base64 comment", authorized_keys and known_hosts lines).
struct PubLine {
    std::string blob, type, comment, host;
};
bool known_key_type(const std::string& t) {
    return t == "ssh-ed25519" || t == "ssh-rsa" || t == "ssh-dss" || t.compare(0, 11, "ecdsa-sha2-") == 0 ||
           t.compare(0, 3, "sk-") == 0 || t.find("-cert-v01@openssh.com") != std::string::npos;
}
bool parse_pub_line(const std::string& raw, PubLine& out) {
    std::string line = trim(raw);
    if (line.empty() || line[0] == '#') return false;
    std::vector<std::string> w;
    {
        std::string cur;
        bool q = false;
        for (char ch : line) {
            if (ch == '"') q = !q;
            if (!q && (ch == ' ' || ch == '\t')) {
                if (!cur.empty()) w.push_back(cur);
                cur.clear();
            } else {
                cur += ch;
            }
        }
        if (!cur.empty()) w.push_back(cur);
    }
    for (size_t i = 0; i + 1 < w.size(); i++) {
        if (!known_key_type(w[i])) continue;
        std::string blob = base64_decode(w[i + 1]);
        if (blob.empty()) return false;
        Reader r(blob);
        out.type = r.str();
        if (!r.ok || out.type != w[i]) return false;
        out.blob = blob;
        out.comment.clear();
        for (size_t j = i + 2; j < w.size(); j++) out.comment += (out.comment.empty() ? "" : " ") + w[j];
        out.host = i > 0 && w[i - 1].find('=') == std::string::npos ? w[i - 1] : "";
        if (i > 0 && w[0][0] == '@' && i >= 2) out.host = w[1];
        return true;
    }
    return false;
}

std::string pub_line(const Key& k) {
    std::string s = k.type + " " + base64_encode(k.pub);
    if (!k.comment.empty()) s += " " + k.comment;
    return s + "\n";
}

std::string fp_hash_name(bool md5) { return md5 ? "MD5" : "SHA256"; }
std::string fingerprint(const std::string& blob, bool md5) { return md5 ? fingerprint_md5(blob) : fingerprint_sha256(blob); }
std::string art(const std::string& blob, bool md5) {
    std::string type = blob_type(blob);
    std::string title = key_type_label(type) + " " + std::to_string(key_bits(blob));
    return randomart(md_raw(md5 ? MBEDTLS_MD_MD5 : MBEDTLS_MD_SHA256, blob), title, fp_hash_name(md5));
}

struct Keygen {
    Cmd& c;
    explicit Keygen(Cmd& cmd) : c(cmd) {}
    std::vector<std::string> answers;
    size_t next = 0;
    bool piped = false;
    bool quiet = false;

    void out(const std::string& s) {
        live_out(c) += s;
        live_out(c);
    }
    void err(const std::string& s) { live_err(c, s + "\n"); }

    // A line of stdin; "" at the end (and with nothing piped).
    bool answer(std::string& a) {
        if (next < answers.size()) {
            a = answers[next++];
            return true;
        }
        a.clear();
        return !piped;
    }
    // ssh-keygen's prompts for a line go to stdout, passphrase prompts to stderr.
    bool ask_line(const std::string& prompt, std::string& a) {
        out(prompt);
        bool got = answer(a);
        if (!piped) out("\n");
        return got;
    }
    std::string ask_pass(const std::string& prompt) {
        live_err(c, prompt + (piped ? "" : "\n"));
        std::string a;
        answer(a);
        return a;
    }
    std::string ask_filename(const std::string& prompt, const std::string& def) {
        std::string a;
        if (!ask_line(prompt + " (" + def + "): ", a)) throw 1;
        a = trim(a);
        if (a.empty()) return def;
        if (a.compare(0, 2, "~/") == 0) a = home_dir(c) + a.substr(1);
        return a;
    }

    // Loads a private key, asking for its passphrase when it has one.
    // Returns 0, or the exit status after printing OpenSSH's message.
    int load(const std::string& file, const std::string& vpath, Key& k, std::string& pass, bool have_pass,
             const std::string& prompt, const std::string& fail_prefix, bool& encrypted) {
        std::string text, e;
        if (!vfs::read_file(vpath, text)) {
            err("ssh-keygen: " + file + ": No such file or directory");
            return 255;
        }
        Load l = read_private(text, pass, have_pass, k, encrypted, e);
        if (l == Load::need_pass) {
            pass = ask_pass(prompt);
            l = read_private(text, pass, true, k, encrypted, e);
        }
        if (l == Load::not_key) e = "invalid format";
        if (l != Load::ok) {
            err(fail_prefix + e);
            return 255;
        }
        if (!encrypted) pass.clear();
        return 0;
    }
};

std::string hostname_str() { return platform::is_switch() ? "nintendo-switch" : "nxsh-host"; }

}  // namespace

int c_ssh_keygen(Cmd& c) {
    static const char* usage =
        "usage: ssh-keygen [-q] [-a rounds] [-b bits] [-C comment] [-f output_keyfile]\n"
        "                  [-m format] [-N new_passphrase] [-O option]\n"
        "                  [-t ecdsa | ecdsa-sk | ed25519 | ed25519-sk | rsa]\n"
        "                  [-w provider] [-Z cipher]\n"
        "       ssh-keygen -p [-a rounds] [-f keyfile] [-m format] [-N new_passphrase]\n"
        "                   [-P old_passphrase] [-Z cipher]\n"
        "       ssh-keygen -i [-f input_keyfile] [-m key_format]\n"
        "       ssh-keygen -e [-f input_keyfile] [-m key_format]\n"
        "       ssh-keygen -y [-f input_keyfile]\n"
        "       ssh-keygen -c [-a rounds] [-C comment] [-f keyfile] [-P passphrase]\n"
        "       ssh-keygen -l [-v] [-E fingerprint_hash] [-f input_keyfile]\n"
        "       ssh-keygen -B [-f input_keyfile]\n"
        "       ssh-keygen -F hostname [-lv] [-f known_hosts_file]\n"
        "       ssh-keygen -H [-f known_hosts_file]\n"
        "       ssh-keygen -R hostname [-f known_hosts_file]\n";
    std::string type = "ed25519", comment, file, newpass, oldpass, find_host, delete_host, hash = "sha256",
                format, cipher = "aes256-ctr";
    bool have_comment = false, have_file = false, have_new = false, have_old = false;
    bool quiet = false, list = false, verbose = false, print_pub = false, change_pass = false, change_comment = false,
         hash_hosts = false, export_key = false, import_key = false, bubble = false;
    int bits = 0, rounds = 16;
    for (size_t i = 1; i < c.args.size(); i++) {
        const std::string& w = c.args[i];
        if (w.size() < 2 || w[0] != '-') {
            live_err(c, "Too many arguments.\n" + std::string(usage));
            return 1;
        }
        if (w == "--") continue;
        for (size_t k = 1; k < w.size(); k++) {
            char o = w[k];
            if (strchr("abCDEfFIJjMmNnOPrRsSTtVwYzZ", o)) {
                std::string v;
                if (k + 1 < w.size()) v = w.substr(k + 1);
                else if (i + 1 < c.args.size()) v = c.args[++i];
                else {
                    live_err(c, std::string("ssh-keygen: option requires an argument -- ") + o + "\n" + usage);
                    return 1;
                }
                k = w.size();
                switch (o) {
                case 't': type = v; break;
                case 'b': {
                    char* end = nullptr;
                    long b = strtol(v.c_str(), &end, 10);
                    if (!end || *end || b <= 0 || b > 16384) {
                        live_err(c, "Bits has bad value " + v + " (" + (b > 16384 ? "too large" : "invalid") + ")\n");
                        return 255;
                    }
                    bits = (int)b;
                    break;
                }
                case 'C': comment = v; have_comment = true; break;
                case 'f': file = v; have_file = true; break;
                case 'N': newpass = v; have_new = true; break;
                case 'P': oldpass = v; have_old = true; break;
                case 'F': find_host = v; break;
                case 'R': delete_host = v; break;
                case 'E': hash = to_lower(v); break;
                case 'm': format = v; break;
                case 'Z': cipher = v; break;
                case 'a': rounds = atoi(v.c_str()); break;
                default:
                    live_err(c, std::string("ssh-keygen: -") + o + " is not supported on the console\n");
                    return 255;
                }
                continue;
            }
            switch (o) {
            case 'q': quiet = true; break;
            case 'l': list = true; break;
            case 'v': verbose = true; break;
            case 'y': print_pub = true; break;
            case 'p': change_pass = true; break;
            case 'c': change_comment = true; break;
            case 'H': hash_hosts = true; break;
            case 'e': case 'x': export_key = true; break;
            case 'i': case 'X': import_key = true; break;
            case 'B': bubble = true; break;
            case 'h': break;
            case 'o': break;
            case 'A': case 'k': case 'K': case 'L': case 'Q': case 'U': case 'u': case 'g': case 'G':
                live_err(c, std::string("ssh-keygen: -") + o + " is not supported on the console\n");
                return 255;
            default:
                live_err(c, std::string("ssh-keygen: illegal option -- ") + o + "\n" + usage);
                return 1;
            }
        }
    }
    if (hash != "sha256" && hash != "md5") {
        live_err(c, "Invalid hash algorithm \"" + hash + "\"\n");
        return 255;
    }
    bool md5 = hash == "md5";
    if (!cipher_info(cipher)) {
        live_err(c, "Invalid cipher \"" + cipher + "\" (supported: aes256-ctr, aes192-ctr, aes128-ctr, aes256-cbc, aes192-cbc, aes128-cbc)\n");
        return 255;
    }
    if (rounds <= 0) rounds = 16;

    Keygen kg(c);
    kg.quiet = quiet;
    kg.piped = c.has_in && c.in;
    if (kg.piped) kg.answers = split_lines(*c.in);
    std::string home = home_dir(c);
    std::string sshdir = home + "/.ssh";
    auto vp = [&](const std::string& f) { return c.path(f); };
    std::string user = local_user(c);

    try {
        // ── known_hosts: -F, -R, -H ──
        if (!find_host.empty() || !delete_host.empty() || hash_hosts) {
            std::string kh = have_file ? file : sshdir + "/known_hosts";
            std::string text;
            if (!vfs::read_file(vp(kh), text)) {
                live_err(c, "ssh-keygen: " + kh + ": No such file or directory\n");
                return 255;
            }
            std::string name = !find_host.empty() ? find_host : delete_host;
            // ssh-keygen -F host takes [host]:port or host as given.
            std::string lname = to_lower(name);
            bool rehash = hash_hosts && find_host.empty() && delete_host.empty();
            bool found = false, has_unhashed = false;
            std::string updated;
            size_t lineno = 0;
            for (auto& raw : split_lines(text)) {
                lineno++;
                std::string line = raw;
                std::string t = trim(line);
                if (t.empty() || t[0] == '#') {
                    updated += line + "\n";
                    continue;
                }
                std::vector<std::string> w;
                for (auto& x : split(t, ' ', false))
                    if (!x.empty()) w.push_back(x);
                std::string marker;
                size_t hi = 0;
                if (!w.empty() && w[0][0] == '@') {
                    marker = w[0];
                    hi = 1;
                }
                if (w.size() < hi + 3) {
                    updated += line + "\n";
                    continue;
                }
                std::string hosts = w[hi];
                bool hashed = hosts.compare(0, 3, "|1|") == 0;
                if (rehash) {
                    if (hashed || marker == "@cert-authority" || hosts.find_first_of("*?!") != std::string::npos) {
                        updated += line + "\n";
                        continue;
                    }
                    has_unhashed = true;
                    std::string rest;
                    for (size_t j = hi + 1; j < w.size(); j++) rest += " " + w[j];
                    for (auto& h : split(hosts, ',', false))
                        updated += (marker.empty() ? "" : marker + " ") + hash_known_host(h) + rest + "\n";
                    continue;
                }
                bool match = false;
                if (hashed) match = known_host_matches(hosts, lname);
                else
                    for (auto& h : split(hosts, ',', false))
                        if (!h.empty() && h[0] != '!' && known_host_matches(h, lname)) match = true;
                if (!hashed) has_unhashed = true;
                if (!match) {
                    updated += line + "\n";
                    continue;
                }
                found = true;
                std::string mk = marker == "@cert-authority" ? "CA" : marker == "@revoked" ? "REVOKED" : "";
                if (!delete_host.empty()) {
                    if (!quiet) kg.out("# Host " + name + " found: line " + std::to_string(lineno) + "\n");
                    continue;
                }
                if (!quiet) kg.out("# Host " + name + " found: line " + std::to_string(lineno) + " " + mk + "\n");
                std::string shown = line;
                if (hash_hosts && !hashed) {
                    std::string rest;
                    for (size_t j = hi + 1; j < w.size(); j++) rest += " " + w[j];
                    shown = (marker.empty() ? "" : marker + " ") + hash_known_host(lname) + rest;
                }
                if (list) {
                    std::string blob = base64_decode(w[hi + 2]);
                    kg.out((hashed ? lname : hosts) + " " + key_type_label(w[hi + 1]) + " " + fingerprint(blob, md5) + "\n");
                    if (verbose) kg.out(art(blob, md5) + "\n");
                } else {
                    kg.out(shown + "\n");
                }
            }
            if (!find_host.empty()) return found ? 0 : 1;
            if (!delete_host.empty() && !found) {
                live_err(c, "Host " + name + " not found in " + kh + "\n");
                return 0;
            }
            std::string old = kh + ".old", e;
            c.before_write(vp(old));
            vfs::write_file(vp(old), text);
            c.write_file(vp(kh), updated, false);
            kg.out(kh + " updated.\nOriginal contents retained as " + old + "\n");
            if (rehash && has_unhashed) {
                live_err(c, "WARNING: " + old + " contains unhashed entries\nDelete this file to ensure privacy of hostnames\n");
            }
            return 0;
        }

        std::string def_file = sshdir + "/id_" + (type == "dsa" ? "dsa" : type);

        // ── -l (and -B): fingerprints ──
        if (list || bubble) {
            if (!have_file) file = kg.ask_filename("Enter file in which the key is", def_file);
            std::string v = vp(file), text;
            if (!vfs::exists(v)) {
                live_err(c, "ssh-keygen: " + file + ": No such file or directory\n");
                return 255;
            }
            vfs::read_file(v, text);
            std::vector<PubLine> keys;
            if (text.find("PRIVATE KEY-----") != std::string::npos) {
                std::string pubtext;
                PubLine pl;
                if (vfs::read_file(v + ".pub", pubtext) && parse_pub_line(split_lines(pubtext).empty() ? "" : split_lines(pubtext)[0], pl)) {
                    keys.push_back(pl);
                } else {
                    Key k;
                    bool enc = false;
                    std::string e;
                    Load l = read_private(text, "", false, k, enc, e);
                    if ((l == Load::ok || l == Load::need_pass) && !k.pub.empty()) {
                        pl.blob = k.pub;
                        pl.type = blob_type(k.pub);
                        pl.comment = k.comment;
                        keys.push_back(pl);
                    }
                }
            } else {
                for (auto& line : split_lines(text)) {
                    PubLine pl;
                    if (parse_pub_line(line, pl)) {
                        if (pl.comment.empty() && !pl.host.empty()) pl.comment = pl.host;
                        keys.push_back(pl);
                    }
                }
            }
            if (keys.empty()) {
                live_err(c, file + " is not a public key file.\n");
                return 255;
            }
            for (auto& k : keys) {
                std::string label = key_type_label(k.type);
                if (bubble) {
                    // Bubble Babble of the SHA-1 digest.
                    std::string d = md_raw(MBEDTLS_MD_SHA1, k.blob);
                    static const char* vowels = "aeiouy";
                    static const char* cons = "bcdfghklmnprstvzx";
                    std::string bb = "x";
                    size_t rounds_bb = d.size() / 2 + 1;
                    unsigned seed = 1;
                    for (size_t r = 0; r < rounds_bb; r++) {
                        if (r + 1 < rounds_bb || d.size() % 2) {
                            unsigned b1 = (unsigned char)d[2 * r];
                            bb += vowels[(((b1 >> 6) & 3) + seed) % 6];
                            bb += cons[(b1 >> 2) & 15];
                            bb += vowels[((b1 & 3) + seed / 6) % 6];
                            if (r + 1 < rounds_bb) {
                                unsigned b2 = (unsigned char)d[2 * r + 1];
                                bb += cons[(b2 >> 4) & 15];
                                bb += '-';
                                bb += cons[b2 & 15];
                                seed = (seed * 5 + b1 * 7 + b2) % 36;
                            }
                        } else {
                            bb += vowels[seed % 6];
                            bb += cons[16];
                            bb += vowels[seed / 6];
                        }
                    }
                    bb += 'x';
                    kg.out(std::to_string(key_bits(k.blob)) + " " + bb + " " + (k.comment.empty() ? "no comment" : k.comment) +
                           " (" + label + ")\n");
                    continue;
                }
                kg.out(std::to_string(key_bits(k.blob)) + " " + fingerprint(k.blob, md5) + " " +
                       (k.comment.empty() ? "no comment" : k.comment) + " (" + label + ")\n");
                if (verbose) kg.out(art(k.blob, md5) + "\n");
            }
            return 0;
        }

        // ── -y: the public key of a private key ──
        if (print_pub) {
            if (!have_file) file = kg.ask_filename("Enter file in which the key is", def_file);
            Key k;
            bool enc = false;
            std::string pass = oldpass;
            int rc = kg.load(file, vp(file), k, pass, have_old, "Enter passphrase for \"" + file + "\": ",
                             "Load key \"" + file + "\": ", enc);
            if (rc) return rc;
            kg.out(pub_line(k));
            return 0;
        }

        // ── -e / -i: RFC 4716 public keys ──
        if (export_key || import_key) {
            if (!format.empty() && to_lower(format) != "rfc4716") {
                live_err(c, "ssh-keygen: key format " + format + " is not supported on the console (only RFC4716)\n");
                return 255;
            }
            if (!have_file) file = kg.ask_filename("Enter file in which the key is", def_file);
            std::string text;
            if (!vfs::read_file(vp(file), text)) {
                live_err(c, "ssh-keygen: " + file + ": No such file or directory\n");
                return 255;
            }
            if (export_key) {
                std::string blob;
                PubLine pl;
                auto lines = split_lines(text);
                if (text.find("PRIVATE KEY-----") != std::string::npos) {
                    Key k;
                    bool enc = false;
                    std::string pass = oldpass;
                    int rc = kg.load(file, vp(file), k, pass, have_old, "Enter passphrase for \"" + file + "\": ",
                                     "Load key \"" + file + "\": ", enc);
                    if (rc) return rc;
                    blob = k.pub;
                } else if (!lines.empty() && parse_pub_line(lines[0], pl)) {
                    blob = pl.blob;
                } else {
                    live_err(c, "ssh-keygen: " + file + " is not a key file.\n");
                    return 255;
                }
                std::string cmt = std::to_string(key_bits(blob)) + "-bit " + key_type_label(blob_type(blob)) +
                                  ", converted by " + user + "@" + hostname_str() + " from OpenSSH";
                kg.out("---- BEGIN SSH2 PUBLIC KEY ----\nComment: \"" + cmt + "\"\n" + wrap(base64_encode(blob), 70) +
                       "---- END SSH2 PUBLIC KEY ----\n");
                return 0;
            }
            std::string b64;
            bool in = false, cont = false;
            for (auto& raw : split_lines(text)) {
                std::string l = trim(raw);
                if (l.find("---- BEGIN SSH2 PUBLIC KEY ----") == 0) {
                    in = true;
                    continue;
                }
                if (l.find("---- END SSH2 PUBLIC KEY ----") == 0) break;
                if (!in) continue;
                if (cont) {
                    cont = !l.empty() && l.back() == '\\';
                    continue;
                }
                if (l.find(':') != std::string::npos) {
                    cont = !l.empty() && l.back() == '\\';
                    continue;
                }
                b64 += l;
            }
            std::string blob = base64_decode(b64);
            Reader r(blob);
            std::string t = r.str();
            if (!in || !r.ok || !known_key_type(t)) {
                live_err(c, "ssh-keygen: " + file + ": invalid format\n");
                return 255;
            }
            kg.out(t + " " + base64_encode(blob) + "\n");
            return 0;
        }

        // ── -p: change the passphrase ──
        if (change_pass) {
            if (!have_file) file = kg.ask_filename("Enter file in which the key is", def_file);
            Key k;
            bool enc = false;
            std::string pass = oldpass;
            int rc = kg.load(file, vp(file), k, pass, have_old, "Enter old passphrase: ", "Failed to load key " + file + ": ", enc);
            if (rc) return rc;
            kg.out("Key has comment '" + k.comment + "'\n");
            std::string np = newpass;
            if (!have_new) {
                std::string p1 = kg.ask_pass("Enter new passphrase (empty for no passphrase): ");
                std::string p2 = kg.ask_pass("Enter same passphrase again: ");
                if (p1 != p2) {
                    kg.out("Passphrases do not match.  Try again.\n");
                    return 1;
                }
                np = p1;
            }
            c.write_file(vp(file), write_openssh(k, np, rounds, cipher), false);
            kg.out("Your identification has been saved with the new passphrase.\n");
            return 0;
        }

        // ── -c: change the comment ──
        if (change_comment) {
            if (!have_file) file = kg.ask_filename("Enter file in which the key is", def_file);
            Key k;
            bool enc = false;
            std::string pass = oldpass;
            int rc = kg.load(file, vp(file), k, pass, have_old, "Enter passphrase: ", "Failed to load key " + file + ": ", enc);
            if (rc) return rc;
            if (!k.comment.empty()) kg.out("Old comment: " + k.comment + "\n");
            else kg.out("No existing comment\n");
            std::string nc = comment;
            if (!have_comment) {
                if (!kg.ask_line("New comment: ", nc)) return 1;
            }
            if (nc == k.comment) {
                kg.out("No change to comment\n");
                return 0;
            }
            k.comment = nc;
            c.write_file(vp(file), write_openssh(k, pass, rounds, cipher), false);
            c.write_file(vp(file + ".pub"), pub_line(k), false);
            if (nc.empty()) kg.out("Comment removed\n");
            else kg.out("Comment '" + nc + "' applied\n");
            return 0;
        }

        // ── Generate ──
        if (type != "ed25519" && type != "ecdsa" && type != "rsa") {
            if (type == "dsa" || type == "ecdsa-sk" || type == "ed25519-sk")
                live_err(c, "ssh-keygen: " + type + " keys are not supported on the console\n");
            else
                live_err(c, "unknown key type " + type + "\n");
            return 255;
        }
        if (bits == 0) bits = type == "rsa" ? 3072 : type == "ecdsa" ? 256 : 256;
        if (type == "ed25519") bits = 256;
        if (type == "ecdsa" && bits != 256 && bits != 384 && bits != 521) {
            live_err(c, "Invalid ECDSA key length: valid lengths are 256, 384 or 521 bits\n");
            return 255;
        }
        if (type == "rsa" && bits < 1024) {
            live_err(c, "Invalid RSA key length: minimum is 1024 bits\n");
            return 255;
        }
        if (!quiet) kg.out("Generating public/private " + type + " key pair.\n");
        std::string e;
        if (!have_file) file = kg.ask_filename("Enter file in which to save the key", def_file);
        std::string v = vp(file);
        // ~/.ssh is made when the key goes in it.
        std::string vdir = vfs::dirname(v);
        if (vdir == vp(sshdir) && !vfs::is_dir(vdir)) {
            c.before_write(vdir);
            if (vfs::mkdirs(vdir, &e) && !quiet) kg.out("Created directory '" + sshdir + "'.\n");
        }
        if (vfs::exists(v)) {
            kg.out(file + " already exists.\n");
            std::string yn;
            kg.out("Overwrite (y/n)? ");
            bool got = kg.answer(yn);
            if (!kg.piped) kg.out("\n");
            if (!got || yn.empty() || (yn[0] != 'y' && yn[0] != 'Y')) return 1;
        }
        std::string pass = newpass;
        if (!have_new) {
            for (;;) {
                std::string p1 = kg.ask_pass("Enter passphrase for \"" + file + "\" (empty for no passphrase): ");
                std::string p2 = kg.ask_pass("Enter same passphrase again: ");
                if (p1 == p2) {
                    pass = p1;
                    break;
                }
                kg.out("Passphrases do not match.  Try again.\n");
                if (kg.next >= kg.answers.size()) return 1;
            }
        }
        // Made once the questions are answered (an RSA key takes a while on the console).
        Key k;
        if (!generate(type, bits, k, e)) {
            live_err(c, e + "\n");
            return 255;
        }
        k.comment = have_comment ? comment : user + "@" + hostname_str();
        std::string we;
        c.before_write(v);
        if (!vfs::write_file(v, write_openssh(k, pass, rounds, cipher), false, &we)) {
            live_err(c, "Saving key \"" + file + "\" failed: " + we + "\n");
            return 255;
        }
        vfs::written(v);
        if (!quiet) kg.out("Your identification has been saved in " + file + "\n");
        c.before_write(v + ".pub");
        if (!vfs::write_file(v + ".pub", pub_line(k), false, &we)) {
            live_err(c, "Unable to save public key to " + file + ".pub: " + we + "\n");
            return 255;
        }
        vfs::written(v + ".pub");
        if (!quiet) {
            kg.out("Your public key has been saved in " + file + ".pub\n");
            kg.out("The key fingerprint is:\n" + fingerprint(k.pub, md5) + " " + k.comment + "\n");
            kg.out("The key's randomart image is:\n" + art(k.pub, md5) + "\n");
        }
        return 0;
    } catch (int) {
        return 1;
    }
}

// ─── Keys for ssh-agent and ssh-add (src/core/nxsh_sshagent.cpp) ─────────────

namespace ssh {

KeyLoad load_private_key(const std::string& text, const std::string& pass, bool have_pass, PrivateKey& out,
                         bool& encrypted, std::string& err) {
    Key k;
    Load l = read_private(text, pass, have_pass, k, encrypted, err);
    switch (l) {
    case Load::ok: break;
    case Load::need_pass: return KeyLoad::need_pass;
    case Load::wrong_pass: return KeyLoad::wrong_pass;
    case Load::not_key: err = "invalid format"; return KeyLoad::bad;
    default: return KeyLoad::bad;
    }
    out.type = k.type;
    out.pub = k.pub;
    out.priv = k.priv;
    out.comment = k.comment;
    return KeyLoad::ok;
}

bool public_key_of(const std::string& text, std::string& blob, std::string& comment) {
    // A .pub line, or the public half an OpenSSH private key file keeps in
    // the clear.
    PubLine pl;
    std::string first = text.substr(0, text.find('\n'));
    if (parse_pub_line(first, pl)) {
        blob = pl.blob;
        comment = pl.comment;
        return true;
    }
    std::string raw;
    if (!unarmor(text, kArmorBegin, kArmorEnd, raw)) {
        Key k;
        bool enc = false;
        std::string err;
        if (read_pem(text, "", false, k, enc, err) != Load::ok) return false;
        blob = k.pub;
        comment.clear();
        return true;
    }
    const std::string magic = std::string("openssh-key-v1") + '\0';
    if (raw.compare(0, magic.size(), magic) != 0) return false;
    Reader r(raw);
    r.p = magic.size();
    r.str();
    r.str();
    r.str();
    uint32_t n = r.u32();
    blob = r.str();
    comment.clear();
    return r.ok && n == 1;
}

bool agent_key_read(const std::string& msg, size_t& pos, PrivateKey& k) {
    Reader r(msg);
    r.p = pos;
    k.type = r.str();
    size_t start = r.p;
    if (!r.ok || !read_priv_fields(r, k.type, k.pub)) return false;
    k.priv = msg.substr(start, r.p - start);
    k.comment = r.str();
    pos = r.p;
    return r.ok;
}

std::string agent_key_fields(const PrivateKey& k) {
    std::string o;
    put_str(o, k.type);
    return o + k.priv;
}

bool sign_data(const PrivateKey& k, const std::string& data, uint32_t flags, std::string& algo, std::string& sig) {
    Reader r(k.priv);
    if (k.type == "ssh-ed25519") {
        r.str();
        std::string sk = r.str();
        if (!r.ok || sk.size() != 64) return false;
        std::string sm(data.size() + 64, '\0');
        unsigned long long smlen = 0;
        crypto_sign_ed25519_tweet((unsigned char*)&sm[0], &smlen, (const unsigned char*)data.data(), data.size(),
                                  (const unsigned char*)sk.data());
        algo = k.type;
        sig = sm.substr(0, 64);
        return true;
    }
    if (k.type.compare(0, 11, "ecdsa-sha2-") == 0) {
        std::string cn = r.str();
        r.str();
        std::string d = r.str();
        if (!r.ok) return false;
        mbedtls_ecp_group_id g = cn == "nistp256"   ? MBEDTLS_ECP_DP_SECP256R1
                                 : cn == "nistp384" ? MBEDTLS_ECP_DP_SECP384R1
                                 : cn == "nistp521" ? MBEDTLS_ECP_DP_SECP521R1
                                                    : MBEDTLS_ECP_DP_NONE;
        mbedtls_md_type_t mdt = cn == "nistp256" ? MBEDTLS_MD_SHA256 : cn == "nistp384" ? MBEDTLS_MD_SHA384 : MBEDTLS_MD_SHA512;
        if (g == MBEDTLS_ECP_DP_NONE) return false;
        std::string h = md_raw(mdt, data);
        mbedtls_ecp_group grp;
        mbedtls_mpi md, mr, ms;
        mbedtls_ecp_group_init(&grp);
        mbedtls_mpi_init(&md);
        mbedtls_mpi_init(&mr);
        mbedtls_mpi_init(&ms);
        bool ok = mbedtls_ecp_group_load(&grp, g) == 0 &&
                  mbedtls_mpi_read_binary(&md, (const unsigned char*)d.data(), d.size()) == 0 &&
                  mbedtls_ecdsa_sign(&grp, &mr, &ms, &md, (const unsigned char*)h.data(), h.size(), rng, nullptr) == 0;
        if (ok) {
            sig.clear();
            put_mpint(sig, mpi_bytes(mr));
            put_mpint(sig, mpi_bytes(ms));
            algo = k.type;
        }
        mbedtls_ecp_group_free(&grp);
        mbedtls_mpi_free(&md);
        mbedtls_mpi_free(&mr);
        mbedtls_mpi_free(&ms);
        return ok;
    }
    if (k.type == "ssh-rsa") {
        std::string n = r.str(), e = r.str(), d = r.str();
        r.str();
        std::string p = r.str(), q = r.str();
        if (!r.ok) return false;
        // The agent protocol's flags: 2 asks for rsa-sha2-256, 4 for rsa-sha2-512.
        mbedtls_md_type_t mdt = (flags & 4) ? MBEDTLS_MD_SHA512 : (flags & 2) ? MBEDTLS_MD_SHA256 : MBEDTLS_MD_SHA1;
        algo = (flags & 4) ? "rsa-sha2-512" : (flags & 2) ? "rsa-sha2-256" : "ssh-rsa";
        std::string h = md_raw(mdt, data);
        mbedtls_rsa_context rsa;
        mbedtls_rsa_init(&rsa);
        auto u = [](const std::string& x) { return (const unsigned char*)x.data(); };
        bool ok = mbedtls_rsa_import_raw(&rsa, u(n), n.size(), u(p), p.size(), u(q), q.size(), u(d), d.size(), u(e),
                                         e.size()) == 0 &&
                  mbedtls_rsa_complete(&rsa) == 0 &&
                  mbedtls_rsa_set_padding(&rsa, MBEDTLS_RSA_PKCS_V15, MBEDTLS_MD_NONE) == 0;
        if (ok) {
            std::string out(mbedtls_rsa_get_len(&rsa), '\0');
            ok = mbedtls_rsa_pkcs1_sign(&rsa, rng, nullptr, mdt, (unsigned)h.size(), (const unsigned char*)h.data(),
                                        (unsigned char*)&out[0]) == 0;
            sig = out;
        }
        mbedtls_rsa_free(&rsa);
        return ok;
    }
    return false;   // DSA and security keys: not here
}

bool verify_sig(const std::string& blob, const std::string& data, const std::string& algo, const std::string& sig) {
    Reader r(blob);
    std::string type = r.str();
    if (type == "ssh-ed25519" && algo == type) {
        std::string pk = r.str();
        if (!r.ok || pk.size() != 32 || sig.size() != 64) return false;
        std::string sm = sig + data, m(sm.size(), '\0');
        unsigned long long mlen = 0;
        return crypto_sign_ed25519_tweet_open((unsigned char*)&m[0], &mlen, (const unsigned char*)sm.data(), sm.size(),
                                              (const unsigned char*)pk.data()) == 0;
    }
    if (type.compare(0, 11, "ecdsa-sha2-") == 0 && algo == type) {
        std::string cn = r.str(), q = r.str();
        Reader sr(sig);
        std::string rs = sr.str(), ss = sr.str();
        if (!r.ok || !sr.ok) return false;
        mbedtls_ecp_group_id g = cn == "nistp256"   ? MBEDTLS_ECP_DP_SECP256R1
                                 : cn == "nistp384" ? MBEDTLS_ECP_DP_SECP384R1
                                 : cn == "nistp521" ? MBEDTLS_ECP_DP_SECP521R1
                                                    : MBEDTLS_ECP_DP_NONE;
        mbedtls_md_type_t mdt = cn == "nistp256" ? MBEDTLS_MD_SHA256 : cn == "nistp384" ? MBEDTLS_MD_SHA384 : MBEDTLS_MD_SHA512;
        if (g == MBEDTLS_ECP_DP_NONE) return false;
        std::string h = md_raw(mdt, data);
        mbedtls_ecp_group grp;
        mbedtls_ecp_point Q;
        mbedtls_mpi mr, ms;
        mbedtls_ecp_group_init(&grp);
        mbedtls_ecp_point_init(&Q);
        mbedtls_mpi_init(&mr);
        mbedtls_mpi_init(&ms);
        bool ok = mbedtls_ecp_group_load(&grp, g) == 0 &&
                  mbedtls_ecp_point_read_binary(&grp, &Q, (const unsigned char*)q.data(), q.size()) == 0 &&
                  mbedtls_mpi_read_binary(&mr, (const unsigned char*)rs.data(), rs.size()) == 0 &&
                  mbedtls_mpi_read_binary(&ms, (const unsigned char*)ss.data(), ss.size()) == 0 &&
                  mbedtls_ecdsa_verify(&grp, (const unsigned char*)h.data(), h.size(), &Q, &mr, &ms) == 0;
        mbedtls_ecp_group_free(&grp);
        mbedtls_ecp_point_free(&Q);
        mbedtls_mpi_free(&mr);
        mbedtls_mpi_free(&ms);
        return ok;
    }
    if (type == "ssh-rsa") {
        std::string e = r.str(), n = r.str();
        if (!r.ok) return false;
        mbedtls_md_type_t mdt = algo == "rsa-sha2-512"   ? MBEDTLS_MD_SHA512
                                : algo == "rsa-sha2-256" ? MBEDTLS_MD_SHA256
                                : algo == "ssh-rsa"      ? MBEDTLS_MD_SHA1
                                                         : MBEDTLS_MD_NONE;
        if (mdt == MBEDTLS_MD_NONE) return false;
        std::string h = md_raw(mdt, data);
        mbedtls_rsa_context rsa;
        mbedtls_rsa_init(&rsa);
        auto u = [](const std::string& x) { return (const unsigned char*)x.data(); };
        bool ok = mbedtls_rsa_import_raw(&rsa, u(n), n.size(), nullptr, 0, nullptr, 0, nullptr, 0, u(e), e.size()) == 0 &&
                  mbedtls_rsa_complete(&rsa) == 0 && sig.size() == mbedtls_rsa_get_len(&rsa) &&
                  mbedtls_rsa_pkcs1_verify(&rsa, mdt, (unsigned)h.size(), (const unsigned char*)h.data(),
                                           (const unsigned char*)sig.data()) == 0;
        mbedtls_rsa_free(&rsa);
        return ok;
    }
    return false;
}

}  // namespace ssh

}  // namespace oc::nxsh
