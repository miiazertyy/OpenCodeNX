// ecma_regex.hpp — JavaScript (ECMAScript) regular expressions on QuickJS's
// libregexp, for grep -P, find -regex, the grep tool and the like. Text is
// matched byte by byte (each byte a character, as std::regex on char did);
// the pattern's own UTF-8 is read the same way, so "é" matches the bytes of
// "é". libregexp backtracks on a heap stack, so long lines can't overflow the
// console's thread stacks.
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace oc {

class EcmaRegex {
public:
    enum Flags {
        kIcase = 1,       // ASCII letters match either case
        kMultiline = 2,   // ^ and $ also match at line ends
        kDotAll = 4,      // . also matches a newline
    };
    EcmaRegex() = default;
    ~EcmaRegex();
    EcmaRegex(EcmaRegex&& o) noexcept;
    EcmaRegex& operator=(EcmaRegex&& o) noexcept;
    EcmaRegex(const EcmaRegex&) = delete;
    EcmaRegex& operator=(const EcmaRegex&) = delete;

    // False with libregexp's message in err ("unexpected end", "nothing to
    // repeat"...) when the pattern is not valid.
    bool compile(const std::string& pattern, int flags, std::string& err);
    bool ok() const { return !bc_.empty(); }
    int groups() const;   // capturing ( ) groups
    // The first match that starts at `from` or later in text[0, len); the
    // bytes before `from` are context for lookbehinds and \b. On a match `m`
    // (when given) gets 2 * (groups() + 1) offsets: start and end of the
    // match, then of each group, -1 for a group that took no part.
    bool search(const char* text, size_t len, size_t from, std::vector<long>* m = nullptr) const;
    bool search(const std::string& s, std::vector<long>* m = nullptr) const { return search(s.data(), s.size(), 0, m); }
    // The whole of text[0, len) matches (std::regex_match).
    bool full_match(const char* text, size_t len) const;
    bool full_match(const std::string& s) const { return full_match(s.data(), s.size()); }

private:
    std::vector<uint8_t> bc_;        // the compiled program
    std::vector<uint8_t> full_bc_;   // ^(?:pattern)$, made on first full_match
    std::string pattern_;
    int flags_ = 0;
    void* rt_ = nullptr;             // a bare QuickJS runtime and context: libregexp
    void* ctx_ = nullptr;            // allocates through them
    bool run(const std::vector<uint8_t>& bc, const char* text, size_t len, size_t from, std::vector<long>* m) const;
    bool ensure_runtime();
    void release();
};

// Escapes every character a pattern gives a meaning to.
std::string ecma_quote(const std::string& s);

}  // namespace oc
