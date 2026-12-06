// util.cpp — see util.hpp.
#include "util.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <random>

namespace oc {

// ─── Strings ─────────────────────────────────────────────────────────────────

static bool is_space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v'; }

std::string trim(std::string_view s) {
    size_t a = 0, b = s.size();
    while (a < b && is_space(s[a])) a++;
    while (b > a && is_space(s[b - 1])) b--;
    return std::string(s.substr(a, b - a));
}

std::string trim_right(std::string_view s) {
    size_t b = s.size();
    while (b > 0 && is_space(s[b - 1])) b--;
    return std::string(s.substr(0, b));
}

std::vector<std::string> split(std::string_view s, char sep, bool keep_empty) {
    std::vector<std::string> out;
    size_t start = 0;
    for (size_t i = 0; i <= s.size(); i++) {
        if (i == s.size() || s[i] == sep) {
            if (keep_empty || i > start) out.emplace_back(s.substr(start, i - start));
            start = i + 1;
        }
    }
    return out;
}

std::vector<std::string> split_lines(std::string_view s) {
    std::vector<std::string> out;
    size_t start = 0;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '\n') {
            size_t end = i;
            if (end > start && s[end - 1] == '\r') end--;
            out.emplace_back(s.substr(start, end - start));
            start = i + 1;
        }
    }
    if (start < s.size()) {
        size_t end = s.size();
        if (end > start && s[end - 1] == '\r') end--;
        out.emplace_back(s.substr(start, end - start));
    }
    return out;
}

std::string join(const std::vector<std::string>& parts, std::string_view sep) {
    std::string out;
    for (size_t i = 0; i < parts.size(); i++) {
        if (i) out += sep;
        out += parts[i];
    }
    return out;
}

bool starts_with(std::string_view s, std::string_view prefix) {
    return s.size() >= prefix.size() && s.compare(0, prefix.size(), prefix) == 0;
}

bool ends_with(std::string_view s, std::string_view suffix) {
    return s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

bool contains(std::string_view s, std::string_view needle) { return s.find(needle) != std::string_view::npos; }

bool icontains(std::string_view s, std::string_view needle) {
    return to_lower(s).find(to_lower(needle)) != std::string::npos;
}

std::string to_lower(std::string_view s) {
    std::string out(s);
    for (auto& c : out)
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    return out;
}

std::string replace_all(std::string s, std::string_view from, std::string_view to) {
    if (from.empty()) return s;
    size_t pos = 0;
    while ((pos = s.find(from, pos)) != std::string::npos) {
        s.replace(pos, from.size(), to);
        pos += to.size();
    }
    return s;
}

size_t count_occurrences(std::string_view s, std::string_view needle) {
    if (needle.empty()) return 0;
    size_t n = 0, pos = 0;
    while ((pos = s.find(needle, pos)) != std::string_view::npos) {
        n++;
        pos += needle.size();
    }
    return n;
}

std::string human_bytes(uint64_t n) {
    const char* units[] = {"B", "KB", "MB", "GB", "TB"};
    double v = (double)n;
    int u = 0;
    while (v >= 1024 && u < 4) { v /= 1024; u++; }
    char buf[32];
    if (u == 0) snprintf(buf, sizeof buf, "%llu B", (unsigned long long)n);
    else snprintf(buf, sizeof buf, v >= 100 ? "%.0f %s" : "%.1f %s", v, units[u]);
    return buf;
}

std::string format_int(int64_t n) {
    std::string digits = std::to_string(n < 0 ? -n : n);
    std::string out;
    int c = 0;
    for (size_t i = digits.size(); i > 0; i--) {
        out.insert(out.begin(), digits[i - 1]);
        if (++c % 3 == 0 && i > 1) out.insert(out.begin(), ',');
    }
    if (n < 0) out.insert(out.begin(), '-');
    return out;
}

std::string html_unescape(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] != '&') { out += s[i]; continue; }
        size_t semi = s.find(';', i);
        if (semi == std::string_view::npos || semi - i > 10) { out += '&'; continue; }
        std::string_view ent = s.substr(i + 1, semi - i - 1);
        if (ent == "amp") out += '&';
        else if (ent == "lt") out += '<';
        else if (ent == "gt") out += '>';
        else if (ent == "quot") out += '"';
        else if (ent == "apos" || ent == "#39") out += '\'';
        else if (ent == "nbsp") out += ' ';
        else if (ent == "mdash") out += "—";
        else if (ent == "ndash") out += "–";
        else if (ent == "hellip") out += "…";
        else if (ent == "copy") out += "©";
        else if (!ent.empty() && ent[0] == '#') {
            uint32_t cp = 0;
            if (ent.size() > 1 && (ent[1] == 'x' || ent[1] == 'X')) cp = (uint32_t)strtoul(std::string(ent.substr(2)).c_str(), nullptr, 16);
            else cp = (uint32_t)strtoul(std::string(ent.substr(1)).c_str(), nullptr, 10);
            if (cp) utf8_append(out, cp);
        } else {
            out.append(s.substr(i, semi - i + 1));
        }
        i = semi;
    }
    return out;
}

