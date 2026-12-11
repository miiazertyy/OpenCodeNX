// nxsh_ssh.cpp — ssh, sshpass, ssh-keyscan and ssh-copy-id (Phase 6.5), and
// the SSH client scp and sftp use too (src/core/nxsh_sftp.cpp). On libssh2
// with Mbed TLS (src/third_party/libssh2), which does curve25519, ECDH and
// Diffie-Hellman key exchange, Ed25519, ECDSA and RSA keys, chacha20-poly1305,
// AES-GCM, AES-CTR and CBC, and compression.
//
// The commands take OpenSSH's options, read ~/.ssh/config the way ssh does
// (Host and Match blocks, the first value wins, Include) and print OpenSSH's
// messages. known_hosts works as OpenSSH's does, hashed entries and the
// warning for a changed key included. One difference: the console has no
// terminal for ssh to ask on, so with StrictHostKeyChecking=ask (the default)
// a host seen for the first time is added as with accept-new, and passwords
// and key passphrases come from sshpass or SSH_ASKPASS.
//
// Jump hosts (ProxyJump, -J) run the session over a direct-tcpip channel of
// the jump host's session, through libssh2's socket callbacks, as OpenSSH's
// "ssh -W" does. A ProxyCommand can't run a program here, so the commands
// made for it are done in place: ssh -W, and nc, ncat, connect-proxy and
// socat with their SOCKS4, SOCKS5 and HTTP CONNECT proxies. Port forwarding
// (-L, -R, -D) is in src/core/nxsh_sshfwd.cpp; ssh -f runs the connection
// on as a background process of the shell's. ssh-agent and ssh-add are in
// src/core/nxsh_sshagent.cpp: logins try the agent's keys first, and -A
// forwards the agent to the far side.
#include "nxsh_ssh.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <fnmatch.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <mbedtls/build_info.h>
#include <mbedtls/md.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <functional>
#include <mutex>
#include <set>

#include "nxsh_cmd.hpp"
#include "nxsh_tty.hpp"
#include "platform/platform.hpp"
#include "util.hpp"
#include "vfs.hpp"

namespace oc::nxsh::ssh {

// ─── Small things ────────────────────────────────────────────────────────────

namespace {

std::string lower(std::string s) {
    for (auto& ch : s) ch = (char)tolower((unsigned char)ch);
    return s;
}

void libssh2_once() {
    static bool done = [] {
        libssh2_init(0);
        return true;
    }();
    (void)done;
}

// The strings of an SSH blob (string, string, ...); false when it runs out.
bool blob_strings(const std::string& b, std::vector<std::string>& out, size_t max = 8) {
    size_t p = 0;
    while (p < b.size() && out.size() < max) {
        if (b.size() - p < 4) return false;
        uint32_t n = ((uint32_t)(unsigned char)b[p] << 24) | ((uint32_t)(unsigned char)b[p + 1] << 16) |
                     ((uint32_t)(unsigned char)b[p + 2] << 8) | (uint32_t)(unsigned char)b[p + 3];
        p += 4;
        if (b.size() - p < n) return false;
        out.push_back(b.substr(p, n));
        p += n;
    }
    return true;
}

std::string b64_nopad(const std::string& raw) {
    std::string s = base64_encode(raw);
    while (!s.empty() && s.back() == '=') s.pop_back();
    return s;
}

std::string md(mbedtls_md_type_t t, const std::string& data) {
    const mbedtls_md_info_t* info = mbedtls_md_info_from_type(t);
    unsigned char out[64];
    mbedtls_md(info, (const unsigned char*)data.data(), data.size(), out);
    return std::string((const char*)out, mbedtls_md_get_size(info));
}

std::string hmac_sha1(const std::string& key, const std::string& data) {
    const mbedtls_md_info_t* info = mbedtls_md_info_from_type(MBEDTLS_MD_SHA1);
    unsigned char out[20];
    mbedtls_md_hmac(info, (const unsigned char*)key.data(), key.size(), (const unsigned char*)data.data(), data.size(), out);
    return std::string((const char*)out, 20);
}

// ssh_config's keywords: every one OpenSSH knows (so a config file written for
// it reads), and which take several values.
struct Keyword {
    const char* name;
    bool multi;
};
const Keyword kKeywords[] = {
    {"addkeystoagent", false}, {"addressfamily", false}, {"batchmode", false}, {"bindaddress", false},
    {"bindinterface", false}, {"canonicaldomains", false}, {"canonicalizefallbacklocal", false},
    {"canonicalizehostname", false}, {"canonicalizemaxdots", false}, {"canonicalizepermittedcnames", false},
    {"casignaturealgorithms", false}, {"certificatefile", true}, {"channeltimeout", false},
    {"checkhostip", false}, {"ciphers", false}, {"clearallforwardings", false}, {"compression", false},
    {"connectionattempts", false}, {"connecttimeout", false}, {"controlmaster", false}, {"controlpath", false},
    {"controlpersist", false}, {"dynamicforward", true}, {"enableescapecommandline", false},
    {"enablesshkeysign", false}, {"escapechar", false}, {"exitonforwardfailure", false},
    {"fingerprinthash", false}, {"forkafterauthentication", false}, {"forwardagent", false},
    {"forwardx11", false}, {"forwardx11timeout", false}, {"forwardx11trusted", false}, {"gatewayports", false},
    {"globalknownhostsfile", false}, {"gssapiauthentication", false}, {"gssapidelegatecredentials", false},
    {"hashknownhosts", false}, {"hostbasedacceptedalgorithms", false}, {"hostbasedauthentication", false},
    {"hostkeyalgorithms", false}, {"hostkeyalias", false}, {"hostname", false}, {"identitiesonly", false},
    {"identityagent", false}, {"identityfile", true}, {"ignoreunknown", false}, {"ipqos", false},
    {"kbdinteractiveauthentication", false}, {"kbdinteractivedevices", false}, {"kexalgorithms", false},
    {"knownhostscommand", false}, {"localcommand", false}, {"localforward", true}, {"loglevel", false},
    {"logverbose", false}, {"macs", false}, {"nohostauthenticationforlocalhost", false},
    {"numberofpasswordprompts", false}, {"obscurekeystroketiming", false}, {"passwordauthentication", false},
    {"permitlocalcommand", false}, {"permitremoteopen", false}, {"pkcs11provider", false}, {"port", false},
    {"preferredauthentications", false}, {"proxycommand", false}, {"proxyjump", false},
    {"proxyusefdpass", false}, {"pubkeyacceptedalgorithms", false}, {"pubkeyacceptedkeytypes", false},
    {"pubkeyauthentication", false}, {"rekeylimit", false}, {"remotecommand", false}, {"remoteforward", true},
    {"requesttty", false}, {"requiredrsasize", false}, {"revokedhostkeys", false},
    {"securitykeyprovider", false}, {"sendenv", true}, {"serveraliveinterval", false},
    {"serveralivecountmax", false}, {"sessiontype", false}, {"setenv", false}, {"stdinnull", false},
    {"streamlocalbindmask", false}, {"streamlocalbindunlink", false}, {"stricthostkeychecking", false},
    {"syslogfacility", false}, {"tag", false}, {"tcpkeepalive", false}, {"tunnel", false},
    {"tunneldevice", false}, {"updatehostkeys", false}, {"user", false}, {"userknownhostsfile", false},
    {"verifyhostkeydns", false}, {"visualhostkey", false}, {"xauthlocation", false},
    {"challengeresponseauthentication", false}, {"keepalive", false}, {"hostkeyalgorithms", false},
};

const Keyword* keyword(const std::string& k) {
    for (auto& kw : kKeywords)
        if (k == kw.name) return &kw;
    return nullptr;
}

// The keywords whose value is the rest of the line, a command as written.
bool whole_line(const std::string& key) {
    return key == "proxycommand" || key == "remotecommand" || key == "localcommand" || key == "knownhostscommand";
}

// Splits a config line's arguments: spaces separate, double quotes group.
bool split_args(const std::string& s, std::vector<std::string>& out) {
    size_t i = 0;
    while (i < s.size()) {
        while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) i++;
        if (i >= s.size()) break;
        std::string a;
        if (s[i] == '"') {
            size_t e = s.find('"', i + 1);
            if (e == std::string::npos) return false;
            a = s.substr(i + 1, e - i - 1);
            i = e + 1;
        } else {
            while (i < s.size() && s[i] != ' ' && s[i] != '\t') a += s[i++];
        }
        out.push_back(a);
    }
    return true;
}

// Host patterns: "*" and "?", "!" negates (a negated match rules the host out).
// OpenSSH's match_pattern(): only * and ? are wildcards ("[host]:port" is literal).
bool match_pattern(const char* s, const char* p) {
    for (;;) {
        if (!*p) return !*s;
        if (*p == '*') {
            while (*p == '*') p++;
            if (!*p) return true;
            for (; *s; s++)
                if (match_pattern(s, p)) return true;
            return false;
        }
        if (!*s) return false;
        if (*p != '?' && *p != *s) return false;
        s++;
        p++;
    }
}

bool match_pattern_list(const std::string& name, const std::vector<std::string>& pats) {
    bool any = false;
    for (auto& p0 : pats) {
        for (auto& p : split(p0, ',', false)) {
            bool neg = !p.empty() && p[0] == '!';
            std::string pat = lower(neg ? p.substr(1) : p);
            if (match_pattern(lower(name).c_str(), pat.c_str())) {
                if (neg) return false;
                any = true;
            }
        }
    }
    return any;
}

bool yesno(const std::string& v, bool def) {
    std::string l = lower(v);
    if (l == "yes" || l == "true") return true;
    if (l == "no" || l == "false") return false;
    return def;
}

// Algorithm lists with OpenSSH's prefixes: +append, -remove, ^put first.
std::string algo_list(const std::string& spec, const std::string& defaults) {
    if (spec.empty()) return defaults;
    auto list = [](const std::string& s) { return split(s, ',', false); };
    std::vector<std::string> d = list(defaults);
    if (spec[0] == '+') {
        for (auto& a : list(spec.substr(1)))
            if (std::find(d.begin(), d.end(), a) == d.end()) d.push_back(a);
    } else if (spec[0] == '-') {
        std::vector<std::string> keep;
        for (auto& a : d) {
            bool drop = false;
            for (auto& p : list(spec.substr(1)))
                if (fnmatch(p.c_str(), a.c_str(), 0) == 0) drop = true;
            if (!drop) keep.push_back(a);
        }
        d = keep;
    } else if (spec[0] == '^') {
        std::vector<std::string> first = list(spec.substr(1));
        for (auto& a : d)
            if (std::find(first.begin(), first.end(), a) == first.end()) first.push_back(a);
        d = first;
    } else {
        d = list(spec);
    }
    return join(d, ",");
}

const char* kKexDefault =
    "curve25519-sha256,curve25519-sha256@libssh.org,ecdh-sha2-nistp256,ecdh-sha2-nistp384,ecdh-sha2-nistp521,"
    "diffie-hellman-group-exchange-sha256,diffie-hellman-group16-sha512,diffie-hellman-group18-sha512,"
    "diffie-hellman-group14-sha256";
const char* kHostKeyDefault =
    "ssh-ed25519,ecdsa-sha2-nistp256,ecdsa-sha2-nistp384,ecdsa-sha2-nistp521,rsa-sha2-512,rsa-sha2-256";
const char* kCipherDefault =
    "chacha20-poly1305@openssh.com,aes128-ctr,aes192-ctr,aes256-ctr,aes128-gcm@openssh.com,aes256-gcm@openssh.com";
const char* kMacDefault =
    "hmac-sha2-256-etm@openssh.com,hmac-sha2-512-etm@openssh.com,hmac-sha1-etm@openssh.com,hmac-sha2-256,"
    "hmac-sha2-512,hmac-sha1";

// The prefs libssh2 can do, in that order ("" when none of them).
std::string supported(LIBSSH2_SESSION* s, int method, const std::string& want) {
    const char** algs = nullptr;
    int n = libssh2_session_supported_algs(s, method, &algs);
    std::set<std::string> have;
    for (int i = 0; i < n; i++) have.insert(algs[i]);
    if (algs) libssh2_free(s, algs);
    std::vector<std::string> out;
    for (auto& a : split(want, ',', false))
        if (have.count(a)) out.push_back(a);
    return join(out, ",");
}

}  // namespace

// ─── Config ──────────────────────────────────────────────────────────────────

std::string Config::get(const std::string& key, const std::string& def) const {
    auto it = v.find(key);
    return it == v.end() || it->second.empty() ? def : it->second[0];
}

const std::vector<std::string>& Config::all(const std::string& key) const {
    static const std::vector<std::string> none;
    auto it = v.find(key);
    return it == v.end() ? none : it->second;
}

void Config::put(const std::string& key, const std::vector<std::string>& values) {
    // ProxyJump and ProxyCommand: whichever comes first rules the other out.
    if ((key == "proxyjump" && v.count("proxycommand")) || (key == "proxycommand" && v.count("proxyjump"))) return;
    const Keyword* kw = keyword(key);
    if (kw && kw->multi) {
        auto& list = v[key];
        list.insert(list.end(), values.begin(), values.end());
    } else if (!v.count(key)) {
        // A single-valued option keeps its words (UserKnownHostsFile, SetEnv
        // and the like take several on one line).
        v[key] = values;
    }
}

bool parse_option(Config& cfg, const std::string& text, std::string& err) {
    std::string t = trim(text);
    size_t sp = t.find_first_of(" \t=");
    if (sp == std::string::npos) {
        err = "no argument after keyword \"" + t + "\"";
        return false;
    }
    std::string key = lower(t.substr(0, sp));
    std::string rest = trim(t.substr(sp + 1));
    if (!rest.empty() && rest[0] == '=') rest = trim(rest.substr(1));
    if (!keyword(key)) {
        err = "Bad configuration option: " + key;
        return false;
    }
    std::vector<std::string> args;
    if (whole_line(key) && !rest.empty()) args = {rest};
    else if (!split_args(rest, args) || args.empty()) {
        err = "no argument after keyword \"" + key + "\"";
        return false;
    }
    if (key == "localforward" || key == "remoteforward" || key == "dynamicforward") {
        std::string spec;
        if (!forward_option(key, args, spec, err)) return false;
        args = {spec};
    }
    cfg.put(key, args);
    return true;
}

// ─── Destinations ────────────────────────────────────────────────────────────

bool parse_uri(const std::string& s, const std::string& scheme, Dest& d) {
    std::string pre = scheme + "://";
    if (s.compare(0, pre.size(), pre) != 0) return false;
    std::string rest = s.substr(pre.size());
    size_t slash = rest.find('/');
    std::string auth = rest.substr(0, slash);
    if (slash != std::string::npos) {
        d.path = rest.substr(slash + 1);
        d.has_path = true;
    }
    size_t at = auth.rfind('@');
    if (at != std::string::npos) {
        d.user = auth.substr(0, at);
        size_t semi = d.user.find(';');
        if (semi != std::string::npos) d.user.resize(semi);
        auth = auth.substr(at + 1);
    }
    if (!auth.empty() && auth[0] == '[') {
        size_t e = auth.find(']');
        if (e == std::string::npos) return false;
        d.host = auth.substr(1, e - 1);
        auth = auth.substr(e + 1);
        if (!auth.empty() && auth[0] == ':') d.port = atoi(auth.c_str() + 1);
    } else {
        size_t colon = auth.rfind(':');
        if (colon != std::string::npos) {
            d.port = atoi(auth.c_str() + colon + 1);
            auth.resize(colon);
        }
        d.host = auth;
    }
    return !d.host.empty();
}

