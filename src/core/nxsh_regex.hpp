// nxsh_regex.hpp — POSIX regular expressions as glibc's regcomp/re_search read
// them with the GNU syntax sed uses: basic (BRE) and extended (ERE) syntax,
// \+ \? \| in BRE, back references, \w \W \s \S \b \B \< \> \` \', intervals,
// bracket expressions with [:classes:] [=x=] [.x.], and glibc's error
// messages. Matches are leftmost-longest. Written for nxsh (no std::regex:
// it is slow, recursive enough to overflow the console's stack on long
// lines, and finds leftmost-first matches, which sed and grep must not).
#pragma once
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace oc::nxsh {

class Regex {
public:
    enum Flags {
        kExtended = 1,   // ERE instead of BRE
        kIcase = 2,      // ignore case
        kNewline = 4,    // ^ and $ also match at line ends; . and [^…] don't match a newline
        kUtf8 = 8,       // characters are UTF-8 sequences (else bytes, as LC_ALL=C)
        kNoGnuOps = 16,  // POSIX only: \w \s \b \< \` … are plain characters, and so are BRE's \+ \? \|
        kParenOrd = 32,  // an unmatched ) or \) is a plain character
        kGrep = 64,      // grep's syntax (RE_SYNTAX_GREP/EGREP): BRE allows a** and a leading \{;
                         // ERE reads a bad interval as plain text and skips a leading * + ? {
    };
    Regex();
    ~Regex();
    Regex(Regex&&) noexcept;
    Regex& operator=(Regex&&) noexcept;

    // False with glibc's message in err ("Unmatched ( or \\(") when the
    // pattern is not valid.
    bool compile(const std::string& pattern, int flags, std::string& err);
    bool ok() const { return p_ != nullptr; }
    size_t groups() const;   // number of ( ) groups
    // The leftmost-longest match that starts at `from` or later in
    // text[0, len). The bytes before `from` are context for ^ \b \< \`, as
    // with re_search over the whole buffer. On a match, `m` (when given) gets
    // 2 * (groups() + 1) offsets: start and end of the match, then of each
    // group, -1 for a group that took no part. `eol` is the line end ^ and $
    // see in kNewline mode.
    bool search(const char* text, size_t len, size_t from, std::vector<long>* m = nullptr, char eol = '\n') const;
    // The longest match that starts at `at` (glibc's re_match): its length, or -1.
    // With not_eol, $ does not hold at the end of the text.
    long match_at(const char* text, size_t len, size_t at, bool not_eol = false) const;

    struct Impl;   // the compiled program (nxsh_regex.cpp)

private:
    std::unique_ptr<Impl> p_;
};

// UTF-8 helpers shared with sed (y, \U \L \u \l, l).
// Length (1–4) of the valid UTF-8 character at s[0, n) and its code point;
// 0 when the bytes there are not one.
int utf8_decode(const unsigned char* s, size_t n, uint32_t& cp);
void utf8_append(std::string& out, uint32_t cp);
// Simple one-to-one case mappings (ASCII, Latin, Greek, Cyrillic, Armenian).
uint32_t uni_lower(uint32_t cp);
uint32_t uni_upper(uint32_t cp);
// glibc's C.UTF-8 classes of a code point from 0x80 up (0 below): 1 alpha,
// 2 upper, 4 lower, 8 space, 16 print, 32 punct, 64 cntrl, 128 blank.
unsigned uni_class_bits(uint32_t cp);
// The locale's character type is UTF-8 (LC_ALL, else LC_CTYPE, else LANG).
bool locale_is_utf8(const std::string& lc_all, const std::string& lc_ctype, const std::string& lang);

}  // namespace oc::nxsh