std::string html_escape(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        switch (c) {
            case '&': out += "&amp;"; break;
            case '<': out += "&lt;"; break;
            case '>': out += "&gt;"; break;
            case '"': out += "&quot;"; break;
            default: out += c;
        }
    }
    return out;
}

std::string shell_quote(std::string_view s) {
    if (s.empty()) return "''";
    bool safe = true;
    for (char c : s)
        if (!(isalnum((unsigned char)c) || strchr("/._-:+=@%,", c))) { safe = false; break; }
    if (safe) return std::string(s);
    std::string out = "'";
    for (char c : s) {
        if (c == '\'') out += "'\\''";
        else out += c;
    }
    out += "'";
    return out;
}

// ─── UTF-8 ───────────────────────────────────────────────────────────────────

uint32_t utf8_next(std::string_view s, size_t& i) {
    unsigned char c = (unsigned char)s[i];
    if (c < 0x80) { i++; return c; }
    int n = 0;
    uint32_t cp = 0;
    if ((c & 0xE0) == 0xC0) { n = 1; cp = c & 0x1F; }
    else if ((c & 0xF0) == 0xE0) { n = 2; cp = c & 0x0F; }
    else if ((c & 0xF8) == 0xF0) { n = 3; cp = c & 0x07; }
    else { i++; return 0xFFFD; }
    for (int k = 1; k <= n; k++) {
        if (i + (size_t)k >= s.size()) { i++; return 0xFFFD; }
        unsigned char cc = (unsigned char)s[i + (size_t)k];
        if ((cc & 0xC0) != 0x80) { i++; return 0xFFFD; }
        cp = (cp << 6) | (cc & 0x3F);
    }
    i += (size_t)n + 1;
    return cp;
}

void utf8_append(std::string& out, uint32_t c) {
    if (c < 0x80) out += (char)c;
    else if (c < 0x800) { out += (char)(0xC0 | (c >> 6)); out += (char)(0x80 | (c & 0x3F)); }
    else if (c < 0x10000) { out += (char)(0xE0 | (c >> 12)); out += (char)(0x80 | ((c >> 6) & 0x3F)); out += (char)(0x80 | (c & 0x3F)); }
    else { out += (char)(0xF0 | (c >> 18)); out += (char)(0x80 | ((c >> 12) & 0x3F)); out += (char)(0x80 | ((c >> 6) & 0x3F)); out += (char)(0x80 | (c & 0x3F)); }
}

std::string utf8_truncate(std::string_view s, size_t max_bytes) {
    if (s.size() <= max_bytes) return std::string(s);
    size_t cut = max_bytes;
    while (cut > 0 && ((unsigned char)s[cut] & 0xC0) == 0x80) cut--;
    return std::string(s.substr(0, cut));
}