bool parse_remote(const std::string& s, Dest& d) {
    if (parse_uri(s, "scp", d) || parse_uri(s, "sftp", d)) return true;
    // A colon before any slash makes it remote; [v6]:path too.
    size_t i = 0;
    if (!s.empty() && s[0] == '[') {
        size_t e = s.find(']');
        if (e != std::string::npos && e + 1 < s.size() && s[e + 1] == ':') i = e + 1;
    }
    size_t colon = s.find(':', i);
    size_t slash = s.find('/');
    if (colon == std::string::npos || colon == 0 || (slash != std::string::npos && slash < colon)) return false;
    std::string auth = s.substr(0, colon);
    d.path = s.substr(colon + 1);
    d.has_path = true;
    size_t at = auth.rfind('@');
    if (at != std::string::npos) {
        d.user = auth.substr(0, at);
        auth = auth.substr(at + 1);
    }
    if (auth.size() > 1 && auth[0] == '[' && auth.back() == ']') auth = auth.substr(1, auth.size() - 2);
    d.host = auth;
    return !d.host.empty();
}

// ─── Users and passwords ─────────────────────────────────────────────────────

std::string local_user(Cmd& c) {
    std::string u = c.sh->get("USER");
    if (u.empty()) u = c.sh->get("LOGNAME");
    return u.empty() ? "switch" : u;
}

std::string home_dir(Cmd& c) {
    std::string h = c.sh->get("HOME");
    return h.empty() ? vfs::home() : h;
}

PassGiver& pass_giver() {
    static thread_local PassGiver g;
    return g;
}

// ─── Fingerprints, key facts, randomart ──────────────────────────────────────

std::string fingerprint_sha256(const std::string& blob) { return "SHA256:" + b64_nopad(md(MBEDTLS_MD_SHA256, blob)); }

std::string fingerprint_md5(const std::string& blob) {
    std::string d = md(MBEDTLS_MD_MD5, blob), s = "MD5";
    static const char* hex = "0123456789abcdef";
    for (unsigned char ch : d) {
        s += ':';
        s += hex[ch >> 4];
        s += hex[ch & 15];
    }
    return s;
}

std::string blob_type(const std::string& blob) {
    std::vector<std::string> f;
    blob_strings(blob, f, 1);
    return f.empty() ? "" : f[0];
}

std::string key_type_label(const std::string& type) {
    if (type == "ssh-ed25519") return "ED25519";
    if (type.compare(0, 10, "ecdsa-sha2") == 0) return "ECDSA";
    if (type == "ssh-rsa" || type.compare(0, 8, "rsa-sha2") == 0) return "RSA";
    if (type == "ssh-dss") return "DSA";
    if (type == "sk-ssh-ed25519@openssh.com") return "ED25519-SK";
    if (type == "sk-ecdsa-sha2-nistp256@openssh.com") return "ECDSA-SK";
    return "UNKNOWN";
}

int key_bits(const std::string& blob) {
    std::vector<std::string> f;
    blob_strings(blob, f, 3);
    if (f.empty()) return 0;
    if (f[0] == "ssh-ed25519") return 256;
    if (f[0] == "ecdsa-sha2-nistp256") return 256;
    if (f[0] == "ecdsa-sha2-nistp384") return 384;
    if (f[0] == "ecdsa-sha2-nistp521") return 521;
    if (f[0] == "ssh-rsa" && f.size() >= 3) {
        const std::string& n = f[2];
        size_t i = 0;
        while (i < n.size() && n[i] == 0) i++;
        if (i == n.size()) return 0;
        int bits = (int)(n.size() - i - 1) * 8;
        for (unsigned char top = (unsigned char)n[i]; top; top >>= 1) bits++;
        return bits;
    }
    return 0;
}

// OpenSSH's sshkey.c fingerprint_randomart(): a bishop walks a 17×9 board,
// two bits of the digest a step, and each square shows how often it was
// stepped on.
std::string randomart(const std::string& digest, const std::string& title, const std::string& hash_name) {
    const int X = 17, Y = 9;
    const std::string augment = " .o+=*BOX@%&#/^SE";
    const int len = (int)augment.size() - 1;
    int field[X][Y] = {};
    int x = X / 2, y = Y / 2;
    for (unsigned char input : digest) {
        for (int b = 0; b < 4; b++) {
            x += (input & 1) ? 1 : -1;
            y += (input & 2) ? 1 : -1;
            x = std::max(x, 0);
            y = std::max(y, 0);
            x = std::min(x, X - 1);
            y = std::min(y, Y - 1);
            if (field[x][y] < len - 2) field[x][y]++;
            input >>= 2;
        }
    }
    field[X / 2][Y / 2] = len - 1;
    field[x][y] = len;
    auto centred = [&](const std::string& t) {
        std::string s = "[" + t + "]";
        if ((int)s.size() > X) s = s.substr(0, X);
        int pad = (X - (int)s.size()) / 2;
        return std::string(pad, '-') + s + std::string(X - pad - s.size(), '-');
    };
    std::string out = "+" + centred(title) + "+\n";
    for (int yy = 0; yy < Y; yy++) {
        out += '|';
        for (int xx = 0; xx < X; xx++) out += augment[std::min(field[xx][yy], len)];
        out += "|\n";
    }
    out += "+" + centred(hash_name) + "+";
    return out;
}

// ─── known_hosts names ───────────────────────────────────────────────────────

std::string known_host_name(const std::string& host, int port) {
    if (port == 22 || port <= 0) return host;
    return "[" + host + "]:" + std::to_string(port);
}

bool known_host_matches(const std::string& field, const std::string& name) {
    if (field.compare(0, 3, "|1|") == 0) {
        size_t bar = field.find('|', 3);
        if (bar == std::string::npos) return false;
        std::string salt = base64_decode(field.substr(3, bar - 3));
        std::string hash = base64_decode(field.substr(bar + 1));
        return !salt.empty() && hmac_sha1(salt, name) == hash;
    }
    return match_pattern_list(name, {field});
}

std::string hash_known_host(const std::string& name) {
    unsigned char salt[20];
    platform::random_bytes(salt, sizeof salt);
    std::string s((const char*)salt, sizeof salt);
    return "|1|" + base64_encode(s) + "|" + base64_encode(hmac_sha1(s, name));
}

// ─── The client ──────────────────────────────────────────────────────────────

namespace {
struct TimedOut {};
thread_local int64_t g_deadline = 0;   // ConnectTimeout during the handshake
}  // namespace

Client::Client(Cmd& cmd, const Settings& settings) : c(cmd), st(settings) { libssh2_once(); }

Client::~Client() {
    if (s) {
        libssh2_session_disconnect(s, "disconnected by user");
        libssh2_session_free(s);
    }
    // The channel through the jump host, then the jump host (jump's own
    // destructor) and its socket.
    if (tunnel)
        for (int i = 0; i < 100 && libssh2_channel_free(tunnel) == LIBSSH2_ERROR_EAGAIN; i++) {
            struct pollfd p = {fd, POLLIN, 0};
            poll(&p, 1, 10);
        }
    if (fd >= 0 && own_fd) close(fd);
}

// While the terminal is raw (a session with a terminal on the far side),
// messages end their lines with \r\n themselves, as ssh's log does.
static std::string eol(Cmd& c) { return c.sh->opt.tty && c.sh->opt.tty->raw() ? "\r\n" : "\n"; }

void Client::debug(int level, const std::string& msg) {
    if (st.verbose >= level) live_err(c, "debug" + std::to_string(level) + ": " + msg + eol(c));
}

void Client::say(const std::string& msg) {
    std::string ll = lower(cfg.get("loglevel"));
    if (!st.quiet && ll != "quiet" && ll != "fatal" && ll != "error") live_err(c, msg + eol(c));
}

void Client::error(const std::string& msg) {
    if (lower(cfg.get("loglevel")) != "quiet") live_err(c, msg + eol(c));
}

std::string Client::last_error() {
    char* msg = nullptr;
    if (!s) return "";
    libssh2_session_last_error(s, &msg, nullptr, 0);
    return msg ? msg : "";
}

void Client::wait_socket(int max_ms) {
    short ev = POLLIN;
    if (s) {
        int dir = libssh2_session_block_directions(s);
        ev = 0;
        if (dir & LIBSSH2_SESSION_BLOCK_INBOUND) ev |= POLLIN;
        if (dir & LIBSSH2_SESSION_BLOCK_OUTBOUND) ev |= POLLOUT;
        if (!ev) ev = POLLIN;
    }
    int64_t start = now_ms();
    for (;;) {
        if (!c.alive()) throw Stop{};
        if (g_deadline && now_ms() > g_deadline) throw TimedOut{};
        // Through a jump host the bytes may already wait in its channel, where
        // the socket says nothing of them: look there, and poll in short slices.
        if (tunnel && (libssh2_poll_channel_read(tunnel, 0) || libssh2_channel_eof(tunnel))) return;
        struct pollfd p = {fd, ev, 0};
        int slice = tunnel ? 20 : 100;
        if (max_ms >= 0) slice = (int)std::min<int64_t>(slice, std::max<int64_t>(0, max_ms - (now_ms() - start)));
        int r = poll(&p, 1, slice);
        if (r != 0) return;
        if (max_ms >= 0 && now_ms() - start >= max_ms) return;
    }
}

bool Client::read_config(const std::string& vpath, bool user_file, int depth) {
    std::string data;
    if (!vfs::read_file(vpath, data)) {
        if (!user_file) {
            error("Can't open user config file " + vpath + ": No such file or directory");
            return false;
        }
        return true;
    }
    debug(1, "Reading configuration data " + vpath);
    bool active = true;   // before any Host line, everything applies
    int lineno = 0;
    int bad = 0;
    for (auto& raw : split(data, '\n')) {
        lineno++;
        std::string line = trim(raw);
        if (line.empty() || line[0] == '#') continue;
        size_t sp = line.find_first_of(" \t=");
        std::string key = lower(line.substr(0, sp));
        std::string rest = sp == std::string::npos ? "" : trim(line.substr(sp + 1));
        if (!rest.empty() && rest[0] == '=') rest = trim(rest.substr(1));
        std::vector<std::string> args;
        if (!split_args(rest, args)) {
            error(vpath + " line " + std::to_string(lineno) + ": invalid quotes");
            return false;
        }
        if (key == "host") {
            active = match_pattern_list(host, args);
            if (active) debug(1, vpath + " line " + std::to_string(lineno) + ": Applying options for " + host);
            continue;
        }
        if (key == "match") {
            // all, host, originalhost, user, localuser; exec and the rest don't match here.
            active = true;
            for (size_t i = 0; i < args.size(); i++) {
                std::string crit = lower(args[i]);
                bool neg = !crit.empty() && crit[0] == '!';
                if (neg) crit = crit.substr(1);
                bool m = false;
                if (crit == "all") m = true;
                else if (i + 1 < args.size()) {
                    std::string val = args[++i];
                    if (crit == "host") m = match_pattern_list(cfg.get("hostname", host), {val});
                    else if (crit == "originalhost") m = match_pattern_list(host, {val});
                    else if (crit == "user") m = match_pattern_list(cfg.get("user", local_user(c)), {val});
                    else if (crit == "localuser") m = match_pattern_list(local_user(c), {val});
                }
                if (neg) m = !m;
                if (!m) active = false;
            }
            continue;
        }
        if (key == "include") {
            if (!active) continue;
            for (auto& f : args) {
                std::string p = f;
                if (p.compare(0, 2, "~/") == 0) p = home_dir(c) + p.substr(1);
                else if (p.empty() || p[0] != '/') p = home_dir(c) + "/.ssh/" + p;
                if (depth < 16 && !read_config(p, true, depth + 1)) return false;
            }
            continue;
        }
        if (!keyword(key)) {
            error(vpath + ": line " + std::to_string(lineno) + ": Bad configuration option: " + key);
            bad++;
            continue;
        }
        if (args.empty()) {
            error(vpath + " line " + std::to_string(lineno) + ": no argument after keyword \"" + key + "\"");
            bad++;
            continue;
        }
        if (key == "localforward" || key == "remoteforward" || key == "dynamicforward") {
            std::string spec, why;
            if (!forward_option(key, args, spec, why)) {
                error(vpath + " line " + std::to_string(lineno) + ": " + why);
                bad++;
                continue;
            }
            args = {spec};
        }
        if (active) cfg.put(key, whole_line(key) ? std::vector<std::string>{rest} : args);
    }
    if (bad) {
        error(vpath + ": terminating, " + std::to_string(bad) + " bad configuration options");
        return false;
    }
    return true;
}

bool Client::configure(const std::string& h, const std::string& u, int p) {
    host = h;
    cfg = st.cfg;
    if (!u.empty()) cfg.put("user", {u});
    if (p > 0) cfg.put("port", {std::to_string(p)});
    if (st.config_file != "none") {
        std::string f = st.config_file.empty() ? home_dir(c) + "/.ssh/config" : vfs::normalize(c.sh->cwd, st.config_file);
        if (!read_config(f, st.config_file.empty(), 0)) return false;
    }
    std::string hn = cfg.get("hostname", host);
    std::string expanded;
    for (size_t i = 0; i < hn.size(); i++) {
        if (hn[i] == '%' && i + 1 < hn.size()) {
            char k = hn[++i];
            if (k == 'h') expanded += host;
            else if (k == '%') expanded += '%';
            else expanded += std::string("%") + k;
        } else {
            expanded += hn[i];
        }
    }
    hostname = lower(expanded);
    user = cfg.get("user", local_user(c));
    std::string ps = cfg.get("port", "22");
    port = atoi(ps.c_str());
    if (port <= 0 || port > 65535) {
        error("Bad port '" + ps + "'");
        return false;
    }
    return true;
}

bool Client::tcp_connect() {
    std::string addr, why;
    int err = 0;
    int sfd = tcp_to(hostname, port, addr, err, why);
    if (sfd < 0) {
        if (!why.empty()) error(st.prog + ": Could not resolve hostname " + hostname + ": " + why);
        else error(st.prog + ": connect to host " + hostname + " port " + std::to_string(port) + ": " + strerror(err));
        return false;
    }
    fd = sfd;
    ip = addr;
    peer_port = port;
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, 1 /* TCP_NODELAY */, &one, sizeof one);
    debug(1, "Connection established.");
    return true;
}

// A TCP connection to h:p, as ssh makes them (ConnectTimeout,
// ConnectionAttempts, AddressFamily): the non-blocking socket, or -1 with
// errno in err, or the resolver's message in why.
int Client::tcp_to(const std::string& h, int p, std::string& out_addr, int& err, std::string& why) {
    struct addrinfo hints = {}, *res = nullptr;
    std::string af = lower(cfg.get("addressfamily", "any"));
    hints.ai_family = af == "inet" ? AF_INET : af == "inet6" ? AF_INET6 : AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    std::string ps = std::to_string(p);
    int r = getaddrinfo(h.c_str(), ps.c_str(), &hints, &res);
    if (r != 0 || !res) {
        why = gai_strerror(r);
        return -1;
    }
    int fd = -1;
    int timeout_s = atoi(cfg.get("connecttimeout", "0").c_str());
    int attempts = std::max(1, atoi(cfg.get("connectionattempts", "1").c_str()));
    int last_err = ECONNREFUSED;
    for (int attempt = 0; attempt < attempts && fd < 0; attempt++) {
        for (struct addrinfo* ai = res; ai && fd < 0; ai = ai->ai_next) {
            char addr[INET6_ADDRSTRLEN] = "";
            if (ai->ai_family == AF_INET)
                inet_ntop(AF_INET, &((struct sockaddr_in*)ai->ai_addr)->sin_addr, addr, sizeof addr);
            else if (ai->ai_family == AF_INET6)
                inet_ntop(AF_INET6, &((struct sockaddr_in6*)ai->ai_addr)->sin6_addr, addr, sizeof addr);
            debug(1, "Connecting to " + h + " [" + addr + "] port " + ps + ".");
            int sfd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
            if (sfd < 0) {
                last_err = errno;
                continue;
            }
            fcntl(sfd, F_SETFL, fcntl(sfd, F_GETFL, 0) | O_NONBLOCK);
            int e = ::connect(sfd, ai->ai_addr, ai->ai_addrlen);
            if (e != 0 && errno == EINPROGRESS) {
                int64_t start = now_ms();
                struct pollfd p = {sfd, POLLOUT, 0};
                for (;;) {
                    if (!c.alive()) {
                        close(sfd);
                        freeaddrinfo(res);
                        throw Stop{};
                    }
                    int pr = poll(&p, 1, 100);
                    if (pr > 0) {
                        int soerr = 0;
                        socklen_t len = sizeof soerr;
                        getsockopt(sfd, SOL_SOCKET, SO_ERROR, &soerr, &len);
                        e = soerr ? -1 : 0;
                        if (soerr) errno = soerr;
                        break;
                    }
                    if (pr < 0) {
                        e = -1;
                        break;
                    }
                    if (timeout_s > 0 && now_ms() - start >= timeout_s * 1000LL) {
                        e = -1;
                        errno = ETIMEDOUT;
                        break;
                    }
                }
            }
            if (e != 0) {
                last_err = errno;
                debug(1, std::string("connect to address ") + addr + " port " + ps + ": " + strerror(errno));
                close(sfd);
                continue;
            }
            fd = sfd;
            out_addr = addr;
        }
    }
    freeaddrinfo(res);
    if (fd < 0) err = last_err;
    return fd;
}

