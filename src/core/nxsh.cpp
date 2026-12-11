// nxsh.cpp — expansion and execution of nxsh scripts (see nxsh.hpp).
#include "nxsh.hpp"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstring>

#include "../platform/platform.hpp"
#include "nxsh_ast.hpp"
#include "nxsh_regex.hpp"
#include "util.hpp"
#include "vfs.hpp"

namespace oc::nxsh {

std::vector<std::string> Array::values() const {
    std::vector<std::string> v;
    if (assoc) for (auto& kv : keys) v.push_back(kv.second);
    else for (auto& kv : idx) v.push_back(kv.second);
    return v;
}

std::vector<std::string> Array::indices() const {
    std::vector<std::string> v;
    if (assoc) for (auto& kv : keys) v.push_back(kv.first);
    else for (auto& kv : idx) v.push_back(std::to_string(kv.first));
    return v;
}

struct Shell::State {
    std::string cwd;
    std::map<std::string, std::string> vars;
    std::map<std::string, Array> arrays;
    std::map<std::string, std::shared_ptr<Node>> funcs;
    std::map<std::string, std::string> aliases, traps;
    std::set<std::string> exported, readonly, integer, namerefs;
    Shell::FdTarget out_fd, err_fd;
    std::string* err_sink = nullptr;
    std::map<int, Shell::FdTarget> fds;
    std::vector<std::string> pos;
    std::string arg0;
    Flags flags;
    std::vector<std::string> dirs;
    std::vector<std::map<std::string, Saved>> frames;
    std::vector<std::string> funcnames;
};

struct JobState {
    Options opt;
    std::unique_ptr<Shell> sh;
    std::shared_ptr<Node> tree;
    Node* node = nullptr;
    std::mutex m;
    std::condition_variable cv;
    bool done = false;
    int status = 0;
};

static const int kMaxFuncDepth = 100;

// What to do instead when a command is not built in.
static std::string not_found_hint(const std::string& cmd) {
    if (cmd == "perl" || cmd == "ruby")
        return "Use python3, node (JavaScript) or lua for scripts, or write the logic as a shell script and run it with bash FILE.";
    if (cmd == "apt" || cmd == "apt-get" || cmd == "npm" || cmd == "pacman" || cmd == "dkp-pacman")
        return "Install Switch homebrew with the appstore or github_install tools, or download files with curl/wget.";
    if (cmd == "7z" || cmd == "rar" || cmd == "unrar")
        return "unzip and tar handle .zip and .tar archives (.tar.gz, .tar.bz2, .tar.xz, .tar.zst); 7z and rar are not available.";
    if (cmd == "reboot" || cmd == "shutdown" || cmd == "poweroff")
        return "Use the power tool.";
    if (cmd == "nano" || cmd == "vim" || cmd == "vi")
        return "Use the edit and write tools.";
    return "Run `help` to list the built-in commands.";
}

// ─── Expansion ───────────────────────────────────────────────────────────────

namespace {

// A field and, per byte, whether it was quoted (quoted glob characters are
// literal).
struct Field {
    std::string s;
    std::string q;
};

struct Acc {
    bool split_mode = true;   // false: expansions are not split (assignments, [[ ]], case)
    std::string ifs_ws = " \t\n", ifs_other;
    std::vector<Field> out;
    Field cur;
    bool have = false;

    void lit(const std::string& t, bool quoted) {
        cur.s += t;
        cur.q.append(t.size(), quoted ? 1 : 0);
        have = true;
    }
    void brk() {
        if (have) out.push_back(std::move(cur));
        cur = Field();
        have = false;
    }
    // A quoted expansion: '\0' separates the fields of "$@" and "${a[@]}".
    void quoted(const std::string& v, bool vanish) {
        if (v.empty()) {
            if (!vanish) have = true;
            return;
        }
        size_t start = 0;
        for (;;) {
            size_t z = v.find('\0', start);
            lit(v.substr(start, z == std::string::npos ? std::string::npos : z - start), true);
            if (z == std::string::npos) break;
            out.push_back(std::move(cur));
            cur = Field();
            have = true;
            start = z + 1;
        }
    }
    // An unquoted expansion: split on IFS.
    void split(const std::string& v) {
        if (!split_mode) {
            std::string t = v;
            std::replace(t.begin(), t.end(), '\0', ' ');
            lit(t, false);
            return;
        }
        auto is_ws = [&](char c) { return c == '\0' || ifs_ws.find(c) != std::string::npos; };
        auto is_other = [&](char c) { return c != '\0' && ifs_other.find(c) != std::string::npos; };
        size_t i = 0;
        while (i < v.size()) {
            char c = v[i];
            if (is_ws(c)) {
                brk();
                while (i < v.size() && is_ws(v[i])) i++;
                if (i < v.size() && is_other(v[i])) {
                    i++;
                    while (i < v.size() && is_ws(v[i])) i++;
                }
                continue;
            }
            if (is_other(c)) {
                out.push_back(std::move(cur));
                cur = Field();
                have = false;
                i++;
                while (i < v.size() && is_ws(v[i])) i++;
                continue;
            }
            cur.s += c;
            cur.q += (char)0;
            have = true;
            i++;
        }
    }
};

std::string escape_pattern(const std::string& s) {
    std::string o;
    for (char c : s) {
        if (strchr("*?[]\\", c)) o += '\\';
        o += c;
    }
    return o;
}

std::string escape_regex(const std::string& s) {
    std::string o;
    for (char c : s) {
        if (strchr(".[]{}()\\*+?^$|", c)) o += '\\';
        o += c;
    }
    return o;
}

size_t utf8_count(const std::string& s) {
    size_t n = 0;
    for (unsigned char c : s)
        if ((c & 0xC0) != 0x80) n++;
    return n;
}

std::vector<uint32_t> to_cps(const std::string& s) {
    std::vector<uint32_t> v;
    size_t i = 0;
    while (i < s.size()) v.push_back(utf8_next(s, i));
    return v;
}

std::string from_cps(const std::vector<uint32_t>& v, size_t a, size_t b) {
    std::string o;
    for (size_t i = a; i < b && i < v.size(); i++) utf8_append(o, v[i]);
    return o;
}

struct Expander {
    Shell& sh;

    void error(const std::string& msg) {
        sh.errout_msg(sh.where() + msg + "\n");
        sh.expand_error = true;
    }
    void fatal(const std::string& msg) {
        error(msg);
        sh.exit_requested = true;
        sh.exit_code = 1;
    }

    Acc acc(bool split) {
        Acc a;
        a.split_mode = split;
        std::string ifs = sh.ifs();
        a.ifs_ws.clear();
        a.ifs_other.clear();
        for (char c : ifs) {
            if (c == ' ' || c == '\t' || c == '\n') a.ifs_ws += c;
            else a.ifs_other += c;
        }
        return a;
    }

    std::string join_list(const std::vector<std::string>& v, bool quoted, bool star) {
        std::string sep(1, '\0');
        if (star && quoted) {
            std::string ifs = sh.ifs();
            sep = sh.isset("IFS") ? (ifs.empty() ? "" : ifs.substr(0, 1)) : " ";
        }
        std::string o;
        for (size_t i = 0; i < v.size(); i++) {
            if (i) o += sep;
            o += v[i];
        }
        return o;
    }

    void emit(Acc& a, const std::string& v, bool quoted, bool vanish = false) {
        if (quoted) a.quoted(v, vanish);
        else a.split(v);
    }

    // Inside an unquoted ${v-word}, the word's unquoted text is split too.
    bool split_plain = false;
    void plain(Acc& a, const std::string& t, bool quoted) {
        if (split_plain && !quoted) a.split(t);
        else a.lit(t, quoted);
    }

    // Walks the text of an expandable segment.
    void walk(const std::string& s, bool quoted, Acc& a) {
        if (sh.stack_low()) { sh.expand_error = true; return; }
        size_t i = 0;
        while (i < s.size()) {
            size_t d = s.find('$', i);
            if (d == std::string::npos) {
                plain(a, s.substr(i), quoted);
                return;
            }
            if (d > i) plain(a, s.substr(i, d - i), quoted);
            i = d;
            if (i + 1 >= s.size()) { a.lit("$", quoted); return; }
            char n = s[i + 1];
            if (n == '(') {
                if (i + 2 < s.size() && s[i + 2] == '(') {
                    size_t m = match_paren(s, i + 1, false);
                    if (m != std::string::npos && s[m - 1] == ')' && match_paren(s, i + 2, false) == m - 1) {
                        std::string expr = str(s.substr(i + 3, m - 1 - (i + 3)));
                        bool ok = true;
                        std::string err;
                        long long v = sh.arith(expr, &ok, &err);
                        if (!ok) { error(err); return; }
                        emit(a, std::to_string(v), quoted);
                        i = m + 1;
                        continue;
                    }
                }
                size_t m = match_paren(s, i + 1, true);
                if (m == std::string::npos) { a.lit("$", quoted); i++; continue; }
                emit(a, cmdsubst(s.substr(i + 2, m - i - 2)), quoted);
                i = m + 1;
                continue;
            }
            if (n == '{') {
                size_t m = match_brace(s, i + 1);
                if (m == std::string::npos) { a.lit("$", quoted); i++; continue; }
                bool vanish = false;
                // Unquoted, the word of ${v-word} and ${v+word} keeps its own
                // quotes: ${2:+-m "$2"} is two fields.
                std::string raw;
                bool chose = false;
                std::string v = param(s.substr(i + 2, m - i - 2), quoted, vanish, quoted ? nullptr : &raw, &chose);
                if (sh.expand_error) return;
                if (chose) {
                    bool was = split_plain;
                    split_plain = true;
                    walk_word(lex_word(raw, false), a);
                    split_plain = was;
                }
                else emit(a, v, quoted, vanish);
                i = m + 1;
                continue;
            }
            if (n == '@' || n == '*') {
                bool vanish = quoted && n == '@' && sh.pos.empty();
                emit(a, join_list(sh.pos, quoted, n == '*'), quoted, vanish);
                i += 2;
                continue;
            }
            if (strchr("?$!#-", n) || isdigit((unsigned char)n)) {
                std::string name(1, n);
                if (isdigit((unsigned char)n) && sh.flags.nounset && !sh.isset(name)) { fatal(name + ": unbound variable"); return; }
                emit(a, sh.get(name), quoted);
                i += 2;
                continue;
            }
            if (isalpha((unsigned char)n) || n == '_') {
                size_t j = i + 1;
                while (j < s.size() && (isalnum((unsigned char)s[j]) || s[j] == '_')) j++;
                std::string name = s.substr(i + 1, j - i - 1);
                if (sh.flags.nounset && !sh.isset(name)) { fatal(name + ": unbound variable"); return; }
                emit(a, sh.get(name), quoted);
                i = j;
                continue;
            }
            a.lit("$", quoted);
            i++;
        }
    }

    static std::string tilde(Shell& sh, const std::string& t) {
        if (t == "~" || starts_with(t, "~/")) return sh.get("HOME") + t.substr(1);
        if (t == "~+" || starts_with(t, "~+/")) return sh.cwd + t.substr(2);
        if (t == "~-" || starts_with(t, "~-/")) return sh.get("OLDPWD") + t.substr(2);
        return t;
    }

    void walk_word(const Word& w, Acc& a) {
        for (size_t si = 0; si < w.segs.size(); si++) {
            const Seg& g = w.segs[si];
            if (g.literal) { a.lit(g.text, true); continue; }
            if (g.quote == '<' || g.quote == '>') { a.lit(sh.procsub(g.text, g.quote), true); continue; }
            if (g.quote == '"') {
                size_t before = a.out.size();
                bool had = a.have;
                walk(g.text, true, a);
                // "" always makes a field.
                if (!a.have && a.out.size() == before && !had && g.text.find('$') == std::string::npos) a.have = true;
                continue;
            }
            std::string text = g.text;
            if (si == 0 && !text.empty() && text[0] == '~') {
                size_t slash = text.find('/');
                std::string head = text.substr(0, slash);
                if (head == "~" || head == "~+" || head == "~-") {
                    a.lit(tilde(sh, head), true);
                    text = slash == std::string::npos ? "" : text.substr(slash);
                    if (text.empty()) continue;
                }
            }
            walk(text, false, a);
        }
    }

    // ── Brace expansion ──

    static bool range_alts(const std::string& in, std::vector<std::string>& alts) {
        size_t d = in.find("..");
        if (d == std::string::npos) return false;
        std::string a = in.substr(0, d), rest = in.substr(d + 2), b = rest, step;
        size_t d2 = rest.find("..");
        if (d2 != std::string::npos) { b = rest.substr(0, d2); step = rest.substr(d2 + 2); }
        auto is_int = [](const std::string& s) {
            if (s.empty()) return false;
            size_t i = (s[0] == '-' || s[0] == '+') ? 1 : 0;
            if (i >= s.size()) return false;
            for (; i < s.size(); i++) if (!isdigit((unsigned char)s[i])) return false;
            return true;
        };
        long long st = 1;
        if (!step.empty()) {
            if (!is_int(step)) return false;
            st = std::llabs(atoll(step.c_str()));
            if (st == 0) st = 1;
        }
        if (is_int(a) && is_int(b)) {
            long long x = atoll(a.c_str()), y = atoll(b.c_str());
            size_t width = 0;
            auto padded = [](const std::string& s) { size_t i = (s[0] == '-') ? 1 : 0; return s.size() > i + 1 && s[i] == '0'; };
            if (padded(a) || padded(b)) width = std::max(a.size(), b.size());
            for (long long v = x; x <= y ? v <= y : v >= y; v += x <= y ? st : -st) {
                std::string n = std::to_string(std::llabs(v));
                size_t w = width ? width - (v < 0 ? 1 : 0) : 0;
                while (n.size() < w) n = "0" + n;
                alts.push_back((v < 0 ? "-" : "") + n);
                if (alts.size() > 100000) break;
            }
            return true;
        }
        if (a.size() == 1 && b.size() == 1 && isalpha((unsigned char)a[0]) && isalpha((unsigned char)b[0])) {
            int x = a[0], y = b[0];
            for (int v = x; x <= y ? v <= y : v >= y; v += x <= y ? (int)st : -(int)st) alts.push_back(std::string(1, (char)v));
            return true;
        }
        return false;
    }

    static size_t skip_dollar(const std::string& t, size_t i) {
        if (t[i] == '$' && i + 1 < t.size()) {
            if (t[i + 1] == '{') { size_t m = match_brace(t, i + 1); return m == std::string::npos ? i : m; }
            if (t[i + 1] == '(') { size_t m = match_paren(t, i + 1, !(i + 2 < t.size() && t[i + 2] == '(')); return m == std::string::npos ? i : m; }
        }
        return i;
    }

    std::vector<Word> brace(const Word& w, int depth = 0) {
        if (depth > 16) return {w};
        for (size_t si = 0; si < w.segs.size(); si++) {
            const Seg& g = w.segs[si];
            if (g.quote || g.literal) continue;
            const std::string& t = g.text;
            for (size_t i = 0; i < t.size(); i++) {
                if (t[i] == '$') { i = skip_dollar(t, i); continue; }
                if (t[i] != '{') continue;
                int dep = 0;
                size_t close = std::string::npos;
                std::vector<size_t> commas;
                for (size_t j = i; j < t.size(); j++) {
                    if (t[j] == '$') { j = skip_dollar(t, j); continue; }
                    if (t[j] == '{') dep++;
                    else if (t[j] == '}') { if (--dep == 0) { close = j; break; } }
                    else if (t[j] == ',' && dep == 1) commas.push_back(j);
                }
                if (close == std::string::npos) break;
                std::vector<std::string> alts;
                if (!commas.empty()) {
                    size_t start = i + 1;
                    commas.push_back(close);
                    for (size_t c : commas) { alts.push_back(t.substr(start, c - start)); start = c + 1; }
                } else if (!range_alts(t.substr(i + 1, close - i - 1), alts)) {
                    continue;
                }
                std::vector<Word> out;
                for (auto& alt : alts) {
                    Word nw = w;
                    nw.segs[si].text = t.substr(0, i) + alt + t.substr(close + 1);
                    auto sub = brace(nw, depth + 1);
                    out.insert(out.end(), sub.begin(), sub.end());
                    if (out.size() > 100000) break;
                }
                return out;
            }
        }
        return {w};
    }

    // ── Words → fields ──