int cp_width(uint32_t cp) {
    if (cp == 0) return 0;
    if (cp < 0x20 || (cp >= 0x7F && cp < 0xA0)) return 0;
    if (cp >= 0x300 && cp < 0x370) return 0;          // combining marks
    if (cp == 0x200B || cp == 0x200D || (cp >= 0xFE00 && cp <= 0xFE0F)) return 0;
    if ((cp >= 0x1100 && cp <= 0x115F) || (cp >= 0x2E80 && cp <= 0xA4CF) ||
        (cp >= 0xAC00 && cp <= 0xD7A3) || (cp >= 0xF900 && cp <= 0xFAFF) ||
        (cp >= 0xFE30 && cp <= 0xFE4F) || (cp >= 0xFF00 && cp <= 0xFF60) ||
        (cp >= 0xFFE0 && cp <= 0xFFE6) || (cp >= 0x1F300 && cp <= 0x1F64F) ||
        (cp >= 0x1F900 && cp <= 0x1F9FF) || (cp >= 0x20000 && cp <= 0x3FFFD))
        return 2;
    return 1;
}

int utf8_width(std::string_view s) {
    int w = 0;
    size_t i = 0;
    while (i < s.size()) w += cp_width(utf8_next(s, i));
    return w;
}

bool utf8_valid(std::string_view s) {
    size_t i = 0;
    while (i < s.size()) {
        size_t before = i;
        uint32_t cp = utf8_next(s, i);
        if (cp == 0xFFFD) {
            // A literal U+FFFD is 3 bytes EF BF BD.
            if (!(i - before == 3 && (unsigned char)s[before] == 0xEF)) return false;
        }
    }
    return true;
}

std::string utf8_sanitize(std::string_view s) {
    if (utf8_valid(s)) return std::string(s);
    std::string out;
    out.reserve(s.size());
    size_t i = 0;
    while (i < s.size()) utf8_append(out, utf8_next(s, i));
    return out;
}

// ─── Time and ids ────────────────────────────────────────────────────────────

int64_t now_ms() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

int64_t now_us() {
    using namespace std::chrono;
    return duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count();
}

std::string iso_time(int64_t ms) {
    time_t t = (time_t)(ms / 1000);
    struct tm tmv;
    gmtime_r(&t, &tmv);
    char buf[32];
    strftime(buf, sizeof buf, "%Y-%m-%dT%H:%M:%SZ", &tmv);
    return buf;
}

std::string local_time_string(int64_t ms) {
    time_t t = (time_t)(ms / 1000);
    struct tm tmv;
    localtime_r(&t, &tmv);
    char buf[32];
    strftime(buf, sizeof buf, "%Y-%m-%d %H:%M", &tmv);
    return buf;
}

std::string relative_time(int64_t ms) {
    int64_t d = (now_ms() - ms) / 1000;
    if (d < 0) d = 0;
    char buf[32];
    if (d < 60) return "just now";
    if (d < 3600) snprintf(buf, sizeof buf, "%lldm ago", (long long)(d / 60));
    else if (d < 86400) snprintf(buf, sizeof buf, "%lldh ago", (long long)(d / 3600));
    else snprintf(buf, sizeof buf, "%lldd ago", (long long)(d / 86400));
    return buf;
}

uint64_t random_u64() {
    static std::mt19937_64 rng((uint64_t)now_ms() ^ 0x9E3779B97F4A7C15ull ^ (uint64_t)(uintptr_t)&rng);
    static std::atomic<uint64_t> mix{0};
    return rng() ^ (mix.fetch_add(0x632BE59BD9B4E019ull));
}

std::string new_id(std::string_view prefix) {
    static std::atomic<uint32_t> counter{0};
    char buf[64];
    snprintf(buf, sizeof buf, "%.*s_%012llx%04x%06llx", (int)prefix.size(), prefix.data(),
             (unsigned long long)now_ms(), (unsigned)(counter.fetch_add(1) & 0xFFFF),
             (unsigned long long)(random_u64() & 0xFFFFFF));
    return buf;
}

// ─── Matching ────────────────────────────────────────────────────────────────

