// nxsh_regex.cpp — POSIX regular expressions with the GNU extensions, read the
// way glibc's regcomp reads them (posix/regcomp.c: peek_token, parse_reg_exp,
// parse_branch, parse_expression, parse_sub_exp, parse_dup_op,
// parse_bracket_exp), so that the same patterns are accepted, the same ones
// refused with the same message, and the same text matched. Written by hand
// for nxsh from glibc's behaviour; the matcher is our own: a backtracking
// search with an explicit stack (no recursion), which remembers the states it
// has been in so that it stays linear for patterns without back references,
// and keeps the longest match from the leftmost place one starts.
// glibc's regex is Copyright (C) 2002-2024 Free Software Foundation, Inc.,
// GNU LGPL 2.1 or later; nxsh_unidata.inc holds its C.UTF-8 classes and cases.
#include "nxsh_regex.hpp"

#include <algorithm>
#include <cstring>

namespace oc::nxsh {

// ─── Characters ──────────────────────────────────────────────────────────────

int utf8_decode(const unsigned char* s, size_t n, uint32_t& cp) {
    if (n == 0) return 0;
    unsigned char c = s[0];
    if (c < 0x80) {
        cp = c;
        return 1;
    }
    int len;
    uint32_t min;
    if (c >= 0xC2 && c <= 0xDF) len = 2, cp = c & 0x1F, min = 0x80;
    else if (c >= 0xE0 && c <= 0xEF) len = 3, cp = c & 0x0F, min = 0x800;
    else if (c >= 0xF0 && c <= 0xF4) len = 4, cp = c & 0x07, min = 0x10000;
    else return 0;
    if (n < (size_t)len) return 0;
    for (int i = 1; i < len; i++) {
        if ((s[i] & 0xC0) != 0x80) return 0;
        cp = (cp << 6) | (s[i] & 0x3F);
    }
    if (cp < min || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) return 0;
    return len;
}

void utf8_append(std::string& out, uint32_t cp) {
    if (cp < 0x80) {
        out += (char)cp;
    } else if (cp < 0x800) {
        out += (char)(0xC0 | (cp >> 6));
        out += (char)(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        out += (char)(0xE0 | (cp >> 12));
        out += (char)(0x80 | ((cp >> 6) & 0x3F));
        out += (char)(0x80 | (cp & 0x3F));
    } else {
        out += (char)(0xF0 | (cp >> 18));
        out += (char)(0x80 | ((cp >> 12) & 0x3F));
        out += (char)(0x80 | ((cp >> 6) & 0x3F));
        out += (char)(0x80 | (cp & 0x3F));
    }
}

namespace {
struct UniCaseRun {
    uint32_t lo, len, stride;
    int32_t delta;
};
#include "nxsh_unidata.inc"

template <size_t N>
uint32_t case_map(const UniCaseRun (&t)[N], uint32_t c) {
    size_t lo = 0, hi = N;   // the last run that starts at or before c
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (t[mid].lo <= c) lo = mid + 1;
        else hi = mid;
    }
    if (!lo) return c;
    const UniCaseRun& r = t[lo - 1];
    uint32_t off = c - r.lo;
    if (off % r.stride || off / r.stride >= r.len) return c;
    return (uint32_t)((int32_t)c + r.delta);
}

// The classes of a code point from 0x80 up (kUniClass's bits).
unsigned uni_classes(uint32_t c) {
    const size_t n = sizeof kUniClass / sizeof kUniClass[0];
    size_t lo = 0, hi = n;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if ((kUniClass[mid] >> 8) <= c) lo = mid + 1;
        else hi = mid;
    }
    return lo ? (kUniClass[lo - 1] & 0xFF) : 0;
}
}  // namespace

unsigned uni_class_bits(uint32_t c) { return c < 0x80 ? 0 : uni_classes(c); }

uint32_t uni_lower(uint32_t c) {
    if (c < 0x80) return (c >= 'A' && c <= 'Z') ? c + 32 : c;
    return case_map(kUniLower, c);
}

uint32_t uni_upper(uint32_t c) {
    if (c < 0x80) return (c >= 'a' && c <= 'z') ? c - 32 : c;
    return case_map(kUniUpper, c);
}

bool locale_is_utf8(const std::string& lc_all, const std::string& lc_ctype, const std::string& lang) {
    const std::string& v = !lc_all.empty() ? lc_all : !lc_ctype.empty() ? lc_ctype : lang;
    std::string l;
    for (char c : v) l += (char)tolower((unsigned char)c);
    return l.find("utf-8") != std::string::npos || l.find("utf8") != std::string::npos;
}

namespace {

enum Cls : unsigned {
    C_ALPHA = 1, C_UPPER = 2, C_LOWER = 4, C_DIGIT = 8, C_XDIGIT = 16, C_SPACE = 32,
    C_PRINT = 64, C_PUNCT = 128, C_GRAPH = 256, C_CNTRL = 512, C_BLANK = 1024, C_ALNUM = 2048,
};

// Is c in the class? Bytes 0x80–0xFF are in none in the C locale.
bool in_class(uint32_t c, unsigned cls, bool utf8) {
    if (c < 0x80) {
        int b = (int)c;
        if ((cls & C_ALPHA) && isalpha(b)) return true;
        if ((cls & C_UPPER) && isupper(b)) return true;
        if ((cls & C_LOWER) && islower(b)) return true;
        if ((cls & C_DIGIT) && isdigit(b)) return true;
        if ((cls & C_XDIGIT) && isxdigit(b)) return true;
        if ((cls & C_SPACE) && isspace(b)) return true;
        if ((cls & C_PRINT) && isprint(b)) return true;
        if ((cls & C_PUNCT) && ispunct(b)) return true;
        if ((cls & C_GRAPH) && isgraph(b)) return true;
        if ((cls & C_CNTRL) && iscntrl(b)) return true;
        if ((cls & C_BLANK) && (b == ' ' || b == '\t')) return true;
        if ((cls & C_ALNUM) && isalnum(b)) return true;
        return false;
    }
    if (!utf8) return false;
    unsigned m = uni_classes(c);
    bool space = m & 8, print = m & 16;
    if ((cls & (C_ALPHA | C_ALNUM)) && (m & 1)) return true;
    if ((cls & C_UPPER) && (m & 2)) return true;
    if ((cls & C_LOWER) && (m & 4)) return true;
    if ((cls & C_SPACE) && space) return true;
    if ((cls & C_PRINT) && print) return true;
    if ((cls & C_GRAPH) && print && !space) return true;
    if ((cls & C_PUNCT) && (m & 32)) return true;
    if ((cls & C_CNTRL) && (m & 64)) return true;
    if ((cls & C_BLANK) && (m & 128)) return true;
    return false;
}

bool is_word(uint32_t c, bool utf8) { return c == '_' || in_class(c, C_ALNUM, utf8); }

struct CharSet {
    std::vector<std::pair<uint32_t, uint32_t>> ranges;
    std::vector<unsigned char> raw;   // bytes that are not characters (UTF-8 mode)
    unsigned classes = 0;
    bool neg = false, icase = false, no_nl = false, utf8 = false;
    uint64_t tab[4] = {0, 0, 0, 0};   // the answer for code points below 256