std::vector<std::string> Client::known_files() const {
    std::vector<std::string> files;
    const auto& list = cfg.all("userknownhostsfile");
    if (list.empty()) {
        files.push_back(home_dir(c) + "/.ssh/known_hosts");
        files.push_back(home_dir(c) + "/.ssh/known_hosts2");
    } else {
        for (auto& f : list) {
            if (lower(f) == "none") return {};
            std::string p = f;
            if (p.compare(0, 2, "~/") == 0) p = home_dir(c) + p.substr(1);
            files.push_back(vfs::normalize(c.sh->cwd, p));
        }
    }
    return files;
}

bool Client::check_host_key() {
    size_t len = 0;
    int type = 0;
    const char* key = libssh2_session_hostkey(s, &len, &type);
    if (!key) {
        error("no hostkey alg");
        return false;
    }
    std::string blob(key, len), ktype = blob_type(blob), label = key_type_label(ktype);
    std::string fp = fingerprint_sha256(blob);
    debug(1, "Server host key: " + ktype + " " + fp);
    std::string alias = cfg.get("hostkeyalias");
    std::string name = alias.empty() ? known_host_name(hostname, port) : alias;
    std::string strict = lower(cfg.get("stricthostkeychecking", "ask"));
    bool batch = yesno(cfg.get("batchmode", "no"), false);
    std::vector<std::string> files = known_files();
    std::string bad_file;
    int bad_line = 0;
    for (auto& f : files) {
        std::string data;
        if (!vfs::read_file(f, data)) continue;
        int n = 0;
        for (auto& raw : split(data, '\n')) {
            n++;
            std::string line = trim(raw);
            if (line.empty() || line[0] == '#') continue;
            std::vector<std::string> w;
            split_args(line, w);
            std::string marker;
            if (!w.empty() && w[0][0] == '@') {
                marker = w[0];
                w.erase(w.begin());
            }
            if (w.size() < 3 || !known_host_matches(w[0], name)) continue;
            if (marker == "@cert-authority") continue;
            std::string kb = base64_decode(w[2]);
            if (marker == "@revoked") {
                if (kb == blob) {
                    error("Host key " + ktype + " " + fp + " revoked by file " + f);
                    return false;
                }
                continue;
            }
            if (blob_type(kb) != ktype) continue;
            if (kb == blob) {
                debug(1, "Host '" + name + "' is known and matches the " + label + " host key.");
                debug(1, "Found key in " + f + ":" + std::to_string(n));
                return true;
            }
            if (bad_file.empty()) {
                bad_file = f;
                bad_line = n;
            }
        }
    }
    if (!bad_file.empty()) {
        error("@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@");
        error("@    WARNING: REMOTE HOST IDENTIFICATION HAS CHANGED!     @");
        error("@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@");
        error("IT IS POSSIBLE THAT SOMEONE IS DOING SOMETHING NASTY!");
        error("Someone could be eavesdropping on you right now (man-in-the-middle attack)!");
        error("It is also possible that a host key has just been changed.");
        error("The fingerprint for the " + label + " key sent by the remote host is\n" + fp + ".");
        error("Please contact your system administrator.");
        error("Add correct host key in " + files[0] + " to get rid of this message.");
        error("Offending " + label + " key in " + bad_file + ":" + std::to_string(bad_line));
        error("  remove with:");
        error("  ssh-keygen -f '" + bad_file + "' -R '" + name + "'");
        if (strict == "no" || strict == "off") {
            error("Password authentication is disabled to avoid man-in-the-middle attacks.");
            error("Keyboard-interactive authentication is disabled to avoid man-in-the-middle attacks.");
            cfg.v["passwordauthentication"] = {"no"};
            cfg.v["kbdinteractiveauthentication"] = {"no"};
            return true;
        }
        error(label + " host key for " + name + " has changed and you have requested strict checking.");
        return false;
    }
    if (strict == "yes" || (strict == "ask" && batch)) {
        if (strict == "yes")
            error("No " + label + " host key is known for " + name + " and you have requested strict checking.");
        return false;
    }
    if (strict == "ask" && c.sh->opt.tty) {
        // At a terminal, ssh asks; elsewhere a new host is added as with
        // accept-new, as no one could answer.
        std::string addr = ip.empty() || ip == "UNKNOWN" ? "<no hostip for proxy command>"
                         : port == 22 ? ip : "[" + ip + "]:" + std::to_string(port);
        std::vector<std::string> others;
        for (auto& f : files) {
            std::string data;
            if (!vfs::read_file(f, data)) continue;
            int n = 0;
            for (auto& raw : split(data, '\n')) {
                n++;
                std::vector<std::string> w;
                split_args(trim(raw), w);
                if (!w.empty() && w[0][0] == '@') w.erase(w.begin());
                if (w.size() < 3 || base64_decode(w[2]) != blob) continue;
                others.push_back(f + ":" + std::to_string(n) + ": " + (w[0][0] == '|' ? "[hashed name]" : w[0]));
            }
        }
        std::string msg = "The authenticity of host '" + name + " (" + addr + ")' can't be established.\n" + label +
                          " key fingerprint is " + fp + ".\n";
        if (others.empty()) {
            msg += "This key is not known by any other names.\n";
        } else {
            msg += "This host key is known by the following other names/addresses:\n";
            for (size_t i = 0; i < others.size() && i < 8; i++) msg += "    " + others[i] + "\n";
            if (others.size() > 8) msg += "    (" + std::to_string(others.size() - 8) + " additional names omitted)\n";
        }
        msg += "Are you sure you want to continue connecting (yes/no/[fingerprint])? ";
        for (;;) {
            std::string a;
            if (!ask(msg, false, a, true)) return false;
            a = trim(a);
            a = a.substr(0, a.find_first_of(" \t"));
            if (a.empty() || lower(a) == "no") return false;
            if (lower(a) == "yes" || a == fp) break;
            msg = "Please type 'yes', 'no' or the fingerprint: ";
        }
    }
    if (files.empty()) return true;
    std::string entry = yesno(cfg.get("hashknownhosts", "no"), false) ? hash_known_host(name) : name;
    std::string line = entry + " " + ktype + " " + base64_encode(blob) + "\n";
    std::string f = files[0], old, err;
    try {
        c.before_write(f);
    } catch (...) {
        error("Failed to add the host to the list of known hosts (" + f + ").");
        return true;
    }
    vfs::mkdirs(vfs::dirname(f), &err);
    if (vfs::read_file(f, old) && !old.empty() && old.back() != '\n') line = "\n" + line;
    if (!vfs::write_file(f, line, true, &err)) {
        error("Failed to add the host to the list of known hosts (" + f + ").");
        return true;
    }
    say("Warning: Permanently added '" + name + "' (" + label + ") to the list of known hosts.");
    return true;
}

bool Client::ask(const std::string& prompt, bool passphrase, std::string& answer, bool echo) {
    (void)passphrase;
    PassGiver& g = pass_giver();
    if (!echo && g.active && prompt.find(g.prompt) != std::string::npos) {
        answer = g.password;
        return true;
    }
    std::string askpass = c.sh->get("SSH_ASKPASS"), req = c.sh->get("SSH_ASKPASS_REQUIRE");
    bool display = !c.sh->get("DISPLAY").empty();
    if (Tty* t = c.sh->opt.tty) {
        // A person at the terminal answers, unless SSH_ASKPASS_REQUIRE says
        // otherwise (read_passphrase()).
        if (askpass.empty() || req == "never" || !(req == "force" || (req == "prefer" && display))) {
            live_out(c);
            Tty::LineOpts lo;
            lo.echo = echo;
            bool intr = false;
            std::string a;
            if (!t->read_line(prompt, a, lo, &intr) || intr) {
                t->interrupted = true;   // as SIGINT: ssh stops
                return false;
            }
            answer = a;
            return true;
        }
    }
    if (!askpass.empty() && req != "never" && (req == "force" || req == "prefer" || display)) {
        std::string out;
        int stt = c.sh->run_argv({askpass, prompt}, nullptr, false, out);
        if (stt != 0) return false;
        while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) out.pop_back();
        answer = out;
        return true;
    }
    return false;
}

void kbd_callback(const char*, int, const char*, int, int num_prompts, const LIBSSH2_USERAUTH_KBDINT_PROMPT* prompts,
                  LIBSSH2_USERAUTH_KBDINT_RESPONSE* responses, void** abstract) {
    Client* cl = (Client*)*abstract;
    for (int i = 0; i < num_prompts; i++) {
        std::string p((const char*)prompts[i].text, prompts[i].length), a;
        // The usual "Password: " prompt is answered with the password.
        if (!cl->have_password) cl->have_password = cl->ask(cl->user + "@" + cl->hostname + "'s password: ", false, cl->password);
        if (p.find("assword") != std::string::npos && cl->have_password) a = cl->password;
        else if (!cl->ask(p, false, a)) a.clear();
        responses[i].text = (char*)malloc(a.size() + 1);
        if (responses[i].text) {
            memcpy(responses[i].text, a.c_str(), a.size() + 1);
            responses[i].length = (unsigned)a.size();
        }
    }
}

bool Client::authenticate() {
    const char* list = call_ptr([&] { return libssh2_userauth_list(s, user.c_str(), (unsigned)user.size()); });
    if (!list) {
        if (libssh2_userauth_authenticated(s)) {
            debug(1, "Authenticated to " + hostname + " " + auth_where() + " using \"none\".");
            return true;
        }
        error(st.prog + ": " + last_error());
        return false;
    }
    std::string methods = list;
    {
        char* banner = nullptr;
        if (libssh2_userauth_banner(s, &banner) == 0 && banner && *banner) say(std::string(banner));
    }
    std::vector<std::string> server = split(methods, ',', false);
    auto offered = [&](const std::string& m) { return std::find(server.begin(), server.end(), m) != server.end(); };
    std::string order = cfg.get("preferredauthentications", "publickey,keyboard-interactive,password");
    for (auto& method : split(order, ',', false)) {
        if (!offered(method)) continue;
        debug(1, "Authentications that can continue: " + methods);
        debug(1, "Next authentication method: " + method);
        if (method == "publickey") {
            if (!yesno(cfg.get("pubkeyauthentication", "yes"), true)) continue;
            std::vector<std::string> ids = cfg.all("identityfile");
            bool given = !ids.empty();
            if (!given) {
                for (const char* n : {"id_rsa", "id_ecdsa", "id_ecdsa_sk", "id_ed25519", "id_ed25519_sk"})
                    ids.push_back(std::string("~/.ssh/") + n);
            }
            // The agent's keys first (with IdentitiesOnly, those of the
            // identity files only), then the files it doesn't hold.
            auto pub_of = [&](const std::string& id) {
                std::string p = id, text, blob, comment;
                if (p == "~" || p.compare(0, 2, "~/") == 0) p = home_dir(c) + p.substr(1);
                std::string vp = vfs::normalize(c.sh->cwd, p);
                if ((vfs::read_file(vp + ".pub", text) || vfs::read_file(vp, text)) && public_key_of(text, blob, comment))
                    return blob;
                return std::string();
            };
            std::vector<std::string> only, tried;
            if (yesno(cfg.get("identitiesonly", "no"), false) && given)
                for (auto& id : ids) {
                    std::string b = pub_of(id);
                    if (!b.empty()) only.push_back(b);
                }
            if (agent_auth(only, tried)) return true;
            for (auto& id : ids) {
                if (!tried.empty()) {
                    std::string b = pub_of(id);
                    if (!b.empty() && std::find(tried.begin(), tried.end(), b) != tried.end()) continue;
                }
                std::string p;
                for (size_t i = 0; i < id.size(); i++) {
                    if (id[i] == '%' && i + 1 < id.size()) {
                        char k = id[++i];
                        if (k == 'd') p += home_dir(c);
                        else if (k == 'u') p += local_user(c);
                        else if (k == 'h') p += hostname;
                        else if (k == 'r') p += user;
                        else if (k == '%') p += '%';
                        else p += std::string("%") + k;
                    } else {
                        p += id[i];
                    }
                }
                if (p == "~" || p.compare(0, 2, "~/") == 0) p = home_dir(c) + p.substr(1);
                std::string vp = vfs::normalize(c.sh->cwd, p), data;
                if (!vfs::read_file(vp, data)) {
                    if (given) say("Warning: Identity file " + p + " not accessible: No such file or directory.");
                    continue;
                }
                std::string pass;
                bool encrypted = data.find("ENCRYPTED") != std::string::npos;
                if (data.find("BEGIN OPENSSH PRIVATE KEY") != std::string::npos) {
                    // ciphername "none" sits right after the magic.
                    std::string body;
                    for (auto& l : split(data, '\n'))
                        if (l.find("-----") == std::string::npos) body += trim(l);
                    std::string raw = base64_decode(body);
                    encrypted = raw.size() > 19 && raw.compare(15, 4, std::string("\0\0\0\4", 4)) == 0
                                    ? raw.compare(19, 4, "none") != 0
                                    : true;
                }
                debug(1, "Trying private key: " + p);
                if (encrypted && !ask("Enter passphrase for key '" + p + "': ", true, pass)) {
                    debug(1, "no passphrase given, try next key");
                    continue;
                }
                int rc = call([&] {
                    return libssh2_userauth_publickey_frommemory(s, user.c_str(), user.size(), nullptr, 0, data.data(),
                                                                 data.size(), encrypted ? pass.c_str() : nullptr);
                });
                if (rc == 0) {
                    debug(1, "Authenticated to " + hostname + " " + auth_where() +
                                 " using \"publickey\".");
                    return true;
                }
                if (rc == LIBSSH2_ERROR_KEYFILE_AUTH_FAILED || rc == LIBSSH2_ERROR_FILE || rc == LIBSSH2_ERROR_PROTO)
                    debug(1, "Load key \"" + p + "\": " + last_error());
            }
        } else if (method == "keyboard-interactive") {
            if (!yesno(cfg.get("kbdinteractiveauthentication", cfg.get("challengeresponseauthentication", "yes")), true))
                continue;
            if (!have_password && !ask(user + "@" + hostname + "'s password: ", false, password)) continue;
            have_password = true;
            int rc = call([&] {
                return libssh2_userauth_keyboard_interactive_ex(s, user.c_str(), (unsigned)user.size(), kbd_callback);
            });
            if (rc == 0) {
                debug(1, "Authenticated to " + hostname + " " + auth_where() +
                             " using \"keyboard-interactive\".");
                return true;
            }
            if (pass_giver().active) {
                pass_giver().active = false;   // sshpass: the password was wrong
                pass_giver().password = "\x01rejected";
                break;
            }
        } else if (method == "password") {
            if (!yesno(cfg.get("passwordauthentication", "yes"), true)) continue;
            int tries = std::max(1, atoi(cfg.get("numberofpasswordprompts", "3").c_str()));
            bool from_sshpass = false;
            for (int t = 0; t < tries; t++) {
                if (!have_password) {
                    from_sshpass = pass_giver().active;
                    if (!ask(user + "@" + hostname + "'s password: ", false, password)) break;
                    have_password = true;
                } else {
                    from_sshpass = pass_giver().active;
                }
                int rc = call([&] {
                    return libssh2_userauth_password_ex(s, user.c_str(), (unsigned)user.size(), password.c_str(),
                                                        (unsigned)password.size(), nullptr);
                });
                if (rc == 0) {
                    debug(1, "Authenticated to " + hostname + " " + auth_where() +
                                 " using \"password\".");
                    return true;
                }
                have_password = false;
                if (from_sshpass) {
                    pass_giver().active = false;
                    pass_giver().password = "\x01rejected";
                    break;
                }
                if (t + 1 < tries) error("Permission denied, please try again.");
            }
        }
    }
    error(user + "@" + hostname + ": Permission denied (" + methods + ").");
    return false;
}