bool wildcard_match(std::string_view pat, std::string_view txt) {
    size_t p = 0, t = 0, star = std::string_view::npos, mark = 0;
    while (t < txt.size()) {
        if (p < pat.size() && (pat[p] == '?' || pat[p] == txt[t])) { p++; t++; }
        else if (p < pat.size() && pat[p] == '*') { star = p++; mark = t; }
        else if (star != std::string_view::npos) { p = star + 1; t = ++mark; }
        else return false;
    }
    while (p < pat.size() && pat[p] == '*') p++;
    return p == pat.size();
}

bool has_glob_chars(std::string_view s) {
    for (char c : s)
        if (c == '*' || c == '?' || c == '[' || c == '{') return true;
    return false;
}

// Expands {a,b} alternatives into separate patterns (one level of nesting is
// enough for real-world use; nested braces expand recursively).
static void expand_braces(const std::string& pat, std::vector<std::string>& out) {
    size_t open = pat.find('{');
    if (open == std::string::npos) { out.push_back(pat); return; }
    int depth = 0;
    size_t close = std::string::npos;
    std::vector<size_t> commas;
    for (size_t i = open; i < pat.size(); i++) {
        if (pat[i] == '{') depth++;
        else if (pat[i] == '}') { if (--depth == 0) { close = i; break; } }
        else if (pat[i] == ',' && depth == 1) commas.push_back(i);
    }
    if (close == std::string::npos) { out.push_back(pat); return; }
    std::string pre = pat.substr(0, open), post = pat.substr(close + 1);
    size_t start = open + 1;
    commas.push_back(close);
    for (size_t c : commas) {
        expand_braces(pre + pat.substr(start, c - start) + post, out);
        start = c + 1;
    }
}

static bool class_match(std::string_view pat, size_t& p, char c) {
    // pat[p] == '['
    size_t i = p + 1;
    bool neg = false;
    if (i < pat.size() && (pat[i] == '!' || pat[i] == '^')) { neg = true; i++; }
    bool matched = false;
    size_t first = i;
    while (i < pat.size() && (pat[i] != ']' || i == first)) {
        if (i + 2 < pat.size() && pat[i + 1] == '-' && pat[i + 2] != ']') {
            if (c >= pat[i] && c <= pat[i + 2]) matched = true;
            i += 3;
        } else {
            if (pat[i] == c) matched = true;
            i++;
        }
    }
    if (i >= pat.size()) return false;  // unterminated
    p = i + 1;
    return matched != neg;
}

static bool glob_seg(std::string_view pat, std::string_view txt) {
    // '*' and '?' never match '/'; '**' handled by the caller via segments.
    size_t p = 0, t = 0, star = std::string_view::npos, mark = 0;
    while (t < txt.size()) {
        if (p < pat.size() && pat[p] == '[') {
            size_t pp = p;
            if (class_match(pat, pp, txt[t])) { p = pp; t++; continue; }
        } else if (p < pat.size() && (pat[p] == '?' ? txt[t] != '/' : pat[p] == txt[t]) && pat[p] != '*') {
            p++; t++; continue;
        } else if (p < pat.size() && pat[p] == '*') {
            star = p++; mark = t; continue;
        }
        if (star != std::string_view::npos && txt[mark] != '/') { p = star + 1; t = ++mark; continue; }
        return false;
    }
    while (p < pat.size() && pat[p] == '*') p++;
    return p == pat.size();
}

static bool glob_parts(const std::vector<std::string>& pp, size_t pi, const std::vector<std::string>& tp, size_t ti) {
    while (pi < pp.size()) {
        if (pp[pi] == "**") {
            if (pi + 1 == pp.size()) return true;
            for (size_t k = ti; k <= tp.size(); k++)
                if (glob_parts(pp, pi + 1, tp, k)) return true;
            return false;
        }
        if (ti >= tp.size()) return false;
        if (!glob_seg(pp[pi], tp[ti])) return false;
        pi++; ti++;
    }
    return ti == tp.size();
}

