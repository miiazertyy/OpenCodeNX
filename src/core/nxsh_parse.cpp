// nxsh_parse.cpp — lexer, parser and static analysis of nxsh scripts.
#include <algorithm>
#include <cstring>
#include <functional>

#include "nxsh.hpp"
#include "nxsh_ast.hpp"
#include "util.hpp"
#include "vfs.hpp"

namespace oc::nxsh {

// ─── Helpers ─────────────────────────────────────────────────────────────────

bool valid_name(const std::string& s) {
    if (s.empty() || !(isalpha((unsigned char)s[0]) || s[0] == '_')) return false;
    for (char c : s)
        if (!(isalnum((unsigned char)c) || c == '_')) return false;
    return true;
}

std::string shell_quote(const std::string& s) {
    if (!s.empty() && s.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_./:=@%+,-") == std::string::npos)
        return s;
    std::string out = "'";
    for (char c : s) {
        if (c == '\'') out += "'\\''";
        else out += c;
    }
    return out + "'";
}

// Skips the bodies of here-documents that start after the newline at s[i].
static size_t skip_heredocs(const std::string& s, size_t i, std::vector<std::pair<std::string, bool>>& hd) {
    size_t k = i + 1;
    for (auto& h : hd) {
        while (k < s.size()) {
            size_t nl = s.find('\n', k);
            std::string line = s.substr(k, nl == std::string::npos ? std::string::npos : nl - k);
            k = nl == std::string::npos ? s.size() : nl + 1;
            size_t st = 0;
            if (h.second)
                while (st < line.size() && line[st] == '\t') st++;
            std::string cmp = line.substr(st);
            if (!cmp.empty() && cmp.back() == '\r') cmp.pop_back();
            if (cmp == h.first) break;
        }
    }
    hd.clear();
    return k - 1;
}

size_t match_paren(const std::string& s, size_t open, bool cmd) {
    int depth = 0;
    char q = 0;
    bool word_start = true;
    std::vector<std::pair<std::string, bool>> hd;
    const size_t n = s.size();
    for (size_t i = open; i < n; i++) {
        char c = s[i];
        if (q) {
            if (c == '\\' && q == '"' && i + 1 < n) { i++; continue; }
            if (c == q) q = 0;
            continue;
        }
        if (c == '\\' && i + 1 < n) { i++; word_start = false; continue; }
        if (c == '\'' || c == '"') { q = c; word_start = false; continue; }
        if (c == '`') {
            size_t e = i + 1;
            while (e < n && s[e] != '`') e += s[e] == '\\' ? 2 : 1;
            i = std::min(e, n - 1);
            word_start = false;
            continue;
        }
        if (c == '$' && i + 2 < n && s[i + 1] == '(' && s[i + 2] == '(') {
            size_t m = match_paren(s, i + 1, false);
            if (m != std::string::npos) { i = m; word_start = false; continue; }
        }
        if (c == '$' && i + 1 < n && s[i + 1] == '{') {
            size_t m = match_brace(s, i + 1);
            if (m != std::string::npos) { i = m; word_start = false; continue; }
        }
        if (cmd && c == '#' && word_start) {
            while (i + 1 < n && s[i + 1] != '\n') i++;
            continue;
        }
        if (cmd && c == '<' && i + 1 < n && s[i + 1] == '<' && (i + 2 >= n || s[i + 2] != '<')) {
            size_t j = i + 2;
            bool strip = false;
            if (j < n && s[j] == '-') { strip = true; j++; }
            while (j < n && (s[j] == ' ' || s[j] == '\t')) j++;
            std::string d;
            while (j < n && !strchr(" \t\n;&|()<>", s[j])) {
                if (s[j] == '\'' || s[j] == '"') {
                    char qq = s[j++];
                    while (j < n && s[j] != qq) d += s[j++];
                    j++;
                } else if (s[j] == '\\' && j + 1 < n) {
                    d += s[j + 1];
                    j += 2;
                } else {
                    d += s[j++];
                }
            }
            if (!d.empty()) hd.push_back({d, strip});
            i = j - 1;
            word_start = false;
            continue;
        }
        if (c == '\n') {
            word_start = true;
            if (!hd.empty()) i = skip_heredocs(s, i, hd);
            continue;
        }
        if (c == '(') depth++;
        else if (c == ')') {
            if (--depth == 0) return i;
        }
        word_start = c == ' ' || c == '\t' || c == ';' || c == '&' || c == '|' || c == '(' || c == ')';
    }
    return std::string::npos;
}

size_t match_brace(const std::string& s, size_t open) {
    int depth = 0;
    char q = 0;
    const size_t n = s.size();
    for (size_t i = open; i < n; i++) {
        char c = s[i];
        if (q == '\'') {
            if (c == '\'') q = 0;
            continue;
        }
        if (c == '\\') { i++; continue; }
        if (q == '"') {
            if (c == '"') { q = 0; continue; }
        } else if (c == '\'' && depth > 0 && i > open + 1) {
            q = c;
            continue;
        } else if (c == '"') {
            q = c;
            continue;
        }
        if (c == '$' && i + 1 < n && s[i + 1] == '(') {
            size_t m = match_paren(s, i + 1, !(i + 2 < n && s[i + 2] == '('));
            if (m == std::string::npos) return m;
            i = m;
            continue;
        }
        if (c == '$' && i + 1 < n && s[i + 1] == '{') {
            size_t m = match_brace(s, i + 1);
            if (m == std::string::npos) return m;
            i = m;
            continue;
        }
        if (q) continue;
        if (c == '{') depth++;
        else if (c == '}') {
            if (--depth == 0) return i;
        }
    }
    return std::string::npos;
}

// ─── Patterns ────────────────────────────────────────────────────────────────

static bool class_has(const std::string& name, unsigned char c) {
    if (name == "alpha") return isalpha(c);
    if (name == "digit") return isdigit(c);
    if (name == "alnum") return isalnum(c);
    if (name == "upper") return isupper(c);
    if (name == "lower") return islower(c);
    if (name == "space") return isspace(c);
    if (name == "blank") return c == ' ' || c == '\t';
    if (name == "punct") return ispunct(c);
    if (name == "print") return isprint(c);
    if (name == "graph") return isgraph(c);
    if (name == "cntrl") return iscntrl(c);
    if (name == "xdigit") return isxdigit(c);
    if (name == "word") return isalnum(c) || c == '_';
    return false;
}

// [..] at p[q]: 1 match, 0 no match, -1 not a bracket expression.
static int bracket(const std::string& p, size_t& q, unsigned char c, bool icase) {
    size_t j = q + 1;
    bool neg = false;
    if (j < p.size() && (p[j] == '!' || p[j] == '^')) { neg = true; j++; }
    bool matched = false, first = true;
    unsigned char lc = (unsigned char)tolower(c);
    while (j < p.size()) {
        if (p[j] == ']' && !first) {
            q = j + 1;
            return matched != neg ? 1 : 0;
        }
        first = false;
        if (p[j] == '[' && j + 1 < p.size() && p[j + 1] == ':') {
            size_t e = p.find(":]", j + 2);
            if (e != std::string::npos) {
                if (class_has(p.substr(j + 2, e - j - 2), c)) matched = true;
                j = e + 2;
                continue;
            }
        }
        unsigned char a = (unsigned char)p[j];
        if (a == '\\' && j + 1 < p.size()) a = (unsigned char)p[++j];
        if (j + 2 < p.size() && p[j + 1] == '-' && p[j + 2] != ']') {
            unsigned char b = (unsigned char)p[j + 2];
            if (b == '\\' && j + 3 < p.size()) { b = (unsigned char)p[j + 3]; j++; }
            if (c >= a && c <= b) matched = true;
            if (icase && lc >= tolower(a) && lc <= tolower(b)) matched = true;
            j += 3;
            continue;
        }
        if (a == c || (icase && tolower(a) == lc)) matched = true;
        j++;
    }
    return -1;
}

// ── extglob: ?(a|b) *(a|b) +(a|b) @(a|b) !(a|b) ──

static bool ext_start(const std::string& p, size_t i) {
    return i + 1 < p.size() && p[i + 1] == '(' && strchr("?*+@!", p[i]) && (i == 0 || p[i - 1] != '\\');
}

static size_t ext_close(const std::string& p, size_t open) {
    int depth = 0;
    for (size_t i = open; i < p.size(); i++) {
        if (p[i] == '\\') { i++; continue; }
        if (p[i] == '(') depth++;
        else if (p[i] == ')' && --depth == 0) return i;
    }
    return std::string::npos;
}

static std::vector<std::string> ext_alts(const std::string& body) {
    std::vector<std::string> out;
    int depth = 0;
    std::string cur;
    for (size_t i = 0; i < body.size(); i++) {
        char c = body[i];
        if (c == '\\' && i + 1 < body.size()) { cur += c; cur += body[++i]; continue; }
        if (c == '(') depth++;
        else if (c == ')') depth--;
        if (c == '|' && depth == 0) { out.push_back(cur); cur.clear(); continue; }
        cur += c;
    }
    out.push_back(cur);
    return out;
}

static bool has_ext(const std::string& p) {
    for (size_t i = 0; i < p.size(); i++) {
        if (p[i] == '\\') { i++; continue; }
        if (ext_start(p, i) && ext_close(p, i + 1) != std::string::npos) return true;
    }
    return false;
}

// Recursion happens only at * and at the groups (bounded by `depth`); plain
// characters are matched in a loop. `budget` caps the total work.
static bool ext_match(const std::string& p, size_t pi, const std::string& s, size_t si, bool icase, long& budget, int depth);

static bool any_alt(const std::vector<std::string>& alts, const std::string& sub, bool icase, long& budget, int depth) {
    for (auto& a : alts)
        if (ext_match(a, 0, sub, 0, icase, budget, depth + 1)) return true;
    return false;
}

static bool ext_match(const std::string& p, size_t pi, const std::string& s, size_t si, bool icase, long& budget, int depth) {
    if (depth > 400) return false;
    auto eq = [&](char a, char b) { return a == b || (icase && tolower((unsigned char)a) == tolower((unsigned char)b)); };
    for (;;) {
        if (--budget <= 0) return false;
        if (pi == p.size()) return si == s.size();
        char c = p[pi];
        if (ext_start(p, pi)) {
            size_t close = ext_close(p, pi + 1);
            if (close != std::string::npos) {
                auto alts = ext_alts(p.substr(pi + 2, close - pi - 2));
                size_t rest = close + 1;
                switch (c) {
                    case '@':
                    case '?':
                        if (c == '?' && ext_match(p, rest, s, si, icase, budget, depth + 1)) return true;
                        for (size_t k = si; k <= s.size(); k++)
                            if (any_alt(alts, s.substr(si, k - si), icase, budget, depth) && ext_match(p, rest, s, k, icase, budget, depth + 1))
                                return true;
                        return false;
                    case '*':
                    case '+': {
                        // One or more pieces, each matching an alternative.
                        std::function<bool(size_t, int, int)> more = [&](size_t at, int n, int d) -> bool {
                            if (d > 400) return false;
                            if (n > 0 || c == '*')
                                if (ext_match(p, rest, s, at, icase, budget, d + 1)) return true;
                            for (size_t k = at + 1; k <= s.size(); k++)
                                if (any_alt(alts, s.substr(at, k - at), icase, budget, d) && more(k, n + 1, d + 1)) return true;
                            return false;
                        };
                        return more(si, 0, depth);
                    }
                    case '!':
                        for (size_t k = si; k <= s.size(); k++)
                            if (!any_alt(alts, s.substr(si, k - si), icase, budget, depth) && ext_match(p, rest, s, k, icase, budget, depth + 1))
                                return true;
                        return false;
                }
            }
        }
        if (c == '*') {
            while (pi < p.size() && p[pi] == '*' && !ext_start(p, pi)) pi++;
            if (pi == p.size()) return true;
            for (size_t k = si; k <= s.size(); k++)
                if (ext_match(p, pi, s, k, icase, budget, depth + 1)) return true;
            return false;
        }
        if (si >= s.size()) return false;
        if (c == '?') {
            size_t len = 1;
            unsigned char b = (unsigned char)s[si];
            if (b >= 0xF0) len = 4;
            else if (b >= 0xE0) len = 3;
            else if (b >= 0xC0) len = 2;
            pi++;
            si = std::min(s.size(), si + len);
            continue;
        }
        if (c == '[') {
            size_t q = pi;
            int r = bracket(p, q, (unsigned char)s[si], icase);
            if (r == 1) { pi = q; si++; continue; }
            if (r == 0) return false;
        }
        if (c == '\\' && pi + 1 < p.size()) {
            if (!eq(p[pi + 1], s[si])) return false;
            pi += 2;
            si++;
            continue;
        }
        if (!eq(c, s[si])) return false;
        pi++;
        si++;
    }
}

bool pattern_match(const std::string& p, const std::string& s, bool icase) {
    if (has_ext(p)) {
        long budget = 2000000;
        return ext_match(p, 0, s, 0, icase, budget, 0);
    }
    size_t pi = 0, si = 0, star = std::string::npos, mark = 0;
    auto eq = [&](char a, char b) { return a == b || (icase && tolower((unsigned char)a) == tolower((unsigned char)b)); };
    while (si < s.size()) {
        bool ok = false;
        if (pi < p.size()) {
            char pc = p[pi];
            if (pc == '*') {
                while (pi < p.size() && p[pi] == '*') pi++;
                star = pi;
                mark = si;
                continue;
            }
            if (pc == '?') {
                // One character, not one byte.
                size_t len = 1;
                unsigned char b = (unsigned char)s[si];
                if (b >= 0xF0) len = 4;
                else if (b >= 0xE0) len = 3;
                else if (b >= 0xC0) len = 2;
                pi++;
                si = std::min(s.size(), si + len);
                continue;
            } else if (pc == '[') {
                size_t q = pi;
                int r = bracket(p, q, (unsigned char)s[si], icase);
                if (r == 1) { pi = q; si++; continue; }
                if (r == -1 && s[si] == '[') ok = true;
            } else if (pc == '\\' && pi + 1 < p.size()) {
                if (eq(p[pi + 1], s[si])) { pi += 2; si++; continue; }
            } else if (eq(pc, s[si])) {
                ok = true;
            }
        }
        if (ok) { pi++; si++; continue; }
        if (star == std::string::npos) return false;
        pi = star;
        si = ++mark;
    }
    while (pi < p.size() && p[pi] == '*') pi++;
    return pi == p.size();
}

bool pattern_has_magic(const std::string& p) {
    for (size_t i = 0; i < p.size(); i++) {
        if (p[i] == '\\') { i++; continue; }
        if (p[i] == '*' || p[i] == '?' || (ext_start(p, i) && ext_close(p, i + 1) != std::string::npos)) return true;
        if (p[i] == '[') {
            size_t q = i;
            if (bracket(p, q, 'a', false) >= 0) return true;
        }
    }
    return false;
}

// ─── Lexer ───────────────────────────────────────────────────────────────────

enum class Tok { Word, Op, Newline, End };

struct Token {
    Tok type = Tok::End;
    std::string op;
    Word word;
    int fd = -1;
    int line = 0;
    // The delimiter word of << carries the here-document.
    std::string heredoc;
    bool heredoc_quoted = false;
};

static bool assign_prefix(const std::string& s) {
    // NAME= or NAME+= (array literals).
    if (s.size() < 2 || s.back() != '=') return false;
    std::string name = s.substr(0, s.size() - 1);
    if (!name.empty() && name.back() == '+') name.pop_back();
    return valid_name(name);
}

static void ansi_c(const std::string& s, size_t& i, std::string& out) {
    // s[i] is the first character after $'
    while (i < s.size() && s[i] != '\'') {
        char c = s[i];
        if (c != '\\' || i + 1 >= s.size()) { out += c; i++; continue; }
        char n = s[i + 1];
        i += 2;
        switch (n) {
            case 'n': out += '\n'; break;
            case 't': out += '\t'; break;
            case 'r': out += '\r'; break;
            case 'a': out += '\a'; break;
            case 'b': out += '\b'; break;
            case 'f': out += '\f'; break;
            case 'v': out += '\v'; break;
            case 'e': case 'E': out += '\x1b'; break;
            case '\\': out += '\\'; break;
            case '\'': out += '\''; break;
            case '"': out += '"'; break;
            case '?': out += '?'; break;
            case 'c':
                if (i < s.size()) out += (char)(s[i++] & 0x1f);
                break;
            case 'x': {
                unsigned v = 0;
                int k = 0;
                while (k < 2 && i < s.size() && isxdigit((unsigned char)s[i])) { v = v * 16 + (unsigned)(isdigit((unsigned char)s[i]) ? s[i] - '0' : (tolower(s[i]) - 'a' + 10)); i++; k++; }
                out += (char)v;
                break;
            }
            case 'u': case 'U': {
                unsigned v = 0;
                int k = 0, max = n == 'u' ? 4 : 8;
                while (k < max && i < s.size() && isxdigit((unsigned char)s[i])) { v = v * 16 + (unsigned)(isdigit((unsigned char)s[i]) ? s[i] - '0' : (tolower(s[i]) - 'a' + 10)); i++; k++; }
                utf8_append(out, v);
                break;
            }
            default:
                if (n >= '0' && n <= '7') {
                    unsigned v = (unsigned)(n - '0');
                    int k = 1;
                    while (k < 3 && i < s.size() && s[i] >= '0' && s[i] <= '7') { v = v * 8 + (unsigned)(s[i] - '0'); i++; k++; }
                    out += (char)v;
                } else {
                    out += '\\';
                    out += n;
                }
        }
    }
}

class Lexer {
public:
    explicit Lexer(const std::string& s) : s_(s) {}

    // The whole text as one word (the words inside ${x:-word}); in double
    // quotes, single quotes are plain characters.
    Word whole_word(bool dq) {
        whole_ = true;
        dq_ = dq;
        Token t;
        std::string err;
        word(t, err);
        return t.word;
    }

    std::vector<Token> all(std::string& err) {
        std::vector<Token> out;
        bool want_delim = false, strip = false;
        std::vector<std::pair<size_t, bool>> pending;
        for (;;) {
            Token t;
            if (!next(t, err)) return {};
            if (t.type == Tok::Newline || t.type == Tok::End) {
                for (auto& p : pending) read_heredoc(out[p.first], p.second);
                pending.clear();
            }
            if (want_delim && t.type == Tok::Word) {
                pending.push_back({out.size(), strip});
                want_delim = false;
            }
            if (t.type == Tok::Op && (t.op == "<<" || t.op == "<<-")) {
                want_delim = true;
                strip = t.op == "<<-";
            }
            out.push_back(std::move(t));
            if (out.back().type == Tok::End) break;
        }
        return out;
    }

private:
    void read_heredoc(Token& t, bool strip) {
        std::string delim = t.word.raw();
        t.heredoc_quoted = t.word.any_quoted();
        std::string body;
        while (i_ < s_.size()) {
            size_t nl = s_.find('\n', i_);
            std::string line = s_.substr(i_, nl == std::string::npos ? std::string::npos : nl - i_);
            i_ = nl == std::string::npos ? s_.size() : nl + 1;
            line_++;
            if (strip) {
                size_t st = 0;
                while (st < line.size() && line[st] == '\t') st++;
                line = line.substr(st);
            }
            std::string cmp = line;
            if (!cmp.empty() && cmp.back() == '\r') cmp.pop_back();
            if (cmp == delim) break;
            body += line + "\n";
        }
        t.heredoc = body;
    }

    bool next(Token& t, std::string& err) {
        while (i_ < s_.size()) {
            char c = s_[i_];
            if (c == ' ' || c == '\t' || c == '\r') { i_++; continue; }
            if (c == '\\' && i_ + 1 < s_.size() && s_[i_ + 1] == '\n') { i_ += 2; line_++; continue; }
            if (c == '#') {
                while (i_ < s_.size() && s_[i_] != '\n') i_++;
                continue;
            }
            break;
        }
        t.line = line_;
        if (i_ >= s_.size()) { t.type = Tok::End; return true; }
        char c = s_[i_];
        if (c == '\n') { i_++; line_++; t.type = Tok::Newline; return true; }
        // The regex after =~ is one word, even when it starts with "(".
        if (regex_) return word(t, err);
        if ((c == '<' || c == '>') && !cond_ && i_ + 1 < s_.size() && s_[i_ + 1] == '(') return word(t, err);
        if (cond_ && (c == '<' || c == '>')) {
            t.type = Tok::Word;
            Seg g;
            g.text = std::string(1, c);
            t.word.segs.push_back(g);
            i_++;
            return true;
        }
        // (( arithmetic )) as a command.
        if (!cond_ && c == '(' && i_ + 1 < s_.size() && s_[i_ + 1] == '(') {
            size_t m = match_paren(s_, i_, false);
            if (m != std::string::npos && s_[m - 1] == ')' && match_paren(s_, i_ + 1, false) == m - 1) {
                t.type = Tok::Op;
                t.op = "((";
                Seg g;
                g.text = s_.substr(i_ + 2, m - 1 - (i_ + 2));
                g.quote = '"';
                t.word.segs.push_back(g);
                advance(m + 1);
                return true;
            }
        }
        static const char* ops[] = {"<<<", "<<-", ";;&", "&&", "||", ";;", ";&", "|&", "&>>", "&>", ">>", ">&", "<&", "<<", "<>", ">|",
                                    "|", "&", ";", "(", ")", "<", ">"};
        for (const char* op : ops) {
            size_t n = strlen(op);
            if (s_.compare(i_, n, op) == 0) {
                t.type = Tok::Op;
                t.op = op;
                i_ += n;
                return true;
            }
        }
        // fd prefix: digits immediately followed by > or <.
        if (isdigit((unsigned char)c)) {
            size_t j = i_;
            while (j < s_.size() && isdigit((unsigned char)s_[j])) j++;
            if (j < s_.size() && (s_[j] == '>' || s_[j] == '<') && !cond_) {
                int fd = atoi(s_.substr(i_, j - i_).c_str());
                i_ = j;
                Token op;
                if (!next(op, err)) return false;
                t = op;
                t.fd = fd;
                return true;
            }
        }
        if (!word(t, err)) return false;
        if (t.word.unquoted_plain()) {
            const std::string& w = t.word.segs[0].text;
            if (w == "[[" && !cond_) cond_ = true;
            else if (w == "]]") cond_ = false;
            else if (w == "=~" && cond_) regex_ = true;
        }
        return true;
    }

    // Moves on to `to`, counting the lines it passes ($( ), ${ }, `...`).
    void advance(size_t to) {
        for (size_t k = i_; k < to && k < s_.size(); k++)
            if (s_[k] == '\n') line_++;
        i_ = to;
    }

    // The old "$[expr]" form of arithmetic: kept as "$((expr))".
    bool old_arith(std::string& out) {
        if (i_ + 1 >= s_.size() || s_[i_ + 1] != '[') return false;
        int depth = 0;
        for (size_t e = i_ + 1; e < s_.size(); e++) {
            if (s_[e] == '[') depth++;
            else if (s_[e] == ']' && --depth == 0) {
                out += "$((" + s_.substr(i_ + 2, e - i_ - 2) + "))";
                i_ = e + 1;
                return true;
            } else if (s_[e] == '\n') return false;
        }
        return false;
    }

    bool word_break(char c, int depth) const {
        if (whole_) return false;
        if (regex_) return depth == 0 && (c == ' ' || c == '\t' || c == '\n' || c == '\r');
        return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == ';' || c == '&' || c == '|' || c == '(' || c == ')' || c == '<' || c == '>';
    }

    bool word(Token& t, std::string& err) {
        t.type = Tok::Word;
        Word& w = t.word;
        Seg cur;
        int depth = 0;   // parentheses inside a =~ regex
        auto flush = [&]() {
            if (!cur.text.empty()) { w.segs.push_back(cur); cur = Seg(); }
        };
        while (i_ < s_.size()) {
            char c = s_[i_];
            if (c == '(' && w.segs.empty() && !regex_ && assign_prefix(cur.text)) {
                size_t m = match_paren(s_, i_, true);
                if (m == std::string::npos) { err = "unterminated array"; return false; }
                Lexer sub(s_.substr(i_ + 1, m - i_ - 1));
                std::string e2;
                auto toks = sub.all(e2);
                if (!e2.empty()) { err = e2; return false; }
                for (auto& tk : toks)
                    if (tk.type == Tok::Word) w.items.push_back(tk.word);
                w.is_array = true;
                advance(m + 1);
                break;
            }
            if ((c == '<' || c == '>') && !regex_ && !whole_ && !dq_ && i_ + 1 < s_.size() && s_[i_ + 1] == '(' &&
                (cur.text.empty() || !cond_)) {
                size_t m = match_paren(s_, i_ + 1, true);
                if (m == std::string::npos) { err = std::string("unterminated ") + c + "("; return false; }
                flush();
                Seg ps;
                ps.quote = c;
                ps.text = s_.substr(i_ + 2, m - i_ - 2);
                w.segs.push_back(ps);
                advance(m + 1);
                continue;
            }
            if (c == '(' && !regex_ && !whole_ && !cur.text.empty() && strchr("?*+@!", cur.text.back()) &&
                (cur.text.size() < 2 || cur.text[cur.text.size() - 2] != '\\')) {
                // An extglob group: @(a|b) and friends.
                size_t m = ext_close(s_, i_);
                if (m != std::string::npos && s_.find('\n', i_) > m) {
                    cur.text += s_.substr(i_, m - i_ + 1);
                    advance(m + 1);
                    continue;
                }
            }
            if (regex_) {
                if (c == '(') depth++;
                else if (c == ')' && depth > 0) depth--;
            }
            if (word_break(c, depth)) break;
            if (c == '\\' && dq_ && (i_ + 1 >= s_.size() || !strchr("$`\"\\", s_[i_ + 1]))) {
                cur.text += c;
                i_++;
                continue;
            }
            if (c == '\'' && dq_) {
                cur.text += c;
                i_++;
                continue;
            }
            if (c == '\\') {
                if (i_ + 1 < s_.size()) {
                    if (s_[i_ + 1] == '\n') { i_ += 2; line_++; continue; }
                    flush();
                    Seg lit;
                    lit.text = std::string(1, s_[i_ + 1]);
                    lit.literal = true;
                    lit.quote = '\\';
                    w.segs.push_back(lit);
                    i_ += 2;
                } else {
                    i_++;
                }
                continue;
            }
            if (c == '\'') {
                size_t end = s_.find('\'', i_ + 1);
                if (end == std::string::npos) { err = "unterminated single quote"; return false; }
                flush();
                Seg lit;
                lit.text = s_.substr(i_ + 1, end - i_ - 1);
                lit.literal = true;
                lit.quote = '\'';
                w.segs.push_back(lit);
                for (size_t k = i_; k < end; k++) if (s_[k] == '\n') line_++;
                i_ = end + 1;
                continue;
            }
            if (c == '$' && i_ + 1 < s_.size() && s_[i_ + 1] == '\'') {
                flush();
                size_t j = i_ + 2;
                Seg lit;
                ansi_c(s_, j, lit.text);
                if (j >= s_.size()) { err = "unterminated $'"; return false; }
                lit.literal = true;
                lit.quote = '\'';
                w.segs.push_back(lit);
                advance(j + 1);
                continue;
            }
            if (c == '$' && i_ + 1 < s_.size() && s_[i_ + 1] == '"') { i_++; continue; }
            if (c == '"') {
                flush();
                i_++;
                Seg dq;
                dq.quote = '"';
                bool closed = false;
                while (i_ < s_.size()) {
                    char d = s_[i_];
                    if (d == '"') { closed = true; i_++; break; }
                    if (d == '\n') line_++;
                    if (d == '\\' && i_ + 1 < s_.size() && strchr("$`\"\\\n", s_[i_ + 1])) {
                        if (s_[i_ + 1] != '\n') {
                            if (!dq.text.empty()) { w.segs.push_back(dq); dq = Seg(); dq.quote = '"'; }
                            Seg lit;
                            lit.text = std::string(1, s_[i_ + 1]);
                            lit.literal = true;
                            lit.quote = '"';
                            w.segs.push_back(lit);
                        }
                        i_ += 2;
                        continue;
                    }
                    if (d == '$' && i_ + 1 < s_.size() && s_[i_ + 1] == '(') {
                        size_t m = match_paren(s_, i_ + 1, !(i_ + 2 < s_.size() && s_[i_ + 2] == '('));
                        if (m == std::string::npos) { err = "unterminated $("; return false; }
                        dq.text += s_.substr(i_, m - i_ + 1);
                        advance(m + 1);
                        continue;
                    }
                    if (d == '$' && old_arith(dq.text)) continue;
                    if (d == '$' && i_ + 1 < s_.size() && s_[i_ + 1] == '{') {
                        size_t m = match_brace(s_, i_ + 1);
                        if (m == std::string::npos) { err = "unterminated ${"; return false; }
                        dq.text += s_.substr(i_, m - i_ + 1);
                        advance(m + 1);
                        continue;
                    }
                    if (d == '`') {
                        std::string inner;
                        size_t e = i_ + 1;
                        while (e < s_.size() && s_[e] != '`') {
                            if (s_[e] == '\\' && e + 1 < s_.size() && strchr("`$\\", s_[e + 1])) { inner += s_[e + 1]; e += 2; continue; }
                            inner += s_[e++];
                        }
                        if (e >= s_.size()) { err = "unterminated backquote"; return false; }
                        dq.text += "$(" + inner + ")";
                        advance(e + 1);
                        continue;
                    }
                    dq.text += d;
                    i_++;
                }
                if (!closed) { err = "unterminated double quote"; return false; }
                w.segs.push_back(dq);
                continue;
            }
            if (c == '$' && i_ + 1 < s_.size() && s_[i_ + 1] == '(') {
                size_t m = match_paren(s_, i_ + 1, !(i_ + 2 < s_.size() && s_[i_ + 2] == '('));
                if (m == std::string::npos) { err = "unterminated $("; return false; }
                cur.text += s_.substr(i_, m - i_ + 1);
                advance(m + 1);
                continue;
            }
            if (c == '`') {
                std::string inner;
                size_t e = i_ + 1;
                while (e < s_.size() && s_[e] != '`') {
                    if (s_[e] == '\\' && e + 1 < s_.size() && strchr("`$\\", s_[e + 1])) { inner += s_[e + 1]; e += 2; continue; }
                    inner += s_[e++];
                }
                if (e >= s_.size()) { err = "unterminated backquote"; return false; }
                cur.text += "$(" + inner + ")";
                advance(e + 1);
                continue;
            }
            if (c == '$' && old_arith(cur.text)) continue;
            if (c == '$' && i_ + 1 < s_.size() && s_[i_ + 1] == '{') {
                size_t end = match_brace(s_, i_ + 1);
                if (end == std::string::npos) { err = "unterminated ${"; return false; }
                cur.text += s_.substr(i_, end - i_ + 1);
                advance(end + 1);
                continue;
            }
            cur.text += c;
            i_++;
        }
        flush();
        regex_ = false;
        return true;
    }

    const std::string s_;
    size_t i_ = 0;
    int line_ = 1;
    bool cond_ = false;    // inside [[ ]]: < and > are words
    bool regex_ = false;   // the word after =~
    bool whole_ = false;   // whole_word()
    bool dq_ = false;
};

Word lex_word(const std::string& text, bool dq) {
    Lexer lx(text);
    return lx.whole_word(dq);
}

// ─── Parser ──────────────────────────────────────────────────────────────────

class Parser {
public:
    explicit Parser(std::vector<Token> toks) : t_(std::move(toks)) {}

    NodeP parse(std::string& err) {
        NodeP n = list({});
        if (!err_.empty()) { err = err_; return nullptr; }
        skip_newlines();
        if (peek().type != Tok::End) {
            err = "syntax error near unexpected token '" + tok_text(peek()) + "'";
            return nullptr;
        }
        return n;
    }

private:
    static std::string tok_text(const Token& t) {
        if (t.type == Tok::Op) return t.op;
        if (t.type == Tok::Word) return t.word.raw();
        if (t.type == Tok::Newline) return "newline";
        return "end of input";
    }
    const Token& peek(size_t k = 0) const { return t_[std::min(p_ + k, t_.size() - 1)]; }
    void skip_newlines() {
        while (peek().type == Tok::Newline) p_++;
    }
    static bool is_kw(const Token& t, const char* kw) {
        return t.type == Tok::Word && t.word.unquoted_plain() && t.word.segs[0].text == kw;
    }
    static bool is_op(const Token& t, const char* op) { return t.type == Tok::Op && t.op == op; }
    bool at_terminator(const std::vector<const char*>& terms) const {
        const Token& t = peek();
        if (t.type == Tok::End) return true;
        if (t.type == Tok::Op && (t.op == ")" || t.op == ";;" || t.op == ";&" || t.op == ";;&")) return true;
        for (auto* k : terms)
            if (is_kw(t, k)) return true;
        return false;
    }
    void fail(const std::string& m) {
        if (err_.empty()) err_ = m;
    }
    // Nesting depth, so a deeply nested script fails to parse instead of
    // running out of stack.
    static constexpr int kMaxNest = 150;
    int nest_ = 0;
    struct Nest {
        int& n;
        explicit Nest(int& v) : n(v) { n++; }
        ~Nest() { n--; }
    };

    NodeP list(const std::vector<const char*>& terms) {
        auto n = std::make_unique<Node>(Node::List);
        skip_newlines();
        while (!at_terminator(terms) && err_.empty()) {
            NodeP a = and_or(terms);
            if (!a) break;
            n->kids.push_back(std::move(a));
            n->bg.push_back(false);
            const Token& t = peek();
            if (t.type == Tok::Op && (t.op == ";" || t.op == "&")) {
                n->bg.back() = t.op == "&";
                p_++;
            } else if (t.type == Tok::Newline) {
                p_++;
            } else if (!at_terminator(terms)) {
                fail("syntax error near unexpected token '" + tok_text(t) + "'");
                break;
            }
            skip_newlines();
        }
        return n;
    }

    NodeP and_or(const std::vector<const char*>& terms) {
        NodeP first = pipeline(terms);
        if (!first) return nullptr;
        auto n = std::make_unique<Node>(Node::AndOr);
        n->kids.push_back(std::move(first));
        while (peek().type == Tok::Op && (peek().op == "&&" || peek().op == "||")) {
            n->ops.push_back(peek().op);
            p_++;
            skip_newlines();
            NodeP next = pipeline(terms);
            if (!next) { fail("expected a command after " + n->ops.back()); return nullptr; }
            n->kids.push_back(std::move(next));
        }
        return n;
    }

    NodeP pipeline(const std::vector<const char*>& terms) {
        auto n = std::make_unique<Node>(Node::Pipeline);
        n->line = peek().line;
        if (is_kw(peek(), "time")) {
            n->timed = true;
            p_++;
            if (is_kw(peek(), "-p")) p_++;
        }
        while (is_kw(peek(), "!")) { n->negate = !n->negate; p_++; }
        NodeP c = command(terms);
        if (!c) return nullptr;
        n->kids.push_back(std::move(c));
        while (peek().type == Tok::Op && (peek().op == "|" || peek().op == "|&")) {
            if (peek().op == "|&") {
                Redir r;
                r.fd = 2;
                r.dup = 1;
                r.op = ">&";
                n->kids.back()->redirs.push_back(r);
            }
            p_++;
            skip_newlines();
            NodeP next = command(terms);
            if (!next) { fail("expected a command after |"); return nullptr; }
            n->kids.push_back(std::move(next));
        }
        return n;
    }

    bool expect_kw(const char* kw) {
        skip_newlines();
        if (!is_kw(peek(), kw)) {
            fail(std::string("syntax error: expected '") + kw + "' near '" + tok_text(peek()) + "'");
            return false;
        }
        p_++;
        return true;
    }

    static bool func_name_ok(const std::string& s) {
        if (s.empty()) return false;
        for (char c : s)
            if (!(isalnum((unsigned char)c) || c == '_' || c == '-' || c == '.' || c == ':' || c == '@' || c == '+')) return false;
        return !isdigit((unsigned char)s[0]);
    }

    NodeP command(const std::vector<const char*>& terms) {
        Nest nest(nest_);
        if (nest_ > kMaxNest) { fail("syntax error: commands nested too deeply"); return nullptr; }
        const Token& t = peek();
        if (t.type == Tok::Op && t.op == "((") {
            auto n = std::make_unique<Node>(Node::Arith);
            n->line = t.line;
            n->text = t.word.raw();
            p_++;
            parse_redirs(*n);
            return n;
        }
        if (is_kw(t, "[[")) return cond_clause();
        if (is_kw(t, "case")) return case_clause();
        if (is_kw(t, "function")) return function_def(true);
        if (is_kw(t, "if")) return if_clause();
        if (is_kw(t, "for") || is_kw(t, "select")) return for_clause();
        if (is_kw(t, "while") || is_kw(t, "until")) return while_clause();
        if (is_kw(t, "{")) {
            p_++;
            auto g = std::make_unique<Node>(Node::Group);
            g->kids.push_back(list({"}"}));
            if (!expect_kw("}")) return nullptr;
            parse_redirs(*g);
            return g;
        }
        if (t.type == Tok::Op && t.op == "(") {
            p_++;
            auto g = std::make_unique<Node>(Node::Group);
            g->negate = true;   // a subshell
            g->kids.push_back(list({}));
            if (!is_op(peek(), ")")) { fail("syntax error: expected ')'"); return nullptr; }
            p_++;
            parse_redirs(*g);
            return g;
        }
        if (t.type == Tok::Word && t.word.unquoted_plain() && is_op(peek(1), "(") && is_op(peek(2), ")") &&
            func_name_ok(t.word.segs[0].text))
            return function_def(false);
        (void)terms;
        return simple();
    }

    NodeP function_def(bool keyword) {
        std::string name;
        if (keyword) {
            p_++;
            if (peek().type != Tok::Word) { fail("syntax error: expected a function name"); return nullptr; }
            name = peek().word.raw();
            p_++;
            if (is_op(peek(), "(") && is_op(peek(1), ")")) p_ += 2;
        } else {
            name = peek().word.raw();
            p_ += 3;
        }
        skip_newlines();
        NodeP b = command({});
        if (!b) { fail("syntax error: missing function body for " + name); return nullptr; }
        if (b->kind == Node::Simple) { fail("syntax error: the body of " + name + " must be { ... }"); return nullptr; }
        auto f = std::make_unique<Node>(Node::Func);
        f->var = name;
        f->body = std::shared_ptr<Node>(b.release());
        return f;
    }

    bool parse_redir(Node& n) {
        const Token& t = peek();
        if (t.type != Tok::Op) return false;
        const std::string op = t.op;
        static const char* rops[] = {">", ">|", ">>", "<", ">&", "<&", "&>", "&>>", "<<", "<<-", "<<<", "<>"};
        bool is_r = false;
        for (auto* r : rops)
            if (op == r) is_r = true;
        if (!is_r) return false;
        Redir r;
        r.op = op == "<<-" ? "<<" : op == "<>" ? "<" : op == ">|" ? ">" : op;
        r.clobber = op == ">|";
        r.fd = t.fd >= 0 ? t.fd : (op[0] == '<' ? 0 : 1);
        p_++;
        if (peek().type != Tok::Word) { fail("syntax error: expected a file name after " + op); return true; }
        const Token& w = peek();
        if (op == ">&" || op == "<&") {
            std::string target = w.word.raw();
            if (!target.empty() && std::all_of(target.begin(), target.end(), ::isdigit)) r.dup = atoi(target.c_str());
            else if (target == "-") r.close = true;
            else if (op == ">&") { r.op = "&>"; r.target = w.word; }
            else r.target = w.word;
        } else if (r.op == "<<") {
            r.body = w.heredoc;
            r.expand = !w.heredoc_quoted;
            r.target = w.word;
        } else {
            r.target = w.word;
        }
        p_++;
        n.redirs.push_back(r);
        return true;
    }

    void parse_redirs(Node& n) {
        while (parse_redir(n)) {}
    }

    // NAME=v, NAME+=v, NAME[sub]=v at the start of a simple command.
    static bool parse_assign(const Word& w, Assign& a) {
        if (w.segs.empty() || w.segs[0].quote != 0 || w.segs[0].literal) return false;
        const std::string& s = w.segs[0].text;
        size_t i = 0;
        if (i >= s.size() || !(isalpha((unsigned char)s[i]) || s[i] == '_')) return false;
        while (i < s.size() && (isalnum((unsigned char)s[i]) || s[i] == '_')) i++;
        a.name = s.substr(0, i);
        size_t seg = 0;
        std::string rest = s.substr(i);
        if (!rest.empty() && rest[0] == '[') {
            // The subscript may span quoted segments: a["key"]=v
            std::string sub;
            std::string text = rest.substr(1);
            for (;;) {
                size_t close = std::string::npos;
                if (seg == 0 || (w.segs[seg].quote == 0 && !w.segs[seg].literal)) close = text.find(']');
                if (close != std::string::npos) {
                    sub += text.substr(0, close);
                    rest = text.substr(close + 1);
                    break;
                }
                sub += text;
                if (++seg >= w.segs.size()) return false;
                text = w.segs[seg].text;
            }
            a.sub = sub;
            a.has_sub = true;
        }
        if (starts_with(rest, "+=")) { a.append = true; rest = rest.substr(2); }
        else if (starts_with(rest, "=")) rest = rest.substr(1);
        else return false;
        a.value = Word();
        Seg first = w.segs[seg];
        first.text = rest;
        if (!rest.empty() || w.segs.size() == seg + 1) a.value.segs.push_back(first);
        for (size_t k = seg + 1; k < w.segs.size(); k++) a.value.segs.push_back(w.segs[k]);
        a.value.is_array = w.is_array;
        a.value.items = w.items;
        return true;
    }

    NodeP simple() {
        auto n = std::make_unique<Node>(Node::Simple);
        n->line = peek().line;
        static const char* reserved[] = {"then", "else", "elif", "fi", "do", "done", "esac", "}", "in", "]]"};
        for (;;) {
            const Token& t = peek();
            if (t.type == Tok::Word) {
                if (n->words.empty()) {
                    Assign a;
                    if (parse_assign(t.word, a)) {
                        n->assigns.push_back(a);
                        p_++;
                        continue;
                    }
                    for (auto* r : reserved)
                        if (is_kw(t, r)) {
                            fail("syntax error near unexpected token '" + std::string(r) + "'");
                            return nullptr;
                        }
                }
                if (t.word.is_array && n->words.empty()) {
                    fail("syntax error near unexpected token '('");
                    return nullptr;
                }
                n->words.push_back(t.word);
                p_++;
                continue;
            }
            if (parse_redir(*n)) continue;
            break;
        }
        if (n->words.empty() && n->assigns.empty() && n->redirs.empty()) {
            fail("syntax error near unexpected token '" + tok_text(peek()) + "'");
            return nullptr;
        }
        return n;
    }

    NodeP if_clause() {
        p_++;  // if
        auto n = std::make_unique<Node>(Node::If);
        n->kids.push_back(list({"then"}));
        if (!expect_kw("then")) return nullptr;
        n->kids.push_back(list({"elif", "else", "fi"}));
        for (;;) {
            skip_newlines();
            if (is_kw(peek(), "elif")) {
                p_++;
                n->kids.push_back(list({"then"}));
                if (!expect_kw("then")) return nullptr;
                n->kids.push_back(list({"elif", "else", "fi"}));
                continue;
            }
            if (is_kw(peek(), "else")) {
                p_++;
                n->has_else = true;
                n->kids.push_back(list({"fi"}));
            }
            break;
        }
        if (!expect_kw("fi")) return nullptr;
        parse_redirs(*n);
        return n;
    }

    static std::vector<std::string> split_arith_for(const std::string& s) {
        std::vector<std::string> parts(1);
        int depth = 0;
        for (char c : s) {
            if (c == '(') depth++;
            if (c == ')') depth--;
            if (c == ';' && depth == 0) { parts.emplace_back(); continue; }
            parts.back() += c;
        }
        return parts;
    }

    NodeP for_clause() {
        bool select = is_kw(peek(), "select");
        p_++;  // for
        auto n = std::make_unique<Node>(Node::For);
        if (select) n->text = "select";
        if (peek().type == Tok::Op && peek().op == "((") {
            auto parts = split_arith_for(peek().word.raw());
            if (parts.size() != 3) { fail("syntax error in for (( ; ; ))"); return nullptr; }
            n->arith_for = true;
            n->a_init = parts[0];
            n->a_cond = parts[1];
            n->a_step = parts[2];
            p_++;
        } else {
            if (peek().type != Tok::Word || !valid_name(peek().word.raw())) { fail("syntax error: expected a variable name after 'for'"); return nullptr; }
            n->var = peek().word.raw();
            p_++;
            skip_newlines();
            if (is_kw(peek(), "in")) {
                n->has_in = true;
                p_++;
                while (peek().type == Tok::Word) {
                    n->items.push_back(peek().word);
                    p_++;
                }
            }
        }
        if (peek().type == Tok::Op && peek().op == ";") p_++;
        skip_newlines();
        if (is_kw(peek(), "{")) {
            p_++;
            n->kids.push_back(list({"}"}));
            if (!expect_kw("}")) return nullptr;
        } else {
            if (!expect_kw("do")) return nullptr;
            n->kids.push_back(list({"done"}));
            if (!expect_kw("done")) return nullptr;
        }
        parse_redirs(*n);
        return n;
    }

    NodeP while_clause() {
        auto n = std::make_unique<Node>(Node::While);
        n->until = is_kw(peek(), "until");
        p_++;
        n->kids.push_back(list({"do"}));
        if (!expect_kw("do")) return nullptr;
        n->kids.push_back(list({"done"}));
        if (!expect_kw("done")) return nullptr;
        parse_redirs(*n);
        return n;
    }

    NodeP case_clause() {
        p_++;  // case
        auto n = std::make_unique<Node>(Node::Case);
        if (peek().type != Tok::Word) { fail("syntax error: expected a word after 'case'"); return nullptr; }
        n->words.push_back(peek().word);
        p_++;
        skip_newlines();
        if (!is_kw(peek(), "in")) { fail("syntax error: expected 'in' after 'case WORD'"); return nullptr; }
        p_++;
        skip_newlines();
        while (!is_kw(peek(), "esac")) {
            if (peek().type == Tok::End) { fail("syntax error: expected 'esac'"); return nullptr; }
            if (is_op(peek(), "(")) p_++;
            std::vector<Word> pats;
            for (;;) {
                if (peek().type != Tok::Word) { fail("syntax error near '" + tok_text(peek()) + "' in case pattern"); return nullptr; }
                pats.push_back(peek().word);
                p_++;
                if (is_op(peek(), "|")) { p_++; continue; }
                break;
            }
            if (!is_op(peek(), ")")) { fail("syntax error: expected ')' after a case pattern"); return nullptr; }
            p_++;
            NodeP body = list({"esac"});
            if (!err_.empty()) return nullptr;
            std::string term = ";;";
            if (peek().type == Tok::Op && (peek().op == ";;" || peek().op == ";&" || peek().op == ";;&")) {
                term = peek().op;
                p_++;
            } else if (!is_kw(peek(), "esac")) {
                fail("syntax error near '" + tok_text(peek()) + "' in case");
                return nullptr;
            }
            n->pats.push_back(pats);
            n->kids.push_back(std::move(body));
            n->ops.push_back(term);
            skip_newlines();
        }
        p_++;  // esac
        parse_redirs(*n);
        return n;
    }

    // ─── [[ ]] ───

    static bool unary_op(const std::string& s) {
        static const char* u[] = {"-e", "-f", "-d", "-s", "-r", "-w", "-x", "-L", "-h", "-n", "-z", "-v", "-a", "-b",
                                  "-c", "-p", "-S", "-t", "-g", "-u", "-k", "-O", "-G", "-N", "-o", "-R"};
        for (auto* x : u)
            if (s == x) return true;
        return false;
    }
    static bool binary_op(const std::string& s) {
        static const char* b[] = {"==", "=", "!=", "=~", "<", ">", "-eq", "-ne", "-lt", "-le", "-gt", "-ge", "-nt", "-ot", "-ef"};
        for (auto* x : b)
            if (s == x) return true;
        return false;
    }

    NodeP cond_clause() {
        p_++;  // [[
        auto n = std::make_unique<Node>(Node::Cond);
        n->cond = cond_or();
        if (!n->cond) return nullptr;
        skip_newlines();
        if (!is_kw(peek(), "]]")) { fail("syntax error: expected ']]' near '" + tok_text(peek()) + "'"); return nullptr; }
        p_++;
        parse_redirs(*n);
        return n;
    }
    std::unique_ptr<CondE> cond_or() {
        auto l = cond_and();
        while (l && is_op(peek(), "||")) {
            p_++;
            skip_newlines();
            auto e = std::make_unique<CondE>();
            e->kind = CondE::Or;
            e->l = std::move(l);
            e->r = cond_and();
            if (!e->r) return nullptr;
            l = std::move(e);
        }
        return l;
    }
    std::unique_ptr<CondE> cond_and() {
        auto l = cond_not();
        while (l && is_op(peek(), "&&")) {
            p_++;
            skip_newlines();
            auto e = std::make_unique<CondE>();
            e->kind = CondE::And;
            e->l = std::move(l);
            e->r = cond_not();
            if (!e->r) return nullptr;
            l = std::move(e);
        }
        return l;
    }
    std::unique_ptr<CondE> cond_not() {
        Nest nest(nest_);
        if (nest_ > kMaxNest) { fail("syntax error: [[ ]] nested too deeply"); return nullptr; }
        skip_newlines();
        if (is_kw(peek(), "!")) {
            p_++;
            auto e = std::make_unique<CondE>();
            e->kind = CondE::Not;
            e->l = cond_not();
            if (!e->l) return nullptr;
            return e;
        }
        return cond_primary();
    }
    std::unique_ptr<CondE> cond_primary() {
        skip_newlines();
        if (is_op(peek(), "(")) {
            p_++;
            auto e = cond_or();
            skip_newlines();
            if (!is_op(peek(), ")")) { fail("syntax error: expected ')' in [[ ]]"); return nullptr; }
            p_++;
            return e;
        }
        if (peek().type != Tok::Word || is_kw(peek(), "]]")) {
            fail("syntax error near '" + tok_text(peek()) + "' in [[ ]]");
            return nullptr;
        }
        auto e = std::make_unique<CondE>();
        const Token& a = peek();
        if (a.word.unquoted_plain() && unary_op(a.word.segs[0].text) && peek(1).type == Tok::Word && !is_kw(peek(1), "]]") &&
            !(peek(1).word.unquoted_plain() && binary_op(peek(1).word.segs[0].text))) {
            e->kind = CondE::Unary;
            e->op = a.word.segs[0].text;
            e->a = peek(1).word;
            p_ += 2;
            return e;
        }
        e->a = a.word;
        p_++;
        if (peek().type == Tok::Word && peek().word.unquoted_plain() && binary_op(peek().word.segs[0].text)) {
            e->kind = CondE::Binary;
            e->op = peek().word.segs[0].text;
            p_++;
            if (peek().type != Tok::Word) { fail("syntax error: expected an operand after " + e->op); return nullptr; }
            e->b = peek().word;
            p_++;
            return e;
        }
        e->kind = CondE::Word1;
        return e;
    }

    std::vector<Token> t_;
    size_t p_ = 0;
    std::string err_;
};

std::shared_ptr<Node> parse_script(const std::string& script, std::string& err) {
    err.clear();
    Lexer lx(script);
    std::vector<Token> toks = lx.all(err);
    if (!err.empty()) return nullptr;
    Parser ps(std::move(toks));
    NodeP n = ps.parse(err);
    if (!n) return nullptr;
    return std::shared_ptr<Node>(n.release());
}

// ─── Analysis (for permissions) ──────────────────────────────────────────────

namespace {

struct Analyzer {
    Analysis& a;
    std::string cwd;
    int depth = 0;

    // Expansion without running anything: variables and $(...) stay literal.
    static std::string flat(const Word& w) {
        std::string s;
        for (auto& g : w.segs) s += g.text;
        return s;
    }

    void words_nested(const std::vector<Word>& ws) {
        for (auto& w : ws) word_nested(w);
    }
    void word_nested(const Word& w) {
        for (auto& g : w.segs)
            if (g.quote == '<' || g.quote == '>') script(g.text);
            else if (!g.literal) nested(g.text);
        for (auto& it : w.items) word_nested(it);
    }

    void script(const std::string& text) {
        if (depth > 8) return;
        std::string err;
        auto sub = parse_script(text, err);
        if (!sub) return;
        depth++;
        walk(sub.get());
        depth--;
    }

    void cond(CondE* e) {
        if (!e) return;
        word_nested(e->a);
        word_nested(e->b);
        cond(e->l.get());
        cond(e->r.get());
    }

    void redirs(Node* n) {
        for (auto& r : n->redirs) {
            if (r.dup >= 0 || r.close || r.op == "<" || r.op == "<<" || r.op == "<<<") {
                if (r.op == "<<" && r.expand) nested(r.body);
                continue;
            }
            std::string t = flat(r.target);
            if (t != "/dev/null" && t != "/dev/stderr" && t != "/dev/stdout") a.write_paths.push_back(vfs::normalize(cwd, t));
        }
    }

    void walk(Node* n) {
        if (!n) return;
        redirs(n);
        if (n->kind == Node::Simple) {
            std::vector<std::string> argv;
            for (auto& w : n->words) argv.push_back(flat(w));
            words_nested(n->words);
            for (auto& as : n->assigns) word_nested(as.value);
            if (argv.empty()) return;
            a.commands.push_back(join(argv, " "));
            // Look through wrappers: timeout 5 rm x, env A=1 cp a b, command rm x…
            size_t off = 0;
            for (int guard = 0; guard < 4 && !argv.empty(); guard++) {
                const std::string& w = argv[0];
                size_t skip = 0;
                if (w == "command" || w == "builtin" || w == "exec" || w == "nohup" || w == "time" || w == "sudo" || w == "nice") skip = 1;
                else if (w == "env") {
                    skip = 1;
                    while (skip < argv.size() && (argv[skip].find('=') != std::string::npos || argv[skip][0] == '-')) skip++;
                } else if (w == "timeout") {
                    skip = 1;
                    while (skip < argv.size() && argv[skip][0] == '-') skip++;
                    skip++;
                } else if (w == "sshpass") {
                    // sshpass [-p PASS | -f FILE | -e[VAR]] [-P PROMPT] [-v] COMMAND...
                    a.network = true;
                    skip = 1;
                    while (skip < argv.size() && argv[skip].size() > 1 && argv[skip][0] == '-') {
                        const std::string& o = argv[skip];
                        skip += (o == "-p" || o == "-f" || o == "-P" || o == "-d") ? 2 : 1;
                    }
                }
                if (!skip) break;
                skip = std::min(skip, argv.size());
                off += skip;
                argv.erase(argv.begin(), argv.begin() + (long)skip);
            }
            if (argv.empty()) return;
            const std::string& c = argv[0];
            if (c == "cd" && argv.size() > 1) cwd = vfs::normalize(cwd, argv[1]);
            static const char* net[] = {"curl", "wget", "nc", "netcat", "ping", "tcping", "serve", "httpd", "ftpd", "ssh", "scp", "sftp", "ssh-keyscan", "ssh-copy-id", "sshpass", "node", "qjs", "python", "python3", "pip", "pip3"};
            for (auto* x : net)
                if (c == x) a.network = true;
            if (c == "eval") {
                std::vector<std::string> rest(argv.begin() + 1, argv.end());
                script(join(rest, " "));
            }
            if (c == "sh" || c == "bash") {
                for (size_t i = 1; i + 1 < argv.size(); i++)
                    if (argv[i] == "-c") {
                        // The script is the (quoted) next word.
                        if (off + i + 1 < n->words.size()) script(flat(n->words[off + i + 1]));
                        break;
                    }
            }
            auto operands = [&](size_t from) {
                std::vector<std::string> v;
                bool end_opts = false;
                for (size_t i = from; i < argv.size(); i++) {
                    if (!end_opts && argv[i] == "--") { end_opts = true; continue; }
                    if (!end_opts && !argv[i].empty() && argv[i][0] == '-') continue;
                    v.push_back(argv[i]);
                }
                return v;
            };
            auto add = [&](const std::string& p) { a.write_paths.push_back(vfs::normalize(cwd, p)); };
            if (c == "rm" || c == "rmdir" || c == "mkdir" || c == "touch" || c == "truncate" || c == "shred") {
                for (auto& p : operands(1)) add(p);
            } else if (c == "mv") {
                for (auto& p : operands(1)) add(p);
            } else if (c == "cp" || c == "ln" || c == "install") {
                auto ops = operands(1);
                if (!ops.empty()) add(ops.back());
            } else if (c == "tee") {
                for (auto& p : operands(1)) add(p);
            } else if (c == "sed") {
                // -i, -ni, -i.bak, --in-place[=SUF]; -e/-f/-l take a value, and
                // with -e or -f every operand is a file.
                bool inplace = false, script_opt = false, end_opts = false;
                std::vector<std::string> ops;
                for (size_t i = 1; i < argv.size(); i++) {
                    const std::string& x = argv[i];
                    if (end_opts || x.size() < 2 || x[0] != '-') {
                        ops.push_back(x);
                        continue;
                    }
                    if (x == "--") {
                        end_opts = true;
                    } else if (starts_with(x, "--")) {
                        if (starts_with(x, "--in-place")) inplace = true;
                        bool takes = starts_with(x, "--expression") || starts_with(x, "--file") || starts_with(x, "--line-length");
                        if (starts_with(x, "--expression") || starts_with(x, "--file")) script_opt = true;
                        if (takes && x.find('=') == std::string::npos) i++;
                    } else {
                        for (size_t k = 1; k < x.size(); k++) {
                            if (x[k] == 'i') {
                                inplace = true;
                                break;
                            }
                            if (x[k] == 'e' || x[k] == 'f' || x[k] == 'l') {
                                if (x[k] != 'l') script_opt = true;
                                if (k + 1 == x.size()) i++;
                                break;
                            }
                        }
                    }
                }
                if (inplace)
                    for (size_t i = script_opt ? 0 : 1; i < ops.size(); i++) add(ops[i]);
            } else if (c == "perl") {
                bool inplace = false;
                for (auto& x : argv)
                    if (starts_with(x, "-i") || x == "--in-place") inplace = true;
                if (inplace) {
                    auto ops = operands(1);
                    for (size_t i = 1; i < ops.size(); i++) add(ops[i]);
                }
            } else if (c == "unzip" || c == "tar" || c == "7z") {
                bool listing = false;
                std::string dest;
                for (size_t i = 1; i < argv.size(); i++) {
                    if ((argv[i] == "-d" || argv[i] == "-C" || argv[i] == "--directory") && i + 1 < argv.size()) dest = argv[i + 1];
                    if (argv[i] == "-l" || argv[i] == "-t" || argv[i] == "--list" || (c == "tar" && argv[i][0] != '-' && i == 1 && argv[i].find('t') != std::string::npos)) listing = true;
                    if (c == "tar" && (argv[i] == "-c" || (argv[i][0] != '/' && i == 1 && argv[i].find('c') != std::string::npos))) {
                        for (size_t k = 1; k + 1 < argv.size(); k++)
                            if (argv[k] == "-f" || (argv[k][0] == '-' && argv[k].back() == 'f') || (k == 1 && argv[k].back() == 'f')) add(argv[k + 1]);
                        listing = true;
                    }
                }
                if (!listing) add((dest.empty() ? cwd : vfs::normalize(cwd, dest)) + "/*");
            } else if (c == "zip" || c == "gzip" || c == "gunzip" || c == "xz" || c == "unxz" || c == "zstd" || c == "unzstd" ||
                       c == "bzip2" || c == "bunzip2" || c == "dd" || c == "split" || c == "patch" || c == "mktemp") {
                for (auto& p : operands(1)) add(p.find('=') != std::string::npos ? p.substr(p.find('=') + 1) : p);
                if (c == "patch" || c == "mktemp") add(cwd + "/*");
            } else if (c == "curl") {
                // -o FILE, -D FILE, -c JAR (also as -sSo FILE or -oFILE), and -O
                // or --output-dir: a name the server or the URL picks.
                for (size_t i = 1; i < argv.size(); i++) {
                    const std::string& w = argv[i];
                    std::string next = i + 1 < argv.size() ? argv[i + 1] : "";
                    if (w == "--output" || w == "--dump-header" || w == "--cookie-jar") {
                        if (!next.empty() && next != "-") add(next);
                        i++;
                    } else if (w == "--output-dir") {
                        if (!next.empty()) add(vfs::normalize(cwd, next) + "/*");
                        i++;
                    } else if (w == "--remote-name" || w == "--remote-name-all") {
                        add(cwd + "/*");
                    } else if (w.size() > 1 && w[0] == '-' && w[1] != '-') {
                        static const std::string with_value = "XHdFouAbcwemCrTDxUYyzK";
                        for (size_t j = 1; j < w.size(); j++) {
                            if (w[j] == 'O') add(cwd + "/*");
                            if (with_value.find(w[j]) == std::string::npos) continue;
                            std::string v = j + 1 < w.size() ? w.substr(j + 1) : next;
                            if (j + 1 >= w.size()) i++;
                            if ((w[j] == 'o' || w[j] == 'D' || w[j] == 'c') && !v.empty() && v != "-" && v != "/dev/null") add(v);
                            break;
                        }
                    }
                }
            } else if (c == "wget") {
                // -O FILE alone, else what the URLs name under -P DIR (or
                // here), recursion included; -o and -a logs; --spider keeps
                // nothing. Short options cluster (-qO-, -nvP dl).
                std::string doc, prefix;
                bool has_doc = false, spider = false;
                auto took = [&](char o, const std::string& v) {
                    if (o == 'O') has_doc = true, doc = v;
                    else if (o == 'P') prefix = v;
                    else if ((o == 'o' || o == 'a') && !v.empty()) add(v);
                };
                for (size_t i = 1; i < argv.size(); i++) {
                    const std::string& w = argv[i];
                    std::string next = i + 1 < argv.size() ? argv[i + 1] : "";
                    if (w == "--") break;
                    if (starts_with(w, "--")) {
                        size_t eq = w.find('=');
                        std::string name = w.substr(2, eq == std::string::npos ? std::string::npos : eq - 2);
                        bool inl = eq != std::string::npos;
                        std::string v = inl ? w.substr(eq + 1) : next;
                        char o = name == "output-document" ? 'O' : name == "directory-prefix" ? 'P' : name == "output-file" ? 'o'
                               : name == "append-output" ? 'a' : 0;
                        if (name == "spider") spider = true;
                        if (o) {
                            took(o, v);
                            if (!inl) i++;
                        }
                    } else if (w.size() > 1 && w[0] == '-') {
                        static const std::string with_value = "eoaiBtOTwQPUlARDIX";
                        for (size_t j = 1; j < w.size(); j++) {
                            if (w[j] == 'n') break;   // -nv -nc -nd -nH -np
                            if (with_value.find(w[j]) == std::string::npos) continue;
                            std::string v = j + 1 < w.size() ? w.substr(j + 1) : next;
                            if (j + 1 >= w.size()) i++;
                            took(w[j], v);
                            break;
                        }
                    }
                }
                if (has_doc) {
                    if (doc != "-" && doc != "/dev/null" && !doc.empty()) add(doc);
                } else if (!spider) {
                    add(vfs::normalize(cwd, prefix.empty() ? "." : prefix) + "/*");
                }
            } else if (c == "find") {
                for (size_t i = 1; i < argv.size(); i++)
                    if (argv[i] == "-delete") add(cwd + "/*");
            } else if (c == "git") {
                // git [-C dir] [-c k=v] <command>: what it reads alone writes
                // nothing; the rest changes the repository (its whole folder).
                std::string dir = cwd, cmd;
                size_t i = 1;
                for (; i < argv.size(); i++) {
                    const std::string& w = argv[i];
                    if ((w == "-C" || w == "-c" || w == "--git-dir" || w == "--work-tree" || w == "--namespace") && i + 1 < argv.size()) {
                        if (w == "-C") dir = vfs::normalize(dir, argv[i + 1]);
                        i++;
                    } else if (!w.empty() && w[0] == '-') {
                    } else {
                        cmd = w;
                        break;
                    }
                }
                static const char* netcmds[] = {"clone", "fetch", "pull", "push", "ls-remote", "remote", "submodule"};
                for (auto* x : netcmds)
                    if (cmd == x) a.network = true;
                static const char* readonly[] = {"status", "log", "diff", "show", "rev-parse", "ls-files", "ls-tree", "ls-remote",
                                                 "cat-file", "blame", "shortlog", "describe", "grep", "help", "version",
                                                 "rev-list", "merge-base", "show-ref", "count-objects", "whatchanged",
                                                 "name-rev", "for-each-ref", "check-ignore", "var", "diff-tree", "diff-files",
                                                 "diff-index", "hash-object", "fsck", "verify-commit", "verify-tag", ""};
                bool ro = false;
                for (auto* x : readonly)
                    if (cmd == x) ro = true;
                if (cmd == "hash-object")
                    for (auto& w : argv)
                        if (w == "-w") ro = false;
                if (!ro) {
                    if (cmd == "clone") {
                        auto ops = operands(i + 1);
                        std::string target;
                        if (ops.size() >= 2) target = ops[1];
                        else if (!ops.empty()) {
                            std::string u = ops[0];
                            while (!u.empty() && u.back() == '/') u.pop_back();
                            size_t sl = u.find_last_of("/:");
                            target = sl == std::string::npos ? u : u.substr(sl + 1);
                            if (target.size() > 4 && target.compare(target.size() - 4, 4, ".git") == 0) target.resize(target.size() - 4);
                        }
                        add(vfs::normalize(dir, target.empty() ? "." : target) + "/*");
                    } else if (cmd == "init") {
                        auto ops = operands(i + 1);
                        add(vfs::normalize(dir, ops.empty() ? "." : ops[0]) + "/*");
                    } else {
                        bool global = false;
                        for (auto& w : argv)
                            if (w == "--global") global = true;
                        if (cmd == "config" && global) add(vfs::home() + "/.gitconfig");
                        // The repository's top folder: the nearest one holding .git.
                        std::string top = dir;
                        while (!vfs::exists(top == "/" ? "/.git" : top + "/.git")) {
                            if (top == "/") {
                                top = dir;
                                break;
                            }
                            top = vfs::dirname(top);
                        }
                        if (!(cmd == "config" && global)) add((top == "/" ? "" : top) + "/*");
                    }
                }
            } else if (c == "ssh" || c == "ssh-copy-id" || c == "ssh-keyscan" || c == "scp" || c == "sftp" || c == "ssh-keygen") {
                // known_hosts (ssh adds hosts it meets), keys, and what scp and
                // sftp download.
                std::string ssh_dir = vfs::home() + "/.ssh";
                if (c != "ssh-keyscan") add(ssh_dir + "/known_hosts");
                if (c == "scp") {
                    std::vector<std::string> ops;
                    for (size_t i = 1; i < argv.size(); i++) {
                        const std::string& w = argv[i];
                        if (w.size() > 1 && w[0] == '-') {
                            if (w.size() == 2 && std::string("cDFiJloPSX").find(w[1]) != std::string::npos) i++;
                            continue;
                        }
                        ops.push_back(w);
                    }
                    if (!ops.empty()) {
                        const std::string& t = ops.back();
                        size_t colon = t.find(':'), slash = t.find('/');
                        bool remote = colon != std::string::npos && (slash == std::string::npos || colon < slash);
                        if (!remote) {
                            add(t);
                            add((t.empty() ? cwd : vfs::normalize(cwd, t)) + "/*");
                        }
                    }
                } else if (c == "sftp") {
                    add(cwd + "/*");
                } else if (c == "ssh-keygen") {
                    bool file = false;
                    for (size_t i = 1; i + 1 < argv.size(); i++)
                        if (argv[i] == "-f") {
                            add(argv[i + 1]);
                            add(argv[i + 1] + ".pub");
                            add(argv[i + 1] + ".old");
                            file = true;
                        }
                    if (!file) add(ssh_dir + "/*");
                }
            }
            return;
        }
        if (n->kind == Node::Func) {
            walk(n->body.get());
            return;
        }
        if (n->kind == Node::Cond) cond(n->cond.get());
        if (n->kind == Node::Case) {
            words_nested(n->words);
            for (auto& ps : n->pats) words_nested(ps);
        }
        if (n->kind == Node::Arith) nested(n->text);
        for (auto& k : n->kids) walk(k.get());
        words_nested(n->items);
    }

    void nested(const std::string& text) {
        size_t pos = 0;
        while ((pos = text.find("$(", pos)) != std::string::npos) {
            bool arith = pos + 2 < text.size() && text[pos + 2] == '(';
            size_t m = match_paren(text, pos + 1, !arith);
            if (m == std::string::npos) break;
            if (arith) nested(text.substr(pos + 3, m - pos - 3));
            else script(text.substr(pos + 2, m - pos - 2));
            pos = m + 1;
        }
    }
};

}  // namespace

Analysis analyze(const std::string& script, const std::string& cwd) {
    Analysis a;
    std::string err;
    auto n = parse_script(script, err);
    if (!n) { a.ok = false; a.error = err; return a; }
    Analyzer z{a, cwd};
    z.walk(n.get());
    return a;
}

}  // namespace oc::nxsh
