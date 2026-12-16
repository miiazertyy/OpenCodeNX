// nxsh_grep.cpp — GNU grep 3.11 for nxsh.
//
// A port by hand of GNU grep's sources (src/grep.c, dfasearch.c,
// searchutils.c, and what they use of gnulib's dfa.c, exclude.c and
// argmatch.c — Copyright (C) 1988-2023 Free Software Foundation, Inc., GPLv3
// or later, as is OpenCodeNX): every option (-E -F -G -P -e -f -i -w -x -z
// -v -c -l -L -o -q -s -m -b -n -H -h -T -Z -A -B -C -NUM -a -I -r -R -d -D
// --include --exclude --exclude-from --exclude-dir --label --color
// --group-separator --binary-files ...), the context and "--" separator
// rules, binary files ("binary file matches"), GREP_COLORS, the warnings
// dfa.c gives ("stray \ before -", "* at start of expression"), and the same
// messages and exit statuses. Patterns are nxsh_regex's, which reads them as
// glibc reads them with grep's syntax and finds the leftmost-longest match.
// -P has no PCRE here: it is read into an ECMAScript regex (\d, lookahead,
// lazy repeats, \K, a leading lookbehind, named groups).
#include <algorithm>
#include <climits>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

#include "ecma_regex.hpp"
#include "nxsh_cmd.hpp"
#include "nxsh_regex.hpp"
#include "util.hpp"
#include "vfs.hpp"

namespace oc::nxsh {

namespace {

struct Quit {
    int code;
};

const char* const kHelp =
    "Usage: grep [OPTION]... PATTERNS [FILE]...\n"
    "Search for PATTERNS in each FILE.\n"
    "Example: grep -i 'hello world' menu.h main.c\n"
    "PATTERNS can contain multiple patterns separated by newlines.\n"
    "\n"
    "Pattern selection and interpretation:\n"
    "  -E, --extended-regexp     PATTERNS are extended regular expressions\n"
    "  -F, --fixed-strings       PATTERNS are strings\n"
    "  -G, --basic-regexp        PATTERNS are basic regular expressions\n"
    "  -P, --perl-regexp         PATTERNS are Perl regular expressions\n"
    "  -e, --regexp=PATTERNS     use PATTERNS for matching\n"
    "  -f, --file=FILE           take PATTERNS from FILE\n"
    "  -i, --ignore-case         ignore case distinctions in patterns and data\n"
    "      --no-ignore-case      do not ignore case distinctions (default)\n"
    "  -w, --word-regexp         match only whole words\n"
    "  -x, --line-regexp         match only whole lines\n"
    "  -z, --null-data           a data line ends in 0 byte, not newline\n"
    "\n"
    "Miscellaneous:\n"
    "  -s, --no-messages         suppress error messages\n"
    "  -v, --invert-match        select non-matching lines\n"
    "  -V, --version             display version information and exit\n"
    "      --help                display this help text and exit\n"
    "\n"
    "Output control:\n"
    "  -m, --max-count=NUM       stop after NUM selected lines\n"
    "  -b, --byte-offset         print the byte offset with output lines\n"
    "  -n, --line-number         print line number with output lines\n"
    "      --line-buffered       flush output on every line\n"
    "  -H, --with-filename       print file name with output lines\n"
    "  -h, --no-filename         suppress the file name prefix on output\n"
    "      --label=LABEL         use LABEL as the standard input file name prefix\n"
    "  -o, --only-matching       show only nonempty parts of lines that match\n"
    "  -q, --quiet, --silent     suppress all normal output\n"
    "      --binary-files=TYPE   assume that binary files are TYPE;\n"
    "                            TYPE is 'binary', 'text', or 'without-match'\n"
    "  -a, --text                equivalent to --binary-files=text\n"
    "  -I                        equivalent to --binary-files=without-match\n"
    "  -d, --directories=ACTION  how to handle directories;\n"
    "                            ACTION is 'read', 'recurse', or 'skip'\n"
    "  -D, --devices=ACTION      how to handle devices, FIFOs and sockets;\n"
    "                            ACTION is 'read' or 'skip'\n"
    "  -r, --recursive           like --directories=recurse\n"
    "  -R, --dereference-recursive  likewise, but follow all symlinks\n"
    "      --include=GLOB        search only files that match GLOB (a file pattern)\n"
    "      --exclude=GLOB        skip files that match GLOB\n"
    "      --exclude-from=FILE   skip files that match any file pattern from FILE\n"
    "      --exclude-dir=GLOB    skip directories that match GLOB\n"
    "  -L, --files-without-match  print only names of FILEs with no selected lines\n"
    "  -l, --files-with-matches  print only names of FILEs with selected lines\n"
    "  -c, --count               print only a count of selected lines per FILE\n"
    "  -T, --initial-tab         make tabs line up (if needed)\n"
    "  -Z, --null                print 0 byte after FILE name\n"
    "\n"
    "Context control:\n"
    "  -B, --before-context=NUM  print NUM lines of leading context\n"
    "  -A, --after-context=NUM   print NUM lines of trailing context\n"
    "  -C, --context=NUM         print NUM lines of output context\n"
    "  -NUM                      same as --context=NUM\n"
    "      --group-separator=SEP  print SEP on line between matches with context\n"
    "      --no-group-separator  do not print separator for matches with context\n"
    "      --color[=WHEN],\n"
    "      --colour[=WHEN]       use markers to highlight the matching strings;\n"
    "                            WHEN is 'always', 'never', or 'auto'\n"
    "  -U, --binary              do not strip CR characters at EOL (MSDOS/Windows)\n"
    "\n"
    "When FILE is '-', read standard input.  With no FILE, read '.' if\n"
    "recursive, '-' otherwise.  With fewer than two FILEs, assume -h.\n"
    "Exit status is 0 if any line is selected, 1 otherwise;\n"
    "if any error occurs and -q is not given, the exit status is 2.\n"
    "\n"
    "Report bugs to: bug-grep@gnu.org\n"
    "GNU grep home page: <https://www.gnu.org/software/grep/>\n"
    "General help using GNU software: <https://www.gnu.org/gethelp/>\n";

const char* const kVersion =
    "grep (GNU grep) 3.11\n"
    "Copyright (C) 2023 Free Software Foundation, Inc.\n"
    "License GPLv3+: GNU GPL version 3 or later <https://gnu.org/licenses/gpl.html>.\n"
    "This is free software: you are free to change and redistribute it.\n"
    "There is NO WARRANTY, to the extent permitted by law.\n"
    "\n"
    "Written by Mike Haertel and others; see\n"
    "<https://git.savannah.gnu.org/cgit/grep.git/tree/AUTHORS>.\n";

const char* const kShortOpts = "0123456789A:B:C:D:EFGHIPTUVX:abcd:e:f:hiLlm:noqRrsuvwxyZz";

enum {
    BINARY_FILES_OPTION = 256,
    COLOR_OPTION,
    EXCLUDE_DIRECTORY_OPTION,
    EXCLUDE_OPTION,
    EXCLUDE_FROM_OPTION,
    GROUP_SEPARATOR_OPTION,
    INCLUDE_OPTION,
    LINE_BUFFERED_OPTION,
    LABEL_OPTION,
    NO_IGNORE_CASE_OPTION,
    NO_GROUP_SEPARATOR_OPTION,
    HELP_OPTION,
};

struct LongOpt {
    const char* name;
    int has_arg;   // 0 none, 1 required, 2 optional
    int val;
};

// grep.c's long_options, in its order (getopt lists ambiguous matches so).
const LongOpt kLongs[] = {
    {"basic-regexp", 0, 'G'},
    {"extended-regexp", 0, 'E'},
    {"fixed-regexp", 0, 'F'},
    {"fixed-strings", 0, 'F'},
    {"perl-regexp", 0, 'P'},
    {"after-context", 1, 'A'},
    {"before-context", 1, 'B'},
    {"binary-files", 1, BINARY_FILES_OPTION},
    {"byte-offset", 0, 'b'},
    {"context", 1, 'C'},
    {"color", 2, COLOR_OPTION},
    {"colour", 2, COLOR_OPTION},
    {"count", 0, 'c'},
    {"devices", 1, 'D'},
    {"directories", 1, 'd'},
    {"exclude", 1, EXCLUDE_OPTION},
    {"exclude-from", 1, EXCLUDE_FROM_OPTION},
    {"exclude-dir", 1, EXCLUDE_DIRECTORY_OPTION},
    {"file", 1, 'f'},
    {"files-with-matches", 0, 'l'},
    {"files-without-match", 0, 'L'},
    {"group-separator", 1, GROUP_SEPARATOR_OPTION},
    {"help", 0, HELP_OPTION},
    {"include", 1, INCLUDE_OPTION},
    {"ignore-case", 0, 'i'},
    {"no-ignore-case", 0, NO_IGNORE_CASE_OPTION},
    {"initial-tab", 0, 'T'},
    {"label", 1, LABEL_OPTION},
    {"line-buffered", 0, LINE_BUFFERED_OPTION},
    {"line-number", 0, 'n'},
    {"line-regexp", 0, 'x'},
    {"max-count", 1, 'm'},
    {"no-filename", 0, 'h'},
    {"no-group-separator", 0, NO_GROUP_SEPARATOR_OPTION},
    {"no-messages", 0, 's'},
    {"null", 0, 'Z'},
    {"null-data", 0, 'z'},
    {"only-matching", 0, 'o'},
    {"quiet", 0, 'q'},
    {"recursive", 0, 'r'},
    {"dereference-recursive", 0, 'R'},
    {"regexp", 1, 'e'},
    {"invert-match", 0, 'v'},
    {"silent", 0, 'q'},
    {"text", 0, 'a'},
    {"binary", 0, 'U'},
    {"unix-byte-offsets", 0, 'u'},
    {"version", 0, 'V'},
    {"with-filename", 0, 'H'},
    {"word-regexp", 0, 'w'},
};

// grep.c's matchers table: the names -X takes.
const char* const kMatchers[] = {"grep", "egrep", "fgrep", "awk", "gawk", "posixawk", "perl"};
enum { G_MATCHER = 0, E_MATCHER = 1, F_MATCHER = 2, AWK_MATCHER = 3, GAWK_MATCHER = 4, POSIXAWK_MATCHER = 5, P_MATCHER = 6 };

enum { BINARY_BINARY_FILES, TEXT_BINARY_FILES, WITHOUT_MATCH_BINARY_FILES };
enum { LISTFILES_NONE, LISTFILES_MATCHING, LISTFILES_NONMATCHING };
enum { READ_DIRECTORIES = 2, RECURSE_DIRECTORIES, SKIP_DIRECTORIES };

const char SEP_CHAR_SELECTED = ':';
const char SEP_CHAR_REJECTED = '-';
const size_t kInitialBufsize = 96 * 1024;   // INITIAL_BUFSIZE: grep reads files in pieces this big
const uint64_t kMaxFile = 256ull << 20;      // what nxsh reads into memory at once
const long RE_DUP_MAX_ = 0x7fff;             // glibc's RE_DUP_MAX

// ─── gnulib's exclude.c, as grep uses it ─────────────────────────────────────

const int EXCLUDE_ANCHORED = 1 << 30;
const int EXCLUDE_INCLUDE = 1 << 29;
const int EXCLUDE_WILDCARDS = 1 << 28;

class Exclude {
public:
    bool empty() const { return segs_.empty(); }