bool glob_match(std::string_view pattern, std::string_view path) {
    std::vector<std::string> pats;
    expand_braces(std::string(pattern), pats);
    std::vector<std::string> tp = split(path, '/', false);
    for (const auto& p : pats) {
        std::vector<std::string> pp = split(p, '/', false);
        if (glob_parts(pp, 0, tp, 0)) return true;
    }
    return false;
}

// ─── Base64 ──────────────────────────────────────────────────────────────────

static const char kB64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

std::string base64_encode(std::string_view data) {
    std::string out;
    out.reserve((data.size() + 2) / 3 * 4);
    size_t i = 0;
    while (i + 2 < data.size()) {
        uint32_t v = ((uint8_t)data[i] << 16) | ((uint8_t)data[i + 1] << 8) | (uint8_t)data[i + 2];
        out += kB64[v >> 18]; out += kB64[(v >> 12) & 63]; out += kB64[(v >> 6) & 63]; out += kB64[v & 63];
        i += 3;
    }
    if (i + 1 == data.size()) {
        uint32_t v = (uint8_t)data[i] << 16;
        out += kB64[v >> 18]; out += kB64[(v >> 12) & 63]; out += "==";
    } else if (i + 2 == data.size()) {
        uint32_t v = ((uint8_t)data[i] << 16) | ((uint8_t)data[i + 1] << 8);
        out += kB64[v >> 18]; out += kB64[(v >> 12) & 63]; out += kB64[(v >> 6) & 63]; out += '=';
    }
    return out;
}

std::string base64_decode(std::string_view b64) {
    int map[256];
    for (int& m : map) m = -1;
    for (int i = 0; i < 64; i++) map[(unsigned char)kB64[i]] = i;
    map[(unsigned char)'-'] = 62;  // url-safe variants
    map[(unsigned char)'_'] = 63;
    std::string out;
    uint32_t acc = 0;
    int bits = 0;
    for (char c : b64) {
        int v = map[(unsigned char)c];
        if (v < 0) continue;
        acc = (acc << 6) | (uint32_t)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out += (char)((acc >> bits) & 0xFF);
        }
    }
    return out;
}

// ─── SHA-256 ─────────────────────────────────────────────────────────────────

static const uint32_t kK[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};