    bool raw_in(uint32_t c) const {
        for (const auto& r : ranges)
            if (c >= r.first && c <= r.second) return true;
        return classes && in_class(c, classes, utf8);
    }
    bool slow(uint32_t c) const {
        bool in = raw_in(c) || (icase && (raw_in(uni_lower(c)) || raw_in(uni_upper(c))));
        if (neg) return !in && !(no_nl && c == '\n');
        return in;
    }
    void finish() {
        for (uint32_t c = 0; c < 256; c++)
            if (slow(c)) tab[c >> 6] |= 1ull << (c & 63);
    }
    bool match(uint32_t c) const { return c < 256 ? (tab[c >> 6] >> (c & 63)) & 1 : slow(c); }
    bool match_raw(unsigned char b) const {
        return !neg && std::find(raw.begin(), raw.end(), b) != raw.end();
    }
    // Could a character from U+0080 up be in it?
    bool any_high() const {
        if (neg || classes || icase) return true;
        for (const auto& r : ranges)
            if (r.second >= 0x80) return true;
        return false;
    }
};

enum NodeType : uint8_t { N_EMPTY, N_BYTE, N_BYTEI, N_ANY, N_SET, N_CAT, N_ALT, N_GROUP, N_REP, N_ASSERT, N_BREF };
enum Assert : uint8_t { A_BOL, A_EOL, A_BUFSTART, A_BUFEND, A_WORDB, A_NWORDB, A_WSTART, A_WEND };

struct Node {
    NodeType t = N_EMPTY;
    int a = 0;
    int min = 0, max = 0;
    std::vector<int> kids;
};

enum Op : uint8_t { O_CHAR, O_CHARI, O_ANY, O_SET, O_SPLIT, O_JMP, O_SAVE, O_ASSERT, O_BREF, O_MARK, O_LOOPEND, O_MATCH };
struct Inst {
    Op op;
    unsigned char b;
    int x, y;
};

const char* const kBadRpt = "Invalid preceding regular expression";
const char* const kBadBr = "Invalid content of \\{\\}";
const char* const kEBrace = "Unmatched \\{";
const char* const kEBrack = "Unmatched [, [^, [:, [., or [=";
const char* const kERange = "Invalid range end";
const char* const kESize = "Regular expression too big";
const size_t kMaxInsts = 1u << 20;

}  // namespace

struct Regex::Impl {
    std::vector<Inst> prog;
    std::vector<CharSet> sets;
    std::vector<int> memo_idx;   // per instruction: its row in the memo, or -1
    int nmemo = 0;
    int nsub = 0;
    int nregs = 0;               // loop guards (back-reference patterns only)
    bool icase = false, nl = false, utf8 = false, has_bref = false;
    bool first[256] = {};
    bool can_empty = false, anchored = false;
    int single_first = -1;
    // Scratch for search(): the states seen, cleared word by word after use.
    mutable std::vector<uint64_t> memo;
    mutable std::vector<size_t> dirty;

    // mode 1: a match must start at `from`; mode 2: $ does not hold at the end (glibc's not_eol).
    bool run(const unsigned char* s, size_t len, size_t from, std::vector<long>* m, unsigned char eol, int mode = 0) const;
    void analyze();
};

namespace {

// ─── Parsing ─────────────────────────────────────────────────────────────────

enum TokType : uint8_t {
    T_END, T_CHAR, T_ANY, T_BRACKET, T_ALT, T_OPEN, T_CLOSE, T_STAR, T_PLUS, T_QUEST, T_ODUP, T_CDUP,
    T_ANCHOR, T_BREF, T_WORD, T_NWORD, T_SPACE, T_NSPACE, T_BACKSLASH,
};
struct Tok {
    TokType t = T_END;
    uint32_t c = 0;
    bool raw = false;   // c is a byte that does not start a UTF-8 character
    int len = 0;
    int k = 0;
};

enum BType : uint8_t { B_END, B_CHAR, B_RANGE, B_CLOSE, B_HAT, B_OCOLL, B_OEQUIV, B_OCLASS };
struct BTok {
    BType t = B_END;
    uint32_t c = 0;
    bool raw = false;
    int len = 0;
};
enum EType : uint8_t { E_CHAR, E_COLL, E_EQUIV, E_CLASS };
struct Elem {
    EType t = E_CHAR;
    uint32_t c = 0;
    bool raw = false;
    std::string name;
};

class Parser {
public:
    Parser(const std::string& p, int flags, std::vector<Node>& nodes, std::vector<CharSet>& sets)
        : p_(p), ere_(flags & Regex::kExtended), icase_(flags & Regex::kIcase), nl_(flags & Regex::kNewline),
          utf8_(flags & Regex::kUtf8), no_gnu_(flags & Regex::kNoGnuOps), paren_ord_(flags & Regex::kParenOrd),
          grep_(flags & Regex::kGrep), nodes_(nodes), sets_(sets) {}