    void add(const std::string& pattern, int options) {
        if ((options & EXCLUDE_WILDCARDS) && has_wildcards(pattern)) {
            if (segs_.empty() || segs_.back().hash ||
                (segs_.back().options & EXCLUDE_INCLUDE) != (options & EXCLUDE_INCLUDE))
                segs_.push_back(Seg{false, options, {}, {}});
            segs_.back().pats.emplace_back(pattern, options);
        } else {
            const int hash_flags = EXCLUDE_INCLUDE | EXCLUDE_ANCHORED;
            if (segs_.empty() || !segs_.back().hash || (segs_.back().options & hash_flags) != (options & hash_flags))
                segs_.push_back(Seg{true, options, {}, {}});
            std::string s;   // unescape_pattern
            for (size_t i = 0; i < pattern.size(); i++) {
                if (pattern[i] == '\\' && i + 1 < pattern.size()) i++;
                s += pattern[i];
            }
            segs_.back().strs.insert(s);
        }
    }

    // excluded_file_name: the last segment that matches decides; when none
    // does, the opposite of the first one.
    bool excluded(const std::string& f) const {
        if (segs_.empty()) return false;
        for (size_t k = segs_.size(); k-- > 0;) {
            const Seg& seg = segs_[k];
            if (seg.hash ? hash_matches(seg, f) : pattern_matches(seg, f)) return !(seg.options & EXCLUDE_INCLUDE);
        }
        return (segs_.front().options & EXCLUDE_INCLUDE) != 0;
    }

private:
    struct Seg {
        bool hash;
        int options;
        std::vector<std::pair<std::string, int>> pats;
        std::unordered_set<std::string> strs;
    };
    std::vector<Seg> segs_;

    static bool has_wildcards(const std::string& s) {
        for (size_t i = 0; i < s.size(); i++) {
            char ch = s[i];
            if (ch == '\\') {
                if (i + 1 < s.size()) i++;
            } else if (ch == '?' || ch == '*' || ch == '[') {
                return true;
            }
        }
        return false;
    }
    static bool fnmatch_one(const std::string& pat, const std::string& f, int options) {
        bool matched = fnmatch_case(pat, f, false, 0);
        if (!(options & EXCLUDE_ANCHORED))
            for (size_t i = 0; i < f.size() && !matched; i++)
                if (f[i] == '/' && (i + 1 >= f.size() || f[i + 1] != '/')) matched = fnmatch_case(pat, f.substr(i + 1), false, 0);
        return matched;
    }
    static bool pattern_matches(const Seg& seg, const std::string& f) {
        for (auto& p : seg.pats)
            if (fnmatch_one(p.first, f, p.second)) return true;
        return false;
    }
    static bool hash_matches(const Seg& seg, const std::string& f) {
        size_t at = 0;
        while (true) {
            if (seg.strs.count(f.substr(at))) return true;
            if (seg.options & EXCLUDE_ANCHORED) return false;
            size_t sl = f.find('/', at);
            if (sl == std::string::npos) return false;
            at = sl + 1;
        }
    }
};

// ─── -P: Perl patterns read into ECMAScript ──────────────────────────────────

struct PerlRe {
    EcmaRegex re;
    int kgroup = 0;                          // \K: the group that starts where the match is said to start
    bool word_before = false;                // -w: (?<!\w) before the match
    std::unique_ptr<EcmaRegex> not_before;   // a leading (?<!X): X must not match the character before
};

// libregexp's message as PCRE2 words it.
static std::string perl_error(const std::string& e, const std::string& pat) {
    if (e == "expecting ')'") return "missing closing parenthesis";
    if (e == "extraneous characters at the end") return "unmatched closing parenthesis";
    if (e == "nothing to repeat") return "quantifier does not follow a repeatable item";
    if (e == "invalid class range") return "range out of order in character class";
    if (starts_with(e, "back reference out of range")) return "reference to non-existent subpattern";
    if (starts_with(e, "invalid escape")) return "unrecognized character follows \\";
    if (e == "unexpected end") {
        size_t bs = 0;
        for (size_t i = pat.size(); i > 0 && pat[i - 1] == '\\'; i--) bs++;
        return bs % 2 ? "\\ at end of pattern" : "missing terminating ] for character class";
    }
    return "invalid regular expression";
}

// The matching ')' of the group that opens at p[at] ('('), or npos.
size_t perl_group_end(const std::string& p, size_t at) {
    int depth = 0;
    bool cls = false;
    for (size_t i = at; i < p.size(); i++) {
        char ch = p[i];
        if (ch == '\\') {
            i++;
            continue;
        }
        if (cls) {
            if (ch == ']') cls = false;
            continue;
        }
        if (ch == '[') {
            cls = true;
            if (i + 1 < p.size() && p[i + 1] == '^') i++;
            if (i + 1 < p.size() && p[i + 1] == ']') i++;
        } else if (ch == '(') {
            depth++;
        } else if (ch == ')') {
            if (--depth == 0) return i;
        }
    }
    return std::string::npos;
}

// What PCRE2 would say, or "" when the translation is fine.
std::string perl_translate(std::string p, bool& icase, std::string& out, int& kgroup, std::string& not_before) {
    // Leading option settings: (?i) (?s) (?m) (?x)...
    while (p.size() >= 4 && p[0] == '(' && p[1] == '?') {
        size_t j = 2;
        bool on = true, ok = true;
        bool ic = icase;
        while (j < p.size() && p[j] != ')') {
            char f = p[j];
            if (f == '-') on = false;
            else if (f == 'i') ic = on;
            else if (f == 's' || f == 'm' || f == 'U' || f == 'J' || f == 'n') {
            } else {
                ok = false;
                break;
            }
            j++;
        }
        if (!ok || j >= p.size() || j == 2) break;
        icase = ic;
        p = p.substr(j + 1);
    }
    // A leading lookbehind: (?<=X)Y is read as X\KY; (?<!X) is tested on the character before.
    if (p.compare(0, 4, "(?<=") == 0 || p.compare(0, 4, "(?<!") == 0) {
        size_t e = perl_group_end(p, 0);
        if (e == std::string::npos) return "missing closing parenthesis";
        std::string x = p.substr(4, e - 4);
        if (p[3] == '=') p = x + "\\K" + p.substr(e + 1);
        else {
            not_before = x;
            p = p.substr(e + 1);
        }
    }
    std::map<std::string, int> names;
    int ngroups = 0, depth = 0, groups_before_k = -1;
    kgroup = 0;
    bool cls = false, cls_first = false;
    // Whether a quantifier here would follow something it can repeat.
    bool can_repeat = false;
    auto backref = [&](int n) {
        if (groups_before_k >= 0 && n > groups_before_k) n++;
        out += "\\" + std::to_string(n);
    };
    for (size_t i = 0; i < p.size(); i++) {
        char ch = p[i];
        if (cls) {
            if (ch == '\\') {
                if (i + 1 >= p.size()) return "\\ at end of pattern";
                char n = p[++i];
                if (n == 'h') out += " \\t";
                else if (n == 'Q' || n == 'E') {
                } else {
                    out += '\\';
                    out += n;
                }
            } else if (ch == ']' && cls_first) {
                out += "\\]";
            } else if (ch == ']') {
                cls = false;
                out += ch;
                can_repeat = true;
            } else if (ch == '[' && i + 1 < p.size() && p[i + 1] == ':') {
                size_t e = p.find(":]", i + 2);
                if (e == std::string::npos) {
                    out += "\\[";
                } else {
                    // A POSIX class, as PCRE reads it without UCP: ASCII only.
                    static const std::map<std::string, const char*> kPosix = {
                        {"alpha", "A-Za-z"}, {"digit", "0-9"}, {"alnum", "A-Za-z0-9"}, {"upper", "A-Z"}, {"lower", "a-z"},
                        {"space", "\\t\\n\\v\\f\\r "}, {"blank", " \\t"}, {"punct", "!-\\/:-@\\[-`{-~"},
                        {"print", " -~"}, {"graph", "!-~"}, {"cntrl", "\\x00-\\x1f\\x7f"}, {"xdigit", "0-9A-Fa-f"},
                        {"word", "\\w"}, {"ascii", "\\x00-\\x7f"}};
                    auto it = kPosix.find(p.substr(i + 2, e - i - 2));
                    if (it == kPosix.end()) return "unknown POSIX class name";
                    out += it->second;
                    i = e + 1;
                }
            } else {
                out += ch;
            }
            cls_first = false;
            continue;
        }
        switch (ch) {
            case '\\': {
                if (i + 1 >= p.size()) return "\\ at end of pattern";
                char n = p[++i];
                can_repeat = true;
                if (n == 'Q') {
                    size_t e = p.find("\\E", i + 1);
                    std::string lit = p.substr(i + 1, e == std::string::npos ? std::string::npos : e - i - 1);
                    for (char l : lit) {
                        if (strchr("\\^$.|?*+()[]{}", l)) out += '\\';
                        out += l;
                    }
                    i = e == std::string::npos ? p.size() : e + 1;
                } else if (n == 'E') {
                } else if (n == 'A') {
                    out += '^';
                    can_repeat = false;
                } else if (n == 'z' || n == 'Z') {
                    out += '$';
                    can_repeat = false;
                } else if (n == 'h') {
                    out += "[ \\t]";
                } else if (n == 'H') {
                    out += "[^ \\t]";
                } else if (n == 'R') {
                    out += "(?:\\r\\n|\\n|\\r)";
                } else if (n == 'N') {
                    out += "[^\\n]";
                } else if (n == 'e') {
                    out += "\\x1b";
                } else if (n == 'a') {
                    out += "\\x07";
                } else if (n == 'K') {
                    if (depth > 0 || groups_before_k >= 0) return "\\K is only supported outside groups, once";
                    groups_before_k = ngroups;
                    kgroup = ngroups + 1;
                    out += '(';
                    can_repeat = false;
                } else if (n == 'x' && i + 1 < p.size() && p[i + 1] == '{') {
                    size_t e = p.find('}', i + 2);
                    if (e == std::string::npos) return "missing terminating } in \\x{}";
                    unsigned long v = strtoul(p.substr(i + 2, e - i - 2).c_str(), nullptr, 16);
                    char buf[16];
                    if (v <= 0xFF) snprintf(buf, sizeof buf, "\\x%02lx", v);
                    else if (v <= 0xFFFF) snprintf(buf, sizeof buf, "\\u%04lx", v);
                    else return "character code point value in \\x{} or \\o{} is too large";
                    out += buf;
                    i = e;
                } else if (n == 'g' || n == 'k') {
                    // \g{N} \gN \g{-N} \k<name> \k{name} \k'name'
                    size_t s = i + 1;
                    char close = 0;
                    if (s < p.size() && (p[s] == '{' || p[s] == '<' || p[s] == '\'')) {
                        close = p[s] == '{' ? '}' : p[s] == '<' ? '>' : '\'';
                        s++;
                    }
                    size_t e = s;
                    while (e < p.size() && (close ? p[e] != close : (isdigit((unsigned char)p[e]) || (e == s && p[e] == '-')))) e++;
                    std::string ref = p.substr(s, e - s);
                    i = close ? e : e - 1;
                    if (!ref.empty() && (isdigit((unsigned char)ref[0]) || ref[0] == '-')) {
                        int v = atoi(ref.c_str());
                        backref(v < 0 ? ngroups + 1 + v : v);
                    } else if (names.count(ref)) {
                        out += "\\" + std::to_string(names[ref]);
                    } else {
                        return "reference to non-existent subpattern";
                    }
                } else if (n == 'p' || n == 'P' || n == 'X' || n == 'C' || n == 'G' || n == 'o') {
                    return std::string("\\") + n + " is not supported by nxsh's -P";
                } else if (n >= '1' && n <= '9') {
                    size_t e = i;
                    while (e + 1 < p.size() && isdigit((unsigned char)p[e + 1])) e++;
                    backref(atoi(p.substr(i, e - i + 1).c_str()));
                    i = e;
                } else {
                    out += '\\';
                    out += n;
                }
                break;
            }
            case '[':
                cls = true;
                out += '[';
                if (i + 1 < p.size() && p[i + 1] == '^') {
                    out += '^';
                    i++;
                }
                cls_first = true;
                break;
            case '(': {
                can_repeat = false;
                if (i + 1 < p.size() && p[i + 1] == '?') {
                    std::string rest = p.substr(i + 2, 3);
                    if (rest.compare(0, 1, ":") == 0 || rest.compare(0, 1, "=") == 0 || rest.compare(0, 1, "!") == 0) {
                        out += "(?";
                        out += rest[0];
                        i += 2;
                        depth++;
                    } else if (rest.compare(0, 1, ">") == 0) {
                        out += "(?:";
                        i += 2;
                        depth++;
                    } else if (rest.compare(0, 1, "#") == 0) {
                        size_t e = p.find(')', i);
                        if (e == std::string::npos) return "missing ) after (?# comment";
                        i = e;
                        can_repeat = false;
                    } else if (rest.compare(0, 2, "<=") == 0 || rest.compare(0, 2, "<!") == 0) {
                        return "lookbehind is only supported at the start of the pattern";
                    } else if (rest.compare(0, 2, "P=") == 0) {
                        size_t e = p.find(')', i);
                        if (e == std::string::npos) return "missing closing parenthesis";
                        std::string nm = p.substr(i + 4, e - i - 4);
                        if (!names.count(nm)) return "reference to non-existent subpattern";
                        out += "\\" + std::to_string(names[nm]);
                        i = e;
                        can_repeat = true;
                    } else if (rest.compare(0, 1, "<") == 0 || rest.compare(0, 2, "P<") == 0 || rest.compare(0, 1, "'") == 0) {
                        size_t s = i + 2 + (rest[0] == 'P' ? 2 : 1);
                        char close = rest[0] == '\'' ? '\'' : '>';
                        size_t e = p.find(close, s);
                        if (e == std::string::npos) return "syntax error in subpattern name (missing terminator?)";
                        names[p.substr(s, e - s)] = ++ngroups + (groups_before_k >= 0 ? 1 : 0);
                        out += '(';
                        i = e;
                        depth++;
                    } else {
                        return "this (? construct is not supported by nxsh's -P";
                    }
                } else {
                    ngroups++;
                    depth++;
                    out += '(';
                }
                break;
            }
            case ')':
                if (--depth < 0) return "unmatched closing parenthesis";
                out += ')';
                can_repeat = true;
                break;
            case '|':
                out += '|';
                can_repeat = false;
                break;
            case '^':
            case '$':
                out += ch;
                can_repeat = false;
                break;
            case '*':
            case '+':
            case '?':
                if (!can_repeat) return "quantifier does not follow a repeatable item";
                out += ch;
                if (i + 1 < p.size() && p[i + 1] == '+') i++;   // possessive: read as greedy
                else if (i + 1 < p.size() && p[i + 1] == '?') out += p[++i];
                can_repeat = false;
                break;
            case '{': {
                // {n} {n,} {n,m}; anything else is a plain {
                size_t e = i + 1;
                while (e < p.size() && isdigit((unsigned char)p[e])) e++;
                bool ok = e > i + 1;
                if (ok && e < p.size() && p[e] == ',') {
                    e++;
                    while (e < p.size() && isdigit((unsigned char)p[e])) e++;
                }
                ok = ok && e < p.size() && p[e] == '}';
                if (!ok) {
                    out += "\\{";
                    can_repeat = true;
                    break;
                }
                if (!can_repeat) return "quantifier does not follow a repeatable item";
                out += p.substr(i, e - i + 1);
                i = e;
                if (i + 1 < p.size() && p[i + 1] == '+') i++;
                else if (i + 1 < p.size() && p[i + 1] == '?') out += p[++i];
                can_repeat = false;
                break;
            }
            case '}':
                out += "\\}";
                can_repeat = true;
                break;
            default:
                out += ch;
                can_repeat = true;
                break;
        }
    }
    if (cls) return "missing terminating ] for character class";
    if (depth > 0) return "missing closing parenthesis";
    if (groups_before_k >= 0) out += ')';
    return "";
}

// ─── grep ────────────────────────────────────────────────────────────────────

class Grep {
public:
    explicit Grep(Cmd& c) : c_(c) {}
    int main();

private:
    Cmd& c_;