    std::vector<std::string> expand(const Word& w) {
        std::vector<std::string> res;
        for (const Word& bw : brace(w)) {
            Acc a = acc(true);
            walk_word(bw, a);
            if (sh.expand_error) return res;
            a.brk();
            for (auto& f : a.out) glob_field(f, res);
        }
        return res;
    }

    void glob_field(const Field& f, std::vector<std::string>& res) {
        bool magic = false;
        if (!sh.flags.noglob)
            for (size_t i = 0; i < f.s.size(); i++)
                if (!f.q[i] && (f.s[i] == '*' || f.s[i] == '?' || f.s[i] == '[')) { magic = true; break; }
        if (!magic) { res.push_back(f.s); return; }
        std::string pat;
        for (size_t i = 0; i < f.s.size(); i++) {
            if (f.q[i] && strchr("*?[]\\", f.s[i])) pat += '\\';
            pat += f.s[i];
        }
        if (!pattern_has_magic(pat)) { res.push_back(f.s); return; }
        auto m = glob(pat);
        if (m.empty()) {
            if (!sh.flags.nullglob) res.push_back(f.s);
            return;
        }
        res.insert(res.end(), m.begin(), m.end());
    }

    static std::string unescape(const std::string& p) {
        std::string o;
        for (size_t i = 0; i < p.size(); i++) {
            if (p[i] == '\\' && i + 1 < p.size()) i++;
            o += p[i];
        }
        return o;
    }

    std::vector<std::string> glob(const std::string& pattern) {
        bool absolute = !pattern.empty() && pattern[0] == '/';
        std::vector<std::string> segs = split(pattern, '/', false);
        std::vector<std::string> bases = {absolute ? std::string("/") : sh.cwd};
        std::vector<std::string> rels = {absolute ? std::string("/") : std::string("")};
        auto rel_join = [](const std::string& r, const std::string& n) { return r.empty() ? n : (r == "/" ? "/" + n : r + "/" + n); };
        const bool dirs_only = pattern.size() > 1 && pattern.back() == '/';   // "*/" matches folders
        for (size_t k = 0; k < segs.size(); k++) {
            std::vector<std::string> nb, nr;
            const std::string& seg = segs[k];
            bool last = k + 1 == segs.size() && !dirs_only;
            if (seg == "**" && sh.flags.globstar) {
                // Zero or more directories.
                for (size_t b = 0; b < bases.size(); b++) {
                    std::vector<std::pair<std::string, std::string>> stack = {{bases[b], rels[b]}};
                    while (!stack.empty()) {
                        auto cur = stack.back();
                        stack.pop_back();
                        nb.push_back(cur.first);
                        nr.push_back(cur.second);
                        std::vector<vfs::Entry> es;
                        if (!vfs::list_dir(cur.first, es)) continue;
                        for (auto& e : es) {
                            if (e.name[0] == '.' && !sh.flags.dotglob) continue;
                            if (e.is_dir || last) {
                                if (e.is_dir) stack.push_back({vfs::join(cur.first, e.name), rel_join(cur.second, e.name)});
                                else { nb.push_back(vfs::join(cur.first, e.name)); nr.push_back(rel_join(cur.second, e.name)); }
                            }
                        }
                        if (nb.size() > 200000) break;
                    }
                }
                bases.swap(nb);
                rels.swap(nr);
                continue;
            }
            for (size_t b = 0; b < bases.size(); b++) {
                if (!pattern_has_magic(seg)) {
                    std::string name = unescape(seg);
                    std::string p = vfs::join(bases[b], name);
                    if (vfs::exists(p) && (last || vfs::is_dir(p))) {
                        nb.push_back(p);
                        nr.push_back(rel_join(rels[b], name));
                    }
                    continue;
                }
                std::vector<vfs::Entry> entries;
                if (!vfs::list_dir(bases[b], entries)) continue;
                for (auto& e : entries) {
                    if (e.name[0] == '.' && seg[0] != '.' && !sh.flags.dotglob) continue;
                    if (!pattern_match(seg, e.name, sh.flags.nocaseglob)) continue;
                    if (!last && !e.is_dir) continue;
                    nb.push_back(vfs::join(bases[b], e.name));
                    nr.push_back(rel_join(rels[b], e.name));
                }
            }
            bases.swap(nb);
            rels.swap(nr);
            if (bases.empty()) break;
        }
        if (dirs_only) {
            rels.erase(std::remove(rels.begin(), rels.end(), std::string()), rels.end());
            for (auto& r : rels) r += "/";
        }
        std::sort(rels.begin(), rels.end());
        rels.erase(std::unique(rels.begin(), rels.end()), rels.end());
        return rels;
    }

    // ── Words → one string ──

    std::string str(const std::string& text) {
        Acc a = acc(false);
        walk(text, true, a);
        a.brk();
        std::string o;
        for (size_t i = 0; i < a.out.size(); i++) o += (i ? " " : "") + a.out[i].s;
        return o;
    }

    std::string word_str(const Word& w) {
        Acc a = acc(false);
        walk_word(w, a);
        a.brk();
        std::string o;
        for (size_t i = 0; i < a.out.size(); i++) o += (i ? " " : "") + a.out[i].s;
        return o;
    }

    // As a pattern: quoted characters are escaped.
    std::string word_pattern(const Word& w, bool regex = false) {
        Acc a = acc(false);
        walk_word(w, a);
        a.brk();
        std::string o;
        for (size_t f = 0; f < a.out.size(); f++) {
            if (f) o += ' ';
            const Field& fl = a.out[f];
            for (size_t i = 0; i < fl.s.size(); i++) {
                if (fl.q[i]) o += regex ? escape_regex(std::string(1, fl.s[i])) : escape_pattern(std::string(1, fl.s[i]));
                else o += fl.s[i];
            }
        }
        return o;
    }

    std::string heredoc(const std::string& body) {
        Word w;
        Seg cur;
        cur.quote = '"';
        auto push = [&]() {
            if (!cur.text.empty()) { w.segs.push_back(cur); cur = Seg(); cur.quote = '"'; }
        };
        for (size_t i = 0; i < body.size(); i++) {
            char c = body[i];
            if (c == '\\' && i + 1 < body.size() && strchr("$`\\\n", body[i + 1])) {
                if (body[i + 1] != '\n') {
                    push();
                    Seg lit;
                    lit.text = std::string(1, body[i + 1]);
                    lit.literal = true;
                    w.segs.push_back(lit);
                }
                i++;
                continue;
            }
            if (c == '`') {
                size_t e = body.find('`', i + 1);
                if (e != std::string::npos) {
                    cur.text += "$(" + body.substr(i + 1, e - i - 1) + ")";
                    i = e;
                    continue;
                }
            }
            cur.text += c;
        }
        push();
        Acc a = acc(false);
        for (auto& g : w.segs) {
            if (g.literal) a.lit(g.text, true);
            else walk(g.text, true, a);
        }
        a.brk();
        std::string o;
        for (size_t i = 0; i < a.out.size(); i++) o += (i ? " " : "") + a.out[i].s;
        return o;
    }

    std::string cmdsubst(const std::string& inner) {
        std::string t = trim(inner);
        std::string out;
        if (t.size() > 1 && t[0] == '<' && t[1] != '<' && t.find_first_of(";|&\n") == std::string::npos) {
            std::string file = word_str(lex_word(trim(t.substr(1)), false));
            if (!vfs::read_file(vfs::normalize(sh.cwd, file), out)) {
                sh.errout_msg(sh.where() + file + ": No such file or directory\n");
                sh.subst_status = 1;
                return "";
            }
            sh.subst_status = 0;
        } else {
            sh.comsub_level++;
            int saved_base = sh.line_base, saved_line = sh.lineno;
            sh.line_base = sh.lineno > 0 ? sh.lineno - 1 : 0;
            sh.subst_status = sh.subshell(inner, nullptr, false, out);
            sh.line_base = saved_base;
            sh.lineno = saved_line;
            sh.comsub_level--;
        }
        out.erase(std::remove(out.begin(), out.end(), '\0'), out.end());
        while (!out.empty() && out.back() == '\n') out.pop_back();
        return out;
    }

    // ── ${...} ──

    static bool param_ref(const std::string& s) {
        // name, name[sub], digits, or one special character.
        if (s.empty()) return false;
        size_t i = 0;
        if (isalpha((unsigned char)s[0]) || s[0] == '_') {
            while (i < s.size() && (isalnum((unsigned char)s[i]) || s[i] == '_')) i++;
        } else if (isdigit((unsigned char)s[0])) {
            while (i < s.size() && isdigit((unsigned char)s[i])) i++;
        } else if (strchr("@*#?$!-", s[0])) {
            i = 1;
        } else {
            return false;
        }
        if (i < s.size() && s[i] == '[' && s.back() == ']') return true;
        return i == s.size();
    }

    std::string wordval(const std::string& raw, bool quoted) { return word_str(lex_word(raw, quoted)); }
    std::string wordpat(const std::string& raw, bool quoted) { return word_pattern(lex_word(raw, quoted)); }

    // Value of name[sub].
    bool element(const std::string& name, const std::string& sub, std::string& val) {
        if (name == "BASH_SOURCE") {
            long long k = sh.arith(str(sub));
            long long n = (long long)sh.sources.size();
            if (k < 0 || k >= n) return false;
            val = sh.sources[(size_t)(n - 1 - k)];
            return true;
        }
        if (name == "FUNCNAME") {
            long long k = sh.arith(str(sub));
            long long n = (long long)sh.funcnames.size();
            if (k < 0 || k > n) return false;
            val = k == n ? "main" : sh.funcnames[(size_t)(n - 1 - k)];
            return true;
        }
        auto it = sh.arrays.find(name);
        if (it != sh.arrays.end()) {
            const Array& a = it->second;
            if (a.assoc) {
                auto k = a.keys.find(str(sub));
                if (k == a.keys.end()) return false;
                val = k->second;
                return true;
            }
            long long k = sh.arith(str(sub));
            if (k < 0 && !a.idx.empty()) k += a.idx.rbegin()->first + 1;
            auto e = a.idx.find(k);
            if (e == a.idx.end()) return false;
            val = e->second;
            return true;
        }
        if (sh.arith(str(sub)) == 0 && sh.isset(name)) {
            val = sh.get(name);
            return true;
        }
        return false;
    }

    std::vector<std::string> list_of(const std::string& name) {
        if (name == "BASH_SOURCE") return std::vector<std::string>(sh.sources.rbegin(), sh.sources.rend());
        if (name == "FUNCNAME") {
            std::vector<std::string> v(sh.funcnames.rbegin(), sh.funcnames.rend());
            if (!v.empty()) v.push_back("main");
            return v;
        }
        auto it = sh.arrays.find(name);
        if (it != sh.arrays.end()) return it->second.values();
        if (sh.isset(name)) return {sh.get(name)};
        return {};
    }

    std::string remove_affix(const std::string& v, const std::string& pat, bool suffix, bool longest) {
        if (!pattern_has_magic(pat)) {
            std::string lit = unescape(pat);
            if (!suffix && starts_with(v, lit)) return v.substr(lit.size());
            if (suffix && ends_with(v, lit)) return v.substr(0, v.size() - lit.size());
            return v;
        }
        size_t n = v.size();
        if (!suffix) {
            if (longest) {
                for (size_t k = n + 1; k-- > 0;)
                    if (pattern_match(pat, v.substr(0, k))) return v.substr(k);
            } else {
                for (size_t k = 0; k <= n; k++)
                    if (pattern_match(pat, v.substr(0, k))) return v.substr(k);
            }
        } else {
            if (longest) {
                for (size_t k = 0; k <= n; k++)
                    if (pattern_match(pat, v.substr(k))) return v.substr(0, k);
            } else {
                for (size_t k = n + 1; k-- > 0;)
                    if (pattern_match(pat, v.substr(k))) return v.substr(0, k);
            }
        }
        return v;
    }

    std::string replace(const std::string& v, const std::string& pat, const std::string& rep_raw, bool quoted, char mode) {
        // & in the replacement is the matched text (bash 5.2); \& is a literal &.
        std::vector<std::string> pieces;
        {
            std::string cur;
            char q = 0;
            for (size_t i = 0; i < rep_raw.size(); i++) {
                char c = rep_raw[i];
                if (q) {
                    if (c == q) q = 0;
                    cur += c;
                    continue;
                }
                if (c == '\\' && i + 1 < rep_raw.size()) { cur += c; cur += rep_raw[++i]; continue; }
                if (c == '\'' || c == '"') { q = c; cur += c; continue; }
                if (c == '&') { pieces.push_back(cur); cur.clear(); continue; }
                cur += c;
            }
            pieces.push_back(cur);
        }
        std::vector<std::string> parts;
        for (auto& p : pieces) parts.push_back(wordval(p, quoted));
        auto rep = [&](const std::string& m) {
            std::string o = parts[0];
            for (size_t i = 1; i < parts.size(); i++) o += m + parts[i];
            return o;
        };
        bool magic = pattern_has_magic(pat);
        std::string lit = magic ? "" : unescape(pat);
        if (!magic && lit.empty()) {
            // ${v/#/x} and ${v/%/x}: an empty pattern at the start or end.
            if (mode == '#') return rep("") + v;
            if (mode == '%') return v + rep("");
            return v;
        }
        auto match_at = [&](size_t i, bool anchored_end) -> size_t {
            // Longest match starting at i; npos if none.
            if (!magic) {
                if (v.compare(i, lit.size(), lit) == 0 && (!anchored_end || i + lit.size() == v.size())) return lit.size();
                return std::string::npos;
            }
            for (size_t k = v.size() - i + 1; k-- > 0;) {
                if (anchored_end && i + k != v.size()) continue;
                if (pattern_match(pat, v.substr(i, k))) return k;
            }
            return std::string::npos;
        };
        if (mode == '#') {
            size_t k = match_at(0, false);
            return k == std::string::npos ? v : rep(v.substr(0, k)) + v.substr(k);
        }
        if (mode == '%') {
            for (size_t i = 0; i <= v.size(); i++) {
                size_t k = match_at(i, true);
                if (k != std::string::npos) return v.substr(0, i) + rep(v.substr(i, k));
            }
            return v;
        }
        std::string o;
        size_t i = 0;
        bool done = false;
        while (i < v.size()) {
            size_t k = done ? std::string::npos : match_at(i, false);
            if (k != std::string::npos && k > 0) {
                o += rep(v.substr(i, k));
                i += k;
                if (mode != '/') done = true;
                continue;
            }
            o += v[i++];
        }
        return o;
    }

    std::string case_mod(const std::string& v, char op, bool all, const std::string& pat) {
        auto cps = to_cps(v);
        for (size_t i = 0; i < cps.size(); i++) {
            if (!all && i > 0) break;
            uint32_t c = cps[i];
            if (c >= 128) continue;
            std::string ch(1, (char)c);
            if (!pat.empty() && !pattern_match(pat, ch)) continue;
            if (op == '^') cps[i] = (uint32_t)toupper((int)c);
            else if (op == ',') cps[i] = (uint32_t)tolower((int)c);
            else cps[i] = isupper((int)c) ? (uint32_t)tolower((int)c) : (uint32_t)toupper((int)c);
        }
        return from_cps(cps, 0, cps.size());
    }