bool Client::open() {
    if (!handshake()) return false;
    if (!check_host_key()) {
        error("Host key verification failed.");
        return false;
    }
    if (!authenticate()) return false;
    int alive = atoi(cfg.get("serveraliveinterval", "0").c_str());
    if (alive > 0) libssh2_keepalive_config(s, 1, (unsigned)alive);
    return true;
}

// ─── ssh's options ───────────────────────────────────────────────────────────

namespace {

const char* kSshUsage =
    "usage: ssh [-46AaCfGgKkMNnqsTtVvXxYy] [-B bind_interface] [-b bind_address]\n"
    "           [-c cipher_spec] [-D [bind_address:]port] [-E log_file]\n"
    "           [-e escape_char] [-F configfile] [-I pkcs11] [-i identity_file]\n"
    "           [-J destination] [-L address] [-l login_name] [-m mac_spec]\n"
    "           [-O ctl_cmd] [-o option] [-P tag] [-p port] [-R address]\n"
    "           [-S ctl_path] [-W host:port] [-w local_tun[:remote_tun]]\n"
    "           destination [command [argument ...]]\n"
    "       ssh [-Q query_option]\n";

std::string version_line() {
    return std::string("OpenCodeNX ssh, libssh2 ") + LIBSSH2_VERSION + ", Mbed TLS " + MBEDTLS_VERSION_STRING;
}

// Reads ssh's options (they may follow the destination too, until the
// command starts). Returns -1 to go on, or an exit status.
struct SshArgs {
    Settings st;
    std::string dest;
    std::vector<std::string> command;
    int tflag = 0;
    bool no_tty = false, no_command = false, subsystem = false, print_config = false;
    std::string query;
    std::string stdio_fwd;   // -W host:port
    bool fork_bg = false;    // -f
    bool no_stdin = false;   // -n
};

int parse_ssh_args(Cmd& c, SshArgs& a) {
    const std::string with_arg = "BbcDEeFIiJLlmOoPpQRSWw";
    size_t i = 1;
    bool ended = false;
    while (i < c.args.size()) {
        const std::string& w = c.args[i];
        if (!ended && w == "--") {
            ended = true;
            i++;
            continue;
        }
        if (ended || w.size() < 2 || w[0] != '-') {
            if (a.dest.empty()) {
                a.dest = w;
                i++;
                continue;
            }
            a.command.assign(c.args.begin() + (long)i, c.args.end());
            break;
        }
        for (size_t k = 1; k < w.size(); k++) {
            char o = w[k];
            if (with_arg.find(o) != std::string::npos) {
                std::string val;
                if (k + 1 < w.size()) val = w.substr(k + 1);
                else if (i + 1 < c.args.size()) val = c.args[++i];
                else {
                    live_err(c, std::string("ssh: option requires an argument -- ") + o + "\n" + kSshUsage);
                    return 255;
                }
                k = w.size();
                std::string err;
                switch (o) {
                case 'p': a.st.cfg.put("port", {val}); break;
                case 'l': a.st.cfg.put("user", {val}); break;
                case 'i': a.st.cfg.put("identityfile", {val}); break;
                case 'F': a.st.config_file = val; break;
                case 'c': a.st.cfg.put("ciphers", {val}); break;
                case 'm': a.st.cfg.put("macs", {val}); break;
                case 'o':
                    if (!parse_option(a.st.cfg, val, err)) {
                        live_err(c, "command-line line 0: " + err + "\n");
                        return 255;
                    }
                    break;
                case 'Q': a.query = val; break;
                case 'e':
                    if (!(val.size() == 1 || val == "none" ||
                          (val.size() == 2 && val[0] == '^' && (unsigned char)val[1] >= 64 && (unsigned char)val[1] < 128))) {
                        live_err(c, "Bad escape character '" + val + "'.\n");
                        return 255;
                    }
                    a.st.cfg.put("escapechar", {val});
                    break;
                case 'J': a.st.cfg.put("proxyjump", {val}); break;
                case 'L': case 'R': case 'D': {
                    Forward f;
                    if (!parse_forward(o, val, f)) {
                        const char* what = o == 'L' ? "local" : o == 'R' ? "remote" : "dynamic";
                        live_err(c, std::string("Bad ") + what + " forwarding specification '" + val + "'\n");
                        return 255;
                    }
                    if (f.path) {
                        live_err(c, "ssh: forwarding Unix-domain sockets (-" + std::string(1, o) + " " + val +
                                        ") is not supported on the console\n");
                        return 255;
                    }
                    a.st.cfg.put(o == 'L' ? "localforward" : o == 'R' ? "remoteforward" : "dynamicforward", {val});
                    break;
                }
                case 'W': {
                    std::string h;
                    int p = 0;
                    if (!parse_host_port(val, h, p)) {
                        live_err(c, "Bad stdio forwarding specification '" + val + "'\n");
                        return 255;
                    }
                    a.stdio_fwd = val;
                    break;
                }
                case 'w':
                    live_err(c, "ssh: tunnel forwarding (-w) is not supported on the console\n");
                    return 255;
                case 'I':
                    live_err(c, "ssh: PKCS#11 tokens are not supported on the console\n");
                    return 255;
                case 'O':
                    live_err(c, "No ControlPath specified for \"-O\" command\n");
                    return 255;
                default: break;   // -b -B -E -S -P: nothing to do here
                }
                continue;
            }
            switch (o) {
            case '4': a.st.cfg.put("addressfamily", {"inet"}); break;
            case '6': a.st.cfg.put("addressfamily", {"inet6"}); break;
            case 'C': a.st.cfg.put("compression", {"yes"}); break;
            case 'q': a.st.quiet = true; break;
            case 'v': a.st.verbose++; break;
            case 't': a.tflag++; break;
            case 'T': a.no_tty = true; break;
            case 'N': a.no_command = true; break;
            case 's': a.subsystem = true; break;
            case 'G': a.print_config = true; break;
            case 'V': live_err(c, version_line() + "\n"); return 0;
            case 'f': a.fork_bg = true; break;
            case 'n': a.no_stdin = true; break;
            case 'g': a.st.cfg.put("gatewayports", {"yes"}); break;
            case 'A': a.st.cfg.put("forwardagent", {"yes"}); break;
            case 'a': a.st.cfg.put("forwardagent", {"no"}); break;
            case 'x': case 'X': case 'Y': case 'k': case 'K': case 'M': case 'y': break;
            default:
                live_err(c, std::string("ssh: illegal option -- ") + o + "\n" + kSshUsage);
                return 255;
            }
        }
        i++;
    }
    return -1;
}

}  // namespace

// ─── Jump hosts and proxies ──────────────────────────────────────────────────

namespace {

// The server opened a channel to the agent ssh -A forwards: the Forwarder
// serves it (or closes it, when no agent was forwarded).
void authagent_open(LIBSSH2_SESSION*, LIBSSH2_CHANNEL* ch, void** abstract) {
    Client* cl = (Client*)*abstract;
    cl->agent_channels.push_back(ch);
}

// What the server signs for a public key login names the algorithm: it
// tells the agent which RSA signature to make.
struct AgentSign {
    Agent* agent;
    std::string blob;
};

int agent_sign_cb(LIBSSH2_SESSION*, unsigned char** sig, size_t* sig_len, const unsigned char* data, size_t data_len,
                  void** abstract) {
    AgentSign* as = (AgentSign*)*abstract;
    std::string d((const char*)data, data_len);
    size_t p = 0;
    auto str = [&](std::string& out) {
        if (p + 4 > d.size()) return false;
        uint32_t n = (uint32_t)(unsigned char)d[p] << 24 | (uint32_t)(unsigned char)d[p + 1] << 16 |
                     (uint32_t)(unsigned char)d[p + 2] << 8 | (unsigned char)d[p + 3];
        if (p + 4 + n > d.size()) return false;
        out = d.substr(p + 4, n);
        p += 4 + n;
        return true;
    };
    std::string sid, u, svc, method, algo;
    if (!str(sid) || ++p > d.size() || !str(u) || !str(svc) || !str(method) || ++p > d.size() || !str(algo)) return -1;
    uint32_t flags = algo == "rsa-sha2-512" ? 4 : algo == "rsa-sha2-256" ? 2 : 0;
    std::string req(1, (char)13);
    auto put = [&](const std::string& x) {
        for (int sh = 24; sh >= 0; sh -= 8) req += (char)((x.size() >> sh) & 0xff);
        req += x;
    };
    put(as->blob);
    put(d);
    for (int sh = 24; sh >= 0; sh -= 8) req += (char)((flags >> sh) & 0xff);
    std::string ans = agent_request(*as->agent, req);
    // SIGN_RESPONSE: string(string algorithm, string signature)
    p = 1;
    std::string outer, inner_algo, raw;
    d = ans;
    if (ans.empty() || (unsigned char)ans[0] != 14 || !str(outer)) return -1;
    d = outer;
    p = 0;
    if (!str(inner_algo) || !str(raw) || inner_algo != algo) return -1;
    *sig = (unsigned char*)malloc(raw.size());
    if (!*sig) return -1;
    memcpy(*sig, raw.data(), raw.size());
    *sig_len = raw.size();
    return 0;
}

// This session's bytes go through the jump host's channel (libssh2's socket
// callbacks; `abstract` is the Client).
ssize_t tunnel_send(libssh2_socket_t, const void* buf, size_t len, int, void** abstract) {
    Client* cl = (Client*)*abstract;
    ssize_t n = libssh2_channel_write(cl->tunnel, (const char*)buf, len);
    if (n == LIBSSH2_ERROR_EAGAIN) return -EAGAIN;
    return n < 0 ? -ECONNRESET : n;
}

ssize_t tunnel_recv(libssh2_socket_t, void* buf, size_t len, int, void** abstract) {
    Client* cl = (Client*)*abstract;
    ssize_t n = libssh2_channel_read(cl->tunnel, (char*)buf, len);
    if (n == LIBSSH2_ERROR_EAGAIN) return libssh2_channel_eof(cl->tunnel) ? 0 : -EAGAIN;
    return n < 0 ? -ECONNRESET : n;
}

// A command line split as sh would: quotes, backslashes, spaces.
std::vector<std::string> shell_words(const std::string& s) {
    std::vector<std::string> out;
    std::string cur;
    bool have = false;
    for (size_t i = 0; i < s.size(); i++) {
        char ch = s[i];
        if (ch == '\'') {
            size_t e = s.find('\'', i + 1);
            if (e == std::string::npos) e = s.size();
            cur += s.substr(i + 1, e - i - 1);
            i = e;
            have = true;
        } else if (ch == '"') {
            for (i++; i < s.size() && s[i] != '"'; i++) {
                if (s[i] == '\\' && i + 1 < s.size() && strchr("\"\\$`", s[i + 1])) i++;
                cur += s[i];
            }
            have = true;
        } else if (ch == '\\' && i + 1 < s.size()) {
            cur += s[++i];
            have = true;
        } else if (ch == ' ' || ch == '\t' || ch == '\n') {
            if (have) out.push_back(cur);
            cur.clear();
            have = false;
        } else {
            cur += ch;
            have = true;
        }
    }
    if (have) out.push_back(cur);
    return out;
}

// Blocking I/O on a non-blocking socket, for a proxy's handshake.
bool send_all(Cmd& c, int fd, const std::string& data) {
    size_t off = 0;
    int64_t until = now_ms() + 30000;
    while (off < data.size()) {
        ssize_t n = ::send(fd, data.data() + off, data.size() - off, MSG_NOSIGNAL);
        if (n > 0) {
            off += (size_t)n;
            continue;
        }
        if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) return false;
        if (!c.alive()) throw Stop{};
        if (now_ms() > until) return false;
        struct pollfd p = {fd, POLLOUT, 0};
        poll(&p, 1, 100);
    }
    return true;
}

bool recv_exact(Cmd& c, int fd, size_t want, std::string& out) {
    out.clear();
    int64_t until = now_ms() + 30000;
    char buf[512];
    while (out.size() < want) {
        ssize_t n = ::recv(fd, buf, std::min(sizeof buf, want - out.size()), 0);
        if (n > 0) {
            out.append(buf, (size_t)n);
            continue;
        }
        if (n == 0) return false;
        if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) return false;
        if (!c.alive()) throw Stop{};
        if (now_ms() > until) return false;
        struct pollfd p = {fd, POLLIN, 0};
        poll(&p, 1, 100);
    }
    return true;
}

const char* socks5_strerror(int e) {
    static const char* msgs[] = {"Succeeded", "General SOCKS server failure", "Connection not allowed by ruleset",
                                 "Network unreachable", "Host unreachable", "Connection refused", "TTL expired",
                                 "Command not supported", "Address type not supported"};
    return e >= 0 && e < 9 ? msgs[e] : "Unknown error";
}

const char* socks4_strerror(int e) {
    switch (e) {
    case 91: return "Request rejected or failed";
    case 92: return "SOCKS server cannot connect to identd on the client";
    case 93: return "Client program and identd report different user-ids";
    default: return "Unknown error";
    }
}

// The proxy's side of the handshake: "5" (SOCKS5), "4" (SOCKS4, the address
// looked up here), "4a" (SOCKS4a) or "connect" (HTTP CONNECT). False with the
// message nc or socat prints.
bool proxy_handshake(Cmd& c, int fd, const std::string& kind, const std::string& host, int port, std::string& err) {
    std::string r;
    std::string pb = {(char)(port >> 8), (char)(port & 255)};
    if (kind == "5") {
        if (!send_all(c, fd, std::string("\x05\x01\x00", 3)) || !recv_exact(c, fd, 2, r)) {
            err = "read failed";
            return false;
        }
        if (r[1] != 0) {
            err = "authentication method negotiation failed";
            return false;
        }
        if (host.size() > 255) {
            err = "host name too long";
            return false;
        }
        std::string req = std::string("\x05\x01\x00\x03", 4) + (char)host.size() + host + pb;
        if (!send_all(c, fd, req) || !recv_exact(c, fd, 4, r)) {
            err = "read failed";
            return false;
        }
        if (r[1] != 0) {
            err = std::string("connection failed, SOCKSv5 error: ") + socks5_strerror((unsigned char)r[1]);
            return false;
        }
        size_t rest = r[3] == 1 ? 6 : r[3] == 4 ? 18 : 0;
        if (r[3] == 3) {
            if (!recv_exact(c, fd, 1, r)) return false;
            rest = (unsigned char)r[0] + 2;
        }
        if (!recv_exact(c, fd, rest, r)) {
            err = "read failed";
            return false;
        }
        return true;
    }
    if (kind == "4" || kind == "4a") {
        std::string ipb;
        if (kind == "4") {
            struct addrinfo hints = {}, *res = nullptr;
            hints.ai_family = AF_INET;
            hints.ai_socktype = SOCK_STREAM;
            if (getaddrinfo(host.c_str(), nullptr, &hints, &res) != 0 || !res) {
                err = "getaddrinfo: " + host + ": Name or service not known";
                return false;
            }
            ipb.assign((const char*)&((struct sockaddr_in*)res->ai_addr)->sin_addr, 4);
            freeaddrinfo(res);
        } else {
            ipb = std::string("\0\0\0\x01", 4);
        }
        std::string req = std::string("\x04\x01", 2) + pb + ipb + std::string(1, '\0');
        if (kind == "4a") req += host + std::string(1, '\0');
        if (!send_all(c, fd, req) || !recv_exact(c, fd, 8, r)) {
            err = "read failed";
            return false;
        }
        if ((unsigned char)r[1] != 90) {
            err = std::string("connection failed, SOCKSv4 error: ") + socks4_strerror((unsigned char)r[1]);
            return false;
        }
        return true;
    }
    // HTTP CONNECT, read a byte at a time so nothing past the headers is taken.
    std::string target = host.find(':') != std::string::npos ? "[" + host + "]" : host;
    if (!send_all(c, fd, "CONNECT " + target + ":" + std::to_string(port) + " HTTP/1.0\r\n\r\n")) {
        err = "write failed";
        return false;
    }
    std::string line, status;
    for (int lines = 0; lines < 100;) {
        if (!recv_exact(c, fd, 1, r)) {
            err = "read failed";
            return false;
        }
        if (r[0] != '\n') {
            if (r[0] != '\r' && line.size() < 1024) line += r[0];
            continue;
        }
        if (lines++ == 0) status = line;
        else if (line.empty()) break;
        line.clear();
    }
    std::vector<std::string> w = split(status, ' ', false);
    if (w.size() < 2 || w[0].compare(0, 5, "HTTP/") != 0 || w[1] != "200") {
        err = "Proxy error: \"" + status + "\"";
        return false;
    }
    return true;
}

}  // namespace