    int parse() {
        fetch(true);
        int t = parse_reg(0);
        return err.empty() ? t : -1;
    }
    std::string err;
    int nsub = 0;
    bool has_bref = false;

private:
    const std::string& p_;
    size_t i_ = 0;
    bool ere_, icase_, nl_, utf8_, no_gnu_, paren_ord_, grep_;
    std::vector<Node>& nodes_;
    std::vector<CharSet>& sets_;
    unsigned completed_ = 0;   // groups 1–9 already closed (back references may name them)
    Tok tok_;

    int node(NodeType t, int a = 0) {
        nodes_.push_back(Node());
        nodes_.back().t = t;
        nodes_.back().a = a;
        return (int)nodes_.size() - 1;
    }

    // One character of the pattern at `at`: a code point in UTF-8 mode, or a
    // byte that does not start one (raw).
    void read_char(size_t at, uint32_t& c, bool& raw, int& len) const {
        unsigned char b = (unsigned char)p_[at];
        c = b;
        raw = false;
        len = 1;
        if (utf8_ && b >= 0x80) {
            uint32_t cp;
            int l = utf8_decode((const unsigned char*)p_.data() + at, p_.size() - at, cp);
            if (l) c = cp, len = l;
            else raw = true;
        }
    }

    Tok peek(size_t at, bool caret) const {
        Tok t;
        if (at >= p_.size()) return t;
        unsigned char c = (unsigned char)p_[at];
        t.t = T_CHAR;
        if (c == '\\') {
            if (at + 1 >= p_.size()) {
                t.t = T_BACKSLASH;
                t.len = 1;
                return t;
            }
            read_char(at + 1, t.c, t.raw, t.len);
            t.len += 1;
            if (t.raw || t.c >= 0x80) return t;
            if (no_gnu_ && strchr("<>bB`'wWsS", (int)t.c)) return t;
            if (no_gnu_ && !ere_ && strchr("|+?", (int)t.c)) return t;
            switch (t.c) {
                case '|': if (!ere_) t.t = T_ALT; break;
                case '1': case '2': case '3': case '4': case '5': case '6': case '7': case '8': case '9':
                    t.t = T_BREF;
                    t.k = (int)(t.c - '0');
                    break;
                case '<': t.t = T_ANCHOR, t.k = A_WSTART; break;
                case '>': t.t = T_ANCHOR, t.k = A_WEND; break;
                case 'b': t.t = T_ANCHOR, t.k = A_WORDB; break;
                case 'B': t.t = T_ANCHOR, t.k = A_NWORDB; break;
                case '`': t.t = T_ANCHOR, t.k = A_BUFSTART; break;
                case '\'': t.t = T_ANCHOR, t.k = A_BUFEND; break;
                case 'w': t.t = T_WORD; break;
                case 'W': t.t = T_NWORD; break;
                case 's': t.t = T_SPACE; break;
                case 'S': t.t = T_NSPACE; break;
                case '(': if (!ere_) t.t = T_OPEN; break;
                case ')': if (!ere_) t.t = T_CLOSE; break;
                case '+': if (!ere_) t.t = T_PLUS; break;
                case '?': if (!ere_) t.t = T_QUEST; break;
                case '{': if (!ere_) t.t = T_ODUP; break;
                case '}': if (!ere_) t.t = T_CDUP; break;
                default: break;
            }
            return t;
        }
        read_char(at, t.c, t.raw, t.len);
        if (t.raw || t.c >= 0x80) return t;
        switch (c) {
            case '|': if (ere_) t.t = T_ALT; break;
            case '*': t.t = T_STAR; break;
            case '+': if (ere_) t.t = T_PLUS; break;
            case '?': if (ere_) t.t = T_QUEST; break;
            case '{': if (ere_) t.t = T_ODUP; break;
            case '}': if (ere_) t.t = T_CDUP; break;
            case '(': if (ere_) t.t = T_OPEN; break;
            case ')': if (ere_) t.t = T_CLOSE; break;
            case '[': t.t = T_BRACKET; break;
            case '.': t.t = T_ANY; break;
            case '^':
                // In BRE, ^ anchors only at the start, after \( or \|, or after another anchor.
                if (!ere_ && !caret && at != 0) break;
                t.t = T_ANCHOR;
                t.k = A_BOL;
                break;
            case '$':
                // In BRE, $ anchors only at the end, or before \) or \|.
                if (!ere_ && at + 1 != p_.size()) {
                    Tok nx = peek(at + 1, false);
                    if (nx.t != T_ALT && nx.t != T_CLOSE) break;
                }
                t.t = T_ANCHOR;
                t.k = A_EOL;
                break;
            default: break;
        }
        return t;
    }

    void fetch(bool caret = false) {
        tok_ = peek(i_, caret);
        i_ += tok_.len;
    }

    int parse_reg(int nest) {
        unsigned initial = completed_;
        int branch = parse_branch(nest);
        if (!err.empty()) return -1;
        if (tok_.t != T_ALT) return branch;
        std::vector<int> alts{branch};
        while (tok_.t == T_ALT) {
            fetch(true);
            int b = -1;
            if (tok_.t != T_ALT && tok_.t != T_END && (nest == 0 || tok_.t != T_CLOSE)) {
                unsigned acc = completed_;
                completed_ = initial;
                b = parse_branch(nest);
                if (!err.empty()) return -1;
                completed_ |= acc;
            }
            alts.push_back(b);
        }
        int n = node(N_ALT);
        for (int a : alts) {
            int k = a >= 0 ? a : node(N_EMPTY);
            nodes_[n].kids.push_back(k);
        }
        return n;
    }

    int parse_branch(int nest) {
        std::vector<int> seq;
        int t = parse_expr(nest);
        if (!err.empty()) return -1;
        if (t >= 0) seq.push_back(t);
        while (tok_.t != T_ALT && tok_.t != T_END && (nest == 0 || tok_.t != T_CLOSE)) {
            int e = parse_expr(nest);
            if (!err.empty()) return -1;
            if (e >= 0) seq.push_back(e);
        }
        if (seq.empty()) return -1;
        if (seq.size() == 1) return seq[0];
        int n = node(N_CAT);
        nodes_[n].kids = seq;
        return n;
    }