    std::string param(const std::string& in, bool quoted, bool& vanish, std::string* raw_word = nullptr, bool* chose = nullptr) {
        if (in.empty()) { error("${}: bad substitution"); return ""; }
        size_t p = 0;
        bool length = false, indirect = false;
        if (in[0] == '#' && in.size() > 1 && param_ref(in.substr(1))) { length = true; p = 1; }
        else if (in[0] == '!' && in.size() > 1) { indirect = true; p = 1; }
        std::string name;
        if (p < in.size() && (isalpha((unsigned char)in[p]) || in[p] == '_')) {
            while (p < in.size() && (isalnum((unsigned char)in[p]) || in[p] == '_')) name += in[p++];
        } else if (p < in.size() && isdigit((unsigned char)in[p])) {
            while (p < in.size() && isdigit((unsigned char)in[p])) name += in[p++];
        } else if (p < in.size() && strchr("@*#?$!-", in[p])) {
            name = in[p++];
        } else {
            error("${" + in + "}: bad substitution");
            return "";
        }
        std::string sub;
        bool has_sub = false;
        if (p < in.size() && in[p] == '[') {
            int d = 0;
            size_t close = std::string::npos;
            for (size_t j = p; j < in.size(); j++) {
                if (in[j] == '[') d++;
                else if (in[j] == ']' && --d == 0) { close = j; break; }
            }
            if (close == std::string::npos) { error("${" + in + "}: bad substitution"); return ""; }
            sub = in.substr(p + 1, close - p - 1);
            has_sub = true;
            p = close + 1;
        }
        std::string op = in.substr(p);
        if (!sh.namerefs.empty() && sh.namerefs.count(name)) {
            // ${!ref} of a declare -n reference: the name it holds.
            if (indirect && !has_sub && op.empty()) return sh.vars.count(name) ? sh.vars[name] : "";
            std::string r = sh.ref(name);
            size_t br = r.find('[');
            if (br != std::string::npos && r.back() == ']' && !has_sub) {
                sub = r.substr(br + 1, r.size() - br - 2);
                has_sub = true;
                r = r.substr(0, br);
            }
            name = r;
        }

        if (indirect) {
            if (!has_sub && (op == "*" || op == "@")) {
                std::set<std::string> names;
                for (auto& kv : sh.vars) if (starts_with(kv.first, name)) names.insert(kv.first);
                for (auto& kv : sh.arrays) if (starts_with(kv.first, name)) names.insert(kv.first);
                std::vector<std::string> v(names.begin(), names.end());
                vanish = quoted && op == "@" && v.empty();
                return join_list(v, quoted, op == "*");
            }
            if (has_sub && (sub == "@" || sub == "*")) {
                auto it = sh.arrays.find(name);
                std::vector<std::string> v;
                if (it != sh.arrays.end()) v = it->second.indices();
                else if (sh.isset(name)) v = {"0"};
                vanish = quoted && sub == "@" && v.empty();
                return join_list(v, quoted, sub == "*");
            }
            // ${!ref}: the variable whose name is in ref.
            std::string target;
            if (has_sub) element(name, sub, target);
            else target = sh.get(name);
            if (target.empty()) return "";
            return param(target + op, quoted, vanish, raw_word, chose);
        }

        bool list = false, star = false, set = false;
        std::vector<std::string> vals;
        std::string val;
        if (name == "@" || name == "*") {
            list = true;
            star = name == "*";
            vals = sh.pos;
            set = !vals.empty();
        } else if (has_sub && (sub == "@" || sub == "*")) {
            list = true;
            star = sub == "*";
            vals = list_of(name);
            set = !vals.empty();
        } else if (has_sub) {
            set = element(name, sub, val);
        } else {
            set = sh.isset(name);
            val = sh.get(name);
        }

        if (length) {
            if (list) return std::to_string(vals.size());
            if (!set && sh.flags.nounset) { fatal(name + ": unbound variable"); return ""; }
            return std::to_string(utf8_count(val));
        }

        auto finish = [&](std::vector<std::string> v) {
            if (!list) return v.empty() ? std::string() : v[0];
            vanish = quoted && !star && v.empty();
            return join_list(v, quoted, star);
        };
        auto each = [&](const std::function<std::string(const std::string&)>& f) {
            if (!list) return f(val);
            std::vector<std::string> v;
            for (auto& x : vals) v.push_back(f(x));
            return finish(v);
        };

        if (op.empty()) {
            if (!set && !list && sh.flags.nounset) { fatal(name + ": unbound variable"); return ""; }
            return list ? finish(vals) : val;
        }
        // Defaults: :- - := = :+ + :? ?
        {
            bool colon = op[0] == ':' && op.size() > 1 && strchr("-=+?", op[1]);
            char k = colon ? op[1] : op[0];
            if (colon || strchr("-=+?", k)) {
                std::string word = op.substr(colon ? 2 : 1);
                bool empty = list ? (vals.empty() || (vals.size() == 1 && vals[0].empty())) : val.empty();
                bool use_default = !set || (colon && empty);
                switch (k) {
                    case '-':
                        if (use_default && raw_word) { *raw_word = word; *chose = true; return ""; }
                        if (use_default) return wordval(word, quoted);
                        return list ? finish(vals) : val;
                    case '=': {
                        if (!use_default) return list ? finish(vals) : val;
                        std::string v = wordval(word, quoted);
                        if (list || (!isalpha((unsigned char)name[0]) && name[0] != '_')) { error(name + ": cannot assign in this way"); return ""; }
                        if (has_sub) {
                            Array& a = sh.arrays[name];
                            if (a.assoc) a.keys[str(sub)] = v;
                            else a.idx[sh.arith(str(sub))] = v;
                        } else {
                            std::string err;
                            if (!sh.setvar(name, v, &err)) { error(err); return ""; }
                        }
                        return v;
                    }
                    case '+':
                        if (use_default) return "";
                        if (raw_word) { *raw_word = word; *chose = true; return ""; }
                        return wordval(word, quoted);
                    case '?':
                        if (use_default) {
                            std::string msg = word.empty() ? (colon ? "parameter null or not set" : "parameter not set") : wordval(word, quoted);
                            fatal(name + ": " + msg);
                            return "";
                        }
                        return list ? finish(vals) : val;
                }
            }
        }
        if (op[0] == ':') {
            // ${v:offset} ${v:offset:length}
            std::string rest = op.substr(1);
            int d = 0;
            size_t colon = std::string::npos;
            for (size_t i = 0; i < rest.size(); i++) {
                if (rest[i] == '(') d++;
                else if (rest[i] == ')') d--;
                else if (rest[i] == ':' && d == 0) { colon = i; break; }
            }
            bool ok = true;
            std::string err;
            long long off = sh.arith(str(rest.substr(0, colon)), &ok, &err);
            if (!ok) { error(err); return ""; }
            bool has_len = colon != std::string::npos;
            long long len = has_len ? sh.arith(str(rest.substr(colon + 1)), &ok, &err) : 0;
            if (!ok) { error(err); return ""; }
            if (list) {
                std::vector<std::string> all = vals;
                if (name == "@" || name == "*") all.insert(all.begin(), sh.arg0);
                long long n = (long long)all.size();
                if (off < 0) off += n;
                if (off < 0 || off > n) return finish({});
                long long end = has_len ? (len < 0 ? n + len : off + len) : n;
                end = std::min(end, n);
                std::vector<std::string> v;
                for (long long i = off; i < end; i++) v.push_back(all[(size_t)i]);
                return finish(v);
            }
            auto cps = to_cps(val);
            long long n = (long long)cps.size();
            if (off < 0) off += n;
            if (off < 0 || off > n) return "";
            long long end = has_len ? (len < 0 ? n + len : off + len) : n;
            if (has_len && len < 0 && end < off) { error(rest.substr(colon + 1) + ": substring expression < 0"); return ""; }
            end = std::min(end, n);
            return from_cps(cps, (size_t)off, (size_t)std::max(end, off));
        }
        if (op[0] == '#' || op[0] == '%') {
            bool longest = op.size() > 1 && op[1] == op[0];
            std::string pat = wordpat(op.substr(longest ? 2 : 1), quoted);
            bool suffix = op[0] == '%';
            return each([&](const std::string& x) { return remove_affix(x, pat, suffix, longest); });
        }
        if (op[0] == '/') {
            char mode = '1';
            size_t s = 1;
            if (op.size() > 1 && (op[1] == '/' || op[1] == '#' || op[1] == '%')) { mode = op[1]; s = 2; }
            // The pattern ends at the first unescaped / outside brackets.
            size_t slash = std::string::npos;
            for (size_t i = s; i < op.size(); i++) {
                if (op[i] == '\\') { i++; continue; }
                if (op[i] == '/') { slash = i; break; }
            }
            std::string pat = wordpat(op.substr(s, slash == std::string::npos ? std::string::npos : slash - s), quoted);
            std::string rep = slash == std::string::npos ? "" : op.substr(slash + 1);
            return each([&](const std::string& x) { return replace(x, pat, rep, quoted, mode == '1' ? '1' : mode); });
        }
        if (op[0] == '^' || op[0] == ',' || op[0] == '~') {
            bool all = op.size() > 1 && op[1] == op[0];
            std::string pat = wordpat(op.substr(all ? 2 : 1), quoted);
            return each([&](const std::string& x) { return case_mod(x, op[0], all, pat); });
        }
        if (op.size() == 2 && op[0] == '@') {
            char t = op[1];
            return each([&](const std::string& x) -> std::string {
                switch (t) {
                    case 'Q': return shell_quote(x).empty() ? "''" : (x.empty() ? "''" : "'" + [&] { std::string o; for (char c : x) { if (c == '\'') o += "'\\''"; else o += c; } return o; }() + "'");
                    case 'U': return case_mod(x, '^', true, "");
                    case 'u': return case_mod(x, '^', false, "");
                    case 'L': return case_mod(x, ',', true, "");
                    case 'E': {
                        Word w = lex_word("$'" + [&] { std::string o; for (char c : x) { if (c == '\'') o += "\\'"; else o += c; } return o; }() + "'", false);
                        return w.raw();
                    }
                    case 'a': return sh.arrays.count(name) ? (sh.arrays[name].assoc ? "A" : "a") : (sh.exported.count(name) ? "x" : "");
                    case 'A': return "declare -- " + name + "=" + shell_quote(x);
                    case 'K': return shell_quote(x);
                    default: return x;
                }
            });
        }
        error("${" + in + "}: bad substitution");
        return "";
    }
};

}  // namespace

// ─── Execution ───────────────────────────────────────────────────────────────

Shell::Shell(const Options& o) : cwd(o.cwd.empty() ? "/" : o.cwd), opt(o) {
    vars = o.env;
    for (auto& kv : o.env) exported.insert(kv.first);
    auto def = [&](const char* k, const std::string& v, bool exp) {
        if (!vars.count(k)) {
            vars[k] = v;
            if (exp) exported.insert(k);
        }
    };
    def("HOME", vfs::home(), true);
    def("PATH", "/usr/local/bin:/usr/bin:/bin", true);
    def("SHELL", "/bin/bash", true);
    def("USER", "switch", true);
    def("LOGNAME", "switch", true);
    def("LANG", "C.UTF-8", true);
    def("TERM", "dumb", true);
    def("HOSTNAME", platform::is_switch() ? "nintendo-switch" : "nxsh-host", false);
    def("OSTYPE", platform::is_switch() ? "horizon" : "linux-gnu", false);
    def("MACHTYPE", platform::is_switch() ? "aarch64-nintendo-horizon" : "x86_64-pc-linux-gnu", false);
    def("BASH", "/bin/bash", false);
    def("BASH_VERSION", "5.2.0(1)-nxsh", false);
    def("NXSH_VERSION", "2", false);
    def("IFS", " \t\n", false);
    def("PS4", "+ ", false);
    def("OPTIND", "1", false);
    def("SHLVL", "1", true);
    def("UID", "1000", false);
    def("EUID", "1000", false);
    def("PPID", "1", false);
    def("TMPDIR", vfs::join(vfs::home(), "tmp"), true);
    Array vi;
    const char* parts[] = {"5", "2", "0", "1", "release", "nxsh"};
    for (long long i = 0; i < 6; i++) vi.idx[i] = parts[i];
    arrays["BASH_VERSINFO"] = vi;
    deadline_ms = o.timeout_ms > 0 ? now_ms() + o.timeout_ms : 0;
    start_ms = now_ms();
    out_mu = std::make_shared<std::mutex>();
    write_mu = std::make_shared<std::mutex>();
}

Shell::~Shell() { stop_jobs(); }

// Out of line: the command runner recurses with every function call, and
// these must not add to its frame.
__attribute__((noinline)) std::string Shell::where() const {
    if (script_level == 0) return "nxsh: ";
    std::string name = !sources.empty() && !sources.back().empty() ? sources.back() : arg0;
    return name + ": line " + std::to_string(lineno > 0 ? lineno : 1) + ": ";
}

// builtin_error(): bash's own builtins say where they were run from.
__attribute__((noinline)) void Shell::locate_errors(const std::string& name, std::string& err) const {
    static const std::set<std::string> kBash = {
        "alias", "bg", "bind", "break", "builtin", "caller", "cd", "command", "compgen", "complete", "compopt",
        "continue", "declare", "dirs", "disown", "echo", "enable", "eval", "exec", "exit", "export", "false", "fc",
        "fg", "getopts", "hash", "help", "history", "jobs", "kill", "let", "local", "logout", "mapfile", "popd",
        "printf", "pushd", "pwd", "read", "readarray", "readonly", "return", "set", "shift", "shopt", "source",
        "suspend", "test", "times", "trap", "true", "type", "typeset", "ulimit", "umask", "unalias", "unset", "wait",
        ".", ":", "["};
    if (script_level == 0 || err.empty() || !kBash.count(name)) return;
    const std::string mine = name + ": ", usage = name + ": usage:";
    std::string w = where(), outp;
    size_t i = 0;
    while (i < err.size()) {
        size_t e = err.find('\n', i);
        e = e == std::string::npos ? err.size() : e + 1;
        std::string line = err.substr(i, e - i);
        if (line.compare(0, mine.size(), mine) == 0 && line.compare(0, usage.size(), usage) != 0) outp += w;
        outp += line;
        i = e;
    }
    err = std::move(outp);
}

bool Shell::alive() {
    if (opt.cancel && opt.cancel->load()) { cancelled = true; return false; }
    if (killed.load()) { cancelled = true; return false; }
    if (deadline_ms && now_ms() > deadline_ms) { timed_out = true; return false; }
    return !exit_requested;
}

void Shell::terminal(const std::string& s) {
    if (s.empty()) return;
    if (parent_term) { parent_term->terminal(s); return; }
    std::lock_guard<std::mutex> lk(*out_mu);
    if (opt.on_output) opt.on_output(s);
    if (term.size() >= opt.max_output) { truncated = true; return; }
    if (term.size() + s.size() > opt.max_output) {
        term += utf8_truncate(s, opt.max_output - term.size());
        truncated = true;
        return;
    }
    term += s;
}

static void fd_write(Shell& sh, const Shell::FdTarget& t, const std::string& s) {
    if (t.kind == 3) return;
    if (t.kind == 2) {
        sh.check_write(t.path);
        vfs::write_file(t.path, s, true);
        return;
    }
    sh.terminal(s);
}

void Shell::stdout_write(const std::string& s) {
    if (s.empty()) return;
    if (out_fd.kind == 0) terminal(s);
    else fd_write(*this, out_fd, s);
}

void Shell::errout_msg(const std::string& s) {
    if (s.empty()) return;
    if (err_sink) *err_sink += s;
    else if (err_fd.kind == 2 || err_fd.kind == 3) fd_write(*this, err_fd, s);
    else if (err_fd.kind == 0) stdout_write(s);
    else terminal(s);
}

void Shell::check_write(const std::string& vpath) {
    if (!opt.before_write) return;
    std::lock_guard<std::mutex> lk(*write_mu);
    opt.before_write(vpath);
}

std::string Shell::ifs() {
    auto it = vars.find("IFS");
    return it == vars.end() ? std::string(" \t\n") : it->second;
}

std::string Shell::ref(const std::string& name) const {
    std::string n = name;
    for (int hops = 0; hops < 8 && namerefs.count(n); hops++) {
        auto it = vars.find(n);
        if (it == vars.end() || it->second.empty() || it->second == n) break;
        n = it->second;
    }
    return n;
}

std::string Shell::get(const std::string& name) {
    if (name.empty()) return "";
    if (!namerefs.empty() && namerefs.count(name)) {
        std::string r = ref(name);
        if (r != name) {
            size_t br = r.find('[');
            if (br != std::string::npos && r.back() == ']') {
                auto a = arrays.find(r.substr(0, br));
                if (a == arrays.end()) return "";
                std::string k = r.substr(br + 1, r.size() - br - 2);
                if (a->second.assoc) { auto f = a->second.keys.find(k); return f == a->second.keys.end() ? "" : f->second; }
                auto f = a->second.idx.find(arith(k));
                return f == a->second.idx.end() ? "" : f->second;
            }
            return get(r);
        }
    }
    if (isdigit((unsigned char)name[0])) {
        size_t k = (size_t)atoll(name.c_str());
        if (k == 0) return arg0;
        return k <= pos.size() ? pos[k - 1] : std::string();
    }
    if (name.size() == 1) {
        switch (name[0]) {
            case '?': return std::to_string(last_status);
            case '$': return "1";
            case '!': return last_bg_pid ? std::to_string(last_bg_pid) : std::string();
            case '#': return std::to_string(pos.size());
            case '@': case '*': return join(pos, " ");
            case '-': {
                std::string f = "hB";
                if (flags.errexit) f += 'e';
                if (flags.nounset) f += 'u';
                if (flags.xtrace) f += 'x';
                if (flags.noglob) f += 'f';
                if (flags.noclobber) f += 'C';
                if (flags.allexport) f += 'a';
                return f;
            }
        }
    }
    if (name == "RANDOM") return std::to_string(random_u64() % 32768);
    if (name == "SRANDOM") return std::to_string(random_u64() & 0xffffffffu);
    if (name == "SECONDS") return std::to_string((now_ms() - start_ms) / 1000);
    if (name == "EPOCHSECONDS") return std::to_string((long long)time(nullptr));
    if (name == "EPOCHREALTIME") {
        char b[64];
        snprintf(b, sizeof b, "%.6f",
                 (double)std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::system_clock::now().time_since_epoch()).count() / 1e6);
        return b;
    }
    if (name == "LINENO") return std::to_string(lineno);
    if (name == "PWD") return cwd;
    if (name == "BASHPID") return "1";
    if (name == "FUNCNAME") return funcnames.empty() ? std::string() : funcnames.back();
    auto a = arrays.find(name);
    if (a != arrays.end()) {
        if (a->second.assoc) {
            auto k = a->second.keys.find("0");
            return k == a->second.keys.end() ? std::string() : k->second;
        }
        auto k = a->second.idx.find(0);
        return k == a->second.idx.end() ? std::string() : k->second;
    }
    auto it = vars.find(name);
    return it == vars.end() ? std::string() : it->second;
}