bool parse_host_port(const std::string& s, std::string& h, int& p) {
    std::string rest;
    if (!s.empty() && s[0] == '[') {
        size_t e = s.find(']');
        if (e == std::string::npos || e + 1 >= s.size() || s[e + 1] != ':') return false;
        h = s.substr(1, e - 1);
        rest = s.substr(e + 2);
    } else {
        size_t colon = s.rfind(':');
        if (colon == std::string::npos || colon == 0) return false;
        h = s.substr(0, colon);
        rest = s.substr(colon + 1);
    }
    if (rest.empty() || rest.find_first_not_of("0123456789") != std::string::npos) return false;
    p = atoi(rest.c_str());
    return p > 0 && p <= 65535 && !h.empty();
}

std::string Client::auth_where() const { return ip == "UNKNOWN" ? "(via proxy)" : "([" + ip + "]:" + std::to_string(port) + ")"; }

LIBSSH2_CHANNEL* Client::forward(const std::string& to_host, int to_port, int channel_no, const std::string& from_host,
                                 int from_port) {
    LIBSSH2_CHANNEL* ch = call_ptr(
        [&] { return libssh2_channel_direct_tcpip_ex(s, to_host.c_str(), to_port, from_host.c_str(), from_port); });
    if (!ch) {
        // "Channel open failure (connect failed): Connection refused", as
        // OpenSSH says it: "connect failed: Connection refused".
        std::string e = last_error(), why = e;
        size_t a = e.find('('), b = e.find(')');
        if (e.compare(0, 20, "Channel open failure") == 0) {
            why = a != std::string::npos && b != std::string::npos && b > a ? e.substr(a + 1, b - a - 1) : "open failed";
            size_t colon = e.find(": ", b == std::string::npos ? 0 : b);
            why += colon != std::string::npos ? e.substr(colon) : ": open failed";
        }
        error("channel " + std::to_string(channel_no) + ": open failed: " + why);
    }
    return ch;
}

// How the session gets to the server: straight there, through jump hosts
// (ProxyJump), or through what a ProxyCommand names.
bool Client::connect_transport() {
    std::string pj = cfg.get("proxyjump", "none"), pc = cfg.get("proxycommand", "none");
    if (lower(pj) != "none") {
        // The last host given is the one that reaches the server; the ones
        // before it are its own ProxyJump, as OpenSSH runs "ssh -J" for them.
        std::vector<std::string> list = split(pj, ',', false);
        std::string last = list.back();
        list.pop_back();
        Dest d;
        if (!parse_uri(last, "ssh", d)) {
            std::string h = last;
            size_t at = h.rfind('@');
            if (at != std::string::npos) {
                d.user = h.substr(0, at);
                h = h.substr(at + 1);
            }
            size_t colon = h.rfind(':');
            if (colon != std::string::npos && h.find(':') == colon && colon + 1 < h.size()) {
                d.port = atoi(h.c_str() + colon + 1);
                h = h.substr(0, colon);
            }
            d.host = h;
        }
        if (d.host.empty() || d.port == 0) {
            error("Invalid ProxyJump \"" + pj + "\"");
            return false;
        }
        Settings js;
        js.prog = st.prog == "ssh" ? "ssh" : st.prog;
        js.config_file = st.config_file;
        js.verbose = st.verbose;
        js.quiet = st.quiet;
        if (!list.empty()) js.cfg.put("proxyjump", {join(list, ",")});
        // What OpenSSH would run for it (ssh -W), as it says with -v.
        std::string implicit = "ssh" + (d.user.empty() ? "" : " -l " + d.user) + (d.port > 0 ? " -p " + std::to_string(d.port) : "") +
                               (list.empty() ? "" : " -J " + join(list, ",")) +
                               (st.config_file.empty() ? "" : " -F " + st.config_file) +
                               (st.verbose ? " -" + std::string((size_t)st.verbose, 'v') : "");
        debug(1, "Setting implicit ProxyCommand from ProxyJump: " + implicit + " -W '[%h]:%p' " + d.host);
        debug(1, "Executing proxy command: exec " + implicit + " -W '[" + hostname + "]:" + std::to_string(port) + "' " + d.host);
        return via_jump(js, d, hostname, port);
    }
    if (lower(pc) != "none") return proxy_command(pc);
    return tcp_connect();
}

bool Client::via_jump(const Settings& js, const Dest& d, const std::string& to_host, int to_port) {
    if (hops >= 8) {
        error(st.prog + ": too many jump hosts (a ProxyJump loop?)");
        return false;
    }
    jump = std::make_unique<Client>(c, js);
    jump->hops = hops + 1;
    if (!jump->configure(d.host, d.user, d.port) || !jump->open()) return false;
    debug(1, "Connecting to " + to_host + " port " + std::to_string(to_port) + " through " + jump->hostname);
    tunnel = jump->forward(to_host, to_port);
    if (!tunnel) {
        error("stdio forwarding failed");
        error("Connection closed by UNKNOWN port 65535");
        return false;
    }
    fd = jump->fd;   // polled for both; the jump host's own client closes it
    own_fd = false;
    ip = "UNKNOWN";
    peer_port = 65535;
    return true;
}

// ProxyCommand runs a command that carries the connection on its stdin and
// stdout. The console runs no programs, so the commands made for this are
// done here: ssh -W (as ProxyJump), and nc, ncat, netcat, connect-proxy and
// socat, straight or through a SOCKS or HTTP proxy.
bool Client::proxy_command(const std::string& spec) {
    std::string cmd;
    for (size_t i = 0; i < spec.size(); i++) {
        if (spec[i] != '%' || i + 1 >= spec.size()) {
            cmd += spec[i];
            continue;
        }
        char k = spec[++i];
        if (k == 'h') cmd += hostname;
        else if (k == 'p') cmd += std::to_string(port);
        else if (k == 'r') cmd += user;
        else if (k == 'n') cmd += host;
        else if (k == '%') cmd += '%';
        else cmd += std::string("%") + k;
    }
    debug(1, "Executing proxy command: exec " + cmd);
    std::vector<std::string> w = shell_words(cmd);
    if (!w.empty() && w[0] == "exec") w.erase(w.begin());
    std::string prog = w.empty() ? "" : vfs::basename(w[0]);
    auto closed = [&] {
        error("Connection closed by UNKNOWN port 65535");
        return false;
    };
    if (prog == "ssh") {
        Cmd pc = c;
        pc.out.clear();
        pc.args = w;
        pc.args[0] = "ssh";
        SshArgs a;
        if (parse_ssh_args(pc, a) >= 0) return closed();
        std::string to_host;
        int to_port = 0;
        if (a.stdio_fwd.empty() || a.dest.empty() || !a.command.empty() || !parse_host_port(a.stdio_fwd, to_host, to_port)) {
            error(st.prog + ": ProxyCommand: \"" + cmd + "\" is not a stdio forward (ssh -W host:port host)");
            return closed();
        }
        Dest d;
        if (!parse_uri(a.dest, "ssh", d)) {
            std::string h = a.dest;
            size_t at = h.rfind('@');
            if (at != std::string::npos) {
                d.user = h.substr(0, at);
                h = h.substr(at + 1);
            }
            d.host = h;
        }
        if (!via_jump(a.st, d, to_host, to_port)) return false;
        return true;
    }
    // Where to, and through which proxy.
    std::string kind, proxy, to_host, tool = prog;
    int to_port = 0;
    std::vector<std::string> pos;
    if (prog == "nc" || prog == "ncat" || prog == "netcat") {
        for (size_t i = 1; i < w.size(); i++) {
            const std::string& a = w[i];
            auto val = [&](std::string& out) {
                if (i + 1 < w.size()) out = w[++i];
            };
            if (a == "-X" || a == "--proxy-type") {
                val(kind);
                kind = lower(kind);
                if (kind == "socks5") kind = "5";
                else if (kind == "socks4") kind = "4";
                else if (kind == "http") kind = "connect";
            } else if (a == "-x" || a == "--proxy") {
                val(proxy);
            } else if (a.compare(0, 13, "--proxy-type=") == 0) {
                kind = lower(a.substr(13));
                kind = kind == "socks5" ? "5" : kind == "socks4" ? "4" : kind == "http" ? "connect" : kind;
            } else if (a.compare(0, 8, "--proxy=") == 0) {
                proxy = a.substr(8);
            } else if (a == "-w" || a == "-q" || a == "-s" || a == "-p" || a == "-P" || a == "-i" || a == "-T" ||
                       a == "-V" || a == "-O" || a == "-I" || a == "--proxy-auth" || a == "--wait") {
                i++;
            } else if (!a.empty() && a[0] == '-') {
                continue;
            } else {
                pos.push_back(a);
            }
        }
        if (!proxy.empty() && kind.empty()) kind = prog == "ncat" ? "connect" : "5";
    } else if (prog == "connect" || prog == "connect-proxy") {
        bool socks4 = false;
        for (size_t i = 1; i < w.size(); i++) {
            const std::string& a = w[i];
            if ((a == "-S" || a == "-H") && i + 1 < w.size()) {
                proxy = w[++i];
                kind = a == "-H" ? "connect" : "5";
            } else if (a == "-4") {
                socks4 = true;
            } else if (a == "-5") {
                socks4 = false;
            } else if (a == "-w" || a == "-p" || a == "-P") {
                i++;
            } else if (!a.empty() && a[0] != '-') {
                pos.push_back(a);
            }
        }
        if (kind == "5" && socks4) kind = "4";
        size_t at = proxy.rfind('@');
        if (at != std::string::npos) proxy = proxy.substr(at + 1);
    } else if (prog == "socat") {
        // socat - TCP:host:port, PROXY:proxy:host:port,proxyport=N, SOCKS4A:proxy:host:port,socksport=N
        for (size_t i = 1; i < w.size(); i++) {
            std::string a = w[i];
            if (a.empty() || a[0] == '-' || lower(a) == "stdio") continue;
            std::vector<std::string> opts = split(a, ',', false);
            std::vector<std::string> f = split(opts[0], ':', false);
            std::string t = lower(f[0]);
            auto opt = [&](const std::string& n, int def) {
                for (size_t k = 1; k < opts.size(); k++)
                    if (lower(opts[k]).compare(0, n.size() + 1, n + "=") == 0) return atoi(opts[k].c_str() + n.size() + 1);
                return def;
            };
            if ((t == "tcp" || t == "tcp4" || t == "tcp6" || t == "tcp-connect") && f.size() == 3) {
                pos = {f[1], f[2]};
            } else if ((t == "proxy" || t == "proxy-connect") && f.size() == 4) {
                kind = "connect";
                proxy = f[1] + ":" + std::to_string(opt("proxyport", 8080));
                pos = {f[2], f[3]};
            } else if ((t == "socks4" || t == "socks4a" || t == "socks5" || t == "socks5-connect") && f.size() == 4) {
                kind = t == "socks4" ? "4" : t == "socks4a" ? "4a" : "5";
                proxy = f[1] + ":" + std::to_string(opt("socksport", 1080));
                pos = {f[2], f[3]};
            }
        }
    } else {
        error(st.prog + ": ProxyCommand \"" + cmd + "\" can't run on the console: it takes ssh -W, nc, ncat, netcat, "
              "connect-proxy and socat commands");
        return closed();
    }
    if (pos.size() != 2 || (to_port = atoi(pos[1].c_str())) <= 0 || to_port > 65535) {
        error(st.prog + ": ProxyCommand \"" + cmd + "\": no host and port to connect to");
        return closed();
    }
    to_host = pos[0];
    std::string conn_host = to_host;
    int conn_port = to_port;
    if (!proxy.empty()) {
        if (kind != "4" && kind != "4a" && kind != "5" && kind != "connect") {
            error(tool + ": unknown proxy protocol " + kind);
            return closed();
        }
        if (!parse_host_port(proxy, conn_host, conn_port)) {
            conn_host = proxy;
            conn_port = kind == "connect" ? 3128 : 1080;
        }
    }
    std::string addr, why;
    int err = 0;
    int sfd = tcp_to(conn_host, conn_port, addr, err, why);
    if (sfd < 0) {
        // nc says nothing of a refused connection unless asked (-v).
        bool nc = prog == "nc" || prog == "ncat" || prog == "netcat";
        if (!why.empty()) error(tool + ": getaddrinfo for host \"" + conn_host + "\" port " + std::to_string(conn_port) + ": " + why);
        else if (!nc) error(tool + ": connect to " + conn_host + " port " + std::to_string(conn_port) + " failed: " + strerror(err));
        return closed();
    }
    if (!proxy.empty()) {
        std::string perr;
        bool ok;
        try {
            ok = proxy_handshake(c, sfd, kind, to_host, to_port, perr);
        } catch (Stop&) {
            close(sfd);
            throw;
        }
        if (!ok) {
            close(sfd);
            error(tool + ": " + perr);
            return closed();
        }
        debug(1, "Connected to " + to_host + " port " + std::to_string(to_port) + " through the proxy " + conn_host);
    }
    fd = sfd;
    ip = "UNKNOWN";
    peer_port = 65535;
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, 1 /* TCP_NODELAY */, &one, sizeof one);
    return true;
}

bool Client::agent_auth(const std::vector<std::string>& only, std::vector<std::string>& tried) {
    std::string sock = agent_socket(c, cfg.get("identityagent", "SSH_AUTH_SOCK"));
    if (sock.empty()) return false;
    std::string err;
    auto ag = agent_at(c, sock, err);
    if (!ag) {
        debug(1, "get_agent_identities: ssh_get_authentication_socket: " + err.substr(err.find(": ") + 2));
        return false;
    }
    std::string ans = agent_request(*ag, std::string(1, (char)11));
    std::vector<std::pair<std::string, std::string>> keys;   // blob, comment
    size_t p = 1;
    auto str = [&](std::string& out) {
        if (p + 4 > ans.size()) return false;
        uint32_t n = (uint32_t)(unsigned char)ans[p] << 24 | (uint32_t)(unsigned char)ans[p + 1] << 16 |
                     (uint32_t)(unsigned char)ans[p + 2] << 8 | (unsigned char)ans[p + 3];
        if (p + 4 + n > ans.size()) return false;
        out = ans.substr(p + 4, n);
        p += 4 + n;
        return true;
    };
    if (ans.size() >= 5 && (unsigned char)ans[0] == 12) {
        uint32_t n = (uint32_t)(unsigned char)ans[1] << 24 | (uint32_t)(unsigned char)ans[2] << 16 |
                     (uint32_t)(unsigned char)ans[3] << 8 | (unsigned char)ans[4];
        p = 5;
        for (uint32_t i = 0; i < n; i++) {
            std::string b, cm;
            if (!str(b) || !str(cm)) break;
            keys.push_back({b, cm});
        }
    }
    debug(1, "get_agent_identities: agent returned " + std::to_string(keys.size()) + " keys");
    for (auto& k : keys) {
        if (!only.empty() && std::find(only.begin(), only.end(), k.first) == only.end()) continue;
        std::string desc = k.second + " " + key_type_label(blob_type(k.first)) + " " + fingerprint_sha256(k.first) +
                           " agent";
        debug(1, "Offering public key: " + desc);
        tried.push_back(k.first);
        AgentSign as{ag.get(), k.first};
        void* abstract = &as;
        int rc = call([&] {
            return libssh2_userauth_publickey(s, user.c_str(), (const unsigned char*)k.first.data(), k.first.size(),
                                              agent_sign_cb, &abstract);
        });
        if (rc == 0) {
            debug(1, "Server accepts key: " + desc);
            debug(1, "Authenticated to " + hostname + " " + auth_where() + " using \"publickey\".");
            return true;
        }
    }
    return false;
}