    int char_node(uint32_t c, bool raw) {
        if (raw) return node(N_BYTE, (int)c);
        if (c < 0x80) {
            if (icase_ && isalpha((int)c)) return node(N_BYTEI, tolower((int)c));
            return node(N_BYTE, (int)c);
        }
        if (!utf8_) return node(N_BYTE, (int)c);
        if (icase_ && (uni_lower(c) != c || uni_upper(c) != c)) {
            CharSet cs;
            cs.utf8 = true;
            cs.icase = true;
            cs.ranges.push_back({c, c});
            return set_node(cs);
        }
        std::string enc;
        utf8_append(enc, c);
        int n = node(N_CAT);
        for (unsigned char b : enc) {
            int k = node(N_BYTE, b);
            nodes_[n].kids.push_back(k);
        }
        return n;
    }

    int set_node(CharSet& cs) {
        cs.finish();
        sets_.push_back(cs);
        return node(N_SET, (int)sets_.size() - 1);
    }

    int class_node(unsigned cls, bool underscore, bool neg) {
        CharSet cs;
        cs.utf8 = utf8_;
        cs.classes = cls;
        if (underscore) cs.ranges.push_back({'_', '_'});
        cs.neg = neg;
        return set_node(cs);
    }

    int parse_expr(int nest) {
        int tree = -1;
        switch (tok_.t) {
            case T_CHAR: tree = char_node(tok_.c, tok_.raw); break;
            case T_OPEN:
                tree = parse_sub(nest + 1);
                if (!err.empty()) return -1;
                break;
            case T_BRACKET:
                tree = parse_bracket();
                if (!err.empty()) return -1;
                break;
            case T_BREF:
                if (!(completed_ & (1u << (tok_.k - 1)))) {
                    err = "Invalid back reference";
                    return -1;
                }
                has_bref = true;
                tree = node(N_BREF, tok_.k);
                break;
            case T_ODUP:
                if (!ere_ && !grep_) {
                    err = kBadRpt;
                    return -1;
                }
                [[fallthrough]];
            case T_STAR:
            case T_PLUS:
            case T_QUEST:
                if (ere_) {
                    if (!grep_) {
                        err = kBadRpt;
                        return -1;
                    }
                    fetch();   // grep -E: a leading repetition is skipped
                    return parse_expr(nest);
                }
                [[fallthrough]];
            case T_CLOSE:
                if (tok_.t == T_CLOSE && !paren_ord_) {
                    err = "Unmatched ) or \\)";
                    return -1;
                }
                [[fallthrough]];
            case T_CDUP: tree = char_node(tok_.c, false); break;
            case T_ANCHOR:
                // An anchor is never repeated: what follows starts afresh (BRE "^*" is ^ then a star).
                tree = node(N_ASSERT, tok_.k);
                fetch();
                return tree;
            case T_ANY: tree = node(N_ANY, nl_ ? 1 : 0); break;
            case T_WORD:
            case T_NWORD: tree = class_node(C_ALNUM, true, tok_.t == T_NWORD); break;
            case T_SPACE:
            case T_NSPACE: tree = class_node(C_SPACE, false, tok_.t == T_NSPACE); break;
            case T_ALT:
            case T_END: return -1;
            case T_BACKSLASH: err = "Trailing backslash"; return -1;
        }
        fetch();
        while (tok_.t == T_STAR || tok_.t == T_PLUS || tok_.t == T_QUEST || tok_.t == T_ODUP) {
            tree = parse_dup(tree);
            if (!err.empty()) return -1;
            // BRE has no repeated repetitions: a** and a*\{2\} are errors (grep allows them).
            if (!ere_ && !grep_ && (tok_.t == T_STAR || tok_.t == T_ODUP)) {
                err = kBadRpt;
                return -1;
            }
        }
        return tree;
    }

    int parse_sub(int nest) {
        int idx = ++nsub;
        fetch(true);
        int tree = -1;
        if (tok_.t != T_CLOSE) {
            tree = parse_reg(nest);
            if (!err.empty()) return -1;
            if (tok_.t != T_CLOSE) {
                err = "Unmatched ( or \\(";
                return -1;
            }
        }
        if (idx <= 9) completed_ |= 1u << (idx - 1);
        int n = node(N_GROUP, idx);
        if (tree >= 0) nodes_[n].kids.push_back(tree);
        return n;
    }

    long fetch_number() {
        long num = -1;
        for (;;) {
            fetch();
            if (tok_.t == T_END) return -2;
            if (tok_.t == T_CDUP || (tok_.t == T_CHAR && tok_.c == ',')) break;
            num = (tok_.t != T_CHAR || tok_.c < '0' || tok_.c > '9' || num == -2) ? -2
                  : num == -1                                                    ? (long)(tok_.c - '0')
                                                                                 : std::min(0x8000L, num * 10 + (long)(tok_.c - '0'));
        }
        return num;
    }

    int parse_dup(int elem) {
        long start, end = 0;
        const size_t start_i = i_;
        const Tok start_tok = tok_;
        if (tok_.t == T_ODUP) {
            start = fetch_number();
            if (start == -1) {
                if (tok_.t == T_CHAR && tok_.c == ',') {
                    start = 0;   // {,m} is {0,m}
                } else {
                    err = kBadBr;   // {} is invalid
                    return -1;
                }
            }
            if (start != -2)
                end = tok_.t == T_CDUP ? start : (tok_.t == T_CHAR && tok_.c == ',') ? fetch_number() : -2;
            if (start == -2 || end == -2) {
                if (grep_ && ere_) {
                    // RE_INVALID_INTERVAL_ORD: the { is a plain character after all.
                    i_ = start_i;
                    tok_ = start_tok;
                    tok_.t = T_CHAR;
                    return elem;
                }
                err = tok_.t == T_END ? kEBrace : kBadBr;
                return -1;
            }
            if ((end != -1 && start > end) || tok_.t != T_CDUP) {
                err = kBadBr;
                return -1;
            }
            if ((end == -1 ? start : end) > 0x7fff) {
                err = kESize;
                return -1;
            }
        } else {
            start = tok_.t == T_PLUS ? 1 : 0;
            end = tok_.t == T_QUEST ? 1 : -1;
        }
        fetch();
        if (elem < 0) return -1;
        if (start == 0 && end == 0) return -1;
        int n = node(N_REP);
        nodes_[n].kids.push_back(elem);
        nodes_[n].min = (int)start;
        nodes_[n].max = (int)end;
        return n;
    }

