// util.hpp — strings, ids, time, wildcards, UTF-8, base64 and hashes.
#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace oc {

// ─── Strings ─────────────────────────────────────────────────────────────────
std::string trim(std::string_view s);
std::string trim_right(std::string_view s);
std::vector<std::string> split(std::string_view s, char sep, bool keep_empty = true);
std::vector<std::string> split_lines(std::string_view s);   // handles \r\n
std::string join(const std::vector<std::string>& parts, std::string_view sep);
bool starts_with(std::string_view s, std::string_view prefix);
bool ends_with(std::string_view s, std::string_view suffix);
bool contains(std::string_view s, std::string_view needle);
bool icontains(std::string_view s, std::string_view needle);
std::string to_lower(std::string_view s);
std::string replace_all(std::string s, std::string_view from, std::string_view to);
size_t count_occurrences(std::string_view s, std::string_view needle);
std::string human_bytes(uint64_t n);
std::string format_int(int64_t n);                 // 12,345
std::string html_unescape(std::string_view s);
std::string html_escape(std::string_view s);
std::string shell_quote(std::string_view s);

// ─── UTF-8 ───────────────────────────────────────────────────────────────────
// Decodes one code point at s[i], advances i. Invalid bytes yield U+FFFD.
uint32_t utf8_next(std::string_view s, size_t& i);
void utf8_append(std::string& out, uint32_t cp);
// Truncates to at most max_bytes without splitting a character.
std::string utf8_truncate(std::string_view s, size_t max_bytes);
// Columns a code point takes in a monospace grid (0, 1 or 2).
int cp_width(uint32_t cp);
int utf8_width(std::string_view s);
bool utf8_valid(std::string_view s);
// Replaces invalid sequences with U+FFFD (so JSON stays valid).
std::string utf8_sanitize(std::string_view s);

// ─── Time and ids ────────────────────────────────────────────────────────────
int64_t now_ms();
int64_t now_us();                                 // a steady clock, for measuring
std::string iso_time(int64_t ms);                 // 2026-12-06T13:02:00Z
std::string local_time_string(int64_t ms);        // 2026-12-06 14:02
std::string relative_time(int64_t ms);            // "3m ago"
// Sortable unique id: prefix_ + 12 hex digits of time + counter + random.
std::string new_id(std::string_view prefix);
uint64_t random_u64();

// ─── Matching ────────────────────────────────────────────────────────────────
// Permission-style wildcard: '*' matches anything (including '/'), '?' one char.
bool wildcard_match(std::string_view pattern, std::string_view text);
// Path glob: '**' any depth, '*' within one segment, '?', '[abc]', '{a,b}'.
bool glob_match(std::string_view pattern, std::string_view path);
bool has_glob_chars(std::string_view s);

// ─── Encodings and hashes ────────────────────────────────────────────────────
std::string base64_encode(std::string_view data);
std::string base64_decode(std::string_view b64);
std::string sha256_hex(std::string_view data);
std::string md5_hex(std::string_view data);
std::string sha1_hex(std::string_view data);
std::string sha224_hex(std::string_view data);
std::string sha384_hex(std::string_view data);
std::string sha512_hex(std::string_view data);

struct Sha256 {
    uint32_t h[8];
    uint64_t len = 0;
    uint8_t buf[64];
    size_t used = 0;
    Sha256();
    void update(const void* data, size_t n);
    std::string hex();
};

struct Md5 {
    uint32_t a, b, c, d;
    uint64_t len = 0;
    uint8_t buf[64];
    size_t used = 0;
    Md5();
    void update(const void* data, size_t n);
    std::string hex();
};

uint32_t crc32_update(uint32_t crc, const void* data, size_t n);

}  // namespace oc