    // ── Options ──
    int matcher = -1;
    bool match_icase = false, match_words = false, match_lines = false;
    char eolbyte = '\n';
    bool suppress_errors = false;
    int color_option = 0;
    bool only_matching = false, align_tabs = false;
    int offset_width = 0;
    int binary_files = BINARY_BINARY_FILES;
    int list_files = LISTFILES_NONE;
    int out_file = 0;
    bool filename_mask = true;   // false: a NUL after file names (-Z)
    bool out_quiet = false, out_invert = false, out_line = false, out_byte = false;
    long long out_before = -1, out_after = -1;
    bool count_matches = false;
    long long max_count = LLONG_MAX;
    bool label_set = false;
    std::string label;
    bool done_on_match = false, exit_on_match = false;
    int directories = READ_DIRECTORIES;
    bool omit_dot_slash = false;
    bool errseen = false;
    bool utf8 = false;
    bool group_separator_set = true;
    std::string group_separator = "--";
    Exclude excluded_patterns[2], excluded_directory_patterns[2];
    bool stdin_used = false;

    // Colors.
    std::string selected_match_color = "01;31", context_match_color = "01;31", filename_color = "35",
                line_num_color = "32", byte_num_color = "32", sep_color = "36", selected_line_color,
                context_line_color;
    std::string sgr_start_fmt = "\33[%sm\33[K", sgr_end_seq = "\33[m\33[K";

    // ── Patterns ──
    struct PatLoc {
        size_t lineno;
        std::string filename;   // "" for the command line, "-" for stdin
        size_t fileline;
    };
    std::vector<std::string> patterns;   // without duplicates, in order
    std::unordered_set<std::string> pattern_set;
    std::vector<PatLoc> patloc;
    bool keys_given = false;
    struct Compiled {
        Regex re;
        Regex dfa;   // for choosing lines, when the DFA reads the pattern otherwise (a leading {…} in -E)
        bool dfa_differs = false;
    };
    std::vector<Compiled> comp;
    std::unique_ptr<PerlRe> perl;
    bool perl_long_warned = false;
    std::string literal;   // when the one pattern is a plain string: lines without it cannot match
    bool literal_exact = false;   // ... and lines with it do

    // ── The file being read ──
    std::string filename;
    std::string* B = nullptr;
    size_t bufbeg = 0;
    long long totalcc = 0, totalnl = 0;
    size_t lastnl = 0;
    long long lastout = -1;   // -1: nothing output yet in this file (GNU's NULL)
    long long outleft = 0, pending = 0;
    bool used = false;   // something was output (for the group separator), across files
    bool encoding_error_output = false;

    // ── Helpers ──
    std::string env(const char* name) const { return c_.sh->get(name); }
    void err(const std::string& s) { live_err(c_, s); }
    [[noreturn]] void die(const std::string& msg) {
        err("grep: " + msg + "\n");
        throw Quit{2};
    }
    [[noreturn]] void usage(int status) {
        if (status != 0) err("Usage: grep [OPTION]... PATTERNS [FILE]...\nTry 'grep --help' for more information.\n");
        else c_.out += kHelp;
        throw Quit{status};
    }
    const std::string& input_filename() {
        if (filename.empty()) filename = "(standard input)";
        return filename;
    }
    void suppressible_error(const std::string& why) {
        if (!suppress_errors) err("grep: " + input_filename() + ": " + why + "\n");
        errseen = true;
    }
    bool parse_imax(const std::string& s, long long& out, bool& overflow);
    void context_length_arg(const std::string& s, long long& out);
    int setmatcher(const std::string& m, int cur);
    void add_patterns(const std::string& text, const std::string& file);
    std::string pattern_file_name(size_t lineno, size_t& fileline) const;
    std::string read_whole(const std::string& name, bool& ok, std::string& why);
    void parse_grep_colors(bool& sel_user, bool& ctx_user);

    // Compiling.
    void compile();
    std::string lint(const std::string& pat, bool ere, bool no_gnu, bool& differs);
    void compile_perl(const std::string& pat);
    bool try_fgrep_ok() const;

    // Matching (dfasearch.c's EGexecute, pcresearch.c's Pexecute).
    bool wordchar_at(const char* s, size_t n, size_t pos) const;
    bool wordchar_before(const char* s, size_t n, size_t pos) const;
    bool words_search(const Regex& re, const char* beg, size_t n, size_t ptr, size_t best, size_t& mstart, size_t& mlen) const;
    bool line_selected(const char* b, size_t n);
    long long exact_match(const char* b, size_t n, size_t ptr, size_t& mlen);
    bool perl_search(const char* b, size_t n, size_t from, size_t& ms, size_t& ml);
    bool next_match(size_t p, size_t lim, size_t& b, size_t& sz);

    // Output (grep.c).
    void pr_sgr_start(const std::string& s) {
        if (s.empty()) return;
        size_t at = sgr_start_fmt.find("%s");
        c_.out += sgr_start_fmt.substr(0, at) + s + sgr_start_fmt.substr(at + 2);
    }
    void pr_sgr_end(const std::string& s) {
        if (!s.empty()) c_.out += sgr_end_seq;
    }
    void pr_sgr_start_if(const std::string& s) {
        if (color_option) pr_sgr_start(s);
    }
    void pr_sgr_end_if(const std::string& s) {
        if (color_option) pr_sgr_end(s);
    }
    bool has_encoding_errors(const char* s, size_t n) const;
    void nlscan(size_t lim);
    void print_filename();
    void print_sep(char sep);
    void print_offset(long long pos, const std::string& color);
    bool print_line_head(size_t beg, size_t len, size_t lim, char sep);
    size_t print_line_middle(size_t beg, size_t lim, const std::string& line_color, const std::string& match_color);
    size_t print_line_tail(size_t beg, size_t lim, const std::string& line_color);
    void prline(size_t beg, size_t lim, char sep);
    void prpending(size_t lim);
    void prtext(size_t beg, size_t lim);
    long long grepbuf(size_t beg, size_t lim);
    long long grep(std::string& data, bool size_usable);