bool Client::handshake() {
    if (!connect_transport()) return false;
    s = libssh2_session_init_ex(nullptr, nullptr, nullptr, this);
    if (!s) {
        error(st.prog + ": out of memory");
        return false;
    }
    libssh2_session_set_blocking(s, 0);
    libssh2_session_callback_set2(s, LIBSSH2_CALLBACK_AUTHAGENT, (libssh2_cb_generic*)authagent_open);
    if (tunnel) {
        libssh2_session_callback_set2(s, LIBSSH2_CALLBACK_SEND, (libssh2_cb_generic*)tunnel_send);
        libssh2_session_callback_set2(s, LIBSSH2_CALLBACK_RECV, (libssh2_cb_generic*)tunnel_recv);
    }
    if (yesno(cfg.get("compression", "no"), false)) libssh2_session_flag(s, LIBSSH2_FLAG_COMPRESS, 1);
    // Host key algorithms: the types known_hosts has for this host first, as
    // OpenSSH orders them.
    std::string hk = algo_list(cfg.get("hostkeyalgorithms"), kHostKeyDefault);
    if (!cfg.has("hostkeyalgorithms")) {
        std::string alias = cfg.get("hostkeyalias");
        std::string name = alias.empty() ? known_host_name(hostname, port) : alias;
        std::vector<std::string> known;
        for (auto& f : known_files()) {
            std::string data;
            if (!vfs::read_file(f, data)) continue;
            for (auto& raw : split(data, '\n')) {
                std::vector<std::string> w;
                std::string line = trim(raw);
                if (line.empty() || line[0] == '#' || line[0] == '@') continue;
                split_args(line, w);
                if (w.size() >= 3 && known_host_matches(w[0], name)) known.push_back(w[1]);
            }
        }
        std::vector<std::string> first, rest;
        for (auto& a : split(hk, ',', false)) {
            std::string family = a.compare(0, 8, "rsa-sha2") == 0 ? "ssh-rsa" : a;
            (std::find(known.begin(), known.end(), family) != known.end() ? first : rest).push_back(a);
        }
        first.insert(first.end(), rest.begin(), rest.end());
        hk = join(first, ",");
    }
    struct Pref {
        int method;
        std::string want;
    } prefs[] = {
        {LIBSSH2_METHOD_KEX, algo_list(cfg.get("kexalgorithms"), kKexDefault)},
        {LIBSSH2_METHOD_HOSTKEY, hk},
        {LIBSSH2_METHOD_CRYPT_CS, algo_list(cfg.get("ciphers"), kCipherDefault)},
        {LIBSSH2_METHOD_CRYPT_SC, algo_list(cfg.get("ciphers"), kCipherDefault)},
        {LIBSSH2_METHOD_MAC_CS, algo_list(cfg.get("macs"), kMacDefault)},
        {LIBSSH2_METHOD_MAC_SC, algo_list(cfg.get("macs"), kMacDefault)},
    };
    for (auto& p : prefs) {
        std::string ok = supported(s, p.method, p.want);
        if (ok.empty()) {
            const char* what = p.method == LIBSSH2_METHOD_KEX ? "key exchange method"
                               : p.method == LIBSSH2_METHOD_HOSTKEY ? "host key type"
                               : p.method == LIBSSH2_METHOD_MAC_CS || p.method == LIBSSH2_METHOD_MAC_SC ? "MAC"
                                                                                                          : "cipher";
            error("Unable to negotiate with " + ip + " port " + std::to_string(peer_port) + ": no matching " + what +
                  " found.");
            return false;
        }
        libssh2_session_method_pref(s, p.method, ok.c_str());
    }
    int timeout_s = atoi(cfg.get("connecttimeout", "0").c_str());
    g_deadline = timeout_s > 0 ? now_ms() + timeout_s * 1000LL : 0;
    int rc;
    try {
        rc = call([&] { return libssh2_session_handshake(s, fd); });
    } catch (TimedOut&) {
        g_deadline = 0;
        error("Connection timed out during banner exchange");
        error("Connection to " + ip + " port " + std::to_string(peer_port) + " timed out");
        return false;
    }
    g_deadline = 0;
    if (rc) {
        if (rc == LIBSSH2_ERROR_KEX_FAILURE)
            error("Unable to negotiate with " + ip + " port " + std::to_string(peer_port) + ": " + last_error());
        else if (rc == LIBSSH2_ERROR_SOCKET_DISCONNECT || rc == LIBSSH2_ERROR_SOCKET_RECV ||
                 rc == LIBSSH2_ERROR_BANNER_RECV) {
            error("kex_exchange_identification: Connection closed by remote host");
            error("Connection closed by " + ip + " port " + std::to_string(peer_port));
        } else {
            error(st.prog + ": " + last_error());
        }
        return false;
    }
    if (const char* b = libssh2_session_banner_get(s)) debug(1, std::string("Remote software version: ") + b);
    debug(1, std::string("kex: algorithm: ") + libssh2_session_methods(s, LIBSSH2_METHOD_KEX));
    debug(1, std::string("kex: host key algorithm: ") + libssh2_session_methods(s, LIBSSH2_METHOD_HOSTKEY));
    debug(1, std::string("kex: server->client cipher: ") + libssh2_session_methods(s, LIBSSH2_METHOD_CRYPT_SC) +
                 " MAC: " + libssh2_session_methods(s, LIBSSH2_METHOD_MAC_SC) +
                 " compression: " + libssh2_session_methods(s, LIBSSH2_METHOD_COMP_SC));
    debug(1, std::string("kex: client->server cipher: ") + libssh2_session_methods(s, LIBSSH2_METHOD_CRYPT_CS) +
                 " MAC: " + libssh2_session_methods(s, LIBSSH2_METHOD_MAC_CS) +
                 " compression: " + libssh2_session_methods(s, LIBSSH2_METHOD_COMP_CS));
    return true;
}

LIBSSH2_CHANNEL* Client::channel() {
    LIBSSH2_CHANNEL* ch = call_ptr([&] { return libssh2_channel_open_session(s); });
    if (!ch) error("channel 0: open failed: " + last_error());
    return ch;
}

LIBSSH2_SFTP* Client::sftp() {
    LIBSSH2_SFTP* sf = call_ptr([&] { return libssh2_sftp_init(s); });
    if (!sf) {
        error("subsystem request failed on channel 0");
        error("Connection closed");
    }
    return sf;
}

// ─── ssh ─────────────────────────────────────────────────────────────────────

namespace {

int ssh_query(Cmd& c, const std::string& what) {
    libssh2_once();
    LIBSSH2_SESSION* s = libssh2_session_init();
    std::string w = lower(what);
    int method = -1;
    if (w == "cipher" || w == "ciphers" || w == "cipher-auth") method = LIBSSH2_METHOD_CRYPT_CS;
    else if (w == "mac" || w == "macs") method = LIBSSH2_METHOD_MAC_CS;
    else if (w == "kex" || w == "kexalgorithms") method = LIBSSH2_METHOD_KEX;
    else if (w == "key" || w == "key-plain" || w == "key-sig" || w == "sig" || w == "hostkeyalgorithms" ||
             w == "pubkeyacceptedalgorithms")
        method = LIBSSH2_METHOD_HOSTKEY;
    else if (w == "compression") method = LIBSSH2_METHOD_COMP_CS;
    if (method < 0) {
        libssh2_session_free(s);
        live_err(c, "ssh: Unsupported query \"" + what + "\"\n");
        return 255;
    }
    const char** algs = nullptr;
    int n = libssh2_session_supported_algs(s, method, &algs);
    for (int i = 0; i < n; i++) {
        if (w == "cipher-auth" && !strstr(algs[i], "gcm") && !strstr(algs[i], "poly1305")) continue;
        c.out += std::string(algs[i]) + "\n";
    }
    if (algs) libssh2_free(s, algs);
    libssh2_session_free(s);
    return 0;
}

}  // namespace