    // ── Bracket expressions ──

    BTok peek_b(size_t at) const {
        BTok t;
        if (at >= p_.size()) return t;
        unsigned char c = (unsigned char)p_[at];
        t.t = B_CHAR;
        read_char(at, t.c, t.raw, t.len);
        if (t.raw || t.c >= 0x80) return t;
        if (c == '[') {
            unsigned char c2 = at + 1 < p_.size() ? (unsigned char)p_[at + 1] : 0;
            if (c2 == '.') t.t = B_OCOLL, t.len = 2;
            else if (c2 == '=') t.t = B_OEQUIV, t.len = 2;
            else if (c2 == ':') t.t = B_OCLASS, t.len = 2;
            return t;
        }
        if (c == '-') t.t = B_RANGE;
        else if (c == ']') t.t = B_CLOSE;
        else if (c == '^') t.t = B_HAT;
        return t;
    }

    bool parse_bsym(Elem& e, const BTok& t) {
        char delim = t.t == B_OCOLL ? '.' : t.t == B_OEQUIV ? '=' : ':';
        if (i_ >= p_.size()) {
            err = kEBrack;
            return false;
        }
        std::string name;
        for (int k = 0;; k++) {
            if (k >= 32 || i_ >= p_.size()) {
                err = kEBrack;
                return false;
            }
            char ch = p_[i_++];
            if (i_ >= p_.size()) {
                err = kEBrack;
                return false;
            }
            if (ch == delim && p_[i_] == ']') break;
            name += ch;
        }
        i_++;
        e.name = name;
        e.t = t.t == B_OCOLL ? E_COLL : t.t == B_OEQUIV ? E_EQUIV : E_CLASS;
        return true;
    }

    bool parse_belem(Elem& e, const BTok& t, bool accept_hyphen) {
        i_ += t.len;
        if (t.t == B_OCOLL || t.t == B_OEQUIV || t.t == B_OCLASS) return parse_bsym(e, t);
        if (t.t == B_RANGE && !accept_hyphen) {
            // A '-' that is not a range must come right before the closing bracket.
            if (peek_b(i_).t != B_CLOSE) {
                err = kERange;
                return false;
            }
        }
        e.t = E_CHAR;
        e.c = t.c;
        e.raw = t.raw;
        return true;
    }

    // The one character a [.x.] or [=x=] names.
    bool elem_char(const Elem& e, uint32_t& c) const {
        if (e.t == E_CHAR) {
            c = e.c;
            return true;
        }
        if (e.name.empty()) return false;
        if (utf8_) {
            int l = utf8_decode((const unsigned char*)e.name.data(), e.name.size(), c);
            return l > 0 && (size_t)l == e.name.size();
        }
        c = (unsigned char)e.name[0];
        return e.name.size() == 1;
    }

    int parse_bracket() {
        CharSet cs;
        cs.utf8 = utf8_;
        cs.icase = icase_;
        BTok t = peek_b(i_);
        if (t.t == B_END) {   // glibc: nothing after the [ at all
            err = "Invalid regular expression";
            return -1;
        }
        if (t.t == B_HAT) {
            cs.neg = true;
            cs.no_nl = nl_;
            i_ += t.len;
            t = peek_b(i_);
            if (t.t == B_END) {
                err = "Invalid regular expression";
                return -1;
            }
        }
        if (t.t == B_CLOSE) t.t = B_CHAR;   // a first ']' is a character
        bool first = true;
        for (;;) {
            Elem se;
            if (!parse_belem(se, t, first)) return -1;
            first = false;
            t = peek_b(i_);
            bool is_range = false;
            BTok t2;
            if (se.t != E_CLASS && se.t != E_EQUIV) {
                if (t.t == B_END) {
                    err = kEBrack;
                    return -1;
                }
                if (t.t == B_RANGE) {
                    i_ += t.len;
                    t2 = peek_b(i_);
                    if (t2.t == B_END) {
                        err = kEBrack;
                        return -1;
                    }
                    if (t2.t == B_CLOSE) {
                        i_ -= t.len;   // a last '-' is a character
                        t.t = B_CHAR;
                    } else {
                        is_range = true;
                    }
                }
            }
            if (is_range) {
                Elem ee;
                if (!parse_belem(ee, t2, true)) return -1;
                t = peek_b(i_);
                if (se.t == E_CLASS || se.t == E_EQUIV || ee.t == E_CLASS || ee.t == E_EQUIV) {
                    err = kERange;
                    return -1;
                }
                uint32_t a, b;
                if (!elem_char(se, a) || !elem_char(ee, b)) {
                    err = "Invalid collation character";
                    return -1;
                }
                if (a > b) {
                    err = kERange;
                    return -1;
                }
                cs.ranges.push_back({a, b});
            } else if (se.t == E_CHAR) {
                if (se.raw) cs.raw.push_back((unsigned char)se.c);
                else cs.ranges.push_back({se.c, se.c});
            } else if (se.t == E_CLASS) {
                static const struct {
                    const char* name;
                    unsigned bit;
                } kClasses[] = {
                    {"alpha", C_ALPHA}, {"upper", C_UPPER}, {"lower", C_LOWER}, {"digit", C_DIGIT},
                    {"xdigit", C_XDIGIT}, {"space", C_SPACE}, {"print", C_PRINT}, {"punct", C_PUNCT},
                    {"graph", C_GRAPH}, {"cntrl", C_CNTRL}, {"blank", C_BLANK}, {"alnum", C_ALNUM},
                };
                unsigned bit = 0;
                for (const auto& k : kClasses)
                    if (se.name == k.name) bit = k.bit;
                if (!bit) {
                    err = "Invalid character class name";
                    return -1;
                }
                if (icase_ && (bit == C_UPPER || bit == C_LOWER)) bit = C_ALPHA;
                cs.classes |= bit;
            } else {
                uint32_t c;
                if (!elem_char(se, c)) {
                    err = "Invalid collation character";
                    return -1;
                }
                cs.ranges.push_back({c, c});
            }
            if (t.t == B_END) {
                err = kEBrack;
                return -1;
            }
            if (t.t == B_CLOSE) break;
        }
        i_ += t.len;
        return set_node(cs);
    }
};

// ─── Compiling ───────────────────────────────────────────────────────────────

class Compiler {
public:
    Compiler(const std::vector<Node>& nodes, Regex::Impl& re) : nodes_(nodes), re_(re) {}
    bool too_big = false;