bool Shell::isset(const std::string& name) {
    if (name.empty()) return false;
    if (!namerefs.empty() && namerefs.count(name) && ref(name) != name) return isset(ref(name));
    if (isdigit((unsigned char)name[0])) {
        size_t k = (size_t)atoll(name.c_str());
        return k == 0 || k <= pos.size();
    }
    if (name == "@" || name == "*") return !pos.empty();
    if (name == "!") return last_bg_pid != 0;
    if (name.size() == 1 && strchr("?$#-", name[0])) return true;
    if (name == "RANDOM" || name == "SECONDS" || name == "LINENO" || name == "PWD" || name == "EPOCHSECONDS" ||
        name == "EPOCHREALTIME" || name == "SRANDOM" || name == "BASHPID")
        return true;
    if (name == "FUNCNAME") return !funcnames.empty();
    auto a = arrays.find(name);
    if (a != arrays.end()) return a->second.assoc ? a->second.keys.count("0") > 0 : a->second.idx.count(0) > 0;
    return vars.count(name) > 0;
}

bool Shell::setvar(const std::string& name, const std::string& value, std::string* err) {
    if (!namerefs.empty() && namerefs.count(name) && ref(name) != name) return setvar(ref(name), value, err);
    if (readonly.count(name)) {
        if (err) *err = name + ": readonly variable";
        return false;
    }
    std::string v = value;
    if (v.find('\0') != std::string::npos) v.erase(std::remove(v.begin(), v.end(), '\0'), v.end());
    if (integer.count(name)) v = std::to_string(arith(v));
    if (name == "PWD") { cwd = vfs::normalize(cwd, v); return true; }
    if (name == "RANDOM" || name == "SECONDS" || name == "LINENO") return true;
    auto a = arrays.find(name);
    if (a != arrays.end()) {
        if (a->second.assoc) a->second.keys["0"] = v;
        else a->second.idx[0] = v;
        return true;
    }
    vars[name] = v;
    if (flags.allexport) exported.insert(name);
    return true;
}

void Shell::unsetvar(const std::string& name) {
    if (!namerefs.empty() && namerefs.count(name) && ref(name) != name) return unsetvar(ref(name));
    vars.erase(name);
    arrays.erase(name);
    exported.erase(name);
    integer.erase(name);
}

bool Shell::make_local(const std::string& name) {
    if (frames.empty()) return false;
    auto& f = frames.back();
    if (f.count(name)) return true;
    Saved s;
    auto v = vars.find(name);
    if (v != vars.end()) { s.had_var = true; s.var = v->second; }
    auto a = arrays.find(name);
    if (a != arrays.end()) { s.had_arr = true; s.arr = a->second; }
    s.was_exported = exported.count(name) > 0;
    s.was_ref = namerefs.count(name) > 0;
    f[name] = std::move(s);
    return true;
}

// A Worker's shell (nxsh_worker.cpp) starts as a copy of its parent's.
void copy_shell_state(Shell& to, const Shell& from) { to.restore(from.save()); }

std::unique_ptr<Shell::State> Shell::save() const {
    auto s = std::make_unique<State>();
    s->cwd = cwd;
    s->vars = vars;
    s->arrays = arrays;
    s->funcs = funcs;
    s->aliases = aliases;
    s->traps = traps;
    s->exported = exported;
    s->readonly = readonly;
    s->integer = integer;
    s->namerefs = namerefs;
    s->out_fd = out_fd;
    s->err_fd = err_fd;
    s->err_sink = err_sink;
    s->fds = fds;
    s->pos = pos;
    s->arg0 = arg0;
    s->flags = flags;
    s->dirs = dirs;
    s->frames = frames;
    s->funcnames = funcnames;
    return s;
}

void Shell::restore(std::unique_ptr<State> s) {
    cwd = std::move(s->cwd);
    vars = std::move(s->vars);
    arrays = std::move(s->arrays);
    funcs = std::move(s->funcs);
    aliases = std::move(s->aliases);
    traps = std::move(s->traps);
    exported = std::move(s->exported);
    readonly = std::move(s->readonly);
    integer = std::move(s->integer);
    namerefs = std::move(s->namerefs);
    out_fd = s->out_fd;
    err_fd = s->err_fd;
    err_sink = s->err_sink;
    fds = std::move(s->fds);
    pos = std::move(s->pos);
    arg0 = std::move(s->arg0);
    flags = s->flags;
    dirs = std::move(s->dirs);
    frames = std::move(s->frames);
    funcnames = std::move(s->funcnames);
}

namespace {

// Where a command's output goes.
struct Target {
    int kind = 0;   // 0 stdout of the caller, 1 stderr, 2 file, 3 nowhere
    std::string path;
    bool append = false;
};

struct Redirs {
    Target fd1{0, "", false}, fd2{1, "", false};
    bool in = false;
    std::string in_data;
};

constexpr size_t kJobStack = 1024 * 1024;     // a background job's thread
constexpr size_t kShellStack = 1024 * 1024;   // run()'s own thread

const std::set<std::string>& decl_builtins() {
    static const std::set<std::string> s = {"local", "declare", "typeset", "export", "readonly"};
    return s;
}

// A command as bash prints it for jobs (print_cmd.c): words, "( list )",
// "{ list; }", && and ||, and redirections spelled "> file", "2>&1", "&> f";
// here-documents follow at the end.
// A word as it was written: its quotes put back.
static std::string word_src(const Word& w) {
    std::string s;
    for (auto& g : w.segs) {
        switch (g.quote) {
            case '\'': s += "'" + g.text + "'"; break;
            case '"': s += "\"" + g.text + "\""; break;
            case '\\': s += "\\" + g.text; break;
            case '<': s += "<(" + g.text + ")"; break;
            case '>': s += ">(" + g.text + ")"; break;
            default: s += g.text; break;
        }
    }
    return s;
}

static std::string describe_redir(const Redir& r, std::string& heredocs) {
    const std::string raw = word_src(r.target);
    if (r.op == "&>" || r.op == "&>>") return r.op + " " + raw;
    bool in = r.op[0] == '<';
    std::string pre = (in ? r.fd != 0 : r.fd != 1) ? std::to_string(r.fd) : "";
    if (r.op == "<<") {
        std::string delim;
        for (char ch : raw)
            if (ch != '\'' && ch != '"' && ch != '\\') delim += ch;
        heredocs += "\n" + r.body + delim + "\n";
        return pre + "<<" + raw;
    }
    if (r.op == "<<<") return pre + "<<< " + raw;
    if (r.op == ">&" || r.op == "<&") {
        if (r.close) return pre + r.op + "-";
        if (r.dup >= 0) return pre + r.op + std::to_string(r.dup);
        return pre + r.op + " " + raw;
    }
    return pre + (r.clobber ? ">|" : r.op) + " " + raw;
}

static std::string describe_node(Node* n, std::string& heredocs) {
    if (!n) return "";
    std::string s;
    switch (n->kind) {
        case Node::Simple: {
            std::vector<std::string> w;
            for (auto& a : n->assigns) w.push_back(a.name + "=" + word_src(a.value));
            for (auto& x : n->words) w.push_back(word_src(x));
            s = join(w, " ");
            break;
        }
        case Node::Pipeline: {
            std::vector<std::string> w;
            for (auto& k : n->kids) w.push_back(describe_node(k.get(), heredocs));
            s = join(w, " | ");
            break;
        }
        case Node::AndOr: {
            for (size_t i = 0; i < n->kids.size(); i++) {
                if (i) s += " " + (i - 1 < n->ops.size() ? n->ops[i - 1] : std::string("&&")) + " ";
                s += describe_node(n->kids[i].get(), heredocs);
            }
            break;
        }
        case Node::List: {
            std::vector<std::string> w;
            for (auto& k : n->kids) w.push_back(describe_node(k.get(), heredocs));
            s = join(w, "; ");
            break;
        }
        case Node::Group: {
            std::string inner = n->kids.empty() ? "" : describe_node(n->kids[0].get(), heredocs);
            s = n->negate ? "( " + inner + " )" : "{ " + inner + "; }";
            break;
        }
        default: s = "..."; break;
    }
    for (auto& r : n->redirs) s += " " + describe_redir(r, heredocs);
    return s;
}

std::string describe(Node* n) {
    std::string heredocs;
    std::string s = describe_node(n, heredocs);
    return s + heredocs;
}

struct Exec {
    Shell& sh;
    Expander ex{sh};
    std::shared_ptr<Node> tree;   // keeps nodes alive for background jobs

    explicit Exec(Shell& s) : sh(s) {}

    void errout(const std::string& s) { sh.errout_msg(s); }
    void flush(std::string& out) {
        if (&out == sh.top_out && !out.empty()) {
            sh.stdout_write(out);
            out.clear();
        }
    }

    int run(Node* n, const std::string* in, bool has_in, std::string& out) {
        if (!sh.alive()) return sh.timed_out || sh.cancelled ? 130 : sh.exit_code;
        if (sh.stack_low()) return 2;
        switch (n->kind) {
            case Node::List: {
                int st = 0;
                for (size_t i = 0; i < n->kids.size(); i++) {
                    if (i < n->bg.size() && n->bg[i]) st = background(n->kids[i].get());
                    else st = run(n->kids[i].get(), in, has_in, out);
                    flush(out);
                    if (sh.exit_requested || sh.break_depth || sh.continue_depth || sh.return_flag || !sh.alive()) break;
                }
                return st;
            }
            case Node::AndOr: {
                size_t last = n->kids.size() - 1;
                if (last) sh.cond_depth++;
                int st = run(n->kids[0].get(), in, has_in, out);
                if (last) sh.cond_depth--;
                for (size_t i = 1; i <= last; i++) {
                    if (sh.exit_requested || sh.break_depth || sh.continue_depth || sh.return_flag || !sh.alive()) break;
                    bool want = n->ops[i - 1] == "&&" ? st == 0 : st != 0;
                    if (!want) continue;
                    if (i < last) sh.cond_depth++;
                    st = run(n->kids[i].get(), in, has_in, out);
                    if (i < last) sh.cond_depth--;
                }
                sh.last_status = st;
                return st;
            }
            case Node::Pipeline: return pipeline(n, in, has_in, out);
            case Node::Simple: return simple(n, in, has_in, out);
            case Node::If:
                return with_redirs(n, in, has_in, out, [&](const std::string* i2, bool h2, std::string& o2) {
                    size_t pairs = (n->kids.size() - (n->has_else ? 1 : 0)) / 2;
                    for (size_t k = 0; k < pairs; k++) {
                        sh.cond_depth++;
                        int c = run(n->kids[2 * k].get(), i2, h2, o2);
                        sh.cond_depth--;
                        if (!sh.alive() || sh.return_flag || sh.break_depth || sh.continue_depth) return c;
                        if (c == 0) return run(n->kids[2 * k + 1].get(), i2, h2, o2);
                    }
                    if (n->has_else) return run(n->kids.back().get(), i2, h2, o2);
                    return 0;
                });
            case Node::For: {
                sh.loop_depth++;
                int st = for_loop(n, in, has_in, out);
                sh.loop_depth--;
                return st;
            }
            case Node::While:
                return with_redirs(n, in, has_in, out, [&](const std::string* i2, bool h2, std::string& o2) {
                    int st = 0;
                    sh.loop_depth++;
                    struct Dec { int& d; ~Dec() { d--; } } dec{sh.loop_depth};
                    for (;;) {
                        if (!sh.alive()) break;
                        sh.cond_depth++;
                        int c = run(n->kids[0].get(), i2, h2, o2);
                        sh.cond_depth--;
                        if (sh.return_flag || sh.exit_requested) break;
                        if (sh.break_depth) { sh.break_depth--; break; }
                        bool go = n->until ? c != 0 : c == 0;
                        if (!go) break;
                        st = run(n->kids[1].get(), i2, h2, o2);
                        if (sh.break_depth) { sh.break_depth--; break; }
                        if (sh.continue_depth) {
                            if (--sh.continue_depth > 0) break;
                            continue;
                        }
                        if (sh.exit_requested || sh.return_flag) break;
                    }
                    return st;
                });
            case Node::Group: {
                if (!n->negate)
                    return with_redirs(n, in, has_in, out, [&](const std::string* i2, bool h2, std::string& o2) { return run(n->kids[0].get(), i2, h2, o2); });
                return subshell_group(n, in, has_in, out);
            }
            case Node::Case:
                return with_redirs(n, in, has_in, out, [&](const std::string* i2, bool h2, std::string& o2) {
                    std::string subject = ex.word_str(n->words[0]);
                    if (sh.expand_error) return 1;
                    int st = 0;
                    bool fall = false;
                    for (size_t k = 0; k < n->kids.size(); k++) {
                        bool m = fall;
                        if (!m)
                            for (auto& p : n->pats[k])
                                if (pattern_match(ex.word_pattern(p), subject, sh.flags.nocasematch)) { m = true; break; }
                        if (!m) continue;
                        st = run(n->kids[k].get(), i2, h2, o2);
                        if (sh.return_flag || sh.break_depth || sh.continue_depth || sh.exit_requested) break;
                        if (n->ops[k] == ";;") break;
                        fall = n->ops[k] == ";&";
                    }
                    sh.last_status = st;
                    return st;
                });
            case Node::Func:
                sh.funcs[n->var] = n->body;
                sh.func_src[n->var] = sh.sources.empty() ? std::string() : sh.sources.back();
                sh.last_status = 0;
                return 0;
            case Node::Cond:
                return with_redirs(n, in, has_in, out, [&](const std::string*, bool, std::string&) {
                    sh.expand_error = false;
                    int st = cond(n->cond.get());
                    if (sh.expand_error) st = 1;
                    sh.last_status = st;
                    return st;
                });
            case Node::Arith:
                return with_redirs(n, in, has_in, out, [&](const std::string*, bool, std::string&) {
                    sh.expand_error = false;
                    std::string e = ex.str(n->text);
                    if (sh.expand_error) return 1;
                    bool ok = true;
                    std::string err;
                    long long v = sh.arith(e, &ok, &err);
                    if (!ok) { errout(sh.where() + err + "\n"); sh.last_status = 1; return 1; }
                    if (sh.flags.xtrace) errout(sh.get("PS4") + "(( " + e + " ))\n");
                    int st = v != 0 ? 0 : 1;
                    sh.last_status = st;
                    return st;
                });
        }
        return 0;
    }

    // Out of line, as subshell() below: run() recurses with every function
    // call and must keep a small frame.
    // ( list ): a copy of the shell.
    __attribute__((noinline)) int subshell_group(Node* n, const std::string* in, bool has_in, std::string& out) {
        auto saved = sh.save();
        auto saved_jobs = sh.enter_sub();
        int st = with_redirs(n, in, has_in, out, [&](const std::string* i2, bool h2, std::string& o2) { return run(n->kids[0].get(), i2, h2, o2); });
        sh.leave_sub(saved_jobs);
        if (sh.exit_requested) { sh.exit_requested = false; st = sh.exit_code; }
        if (sh.return_flag) { sh.return_flag = false; st = sh.return_code; }
        sh.break_depth = sh.continue_depth = 0;
        sh.restore(std::move(saved));
        sh.last_status = st;
        return st;
    }

