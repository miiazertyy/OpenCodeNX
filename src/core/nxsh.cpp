// nxsh.cpp — lexer, parser and executor of the built-in shell (see nxsh.hpp).
#include "nxsh.hpp"

#include <algorithm>
#include <cstring>
#include <memory>

#include "util.hpp"
#include "vfs.hpp"

namespace oc::nxsh {

// ─── Words ───────────────────────────────────────────────────────────────────

struct Seg {
    std::string text;
    char quote = 0;        // 0 unquoted, '\'' single, '"' double
    bool literal = false;  // no expansion at all (single quotes, escapes)
};

struct Word {
    std::vector<Seg> segs;
    std::string raw() const {
        std::string s;
        for (auto& g : segs) s += g.text;
        return s;
    }
    bool unquoted_plain() const { return segs.size() == 1 && segs[0].quote == 0 && !segs[0].literal; }
};

enum class Tok { Word, Op, Newline, End };

struct Token {
    Tok type = Tok::End;
    std::string op;       // for Op
    Word word;            // for Word
    int fd = -1;          // redirect fd prefix ("2>")
};

struct LexError { std::string msg; };

// Finds the ')' matching the '(' at s[open]; respects quotes and nesting.
static size_t match_paren(const std::string& s, size_t open) {
    int depth = 0;
    char q = 0;
    for (size_t i = open; i < s.size(); i++) {
        char c = s[i];
        if (q) {
            if (c == '\\' && q == '"' && i + 1 < s.size()) { i++; continue; }
            if (c == q) q = 0;
            continue;
        }
        if (c == '\\' && i + 1 < s.size()) { i++; continue; }
        if (c == '\'' || c == '"') { q = c; continue; }
        if (c == '(') depth++;
        else if (c == ')') { if (--depth == 0) return i; }
    }
    return std::string::npos;
}

class Lexer {
public:
    explicit Lexer(const std::string& s) : s_(s) {}

    std::vector<Token> all(std::string& err) {
        std::vector<Token> out;
        for (;;) {
            Token t;
            if (!next(t, err)) return {};
            out.push_back(t);
            if (t.type == Tok::End) break;
        }
        return out;
    }

private:
    bool next(Token& t, std::string& err) {
        // Skip blanks and comments (a comment starts a word).
        while (i_ < s_.size()) {
            char c = s_[i_];
            if (c == ' ' || c == '\t' || c == '\r') { i_++; continue; }
            if (c == '\\' && i_ + 1 < s_.size() && s_[i_ + 1] == '\n') { i_ += 2; continue; }
            if (c == '#') { while (i_ < s_.size() && s_[i_] != '\n') i_++; continue; }
            break;
        }
        if (i_ >= s_.size()) { t.type = Tok::End; return true; }
        char c = s_[i_];
        if (c == '\n') { i_++; t.type = Tok::Newline; return true; }
        // Operators.
        static const char* ops[] = {"&&", "||", ";;", "&>>", "&>", ">>", ">&", "<<", ">|", "|", "&", ";", "(", ")", "<", ">"};
        for (const char* op : ops) {
            size_t n = strlen(op);
            if (s_.compare(i_, n, op) == 0) {
                t.type = Tok::Op;
                t.op = op;
                i_ += n;
                if (t.op == ">|") t.op = ">";
                return true;
            }
        }
        // fd prefix: digits immediately followed by > or <.
        if (isdigit((unsigned char)c)) {
            size_t j = i_;
            while (j < s_.size() && isdigit((unsigned char)s_[j])) j++;
            if (j < s_.size() && (s_[j] == '>' || s_[j] == '<')) {
                int fd = atoi(s_.substr(i_, j - i_).c_str());
                i_ = j;
                Token op;
                if (!next(op, err)) return false;
                t = op;
                t.fd = fd;
                return true;
            }
        }
        return word(t, err);
    }

    static bool word_break(char c) {
        return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == ';' || c == '&' || c == '|' || c == '(' || c == ')' || c == '<' || c == '>';
    }