    void emit(int ni) {
        if (ni < 0 || too_big) return;
        const Node& n = nodes_[ni];
        switch (n.t) {
            case N_EMPTY: break;
            case N_BYTE: push(O_CHAR, n.a); break;
            case N_BYTEI: push(O_CHARI, n.a); break;
            case N_ANY: push(O_ANY, 0, n.a); break;
            case N_SET: push(O_SET, 0, n.a); break;
            case N_CAT:
                for (int k : n.kids) emit(k);
                break;
            case N_ALT: {
                // Alternatives are tried in order, except that an empty one comes last
                // (glibc prefers any other alternative that matches the same text).
                std::vector<int> kids;
                for (int k : n.kids)
                    if (nodes_[k].t != N_EMPTY) kids.push_back(k);
                if (kids.size() < n.kids.size()) kids.push_back(-1);
                std::vector<int> jumps;
                for (size_t k = 0; k < kids.size(); k++) {
                    if (k + 1 < kids.size()) {
                        int sp = push(O_SPLIT);
                        at(sp).x = sp + 1;
                        emit(kids[k]);
                        jumps.push_back(push(O_JMP));
                        at(sp).y = here();
                    } else {
                        emit(kids[k]);
                    }
                }
                for (int j : jumps) at(j).x = here();
                break;
            }
            case N_GROUP:
                push(O_SAVE, 0, 2 * n.a);
                if (!n.kids.empty()) emit(n.kids[0]);
                push(O_SAVE, 0, 2 * n.a + 1);
                break;
            case N_REP: {
                int kid = n.kids[0];
                for (int k = 0; k < n.min && !too_big; k++) emit(kid);
                if (n.max == -1) {
                    int l1 = push(O_SPLIT);
                    at(l1).x = l1 + 1;
                    // A body that can match empty is left after an empty round (keeping
                    // what its groups matched, as glibc does) instead of going round again.
                    int guard = nullable(kid) ? re_.nregs++ : -1;
                    if (guard >= 0) push(O_MARK, 0, guard);
                    emit(kid);
                    int le = guard >= 0 ? push(O_LOOPEND, 0, guard) : -1;
                    int j = push(O_JMP);
                    at(j).x = l1;
                    at(l1).y = here();
                    if (le >= 0) at(le).y = here();
                } else {
                    std::vector<int> splits;
                    for (int k = n.min; k < n.max && !too_big; k++) {
                        int sp = push(O_SPLIT);
                        at(sp).x = sp + 1;
                        splits.push_back(sp);
                        emit(kid);
                    }
                    for (int sp : splits) at(sp).y = here();
                }
                break;
            }
            case N_ASSERT: push(O_ASSERT, 0, n.a); break;
            case N_BREF: push(O_BREF, 0, n.a); break;
        }
    }

    int push(Op op, int b = 0, int x = 0) {
        if (re_.prog.size() >= kMaxInsts) {
            too_big = true;
            return (int)re_.prog.size() - 1;
        }
        re_.prog.push_back(Inst{op, (unsigned char)b, x, 0});
        return (int)re_.prog.size() - 1;
    }

private:
    const std::vector<Node>& nodes_;
    Regex::Impl& re_;
    Inst& at(int pc) { return re_.prog[pc]; }
    int here() const { return (int)re_.prog.size(); }

    bool nullable(int ni) const {
        const Node& n = nodes_[ni];
        switch (n.t) {
            case N_EMPTY: case N_ASSERT: case N_BREF: return true;
            case N_BYTE: case N_BYTEI: case N_ANY: case N_SET: return false;
            case N_CAT:
                for (int k : n.kids)
                    if (!nullable(k)) return false;
                return true;
            case N_ALT:
                for (int k : n.kids)
                    if (nullable(k)) return true;
                return false;
            case N_GROUP: return n.kids.empty() || nullable(n.kids[0]);
            case N_REP: return n.min == 0 || nullable(n.kids[0]);
        }
        return true;
    }
};

// Is the character that starts at pos (ends at pos, for before) a word character?
bool word_after(const unsigned char* s, size_t len, size_t pos, bool utf8) {
    if (pos >= len) return false;
    if (!utf8 || s[pos] < 0x80) return is_word(s[pos], false);
    uint32_t cp;
    return utf8_decode(s + pos, len - pos, cp) && is_word(cp, true);
}

bool word_before(const unsigned char* s, size_t pos, bool utf8) {
    if (pos == 0) return false;
    if (!utf8 || s[pos - 1] < 0x80) return is_word(s[pos - 1], false);
    for (size_t k = 2; k <= 4 && k <= pos; k++) {
        if ((s[pos - k] & 0xC0) == 0x80) continue;
        uint32_t cp;
        int l = utf8_decode(s + pos - k, k, cp);
        return l == (int)k && is_word(cp, true);
    }
    return false;
}

}  // namespace