namespace {

// The forwards the options and the config ask for (none with
// ClearAllForwardings).
std::vector<Forward> wanted_forwards(Client& cl) {
    std::vector<Forward> list;
    if (yesno(cl.cfg.get("clearallforwardings", "no"), false)) return list;
    for (const char* key : {"localforward", "dynamicforward", "remoteforward"}) {
        char kind = key[0] == 'l' ? 'L' : key[0] == 'd' ? 'D' : 'R';
        for (auto& spec : cl.cfg.all(key)) {
            Forward f;
            if (!parse_forward(kind, spec, f)) continue;   // checked when read
            if (f.path) {
                cl.error("ssh: forwarding Unix-domain sockets (" + spec + ") is not supported on the console");
                continue;
            }
            list.push_back(f);
        }
    }
    return list;
}

// The escape character (EscapeChar, -e): a key, ^X, or -1 for none.
int escape_char(const std::string& v) {
    if (v == "none") return -1;
    if (v.size() == 2 && v[0] == '^') return v[1] & 31;
    return v.size() == 1 ? (unsigned char)v[0] : '~';
}

// The session of ssh with a terminal on the far side: keys go up as typed
// (ssh's escapes taken out: ~. ends it, ~? lists them, ~~ sends a ~), the
// output comes back to the terminal unchanged, and a new size of the
// terminal goes along. Returns the exit status, -1 for ~., or -2 when the
// connection was lost.
int tty_session(Client& cl, Cmd& c, LIBSSH2_CHANNEL* ch, Forwarder& fw, Tty& t) {
    int esc = escape_char(cl.cfg.get("escapechar", "~"));
    std::string e = esc < 0 ? "" : esc < 32 ? std::string("^") + (char)(esc + 64) : std::string(1, (char)esc);
    live_out(c);
    t.set_raw(true);
    struct Cooked {
        Tty& t;
        ~Cooked() { t.set_raw(false); }
    } cooked{t};
    unsigned seen = t.resizes();
    bool line_start = true, escaped = false, lost = false;
    std::string up;
    std::vector<char> buf(32768);
    for (;;) {
        bool progress = false;
        std::string keys;
        if (t.read(keys, 0)) {
            progress = true;
            for (char k : keys) {
                if (escaped) {
                    escaped = false;
                    if (k == '.') return -1;
                    if (k == '?') {
                        live_err(c, e + "?\r\nSupported escape sequences:\r\n"
                                    " " + e + ".   - terminate connection (and any multiplexed sessions)\r\n"
                                    " " + e + "?   - this message\r\n"
                                    " " + e + e + "   - send the escape character by typing it twice\r\n"
                                    "(Note that escapes are only recognized immediately after newline.)\r\n");
                        continue;
                    }
                    if ((unsigned char)k != esc) up += (char)esc;
                    up += k;
                    line_start = false;
                    continue;
                }
                if (line_start && esc >= 0 && (unsigned char)k == esc) {
                    escaped = true;
                    continue;
                }
                line_start = k == '\r' || k == '\n';
                up += k;
            }
        } else if (t.hung_up()) {
            return -1;
        }
        if (!up.empty()) {
            ssize_t w = libssh2_channel_write(ch, up.data(), up.size());
            if (w > 0) {
                up.erase(0, (size_t)w);
                progress = true;
            } else if (w != LIBSSH2_ERROR_EAGAIN) {
                up.clear();
            }
        }
        if (t.resizes() != seen) {
            seen = t.resizes();
            int cols = t.cols(), rows = t.rows();
            cl.call([&] { return libssh2_channel_request_pty_size(ch, cols, rows); });
        }
        ssize_t n = libssh2_channel_read(ch, buf.data(), buf.size());
        if (n > 0) {
            live_out(c).append(buf.data(), (size_t)n);
            live_out(c);
            progress = true;
        } else if (n < 0 && n != LIBSSH2_ERROR_EAGAIN) {
            lost = true;
            break;
        }
        ssize_t er = libssh2_channel_read_stderr(ch, buf.data(), buf.size());
        if (er > 0) {
            live_err(c, std::string(buf.data(), (size_t)er));
            progress = true;
        }
        if (fw.pump()) progress = true;
        if (fw.lost) {
            lost = true;
            break;
        }
        if (!progress && libssh2_channel_eof(ch)) break;
        if (!progress) {
            int seconds = 0;
            libssh2_keepalive_send(cl.s, &seconds);
            fw.wait(10);
        }
    }
    if (lost) return -2;
    t.set_raw(false);
    cl.call([&] { return libssh2_channel_close(ch); });
    cl.call([&] { return libssh2_channel_wait_closed(ch); });
    int status = libssh2_channel_get_exit_status(ch);
    char* sig = nullptr;
    size_t siglen = 0;
    libssh2_channel_get_exit_signal(ch, &sig, &siglen, nullptr, nullptr, nullptr, nullptr);
    if (sig) {
        libssh2_free(cl.s, sig);
        status = 255;
    }
    return status;
}

// One ssh connection, from reading the config to the command's exit status.
// ready() runs once it is logged in and the forwards listen (ssh -f goes to
// the background there).
int ssh_session(Cmd& c, SshArgs& a, const Dest& d, const std::function<void()>& ready) {
    Client cl(c, a.st);
    try {
        if (!cl.configure(d.host, d.user, d.port)) return 255;
        if (a.print_config) {
            auto line = [&](const std::string& k, const std::string& v) { c.out += k + " " + v + "\n"; };
            line("host", cl.host);
            line("user", cl.user);
            line("hostname", cl.hostname);
            line("port", std::to_string(cl.port));
            for (auto& kv : cl.cfg.v) {
                if (kv.first == "user" || kv.first == "hostname" || kv.first == "port") continue;
                if (kv.first == "localforward" || kv.first == "remoteforward" || kv.first == "dynamicforward") continue;
                for (auto& v : kv.second) line(kv.first, v);
            }
            for (auto& f : wanted_forwards(cl)) c.out += forward_text(f) + "\n";
            return 0;
        }
        std::string cmd = join(a.command, " ");
        if (cmd.empty() && !a.subsystem) cmd = cl.cfg.get("remotecommand", "");
        if (lower(cmd) == "none") cmd.clear();
        if (a.subsystem && cmd.empty()) {
            live_err(c, kSshUsage);
            return 255;
        }
        bool no_stdin = a.no_stdin || yesno(cl.cfg.get("stdinnull", "no"), false);
        bool session = a.stdio_fwd.empty() && !a.no_command && lower(cl.cfg.get("sessiontype", "default")) != "none";
        if (!cl.open()) return 255;
        // -W is ssh -N -T with ExitOnForwardFailure and ClearAllForwardings.
        Forwarder fw(cl);
        if (a.stdio_fwd.empty() && !fw.start(wanted_forwards(cl), session)) return 255;
        if (ready) ready();
        if (!a.stdio_fwd.empty()) {
            // -W: stdin goes to host:port through the server, and what comes
            // back is the output.
            std::string fh;
            int fp = 0;
            parse_host_port(a.stdio_fwd, fh, fp);
            LIBSSH2_CHANNEL* ch = cl.forward(fh, fp);
            if (!ch) {
                cl.error("stdio forwarding failed");
                return 255;
            }
            static const std::string none;
            const std::string& in = c.has_in && c.in && !no_stdin ? *c.in : none;
            size_t sent = 0;
            bool eof_sent = false;
            std::vector<char> buf(32768);
            for (;;) {
                bool progress = false;
                if (sent < in.size()) {
                    ssize_t w = libssh2_channel_write(ch, in.data() + sent, std::min<size_t>(in.size() - sent, 32768));
                    if (w > 0) {
                        sent += (size_t)w;
                        progress = true;
                    } else if (w != LIBSSH2_ERROR_EAGAIN) {
                        sent = in.size();
                    }
                }
                if (sent >= in.size() && !eof_sent && libssh2_channel_send_eof(ch) != LIBSSH2_ERROR_EAGAIN) eof_sent = true;
                ssize_t n = libssh2_channel_read(ch, buf.data(), buf.size());
                if (n > 0) {
                    live_out(c).append(buf.data(), (size_t)n);
                    live_out(c);
                    progress = true;
                } else if (n < 0 && n != LIBSSH2_ERROR_EAGAIN) {
                    break;
                }
                if (!progress && libssh2_channel_eof(ch)) break;
                if (!progress) cl.wait_socket(100);
            }
            for (int i = 0; i < 100 && libssh2_channel_free(ch) == LIBSSH2_ERROR_EAGAIN; i++) cl.wait_socket(10);
            return 0;
        }
        if (!session) {
            // -N: the forwards until the server goes or the command is stopped.
            for (;;) {
                bool moved = fw.pump();
                if (fw.lost) {
                    cl.error("Connection to " + cl.hostname + " closed by remote host.");
                    return 255;
                }
                int seconds = 0;
                libssh2_keepalive_send(cl.s, &seconds);
                if (!moved) fw.wait(1000);
            }
        }
        LIBSSH2_CHANNEL* ch = cl.channel();
        if (!ch) return 255;
        // Environment: SetEnv, and the shell's exported variables SendEnv names.
        for (auto& kv : cl.cfg.all("setenv")) {
            size_t eq = kv.find('=');
            if (eq == std::string::npos) continue;
            std::string n = kv.substr(0, eq), v = kv.substr(eq + 1);
            int rc = cl.call([&] {
                return libssh2_channel_setenv_ex(ch, n.c_str(), (unsigned)n.size(), v.c_str(), (unsigned)v.size());
            });
            if (rc) cl.debug(1, "channel 0: setenv " + n + " refused");
        }
        for (auto& pat : cl.cfg.all("sendenv")) {
            for (auto& name : c.sh->exported) {
                if (fnmatch(pat.c_str(), name.c_str(), 0) != 0) continue;
                std::string v = c.sh->get(name);
                cl.call([&] {
                    return libssh2_channel_setenv_ex(ch, name.c_str(), (unsigned)name.size(), v.c_str(),
                                                     (unsigned)v.size());
                });
            }
        }
        // -A: the server's auth-agent channels reach the agent here.
        std::string fa = cl.cfg.get("forwardagent", "no");
        if (lower(fa) != "no") {
            std::string sock = agent_socket(c, lower(fa) == "yes" ? "SSH_AUTH_SOCK" : fa), why;
            if (!sock.empty() && agent_at(c, sock, why)) {
                cl.debug(1, "Requesting authentication agent forwarding.");
                if (cl.call([&] { return libssh2_channel_request_auth_agent(ch); }) == 0) cl.forward_agent = sock;
            }
        }
        // A terminal on the far side: when stdin is the terminal (the shell
        // of interactive()) and no command is given, with -t, or -tt.
        std::string rt = lower(cl.cfg.get("requesttty", "auto"));
        Tty* tty = c.sh->opt.tty;
        bool stdin_tty = tty && !c.has_in && !no_stdin && !a.fork_bg;
        bool want_tty;
        if (a.no_tty || rt == "no") want_tty = false;
        else if (a.tflag || rt == "yes" || rt == "force") want_tty = true;
        else want_tty = cmd.empty() && !a.subsystem;
        if (want_tty && !stdin_tty && a.tflag < 2 && rt != "force") {
            cl.say("Pseudo-terminal will not be allocated because stdin is not a terminal.");
            want_tty = false;
        }
        if (want_tty) {
            std::string term = c.sh->get("TERM");
            if (term.empty()) term = "xterm";
            int cols = atoi(c.sh->get("COLUMNS").c_str()), rows = atoi(c.sh->get("LINES").c_str());
            if (stdin_tty) {
                cols = tty->cols();
                rows = tty->rows();
            }
            int rc = cl.call([&] {
                return libssh2_channel_request_pty_ex(ch, term.c_str(), (unsigned)term.size(), nullptr, 0,
                                                      cols > 0 ? cols : 80, rows > 0 ? rows : 24, 0, 0);
            });
            if (rc) cl.error("PTY allocation request failed on channel 0");
        }
        int rc;
        if (a.subsystem) {
            cl.debug(1, "Sending subsystem: " + cmd);
            rc = cl.call([&] { return libssh2_channel_process_startup(ch, "subsystem", 9, cmd.c_str(), (unsigned)cmd.size()); });
        } else if (!cmd.empty()) {
            cl.debug(1, "Sending command: " + cmd);
            rc = cl.call([&] { return libssh2_channel_process_startup(ch, "exec", 4, cmd.c_str(), (unsigned)cmd.size()); });
        } else {
            rc = cl.call([&] { return libssh2_channel_process_startup(ch, "shell", 5, nullptr, 0); });
        }
        if (rc) {
            cl.error("exec request failed on channel " + std::to_string(fw.session_no));
            return 255;
        }
        if (want_tty && stdin_tty) {
            // The keys go up as they are typed and what comes back goes to
            // the terminal as it is: the far side's terminal does the rest.
            int status = tty_session(cl, c, ch, fw, *tty);
            if (status == -2) {
                cl.error("Connection to " + cl.hostname + " closed by remote host.");
                libssh2_channel_free(ch);
                return 255;
            }
            if (status == -1) {   // ~.
                libssh2_channel_free(ch);
                cl.say("Connection to " + cl.hostname + " closed.");
                return 255;
            }
            libssh2_channel_free(ch);
            cl.say("Connection to " + cl.hostname + " closed.");
            return status;
        }
        // Stdin goes up while stdout and stderr come down, as they arrive.
        static const std::string empty;
        const std::string& in = c.has_in && c.in && !no_stdin ? *c.in : empty;
        size_t sent = 0;
        bool eof_sent = false, lost = false;
        std::vector<char> buf(32768);
        for (;;) {
            bool progress = false;
            if (sent < in.size()) {
                ssize_t w = libssh2_channel_write(ch, in.data() + sent, std::min<size_t>(in.size() - sent, 32768));
                if (w > 0) {
                    sent += (size_t)w;
                    progress = true;
                } else if (w != LIBSSH2_ERROR_EAGAIN) {
                    sent = in.size();
                }
            }
            if (sent >= in.size() && !eof_sent) {
                int e = libssh2_channel_send_eof(ch);
                if (e != LIBSSH2_ERROR_EAGAIN) eof_sent = true;
            }
            ssize_t n = libssh2_channel_read(ch, buf.data(), buf.size());
            if (n > 0) {
                live_out(c).append(buf.data(), (size_t)n);
                live_out(c);
                progress = true;
            } else if (n < 0 && n != LIBSSH2_ERROR_EAGAIN) {
                lost = true;
                break;
            }
            ssize_t e = libssh2_channel_read_stderr(ch, buf.data(), buf.size());
            if (e > 0) {
                live_err(c, std::string(buf.data(), (size_t)e));
                progress = true;
            }
            if (fw.pump()) progress = true;
            if (fw.lost) {
                lost = true;
                break;
            }
            if (!progress && libssh2_channel_eof(ch)) break;
            if (!progress) {
                int seconds = 0;
                libssh2_keepalive_send(cl.s, &seconds);
                fw.wait(100);
            }
        }
        if (lost) {
            cl.error("Connection to " + cl.hostname + " closed by remote host.");
            libssh2_channel_free(ch);
            return 255;
        }
        cl.call([&] { return libssh2_channel_close(ch); });
        cl.call([&] { return libssh2_channel_wait_closed(ch); });
        int status = libssh2_channel_get_exit_status(ch);
        char* sig = nullptr;
        size_t siglen = 0;
        libssh2_channel_get_exit_signal(ch, &sig, &siglen, nullptr, nullptr, nullptr, nullptr);
        if (sig) {
            cl.debug(1, "client_input_channel_req: channel 0 rtype exit-signal " + std::string(sig, siglen));
            libssh2_free(cl.s, sig);
            status = 255;
        } else {
            cl.debug(1, "Exit status " + std::to_string(status));
        }
        libssh2_channel_free(ch);
        if (want_tty) cl.say("Connection to " + cl.hostname + " closed.");
        // Connections through the forwards go on until they end, as with ssh.
        while (fw.busy()) {
            bool moved = fw.pump();
            if (fw.lost) break;
            if (!moved) fw.wait(100);
        }
        return status;
    } catch (Stop&) {
        return 255;
    }
}

}  // namespace

int c_ssh(Cmd& c) {
    SshArgs a;
    int r = parse_ssh_args(c, a);
    if (r >= 0) return r;
    if (!a.query.empty()) return ssh_query(c, a.query);
    if (a.dest.empty()) {
        live_err(c, kSshUsage);
        return 255;
    }
    Dest d;
    if (!parse_uri(a.dest, "ssh", d)) {
        std::string h = a.dest;
        size_t at = h.rfind('@');
        if (at != std::string::npos) {
            d.user = h.substr(0, at);
            h = h.substr(at + 1);
        }
        d.host = h;
    }
    if (a.print_config) return ssh_session(c, a, d, nullptr);
    // -f, or ForkAfterAuthentication in the config: the config is read here
    // first to see.
    bool fork_bg = a.fork_bg;
    {
        Settings quiet = a.st;
        quiet.verbose = 0;
        Client probe(c, quiet);
        try {
            if (!probe.configure(d.host, d.user, d.port)) return 255;
        } catch (Stop&) {
            return 255;
        }
        fork_bg = fork_bg || yesno(probe.cfg.get("forkafterauthentication", "no"), false);
        if (fork_bg) {
            std::string cmd = join(a.command, " ");
            if (cmd.empty() && !a.subsystem) cmd = probe.cfg.get("remotecommand", "");
            if (lower(cmd) == "none") cmd.clear();
            bool none = a.no_command || !a.stdio_fwd.empty() || lower(probe.cfg.get("sessiontype", "default")) == "none";
            if (cmd.empty() && !none) {
                live_err(c, "Cannot fork into background without a command to execute.\n");
                return 255;
            }
        }
    }
    if (!fork_bg) return ssh_session(c, a, d, nullptr);
    // ssh -f: the connection runs on as a background process of its own
    // (ps lists it, kill stops it, and the end of the script does), once it
    // has logged in and the forwards listen; until then it is in the
    // foreground, its errors and exit status with it.
    struct Forked {
        std::mutex m;
        std::condition_variable cv;
        bool ready = false, done = false;
        int status = 0;
    };
    auto fk = std::make_shared<Forked>();
    PassGiver pg = pass_giver();
    SshArgs ja = a;
    ja.no_stdin = true;   // -f is -n too
    std::vector<std::string> args = c.args;
    c.sh->start_job(join(c.args, " "), [fk, pg, ja, d, args](Shell& sh) mutable {
        pass_giver() = pg;
        Cmd jc{};
        jc.sh = &sh;
        jc.args = args;
        jc.in = nullptr;
        jc.has_in = false;
        jc.tty = true;
        int st = ssh_session(jc, ja, d, [fk] {
            std::lock_guard<std::mutex> lk(fk->m);
            fk->ready = true;
            fk->cv.notify_all();
        });
        live_out(jc);
        if (!jc.err.empty()) sh.errout_msg(jc.err);
        {
            std::lock_guard<std::mutex> lk(fk->m);
            fk->done = true;
            fk->status = st;
        }
        fk->cv.notify_all();
        return st;
    }, false);
    std::unique_lock<std::mutex> lk(fk->m);
    while (!fk->ready && !fk->done) {
        fk->cv.wait_for(lk, std::chrono::milliseconds(100));
        if (!c.alive()) return 255;   // the job ends with the others
    }
    return fk->ready ? 0 : fk->status;
}

// ─── sshpass ─────────────────────────────────────────────────────────────────

int c_sshpass(Cmd& c) {
    static const char* usage =
        "Usage: sshpass [-f|-d|-p|-e[env_var]] [-hV] command parameters\n"
        "   -f filename   Take password to use from file\n"
        "   -d number     Use number as file descriptor for getting password\n"
        "   -p password   Provide password as argument (security unwise)\n"
        "   -e [env_var]  Password is passed as env-var \"env_var\" if given, \"SSHPASS\" otherwise\n"
        "   With no parameters - password will be taken from stdin\n"
        "\n"
        "   -P prompt     Which string should sshpass search for to detect a password prompt\n"
        "   -v            Be verbose about what you're doing\n"
        "   -h            Show help (this screen)\n"
        "   -V            Print version information\n"
        "At most one of -f, -d, -p or -e should be used\n";
    size_t i = 1;
    int sources = 0;
    std::string pass, prompt = "assword";
    bool have = false, verbose = false;
    std::string rest_in;
    bool use_rest_in = false;
    while (i < c.args.size() && c.args[i].size() > 1 && c.args[i][0] == '-') {
        std::string w = c.args[i];
        if (w == "--") {
            i++;
            break;
        }
        char o = w[1];
        auto value = [&](std::string& out) {
            if (w.size() > 2) out = w.substr(2);
            else if (i + 1 < c.args.size()) out = c.args[++i];
            else return false;
            return true;
        };
        if (o == 'p') {
            if (!value(pass)) {
                c.out += usage;
                return 1;
            }
            have = true;
            sources++;
        } else if (o == 'f') {
            std::string f;
            if (!value(f)) {
                c.out += usage;
                return 1;
            }
            std::string data;
            if (!vfs::read_file(c.path(f), data)) {
                live_err(c, "SSHPASS: Failed to open password file \"" + f + "\": No such file or directory\n");
                return 3;
            }
            pass = data.substr(0, data.find('\n'));
            have = true;
            sources++;
        } else if (o == 'e') {
            std::string var = w.size() > 2 ? w.substr(2) : "SSHPASS";
            if (!c.sh->isset(var)) {
                live_err(c, "sshpass: -e option given but " + var + " environment variable is not set.\n");
                return 3;
            }
            pass = c.sh->get(var);
            have = true;
            sources++;
        } else if (o == 'd') {
            std::string n;
            value(n);
            live_err(c, "sshpass: -d is not supported on the console\n");
            return 3;
        } else if (o == 'P') {
            if (!value(prompt)) {
                c.out += usage;
                return 1;
            }
        } else if (o == 'v') {
            verbose = true;
        } else if (o == 'V') {
            c.out += "sshpass 1.10 (OpenCodeNX)\n";
            return 0;
        } else if (o == 'h') {
            c.out += usage;
            return 0;
        } else {
            live_err(c, std::string("sshpass: invalid option -- '") + o + "'\n");
            c.out += usage;
            return 1;
        }
        i++;
    }
    if (sources > 1) {
        live_err(c, "Conflicting password source\n");
        c.out += usage;
        return 2;
    }
    if (i >= c.args.size()) {
        c.out += usage;
        return 1;
    }
    if (!have) {
        // The first line of stdin is the password; the command gets the rest.
        std::string in = c.has_in && c.in ? *c.in : "";
        size_t nl = in.find('\n');
        pass = in.substr(0, nl);
        rest_in = nl == std::string::npos ? "" : in.substr(nl + 1);
        use_rest_in = true;
    }
    if (verbose) live_err(c, "SSHPASS: searching for password prompt using match \"" + prompt + "\"\n");
    PassGiver saved = pass_giver();
    pass_giver().active = true;
    pass_giver().password = pass;
    pass_giver().prompt = prompt;
    std::vector<std::string> argv(c.args.begin() + (long)i, c.args.end());
    int st = use_rest_in ? c.sh->run_argv(argv, &rest_in, true, live_out(c))
                         : c.sh->run_argv(argv, c.in, c.has_in, live_out(c));
    bool rejected = pass_giver().password == "\x01rejected";
    pass_giver() = saved;
    if (rejected) {
        if (verbose) live_err(c, "SSHPASS: detected prompt, again. Wrong password. Terminating.\n");
        return 5;
    }
    return st;
}