    // Files.
    bool skipped_file(const std::string& name, bool command_line, bool is_dir);
    bool grep_command_line_arg(const std::string& arg);
    bool grepdesc(const std::string& vpath, const vfs::Stat& st, bool command_line);
    bool grep_contents(const std::string& vpath, const vfs::Stat* st);
    bool walk(const std::string& path, const std::string& vpath);
};

// xstrtoimax with no suffixes: leading blanks and a sign, then digits only.
bool Grep::parse_imax(const std::string& s, long long& out, bool& overflow) {
    size_t i = 0;
    overflow = false;
    while (i < s.size() && isspace((unsigned char)s[i])) i++;
    bool neg = false;
    if (i < s.size() && (s[i] == '+' || s[i] == '-')) neg = s[i++] == '-';
    size_t d = i;
    long long v = 0;
    for (; i < s.size() && isdigit((unsigned char)s[i]); i++) {
        int dig = s[i] - '0';
        if (!overflow) {
            if (v > (LLONG_MAX - dig) / 10) overflow = true;
            else v = v * 10 + dig;
        }
    }
    if (i == d || i != s.size()) return false;
    out = overflow ? (neg ? LLONG_MIN : LLONG_MAX) : (neg ? -v : v);
    return true;
}

void Grep::context_length_arg(const std::string& s, long long& out) {
    bool overflow;
    long long v;
    if (!parse_imax(s, v, overflow) || v < 0) die(s + ": invalid context length argument");
    out = v;
}

int Grep::setmatcher(const std::string& m, int cur) {
    for (int i = 0; i < (int)(sizeof kMatchers / sizeof kMatchers[0]); i++)
        if (m == kMatchers[i]) {
            if (cur >= 0 && cur != i) die("conflicting matchers specified");
            return i;
        }
    die("invalid matcher " + m);
}

// update_patterns: TEXT holds patterns each ending in a newline; keep the new
// ones, and where each came from.
void Grep::add_patterns(const std::string& text, const std::string& file) {
    keys_given = true;
    size_t fileline = 1;
    bool prev_inserted = false;
    size_t at = 0;
    while (at < text.size()) {
        size_t nl = text.find('\n', at);
        if (nl == std::string::npos) nl = text.size();
        std::string pat = text.substr(at, nl - at);
        bool inserted = pattern_set.insert(pat).second;
        if (inserted) {
            if (!prev_inserted) patloc.push_back(PatLoc{patterns.size(), file, fileline});
            patterns.push_back(pat);
        }
        prev_inserted = inserted;
        fileline++;
        at = nl + 1;
    }
}

std::string Grep::pattern_file_name(size_t lineno, size_t& fileline) const {
    size_t i = 1;
    for (; i < patloc.size(); i++)
        if (lineno < patloc[i].lineno) break;
    fileline = lineno - patloc[i - 1].lineno + patloc[i - 1].fileline;
    return patloc[i - 1].filename;
}

std::string Grep::read_whole(const std::string& name, bool& ok, std::string& why) {
    ok = true;
    if (name == "-") {
        std::string d = stdin_used ? std::string() : *c_.in;
        stdin_used = true;
        return d;
    }
    std::string p = c_.path(name);
    vfs::Stat st = vfs::stat(p);
    if (!st.exists) {
        ok = false;
        why = "No such file or directory";
        return "";
    }
    if (st.is_dir) {
        ok = false;
        why = "Is a directory";
        return "";
    }
    std::string d;
    if (!vfs::read_file(p, d, (size_t)-1, &why)) {
        ok = false;
        if (why.empty()) why = "Input/output error";
    }
    return d;
}

// GREP_COLORS. SEL_USER and CTX_USER say whether the match colors still
// hold GREP_COLOR's value (GNU compares the pointers).
void Grep::parse_grep_colors(bool& sel_user, bool& ctx_user) {
    std::string p = env("GREP_COLORS");
    if (p.empty()) return;
    struct Cap {
        const char* name;
        std::string* var;
        int fct;   // 1 mt, 2 rv, 3 ne
    };
    const Cap dict[] = {
        {"mt", &selected_match_color, 1}, {"ms", &selected_match_color, 0}, {"mc", &context_match_color, 0},
        {"fn", &filename_color, 0},       {"ln", &line_num_color, 0},       {"bn", &byte_num_color, 0},
        {"se", &sep_color, 0},            {"sl", &selected_line_color, 0}, {"cx", &context_line_color, 0},
        {"rv", nullptr, 2},               {"ne", nullptr, 3},
    };
    std::string name, val;
    bool has_val = false;
    for (size_t q = 0;; q++) {
        char ch = q < p.size() ? p[q] : '\0';
        if (ch == ':' || ch == '\0') {
            for (const Cap& cap : dict)
                if (name == cap.name) {
                    if (cap.var && has_val) {
                        *cap.var = val;
                        if (cap.var == &selected_match_color) sel_user = false;
                        if (cap.var == &context_match_color) ctx_user = false;
                    }
                    if (cap.fct == 1) {
                        context_match_color = selected_match_color;
                        ctx_user = sel_user;
                    }
                    else if (cap.fct == 2) color_option = -1;
                    else if (cap.fct == 3) {
                        sgr_start_fmt = "\33[%sm";
                        sgr_end_seq = "\33[m";
                    }
                    break;
                }
            if (ch == '\0') return;
            name.clear();
            val.clear();
            has_val = false;
        } else if (ch == '=') {
            if (name.empty() || has_val) return;
            has_val = true;
        } else if (!has_val) {
            name += ch;
        } else if (ch == ';' || isdigit((unsigned char)ch)) {
            val += ch;
        } else {
            return;
        }
    }
}

// ─── Compiling (dfasearch.c's GEAcompile, dfa.c's lexer) ─────────────────────

// try_fgrep_pattern: whether -E or -G patterns are plain strings that -F
// could take (grep then switches to -F, and dfa.c never sees them).
bool Grep::try_fgrep_ok() const {
    for (const std::string& k : patterns) {
        for (size_t i = 0; i < k.size(); i++) {
            unsigned char ch = k[i];
            switch (ch) {
                case '$': case '*': case '.': case '[': case '^':
                    return false;
                case '(': case '+': case '?': case '{': case '|':
                    if (matcher != G_MATCHER) return false;
                    break;
                case '\\':
                    if (i + 1 < k.size()) {
                        char n = k[i + 1];
                        if (n && strchr("BSW'<bsw`>123456789", n)) return false;
                        if (n && strchr("(+?{|)", n) && matcher == G_MATCHER) return false;
                        i++;
                        ch = (unsigned char)k[i];
                    }
                    break;
            }
            if (ch >= 0x80) {
                if (!utf8 || match_icase) return false;
                uint32_t cp;
                int l = utf8_decode((const unsigned char*)k.data() + i, k.size() - i, cp);
                if (!l) return false;
                i += l - 1;
            }
        }
    }
    return true;
}

// The warnings (and the one error) dfa.c's lexer gives for a pattern that
// glibc has already accepted, with the options grep's dfasearch.c sets:
// DFA_STRAY_BACKSLASH_WARN, DFA_PLUS_WARN, DFA_STAR_WARN for -E, and
// DFA_CONFUSING_BRACKETS_ERROR. It also gives back the pattern as the DFA
// reads it, when that differs from glibc (the DFA is what chooses the lines):
// the DFA applies a {…} at the start of an -E expression to nothing, where
// glibc skips only the {; and a repetition right after an anchor (^* \<*)
// repeats the anchor, where glibc skips it (-E) or reads it as a character.
std::string Grep::lint(const std::string& pat, bool ere, bool no_gnu, bool& differs) {
    differs = false;
    std::vector<std::pair<size_t, size_t>> dels;   // what the DFA's reading leaves out
    size_t prev_anchor = std::string::npos;        // where the previous token began, if an anchor
    const size_t n = pat.size();
    size_t i = 0;
    bool laststart = true;
    int parens = 0;
    enum { L_END, L_LPAREN, L_OR, L_OTHER } lasttok = L_END;
    uint32_t wctok = 0;
    bool wc_valid = true;
    // fetch_wc: the next byte, or -1 for a multibyte character (wctok holds it).
    auto fetch = [&]() -> int {
        unsigned char b = pat[i];
        if (b >= 0x80) {
            uint32_t cp;
            int l = utf8 ? utf8_decode((const unsigned char*)pat.data() + i, n - i, cp) : 0;
            if (l > 1) {
                i += l;
                wctok = cp;
                wc_valid = true;
                return -1;
            }
            i++;
            wc_valid = false;
            return b;
        }
        i++;
        wctok = b;
        wc_valid = true;
        return b;
    };
    auto bfetch = [&]() -> int {
        if (i >= n) die("unbalanced [");
        return fetch();
    };
    auto warn = [&](const std::string& m) { err("grep: warning: " + m + "\n"); };
    auto stray = [&]() {
        bool print, space;
        if (!wc_valid) print = space = false;
        else if (wctok < 0x80) {
            print = isprint((int)wctok);
            space = isspace((int)wctok);
        } else {
            unsigned m = uni_class_bits(wctok);
            print = m & 16;
            space = m & 8;
        }
        if (!print) warn("stray \\ before unprintable character");
        else if (space) warn("stray \\ before white space");
        else {
            std::string ch;
            utf8_append(ch, wctok);
            if (wctok < 0x80) ch = std::string(1, (char)wctok);
            warn("stray \\ before " + ch);
        }
    };
    while (i < n) {
        bool backslash = false;
        const size_t tok_start = i;
        const size_t anchor_before = prev_anchor;
        prev_anchor = std::string::npos;
        // A repetition token [tok_start, end): after an anchor, the DFA repeats the anchor.
        auto repeat_of_anchor = [&](size_t end, bool zero_ok) {
            if (anchor_before == std::string::npos) return false;
            dels.emplace_back(zero_ok ? anchor_before : tok_start, end);
            return true;
        };
        int c = fetch();
        if (c == '\\') {
            if (i >= n) die("unfinished \\ escape");
            backslash = true;
            c = fetch();
        }
        enum { NORMAL, STRAY, DEFAULT, DONE } act = DONE;
        switch (c) {
            case '^':
                if (backslash) act = NORMAL;
                else if (ere || lasttok == L_END || lasttok == L_LPAREN || lasttok == L_OR) {
                    lasttok = L_OTHER;
                    prev_anchor = tok_start;
                } else {
                    act = NORMAL;
                }
                break;
            case '$': {
                if (backslash) {
                    act = NORMAL;
                    break;
                }
                bool anchor = ere || i >= n;
                if (!anchor && n - i > 1) {
                    size_t k = i + (pat[i] == '\\' ? 1 : 0);
                    anchor = pat[k] == ')' || pat[k] == '|';
                }
                if (anchor) {
                    lasttok = L_OTHER;
                    prev_anchor = tok_start;
                } else {
                    act = NORMAL;
                }
                break;
            }
            case '1': case '2': case '3': case '4': case '5': case '6': case '7': case '8': case '9':
                if (!backslash) act = NORMAL;
                else {
                    laststart = false;
                    lasttok = L_OTHER;
                }
                break;
            case '`': case '\'': case '<': case '>': case 'b': case 'B':
                if (!backslash) act = NORMAL;
                else if (no_gnu) act = STRAY;
                else {
                    lasttok = L_OTHER;
                    prev_anchor = tok_start;
                }
                break;
            case '?':
            case '+':
                if (backslash != !ere) act = NORMAL;
                else if (laststart) {
                    if (!ere) act = DEFAULT;
                    else {
                        warn(std::string(1, (char)c) + " at start of expression");
                        repeat_of_anchor(i, c == '?');
                        lasttok = L_OTHER;
                    }
                } else {
                    repeat_of_anchor(i, c == '?');
                    lasttok = L_OTHER;
                }
                break;
            case '*':
                if (backslash) act = NORMAL;
                else if (laststart) {
                    if (!ere) act = DEFAULT;
                    else {
                        warn("* at start of expression");
                        repeat_of_anchor(i, true);
                        lasttok = L_OTHER;
                    }
                } else {
                    repeat_of_anchor(i, true);
                    lasttok = L_OTHER;
                }
                break;
            case '{': {
                if (backslash != !ere) {
                    act = NORMAL;
                    break;
                }
                size_t p = i;
                long minrep = -1, maxrep = -1;
                for (; p < n && isdigit((unsigned char)pat[p]); p++)
                    minrep = minrep < 0 ? pat[p] - '0' : std::min<long>(RE_DUP_MAX_ + 1, minrep * 10 + pat[p] - '0');
                if (p < n) {
                    if (pat[p] != ',') maxrep = minrep;
                    else {
                        if (minrep < 0) minrep = 0;
                        while (++p < n && isdigit((unsigned char)pat[p]))
                            maxrep = maxrep < 0 ? pat[p] - '0' : std::min<long>(RE_DUP_MAX_ + 1, maxrep * 10 + pat[p] - '0');
                    }
                }
                bool valid = (!backslash || (p < n && pat[p++] == '\\')) && p < n && pat[p++] == '}' && minrep >= 0 &&
                             (maxrep < 0 || minrep <= maxrep);
                if (!valid && ere) {
                    act = NORMAL;
                    break;
                }
                if (laststart) {
                    if (!ere) {
                        act = DEFAULT;
                        break;
                    }
                    warn("{...} at start of expression");
                    // At the very start it repeats nothing: the DFA drops it.
                    if (valid && !repeat_of_anchor(p, minrep == 0)) dels.emplace_back(tok_start, p);
                } else if (valid) {
                    repeat_of_anchor(p, minrep == 0);
                }
                if (!valid) die("invalid content of \\{\\}");
                if (maxrep > RE_DUP_MAX_) die("regular expression too big");
                i = p;
                laststart = false;
                lasttok = L_OTHER;
                break;
            }
            case '|':
                if (backslash != !ere) act = NORMAL;
                else {
                    laststart = true;
                    lasttok = L_OR;
                }
                break;
            case '(':
                if (backslash != !ere) act = NORMAL;
                else {
                    parens++;
                    laststart = true;
                    lasttok = L_LPAREN;
                }
                break;
            case ')':
                if (backslash != !ere) act = NORMAL;
                else if (parens == 0 && ere) act = NORMAL;
                else {
                    parens--;
                    laststart = false;
                    lasttok = L_OTHER;
                }
                break;
            case '.':
                if (backslash) act = NORMAL;
                else {
                    laststart = false;
                    lasttok = L_OTHER;
                }
                break;
            case 's': case 'S': case 'w': case 'W':
                if (!backslash) act = NORMAL;
                else if (no_gnu) act = STRAY;
                else {
                    laststart = false;
                    lasttok = L_OTHER;
                }
                break;
            case '[': {
                if (backslash) {
                    act = NORMAL;
                    break;
                }
                laststart = false;
                lasttok = L_OTHER;
                // parse_bracket_exp, for its extent and the [:space:] check.
                int colon_warning_state;
                int b = bfetch();
                uint32_t wb = wctok;
                if (b == '^') {
                    b = bfetch();
                    wb = wctok;
                }
                colon_warning_state = b == ':';
                int b1;
                uint32_t wb1 = 0;
                const int NOTCHAR = 256;
                do {
                    b1 = NOTCHAR;
                    colon_warning_state &= ~2;
                    if (b == '[') {
                        b1 = bfetch();
                        wb1 = wctok;
                        if (b1 == ':' || b1 == '.' || b1 == '=') {
                            for (;;) {
                                b = bfetch();
                                if (i >= n || (b == b1 && pat[i] == ']')) break;
                            }
                            b = bfetch();
                            colon_warning_state |= 8;
                            b1 = bfetch();
                            wb1 = wctok;
                            continue;
                        }
                    }
                    if (b1 == NOTCHAR) {
                        b1 = bfetch();
                        wb1 = wctok;
                    }
                    if (b1 == '-') {
                        int b2 = bfetch();
                        uint32_t wb2 = wctok;
                        if (b2 == '[' && i < n && pat[i] == '.') b2 = ']';
                        if (b2 == ']') {
                            i--;
                        } else {
                            colon_warning_state |= 8;
                            b1 = bfetch();
                            wb1 = wctok;
                            uint32_t x = b == -1 ? wb : (uint32_t)b, y = b2 == -1 ? wb2 : (uint32_t)b2;
                            if (x != y) continue;
                        }
                    }
                    colon_warning_state |= b == ':' ? 2 : 4;
                } while ((wb = wb1, (b = b1) != ']'));
                if (colon_warning_state == 7) die("character class syntax is [[:space:]], not [:space:]");
                break;
            }
            case ']':
            case '}':
                act = NORMAL;
                break;
            default:
                act = backslash ? STRAY : NORMAL;
                break;
        }
        if (act == DEFAULT) act = backslash ? STRAY : NORMAL;
        if (act == STRAY) {
            stray();
            act = NORMAL;
        }
        if (act == NORMAL) {
            laststart = false;
            lasttok = L_OTHER;
        }
    }
    if (dels.empty()) return std::string();
    std::sort(dels.begin(), dels.end());
    std::string dfa_pat;
    size_t at = 0;
    for (auto& d : dels) {
        if (d.first > at) dfa_pat += pat.substr(at, d.first - at);
        at = std::max(at, d.second);
    }
    dfa_pat += pat.substr(std::min(at, n));
    differs = true;
    return dfa_pat;
}

void Grep::compile_perl(const std::string& pat) {
    bool icase = match_icase;
    std::string t, nb;
    int kgroup = 0;
    std::string e = perl_translate(pat, icase, t, kgroup, nb);
    if (!e.empty()) die(e);
    perl = std::make_unique<PerlRe>();
    perl->kgroup = kgroup;
    if (match_lines) {
        t = "^(?:" + t + ")$";
    } else if (match_words) {
        t = "(?:" + t + ")(?!\\w)";
        perl->word_before = true;
    }
    int flags = icase ? EcmaRegex::kIcase : 0;
    std::string rerr;
    if (!perl->re.compile(t, flags, rerr)) die(perl_error(rerr, t));
    if (!nb.empty()) {
        std::string nbt, nbn;
        int k2 = 0;
        bool ic2 = icase;
        std::string e2 = perl_translate(nb, ic2, nbt, k2, nbn);
        if (!e2.empty()) die(e2);
        perl->not_before = std::make_unique<EcmaRegex>();
        if (!perl->not_before->compile(nbt, flags, rerr)) die(perl_error(rerr, nbt));
    }
}

void Grep::compile() {
    if (matcher == P_MATCHER) {
        if (patterns.size() > 1) die("the -P option only supports a single pattern");
        compile_perl(patterns.empty() ? std::string() : patterns[0]);
        return;
    }
    const bool fixed = matcher == F_MATCHER;
    const bool ere = matcher == E_MATCHER || matcher == AWK_MATCHER || matcher == GAWK_MATCHER || matcher == POSIXAWK_MATCHER;
    const bool no_gnu = matcher == AWK_MATCHER || matcher == POSIXAWK_MATCHER;
    int flags = Regex::kGrep | (ere ? Regex::kExtended | Regex::kParenOrd : 0) | (match_icase ? Regex::kIcase : 0) |
                (utf8 ? Regex::kUtf8 : 0) | (no_gnu ? Regex::kNoGnuOps : 0);
    // -F: fgrep_to_grep_pattern, as basic regular expressions.
    std::vector<std::string> pats = patterns;
    if (fixed)
        for (std::string& p : pats) {
            std::string q;
            for (char ch : p) {
                if (ch && strchr("$*.[\\^", ch)) q += '\\';
                q += ch;
            }
            p = q;
        }
    // Each pattern alone first, for glibc's messages; those that may hold a
    // back reference stay apart (it names a group of its own pattern).
    bool failed = false;
    std::vector<std::string> plain;
    std::vector<std::string> plain_dfa;
    bool any_dfa_differs = false;
    for (size_t k = 0; k < pats.size(); k++) {
        const std::string& p = pats[k];
        bool backref = false;
        for (size_t j = 0; j + 1 < p.size(); j++)
            if (p[j] == '\\') {
                if (p[j + 1] >= '1' && p[j + 1] <= '9') {
                    backref = true;
                    break;
                }
                if (p[j + 1] == '\\') j++;
            }
        Compiled cp;
        std::string e;
        if (!cp.re.compile(p, flags, e)) {
            size_t line;
            std::string file = pattern_file_name(k, line);
            if (file.empty()) err("grep: " + e + "\n");
            else err("grep: " + file + ":" + std::to_string(line) + ": " + e + "\n");
            failed = true;
            continue;
        }
        if (backref) comp.push_back(std::move(cp));
        else plain.push_back(p);
    }
    if (failed) throw Quit{2};
    // dfa.c reads them all (unless -F, or -F would do).
    if (!fixed && !(pats.size() > 1 && try_fgrep_ok())) {
        std::vector<std::string> dfa_of_plain;
        size_t pi = 0;
        for (size_t k = 0; k < pats.size(); k++) {
            bool differs;
            std::string d = lint(pats[k], ere, no_gnu, differs);
            if (pi < plain.size() && plain[pi] == pats[k]) {
                plain_dfa.push_back(differs ? d : pats[k]);
                if (differs) any_dfa_differs = true;
                pi++;
            }
        }
    }
    if (!plain.empty()) {
        const std::string sep = ere ? "|" : "\\|";
        std::string all, all_dfa;
        for (size_t k = 0; k < plain.size(); k++) {
            if (k) all += sep;
            all += plain[k];
            if (any_dfa_differs) {
                if (k) all_dfa += sep;
                all_dfa += plain_dfa[k];
            }
        }
        Compiled cp;
        std::string e;
        if (cp.re.compile(all, flags, e)) {
            if (any_dfa_differs && cp.dfa.compile(all_dfa, flags, e)) cp.dfa_differs = true;
            comp.insert(comp.begin(), std::move(cp));
        } else {
            // Joined, they read otherwise: keep them apart.
            std::vector<Compiled> sep_comp;
            for (const std::string& p : plain) {
                Compiled one;
                one.re.compile(p, flags, e);
                sep_comp.push_back(std::move(one));
            }
            for (auto& one : comp) sep_comp.push_back(std::move(one));
            comp = std::move(sep_comp);
        }
    }
    // One plain string: lines without it cannot match (memmem finds them fast).
    if (patterns.size() == 1 && !match_icase && !patterns[0].empty()) {
        const std::string& p = patterns[0];
        bool plain_str = true;
        const char* special = fixed ? "" : ere ? "\\.[*^$+?{}()|" : "\\.[*^$";
        for (unsigned char ch : p)
            if ((ch && strchr(special, ch)) || (ch >= 0x80 && utf8)) plain_str = false;
        if (plain_str && p.find(eolbyte) == std::string::npos) {
            literal = p;
            literal_exact = !match_words && !match_lines;
        }
    }
}

// ─── Matching ────────────────────────────────────────────────────────────────

bool Grep::wordchar_at(const char* s, size_t n, size_t pos) const {
    if (pos >= n) return false;
    unsigned char b = s[pos];
    if (b < 0x80) return isalnum(b) || b == '_';
    if (!utf8) return false;
    uint32_t cp;
    if (!utf8_decode((const unsigned char*)s + pos, n - pos, cp)) return false;
    return uni_class_bits(cp) & 1;
}

bool Grep::wordchar_before(const char* s, size_t n, size_t pos) const {
    if (pos == 0) return false;
    unsigned char b = s[pos - 1];
    if (!utf8 || b < 0x80) return b < 0x80 && (isalnum(b) || b == '_');
    size_t st = pos - 1;
    while (st > 0 && pos - st < 4 && ((unsigned char)s[st] & 0xC0) == 0x80) st--;
    uint32_t cp;
    int l = utf8_decode((const unsigned char*)s + st, n - st, cp);
    if (!l || st + l != pos) return false;
    return uni_class_bits(cp) & 1;
}

// EGexecute's -w loop for one pattern: from PTR, the first match that starts
// and ends at word boundaries, trying shorter matches at the same place.
// BEG[0, N) is the line; the bound BEST is GNU's best_match.
bool Grep::words_search(const Regex& re, const char* beg, size_t n, size_t ptr, size_t best, size_t& mstart, size_t& mlen) const {
    std::vector<long> m;
    if (!re.search(beg, n, ptr, &m)) return false;
    size_t match = (size_t)m[0], len = (size_t)(m[1] - m[0]);
    if (match > best) return false;
    while (match <= best) {
        long shorter = 0;
        if (!wordchar_at(beg, n, match + len) && !wordchar_before(beg, n, match)) {
            mstart = match;
            mlen = len;
            return true;
        }
        if (len > 0) {
            --len;
            // GNU's length for re_match: match + len - ptr, counted from the line start.
            long long trunc = (long long)(match + len) - (long long)ptr;
            shorter = trunc >= (long long)match ? re.match_at(beg, (size_t)trunc, match, true) : -1;
        }
        if (shorter > 0) {
            len = (size_t)shorter;
        } else {
            if (match == n) break;
            match++;
            if (!re.search(beg, n, match, &m)) break;
            len = (size_t)(m[1] - m[0]);
            match = (size_t)m[0];
        }
    }
    return false;
}

bool Grep::perl_search(const char* b, size_t n, size_t from, size_t& ms, size_t& ml) {
    if (n > 65536) {
        if (!perl_long_warned) err("grep: warning: -P skips lines longer than 65536 bytes\n");
        perl_long_warned = true;
        return false;
    }
    std::vector<long> m;
    size_t pos = from;
    while (pos <= n) {
        if (!perl->re.search(b, n, pos, &m)) return false;
        size_t s = (size_t)m[0];
        bool ok = true;
        if (perl->word_before && wordchar_before(b, n, s)) ok = false;
        if (ok && perl->not_before && s > 0) {
            size_t st = s - 1;
            if (utf8)
                while (st > 0 && s - st < 4 && ((unsigned char)b[st] & 0xC0) == 0x80) st--;
            if (perl->not_before->full_match(b + st, s - st)) ok = false;
        }
        if (!ok) {
            pos = s + 1;
            continue;
        }
        size_t e = (size_t)m[1];
        if (perl->kgroup && m[2 * perl->kgroup] >= 0) s = (size_t)m[2 * perl->kgroup];
        ms = s;
        ml = e - s;
        return true;
    }
    return false;
}

// Without a start pointer: does the line BEG[0, N) match?
bool Grep::line_selected(const char* b, size_t n) {
    if (perl) {
        size_t ms, ml;
        return perl_search(b, n, 0, ms, ml);
    }
    for (const Compiled& cp : comp) {
        const Regex& re = cp.dfa_differs ? cp.dfa : cp.re;
        if (match_lines) {
            if (re.match_at(b, n, 0) == (long)n) return true;
        } else if (!match_words) {
            if (re.search(b, n, 0)) return true;
        } else {
            size_t ms, ml;
            if (words_search(re, b, n, 0, n + 1, ms, ml)) return true;
        }
    }
    return false;
}

// With a start pointer (-o, --color): the leftmost, then longest, match at
// or after PTR in the line B[0, N); its offset, or -1.
long long Grep::exact_match(const char* b, size_t n, size_t ptr, size_t& mlen) {
    if (perl) {
        size_t ms, ml;
        if (!perl_search(b, n, ptr, ms, ml)) return -1;
        mlen = ml;
        return (long long)ms;
    }
    size_t best = n + 1, best_len = 0;
    std::vector<long> m;
    for (const Compiled& cp : comp) {
        if (!cp.re.search(b, n, ptr, &m)) continue;
        size_t match = (size_t)m[0], len = (size_t)(m[1] - m[0]);
        if (match > best) continue;
        if (!match_words) {
        } else if (match_lines) {
            if (len != n - ptr) continue;
            match = ptr;
            len = n + 1 - ptr;
        } else if (!words_search(cp.re, b, n, ptr, best, match, len)) {
            continue;
        }
        if (match < best || (match == best && len > best_len)) {
            best = match;
            best_len = len;
        }
    }
    if (best < n + 1) {
        mlen = best_len;
        return (long long)best;
    }
    return -1;
}

// EGexecute over [p, lim): the first line that matches, as [b, b + sz).
bool Grep::next_match(size_t p, size_t lim, size_t& b, size_t& sz) {
    const std::string& d = *B;
    const char eol = eolbyte;
    unsigned tick = 0;
    while (p < lim) {
        size_t ls = p;
        if (!literal.empty()) {
            size_t at = std::string_view(d.data() + p, lim - p).find(literal);
            if (at == std::string_view::npos) return false;
            at += p;
            ls = at;
            while (ls > p && d[ls - 1] != eol) ls--;
        }
        const char* nl = (const char*)memchr(d.data() + ls, eol, lim - ls);
        size_t le = nl ? (size_t)(nl - d.data()) : lim - 1;
        if ((!literal.empty() && literal_exact) || line_selected(d.data() + ls, le - ls)) {
            b = ls;
            sz = le + 1 - ls;
            return true;
        }
        p = le + 1;
        if (++tick % 4096 == 0 && !c_.alive()) throw Quit{130};
    }
    return false;
}

// ─── Output (grep.c) ─────────────────────────────────────────────────────────

bool Grep::has_encoding_errors(const char* s, size_t n) const {
    if (!utf8) return false;
    for (size_t i = 0; i < n;) {
        if ((unsigned char)s[i] < 0x80) {
            i++;
            continue;
        }
        uint32_t cp;
        int l = utf8_decode((const unsigned char*)s + i, n - i, cp);
        if (!l) return true;
        i += (size_t)l;
    }
    return false;
}

void Grep::nlscan(size_t lim) {
    const std::string& d = *B;
    long long newlines = 0;
    for (size_t beg = lastnl; beg < lim; beg++) {
        const void* p = memchr(d.data() + beg, eolbyte, lim - beg);
        if (!p) break;
        beg = (size_t)((const char*)p - d.data());
        newlines++;
    }
    totalnl += newlines;
    lastnl = lim;
}

void Grep::print_filename() {
    pr_sgr_start_if(filename_color);
    c_.out += input_filename();
    pr_sgr_end_if(filename_color);
}

void Grep::print_sep(char sep) {
    pr_sgr_start_if(sep_color);
    c_.out += sep;
    pr_sgr_end_if(sep_color);
}

void Grep::print_offset(long long pos, const std::string& color) {
    pr_sgr_start_if(color);
    std::string s = std::to_string(pos);
    if ((int)s.size() < offset_width) c_.out.append((size_t)offset_width - s.size(), ' ');
    c_.out += s;
    pr_sgr_end_if(color);
}

bool Grep::print_line_head(size_t beg, size_t len, size_t lim, char sep) {
    if (binary_files != TEXT_BINARY_FILES && has_encoding_errors(B->data() + beg, len)) {
        encoding_error_output = true;
        return false;
    }
    if (out_file) {
        print_filename();
        if (filename_mask) print_sep(sep);
        else c_.out += '\0';
    }
    if (out_line) {
        if (lastnl < lim) {
            nlscan(beg);
            totalnl++;
            lastnl = lim;
        }
        print_offset(totalnl, line_num_color);
        print_sep(sep);
    }
    if (out_byte) {
        print_offset(totalcc + (long long)(beg - bufbeg), byte_num_color);
        print_sep(sep);
    }
    if (align_tabs && (out_file || out_line || out_byte) && len != 0) c_.out += '\t';
    return true;
}

// Returns where the rest of the line starts, or npos when the line was suppressed.
size_t Grep::print_line_middle(size_t beg, size_t lim, const std::string& line_color, const std::string& match_color) {
    const std::string& d = *B;
    size_t cur, mid = std::string::npos, b = 0, match_size = 0;
    const size_t n = lim - beg - 1;   // the line, without its end
    for (cur = beg; cur < lim; cur = b + match_size) {
        long long off = exact_match(d.data() + beg, n, cur - beg, match_size);
        if (off < 0) break;
        b = beg + (size_t)off;
        if (b == lim) break;
        if (match_size == 0) {
            match_size = 1;
            if (mid == std::string::npos) mid = cur;
        } else {
            if (only_matching) {
                char sep = out_invert ? SEP_CHAR_REJECTED : SEP_CHAR_SELECTED;
                if (!print_line_head(b, match_size, lim, sep)) return std::string::npos;
            } else {
                pr_sgr_start(line_color);
                if (mid != std::string::npos) {
                    cur = mid;
                    mid = std::string::npos;
                }
                c_.out.append(d, cur, b - cur);
            }
            pr_sgr_start_if(match_color);
            c_.out.append(d, b, match_size);
            pr_sgr_end_if(match_color);
            if (only_matching) c_.out += eolbyte;
        }
    }
    if (only_matching) cur = lim;
    else if (mid != std::string::npos) cur = mid;
    return cur;
}

size_t Grep::print_line_tail(size_t beg, size_t lim, const std::string& line_color) {
    const std::string& d = *B;
    size_t eol_size = (lim > beg && d[lim - 1] == eolbyte);
    eol_size += (lim - eol_size > beg && d[lim - 1 - eol_size] == '\r');
    size_t tail_size = lim - eol_size - beg;
    if (tail_size > 0) {
        pr_sgr_start(line_color);
        c_.out.append(d, beg, tail_size);
        beg += tail_size;
        pr_sgr_end(line_color);
    }
    return beg;
}

void Grep::prline(size_t beg, size_t lim, char sep) {
    if (!only_matching)
        if (!print_line_head(beg, lim - beg - 1, lim, sep)) return;
    bool matching = (sep == SEP_CHAR_SELECTED) ^ out_invert;
    std::string line_color, match_color;
    if (color_option) {
        line_color = ((sep == SEP_CHAR_SELECTED) ^ (out_invert && color_option < 0)) ? selected_line_color : context_line_color;
        match_color = sep == SEP_CHAR_SELECTED ? selected_match_color : context_match_color;
    }
    if ((only_matching && matching) || (color_option && (!line_color.empty() || !match_color.empty()))) {
        if (matching && (only_matching || !match_color.empty())) {
            beg = print_line_middle(beg, lim, line_color, match_color);
            if (beg == std::string::npos) return;
        }
        if (!only_matching && !line_color.empty()) beg = print_line_tail(beg, lim, line_color);
    }
    if (!only_matching && lim > beg) c_.out.append(*B, beg, lim - beg);
    lastout = (long long)lim;
}

void Grep::prpending(size_t lim) {
    if (lastout < 0) lastout = (long long)bufbeg;
    for (; pending > 0 && (size_t)lastout < lim; pending--) {
        size_t nl = B->find(eolbyte, (size_t)lastout);
        prline((size_t)lastout, nl + 1, SEP_CHAR_REJECTED);
    }
}

void Grep::prtext(size_t beg, size_t lim) {
    const std::string& d = *B;
    const char eol = eolbyte;
    if (!out_quiet && pending > 0) prpending(beg);
    size_t p = beg;
    if (!out_quiet) {
        size_t bp = lastout >= 0 ? (size_t)lastout : bufbeg;
        // Back out_before lines, but no further than what was printed.
        for (long long i = 0; i < out_before && p > bp; ++i) {
            do --p;
            while (p > 0 && d[p - 1] != eol);
        }
        if ((0 <= out_before || 0 <= out_after) && used && (long long)p != lastout && group_separator_set) {
            pr_sgr_start_if(sep_color);
            c_.out += group_separator;
            pr_sgr_end_if(sep_color);
            c_.out += '\n';
        }
        while (p < beg) {
            size_t nl = d.find(eol, p) + 1;
            prline(p, nl, SEP_CHAR_REJECTED);
            p = nl;
        }
    }
    long long n;
    if (out_invert) {
        for (n = 0; p < lim && n < outleft; n++) {
            size_t nl = d.find(eol, p) + 1;
            if (!out_quiet) prline(p, nl, SEP_CHAR_SELECTED);
            p = nl;
        }
    } else {
        if (!out_quiet) prline(beg, lim, SEP_CHAR_SELECTED);
        n = 1;
        p = lim;
    }
    pending = out_quiet ? 0 : std::max(0LL, out_after);
    used = true;
    outleft -= n;
}

long long Grep::grepbuf(size_t beg, size_t lim) {
    long long outleft0 = outleft;
    size_t endp;
    for (size_t p = beg; p < lim; p = endp) {
        size_t b, match_size;
        if (!next_match(p, lim, b, match_size)) {
            if (!out_invert) break;
            b = lim;
            match_size = 0;
        }
        endp = b + match_size;
        if (!out_invert && b == lim) break;
        if (!out_invert || p < b) {
            size_t prbeg = out_invert ? p : b;
            size_t prend = out_invert ? b : endp;
            prtext(prbeg, prend);
            if (!outleft || done_on_match) {
                if (exit_on_match) throw Quit{0};
                break;
            }
        }
    }
    return outleft0 - outleft;
}

// grep(): one file's contents. GNU reads a file in pieces of 96 KiB and
// treats the rest of it as binary from the piece where it first sees a NUL;
// the lines before that piece are output as text.
long long Grep::grep(std::string& data, bool size_usable) {
    B = &data;
    bufbeg = 0;
    totalcc = 0;
    lastout = -1;
    totalnl = 0;
    lastnl = 0;
    outleft = max_count;
    pending = 0;
    encoding_error_output = false;
    long long nlines = 0;
    const bool done_on_match_0 = done_on_match, out_quiet_0 = out_quiet;
    long long nlines_first_null = -1;
    const char eol = eolbyte;
    offset_width = 0;
    if (align_tabs) {
        long long num = size_usable ? (long long)data.size() : LLONG_MAX;
        num += out_line && num < LLONG_MAX;
        do offset_width++;
        while ((num /= 10) != 0);
    }
    size_t binary_from = std::string::npos;
    if (eol && binary_files != TEXT_BINARY_FILES) {
        size_t z = data.find('\0');
        if (z != std::string::npos) {
            size_t piece = z / kInitialBufsize * kInitialBufsize;
            size_t e = piece ? data.rfind(eol, piece - 1) : std::string::npos;
            binary_from = e == std::string::npos ? 0 : e + 1;
        }
    }
    if (!data.empty() && data.back() != eol) data += eol;
    const size_t end = data.size();
    auto scan = [&](size_t a, size_t b) -> bool {   // true: stop here
        if (a < b) {
            if (outleft) nlines += grepbuf(a, b);
            if (pending) prpending(b);
            if ((!outleft && !pending) || (done_on_match && std::max(0LL, nlines_first_null) < nlines)) return true;
        }
        return false;
    };
    bool stop = scan(0, binary_from == std::string::npos ? end : binary_from);
    if (!stop && binary_from != std::string::npos) {
        if (binary_files == WITHOUT_MATCH_BINARY_FILES) return 0;
        if (!count_matches) done_on_match = out_quiet = true;
        nlines_first_null = nlines;
        for (size_t k = binary_from; k < end; k++)
            if (!data[k]) data[k] = eol;
        scan(binary_from, end);
    }
    done_on_match = done_on_match_0;
    out_quiet = out_quiet_0;
    if (binary_files == BINARY_BINARY_FILES && !out_quiet &&
        (encoding_error_output || (0 <= nlines_first_null && nlines_first_null < nlines)))
        err("grep: " + input_filename() + ": binary file matches\n");
    return nlines;
}

// ─── Files ───────────────────────────────────────────────────────────────────

bool Grep::skipped_file(const std::string& name, bool command_line, bool is_dir) {
    Exclude* pats;
    if (!is_dir) pats = excluded_patterns;
    else if (directories == SKIP_DIRECTORIES) return true;
    else if (command_line && omit_dot_slash) return false;
    else pats = excluded_directory_patterns;
    return !pats[command_line].empty() && pats[command_line].excluded(name);
}

// The part of grepdesc after the checks: read, search, and print the count
// or the file name.
bool Grep::grep_contents(const std::string& vpath, const vfs::Stat* st) {
    long long count = 0;
    if (vpath.empty()) {
        std::string data = stdin_used ? std::string() : *c_.in;
        stdin_used = true;
        count = grep(data, false);
    } else if (st->is_dir) {
        suppressible_error("Is a directory");
    } else if (st->size > kMaxFile) {
        suppressible_error("File too large");
    } else {
        std::string data, why;
        if (!vfs::read_file(vpath, data, (size_t)-1, &why)) suppressible_error(why.empty() ? "Input/output error" : why);
        else count = grep(data, true);
    }
    if (count_matches) {
        if (out_file) {
            print_filename();
            if (filename_mask) print_sep(SEP_CHAR_SELECTED);
            else c_.out += '\0';
        }
        c_.out += std::to_string(count) + "\n";
    }
    bool status = !count;
    if (list_files != LISTFILES_NONE && list_files == (status ? LISTFILES_NONMATCHING : LISTFILES_MATCHING)) {
        print_filename();
        c_.out += filename_mask ? '\n' : '\0';
    }
    c_.flush();
    return status;
}

bool Grep::grepdesc(const std::string& vpath, const vfs::Stat& st, bool command_line) {
    if (command_line && skipped_file(filename, true, st.is_dir)) return true;
    if (out_file < 0) out_file = st.is_dir;
    if (directories == RECURSE_DIRECTORIES && st.is_dir) {
        // fts_open keeps one of several trailing slashes.
        std::string root = filename;
        if (root.size() > 2 && root.back() == '/')
            while (root.size() > 1 && root[root.size() - 2] == '/') root.pop_back();
        return walk(root, vpath);
    }
    if (directories == SKIP_DIRECTORIES && st.is_dir) return true;
    return grep_contents(vpath, &st);
}

// fts over a directory: each entry in turn, directories as they come.
bool Grep::walk(const std::string& path, const std::string& vpath) {
    std::vector<vfs::Entry> ents;
    std::string why;
    if (!vfs::list_dir(vpath, ents, &why)) {
        filename = path;
        if (omit_dot_slash && filename.size() > 1) filename = filename.substr(2);
        suppressible_error(why.empty() ? "Permission denied" : why);
        return true;
    }
    std::sort(ents.begin(), ents.end(), [](const vfs::Entry& a, const vfs::Entry& b) { return a.name < b.name; });
    const std::string base = path.back() == '/' ? path.substr(0, path.size() - 1) : path;
    bool status = true;
    for (const vfs::Entry& e : ents) {
        if (!c_.alive()) throw Quit{130};
        if (skipped_file(e.name, false, e.is_dir)) continue;
        std::string cpath = base + "/" + e.name;
        std::string cv = vfs::join(vpath, e.name);
        filename = cpath;
        if (omit_dot_slash && filename.size() > 1) filename = filename.substr(2);
        if (e.is_dir) {
            if (cv == "/Nintendo") continue;   // the console's own folder: large and encrypted
            status &= walk(cpath, cv);
        } else {
            vfs::Stat st;
            st.exists = true;
            st.size = e.size;
            status &= grep_contents(cv, &st);
        }
    }
    return status;
}

bool Grep::grep_command_line_arg(const std::string& arg) {
    if (arg == "-") {
        filename = label_set ? label : std::string();
        if (out_file < 0) out_file = 0;
        return grep_contents(std::string(), nullptr);
    }
    filename = arg;
    std::string vp = c_.path(arg);
    vfs::Stat st = vfs::stat(vp);
    if (!st.exists) {
        suppressible_error("No such file or directory");
        return true;
    }
    return grepdesc(vp, st, true);
}

// ─── main ────────────────────────────────────────────────────────────────────

int Grep::main() {
    const auto& args = c_.args;
    utf8 = locale_is_utf8(env("LC_ALL"), env("LC_CTYPE"), env("LANG"));
    std::string prog = args.empty() ? "grep" : args[0];
    size_t sl = prog.rfind('/');
    if (sl != std::string::npos) prog = prog.substr(sl + 1);
    if (prog == "egrep") matcher = E_MATCHER;   // egrep and fgrep are `exec grep -E "$@"` and -F
    else if (prog == "fgrep") matcher = F_MATCHER;

    int filename_option = 0;   // -1 for -h, 1 for -H
    long long default_context = -1;
    bool show_help = false, show_version = false;
    bool recursive_seen = false;
    std::vector<std::string> operands;
    const bool posixly = !env("POSIXLY_CORRECT").empty() || c_.sh->vars.count("POSIXLY_CORRECT");

    // Digit options (-NUM): a run of digits in one argument is one number;
    // it counts once a non-digit option follows (or the options end).
    std::string digits;
    bool digits_pending = false;
    auto commit_digits = [&]() {
        if (digits_pending) context_length_arg(digits, default_context);
        digits_pending = false;
    };

    auto handle = [&](int opt, const std::string& optarg, bool has_optarg) {
        switch (opt) {
            case 'A': context_length_arg(optarg, out_after); break;
            case 'B': context_length_arg(optarg, out_before); break;
            case 'C': context_length_arg(optarg, default_context); break;
            case 'D':
                if (optarg != "read" && optarg != "skip") die("unknown devices method");
                break;
            case 'E': matcher = setmatcher("egrep", matcher); break;
            case 'F': matcher = setmatcher("fgrep", matcher); break;
            case 'P': matcher = setmatcher("perl", matcher); break;
            case 'G': matcher = setmatcher("grep", matcher); break;
            case 'X': matcher = setmatcher(optarg, matcher); break;
            case 'H': filename_option = 1; break;
            case 'I': binary_files = WITHOUT_MATCH_BINARY_FILES; break;
            case 'T': align_tabs = true; break;
            case 'U': break;
            case 'u': err("grep: warning: --unix-byte-offsets (-u) is obsolete\n"); break;
            case 'V': show_version = true; break;
            case 'a': binary_files = TEXT_BINARY_FILES; break;
            case 'b': out_byte = true; break;
            case 'c': count_matches = true; break;
            case 'd': {
                // XARGMATCH: an exact name, or an unambiguous abbreviation.
                static const char* const names[] = {"read", "recurse", "skip"};
                int found = -1;
                bool ambiguous = false;
                for (int k = 0; k < 3; k++) {
                    if (optarg == names[k]) {
                        found = k;
                        ambiguous = false;
                        break;
                    }
                    if (!optarg.empty() && strncmp(names[k], optarg.c_str(), optarg.size()) == 0) {
                        if (found >= 0) ambiguous = true;
                        else found = k;
                    }
                }
                if (found < 0 || ambiguous) {
                    err(std::string("grep: ") + (ambiguous ? "ambiguous" : "invalid") + " argument '" + optarg +
                        "' for '--directories'\nValid arguments are:\n  - 'read'\n  - 'recurse'\n  - 'skip'\n"
                        "Usage: grep [OPTION]... PATTERNS [FILE]...\nTry 'grep --help' for more information.\n");
                    throw Quit{1};
                }
                directories = READ_DIRECTORIES + found;
                if (directories == RECURSE_DIRECTORIES) recursive_seen = true;
                break;
            }
            case 'e': add_patterns(optarg + "\n", ""); break;
            case 'f': {
                bool ok;
                std::string why;
                std::string d = read_whole(optarg, ok, why);
                if (!ok) die(optarg + ": " + why);
                if (!d.empty() && d.back() != '\n') d += '\n';
                keys_given = true;
                add_patterns(d, optarg);
                break;
            }
            case 'h': filename_option = -1; break;
            case 'i':
            case 'y': match_icase = true; break;
            case NO_IGNORE_CASE_OPTION: match_icase = false; break;
            case 'L': list_files = LISTFILES_NONMATCHING; break;
            case 'l': list_files = LISTFILES_MATCHING; break;
            case 'm': {
                bool overflow;
                if (!parse_imax(optarg, max_count, overflow)) die("invalid max count");
                break;
            }
            case 'n': out_line = true; break;
            case 'o': only_matching = true; break;
            case 'q': exit_on_match = true; break;
            case 'R':
            case 'r':
                directories = RECURSE_DIRECTORIES;
                recursive_seen = true;
                break;
            case 's': suppress_errors = true; break;
            case 'v': out_invert = true; break;
            case 'w': match_words = true; break;
            case 'x': match_lines = true; break;
            case 'Z': filename_mask = false; break;
            case 'z': eolbyte = '\0'; break;
            case BINARY_FILES_OPTION:
                if (optarg == "binary") binary_files = BINARY_BINARY_FILES;
                else if (optarg == "text") binary_files = TEXT_BINARY_FILES;
                else if (optarg == "without-match") binary_files = WITHOUT_MATCH_BINARY_FILES;
                else die("unknown binary-files type");
                break;
            case COLOR_OPTION:
                if (has_optarg) {
                    std::string a = to_lower(optarg);
                    if (a == "always" || a == "yes" || a == "force") color_option = 1;
                    else if (a == "never" || a == "no" || a == "none") color_option = 0;
                    else if (a == "auto" || a == "tty" || a == "if-tty") color_option = 2;
                    else show_help = true;
                } else {
                    color_option = 2;
                }
                break;
            case EXCLUDE_OPTION:
            case INCLUDE_OPTION:
                for (int cmd = 0; cmd < 2; cmd++)
                    excluded_patterns[cmd].add(optarg, (opt == INCLUDE_OPTION ? EXCLUDE_INCLUDE : 0) | EXCLUDE_WILDCARDS |
                                                           (cmd ? 0 : EXCLUDE_ANCHORED));
                break;
            case EXCLUDE_FROM_OPTION: {
                bool ok;
                std::string why;
                std::string d = read_whole(optarg, ok, why);
                if (!ok) die(optarg + ": " + why);
                // add_exclude_fp with '\n': trailing white space goes, empty lines too.
                size_t at = 0;
                while (at < d.size()) {
                    size_t nl = d.find('\n', at);
                    if (nl == std::string::npos) nl = d.size();
                    size_t e = nl;
                    while (e > at && isspace((unsigned char)d[e - 1])) e--;
                    if (e > at)
                        for (int cmd = 0; cmd < 2; cmd++)
                            excluded_patterns[cmd].add(d.substr(at, e - at), EXCLUDE_WILDCARDS | (cmd ? 0 : EXCLUDE_ANCHORED));
                    at = nl + 1;
                }
                break;
            }
            case EXCLUDE_DIRECTORY_OPTION: {
                std::string a = optarg;
                while (a.size() > 1 && a.back() == '/') a.pop_back();
                for (int cmd = 0; cmd < 2; cmd++)
                    excluded_directory_patterns[cmd].add(a, EXCLUDE_WILDCARDS | (cmd ? 0 : EXCLUDE_ANCHORED));
                break;
            }
            case GROUP_SEPARATOR_OPTION:
                group_separator = optarg;
                group_separator_set = true;
                break;
            case NO_GROUP_SEPARATOR_OPTION: group_separator_set = false; break;
            case LINE_BUFFERED_OPTION: break;
            case LABEL_OPTION:
                label = optarg;
                label_set = true;
                break;
            case HELP_OPTION: show_help = true; break;
            default: usage(2);
        }
    };

    // getopt_long, permuting operands to the end (unless POSIXLY_CORRECT).
    size_t i = 1;
    for (; i < args.size(); i++) {
        const std::string& a = args[i];
        if (a == "--") {
            for (i++; i < args.size(); i++) operands.push_back(args[i]);
            break;
        }
        if (a.size() < 2 || a[0] != '-') {
            if (posixly) {
                for (; i < args.size(); i++) operands.push_back(args[i]);
                break;
            }
            operands.push_back(a);
            continue;
        }
        if (a[1] == '-') {
            std::string name = a.substr(2), val;
            bool has_val = false;
            size_t eq = name.find('=');
            if (eq != std::string::npos) {
                val = name.substr(eq + 1);
                name = name.substr(0, eq);
                has_val = true;
            }
            const LongOpt* hit = nullptr;
            std::vector<const LongOpt*> cands;
            for (const auto& l : kLongs) {
                if (name == l.name) {
                    hit = &l;
                    cands.clear();
                    break;
                }
                if (std::string(l.name).compare(0, name.size(), name) == 0) cands.push_back(&l);
            }
            if (!hit && !cands.empty()) {
                bool same = true;
                for (auto* l : cands)
                    if (l->has_arg != cands[0]->has_arg || l->val != cands[0]->val) same = false;
                if (same) {
                    hit = cands[0];
                } else {
                    std::string m = "grep: option '" + a + "' is ambiguous; possibilities:";
                    for (auto* l : cands) m += std::string(" '--") + l->name + "'";
                    err(m + "\n");
                    commit_digits();
                    usage(2);
                }
            }
            if (!hit) {
                err("grep: unrecognized option '" + a + "'\n");
                commit_digits();
                usage(2);
            }
            if (hit->has_arg == 0 && has_val) {
                err(std::string("grep: option '--") + hit->name + "' doesn't allow an argument\n");
                commit_digits();
                usage(2);
            }
            if (hit->has_arg == 1 && !has_val) {
                if (i + 1 >= args.size()) {
                    err(std::string("grep: option '--") + hit->name + "' requires an argument\n");
                    commit_digits();
                    usage(2);
                }
                val = args[++i];
                has_val = true;
            }
            commit_digits();
            handle(hit->val, val, has_val);
            continue;
        }
        bool in_run = false;   // the previous character of this argument was a digit
        for (size_t pos = 1; pos < a.size(); pos++) {
            char ch = a[pos];
            if (ch >= '0' && ch <= '9') {
                if (!in_run) digits.clear();
                else if (digits == "0") digits.clear();   // no leading zeros
                if (digits.size() == 21) {
                    digits += "...";
                    digits_pending = true;
                    commit_digits();
                }
                digits += ch;
                digits_pending = true;
                in_run = true;
                continue;
            }
            in_run = false;
            const char* at = strchr(kShortOpts, ch);
            if (ch == ':' || !at) {
                err(std::string("grep: invalid option -- '") + ch + "'\n");
                commit_digits();
                usage(2);
            }
            commit_digits();
            if (at[1] == ':') {
                std::string optarg;
                if (pos + 1 < a.size()) {
                    optarg = a.substr(pos + 1);
                } else {
                    if (i + 1 >= args.size()) {
                        err(std::string("grep: option requires an argument -- '") + ch + "'\n");
                        commit_digits();
                        usage(2);
                    }
                    optarg = args[++i];
                }
                handle(ch, optarg, true);
                break;
            }
            handle(ch, std::string(), false);
        }
    }
    commit_digits();
    (void)recursive_seen;

    if (show_version) {
        c_.out += kVersion;
        return 0;
    }
    if (show_help) usage(0);

    size_t op = 0;
    if (keys_given) {
        if (patterns.empty()) {
            // No patterns at all (-f /dev/null): nothing matches.
            out_invert = !out_invert;
            match_lines = match_words = false;
            patterns.push_back("");
            patloc.push_back(PatLoc{0, "", 1});
        }
    } else if (op < operands.size()) {
        // A leading \- in the pattern operand loses its \ (grep '\-x').
        std::string pat = operands[op++];
        if (matcher != F_MATCHER && pat.size() >= 2 && pat[0] == '\\' && pat[1] == '-') pat = pat.substr(1);
        add_patterns(pat + "\n", "");
    } else {
        usage(2);
    }
    const bool empty_keys = patterns.size() == 1 && patterns[0].empty();

    // -q overrides -l and -L, which override -c.
    if (exit_on_match) list_files = LISTFILES_NONE;
    if (exit_on_match || list_files != LISTFILES_NONE) {
        count_matches = false;
        done_on_match = true;
    }
    out_quiet = count_matches || done_on_match;
    if (out_after < 0) out_after = default_context;
    if (out_before < 0) out_before = default_context;

    if ((max_count == 0 || (empty_keys && out_invert && !match_lines && !match_words)) &&
        list_files != LISTFILES_NONMATCHING)
        return 1;

    if (color_option == 2) {
        std::string term = env("TERM");
        color_option = c_.tty && !term.empty() && term != "dumb";
    }
    if (color_option) {
        // GREP_COLOR, the old way to set the match color.
        std::string userval = env("GREP_COLOR");
        bool sel_user = false, ctx_user = false;
        if (!userval.empty()) {
            bool ok = true;
            for (char ch : userval)
                if (ch != ';' && !isdigit((unsigned char)ch)) ok = false;
            if (ok) {
                selected_match_color = context_match_color = userval;
                sel_user = ctx_user = true;
            }
        }
        parse_grep_colors(sel_user, ctx_user);
        if (sel_user || ctx_user)
            err("grep: warning: GREP_COLOR='" + userval + "' is deprecated; use GREP_COLORS='mt=" + userval + "'\n");
    }

    if (matcher < 0) matcher = G_MATCHER;
    compile();

    const size_t num_operands = operands.size() - op;
    out_file = (filename_option == 0 && num_operands <= 1) ? -(directories == RECURSE_DIRECTORIES) : (0 <= filename_option);

    std::vector<std::string> files(operands.begin() + (long)op, operands.end());
    if (files.empty()) {
        if (directories == RECURSE_DIRECTORIES) {
            files.push_back(".");
            omit_dot_slash = true;
        } else {
            files.push_back("-");
        }
    }
    bool status = true;
    for (const std::string& f : files) {
        if (!c_.alive()) break;
        status &= grep_command_line_arg(f);
    }
    return errseen ? 2 : status ? 1 : 0;
}

}  // namespace

int c_grep(Cmd& c) {
    Grep g(c);
    try {
        return g.main();
    } catch (const Quit& q) {
        return q.code;
    }
}

}  // namespace oc::nxsh