void Regex::Impl::analyze() {
    // The bytes a match can start with, and whether one can be empty.
    std::vector<char> seen(prog.size(), 0);
    std::vector<int> todo{0};
    memset(first, 0, sizeof first);
    can_empty = false;
    auto all = [&]() { memset(first, 1, sizeof first); };
    while (!todo.empty()) {
        int pc = todo.back();
        todo.pop_back();
        if (seen[pc]) continue;
        seen[pc] = 1;
        const Inst& in = prog[pc];
        switch (in.op) {
            case O_CHAR: first[in.b] = true; break;
            case O_CHARI:
                first[in.b] = true;
                first[toupper(in.b)] = true;
                break;
            case O_ANY: all(); break;
            case O_SET: {
                const CharSet& cs = sets[in.x];
                int top = utf8 ? 128 : 256;
                for (int b = 0; b < top; b++)
                    if (cs.match((uint32_t)b)) first[b] = true;
                if (utf8 && cs.any_high())
                    for (int b = 0xC2; b <= 0xF4; b++) first[b] = true;
                for (unsigned char b : cs.raw) first[b] = true;
                break;
            }
            case O_SPLIT:
                todo.push_back(in.x);
                todo.push_back(in.y);
                break;
            case O_JMP: todo.push_back(in.x); break;
            case O_SAVE: case O_MARK: case O_ASSERT: todo.push_back(pc + 1); break;
            case O_LOOPEND:
                todo.push_back(pc + 1);
                todo.push_back(in.y);
                break;
            case O_BREF:
                all();
                can_empty = true;
                break;
            case O_MATCH: can_empty = true; break;
        }
    }
    int count = 0, one = -1;
    for (int b = 0; b < 256; b++)
        if (first[b]) count++, one = b;
    single_first = (!can_empty && count == 1) ? one : -1;
    // Anchored: every way in passes \` (or ^ outside newline mode) before anything else.
    std::fill(seen.begin(), seen.end(), 0);
    todo.assign(1, 0);
    anchored = true;
    while (!todo.empty() && anchored) {
        int pc = todo.back();
        todo.pop_back();
        if (seen[pc]) continue;
        seen[pc] = 1;
        const Inst& in = prog[pc];
        switch (in.op) {
            case O_SPLIT:
                todo.push_back(in.x);
                todo.push_back(in.y);
                break;
            case O_JMP: todo.push_back(in.x); break;
            case O_SAVE: case O_MARK: todo.push_back(pc + 1); break;
            case O_LOOPEND:
                todo.push_back(pc + 1);
                todo.push_back(in.y);
                break;
            case O_ASSERT:
                if (in.x == A_BUFSTART || (in.x == A_BOL && !nl)) break;
                todo.push_back(pc + 1);
                break;
            default: anchored = false; break;
        }
    }
    // Rows of the memo: the places paths can join.
    memo_idx.assign(prog.size() + 1, -1);
    nmemo = 0;
    for (const Inst& in : prog) {
        if (in.op == O_SPLIT) {
            if (memo_idx[in.x] < 0) memo_idx[in.x] = nmemo++;
            if (memo_idx[in.y] < 0) memo_idx[in.y] = nmemo++;
        } else if (in.op == O_JMP) {
            if (memo_idx[in.x] < 0) memo_idx[in.x] = nmemo++;
        } else if (in.op == O_LOOPEND) {
            if (memo_idx[in.y] < 0) memo_idx[in.y] = nmemo++;
        }
    }
}