    bool word(Token& t, std::string& err) {
        t.type = Tok::Word;
        Word& w = t.word;
        Seg cur;  // unquoted expandable
        auto flush = [&]() {
            if (!cur.text.empty()) { w.segs.push_back(cur); cur = Seg(); }
        };
        while (i_ < s_.size()) {
            char c = s_[i_];
            if (word_break(c)) break;
            if (c == '\\') {
                if (i_ + 1 < s_.size()) {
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
                i_ = end + 1;
                continue;
            }
            if (c == '"') {
                flush();
                i_++;
                Seg dq;
                dq.quote = '"';
                bool closed = false;
                while (i_ < s_.size()) {
                    char d = s_[i_];
                    if (d == '"') { closed = true; i_++; break; }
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
                        size_t m = match_paren(s_, i_ + 1);
                        if (m == std::string::npos) { err = "unterminated $("; return false; }
                        dq.text += s_.substr(i_, m - i_ + 1);
                        i_ = m + 1;
                        continue;
                    }
                    dq.text += d;
                    i_++;
                }
                if (!closed) { err = "unterminated double quote"; return false; }
                // An empty "" still makes a (possibly empty) word.
                w.segs.push_back(dq);
                continue;
            }
            if (c == '$' && i_ + 1 < s_.size() && s_[i_ + 1] == '(') {
                size_t m = match_paren(s_, i_ + 1);
                if (m == std::string::npos) { err = "unterminated $("; return false; }
                cur.text += s_.substr(i_, m - i_ + 1);
                i_ = m + 1;
                continue;
            }
            if (c == '`') {
                size_t end = s_.find('`', i_ + 1);
                if (end == std::string::npos) { err = "unterminated backquote"; return false; }
                cur.text += "$(" + s_.substr(i_ + 1, end - i_ - 1) + ")";
                i_ = end + 1;
                continue;
            }
            if (c == '$' && i_ + 1 < s_.size() && s_[i_ + 1] == '{') {
                size_t end = s_.find('}', i_);
                if (end == std::string::npos) { err = "unterminated ${"; return false; }
                cur.text += s_.substr(i_, end - i_ + 1);
                i_ = end + 1;
                continue;
            }
            cur.text += c;
            i_++;
        }
        flush();
        return true;
    }

    const std::string& s_;
    size_t i_ = 0;
};

// ─── AST ─────────────────────────────────────────────────────────────────────

struct Redir {
    int fd = 1;
    std::string op;     // > >> < >& &> &>>
    Word target;
    int dup = -1;       // for >&N
};

struct Node {
    enum Kind { Simple, Pipeline, AndOr, List, If, For, While, Group } kind;
    explicit Node(Kind k) : kind(k) {}
    // Simple
    std::vector<Word> words;
    std::vector<std::pair<std::string, Word>> assigns;
    std::vector<Redir> redirs;
    // Pipeline / AndOr / List
    std::vector<std::unique_ptr<Node>> kids;
    std::vector<std::string> ops;   // AndOr: "&&" / "||"
    bool negate = false;
    // If: kids = cond0, body0, cond1, body1, ..., [else]
    bool has_else = false;
    // For
    std::string var;
    std::vector<Word> items;
    bool has_in = false;
    // While
    bool until = false;
};

using NodeP = std::unique_ptr<Node>;

class Parser {
public:
    Parser(std::vector<Token> toks) : t_(std::move(toks)) {}