// ─── ssh-keyscan ─────────────────────────────────────────────────────────────

int c_ssh_keyscan(Cmd& c) {
    static const char* usage =
        "usage: ssh-keyscan [-46cDHqv] [-f file] [-O option] [-p port] [-T timeout]\n"
        "                   [-t type] [host | addrlist namelist]\n";
    Settings st;
    st.prog = "ssh-keyscan";
    st.config_file = "none";
    int port = 22, timeout = 5;
    bool hash = false, quiet = false;
    std::string types = "rsa,ecdsa,ed25519";
    std::vector<std::string> hosts;
    for (size_t i = 1; i < c.args.size(); i++) {
        std::string w = c.args[i];
        if (w.size() < 2 || w[0] != '-') {
            hosts.push_back(w);
            continue;
        }
        for (size_t k = 1; k < w.size(); k++) {
            char o = w[k];
            if (strchr("fOpTt", o)) {
                std::string v = k + 1 < w.size() ? w.substr(k + 1) : (i + 1 < c.args.size() ? c.args[++i] : "");
                k = w.size();
                if (o == 'p') port = atoi(v.c_str());
                else if (o == 'T') timeout = atoi(v.c_str());
                else if (o == 't') types = v;
                else if (o == 'f') {
                    std::string data;
                    if (!c.read_input(v, data)) {
                        live_err(c, "ssh-keyscan: " + v + ": No such file or directory\n");
                        return 1;
                    }
                    for (auto& l : split(data, '\n', false)) {
                        std::string t = trim(l);
                        if (!t.empty() && t[0] != '#') hosts.push_back(t.substr(0, t.find_first_of(" \t")));
                    }
                }
                continue;
            }
            if (o == 'H') hash = true;
            else if (o == 'q') quiet = true;
            else if (o == 'v') st.verbose++;
            else if (o == '4') st.cfg.put("addressfamily", {"inet"});
            else if (o == '6') st.cfg.put("addressfamily", {"inet6"});
            else if (o == 'c' || o == 'D') {
                live_err(c, std::string("ssh-keyscan: -") + o + " is not supported on the console\n");
                return 1;
            } else {
                live_err(c, std::string("ssh-keyscan: illegal option -- ") + o + "\n" + usage);
                return 1;
            }
        }
    }
    if (hosts.empty()) {
        live_err(c, usage);
        return 1;
    }
    struct T {
        const char* name;
        const char* algos;
    } table[] = {
        {"rsa", "rsa-sha2-512,rsa-sha2-256,ssh-rsa"},
        {"ecdsa", "ecdsa-sha2-nistp256,ecdsa-sha2-nistp384,ecdsa-sha2-nistp521"},
        {"ed25519", "ssh-ed25519"},
    };
    st.cfg.put("connecttimeout", {std::to_string(timeout)});
    try {
        for (auto& hl : hosts) {
            std::vector<std::string> names = split(hl, ',', false);
            if (names.empty()) continue;
            for (auto& t : split(types, ',', false)) {
                const T* tt = nullptr;
                for (auto& e : table)
                    if (t == e.name || (t == "ssh-rsa" && std::string(e.name) == "rsa") ||
                        (t == "ssh-ed25519" && std::string(e.name) == "ed25519") ||
                        (t.compare(0, 10, "ecdsa-sha2") == 0 && std::string(e.name) == "ecdsa"))
                        tt = &e;
                if (!tt) {
                    if (t == "dsa" || t == "ecdsa-sk" || t == "ed25519-sk") continue;
                    live_err(c, "ssh-keyscan: unknown key type " + t + "\n");
                    return 1;
                }
                Client cl(c, st);
                if (!cl.configure(names[0], "", port)) continue;
                cl.cfg.v["hostkeyalgorithms"] = {tt->algos};
                cl.cfg.v["userknownhostsfile"] = {"none"};
                if (quiet) cl.cfg.v["loglevel"] = {"quiet"};
                std::string blob, banner;
                if (cl.handshake()) {
                    size_t len = 0;
                    int type = 0;
                    const char* key = libssh2_session_hostkey(cl.s, &len, &type);
                    if (key) blob.assign(key, len);
                    if (const char* b = libssh2_session_banner_get(cl.s)) banner = b;
                } else if (cl.fd < 0) {
                    break;   // no connection: the other types won't do better
                }
                if (blob.empty()) continue;
                if (!quiet) live_err(c, "# " + names[0] + ":" + std::to_string(port) + " " + banner + "\n");
                std::vector<std::string> shown;
                for (auto& n : names) shown.push_back(hash ? hash_known_host(known_host_name(n, port)) : known_host_name(n, port));
                c.out += join(shown, ",") + " " + blob_type(blob) + " " + base64_encode(blob) + "\n";
                live_out(c);
            }
        }
    } catch (Stop&) {
        return 1;
    }
    return 0;
}

// ─── ssh-copy-id ─────────────────────────────────────────────────────────────

int c_ssh_copy_id(Cmd& c) {
    static const char* usage =
        "Usage: ssh-copy-id [-h|-?|-f|-n|-s|-x] [-i [identity_file]] [-t target_path] [-F ssh_config] "
        "[[-o ssh_option] ...] [-p port] [user@]hostname\n"
        "\t-f: force mode -- copy keys without trying to check if they are already installed\n"
        "\t-n: dry run    -- no keys are actually copied\n"
        "\t-s: use sftp   -- use sftp instead of executing remote-commands. Can be useful if the remote only allows sftp\n"
        "\t-x: debug      -- enables -x in this shell, for debugging\n"
        "\t-h|-?: print this help\n";
    Settings st;
    st.prog = "ssh-copy-id";
    std::string id, target = ".ssh/authorized_keys", dest;
    bool force = false, dry = false;
    for (size_t i = 1; i < c.args.size(); i++) {
        std::string w = c.args[i];
        if (w == "-f") force = true;
        else if (w == "-n") dry = true;
        else if (w == "-s" || w == "-x") {}
        else if (w == "-h" || w == "-?") {
            c.out += usage;
            return 0;
        } else if (w == "-i") {
            if (i + 1 < c.args.size() && c.args[i + 1][0] != '-' && i + 2 < c.args.size()) id = c.args[++i];
            else id = home_dir(c) + "/.ssh/id_ed25519.pub";
        } else if (w.compare(0, 2, "-i") == 0) id = w.substr(2);
        else if ((w == "-p" || w == "-o" || w == "-F" || w == "-t") && i + 1 < c.args.size()) {
            std::string v = c.args[++i], err;
            if (w == "-p") st.cfg.put("port", {v});
            else if (w == "-F") st.config_file = v;
            else if (w == "-t") target = v;
            else if (!parse_option(st.cfg, v, err)) {
                live_err(c, "command-line line 0: " + err + "\n");
                return 1;
            }
        } else if (w[0] == '-') {
            live_err(c, usage);
            return 1;
        } else {
            dest = w;
        }
    }
    if (dest.empty()) {
        live_err(c, usage);
        return 1;
    }
    // The key: the one given, or the newest ~/.ssh/id*.pub.
    std::string pub;
    if (id.empty()) {
        std::vector<vfs::Entry> ents;
        int64_t best = -1;
        vfs::list_dir(home_dir(c) + "/.ssh", ents);
        for (auto& e : ents) {
            if (e.is_dir || e.name.compare(0, 2, "id") != 0 || e.name.size() < 5 ||
                e.name.compare(e.name.size() - 4, 4, ".pub") != 0)
                continue;
            if (e.mtime > best) {
                best = e.mtime;
                pub = home_dir(c) + "/.ssh/" + e.name;
            }
        }
        if (pub.empty()) {
            live_err(c, "ssh-copy-id: ERROR: No identities found\n");
            return 1;
        }
    } else {
        pub = c.path(id);
        if (pub.size() < 4 || pub.compare(pub.size() - 4, 4, ".pub") != 0) pub += ".pub";
    }
    std::string keys;
    if (!vfs::read_file(pub, keys)) {
        live_err(c, "ssh-copy-id: ERROR: failed to open ID file '" + pub + "': No such file or directory\n");
        return 1;
    }
    live_err(c, "ssh-copy-id: INFO: Source of key(s) to be installed: \"" + pub + "\"\n");
    Dest d;
    {
        std::string h = dest;
        size_t at = h.rfind('@');
        if (at != std::string::npos) {
            d.user = h.substr(0, at);
            h = h.substr(at + 1);
        }
        d.host = h;
    }
    try {
        Client cl(c, st);
        if (!cl.configure(d.host, d.user, -1) || !cl.open()) return 1;
        auto run = [&](const std::string& cmd, const std::string& in, std::string& out) {
            LIBSSH2_CHANNEL* ch = cl.channel();
            if (!ch) return -1;
            if (cl.call([&] { return libssh2_channel_exec(ch, cmd.c_str()); })) {
                libssh2_channel_free(ch);
                return -1;
            }
            size_t sent = 0;
            while (sent < in.size()) {
                ssize_t w = cl.call([&] { return libssh2_channel_write(ch, in.data() + sent, in.size() - sent); });
                if (w <= 0) break;
                sent += (size_t)w;
            }
            cl.call([&] { return libssh2_channel_send_eof(ch); });
            char buf[8192];
            for (;;) {
                ssize_t n = cl.call([&] { return libssh2_channel_read(ch, buf, sizeof buf); });
                if (n <= 0) break;
                out.append(buf, (size_t)n);
            }
            cl.call([&] { return libssh2_channel_close(ch); });
            int stt = libssh2_channel_get_exit_status(ch);
            libssh2_channel_free(ch);
            return stt;
        };
        std::string existing, todo;
        if (!force) {
            live_err(c, "ssh-copy-id: INFO: attempting to log in with the new key(s), to filter out any that are already installed\n");
            run("cat " + target + " 2>/dev/null", "", existing);
        }
        int count = 0;
        for (auto& l : split(keys, '\n', false)) {
            std::string k = trim(l);
            if (k.empty() || k[0] == '#') continue;
            std::vector<std::string> w;
            split_args(k, w);
            if (w.size() >= 2 && !force && existing.find(w[0] + " " + w[1]) != std::string::npos) continue;
            todo += k + "\n";
            count++;
        }
        if (!count) {
            live_err(c, "\nssh-copy-id: WARNING: All keys were skipped because they already exist on the remote system.\n"
                        "\t\t(if you think this is a mistake, you may want to use -f option)\n\n");
            return 0;
        }
        if (!force)
            live_err(c, "ssh-copy-id: INFO: " + std::to_string(count) +
                            " key(s) remain to be installed -- if you are prompted now it is to install the new keys\n");
        if (dry) {
            live_err(c, "=-=-=-=-=-=-=-=\nWould have added the following key(s):\n\n" + todo + "=-=-=-=-=-=-=-=\n");
            return 0;
        }
        std::string dir = vfs::dirname("/" + target).substr(1);
        std::string cmd = "exec sh -c 'cd ; umask 077 ; mkdir -p \"" + (dir.empty() ? std::string(".") : dir) +
                          "\" && { [ -z \"`tail -1c " + target + " 2>/dev/null`\" ] || echo >> \"" + target +
                          "\" || exit 1; } && cat >> \"" + target + "\" || exit 1 ; if type restorecon >/dev/null 2>&1 ; "
                          "then restorecon -F \"" + (dir.empty() ? std::string(".") : dir) + "\" \"" + target + "\" ; fi'";
        std::string out;
        if (run(cmd, todo, out) != 0) {
            live_err(c, "ssh-copy-id: ERROR: failed to add the keys\n");
            return 1;
        }
        std::string how = "ssh";
        if (cl.port != 22) how += " -p " + std::to_string(cl.port);
        live_err(c, "\nNumber of key(s) added: " + std::to_string(count) + "\n\nNow try logging into the machine, with: \"" +
                        how + " '" + dest + "'\"\nand check to make sure that only the key(s) you wanted were added.\n\n");
        return 0;
    } catch (Stop&) {
        return 1;
    }
}

}  // namespace oc::nxsh::ssh

namespace oc::nxsh {

int c_scp(Cmd& c);        // nxsh_sftp.cpp
int c_sftp(Cmd& c);       // nxsh_sftp.cpp
int c_ssh_keygen(Cmd& c); // nxsh_sshkey.cpp

void ssh_builtins(std::map<std::string, Builtin>& m) {
    m["ssh"] = ssh::c_ssh;
    m["sshpass"] = ssh::c_sshpass;
    m["ssh-keyscan"] = ssh::c_ssh_keyscan;
    m["ssh-copy-id"] = ssh::c_ssh_copy_id;
    m["scp"] = c_scp;
    m["sftp"] = c_sftp;
    m["ssh-keygen"] = c_ssh_keygen;
    ssh::agent_builtins(m);
}

void ssh_help(std::map<std::string, std::string>& h) {
    h["ssh"] = "ssh [-46CfgNnqTtVv] [-D [BIND:]PORT] [-F CONFIG] [-i KEY] [-J JUMP] [-L [BIND:]PORT:HOST:HOSTPORT] "
               "[-l USER] [-o OPTION] [-p PORT] [-Q QUERY] [-R [BIND:]PORT[:HOST:HOSTPORT]] [-W HOST:PORT] "
               "[user@]host [COMMAND...]   OpenSSH's client (libssh2): ~/.ssh/config, known_hosts, Ed25519/ECDSA/RSA "
               "keys, passwords via sshpass, jump hosts, port forwarding";
    h["sshpass"] = "sshpass [-p PASS | -f FILE | -e[VAR]] [-P PROMPT] COMMAND...   give ssh, scp, sftp a password";
    h["ssh-agent"] = "ssh-agent [-c | -s] [-Dd] [-a SOCKET] [-t LIFE] [COMMAND...] | ssh-agent -k   "
                     "hold keys in memory for ssh (eval \"$(ssh-agent)\"), until -k, kill PID or the app ends";
    h["ssh-add"] = "ssh-add [-cDdLlqXx] [-E HASH] [-t LIFE] [FILE...] | ssh-add -T PUBKEY...   add keys to ssh-agent, "
                   "list (-l, -L), remove (-d, -D), lock (-x, -X)";
    h["ssh-keyscan"] = "ssh-keyscan [-46Hqv] [-f FILE] [-p PORT] [-T SECS] [-t TYPES] HOST...   print hosts' public keys";
    h["ssh-copy-id"] = "ssh-copy-id [-fn] [-i KEY] [-p PORT] [-o OPTION] [user@]host   add your public key to a host's authorized_keys";
    h["scp"] = "scp [-346BCOpqRrv] [-F CONFIG] [-i KEY] [-l LIMIT] [-o OPTION] [-P PORT] SOURCE... TARGET   copy files over SSH (SFTP)";
    h["sftp"] = "sftp [-46aCfNpqrv] [-b BATCH] [-F CONFIG] [-i KEY] [-o OPTION] [-P PORT] DEST   SFTP client (commands from -b or stdin)";
    h["ssh-keygen"] = "ssh-keygen [-t ed25519|ecdsa|rsa] [-b BITS] [-C COMMENT] [-f FILE] [-N PASS] | -l | -y | -p | -c | -F HOST | -R HOST | -H   make and manage SSH keys";
}

}  // namespace oc::nxsh