    __attribute__((noinline)) int pipeline(Node* n, const std::string* in, bool has_in, std::string& out) {
        int64_t t0 = n->timed ? now_ms() : 0;
        if (n->negate) sh.cond_depth++;
        int st = 0;
        std::vector<int> statuses;
        if (n->kids.size() == 1) {
            st = run(n->kids[0].get(), in, has_in, out);
            statuses.push_back(st);
        } else {
            // Every stage runs in a subshell, like bash.
            std::string data;
            const std::string* cur_in = in;
            bool cur_has = has_in;
            for (size_t i = 0; i < n->kids.size(); i++) {
                std::string stage;
                bool last = i + 1 == n->kids.size();
                auto saved = sh.save();
                auto saved_jobs = sh.enter_sub();
                int s = run(n->kids[i].get(), cur_in, cur_has, last ? out : stage);
                sh.leave_sub(saved_jobs);
                if (sh.exit_requested) { sh.exit_requested = false; s = sh.exit_code; }
                if (sh.return_flag) { sh.return_flag = false; s = sh.return_code; }
                sh.break_depth = sh.continue_depth = 0;
                sh.restore(std::move(saved));
                statuses.push_back(s);
                st = s;
                if (!last) {
                    sh.read_pos.erase(&data);
                    data.swap(stage);
                    cur_in = &data;
                    cur_has = true;
                }
                if (!sh.alive()) break;
            }
            sh.read_pos.erase(&data);
            if (sh.flags.pipefail)
                for (int s : statuses)
                    if (s != 0) st = s;
        }
        if (n->negate) {
            sh.cond_depth--;
            st = st == 0 ? 1 : 0;
        }
        Array ps;
        for (size_t i = 0; i < statuses.size(); i++) ps.idx[(long long)i] = std::to_string(statuses[i]);
        sh.arrays["PIPESTATUS"] = ps;
        if (n->timed) {
            int64_t ms = now_ms() - t0;
            char b[128];
            snprintf(b, sizeof b, "\nreal\t%lldm%lld.%03llds\nuser\t0m0.000s\nsys\t0m0.000s\n", (long long)(ms / 60000),
                     (long long)(ms / 1000 % 60), (long long)(ms % 1000));
            errout(b);
        }
        sh.last_status = st;
        if (st != 0 && !n->negate && sh.cond_depth == 0 && !sh.exit_requested && !sh.return_flag && sh.alive()) {
            Node* last = n->kids.back().get();
            bool counts = last->kind == Node::Simple || (last->kind == Node::Group && last->negate) || n->kids.size() > 1;
            if (counts) {
                if (sh.traps.count("ERR") && !sh.in_trap) {
                    sh.in_trap = true;
                    sh.eval(sh.traps["ERR"], nullptr, false, out);
                    sh.in_trap = false;
                    sh.last_status = st;
                }
                if (sh.flags.errexit) {
                    sh.exit_requested = true;
                    sh.exit_code = st;
                }
            }
        }
        return st;
    }

    int for_loop(Node* n, const std::string* in, bool has_in, std::string& out) {
        if (n->arith_for) {
            return with_redirs(n, in, has_in, out, [&](const std::string* i2, bool h2, std::string& o2) {
                auto ar = [&](const std::string& e, long long dflt) -> long long {
                    if (trim(e).empty()) return dflt;
                    bool ok = true;
                    std::string err;
                    long long v = sh.arith(ex.str(e), &ok, &err);
                    if (!ok) { errout(sh.where() + err + "\n"); sh.exit_requested = !sh.exit_requested ? false : true; return 0; }
                    return v;
                };
                int st = 0;
                ar(n->a_init, 0);
                for (;;) {
                    if (!sh.alive()) break;
                    if (ar(n->a_cond, 1) == 0) break;
                    st = run(n->kids[0].get(), i2, h2, o2);
                    if (sh.break_depth) { sh.break_depth--; break; }
                    if (sh.continue_depth && --sh.continue_depth > 0) break;
                    if (sh.exit_requested || sh.return_flag) break;
                    ar(n->a_step, 0);
                }
                return st;
            });
        }
        std::vector<std::string> items;
        if (n->has_in) {
            for (auto& w : n->items) {
                auto f = ex.expand(w);
                if (sh.expand_error) return 1;
                items.insert(items.end(), f.begin(), f.end());
            }
        } else {
            items = sh.pos;
        }
        if (n->text == "select") return select_loop(n, items, in, has_in, out);
        return with_redirs(n, in, has_in, out, [&](const std::string* i2, bool h2, std::string& o2) {
            int st = 0;
            for (auto& it : items) {
                if (!sh.alive()) break;
                std::string err;
                if (!sh.setvar(n->var, it, &err)) { errout(sh.where() + err + "\n"); return 1; }
                st = run(n->kids[0].get(), i2, h2, o2);
                if (sh.break_depth) { sh.break_depth--; break; }
                if (sh.continue_depth) {
                    if (--sh.continue_depth > 0) break;
                    continue;
                }
                if (sh.exit_requested || sh.return_flag) break;
            }
            return st;
        });
    }

    // select NAME in ITEMS: a numbered menu on stderr, then one line of
    // stdin per round, until break or the end of the input.
    int select_loop(Node* n, const std::vector<std::string>& items, const std::string* in, bool has_in, std::string& out) {
        return with_redirs(n, in, has_in, out, [&](const std::string* i2, bool h2, std::string& o2) {
            int st = 0;
            static const std::string kNone;
            const std::string& data = (h2 && i2) ? *i2 : kNone;
            bool menu = true;
            for (;;) {
                if (!sh.alive()) break;
                if (menu) {
                    std::string m;
                    for (size_t k = 0; k < items.size(); k++) m += std::to_string(k + 1) + ") " + items[k] + "\n";
                    errout(m);
                }
                std::string ps3 = sh.isset("PS3") ? sh.get("PS3") : "#? ";
                errout(ps3);
                size_t& pos = sh.read_pos[&data];
                if (pos >= data.size()) { o2 += "\n"; st = 1; break; }   // bash ends the prompt line on stdout
                size_t nl = data.find('\n', pos);
                std::string line = data.substr(pos, nl == std::string::npos ? std::string::npos : nl - pos);
                pos = nl == std::string::npos ? data.size() : nl + 1;
                sh.setvar("REPLY", line);
                if (trim(line).empty()) { menu = true; continue; }
                menu = false;
                long long k = atoll(trim(line).c_str());
                std::string err;
                if (!sh.setvar(n->var, (k >= 1 && (size_t)k <= items.size()) ? items[(size_t)k - 1] : "", &err)) {
                    errout(sh.where() + err + "\n");
                    return 1;
                }
                st = run(n->kids[0].get(), i2, h2, o2);
                if (sh.break_depth) { sh.break_depth--; break; }
                if (sh.continue_depth) {
                    if (--sh.continue_depth > 0) break;
                    continue;
                }
                if (sh.exit_requested || sh.return_flag) break;
            }
            sh.read_pos.erase(&data);
            return st;
        });
    }

    // ── [[ ]] ──

    bool unary(const std::string& op, const std::string& a) {
        if (op == "-n") return !a.empty();
        if (op == "-z") return a.empty();
        if (op == "-v") {
            size_t b = a.find('[');
            if (b != std::string::npos && a.back() == ']') {
                std::string v;
                if (a.substr(b + 1, a.size() - b - 2) == "@" || a.substr(b + 1, a.size() - b - 2) == "*") return !ex.list_of(a.substr(0, b)).empty();
                return ex.element(a.substr(0, b), a.substr(b + 1, a.size() - b - 2), v);
            }
            return sh.isset(a) || sh.arrays.count(a);
        }
        if (op == "-o") {
            if (a == "errexit") return sh.flags.errexit;
            if (a == "nounset") return sh.flags.nounset;
            if (a == "xtrace") return sh.flags.xtrace;
            if (a == "pipefail") return sh.flags.pipefail;
            if (a == "noglob") return sh.flags.noglob;
            return false;
        }
        if (op == "-t") return false;
        if (a == "/dev/null" || a == "/dev/stdin" || a == "/dev/stdout" || a == "/dev/stderr") return op == "-e" || op == "-a" || op == "-r" || op == "-w" || op == "-c";
        std::string p = vfs::normalize(sh.cwd, a);
        vfs::Stat st = vfs::stat(p);
        if (op == "-e" || op == "-a") return st.exists;
        if (op == "-f") return st.exists && !st.is_dir;
        if (op == "-d") return st.exists && st.is_dir;
        if (op == "-s") return st.exists && (st.is_dir || st.size > 0);
        if (op == "-r" || op == "-O" || op == "-G") return st.exists;
        if (op == "-w") return st.exists && vfs::writable(p);
        if (op == "-x") return st.exists && (st.is_dir || ends_with(p, ".sh") || ends_with(p, ".nro"));
        return false;
    }

    int cond(CondE* e) {
        if (!e) return 1;
        switch (e->kind) {
            case CondE::And: {
                int l = cond(e->l.get());
                if (l != 0) return l;
                return cond(e->r.get());
            }
            case CondE::Or: {
                int l = cond(e->l.get());
                if (l == 0 || l == 2) return l;
                return cond(e->r.get());
            }
            case CondE::Not: {
                int l = cond(e->l.get());
                return l == 2 ? 2 : (l == 0 ? 1 : 0);
            }
            case CondE::Word1: return ex.word_str(e->a).empty() ? 1 : 0;
            case CondE::Unary: return unary(e->op, ex.word_str(e->a)) ? 0 : 1;
            case CondE::Binary: break;
        }
        const std::string& op = e->op;
        std::string a = ex.word_str(e->a);
        if (op == "==" || op == "=" || op == "!=") {
            bool m = pattern_match(ex.word_pattern(e->b), a, sh.flags.nocasematch);
            return (op == "!=" ? !m : m) ? 0 : 1;
        }
        if (op == "=~") {
            // bash: regcomp(REG_EXTENDED [| REG_ICASE]) and regexec; a bad
            // pattern is status 2 without a message, BASH_REMATCH untouched.
            std::string re = ex.word_pattern(e->b, true);
            int fl = Regex::kExtended | Regex::kParenOrd;
            if (sh.flags.nocasematch) fl |= Regex::kIcase;
            if (locale_is_utf8(sh.get("LC_ALL"), sh.get("LC_CTYPE"), sh.get("LANG"))) fl |= Regex::kUtf8;
            Regex rx;
            std::string err;
            if (!rx.compile(re, fl, err)) return 2;
            std::vector<long> m;
            Array br;
            bool ok = rx.search(a.data(), a.size(), 0, &m);
            if (ok)
                for (size_t i = 0; i + 1 < m.size(); i += 2)
                    br.idx[(long long)(i / 2)] = m[i] < 0 ? std::string() : a.substr(m[i], m[i + 1] - m[i]);
            sh.arrays["BASH_REMATCH"] = br;
            return ok ? 0 : 1;
        }
        std::string b = ex.word_str(e->b);
        if (op == "<") return a < b ? 0 : 1;
        if (op == ">") return a > b ? 0 : 1;
        if (op == "-nt" || op == "-ot" || op == "-ef") {
            vfs::Stat x = vfs::stat(vfs::normalize(sh.cwd, a)), y = vfs::stat(vfs::normalize(sh.cwd, b));
            if (op == "-nt") return x.exists && (!y.exists || x.mtime > y.mtime) ? 0 : 1;
            if (op == "-ot") return y.exists && (!x.exists || x.mtime < y.mtime) ? 0 : 1;
            return x.exists && vfs::normalize(sh.cwd, a) == vfs::normalize(sh.cwd, b) ? 0 : 1;
        }
        bool ok1 = true, ok2 = true;
        std::string err;
        long long x = sh.arith(a, &ok1, &err), y = sh.arith(b, &ok2, &err);
        if (!ok1 || !ok2) { errout(sh.where() + err + "\n"); return 2; }
        if (op == "-eq") return x == y ? 0 : 1;
        if (op == "-ne") return x != y ? 0 : 1;
        if (op == "-lt") return x < y ? 0 : 1;
        if (op == "-le") return x <= y ? 0 : 1;
        if (op == "-gt") return x > y ? 0 : 1;
        if (op == "-ge") return x >= y ? 0 : 1;
        return 2;
    }

    // ── Redirects ──

    template <typename F>
    int with_redirs(Node* n, const std::string* in, bool has_in, std::string& out, F body) {
        if (n->redirs.empty()) return body(in, has_in, out);
        size_t mark = sh.procsubs.size();
        struct Finish {
            Shell& sh;
            size_t mark;
            std::string& out;
            ~Finish() { if (sh.procsubs.size() > mark) sh.finish_procsubs(mark, out); }
        } finish{sh, mark, out};
        Redirs r;
        if (!resolve(n->redirs, r)) { sh.last_status = 1; return 1; }
        std::string captured, errbuf;
        std::string* saved_sink = sh.err_sink;
        sh.err_sink = err_target(r, captured, errbuf);
        int st = body(r.in ? &r.in_data : in, r.in || has_in, captured);
        sh.err_sink = saved_sink;
        sh.read_pos.erase(&r.in_data);
        route(captured, errbuf, out, r);
        return st;
    }

    std::string* err_target(const Redirs& r, std::string& obuf, std::string& ebuf) {
        if (r.fd2.kind == 1) return sh.err_sink;
        if (r.fd2.kind == 0 && r.fd1.kind == 0) return &obuf;
        if (r.fd2.kind == 2 && r.fd1.kind == 2 && r.fd1.path == r.fd2.path) return &obuf;
        return &ebuf;
    }

    bool resolve(const std::vector<Redir>& rs, Redirs& r) {
        for (const auto& rd : rs) {
            if (rd.close) {
                if (rd.fd == 1) r.fd1 = Target{3, "", false};
                else if (rd.fd == 2) r.fd2 = Target{3, "", false};
                continue;
            }
            if (rd.dup >= 0) {
                Target src = rd.dup == 1 ? r.fd1 : rd.dup == 2 ? r.fd2 : Target{3, "", false};
                if (rd.dup == 0) continue;
                if (rd.dup >= 3) {
                    auto it = sh.fds.find(rd.dup);
                    if (it == sh.fds.end()) { errout(sh.where() + std::to_string(rd.dup) + ": Bad file descriptor\n"); return false; }
                    src = Target{it->second.kind, it->second.path, true};
                }
                if (rd.fd == 1) r.fd1 = src;
                else if (rd.fd == 2) r.fd2 = src;
                continue;
            }
            if (rd.op == "<<") {
                if (rd.fd != 0) continue;
                r.in = true;
                r.in_data = rd.expand ? ex.heredoc(rd.body) : rd.body;
                if (sh.expand_error) return false;
                continue;
            }
            if (rd.op == "<<<") {
                if (rd.fd != 0) continue;
                r.in = true;
                r.in_data = ex.word_str(rd.target) + "\n";
                if (sh.expand_error) return false;
                continue;
            }
            auto f = ex.expand(rd.target);
            if (sh.expand_error) return false;
            if (f.size() != 1) {
                errout(sh.where() + rd.target.raw() + ": ambiguous redirect\n");
                return false;
            }
            const std::string& name = f[0];
            if (rd.op == "<") {
                if (rd.fd != 0) continue;
                r.in = true;
                if (name == "/dev/null" || name == "/dev/zero") { r.in_data.clear(); continue; }
                if (name == "/dev/stdin") { r.in = false; continue; }
                std::string p = vfs::normalize(sh.cwd, name);
                if (vfs::is_dir(p)) { errout(sh.where() + name + ": Is a directory\n"); return false; }
                if (!vfs::read_file(p, r.in_data)) { errout(sh.where() + name + ": No such file or directory\n"); return false; }
                continue;
            }
            Target t;
            if (name == "/dev/null") t.kind = 3;
            else if (name == "/dev/stderr" || name == "/dev/tty") t.kind = 1;
            else if (name == "/dev/stdout") t = r.fd1;
            else {
                t.kind = 2;
                t.path = vfs::normalize(sh.cwd, name);
                t.append = rd.op == ">>" || rd.op == "&>>";
                if (vfs::is_dir(t.path)) { errout(sh.where() + name + ": Is a directory\n"); return false; }
                if (sh.flags.noclobber && rd.op == ">" && !rd.clobber && vfs::exists(t.path)) {
                    errout(sh.where() + name + ": cannot overwrite existing file\n");
                    return false;
                }
            }
            if (rd.op == "&>" || rd.op == "&>>") { r.fd1 = t; r.fd2 = t; }
            else if (rd.fd == 1) r.fd1 = t;
            else if (rd.fd == 2) r.fd2 = t;
            else if (t.kind == 2) write_target(t.path, "", t.append);
        }
        return true;
    }