    NodeP parse(std::string& err) {
        NodeP n = list({});
        if (!err_.empty()) { err = err_; return nullptr; }
        skip_newlines();
        if (peek().type != Tok::End) {
            err = "syntax error near '" + tok_text(peek()) + "'";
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
    void skip_newlines() { while (peek().type == Tok::Newline) p_++; }
    bool is_kw(const Token& t, const char* kw) const {
        return t.type == Tok::Word && t.word.unquoted_plain() && t.word.segs[0].text == kw;
    }
    bool at_terminator(const std::vector<const char*>& terms) const {
        const Token& t = peek();
        if (t.type == Tok::End) return true;
        if (t.type == Tok::Op && t.op == ")") return true;
        for (auto* k : terms)
            if (is_kw(t, k)) return true;
        return false;
    }
    void fail(const std::string& m) { if (err_.empty()) err_ = m; }

    NodeP list(const std::vector<const char*>& terms) {
        auto n = std::make_unique<Node>(Node::List);
        skip_newlines();
        while (!at_terminator(terms) && err_.empty()) {
            NodeP a = and_or(terms);
            if (!a) break;
            n->kids.push_back(std::move(a));
            const Token& t = peek();
            if (t.type == Tok::Op && (t.op == ";" || t.op == "&")) p_++;
            else if (t.type == Tok::Newline) p_++;
            else if (!at_terminator(terms)) { fail("syntax error near '" + tok_text(t) + "'"); break; }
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
        if (is_kw(peek(), "!")) { n->negate = true; p_++; }
        NodeP c = command(terms);
        if (!c) return nullptr;
        n->kids.push_back(std::move(c));
        while (peek().type == Tok::Op && peek().op == "|") {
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
        if (!is_kw(peek(), kw)) { fail(std::string("expected '") + kw + "' near '" + tok_text(peek()) + "'"); return false; }
        p_++;
        return true;
    }

    NodeP command(const std::vector<const char*>& terms) {
        const Token& t = peek();
        if (is_kw(t, "if")) return if_clause();
        if (is_kw(t, "for")) return for_clause();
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
            g->negate = true;   // marks a subshell (cwd/vars restored)
            g->kids.push_back(list({}));
            if (!(peek().type == Tok::Op && peek().op == ")")) { fail("expected ')'"); return nullptr; }
            p_++;
            parse_redirs(*g);
            return g;
        }
        return simple();
    }

    bool parse_redir(Node& n) {
        const Token& t = peek();
        if (t.type != Tok::Op) return false;
        const std::string& op = t.op;
        if (op != ">" && op != ">>" && op != "<" && op != ">&" && op != "&>" && op != "&>>") return false;
        Redir r;
        r.op = op;
        r.fd = t.fd >= 0 ? t.fd : (op == "<" ? 0 : 1);
        p_++;
        if (peek().type != Tok::Word) { fail("expected a file name after " + op); return true; }
        if (op == ">&") {
            std::string target = peek().word.raw();
            if (!target.empty() && std::all_of(target.begin(), target.end(), ::isdigit)) r.dup = atoi(target.c_str());
            else { r.op = "&>"; r.target = peek().word; }   // >&file == &>file
        } else {
            r.target = peek().word;
        }
        p_++;
        n.redirs.push_back(r);
        return true;
    }

    void parse_redirs(Node& n) {
        while (parse_redir(n)) {}
    }

    NodeP simple() {
        auto n = std::make_unique<Node>(Node::Simple);
        for (;;) {
            const Token& t = peek();
            if (t.type == Tok::Word) {
                // NAME=value before the command name is an assignment.
                if (n->words.empty() && !t.word.segs.empty() && t.word.segs[0].quote == 0 && !t.word.segs[0].literal) {
                    const std::string& s = t.word.segs[0].text;
                    size_t eq = s.find('=');
                    if (eq != std::string::npos && eq > 0) {
                        std::string name = s.substr(0, eq);
                        bool valid = isalpha((unsigned char)name[0]) || name[0] == '_';
                        for (char ch : name) if (!(isalnum((unsigned char)ch) || ch == '_')) valid = false;
                        if (valid) {
                            Word val = t.word;
                            val.segs[0].text = s.substr(eq + 1);
                            n->assigns.emplace_back(name, val);
                            p_++;
                            continue;
                        }
                    }
                }
                n->words.push_back(t.word);
                p_++;
                continue;
            }
            if (parse_redir(*n)) continue;
            break;
        }
        if (n->words.empty() && n->assigns.empty() && n->redirs.empty()) {
            fail("syntax error near '" + tok_text(peek()) + "'");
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

    NodeP for_clause() {
        p_++;  // for
        auto n = std::make_unique<Node>(Node::For);
        if (peek().type != Tok::Word) { fail("expected a variable name after 'for'"); return nullptr; }
        n->var = peek().word.raw();
        p_++;
        skip_newlines();
        if (is_kw(peek(), "in")) {
            n->has_in = true;
            p_++;
            while (peek().type == Tok::Word && !is_kw(peek(), "do")) {
                n->items.push_back(peek().word);
                p_++;
            }
        }
        if (peek().type == Tok::Op && peek().op == ";") p_++;
        if (!expect_kw("do")) return nullptr;
        n->kids.push_back(list({"done"}));
        if (!expect_kw("done")) return nullptr;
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

    std::vector<Token> t_;
    size_t p_ = 0;
    std::string err_;
};

static NodeP parse_script(const std::string& script, std::string& err) {
    Lexer lx(script);
    std::vector<Token> toks = lx.all(err);
    if (!err.empty()) return nullptr;
    Parser ps(std::move(toks));
    return ps.parse(err);
}

// What to do instead when a command is not built in.
static std::string not_found_hint(const std::string& cmd) {
    if (cmd == "git")
        return "To get a repository's files: curl -L -o repo.zip https://github.com/OWNER/REPO/archive/refs/heads/BRANCH.zip "
               "&& unzip repo.zip (or the github_install tool for releases).";
    if (cmd == "python" || cmd == "python3" || cmd == "node" || cmd == "perl" || cmd == "ruby" || cmd == "lua")
        return "Write the logic as a shell script (if/for/while, $((math)), sed, jq, read) and run it with sh FILE.";
    if (cmd == "awk" || cmd == "gawk")
        return "Use cut -d, tr, sed, grep or a while-read loop.";
    if (cmd == "apt" || cmd == "apt-get" || cmd == "pip" || cmd == "npm" || cmd == "pacman" || cmd == "dkp-pacman")
        return "Install Switch homebrew with the appstore or github_install tools, or download files with curl/wget.";
    if (cmd == "tar" || cmd == "7z" || cmd == "gzip")
        return "unzip handles .zip archives.";
    if (cmd == "reboot" || cmd == "shutdown" || cmd == "poweroff")
        return "Use the power tool.";
    if (cmd == "nano" || cmd == "vim" || cmd == "vi")
        return "Use the edit and write tools.";
    return "Run `help` to list the built-in commands.";
}

// ─── Expansion ───────────────────────────────────────────────────────────────

namespace {

struct Expander {
    Shell& sh;

    std::string var(const std::string& name) {
        if (name == "?") return std::to_string(sh.last_status);
        if (name == "$") return "1";
        if (name == "#" || name == "0" || name == "@" || name == "*") {
            auto it = sh.vars.find(name);
            if (it != sh.vars.end()) return it->second;
            return name == "#" ? "0" : name == "0" ? "nxsh" : "";
        }
        if (name == "PWD") return sh.cwd;
        if (name == "HOME") return vfs::home();
        if (name == "RANDOM") return std::to_string(random_u64() % 32768);
        auto it = sh.vars.find(name);
        return it == sh.vars.end() ? std::string() : it->second;
    }

    // Expands $... inside an expandable segment's text.
    std::string expand_text(const std::string& s) {
        std::string out;
        for (size_t i = 0; i < s.size(); i++) {
            char c = s[i];
            if (c != '$' || i + 1 >= s.size()) { out += c; continue; }
            char n = s[i + 1];
            if (n == '(' && i + 2 < s.size() && s[i + 2] == '(') {
                size_t m = match_paren(s, i + 1);
                if (m != std::string::npos && m > i + 3 && s[m - 1] == ')') {
                    std::string expr = expand_text(s.substr(i + 3, m - 1 - (i + 3)));
                    bool ok = true;
                    long long v = sh.arith(expr, &ok);
                    if (!ok) sh.terminal("nxsh: bad arithmetic expression: " + expr + "\n");
                    out += std::to_string(v);
                    i = m;
                    continue;
                }
            }
            if (n == '(') {
                size_t m = match_paren(s, i + 1);
                if (m == std::string::npos) { out += c; continue; }
                std::string inner = s.substr(i + 2, m - i - 2);
                std::string captured;
                sh.run_capture(inner, nullptr, captured);
                while (!captured.empty() && (captured.back() == '\n' || captured.back() == '\r')) captured.pop_back();
                out += captured;
                i = m;
                continue;
            }
            if (n == '{') {
                size_t end = s.find('}', i);
                if (end == std::string::npos) { out += c; continue; }
                std::string inner = s.substr(i + 2, end - i - 2);
                size_t op = inner.find(":-");
                if (op != std::string::npos) {
                    std::string v = var(inner.substr(0, op));
                    out += v.empty() ? inner.substr(op + 2) : v;
                } else if (!inner.empty() && inner[0] == '#') {
                    out += std::to_string(var(inner.substr(1)).size());
                } else {
                    out += var(inner);
                }
                i = end;
                continue;
            }
            if (n == '?' || n == '$' || n == '#' || n == '@' || n == '*' || isdigit((unsigned char)n)) {
                out += var(std::string(1, n));
                i++;
                continue;
            }
            if (isalpha((unsigned char)n) || n == '_') {
                size_t j = i + 1;
                while (j < s.size() && (isalnum((unsigned char)s[j]) || s[j] == '_')) j++;
                out += var(s.substr(i + 1, j - i - 1));
                i = j - 1;
                continue;
            }
            out += c;
        }
        return out;
    }

    // One word → zero or more fields (field splitting + globbing).
    std::vector<std::string> expand(const Word& w, bool glob = true) {
        std::vector<std::string> fields;
        std::string cur;
        bool have = false;        // current field exists (even if empty)
        bool globbable = false;   // unquoted glob characters present
        for (size_t si = 0; si < w.segs.size(); si++) {
            const Seg& g = w.segs[si];
            if (g.literal) { cur += g.text; have = true; continue; }
            std::string text = g.text;
            if (g.quote == 0 && si == 0 && (text == "~" || starts_with(text, "~/"))) text = vfs::home() + text.substr(1);
            bool has_dollar = text.find('$') != std::string::npos;
            std::string v = has_dollar ? expand_text(text) : text;
            if (g.quote == '"') { cur += v; have = true; continue; }
            if (has_glob_chars(text)) globbable = true;
            if (!has_dollar) { cur += v; have = true; continue; }
            // Unquoted expansion: split on whitespace.
            size_t i = 0;
            while (i < v.size()) {
                if (isspace((unsigned char)v[i])) {
                    if (have || !cur.empty()) { fields.push_back(cur); cur.clear(); have = false; }
                    while (i < v.size() && isspace((unsigned char)v[i])) i++;
                    continue;
                }
                cur += v[i++];
                have = true;
            }
        }
        if (have || !cur.empty()) fields.push_back(cur);
        if (!glob || !globbable) return fields;
        std::vector<std::string> out;
        for (auto& f : fields) {
            if (!has_glob_chars(f)) { out.push_back(f); continue; }
            auto matches = glob_expand(f);
            if (matches.empty()) out.push_back(f);
            else out.insert(out.end(), matches.begin(), matches.end());
        }
        return out;
    }

    std::vector<std::string> glob_expand(const std::string& pattern) {
        bool absolute = !pattern.empty() && pattern[0] == '/';
        std::vector<std::string> segs = split(pattern, '/', false);
        std::vector<std::string> bases = {absolute ? std::string("/") : sh.cwd};
        std::vector<std::string> rels = {absolute ? std::string("/") : std::string("")};
        for (size_t k = 0; k < segs.size(); k++) {
            std::vector<std::string> nb, nr;
            const std::string& seg = segs[k];
            for (size_t b = 0; b < bases.size(); b++) {
                if (!has_glob_chars(seg)) {
                    std::string p = vfs::join(bases[b], seg);
                    if (vfs::exists(p)) {
                        nb.push_back(p);
                        nr.push_back(rels[b].empty() ? seg : (rels[b] == "/" ? "/" + seg : rels[b] + "/" + seg));
                    }
                    continue;
                }
                std::vector<vfs::Entry> entries;
                if (!vfs::list_dir(bases[b], entries)) continue;
                for (auto& e : entries) {
                    if (e.name[0] == '.' && seg[0] != '.') continue;
                    if (!glob_match(seg, e.name)) continue;
                    if (k + 1 < segs.size() && !e.is_dir) continue;
                    nb.push_back(vfs::join(bases[b], e.name));
                    nr.push_back(rels[b].empty() ? e.name : (rels[b] == "/" ? "/" + e.name : rels[b] + "/" + e.name));
                }
            }
            bases.swap(nb);
            rels.swap(nr);
            if (bases.empty()) break;
        }
        std::sort(rels.begin(), rels.end());
        return rels;
    }
};

}  // namespace

// ─── Execution ───────────────────────────────────────────────────────────────

Shell::Shell(const Options& o) : cwd(o.cwd.empty() ? "/" : o.cwd), opt(o) {
    vars = o.env;
    deadline_ms = o.timeout_ms > 0 ? now_ms() + o.timeout_ms : 0;
}

bool Shell::alive() {
    if (opt.cancel && opt.cancel->load()) { cancelled = true; return false; }
    if (deadline_ms && now_ms() > deadline_ms) { timed_out = true; return false; }
    return !exit_requested;
}

void Shell::terminal(const std::string& s) {
    if (s.empty()) return;
    if (opt.on_output) opt.on_output(s);
    if (term.size() >= opt.max_output) { truncated = true; return; }
    if (term.size() + s.size() > opt.max_output) {
        term += utf8_truncate(s, opt.max_output - term.size());
        truncated = true;
        return;
    }
    term += s;
}

namespace {

struct Exec {
    Shell& sh;
    Expander ex{sh};

    // Runs a node. `in` is stdin; stdout goes to `out`.
    int run(Node* n, const std::string* in, bool has_in, std::string& out) {
        if (!sh.alive()) return sh.timed_out || sh.cancelled ? 130 : sh.exit_code;
        switch (n->kind) {
            case Node::List: {
                int st = 0;
                for (auto& k : n->kids) {
                    st = run(k.get(), in, has_in, out);
                    if (sh.exit_requested || sh.break_depth || sh.continue_flag || !sh.alive()) break;
                }
                return st;
            }
            case Node::AndOr: {
                int st = run(n->kids[0].get(), in, has_in, out);
                for (size_t i = 1; i < n->kids.size(); i++) {
                    if (sh.exit_requested || sh.break_depth || sh.continue_flag) break;
                    bool want = n->ops[i - 1] == "&&" ? st == 0 : st != 0;
                    if (want) st = run(n->kids[i].get(), in, has_in, out);
                }
                return st;
            }
            case Node::Pipeline: {
                int st = 0;
                if (n->kids.size() == 1) {
                    st = run(n->kids[0].get(), in, has_in, out);
                } else {
                    std::string data;
                    const std::string* cur_in = in;
                    bool cur_has = has_in;
                    for (size_t i = 0; i < n->kids.size(); i++) {
                        std::string stage;
                        st = run(n->kids[i].get(), cur_in, cur_has, i + 1 == n->kids.size() ? out : stage);
                        if (i + 1 < n->kids.size()) {
                            data.swap(stage);
                            cur_in = &data;
                            cur_has = true;
                        }
                        if (!sh.alive()) break;
                    }
                    sh.read_pos.erase(&data);
                }
                if (n->negate) st = st == 0 ? 1 : 0;
                sh.last_status = st;
                return st;
            }
            case Node::Simple: return simple(n, in, has_in, out);
            case Node::If: {
                return with_redirs(n, in, has_in, out, [&](const std::string* i2, bool h2, std::string& o2) {
                    size_t pairs = (n->kids.size() - (n->has_else ? 1 : 0)) / 2;
                    for (size_t k = 0; k < pairs; k++) {
                        int c = run(n->kids[2 * k].get(), i2, h2, o2);
                        if (!sh.alive()) return 130;
                        if (c == 0) return run(n->kids[2 * k + 1].get(), i2, h2, o2);
                    }
                    if (n->has_else) return run(n->kids.back().get(), i2, h2, o2);
                    return 0;
                });
            }
            case Node::For: {
                std::vector<std::string> items;
                for (auto& w : n->items) {
                    auto f = ex.expand(w);
                    items.insert(items.end(), f.begin(), f.end());
                }
                int st = 0;
                return with_redirs(n, in, has_in, out, [&](const std::string* i2, bool h2, std::string& o2) {
                    for (auto& it : items) {
                        if (!sh.alive()) break;
                        sh.vars[n->var] = it;
                        st = run(n->kids[0].get(), i2, h2, o2);
                        if (sh.break_depth) { sh.break_depth--; break; }
                        if (sh.continue_flag) { sh.continue_flag = 0; continue; }
                        if (sh.exit_requested) break;
                    }
                    return st;
                });
            }
            case Node::While: {
                int st = 0;
                return with_redirs(n, in, has_in, out, [&](const std::string* i2, bool h2, std::string& o2) {
                    for (int iter = 0; iter < 1000000; iter++) {
                        if (!sh.alive()) break;
                        int c = run(n->kids[0].get(), i2, h2, o2);
                        bool go = n->until ? c != 0 : c == 0;
                        if (!go) break;
                        st = run(n->kids[1].get(), i2, h2, o2);
                        if (sh.break_depth) { sh.break_depth--; break; }
                        if (sh.continue_flag) { sh.continue_flag = 0; continue; }
                        if (sh.exit_requested) break;
                    }
                    return st;
                });
            }
            case Node::Group: {
                bool subshell = n->negate;
                std::string saved_cwd = sh.cwd;
                auto saved_vars = sh.vars;
                int st = with_redirs(n, in, has_in, out, [&](const std::string* i2, bool h2, std::string& o2) { return run(n->kids[0].get(), i2, h2, o2); });
                if (subshell) {
                    sh.cwd = saved_cwd;
                    sh.vars = saved_vars;
                    if (sh.exit_requested) { sh.exit_requested = false; st = sh.exit_code; }
                }
                return st;
            }
        }
        return 0;
    }

    // Applies a compound command's redirects around `body`.
    template <typename F>
    int with_redirs(Node* n, const std::string* in, bool has_in, std::string& out, F body) {
        if (n->redirs.empty()) return body(in, has_in, out);
        std::string file_in;
        const std::string* use_in = in;
        bool use_has = has_in;
        std::string captured, err_unused;
        std::string out_file, err_file;
        bool out_append = false, err_append = false, err_to_out = false;
        if (!resolve_redirs(n->redirs, file_in, use_in, use_has, out_file, out_append, err_file, err_append, err_to_out)) return 1;
        int st = body(use_in, use_has, captured);
        sh.read_pos.erase(&file_in);
        route(captured, std::string(), out, out_file, out_append, err_file, err_append, err_to_out);
        return st;
    }

    bool resolve_redirs(const std::vector<Redir>& rs, std::string& file_in, const std::string*& use_in, bool& use_has,
                        std::string& out_file, bool& out_append, std::string& err_file, bool& err_append, bool& err_to_out) {
        for (const auto& r : rs) {
            if (r.dup >= 0) {
                if (r.fd == 2 && r.dup == 1) err_to_out = true;
                else if (r.fd == 1 && r.dup == 2) out_file = "\x01stderr";
                continue;
            }
            auto f = ex.expand(r.target);
            if (f.size() != 1) { sh.terminal("nxsh: " + r.target.raw() + ": ambiguous redirect\n"); return false; }
            std::string path = vfs::normalize(sh.cwd, f[0]);
            if (f[0] == "/dev/null") path = "\x01null";
            if (r.op == "<") {
                if (f[0] == "/dev/null") { file_in.clear(); }
                else if (!vfs::read_file(path, file_in)) { sh.terminal("nxsh: " + f[0] + ": No such file or directory\n"); return false; }
                use_in = &file_in;
                use_has = true;
            } else if (r.op == "&>" || r.op == "&>>") {
                out_file = path;
                out_append = r.op == "&>>";
                err_to_out = true;
            } else if (r.fd == 2) {
                err_file = path;
                err_append = r.op == ">>";
            } else {
                out_file = path;
                out_append = r.op == ">>";
            }
        }
        return true;
    }

    void write_target(const std::string& path, const std::string& data, bool append) {
        if (path == "\x01null") return;
        if (path == "\x01stderr") { sh.terminal(data); return; }
        if (sh.opt.before_write) sh.opt.before_write(path);
        std::string err;
        if (!vfs::write_file(path, data, append, &err)) sh.terminal("nxsh: " + path + ": " + err + "\n");
    }

    void route(const std::string& o, const std::string& e, std::string& out, const std::string& out_file, bool out_append,
               const std::string& err_file, bool err_append, bool err_to_out) {
        std::string stdout_data = o;
        std::string stderr_data = e;
        if (err_to_out) { stdout_data += stderr_data; stderr_data.clear(); }
        if (!out_file.empty()) write_target(out_file, stdout_data, out_append);
        else out += stdout_data;
        if (!err_file.empty()) write_target(err_file, stderr_data, err_append);
        else sh.terminal(stderr_data);
    }

    int simple(Node* n, const std::string* in, bool has_in, std::string& out) {
        std::vector<std::string> argv;
        for (auto& w : n->words) {
            auto f = ex.expand(w);
            argv.insert(argv.end(), f.begin(), f.end());
        }
        for (auto& a : n->assigns) {
            auto f = ex.expand(a.second, false);
            std::string v = join(f, " ");
            sh.vars[a.first] = v;
        }
        std::string file_in, out_file, err_file;
        const std::string* use_in = in;
        bool use_has = has_in, out_append = false, err_append = false, err_to_out = false;
        if (!resolve_redirs(n->redirs, file_in, use_in, use_has, out_file, out_append, err_file, err_append, err_to_out)) {
            sh.last_status = 1;
            return 1;
        }
        if (argv.empty()) {
            // Only assignments/redirects: create/truncate the redirect targets.
            route("", "", out, out_file, out_append, err_file, err_append, err_to_out);
            sh.last_status = 0;
            return 0;
        }
        Cmd c;
        c.sh = &sh;
        c.args = argv;
        c.in = use_in ? use_in : &file_in;
        c.has_in = use_has;
        int st;
        const auto& bi = builtins();
        auto it = bi.find(argv[0]);
        if (it == bi.end() && argv[0].find('/') != std::string::npos && vfs::is_file(c.path(argv[0]))) {
            // ./script.sh runs the script.
            c.args.insert(c.args.begin(), "sh");
            it = bi.find("sh");
        }
        if (it == bi.end()) {
            c.err = "nxsh: " + argv[0] + ": command not found. " + not_found_hint(argv[0]) + "\n";
            st = 127;
        } else {
            st = it->second(c);
        }
        sh.read_pos.erase(&file_in);
        route(c.out, c.err, out, out_file, out_append, err_file, err_append, err_to_out);
        sh.last_status = st;
        return st;
    }
};

}  // namespace

int Shell::run_capture(const std::string& script, const std::string* in, std::string& out) {
    if (depth > 8) { terminal("nxsh: command substitution nested too deeply\n"); return 1; }
    std::string err;
    NodeP n = parse_script(script, err);
    if (!n) { terminal("nxsh: " + err + "\n"); return 2; }
    depth++;
    Exec ex{*this};
    int st = ex.run(n.get(), in, in != nullptr, out);
    depth--;
    return st;
}

int Shell::run_argv(const std::vector<std::string>& argv, const std::string* in, bool has_in, std::string& out) {
    if (argv.empty()) return 0;
    const auto& bi = builtins();
    auto it = bi.find(argv[0]);
    Cmd c;
    c.sh = this;
    c.args = argv;
    static const std::string kEmpty;
    c.in = in ? in : &kEmpty;
    c.has_in = has_in;
    int st;
    if (it == bi.end()) { c.err = "nxsh: " + argv[0] + ": command not found. " + not_found_hint(argv[0]) + "\n"; st = 127; }
    else st = it->second(c);
    out += c.out;
    terminal(c.err);
    return st;
}


// ─── Arithmetic ──────────────────────────────────────────────────────────────

namespace {
struct Arith {
    Shell& sh;
    const std::string& s;
    size_t i = 0;
    bool ok = true;
    void ws() { while (i < s.size() && isspace((unsigned char)s[i])) i++; }
    bool eat(const char* op) {
        ws();
        size_t n = strlen(op);
        if (s.compare(i, n, op) == 0) {
            // Do not take "<" from "<=" etc.
            if (n == 1 && i + 1 < s.size() && (op[0] == '<' || op[0] == '>' || op[0] == '=' || op[0] == '!') && s[i + 1] == '=') return false;
            if (n == 1 && (op[0] == '&' || op[0] == '|') && i + 1 < s.size() && s[i + 1] == op[0]) return false;
            i += n;
            return true;
        }
        return false;
    }
    long long primary() {
        ws();
        if (eat("(")) { long long v = expr(); if (!eat(")")) ok = false; return v; }
        if (eat("-")) return -primary();
        if (eat("+")) return primary();
        if (eat("!")) return !primary();
        if (i < s.size() && isdigit((unsigned char)s[i])) {
            size_t j = i;
            while (j < s.size() && isalnum((unsigned char)s[j])) j++;
            long long v = strtoll(s.substr(i, j - i).c_str(), nullptr, 0);
            i = j;
            return v;
        }
        if (i < s.size() && (isalpha((unsigned char)s[i]) || s[i] == '_')) {
            size_t j = i;
            while (j < s.size() && (isalnum((unsigned char)s[j]) || s[j] == '_')) j++;
            std::string name = s.substr(i, j - i);
            i = j;
            auto it = sh.vars.find(name);
            return it == sh.vars.end() ? 0 : strtoll(it->second.c_str(), nullptr, 0);
        }
        ok = false;
        return 0;
    }
    long long mul() {
        long long v = primary();
        for (;;) {
            if (eat("*")) v *= primary();
            else if (eat("/")) { long long d = primary(); if (d == 0) { ok = false; return 0; } v /= d; }
            else if (eat("%")) { long long d = primary(); if (d == 0) { ok = false; return 0; } v %= d; }
            else return v;
        }
    }
    long long add() {
        long long v = mul();
        for (;;) {
            if (eat("+")) v += mul();
            else if (eat("-")) v -= mul();
            else return v;
        }
    }
    long long cmp() {
        long long v = add();
        for (;;) {
            if (eat("<=")) v = v <= add();
            else if (eat(">=")) v = v >= add();
            else if (eat("<")) v = v < add();
            else if (eat(">")) v = v > add();
            else if (eat("==")) v = v == add();
            else if (eat("!=")) v = v != add();
            else return v;
        }
    }
    long long land() {
        long long v = cmp();
        while (eat("&&")) { long long r = cmp(); v = v && r; }
        return v;
    }
    long long expr() {
        long long v = land();
        while (eat("||")) { long long r = land(); v = v || r; }
        return v;
    }
};
}  // namespace

long long Shell::arith(const std::string& expr, bool* ok) {
    Arith a{*this, expr};
    long long v = a.expr();
    a.ws();
    if (a.i != expr.size()) a.ok = false;
    if (ok) *ok = a.ok;
    return v;
}

Result Shell::run(const std::string& script) {
    Result r;
    std::string err;
    NodeP n = parse_script(script, err);
    if (!n) {
        r.exit_code = 2;
        r.output = "nxsh: " + err + "\n";
        r.cwd = cwd;
        return r;
    }
    Exec ex{*this};
    std::string out;
    int st = 0;
    try {
        st = ex.run(n.get(), nullptr, false, out);
    } catch (const Denied& d) {
        terminal(out);
        out.clear();
        terminal("nxsh: " + d.message + "\n");
        exit_requested = true;
        exit_code = 126;
    }
    terminal(out);
    r.exit_code = exit_requested ? exit_code : st;
    if (timed_out) { terminal("\nnxsh: timed out\n"); r.exit_code = 124; }
    if (cancelled) { terminal("\nnxsh: interrupted\n"); r.exit_code = 130; }
    r.output = term;
    r.truncated = truncated;
    r.timed_out = timed_out;
    r.cancelled = cancelled;
    r.cwd = cwd;
    return r;
}

Result run(const std::string& script, const Options& opt) {
    Shell sh(opt);
    return sh.run(script);
}

// ─── Analysis (for permissions) ──────────────────────────────────────────────

namespace {

struct Analyzer {
    Analysis& a;
    std::string cwd;

    // Expansion without running anything: variables and $(...) stay literal.
    std::string flat(const Word& w) {
        std::string s;
        for (auto& g : w.segs) s += g.text;
        return s;
    }

    void walk(Node* n) {
        if (!n) return;
        if (n->kind == Node::Simple) {
            std::vector<std::string> argv;
            for (auto& w : n->words) argv.push_back(flat(w));
            for (auto& r : n->redirs) {
                if (r.dup >= 0 || r.op == "<") continue;
                std::string t = flat(r.target);
                if (t != "/dev/null") a.write_paths.push_back(vfs::normalize(cwd, t));
            }
            // Nested $(...) commands are checked too.
            for (auto& w : n->words)
                for (auto& g : w.segs) nested(g.text);
            for (auto& as : n->assigns)
                for (auto& g : as.second.segs) nested(g.text);
            if (argv.empty()) return;
            a.commands.push_back(join(argv, " "));
            const std::string& c = argv[0];
            if (c == "cd" && argv.size() > 1) cwd = vfs::normalize(cwd, argv[1]);
            if (c == "curl" || c == "wget") a.network = true;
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
            if (c == "rm" || c == "rmdir" || c == "mkdir" || c == "touch" || c == "truncate") {
                for (auto& p : operands(1)) add(p);
            } else if (c == "mv") {
                for (auto& p : operands(1)) add(p);
            } else if (c == "cp" || c == "ln") {
                auto ops = operands(1);
                if (!ops.empty()) add(ops.back());
            } else if (c == "tee") {
                for (auto& p : operands(1)) add(p);
            } else if (c == "sed") {
                bool inplace = false;
                for (auto& x : argv) if (starts_with(x, "-i")) inplace = true;
                if (inplace) {
                    auto ops = operands(1);
                    for (size_t i = 1; i < ops.size(); i++) add(ops[i]);
                }
            } else if (c == "unzip") {
                for (size_t i = 1; i + 1 < argv.size(); i++)
                    if (argv[i] == "-d") add(argv[i + 1] + "/*");
                bool list = std::find(argv.begin(), argv.end(), "-l") != argv.end();
                if (!list && std::find(argv.begin(), argv.end(), "-d") == argv.end()) add(cwd + "/*");
            } else if (c == "curl" || c == "wget") {
                for (size_t i = 1; i + 1 < argv.size(); i++)
                    if (argv[i] == "-o" || argv[i] == "-O" || argv[i] == "--output") add(argv[i + 1]);
            }
            return;
        }
        for (auto& r : n->redirs) {
            if (r.dup >= 0 || r.op == "<") continue;
            a.write_paths.push_back(vfs::normalize(cwd, flat(r.target)));
        }
        for (auto& k : n->kids) walk(k.get());
        for (auto& w : n->items)
            for (auto& g : w.segs) nested(g.text);
    }

    void nested(const std::string& text) {
        size_t pos = 0;
        while ((pos = text.find("$(", pos)) != std::string::npos) {
            size_t m = match_paren(text, pos + 1);
            if (m == std::string::npos) break;
            std::string err;
            NodeP sub = parse_script(text.substr(pos + 2, m - pos - 2), err);
            if (sub) walk(sub.get());
            pos = m + 1;
        }
    }
};

}  // namespace

Analysis analyze(const std::string& script, const std::string& cwd) {
    Analysis a;
    std::string err;
    NodeP n = parse_script(script, err);
    if (!n) { a.ok = false; a.error = err; return a; }
    Analyzer z{a, cwd};
    z.walk(n.get());
    return a;
}

}  // namespace oc::nxsh