bool Regex::Impl::run(const unsigned char* s, size_t len, size_t from, std::vector<long>* m, unsigned char eol, int mode) const {
    // Slots: start and end of the match and of each group, the loop guards,
    // then where a $ wants the newline that follows it to be matched too.
    const size_t ncap = 2 * (size_t)(nsub + 1) + (size_t)nregs + 1;
    const size_t pend = ncap - 1;
    std::vector<long> caps(ncap, -1), best;
    bool found = false;
    long best_end = -1;
    bool use_memo = !has_bref;
    const size_t width = len + 1;
    if (use_memo) {
        size_t bits = (size_t)nmemo * width;
        if (bits > (size_t)1 << 30) {
            use_memo = false;
        } else {
            size_t words = bits / 64 + 1;
            if (memo.size() < words) memo.resize(words, 0);
        }
    }
    // Without the memo (back references), give up rather than run for ever.
    uint64_t budget = use_memo ? ~0ull : 50000000ull, steps = 0;
    struct Frame {
        int pc;       // >= 0: try pc at v; < 0: put caps[slot] back to v
        int slot;
        long v;
    };
    std::vector<Frame> stack;
    stack.reserve(64);
    bool done = false;
    for (size_t st = from; st <= len && !done; st++) {
        if ((anchored && st != 0) || ((mode & 1) && st != from)) break;
        if (!can_empty) {
            if (st >= len) break;
            if (mode & 1) {   // anchored at `from`: no skipping ahead
                if (!first[s[st]]) break;
            } else if (single_first >= 0) {
                const void* q = memchr(s + st, single_first, len - st);
                if (!q) break;
                st = (size_t)((const unsigned char*)q - s);
            } else if (!first[s[st]]) {
                continue;
            }
        }
        int pc = 0;
        size_t pos = st;
        for (;;) {
            if (++steps > budget) {
                done = true;
                break;
            }
            // A state where a $ still wants its newline is not remembered: it can fail
            // where the same state without that would not.
            if (use_memo && caps[pend] != (long)pos) {
                int row = memo_idx[pc];
                if (row >= 0) {
                    size_t bit = (size_t)row * width + pos;
                    uint64_t& w = memo[bit >> 6];
                    uint64_t mask = 1ull << (bit & 63);
                    if (w & mask) goto fail;
                    if (!w) dirty.push_back(bit >> 6);
                    w |= mask;
                }
            }
            {
                const Inst& in = prog[pc];
                switch (in.op) {
                    case O_CHAR:
                        if (pos < len && s[pos] == in.b) {
                            pc++, pos++;
                            continue;
                        }
                        goto fail;
                    case O_CHARI:
                        if (pos < len && tolower(s[pos]) == in.b) {
                            pc++, pos++;
                            continue;
                        }
                        goto fail;
                    case O_ANY: {
                        if (pos >= len) goto fail;
                        if (in.x && s[pos] == '\n') goto fail;
                        if (utf8 && s[pos] >= 0x80) {
                            uint32_t cp;
                            int l = utf8_decode(s + pos, len - pos, cp);
                            if (!l) goto fail;
                            pos += (size_t)l;
                        } else {
                            pos++;
                        }
                        pc++;
                        continue;
                    }
                    case O_SET: {
                        if (pos >= len) goto fail;
                        const CharSet& cs = sets[in.x];
                        if (utf8 && s[pos] >= 0x80) {
                            uint32_t cp;
                            int l = utf8_decode(s + pos, len - pos, cp);
                            if (l) {
                                if (!cs.match(cp)) goto fail;
                                pos += (size_t)l;
                            } else {
                                if (!cs.match_raw(s[pos])) goto fail;
                                pos++;
                            }
                        } else {
                            if (!cs.match(s[pos])) goto fail;
                            pos++;
                        }
                        pc++;
                        continue;
                    }
                    case O_SPLIT:
                        stack.push_back(Frame{in.y, 0, (long)pos});
                        pc = in.x;
                        continue;
                    case O_JMP: pc = in.x; continue;
                    case O_SAVE:
                    case O_MARK: {
                        size_t slot = in.op == O_SAVE ? (size_t)in.x : 2 * (size_t)(nsub + 1) + (size_t)in.x;
                        stack.push_back(Frame{-1, (int)slot, caps[slot]});
                        caps[slot] = (long)pos;
                        pc++;
                        continue;
                    }
                    case O_LOOPEND:
                        pc = caps[2 * (size_t)(nsub + 1) + (size_t)in.x] == (long)pos ? in.y : pc + 1;
                        continue;
                    case O_ASSERT: {
                        bool ok = false;
                        switch (in.x) {
                            // As in glibc, ^ also holds right after a newline the pattern
                            // itself matched, and $ right before one it goes on to match.
                            case A_BOL: ok = pos == 0 || (nl && s[pos - 1] == eol) || (pos > st && s[pos - 1] == '\n'); break;
                            case A_EOL:
                                ok = (pos == len && !(mode & 2)) || (pos < len && nl && s[pos] == eol);
                                if (!ok && pos < len && s[pos] == '\n') {
                                    ok = true;
                                    stack.push_back(Frame{-1, (int)pend, caps[pend]});
                                    caps[pend] = (long)pos;
                                }
                                break;
                            case A_BUFSTART: ok = pos == 0; break;
                            case A_BUFEND: ok = pos == len; break;
                            default: {
                                bool b = word_before(s, pos, utf8), a = word_after(s, len, pos, utf8);
                                ok = in.x == A_WORDB ? a != b : in.x == A_NWORDB ? a == b : in.x == A_WSTART ? (!b && a) : (b && !a);
                            }
                        }
                        if (!ok) goto fail;
                        pc++;
                        continue;
                    }
                    case O_BREF: {
                        long gs = caps[2 * (size_t)in.x], ge = caps[2 * (size_t)in.x + 1];
                        if (gs < 0 || ge < 0) goto fail;
                        size_t n = (size_t)(ge - gs);
                        if (pos + n > len) goto fail;
                        if (icase) {
                            for (size_t k = 0; k < n; k++)
                                if (tolower(s[gs + k]) != tolower(s[pos + k])) goto fail;
                        } else if (n && memcmp(s + gs, s + pos, n) != 0) {
                            goto fail;
                        }
                        pos += n;
                        pc++;
                        continue;
                    }
                    case O_MATCH:
                        if (caps[pend] == (long)pos) goto fail;
                        if (!found || (long)pos > best_end) {
                            found = true;
                            best_end = (long)pos;
                            best = caps;
                        }
                        if (pos == len) {   // nothing can be longer
                            done = true;
                            break;
                        }
                        goto fail;
                }
                if (done) break;
            }
        fail:
            while (!stack.empty()) {
                Frame f = stack.back();
                stack.pop_back();
                if (f.pc < 0) {
                    caps[(size_t)f.slot] = f.v;
                } else {
                    pc = f.pc;
                    pos = (size_t)f.v;
                    goto resume;
                }
            }
            break;
        resume:;
        }
        stack.clear();
        std::fill(caps.begin(), caps.end(), -1);
        if (found) break;
    }
    for (size_t w : dirty) memo[w] = 0;
    dirty.clear();
    if (found && m) {
        best.resize(2 * (size_t)(nsub + 1));
        *m = best;
    }
    return found;
}

Regex::Regex() = default;
Regex::~Regex() = default;
Regex::Regex(Regex&&) noexcept = default;
Regex& Regex::operator=(Regex&&) noexcept = default;

bool Regex::compile(const std::string& pattern, int flags, std::string& err) {
    p_.reset();
    std::vector<Node> nodes;
    auto impl = std::make_unique<Impl>();
    Parser ps(pattern, flags, nodes, impl->sets);
    int root = ps.parse();
    if (!ps.err.empty()) {
        err = ps.err;
        return false;
    }
    impl->nsub = ps.nsub;
    impl->has_bref = ps.has_bref;
    impl->icase = flags & kIcase;
    impl->nl = flags & kNewline;
    impl->utf8 = flags & kUtf8;
    Compiler cc(nodes, *impl);
    cc.push(O_SAVE, 0, 0);
    cc.emit(root);
    cc.push(O_SAVE, 0, 1);
    cc.push(O_MATCH);
    if (cc.too_big) {
        err = kESize;
        return false;
    }
    impl->analyze();
    p_ = std::move(impl);
    return true;
}

size_t Regex::groups() const { return p_ ? (size_t)p_->nsub : 0; }

long Regex::match_at(const char* text, size_t len, size_t at, bool not_eol) const {
    std::vector<long> m;
    if (!p_ || at > len || !p_->run((const unsigned char*)text, len, at, &m, '\n', 1 | (not_eol ? 2 : 0))) return -1;
    return m[1] - m[0];
}

bool Regex::search(const char* text, size_t len, size_t from, std::vector<long>* m, char eol) const {
    if (!p_ || from > len) return false;
    return p_->run((const unsigned char*)text, len, from, m, (unsigned char)eol);
}

}  // namespace oc::nxsh