    // `exec` with only redirects: they stay for the rest of the script.
    // out: where this command's stdout goes. Inside a redirection (a script
    // run with 2>/dev/null, a block with 2>file) stderr follows err_sink, so
    // `exec 2>&1` points err_sink at stdout; the redirection puts it back
    // when it ends, as bash restores the descriptors it saved.
    int exec_redirs(const std::vector<Redir>& rs, std::string& out) {
        for (const auto& rd : rs) {
            int fd = (rd.op == "&>" || rd.op == "&>>") ? -1 : rd.fd;
            if (rd.op == "<" || rd.op == "<<" || rd.op == "<<<" || fd == 0) continue;
            Shell::FdTarget t;
            if (rd.close) {
                if (fd >= 3) sh.fds.erase(fd);
                else if (fd == 1) sh.out_fd = {3, ""};
                else if (fd == 2) sh.err_fd = {3, ""};
                continue;
            }
            if (rd.dup >= 0) {
                if (rd.dup == 1) t = sh.out_fd;
                else if (rd.dup == 2) t = sh.err_fd;
                else if (rd.dup >= 3) {
                    auto it = sh.fds.find(rd.dup);
                    if (it == sh.fds.end()) { errout(sh.where() + std::to_string(rd.dup) + ": Bad file descriptor\n"); return 1; }
                    t = it->second;
                } else continue;
            } else {
                auto f = ex.expand(rd.target);
                if (sh.expand_error) return 1;
                if (f.size() != 1) { errout(sh.where() + rd.target.raw() + ": ambiguous redirect\n"); return 1; }
                const std::string& name = f[0];
                if (name == "/dev/null") t = {3, ""};
                else if (name == "/dev/stderr" || name == "/dev/tty") t = {1, ""};
                else if (name == "/dev/stdout") t = sh.out_fd;
                else {
                    t = {2, vfs::normalize(sh.cwd, name)};
                    if (vfs::is_dir(t.path)) { errout(sh.where() + name + ": Is a directory\n"); return 1; }
                    bool append = rd.op == ">>" || rd.op == "&>>";
                    if (sh.flags.noclobber && !append && !rd.clobber && vfs::exists(t.path)) {
                        errout(sh.where() + name + ": cannot overwrite existing file\n");
                        return 1;
                    }
                    if (!append || !vfs::exists(t.path)) write_target(t.path, "", false);
                }
            }
            if ((fd == 2 || fd == -1) && sh.err_sink) {
                if (fd == 2 && rd.dup == 1 && sh.out_fd.kind == 0) { sh.err_sink = &out; continue; }
                if (fd == 2 && rd.dup == 2) continue;
                sh.err_sink = nullptr;   // from here on err_fd decides
            }
            if (fd == -1) { sh.out_fd = t; sh.err_fd = t; }
            else if (fd == 1) sh.out_fd = t;
            else if (fd == 2) sh.err_fd = t;
            else sh.fds[fd] = t;
        }
        return 0;
    }

    void write_target(const std::string& path, const std::string& data, bool append) {
        sh.check_write(path);
        std::string err;
        if (!vfs::write_file(path, data, append, &err)) errout(sh.where() + path + ": " + err + "\n");
    }

    void deliver(const Target& t, const std::string& data, std::string& out) {
        switch (t.kind) {
            case 0: out += data; break;
            case 1: errout(data); break;
            case 2: write_target(t.path, data, t.append); break;
            default: break;
        }
    }

    void route(const std::string& o, const std::string& e, std::string& out, const Redirs& r) {
        if (r.fd1.kind == 2 && r.fd2.kind == 2 && r.fd1.path == r.fd2.path) {
            write_target(r.fd1.path, o + e, r.fd1.append);
            return;
        }
        deliver(r.fd1, o, out);
        if (!e.empty() || r.fd2.kind == 2) deliver(r.fd2, e, out);
    }

    // ── Assignments ──

    bool assign(const Assign& a) {
        if (!sh.namerefs.empty() && sh.namerefs.count(a.name) && sh.ref(a.name) != a.name) {
            Assign b = a;
            b.name = sh.ref(a.name);
            size_t br = b.name.find('[');
            if (br != std::string::npos && b.name.back() == ']' && !a.has_sub) {
                b.sub = b.name.substr(br + 1, b.name.size() - br - 2);
                b.has_sub = true;
                b.name = b.name.substr(0, br);
            }
            return assign(b);
        }
        std::string err;
        if (sh.readonly.count(a.name)) { errout(sh.where() + a.name + ": readonly variable\n"); return false; }
        if (a.value.is_array) {
            auto ex_it = sh.arrays.find(a.name);
            Array na;
            na.assoc = ex_it != sh.arrays.end() && ex_it->second.assoc;
            if (a.append) {
                if (ex_it != sh.arrays.end()) na = ex_it->second;
                else if (sh.vars.count(a.name)) na.idx[0] = sh.vars[a.name];
            }
            long long next = na.idx.empty() ? 0 : na.idx.rbegin()->first + 1;
            std::vector<std::string> pending;   // assoc arrays: key value key value
            for (const Word& item : a.value.items) {
                if (!item.segs.empty() && item.segs[0].quote == 0 && !item.segs[0].literal && !item.segs[0].text.empty() && item.segs[0].text[0] == '[') {
                    // [key]=value
                    std::string raw0 = item.segs[0].text;
                    size_t close = raw0.find("]=");
                    if (close != std::string::npos) {
                        std::string key = ex.str(raw0.substr(1, close - 1));
                        Word v = item;
                        v.segs[0].text = raw0.substr(close + 2);
                        std::string val = ex.word_str(v);
                        if (na.assoc) na.keys[key] = val;
                        else {
                            long long k = sh.arith(key);
                            na.idx[k] = val;
                            next = k + 1;
                        }
                        continue;
                    }
                }
                auto f = ex.expand(item);
                if (sh.expand_error) return false;
                for (auto& x : f) {
                    if (na.assoc) pending.push_back(x);
                    else na.idx[next++] = x;
                }
            }
            for (size_t i = 0; i < pending.size(); i += 2) na.keys[pending[i]] = i + 1 < pending.size() ? pending[i + 1] : "";
            sh.vars.erase(a.name);
            sh.arrays[a.name] = na;
            return true;
        }
        std::string v = ex.word_str(a.value);
        if (sh.expand_error) return false;
        if (a.has_sub) {
            auto it = sh.arrays.find(a.name);
            if (it == sh.arrays.end()) {
                Array na;
                auto sv = sh.vars.find(a.name);
                if (sv != sh.vars.end()) { na.idx[0] = sv->second; sh.vars.erase(sv); }
                it = sh.arrays.emplace(a.name, na).first;
            }
            Array& arr = it->second;
            if (arr.assoc) {
                std::string key = ex.str(a.sub);
                arr.keys[key] = a.append ? arr.keys[key] + v : v;
            } else {
                bool ok = true;
                long long k = sh.arith(ex.str(a.sub), &ok, &err);
                if (!ok) { errout(sh.where() + err + "\n"); return false; }
                if (k < 0 && !arr.idx.empty()) k += arr.idx.rbegin()->first + 1;
                if (k < 0) { errout(sh.where() + a.name + "[" + a.sub + "]: bad array subscript\n"); return false; }
                if (sh.integer.count(a.name)) v = std::to_string((a.append ? sh.arith(arr.idx[k]) : 0) + sh.arith(v));
                else if (a.append) v = arr.idx[k] + v;
                arr.idx[k] = v;
            }
            return true;
        }
        if (a.append) {
            if (sh.integer.count(a.name)) v = std::to_string(sh.arith(sh.get(a.name)) + sh.arith(v));
            else v = sh.get(a.name) + v;
            if (sh.integer.count(a.name)) {
                // Already computed: store as is.
                sh.integer.erase(a.name);
                bool r = sh.setvar(a.name, v, &err);
                sh.integer.insert(a.name);
                if (!r) { errout(sh.where() + err + "\n"); return false; }
                return true;
            }
        }
        if (!sh.setvar(a.name, v, &err)) { errout(sh.where() + err + "\n"); return false; }
        return true;
    }

    // ── Commands ──

    std::vector<Word> alias_words(const std::vector<Word>& words, int depth = 0) {
        if (depth > 8 || words.empty() || !words[0].unquoted_plain() || !sh.flags.expand_aliases) return words;
        auto it = sh.aliases.find(words[0].segs[0].text);
        if (it == sh.aliases.end()) return words;
        std::string err;
        auto t = parse_script(it->second, err);
        // Only `alias x='cmd args'` style aliases (one simple command).
        if (!t || t->kids.size() != 1 || t->kids[0]->kids.size() != 1 || t->kids[0]->kids[0]->kids.size() != 1) return words;
        Node* s = t->kids[0]->kids[0]->kids[0].get();
        if (s->kind != Node::Simple || !s->assigns.empty() || !s->redirs.empty() || s->words.empty()) return words;
        std::vector<Word> w = s->words;
        if (s->words[0].unquoted_plain() && s->words[0].segs[0].text != words[0].segs[0].text) w = alias_words(w, depth + 1);
        w.insert(w.end(), words.begin() + 1, words.end());
        return w;
    }

    int simple(Node* n, const std::string* in, bool has_in, std::string& out) {
        size_t mark = sh.procsubs.size();
        int st = simple_body(n, in, has_in, out);
        if (sh.procsubs.size() > mark) sh.finish_procsubs(mark, out);
        return st;
    }

    int simple_body(Node* n, const std::string* in, bool has_in, std::string& out) {
        sh.lineno = sh.line_base + n->line;
        sh.subst_status = -1;
        sh.expand_error = false;
        std::vector<Word> words = alias_words(n->words);
        std::vector<std::string> argv;
        std::vector<std::pair<std::string, const Word*>> arrays;   // local a=( … )
        bool decl = false;
        for (size_t i = 0; i < words.size(); i++) {
            const Word& w = words[i];
            if (i > 0 && decl && !w.segs.empty() && w.segs[0].quote == 0 && !w.segs[0].literal) {
                const std::string& t0 = w.segs[0].text;
                size_t eq = t0.find('=');
                std::string nm = eq == std::string::npos ? "" : t0.substr(0, eq);
                if (!nm.empty() && nm.back() == '+') nm.pop_back();
                size_t br = nm.find('[');
                if (eq != std::string::npos && valid_name(br == std::string::npos ? nm : nm.substr(0, br))) {
                    if (w.is_array) {
                        arrays.push_back({t0.substr(0, eq), &w});
                        argv.push_back(nm);
                    } else {
                        argv.push_back(ex.word_str(w));
                    }
                    if (sh.expand_error) break;
                    continue;
                }
            }
            auto f = ex.expand(w);
            if (sh.expand_error) break;
            if (i == 0 && !f.empty()) decl = decl_builtins().count(f[0]) > 0;
            argv.insert(argv.end(), f.begin(), f.end());
        }
        if (sh.expand_error) { sh.last_status = 1; return 1; }

        if (argv.empty()) {
            for (auto& a : n->assigns)
                if (!assign(a)) { sh.last_status = 1; return 1; }
            if (sh.flags.xtrace && !n->assigns.empty()) {
                std::string t = sh.get("PS4");
                for (auto& a : n->assigns) t += a.name + "=" + shell_quote(sh.get(a.name)) + " ";
                errout(trim_right(t) + "\n");
            }
            Redirs r;
            if (!resolve(n->redirs, r)) { sh.last_status = 1; return 1; }
            route("", "", out, r);
            int st = sh.subst_status >= 0 ? sh.subst_status : 0;
            sh.last_status = st;
            return st;
        }

        // Assignments before a command only last for that command.
        struct Prev { std::string name; bool had; std::string val; bool exp; bool had_arr; Array arr; };
        std::vector<Prev> prev;
        for (auto& a : n->assigns) {
            Prev p{a.name, sh.vars.count(a.name) > 0, sh.vars.count(a.name) ? sh.vars[a.name] : "", sh.exported.count(a.name) > 0,
                   sh.arrays.count(a.name) > 0, sh.arrays.count(a.name) ? sh.arrays[a.name] : Array()};
            prev.push_back(p);
            if (!assign(a)) { restore_prev(prev); sh.last_status = 1; return 1; }
            sh.exported.insert(a.name);
        }
        Redirs r;
        if (!resolve(n->redirs, r)) { restore_prev(prev); sh.last_status = 1; return 1; }
        if (sh.flags.xtrace) {
            std::string t = sh.get("PS4");
            for (auto& a : n->assigns) t += a.name + "=" + shell_quote(sh.get(a.name)) + " ";
            for (size_t i = 0; i < argv.size(); i++) t += (i ? " " : "") + shell_quote(argv[i]);
            errout(t + "\n");
        }
        if (argv.size() == 1 && argv[0] == "exec" && !n->redirs.empty()) {
            restore_prev(prev);
            int st = exec_redirs(n->redirs, out);
            sh.last_status = st;
            return st;
        }
        static const std::string kEmpty;
        const std::string* use_in = r.in ? &r.in_data : (in ? in : &kEmpty);
        bool use_has = r.in || has_in;
        // Without output redirects the command writes straight to `out` (and
        // streams when that is the terminal).
        bool direct = r.fd1.kind == 0 && r.fd2.kind == 1;
        bool tty = direct && &out == sh.top_out;
        std::string obuf, ebuf;
        std::string* saved_sink = sh.err_sink;
        sh.err_sink = err_target(r, obuf, ebuf);
        int st = command(argv, use_in, use_has, direct ? out : obuf, true, tty, direct ? nullptr : &ebuf);
        sh.err_sink = saved_sink;
        sh.read_pos.erase(&r.in_data);
        if (!direct) route(obuf, ebuf, out, r);
        // Declaration builtins with name=( … ) arguments.
        for (auto& ap : arrays) {
            Assign a;
            std::string lhs = ap.first;
            a.append = !lhs.empty() && lhs.back() == '+';
            a.name = a.append ? lhs.substr(0, lhs.size() - 1) : lhs;
            a.value.is_array = true;
            a.value.items = ap.second->items;
            if (!assign(a)) st = 1;
        }
        restore_prev(prev);
        sh.last_status = st;
        return st;
    }

    template <typename P>
    void restore_prev(std::vector<P>& prev) {
        for (auto it = prev.rbegin(); it != prev.rend(); ++it) {
            if (it->had) sh.vars[it->name] = it->val;
            else sh.vars.erase(it->name);
            if (it->had_arr) sh.arrays[it->name] = it->arr;
            else if (!it->had) sh.arrays.erase(it->name);
            if (!it->exp) sh.exported.erase(it->name);
        }
    }