static inline uint32_t rotr(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

static void sha256_block(uint32_t h[8], const uint8_t* p) {
    uint32_t w[64];
    for (int i = 0; i < 16; i++) w[i] = (uint32_t)p[i * 4] << 24 | (uint32_t)p[i * 4 + 1] << 16 | (uint32_t)p[i * 4 + 2] << 8 | p[i * 4 + 3];
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
    for (int i = 0; i < 64; i++) {
        uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
        uint32_t ch = (e & f) ^ (~e & g);
        uint32_t t1 = hh + S1 + ch + kK[i] + w[i];
        uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
        uint32_t mj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = S0 + mj;
        hh = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
}

Sha256::Sha256() {
    const uint32_t init[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    memcpy(h, init, sizeof h);
}

void Sha256::update(const void* data, size_t n) {
    const uint8_t* p = (const uint8_t*)data;
    len += n;
    while (n > 0) {
        size_t take = 64 - used < n ? 64 - used : n;
        memcpy(buf + used, p, take);
        used += take; p += take; n -= take;
        if (used == 64) { sha256_block(h, buf); used = 0; }
    }
}

static std::string hex_bytes(const uint8_t* d, size_t n) {
    static const char* k = "0123456789abcdef";
    std::string out;
    for (size_t i = 0; i < n; i++) { out += k[d[i] >> 4]; out += k[d[i] & 15]; }
    return out;
}

std::string Sha256::hex() {
    uint64_t bits = len * 8;
    uint8_t pad = 0x80;
    update(&pad, 1);
    uint8_t zero = 0;
    while (used != 56) update(&zero, 1);
    uint8_t lenb[8];
    for (int i = 0; i < 8; i++) lenb[i] = (uint8_t)(bits >> (56 - 8 * i));
    update(lenb, 8);
    uint8_t out[32];
    for (int i = 0; i < 8; i++) { out[i * 4] = (uint8_t)(h[i] >> 24); out[i * 4 + 1] = (uint8_t)(h[i] >> 16); out[i * 4 + 2] = (uint8_t)(h[i] >> 8); out[i * 4 + 3] = (uint8_t)h[i]; }
    return hex_bytes(out, 32);
}

std::string sha256_hex(std::string_view data) {
    Sha256 s;
    s.update(data.data(), data.size());
    return s.hex();
}

// ─── MD5 ─────────────────────────────────────────────────────────────────────

static const uint32_t kMd5K[64] = {
    0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501,
    0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be, 0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821,
    0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa, 0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8,
    0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed, 0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a,
    0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c, 0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70,
    0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05, 0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
    0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1,
    0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1, 0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391};
static const int kMd5R[64] = {7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22,
                              5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20,
                              4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23,
                              6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21};

static void md5_block(uint32_t& A, uint32_t& B, uint32_t& C, uint32_t& D, const uint8_t* p) {
    uint32_t m[16];
    for (int i = 0; i < 16; i++) m[i] = (uint32_t)p[i * 4] | (uint32_t)p[i * 4 + 1] << 8 | (uint32_t)p[i * 4 + 2] << 16 | (uint32_t)p[i * 4 + 3] << 24;
    uint32_t a = A, b = B, c = C, d = D;
    for (int i = 0; i < 64; i++) {
        uint32_t f;
        int g;
        if (i < 16) { f = (b & c) | (~b & d); g = i; }
        else if (i < 32) { f = (d & b) | (~d & c); g = (5 * i + 1) % 16; }
        else if (i < 48) { f = b ^ c ^ d; g = (3 * i + 5) % 16; }
        else { f = c ^ (b | ~d); g = (7 * i) % 16; }
        uint32_t tmp = d;
        d = c;
        c = b;
        uint32_t x = a + f + kMd5K[i] + m[g];
        b = b + ((x << kMd5R[i]) | (x >> (32 - kMd5R[i])));
        a = tmp;
    }
    A += a; B += b; C += c; D += d;
}

Md5::Md5() : a(0x67452301), b(0xefcdab89), c(0x98badcfe), d(0x10325476) {}

void Md5::update(const void* data, size_t n) {
    const uint8_t* p = (const uint8_t*)data;
    len += n;
    while (n > 0) {
        size_t take = 64 - used < n ? 64 - used : n;
        memcpy(buf + used, p, take);
        used += take; p += take; n -= take;
        if (used == 64) { md5_block(a, b, c, d, buf); used = 0; }
    }
}

std::string Md5::hex() {
    uint64_t bits = len * 8;
    uint8_t pad = 0x80;
    update(&pad, 1);
    uint8_t zero = 0;
    while (used != 56) update(&zero, 1);
    uint8_t lenb[8];
    for (int i = 0; i < 8; i++) lenb[i] = (uint8_t)(bits >> (8 * i));
    update(lenb, 8);
    uint8_t out[16];
    uint32_t v[4] = {a, b, c, d};
    for (int i = 0; i < 4; i++) for (int k = 0; k < 4; k++) out[i * 4 + k] = (uint8_t)(v[i] >> (8 * k));
    return hex_bytes(out, 16);
}

std::string md5_hex(std::string_view data) {
    Md5 m;
    m.update(data.data(), data.size());
    return m.hex();
}

// ─── CRC-32 ──────────────────────────────────────────────────────────────────

uint32_t crc32_update(uint32_t crc, const void* data, size_t n) {
    static uint32_t table[256];
    static bool init = false;
    if (!init) {
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            table[i] = c;
        }
        init = true;
    }
    const uint8_t* p = (const uint8_t*)data;
    crc = ~crc;
    for (size_t i = 0; i < n; i++) crc = table[(crc ^ p[i]) & 0xFF] ^ (crc >> 8);
    return ~crc;
}

}  // namespace oc