    // Runs one command (no redirects of its own). `ebuf` receives the
    // command's own stderr.
    int command(const std::vector<std::string>& argv, const std::string* in, bool has_in, std::string& out, bool functions, bool tty,
                std::string* ebuf) {
        const std::string& name = argv[0];
        if (functions) {
            auto f = sh.funcs.find(name);
            if (f != sh.funcs.end()) return call(name, f->second, argv, in, has_in, out);
        }
        const auto& bi = builtins();
        auto it = bi.find(name);
        Cmd c;
        c.sh = &sh;
        c.args = argv;
        c.in = in;
        c.has_in = has_in;
        c.tty = tty;
        c.sink = &out;
        // What pip installed as a command (python/bin) runs as a script.
        std::string pip_script;
        if (it == bi.end() && name.find('/') == std::string::npos && !name.empty() && name[0] != '.') {
            std::string p = vfs::join(vfs::join(vfs::home(), "python/bin"), name);
            if (vfs::is_file(p)) pip_script = p;
        }
        if (it == bi.end() && (name.find('/') != std::string::npos || !pip_script.empty())) {
            std::string p = pip_script.empty() ? vfs::normalize(sh.cwd, name) : pip_script;
            if (!pip_script.empty()) c.args[0] = p;
            if (vfs::is_file(p)) {
                // ./script: the #! line picks the interpreter.
                std::string head;
                vfs::read_file(p, head, 256);
                std::string interp = "sh";
                if (starts_with(head, "#!")) {
                    std::string line = trim(head.substr(2, head.find('\n') == std::string::npos ? std::string::npos : head.find('\n') - 2));
                    auto parts = split(line, ' ', true);
                    if (!parts.empty()) {
                        interp = vfs::basename(parts[0]);
                        if (interp == "env" && parts.size() > 1) interp = parts[1] == "-S" && parts.size() > 2 ? parts[2] : parts[1];
                    }
                }
                if (!bi.count(interp)) {
                    std::string m = sh.where() + name + ": " + interp + ": bad interpreter: not available on this console. " + not_found_hint(interp) + "\n";
                    if (ebuf) *ebuf += m; else errout(m);
                    return 126;
                }
                c.args.insert(c.args.begin(), interp);
                it = bi.find(interp);
            } else if (vfs::is_dir(p)) {
                std::string m = sh.where() + name + ": Is a directory\n";
                if (ebuf) *ebuf += m; else errout(m);
                return 126;
            } else {
                // /bin/echo, /usr/bin/env, /usr/bin/node: the built-in, as the
                // folders where Linux keeps them are not on the SD card.
                std::string dir = vfs::dirname(p);
                if (dir == "/bin" || dir == "/usr/bin" || dir == "/usr/local/bin" || dir == "/sbin" || dir == "/usr/sbin") {
                    auto b = bi.find(vfs::basename(p));
                    if (b != bi.end()) it = b;
                }
            }
        }
        if (it == bi.end()) {
            std::string m = sh.where() + name + ": command not found. " + not_found_hint(name) + "\n";
            if (ebuf) *ebuf += m; else errout(m);
            return 127;
        }
        int st = it->second(c);
        out += c.out;
        if (sh.script_level > 0 && !c.err.empty()) sh.locate_errors(name, c.err);
        if (ebuf) *ebuf += c.err;
        else errout(c.err);
        return st;
    }

    int call(const std::string& name, std::shared_ptr<Node> body, const std::vector<std::string>& argv, const std::string* in, bool has_in,
             std::string& out) {
        if ((int)sh.funcnames.size() >= kMaxFuncDepth) {
            errout(sh.where() + name + ": maximum function nesting level exceeded (" + std::to_string(kMaxFuncDepth) + ")\n");
            return 1;
        }
        std::vector<std::string> saved = std::move(sh.pos);
        sh.pos.assign(argv.begin() + 1, argv.end());
        sh.frames.emplace_back();
        sh.funcnames.push_back(name);
        auto fs = sh.func_src.find(name);
        sh.sources.push_back(fs != sh.func_src.end() ? fs->second : std::string());
        auto saved_tree = tree;
        tree = body;
        int saved_loops = sh.loop_depth, saved_base = sh.line_base;
        sh.loop_depth = 0;
        sh.line_base = 0;   // the body's lines are the file's
        int st = run(body.get(), in, has_in, out);
        sh.loop_depth = saved_loops;
        sh.line_base = saved_base;
        tree = saved_tree;
        if (sh.return_flag) { sh.return_flag = false; st = sh.return_code; }
        sh.break_depth = sh.continue_depth = 0;
        if (sh.traps.count("RETURN") && !sh.in_trap) {
            sh.in_trap = true;
            sh.eval(sh.traps["RETURN"], nullptr, false, out);
            sh.in_trap = false;
        }
        for (auto& kv : sh.frames.back()) {
            const auto& s = kv.second;
            if (s.had_var) sh.vars[kv.first] = s.var;
            else sh.vars.erase(kv.first);
            if (s.had_arr) sh.arrays[kv.first] = s.arr;
            else sh.arrays.erase(kv.first);
            if (s.was_exported) sh.exported.insert(kv.first);
            else sh.exported.erase(kv.first);
            if (s.was_ref) sh.namerefs.insert(kv.first);
            else sh.namerefs.erase(kv.first);
        }
        sh.frames.pop_back();
        sh.funcnames.pop_back();
        sh.sources.pop_back();
        sh.pos = std::move(saved);
        sh.last_status = st;
        return st;
    }

    // ── Background jobs ──

    int background(Node* kid) {
        auto js = std::make_shared<JobState>();
        js->opt = sh.opt;
        js->opt.on_output = nullptr;
        js->opt.timeout_ms = 0;
        js->opt.stack_size = kJobStack;
        if (js->opt.tty) {
            // Not the foreground job: ^C doesn't stop it and it can't ask.
            js->opt.tty = nullptr;
            js->opt.cancel = nullptr;
        }
        auto bw = sh.opt.before_write;
        auto mu = sh.write_mu;
        if (bw) js->opt.before_write = [bw, mu](const std::string& p) { std::lock_guard<std::mutex> lk(*mu); bw(p); };
        js->sh = std::make_unique<Shell>(js->opt);
        Shell& c = *js->sh;
        c.restore(sh.save());
        c.err_sink = nullptr;   // the job writes its own stderr
        c.deadline_ms = sh.deadline_ms;
        c.parent_term = &sh;
        c.write_mu = std::make_shared<std::mutex>();   // its before_write already locks the parent's
        js->tree = tree;
        js->node = kid;
        Shell::Job j;
        j.pid = sh.next_pid++;
        j.cmd = describe(kid);
        j.st = js;
        sh.last_bg_pid = j.pid;
        sh.add_job(j);
        if (sh.interactive && sh.sub_level == 0)
            sh.errout_msg("[" + std::to_string(sh.jobs.back().id) + "] " + std::to_string(j.pid) + "\n");
        platform::spawn_thread(
            [js] {
                char base = 0;
                js->sh->set_stack_base(&base);
                Exec ex(*js->sh);
                ex.tree = js->tree;
                std::string out;
                js->sh->top_out = &out;
                int st = 0;
                try {
                    st = ex.run(js->node, nullptr, false, out);
                } catch (const Denied& d) {
                    js->sh->terminal(out);
                    out.clear();
                    js->sh->terminal("nxsh: " + d.message + "\n");
                    st = 126;
                }
                js->sh->terminal(out);
                if (js->sh->exit_requested) st = js->sh->exit_code;
                if (js->sh->killed.load()) st = 143;
                {
                    std::lock_guard<std::mutex> lk(js->m);
                    js->status = st;
                    js->done = true;
                }
                js->cv.notify_all();
            },
            kJobStack);
        sh.last_status = 0;
        return 0;
    }
};

}  // namespace

// ─── Shell: running ──────────────────────────────────────────────────────────

int Shell::eval(const std::string& script, const std::string* in, bool has_in, std::string& out) {
    if (depth > 64) { errout_msg("nxsh: eval nested too deeply\n"); return 1; }
    std::string err;
    auto n = parse_script(script, err);
    if (!n) { errout_msg("nxsh: " + err + "\n"); return 2; }
    depth++;
    Exec ex(*this);
    ex.tree = n;
    int st = ex.run(n.get(), in, has_in, out);
    depth--;
    return st;
}

int Shell::subshell(const std::string& script, const std::string* in, bool has_in, std::string& out) {
    auto saved = save();
    std::string* saved_top = top_out;
    top_out = nullptr;
    auto saved_jobs = enter_sub();
    if (comsub_level > 0) {
        // notify_of_job_status() in a command substitution: finished jobs
        // are dropped quietly, but for the one $! names.
        for (auto& j : jobs)
            if (job_done(j) && j.pid != last_bg_pid) j.notified = true;
    }
    int st = eval(script, in, has_in, out);
    leave_sub(saved_jobs);
    top_out = saved_top;
    if (exit_requested) { exit_requested = false; st = exit_code; }
    if (return_flag) { return_flag = false; st = return_code; }
    break_depth = continue_depth = 0;
    restore(std::move(saved));
    return st;
}

int Shell::run_capture(const std::string& script, const std::string* in, std::string& out) {
    return subshell(script, in, in != nullptr, out);
}

int Shell::run_argv(const std::vector<std::string>& argv, const std::string* in, bool has_in, std::string& out, bool functions) {
    if (argv.empty()) return 0;
    Exec ex(*this);
    static const std::string kEmpty;
    std::string* saved_top = top_out;
    top_out = nullptr;
    int st = ex.command(argv, in ? in : &kEmpty, has_in, out, functions, false, nullptr);
    top_out = saved_top;
    return st;
}

int Shell::run_script(const std::string& script, const std::vector<std::string>& args, const std::string* in, bool has_in, std::string& out,
                      bool sub, const std::string& source) {
    std::unique_ptr<State> saved;
    if (sub) saved = save();
    std::vector<std::string> saved_pos = pos;
    std::string saved_arg0 = arg0;
    bool set_args = sub || args.size() > 1;
    if (set_args) pos.assign(args.begin() + (args.empty() ? 0 : 1), args.end());
    if (sub && !args.empty()) arg0 = args[0];
    if (sub) {
        // A new bash process: no functions or locals of the caller.
        frames.clear();
        funcnames.clear();
        traps.clear();
    } else {
        source_depth++;
    }
    // A new bash process has a job table of its own.
    std::unique_ptr<JobsSave> saved_jobs;
    int saved_comsub = comsub_level;
    if (sub) {
        saved_jobs = enter_sub(true);
        comsub_level = 0;
    }
    // BASH_SOURCE and where errors say they come from.
    std::vector<std::string> saved_sources;
    if (sub) saved_sources.swap(sources);
    sources.push_back(source);
    int saved_line = lineno, saved_base = line_base;
    line_base = 0;
    script_level++;
    int st = eval(script, in, has_in, out);
    script_level--;
    lineno = saved_line;
    line_base = saved_base;
    if (sub) sources.swap(saved_sources);
    else sources.pop_back();
    if (!sub) {
        source_depth--;
        if (return_flag) { return_flag = false; st = return_code; }
        if (set_args) pos = saved_pos;
    } else {
        if (traps.count("EXIT")) {
            std::string t = traps["EXIT"];
            bool ex = exit_requested;
            int code = exit_code;
            exit_requested = false;
            eval(t, nullptr, false, out);
            exit_requested = ex;
            exit_code = code;
        }
        if (exit_requested) { exit_requested = false; st = exit_code; }
        if (return_flag) { return_flag = false; st = return_code; }
        break_depth = continue_depth = 0;
        restore(std::move(saved));
        pos = saved_pos;
        arg0 = saved_arg0;
        leave_sub(saved_jobs);
        comsub_level = saved_comsub;
    }
    return st;
}

int Shell::call_function(const std::string& name, const std::vector<std::string>& argv, const std::string* in, bool has_in, std::string& out) {
    auto f = funcs.find(name);
    if (f == funcs.end()) return 127;
    Exec ex(*this);
    static const std::string kEmpty;
    return ex.call(name, f->second, argv, in ? in : &kEmpty, has_in, out);
}

void Shell::run_trap(const std::string& name) {
    auto it = traps.find(name);
    if (it == traps.end() || it->second.empty() || in_trap) return;
    std::string t = it->second;
    bool ex = exit_requested;
    int code = exit_code;
    exit_requested = false;
    in_trap = true;
    std::string out;
    eval(t, nullptr, false, out);
    in_trap = false;
    stdout_write(out);
    if (exit_requested) code = exit_code;
    exit_requested = ex || exit_requested;
    exit_code = code;
}

int Shell::job_status(const Job& j) const {
    std::lock_guard<std::mutex> lk(j.st->m);
    return j.st->status;
}

bool Shell::job_done(const Job& j) const {
    std::lock_guard<std::mutex> lk(j.st->m);
    return j.st->done;
}

int Shell::wait_job(Job& j) {
    std::unique_lock<std::mutex> lk(j.st->m);
    while (!j.st->done) {
        j.st->cv.wait_for(lk, std::chrono::milliseconds(50));
        if (!j.st->done) {
            lk.unlock();
            bool ok = alive();
            if (!ok && j.st->sh) j.st->sh->killed = true;
            lk.lock();
        }
    }
    return j.st->status;
}

void Shell::kill_job(Job& j) {
    if (j.st && j.st->sh) j.st->sh->killed = true;
}

Shell::Job* Shell::job_by_id(int id) {
    for (auto& j : jobs)
        if (j.id == id) return &j;
    return nullptr;
}

// stop_pipeline(): clean up, then one past the highest job left.
void Shell::add_job(Job j) {
    cleanup_jobs();
    j.id = 1;
    for (auto& o : jobs) j.id = std::max(j.id, o.id + 1);
    jobs.push_back(std::move(j));
    reset_current();
}

// delete_job(): the status stays for `wait PID` (bgp_add).
void Shell::delete_job(int id) {
    for (size_t i = 0; i < jobs.size(); i++) {
        if (jobs[i].id != id) continue;
        if (job_done(jobs[i])) bgp[jobs[i].pid] = job_status(jobs[i]);
        jobs.erase(jobs.begin() + (long)i);
        if (id == cur_job || id == prev_job) reset_current();
        return;
    }
}

void Shell::cleanup_jobs() {
    std::vector<int> gone;
    for (auto& j : jobs)
        if (j.notified && job_done(j)) gone.push_back(j.id);
    for (int id : gone) delete_job(id);
}

// reset_current() and set_current_job(), for jobs that never stop: the newest
// running job is current, the newest running one before it previous.
void Shell::reset_current() {
    int cand = 0;
    for (auto& j : jobs)
        if (!job_done(j)) cand = std::max(cand, j.id);
    if (cand) set_current_job(cand);
    else cur_job = prev_job = 0;
}

void Shell::set_current_job(int id) {
    if (cur_job != id) {
        prev_job = cur_job;
        cur_job = id;
    }
    Job* c = job_by_id(cur_job);
    bool running = c && !job_done(*c);
    int cand = 0;
    for (auto& j : jobs)
        if (!job_done(j) && (!running || j.id < cur_job)) cand = std::max(cand, j.id);
    prev_job = cand ? cand : cur_job;
}

std::unique_ptr<Shell::JobsSave> Shell::enter_sub(bool new_process) {
    auto s = std::make_unique<JobsSave>();
    s->jobs = jobs;
    s->cur = cur_job;
    s->prev = prev_job;
    s->bgp = bgp;
    s->last_bg_pid = last_bg_pid;
    if (new_process) {
        jobs.clear();
        bgp.clear();
        cur_job = prev_job = 0;
    }
    sub_level++;
    return s;
}

void Shell::leave_sub(std::unique_ptr<JobsSave>& s) {
    if (!s) return;
    sub_level--;
    for (auto& j : jobs) {
        bool old = false;
        for (auto& o : s->jobs) old = old || o.st == j.st;
        if (!old) orphans.push_back(j);
    }
    jobs = std::move(s->jobs);
    cur_job = s->cur;
    prev_job = s->prev;
    bgp = std::move(s->bgp);
    last_bg_pid = s->last_bg_pid;
    s.reset();
}

int Shell::start_job(const std::string& desc, std::function<int(Shell&)> fn, bool listed) {
    auto js = std::make_shared<JobState>();
    js->opt = opt;
    js->opt.on_output = nullptr;
    js->opt.timeout_ms = 0;
    js->opt.stack_size = kJobStack;
    if (js->opt.tty) js->opt.cancel = nullptr;   // ssh -f asks on the terminal, but ^C doesn't stop it
    auto bw = opt.before_write;
    auto mu = write_mu;
    if (bw) js->opt.before_write = [bw, mu](const std::string& p) { std::lock_guard<std::mutex> lk(*mu); bw(p); };
    js->sh = std::make_unique<Shell>(js->opt);
    Shell& c = *js->sh;
    c.restore(save());
    c.err_sink = nullptr;
    c.deadline_ms = deadline_ms;
    c.parent_term = this;
    c.write_mu = std::make_shared<std::mutex>();
    Job j;
    j.pid = next_pid++;
    j.cmd = desc;
    j.st = js;
    if (listed) {
        last_bg_pid = j.pid;
        add_job(j);
    } else {
        orphans.push_back(j);
    }
    platform::spawn_thread(
        [js, fn] {
            char base = 0;
            js->sh->set_stack_base(&base);
            int st = 0;
            try {
                st = fn(*js->sh);
            } catch (const Denied& d) {
                js->sh->terminal("nxsh: " + d.message + "\n");
                st = 126;
            }
            if (js->sh->killed.load()) st = 143;
            {
                std::lock_guard<std::mutex> lk(js->m);
                js->status = st;
                js->done = true;
            }
            js->cv.notify_all();
        },
        kJobStack);
    return j.pid;
}

void Shell::stop_jobs() {
    for (auto& j : orphans) jobs.push_back(j);
    orphans.clear();
    for (auto& j : jobs) kill_job(j);
    for (auto& j : jobs) {
        std::unique_lock<std::mutex> lk(j.st->m);
        j.st->cv.wait(lk, [&] { return j.st->done; });
    }
    jobs.clear();
}

// ─── Arithmetic ──────────────────────────────────────────────────────────────

namespace {

struct Arith {
    Shell& sh;
    const std::string& s;
    int depth;
    size_t i = 0;
    bool ok = true;
    std::string err;

    Arith(Shell& shell, const std::string& text, int d) : sh(shell), s(text), depth(d) {}

    void fail(const std::string& m) {
        if (ok) {
            ok = false;
            err = m;
        }
    }
    void ws() {
        while (i < s.size() && isspace((unsigned char)s[i])) i++;
    }
    std::string peek_op() {
        ws();
        static const char* ops[] = {"<<=", ">>=", "**", "++", "--", "<<", ">>", "<=", ">=", "==", "!=", "&&", "||", "+=", "-=",
                                    "*=", "/=", "%=", "&=", "^=", "|=", "+", "-", "*", "/", "%", "<", ">", "=", "!", "~", "&",
                                    "^", "|", "?", ":", ",", "(", ")", "[", "]"};
        for (const char* op : ops) {
            size_t n = strlen(op);
            if (s.compare(i, n, op) == 0) return op;
        }
        return "";
    }
    bool eat(const char* op) {
        if (peek_op() == op) {
            i += strlen(op);
            return true;
        }
        return false;
    }

    long long value_of(const std::string& v) {
        std::string t = trim(v);
        if (t.empty()) return 0;
        char* end = nullptr;
        long long x = strtoll(t.c_str(), &end, 10);
        if (end && *end == 0) return x;
        if (depth > 16) { fail("expression recursion level exceeded"); return 0; }
        Arith sub(sh, t, depth + 1);
        long long r = sub.comma(false);
        sub.ws();
        if (!sub.ok || sub.i != t.size()) { fail(sub.ok ? "syntax error in expression (error token is \"" + t.substr(sub.i) + "\")" : sub.err); return 0; }
        return r;
    }

    // An lvalue: name or name[expr].
    struct LV {
        std::string name;
        bool has_sub = false;
        std::string key;   // assoc key or index text
        long long idx = 0;
    };

    bool lvalue(LV& lv, bool skip) {
        ws();
        if (i >= s.size() || !(isalpha((unsigned char)s[i]) || s[i] == '_')) return false;
        size_t j = i;
        while (j < s.size() && (isalnum((unsigned char)s[j]) || s[j] == '_')) j++;
        lv.name = s.substr(i, j - i);
        i = j;
        if (i < s.size() && s[i] == '[') {
            int d = 0;
            size_t close = std::string::npos;
            for (size_t k = i; k < s.size(); k++) {
                if (s[k] == '[') d++;
                else if (s[k] == ']' && --d == 0) { close = k; break; }
            }
            if (close == std::string::npos) { fail("missing ]"); return true; }
            lv.has_sub = true;
            lv.key = s.substr(i + 1, close - i - 1);
            auto it = sh.arrays.find(lv.name);
            if (!(it != sh.arrays.end() && it->second.assoc)) {
                Arith sub(sh, lv.key, depth + 1);
                lv.idx = skip ? 0 : sub.comma(skip);
                if (!sub.ok) fail(sub.err);
            }
            i = close + 1;
        }
        return true;
    }
    long long load(const LV& lv) {
        if (!lv.has_sub) return value_of(sh.get(lv.name));
        auto it = sh.arrays.find(lv.name);
        if (it == sh.arrays.end()) return lv.idx == 0 ? value_of(sh.get(lv.name)) : 0;
        if (it->second.assoc) {
            auto k = it->second.keys.find(lv.key);
            return k == it->second.keys.end() ? 0 : value_of(k->second);
        }
        long long idx = lv.idx;
        if (idx < 0 && !it->second.idx.empty()) idx += it->second.idx.rbegin()->first + 1;
        auto k = it->second.idx.find(idx);
        return k == it->second.idx.end() ? 0 : value_of(k->second);
    }
    void store(const LV& lv, long long v) {
        std::string t = std::to_string(v);
        if (!lv.has_sub) {
            std::string e;
            if (!sh.setvar(lv.name, t, &e)) fail(e);
            return;
        }
        Array& a = sh.arrays[lv.name];
        if (a.assoc) a.keys[lv.key] = t;
        else {
            long long idx = lv.idx;
            if (idx < 0 && !a.idx.empty()) idx += a.idx.rbegin()->first + 1;
            a.idx[idx] = t;
        }
    }

    long long comma(bool skip) {
        long long v = assign(skip);
        while (ok && eat(",")) v = assign(skip);
        return v;
    }

    long long assign(bool skip) {
        size_t save = i;
        LV lv;
        if (lvalue(lv, skip)) {
            std::string op = peek_op();
            static const char* aops[] = {"=", "+=", "-=", "*=", "/=", "%=", "<<=", ">>=", "&=", "^=", "|="};
            for (const char* a : aops) {
                if (op != a) continue;
                i += op.size();
                long long r = assign(skip);
                if (!ok || skip) return r;
                long long cur = op == "=" ? 0 : load(lv);
                long long v = r;
                if (op == "+=") v = cur + r;
                else if (op == "-=") v = cur - r;
                else if (op == "*=") v = cur * r;
                else if (op == "/=" || op == "%=") {
                    if (r == 0) { fail("division by 0"); return 0; }
                    v = op == "/=" ? cur / r : cur % r;
                } else if (op == "<<=") v = cur << (r & 63);
                else if (op == ">>=") v = cur >> (r & 63);
                else if (op == "&=") v = cur & r;
                else if (op == "^=") v = cur ^ r;
                else if (op == "|=") v = cur | r;
                store(lv, v);
                return v;
            }
        }
        i = save;
        return ternary(skip);
    }

    long long ternary(bool skip) {
        long long c = lor(skip);
        if (ok && eat("?")) {
            long long a = assign(skip || !c);
            if (!eat(":")) { fail("expected ':' in conditional expression"); return 0; }
            long long b = assign(skip || c);
            return c ? a : b;
        }
        return c;
    }
    long long lor(bool skip) {
        long long v = land(skip);
        while (ok && eat("||")) {
            long long r = land(skip || v);
            v = v || r;
        }
        return v;
    }
    long long land(bool skip) {
        long long v = bor(skip);
        while (ok && eat("&&")) {
            long long r = bor(skip || !v);
            v = v && r;
        }
        return v;
    }
    long long bor(bool skip) {
        long long v = bxor(skip);
        while (ok && eat("|")) v |= bxor(skip);
        return v;
    }
    long long bxor(bool skip) {
        long long v = band(skip);
        while (ok && eat("^")) v ^= band(skip);
        return v;
    }
    long long band(bool skip) {
        long long v = eq(skip);
        while (ok && eat("&")) v &= eq(skip);
        return v;
    }
    long long eq(bool skip) {
        long long v = rel(skip);
        for (;;) {
            if (eat("==")) v = v == rel(skip);
            else if (eat("!=")) v = v != rel(skip);
            else return v;
        }
    }
    long long rel(bool skip) {
        long long v = shift(skip);
        for (;;) {
            if (eat("<=")) v = v <= shift(skip);
            else if (eat(">=")) v = v >= shift(skip);
            else if (eat("<")) v = v < shift(skip);
            else if (eat(">")) v = v > shift(skip);
            else return v;
        }
    }
    long long shift(bool skip) {
        long long v = add(skip);
        for (;;) {
            if (eat("<<")) v = v << (add(skip) & 63);
            else if (eat(">>")) v = v >> (add(skip) & 63);
            else return v;
        }
    }
    long long add(bool skip) {
        long long v = mul(skip);
        for (;;) {
            if (eat("+")) v += mul(skip);
            else if (eat("-")) v -= mul(skip);
            else return v;
        }
    }
    long long mul(bool skip) {
        long long v = power(skip);
        for (;;) {
            if (eat("*")) v *= power(skip);
            else if (eat("/") || peek_op() == "%") {
                bool mod = false;
                if (peek_op() == "%") { i++; mod = true; }
                long long d = power(skip);
                if (d == 0) {
                    if (!skip) { fail("division by 0 (error token is \"0\")"); return 0; }
                    continue;
                }
                v = mod ? v % d : v / d;
            } else return v;
        }
    }
    long long power(bool skip) {
        long long b = unary(skip);
        if (ok && eat("**")) {
            long long e = power(skip);
            if (e < 0) { fail("exponent less than 0"); return 0; }
            long long r = 1;
            while (e-- > 0) r *= b;
            return r;
        }
        return b;
    }
    long long unary(bool skip) {
        std::string op = peek_op();
        if (op == "++" || op == "--") {
            i += 2;
            LV lv;
            if (!lvalue(lv, skip)) { fail("syntax error: operand expected"); return 0; }
            if (skip) return 0;
            long long v = load(lv) + (op == "++" ? 1 : -1);
            store(lv, v);
            return v;
        }
        if (op == "-") { i++; return -unary(skip); }
        if (op == "+") { i++; return unary(skip); }
        if (op == "!") { i++; return !unary(skip); }
        if (op == "~") { i++; return ~unary(skip); }
        return postfix(skip);
    }
    long long postfix(bool skip) {
        ws();
        if (i < s.size() && (isalpha((unsigned char)s[i]) || s[i] == '_')) {
            LV lv;
            lvalue(lv, skip);
            std::string op = peek_op();
            if (op == "++" || op == "--") {
                i += 2;
                if (skip) return 0;
                long long v = load(lv);
                store(lv, v + (op == "++" ? 1 : -1));
                return v;
            }
            return skip ? 0 : load(lv);
        }
        return primary(skip);
    }
    long long primary(bool skip) {
        if (sh.stack_low()) { fail("expression nested too deeply"); return 0; }
        ws();
        if (eat("(")) {
            long long v = comma(skip);
            if (!eat(")")) fail("missing ')'");
            return v;
        }
        if (i < s.size() && isdigit((unsigned char)s[i])) {
            size_t j = i;
            while (j < s.size() && (isalnum((unsigned char)s[j]) || s[j] == '#' || s[j] == '_' || s[j] == '@')) j++;
            std::string num = s.substr(i, j - i);
            i = j;
            size_t hash = num.find('#');
            if (hash != std::string::npos) {
                int base = atoi(num.substr(0, hash).c_str());
                if (base < 2 || base > 64) { fail("invalid arithmetic base"); return 0; }
                long long v = 0;
                for (char c : num.substr(hash + 1)) {
                    int d;
                    if (isdigit((unsigned char)c)) d = c - '0';
                    else if (islower((unsigned char)c)) d = c - 'a' + 10;
                    else if (isupper((unsigned char)c)) d = base <= 36 ? c - 'A' + 10 : c - 'A' + 36;
                    else if (c == '@') d = 62;
                    else d = 63;
                    if (d >= base) { fail("value too great for base (error token is \"" + num + "\")"); return 0; }
                    v = v * base + d;
                }
                return v;
            }
            char* end = nullptr;
            long long v = strtoll(num.c_str(), &end, 0);
            if (end && *end) { fail("value too great for base (error token is \"" + num + "\")"); return 0; }
            return v;
        }
        if (i >= s.size()) fail("syntax error: operand expected (error token is \"" + s + "\")");
        else fail("syntax error: operand expected (error token is \"" + s.substr(i) + "\")");
        return 0;
    }
};

}  // namespace

long long Shell::arith(const std::string& expr, bool* ok, std::string* err) {
    Arith a(*this, expr, 0);
    a.ws();
    long long v = a.i >= expr.size() ? 0 : a.comma(false);
    a.ws();
    if (a.ok && a.i != expr.size()) a.fail("syntax error in expression (error token is \"" + expr.substr(a.i) + "\")");
    if (ok) *ok = a.ok;
    if (err && !a.ok) *err = trim(expr) + ": " + a.err;
    return a.ok ? v : 0;
}

// ─── Entry ───────────────────────────────────────────────────────────────────

void Shell::set_stack_base(const char* base) {
    stack_base = base;
    // Room for the commands themselves (regex, sort, printf) below the limit.
    size_t margin = 192 * 1024;
    stack_limit = opt.stack_size > 2 * margin ? opt.stack_size - margin : opt.stack_size / 2;
}

bool Shell::stack_low() {
    if (!stack_base) return false;
    char probe = 0;
    const char* here = &probe;
    if (here > stack_base || (size_t)(stack_base - here) < stack_limit) return false;
    if (!stack_exhausted) {
        stack_exhausted = true;
        errout_msg("nxsh: the script nests too deeply (out of stack); stopping it\n");
    }
    exit_requested = true;
    exit_code = 2;
    return true;
}

std::string Shell::procsub(const std::string& cmd, char dir) {
    std::string tmp = get("TMPDIR");
    if (tmp.empty()) tmp = vfs::join(vfs::home(), "tmp");
    tmp = vfs::normalize(cwd, tmp);
    vfs::mkdirs(tmp);
    std::string path = vfs::join(tmp, "nxsh-fd-" + std::to_string(start_ms % 100000) + "-" + std::to_string(++procsub_seq));
    std::string data;
    if (dir == '<') subshell(cmd, nullptr, false, data);
    vfs::write_file(path, data);
    procsubs.push_back({path, dir, cmd});
    return path;
}

void Shell::finish_procsubs(size_t mark, std::string& out) {
    std::vector<ProcSub> done(procsubs.begin() + (long)mark, procsubs.end());
    procsubs.resize(mark);
    for (auto& p : done) {
        if (p.dir == '>') {
            std::string data, o;
            vfs::read_file(p.path, data);
            subshell(p.cmd, &data, true, o);
            out += o;
        }
        vfs::remove_file(p.path);
    }
}

Result Shell::run(const std::string& script) {
    char base = 0;
    set_stack_base(&base);
    Result r;
    std::string err;
    auto n = parse_script(script, err);
    if (!n) {
        r.exit_code = 2;
        r.output = "nxsh: " + err + "\n";
        r.cwd = cwd;
        return r;
    }
    Exec ex(*this);
    ex.tree = n;
    std::string out;
    top_out = &out;
    int st = 0;
    try {
        st = ex.run(n.get(), nullptr, false, out);
        finish_procsubs(0, out);
        stdout_write(out);
        out.clear();
        run_trap("EXIT");
    } catch (const Denied& d) {
        stdout_write(out);
        out.clear();
        terminal("nxsh: " + d.message + "\n");
        exit_requested = true;
        exit_code = 126;
    }
    stdout_write(out);
    top_out = nullptr;
    stop_jobs();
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

// A line typed at the prompt: as run(), but the shell goes on afterwards
// (its jobs, traps and variables stay) and what it printed is not kept.
int Shell::run_line(const std::string& script) {
    std::string err;
    auto n = parse_script(script, err);
    if (!n) {
        terminal("nxsh: " + err + "\n");
        term.clear();
        return last_status = 2;
    }
    Exec ex(*this);
    ex.tree = n;
    std::string out;
    top_out = &out;
    int st = 0;
    try {
        st = ex.run(n.get(), nullptr, false, out);
        finish_procsubs(0, out);
    } catch (const Denied& d) {
        stdout_write(out);
        out.clear();
        terminal("nxsh: " + d.message + "\n");
        st = 126;
    }
    stdout_write(out);
    top_out = nullptr;
    term.clear();
    truncated = false;
    return last_status = st;
}

Result run(const std::string& script, const Options& opt) {
    if (opt.stack_size) {
        Shell sh(opt);
        return sh.run(script);
    }
    Options o = opt;
    o.stack_size = kShellStack;
    Result r;
    std::mutex m;
    std::condition_variable cv;
    bool done = false;
    platform::spawn_thread(
        [&] {
            Result rr;
            {
                Shell sh(o);
                rr = sh.run(script);
            }
            std::lock_guard<std::mutex> lk(m);
            r = std::move(rr);
            done = true;
            cv.notify_all();
        },
        kShellStack);
    std::unique_lock<std::mutex> lk(m);
    cv.wait(lk, [&] { return done; });
    return r;
}

}  // namespace oc::nxsh
