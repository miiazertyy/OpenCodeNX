// nxsh_builtins.cpp — the built-in commands of nxsh.
#include <algorithm>
#include <cstring>
#include <fnmatch.h>
#include <ctime>
#include <functional>
#include <regex>
#include <set>

#include "../platform/platform.hpp"
#include "diff.hpp"
#include "http.hpp"
#include "json.hpp"
#include "nxsh.hpp"
#include "nxsh_cmd.hpp"
#include "util.hpp"
#include "vfs.hpp"
#include "zip.hpp"

namespace oc::nxsh {

// ─── Cmd helpers ─────────────────────────────────────────────────────────────

std::string Cmd::path(const std::string& p) const { return vfs::normalize(sh->cwd, p); }
bool Cmd::alive() const { return sh->alive(); }

int Cmd::fail(const std::string& msg, int code) {
    err += args[0] + ": " + msg + "\n";
    return code;
}

void Cmd::before_write(const std::string& vpath) { sh->check_write(vpath); }

void Cmd::flush() {
    if (tty && !out.empty()) {
        sh->stdout_write(out);
        out.clear();
    }
}

bool fnmatch_case(const std::string& pat, const std::string& s, bool icase, int flags) {
    if (!icase) return fnmatch(pat.c_str(), s.c_str(), flags) == 0;
    return fnmatch(to_lower(pat).c_str(), to_lower(s).c_str(), flags) == 0;
}

std::string& live_out(Cmd& c) {
    if (c.sink) {
        c.sink->append(c.out);
        c.out.clear();
        return *c.sink;
    }
    c.flush();
    return c.out;
}

void live_err(Cmd& c, const std::string& s) {
    live_out(c);
    c.sh->errout_msg(s);
}

void Cmd::write_file(const std::string& vpath, const std::string& data, bool append) {
    before_write(vpath);
    std::string e;
    if (!vfs::write_file(vpath, data, append, &e)) err += args[0] + ": " + vpath + ": " + e + "\n";
}

bool Cmd::read_input(const std::string& file, std::string& data) {
    if (file == "-" || file == "/dev/stdin") { data = *in; return true; }
    // Devices: endless ones give 1 MiB (enough for head -c and friends).
    if (file == "/dev/null") { data.clear(); return true; }
    if (file == "/dev/zero") { data.assign(1u << 20, '\0'); return true; }
    if (file == "/dev/urandom" || file == "/dev/random") {
        data.resize(1u << 20);
        platform::random_bytes(&data[0], data.size());
        return true;
    }
    std::string p = path(file);
    vfs::Stat st = vfs::stat(p);
    if (!st.exists) { fail(file + ": No such file or directory"); return false; }
    if (st.is_dir) { fail(file + ": Is a directory"); return false; }
    std::string e;
    if (!vfs::read_file(p, data, 256u << 20, &e)) { fail(file + ": " + e); return false; }
    return true;
}

const std::map<std::string, std::string>& help_table();
void lang_builtins(std::map<std::string, Builtin>& m);
void lang_help(std::map<std::string, std::string>& h);
void util_builtins(std::map<std::string, Builtin>& m);   // nxsh_utils.cpp
void util_help(std::map<std::string, std::string>& h);

Opts getopts(const std::vector<std::string>& args, const char* with_value, const std::vector<std::string>& long_with_value) {
    Opts o;
    bool end = false;
    for (size_t i = 1; i < args.size(); i++) {
        const std::string& a = args[i];
        if (end || a.size() < 2 || a[0] != '-' || (isdigit((unsigned char)a[1]) && !strchr(with_value, a[1]))) {
            o.ops.push_back(a);
            continue;
        }
        if (a == "--") { end = true; continue; }
        if (a[1] == '-') {
            std::string name = a.substr(2), value;
            size_t eq = name.find('=');
            if (eq != std::string::npos) { value = name.substr(eq + 1); name = name.substr(0, eq); }
            else if (std::find(long_with_value.begin(), long_with_value.end(), name) != long_with_value.end() && i + 1 < args.size()) value = args[++i];
            o.longs.emplace_back(name, value);
            continue;
        }
        for (size_t k = 1; k < a.size(); k++) {
            char c = a[k];
            if (strchr(with_value, c)) {
                if (k + 1 < a.size()) o.vals[c] = a.substr(k + 1);
                else if (i + 1 < args.size()) o.vals[c] = args[++i];
                break;
            }
            o.flags.insert(c);
        }
    }
    return o;
}


std::string size_str(uint64_t n, bool human) { return human ? human_bytes(n) : std::to_string(n); }

// GNU basic regular expression → ECMAScript.
// Lines as GNU's text tools read them: a carriage return stays in its line.
std::vector<std::string> text_lines(const std::string& d) {
    std::vector<std::string> v;
    split_records(d, '\n', v);
    return v;
}

// A POSIX regular expression (basic, or extended) as ECMAScript: \( \) \{ \}
// \| \+ \? of basic ones become groups and counts, ( ) { } | + ? in them
// literals, bracket expressions keep a leading ']' and a backslash as
// characters (GNU's \n \t \r in them stay escapes), and \< \> are word edges.
std::string posix_to_ecma(const std::string& p, bool extended) {
    std::string out;
    auto at_start = [&]() {
        return out.empty() || out.back() == '(' || out.back() == '|' || (out.size() == 1 && out[0] == '^');
    };
    for (size_t i = 0; i < p.size(); i++) {
        char c = p[i];
        if (c == '[') {
            size_t j = i + 1;
            std::string cls = "[";
            if (j < p.size() && p[j] == '^') cls += '^', j++;
            if (j < p.size() && p[j] == ']') cls += "\\]", j++;
            bool closed = false;
            while (j < p.size()) {
                char d = p[j];
                if (d == ']') {
                    closed = true;
                    break;
                }
                if (d == '[' && j + 1 < p.size() && (p[j + 1] == ':' || p[j + 1] == '=' || p[j + 1] == '.')) {
                    char kind = p[j + 1];
                    size_t e = p.find(std::string(1, kind) + "]", j + 2);
                    if (e != std::string::npos) {
                        cls += p.substr(j, e + 2 - j);
                        j = e + 2;
                        continue;
                    }
                }
                if (d == '\\') {
                    if (j + 1 < p.size() && strchr("ntrfva", p[j + 1])) {
                        cls += '\\';
                        cls += p[j + 1];
                        j += 2;
                        continue;
                    }
                    cls += "\\\\";
                } else if (d == '[') {
                    cls += "\\[";
                } else {
                    cls += d;
                }
                j++;
            }
            if (!closed) {   // no closing bracket: std::regex reports it
                out += p.substr(i);
                break;
            }
            out += cls + "]";
            i = j;
        } else if (c == '\\' && i + 1 < p.size()) {
            char n = p[++i];
            if (n == '<' || n == '>') out += "\\b";
            else if (!extended && strchr("(){}|+?", n)) out += n;
            else { out += '\\'; out += n; }
        } else if (!extended && strchr("(){}|+?", c)) {
            out += '\\';
            out += c;
        } else if (!extended && c == '*' && at_start()) {
            out += "\\*";   // a leading star is a star
        } else {
            out += c;
        }
    }
    return out;
}

std::string bre_to_ecma(const std::string& p) { return posix_to_ecma(p, false); }

bool make_regex(const std::string& pat, bool extended, bool icase, bool word, bool fixed, std::regex& re, std::string& err) {
    std::string p;
    if (fixed) {
        for (char c : pat) {
            if (strchr("\\^$.|?*+()[]{}", c)) p += '\\';
            p += c;
        }
    } else {
        p = posix_to_ecma(pat, extended);
    }
    if (word) p = "\\b(?:" + p + ")\\b";
    try {
        auto flags = std::regex::ECMAScript | std::regex::optimize;
        if (icase) flags |= std::regex::icase;
        re = std::regex(p, flags);
    } catch (const std::regex_error& e) {
        err = std::string("invalid regular expression: ") + e.what();
        return false;
    }
    return true;
}

std::string unescape(const std::string& s) {
    std::string out;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] != '\\' || i + 1 >= s.size()) { out += s[i]; continue; }
        char n = s[++i];
        switch (n) {
            case 'n': out += '\n'; break;
            case 't': out += '\t'; break;
            case 'r': out += '\r'; break;
            case '\\': out += '\\'; break;
            case 'e': out += '\x1b'; break;
            case '0': out += '\0'; break;
            case 'a': out += '\a'; break;
            default: out += '\\'; out += n;
        }
    }
    return out;
}

uint64_t parse_size(const std::string& s) {
    if (s.empty()) return 0;
    char unit = s.back();
    double v = atof(s.c_str());
    switch (unit) {
        case 'k': case 'K': return (uint64_t)(v * 1024);
        case 'M': case 'm': return (uint64_t)(v * 1024 * 1024);
        case 'G': case 'g': return (uint64_t)(v * 1024 * 1024 * 1024);
        case 'c': return (uint64_t)v;
        default: return (uint64_t)v;
    }
}

namespace {

// ─── Commands ────────────────────────────────────────────────────────────────

int c_echo(Cmd& c) {
    size_t i = 1;
    bool newline = true, esc = false;
    while (i < c.args.size() && c.args[i].size() > 1 && c.args[i][0] == '-' &&
           c.args[i].find_first_not_of("neE", 1) == std::string::npos) {
        for (char f : c.args[i].substr(1)) {
            if (f == 'n') newline = false;
            if (f == 'e') esc = true;
            if (f == 'E') esc = false;
        }
        i++;
    }
    std::vector<std::string> rest(c.args.begin() + (long)i, c.args.end());
    std::string s = join(rest, " ");
    c.out += esc ? unescape(s) : s;
    if (newline) c.out += "\n";
    return 0;
}


int c_pwd(Cmd& c) { c.out += c.sh->cwd + "\n"; return 0; }




// -N shorthand for head/tail.
void numeric_shorthand(std::vector<std::string>& args) {
    for (size_t i = 1; i < args.size(); i++)
        if (args[i].size() > 1 && args[i][0] == '-' && isdigit((unsigned char)args[i][1])) args[i] = "-n" + args[i].substr(1);
}

int c_head(Cmd& c) {
    numeric_shorthand(c.args);
    Opts o = getopts(c.args, "nc");
    long n = atol(o.val('n', "10").c_str());
    long bytes = o.vals.count('c') ? atol(o.val('c').c_str()) : -1;
    if (o.ops.empty()) o.ops.push_back("-");
    int status = 0;
    for (size_t i = 0; i < o.ops.size(); i++) {
        std::string d;
        if (!c.read_input(o.ops[i], d)) { status = 1; continue; }
        if (o.ops.size() > 1) c.out += (i ? "\n" : "") + std::string("==> ") + o.ops[i] + " <==\n";
        if (bytes >= 0) { c.out += d.substr(0, (size_t)bytes); continue; }
        auto lines = text_lines(d);
        long take = n >= 0 ? std::min<long>(n, (long)lines.size()) : std::max<long>(0, (long)lines.size() + n);
        for (long k = 0; k < take; k++) c.out += lines[(size_t)k] + "\n";
    }
    return status;
}

int c_tail(Cmd& c) {
    numeric_shorthand(c.args);
    Opts o = getopts(c.args, "nc");
    std::string nv = o.val('n', "10");
    bool from_start = !nv.empty() && nv[0] == '+';
    long n = atol(from_start ? nv.c_str() + 1 : nv.c_str());
    if (o.ops.empty()) o.ops.push_back("-");
    int status = 0;
    for (size_t i = 0; i < o.ops.size(); i++) {
        std::string d;
        if (!c.read_input(o.ops[i], d)) { status = 1; continue; }
        if (o.ops.size() > 1) c.out += (i ? "\n" : "") + std::string("==> ") + o.ops[i] + " <==\n";
        if (o.vals.count('c')) {
            size_t b = (size_t)atol(o.val('c').c_str());
            c.out += d.size() > b ? d.substr(d.size() - b) : d;
            continue;
        }
        auto lines = text_lines(d);
        size_t start = from_start ? (size_t)std::max<long>(0, n - 1) : (lines.size() > (size_t)n ? lines.size() - (size_t)n : 0);
        for (size_t k = start; k < lines.size(); k++) c.out += lines[k] + "\n";
    }
    return status;
}

int c_wc(Cmd& c) {
    Opts o = getopts(c.args, "");
    bool l = o.has('l'), w = o.has('w'), b = o.has('c') || o.has('m');
    if (!l && !w && !b) l = w = b = true;
    if (o.ops.empty()) o.ops.push_back("-");
    long tl = 0, tw = 0, tb = 0;
    int status = 0;
    auto emit = [&](long lines, long words, long bytes, const std::string& name) {
        std::string s;
        if (l) s += std::to_string(lines) + " ";
        if (w) s += std::to_string(words) + " ";
        if (b) s += std::to_string(bytes) + " ";
        if (!s.empty()) s.pop_back();
        if (name != "-") s += " " + name;
        c.out += s + "\n";
    };
    for (auto& f : o.ops) {
        std::string d;
        if (!c.read_input(f, d)) { status = 1; continue; }
        long lines = (long)std::count(d.begin(), d.end(), '\n'), words = 0;
        bool inw = false;
        for (char ch : d) {
            bool sp = isspace((unsigned char)ch);
            if (!sp && !inw) words++;
            inw = !sp;
        }
        tl += lines; tw += words; tb += (long)d.size();
        emit(lines, words, (long)d.size(), f);
    }
    if (o.ops.size() > 1) emit(tl, tw, tb, "total");
    return status;
}

int c_grep(Cmd& c) {
    Opts o = getopts(c.args, "eABCm", {"include", "exclude", "exclude-dir"});
    std::vector<std::string> patterns;
    if (o.vals.count('e')) patterns.push_back(o.val('e'));
    if (patterns.empty()) {
        if (o.ops.empty()) return c.fail("usage: grep [-rinvlcEFwoh] PATTERN [FILE...]", 2);
        patterns.push_back(o.ops[0]);
        o.ops.erase(o.ops.begin());
    }
    bool icase = o.has('i'), invert = o.has('v'), num = o.has('n'), count = o.has('c'), files_only = o.has('l');
    bool recursive = o.has('r') || o.has('R'), ext = o.has('E'), fixed = o.has('F'), word = o.has('w'), only = o.has('o');
    bool quiet = o.has('q');
    long after = atol(o.val('A', o.val('C', "0")).c_str()), before = atol(o.val('B', o.val('C', "0")).c_str());
    long max_count = o.vals.count('m') ? atol(o.val('m').c_str()) : -1;
    std::string include = o.long_val("include"), exclude = o.long_val("exclude");
    std::regex re;
    std::string rerr;
    std::string pat = patterns[0];
    if (!make_regex(pat, ext, icase, word, fixed, re, rerr)) return c.fail(rerr, 2);
    if (o.ops.empty()) o.ops.push_back(recursive ? "." : "-");

    std::vector<std::pair<std::string, std::string>> files;   // label, vpath ("-" for stdin)
    for (auto& f : o.ops) {
        if (f == "-") { files.emplace_back("(standard input)", "-"); continue; }
        std::string p = c.path(f);
        vfs::Stat st = vfs::stat(p);
        if (!st.exists) { c.fail(f + ": No such file or directory"); continue; }
        if (st.is_dir) {
            if (!recursive) { c.fail(f + ": Is a directory"); continue; }
            vfs::WalkOptions wo;
            wo.skip_dirs = {"Nintendo"};
            vfs::walk(p, wo, [&](const std::string& vp, const vfs::Entry& e) {
                if (!c.alive()) return false;
                if (e.is_dir) return e.name[0] != '.';
                if (!include.empty() && !glob_match(include, e.name)) return true;
                if (!exclude.empty() && glob_match(exclude, e.name)) return true;
                std::string label = f == "." ? vp.substr(p == "/" ? 1 : p.size() + 1) : vfs::join(f, vp.substr(p == "/" ? 1 : p.size() + 1));
                files.emplace_back(label, vp);
                return true;
            });
        } else {
            files.emplace_back(f, p);
        }
    }
    bool show_name = !o.has('h') && (files.size() > 1 || recursive || o.has('H'));
    bool any = false;
    for (auto& f : files) {
        if (!c.alive()) break;
        std::string data;
        if (f.second == "-") data = *c.in;
        else {
            vfs::Stat st = vfs::stat(f.second);
            if (st.size > 32u << 20) continue;
            if (!vfs::read_file(f.second, data)) continue;
            if (vfs::looks_binary(data)) {
                if (!invert && std::regex_search(data.substr(0, 1 << 20), re)) {
                    if (!quiet && !files_only && !count) c.out += "Binary file " + f.first + " matches\n";
                    else if (files_only) c.out += f.first + "\n";
                    any = true;
                }
                continue;
            }
        }
        auto lines = text_lines(data);
        long matches = 0;
        long last_printed = -1;
        long after_left = 0;
        for (size_t i = 0; i < lines.size(); i++) {
            bool m = std::regex_search(lines[i], re) != invert;
            if (m) {
                matches++;
                any = true;
                if (quiet || files_only || count) { if (max_count > 0 && matches >= max_count) break; continue; }
                for (long b = std::max<long>((long)i - before, last_printed + 1); b < (long)i; b++) {
                    c.out += (show_name ? f.first + "-" : "") + (num ? std::to_string(b + 1) + "-" : "") + lines[(size_t)b] + "\n";
                }
                std::string prefix = (show_name ? f.first + ":" : "") + (num ? std::to_string(i + 1) + ":" : "");
                if (only && !invert) {
                    for (auto it = std::sregex_iterator(lines[i].begin(), lines[i].end(), re); it != std::sregex_iterator(); ++it)
                        c.out += prefix + it->str() + "\n";
                } else {
                    c.out += prefix + lines[i] + "\n";
                }
                last_printed = (long)i;
                after_left = after;
                if (max_count > 0 && matches >= max_count) break;
            } else if (after_left > 0 && !quiet && !files_only && !count) {
                c.out += (show_name ? f.first + "-" : "") + (num ? std::to_string(i + 1) + "-" : "") + lines[i] + "\n";
                last_printed = (long)i;
                after_left--;
            }
            if (c.out.size() > (8u << 20)) break;
        }
        if (count) c.out += (show_name ? f.first + ":" : "") + std::to_string(matches) + "\n";
        if (files_only && matches) c.out += f.first + "\n";
        if (quiet && any) return 0;
    }
    return any ? 0 : 1;
}



int c_mkdir(Cmd& c) {
    Opts o = getopts(c.args, "m");
    if (o.ops.empty()) return c.fail("missing operand", 2);
    int status = 0;
    for (auto& d : o.ops) {
        std::string p = c.path(d);
        if (vfs::exists(p)) { if (!o.has('p')) { c.fail(d + ": File exists"); status = 1; } continue; }
        if (!o.has('p') && !vfs::is_dir(vfs::dirname(p))) { c.fail(d + ": No such file or directory (use -p)"); status = 1; continue; }
        std::string e;
        if (!vfs::mkdirs(p, &e)) { c.fail(d + ": " + e); status = 1; }
    }
    return status;
}

int c_rmdir(Cmd& c) {
    Opts o = getopts(c.args, "");
    int status = 0;
    for (auto& d : o.ops) {
        std::string p = c.path(d);
        std::vector<vfs::Entry> es;
        if (!vfs::is_dir(p)) { c.fail(d + ": Not a directory"); status = 1; continue; }
        vfs::list_dir(p, es);
        if (!es.empty()) { c.fail(d + ": Directory not empty"); status = 1; continue; }
        std::string e;
        if (!vfs::remove_tree(p, &e)) { c.fail(d + ": " + e); status = 1; }
    }
    return status;
}

int c_rm(Cmd& c) {
    Opts o = getopts(c.args, "");
    bool rec = o.has('r') || o.has('R'), force = o.has('f');
    if (o.ops.empty()) return force ? 0 : c.fail("missing operand", 2);
    int status = 0;
    for (auto& f : o.ops) {
        std::string p = c.path(f);
        if (p == "/" && rec && !o.has_long("no-preserve-root")) {
            c.fail("it is dangerous to operate recursively on '/' (the whole SD card); use --no-preserve-root to do it anyway");
            status = 1;
            continue;
        }
        vfs::Stat st = vfs::stat(p);
        if (!st.exists) { if (!force) { c.fail(f + ": No such file or directory"); status = 1; } continue; }
        if (st.is_dir && !rec) { c.fail(f + ": Is a directory (use -r)"); status = 1; continue; }
        c.before_write(p);
        std::string e;
        if (!vfs::remove_tree(p, &e)) { c.fail(f + ": " + e); status = 1; }
    }
    return status;
}

int c_cp_mv(Cmd& c, bool move) {
    Opts o = getopts(c.args, "");
    bool rec = o.has('r') || o.has('R') || o.has('a') || move, no_clobber = o.has('n');
    if (o.ops.size() < 2) return c.fail("missing destination", 2);
    std::string dest = c.path(o.ops.back());
    bool dest_dir = vfs::is_dir(dest);
    if (o.ops.size() > 2 && !dest_dir) return c.fail(o.ops.back() + ": Not a directory");
    int status = 0;
    for (size_t i = 0; i + 1 < o.ops.size(); i++) {
        std::string src = c.path(o.ops[i]);
        vfs::Stat st = vfs::stat(src);
        if (!st.exists) { c.fail(o.ops[i] + ": No such file or directory"); status = 1; continue; }
        if (st.is_dir && !rec) { c.fail(o.ops[i] + ": Is a directory (use -r)"); status = 1; continue; }
        std::string target = dest_dir ? vfs::join(dest, vfs::basename(src)) : dest;
        if (target == src) { c.fail("'" + o.ops[i] + "' and '" + o.ops.back() + "' are the same file"); status = 1; continue; }
        if (starts_with(target + "/", src + "/") && st.is_dir) { c.fail("cannot copy a directory into itself"); status = 1; continue; }
        if (no_clobber && vfs::exists(target)) continue;
        c.before_write(target);
        if (move) c.before_write(src);
        std::string e;
        if (vfs::is_file(target) && st.is_dir) { c.fail(o.ops.back() + ": cannot overwrite a file with a directory"); status = 1; continue; }
        bool ok = move ? vfs::rename(src, target, &e) : vfs::copy_tree(src, target, &e);
        if (!ok) { c.fail(o.ops[i] + ": " + e); status = 1; }
        else if (o.has('v')) c.out += "'" + o.ops[i] + "' -> '" + target + "'\n";
    }
    return status;
}
int c_cp(Cmd& c) { return c_cp_mv(c, false); }
int c_mv(Cmd& c) { return c_cp_mv(c, true); }


int c_truncate(Cmd& c) {
    Opts o = getopts(c.args, "s");
    if (!o.vals.count('s') || o.ops.empty()) return c.fail("usage: truncate -s SIZE FILE...", 2);
    uint64_t size = parse_size(o.val('s'));
    for (auto& f : o.ops) {
        std::string p = c.path(f), d;
        vfs::read_file(p, d);
        d.resize((size_t)size, '\0');
        c.write_file(p, d, false);
    }
    return 0;
}


uint64_t tree_size(Cmd& c, const std::string& p, uint64_t* files = nullptr) {
    vfs::Stat st = vfs::stat(p);
    if (!st.is_dir) { if (files) (*files)++; return st.size; }
    uint64_t total = 0;
    vfs::walk(p, {}, [&](const std::string&, const vfs::Entry& e) {
        if (!e.is_dir) { total += e.size; if (files) (*files)++; }
        return c.alive();
    });
    return total;
}

int c_du(Cmd& c) {
    Opts o = getopts(c.args, "d");
    bool human = o.has('h'), summary = o.has('s'), all = o.has('a');
    int maxd = o.vals.count('d') ? atoi(o.val('d').c_str()) : (summary ? 0 : 1);
    if (o.ops.empty()) o.ops.push_back(".");
    for (auto& f : o.ops) {
        std::string p = c.path(f);
        if (!vfs::exists(p)) { c.fail(f + ": No such file or directory"); continue; }
        std::vector<std::pair<std::string, uint64_t>> rows;
        if (maxd >= 1 && vfs::is_dir(p)) {
            std::vector<vfs::Entry> es;
            vfs::list_dir(p, es);
            for (auto& e : es) {
                if (!e.is_dir && !all) continue;
                rows.emplace_back(vfs::join(f, e.name), e.is_dir ? tree_size(c, vfs::join(p, e.name)) : e.size);
                if (!c.alive()) break;
            }
        }
        uint64_t total = tree_size(c, p);
        for (auto& r : rows) c.out += size_str(r.second, human) + "\t" + r.first + "\n";
        c.out += size_str(total, human) + "\t" + f + "\n";
    }
    return 0;
}

int c_df(Cmd& c) {
    Opts o = getopts(c.args, "");
    uint64_t total = 0, free_b = 0;
    if (!vfs::disk_space("/", total, free_b)) return c.fail("cannot read the SD card's free space");
    bool h = o.has('h') || true;
    c.out += "Filesystem      Size      Used     Avail  Use%  Mounted on\n";
    char buf[160];
    int pct = total ? (int)((total - free_b) * 100 / total) : 0;
    snprintf(buf, sizeof buf, "%-12s %8s %9s %9s  %3d%%  /\n", "sdmc", size_str(total, h).c_str(),
             size_str(total - free_b, h).c_str(), size_str(free_b, h).c_str(), pct);
    c.out += buf;
    return 0;
}

int c_tree(Cmd& c) {
    Opts o = getopts(c.args, "L");
    int maxd = o.vals.count('L') ? atoi(o.val('L').c_str()) : 3;
    bool all = o.has('a'), dirs = o.has('d');
    std::string root = o.ops.empty() ? "." : o.ops[0];
    std::string p = c.path(root);
    if (!vfs::is_dir(p)) return c.fail(root + ": Not a directory");
    c.out += root + "\n";
    int nd = 0, nf = 0;
    size_t lines = 0;
    std::function<void(const std::string&, const std::string&, int)> rec = [&](const std::string& vp, const std::string& prefix, int depth) {
        std::vector<vfs::Entry> es;
        vfs::list_dir(vp, es);
        std::vector<vfs::Entry> shown;
        for (auto& e : es)
            if ((all || e.name[0] != '.') && (!dirs || e.is_dir)) shown.push_back(e);
        for (size_t i = 0; i < shown.size(); i++) {
            if (!c.alive() || lines > 5000) return;
            bool last = i + 1 == shown.size();
            c.out += prefix + (last ? "└── " : "├── ") + shown[i].name + (shown[i].is_dir ? "/" : "") + "\n";
            lines++;
            if (shown[i].is_dir) {
                nd++;
                if (depth < maxd) rec(vfs::join(vp, shown[i].name), prefix + (last ? "    " : "│   "), depth + 1);
            } else {
                nf++;
            }
        }
    };
    rec(p, "", 1);
    if (lines > 5000) c.out += "... (truncated)\n";
    c.out += "\n" + std::to_string(nd) + " directories, " + std::to_string(nf) + " files\n";
    return 0;
}


int c_uniq(Cmd& c) {
    Opts o = getopts(c.args, "");
    std::string d;
    if (!c.read_input(o.ops.empty() ? "-" : o.ops[0], d)) return 1;
    auto lines = text_lines(d);
    bool cnt = o.has('c'), dup = o.has('d'), uni = o.has('u'), ic = o.has('i');
    for (size_t i = 0; i < lines.size();) {
        size_t j = i + 1;
        while (j < lines.size() && (ic ? to_lower(lines[j]) == to_lower(lines[i]) : lines[j] == lines[i])) j++;
        size_t n = j - i;
        if ((!dup || n > 1) && (!uni || n == 1)) {
            if (cnt) {
                char buf[16];
                snprintf(buf, sizeof buf, "%7zu ", n);
                c.out += buf;
            }
            c.out += lines[i] + "\n";
        }
        i = j;
    }
    return 0;
}

std::vector<std::pair<int, int>> parse_ranges(const std::string& spec) {
    std::vector<std::pair<int, int>> r;
    for (auto& part : split(spec, ',', false)) {
        size_t dash = part.find('-');
        if (dash == std::string::npos) { int n = atoi(part.c_str()); r.emplace_back(n, n); }
        else {
            int a = dash == 0 ? 1 : atoi(part.substr(0, dash).c_str());
            int b = dash + 1 >= part.size() ? 1 << 30 : atoi(part.substr(dash + 1).c_str());
            r.emplace_back(a, b);
        }
    }
    return r;
}

int c_cut(Cmd& c) {
    Opts o = getopts(c.args, "dfc");
    std::string delim = o.val('d', "\t");
    std::string d;
    if (!c.read_input(o.ops.empty() ? "-" : o.ops[0], d)) return 1;
    bool chars = o.vals.count('c') > 0;
    auto ranges = parse_ranges(chars ? o.val('c') : o.val('f', "1"));
    auto in_range = [&](int n) {
        for (auto& r : ranges) if (n >= r.first && n <= r.second) return true;
        return false;
    };
    for (auto& l : text_lines(d)) {
        std::string out;
        if (chars) {
            for (size_t i = 0; i < l.size(); i++) if (in_range((int)i + 1)) out += l[i];
        } else {
            if (l.find(delim[0]) == std::string::npos && !o.has('s')) { c.out += l + "\n"; continue; }
            auto fields = split(l, delim[0]);
            bool first = true;
            for (size_t i = 0; i < fields.size(); i++) {
                if (!in_range((int)i + 1)) continue;
                if (!first) out += delim[0];
                out += fields[i];
                first = false;
            }
        }
        c.out += out + "\n";
    }
    return 0;
}

std::string expand_set(const std::string& s) {
    std::string u = unescape(s);
    if (u == "[:upper:]") return "ABCDEFGHIJKLMNOPQRSTUVWXYZ";
    if (u == "[:lower:]") return "abcdefghijklmnopqrstuvwxyz";
    if (u == "[:digit:]") return "0123456789";
    if (u == "[:space:]") return " \t\n\r\v\f";
    std::string out;
    for (size_t i = 0; i < u.size(); i++) {
        if (i + 2 < u.size() && u[i + 1] == '-') {
            for (int ch = (unsigned char)u[i]; ch <= (unsigned char)u[i + 2]; ch++) out += (char)ch;
            i += 2;
        } else {
            out += u[i];
        }
    }
    return out;
}

int c_tr(Cmd& c) {
    Opts o = getopts(c.args, "");
    if (o.ops.empty()) return c.fail("usage: tr [-ds] SET1 [SET2]", 2);
    std::string s1 = expand_set(o.ops[0]), s2 = o.ops.size() > 1 ? expand_set(o.ops[1]) : "";
    bool del = o.has('d'), squeeze = o.has('s');
    std::string out;
    for (char ch : *c.in) {
        size_t k = s1.find(ch);
        if (del) { if (k == std::string::npos) out += ch; continue; }
        char r = ch;
        if (k != std::string::npos && !s2.empty()) r = s2[std::min(k, s2.size() - 1)];
        if (squeeze && !out.empty() && out.back() == r && (s2.empty() ? s1 : s2).find(r) != std::string::npos) continue;
        out += r;
    }
    c.out += out;
    return 0;
}

// ─── sed ─────────────────────────────────────────────────────────────────────

struct SedCmd {
    int addr_kind = 0;   // 0 none, 1 line, 2 last, 3 regex
    long line1 = 0, line2 = 0;
    int addr2_kind = 0;
    std::regex re1, re2;
    char op = 0;         // s d p q = a i c y
    std::regex sre;
    std::string repl;
    bool global = false, print = false;
    int nth = 1;
    std::string text;    // a/i/c
    bool in_range = false;
    bool negate = false;
};

std::string sed_repl_to_ecma(const std::string& r) {
    std::string out;
    for (size_t i = 0; i < r.size(); i++) {
        char ch = r[i];
        if (ch == '\\' && i + 1 < r.size()) {
            char n = r[++i];
            if (isdigit((unsigned char)n)) { out += "$"; out += n; }
            else if (n == 'n') out += "\n";
            else if (n == 't') out += "\t";
            else if (n == 'r') out += "\r";
            else if (n == 'f') out += "\f";
            else if (n == 'v') out += "\v";
            else if (n == 'a') out += "\a";
            else if (n == '&') out += "&";
            else out += n;
        } else if (ch == '&') {
            out += "$&";
        } else if (ch == '$') {
            out += "$$";
        } else {
            out += ch;
        }
    }
    return out;
}

bool parse_sed(const std::string& script, bool ext, std::vector<SedCmd>& cmds, std::string& err) {
    size_t i = 0;
    auto read_delim = [&](char d, std::string& out) {
        while (i < script.size() && script[i] != d) {
            if (script[i] == '\\' && i + 1 < script.size()) {
                if (script[i + 1] == d) { out += d; i += 2; continue; }
                out += script[i];
                out += script[i + 1];
                i += 2;
                continue;
            }
            out += script[i++];
        }
        if (i >= script.size()) return false;
        i++;
        return true;
    };
    auto parse_addr = [&](int& kind, long& line, std::regex& re) {
        if (i < script.size() && isdigit((unsigned char)script[i])) {
            kind = 1;
            line = 0;
            while (i < script.size() && isdigit((unsigned char)script[i])) line = line * 10 + (script[i++] - '0');
        } else if (i < script.size() && script[i] == '$') {
            kind = 2;
            i++;
        } else if (i < script.size() && script[i] == '/') {
            i++;
            std::string pat;
            if (!read_delim('/', pat)) { err = "unterminated address regex"; return false; }
            std::string e;
            if (!make_regex(pat, ext, false, false, false, re, e)) { err = e; return false; }
            kind = 3;
        }
        return true;
    };
    while (i < script.size()) {
        while (i < script.size() && (isspace((unsigned char)script[i]) || script[i] == ';')) i++;
        if (i >= script.size()) break;
        SedCmd c;
        if (!parse_addr(c.addr_kind, c.line1, c.re1)) return false;
        if (c.addr_kind && i < script.size() && script[i] == ',') {
            i++;
            if (!parse_addr(c.addr2_kind, c.line2, c.re2)) return false;
        }
        while (i < script.size() && isspace((unsigned char)script[i])) i++;
        if (i < script.size() && script[i] == '!') { c.negate = true; i++; }
        if (i >= script.size()) { err = "missing command"; return false; }
        c.op = script[i++];
        if (c.op == 's' || c.op == 'y') {
            if (i >= script.size()) { err = "unterminated s command"; return false; }
            char d = script[i++];
            std::string pat, rep;
            if (!read_delim(d, pat) || !read_delim(d, rep)) { err = "unterminated s command"; return false; }
            bool icase = false;
            while (i < script.size() && script[i] != ';' && script[i] != '\n' && script[i] != '}') {
                char f = script[i++];
                if (f == 'g') c.global = true;
                else if (f == 'p') c.print = true;
                else if (f == 'i' || f == 'I') icase = true;
                else if (isdigit((unsigned char)f)) c.nth = f - '0';
            }
            if (c.op == 'y') { c.text = pat; c.repl = rep; }
            else {
                std::string e;
                if (!make_regex(pat, ext, icase, false, false, c.sre, e)) { err = e; return false; }
                c.repl = sed_repl_to_ecma(rep);
            }
        } else if (c.op == 'a' || c.op == 'i' || c.op == 'c') {
            if (i < script.size() && script[i] == '\\') i++;
            while (i < script.size() && script[i] == ' ') i++;
            size_t end = script.find('\n', i);
            c.text = unescape(script.substr(i, end == std::string::npos ? std::string::npos : end - i));
            i = end == std::string::npos ? script.size() : end;
        } else if (!strchr("dpq=", c.op)) {
            err = std::string("unsupported command '") + c.op + "' (supported: s, y, d, p, q, =, a, i, c)";
            return false;
        }
        cmds.push_back(std::move(c));
    }
    return true;
}

int c_sed(Cmd& c) {
    std::vector<std::string> scripts;
    bool quiet = false, inplace = false, ext = false;
    std::vector<std::string> files;
    for (size_t i = 1; i < c.args.size(); i++) {
        const std::string& a = c.args[i];
        if (a == "-n") quiet = true;
        else if (starts_with(a, "-i")) inplace = true;
        else if (a == "-E" || a == "-r") ext = true;
        else if (a == "-e" && i + 1 < c.args.size()) scripts.push_back(c.args[++i]);
        else if (a.size() > 1 && a[0] == '-' && a.find_first_not_of("nEr", 1) == std::string::npos) {
            if (a.find('n') != std::string::npos) quiet = true;
            if (a.find('E') != std::string::npos || a.find('r') != std::string::npos) ext = true;
        } else if (scripts.empty()) scripts.push_back(a);
        else files.push_back(a);
    }
    if (scripts.empty()) return c.fail("usage: sed [-n] [-i] [-E] SCRIPT [FILE...]", 2);
    std::vector<SedCmd> cmds;
    std::string err;
    if (!parse_sed(join(scripts, "\n"), ext, cmds, err)) return c.fail(err, 2);
    auto process = [&](const std::string& data, std::string& out) {
        auto lines = text_lines(data);
        bool quit = false;
        for (size_t ln = 0; ln < lines.size() && !quit; ln++) {
            std::string line = lines[ln];
            bool deleted = false;
            std::string before, after;
            for (auto& sc : cmds) {
                auto match1 = [&](int kind, long n, std::regex& re) {
                    if (kind == 1) return (long)ln + 1 == n;
                    if (kind == 2) return ln + 1 == lines.size();
                    if (kind == 3) return std::regex_search(line, re);
                    return true;
                };
                bool sel;
                if (!sc.addr_kind) sel = true;
                else if (!sc.addr2_kind) sel = match1(sc.addr_kind, sc.line1, sc.re1);
                else {
                    if (!sc.in_range) {
                        if (match1(sc.addr_kind, sc.line1, sc.re1)) {
                            sel = true;
                            sc.in_range = !(sc.addr2_kind == 1 && sc.line2 <= (long)ln + 1);
                        } else sel = false;
                    } else {
                        sel = true;
                        if (match1(sc.addr2_kind, sc.line2, sc.re2)) sc.in_range = false;
                    }
                }
                if (sc.negate) sel = !sel;
                if (!sel) continue;
                switch (sc.op) {
                    case 's': {
                        std::string res;
                        if (sc.global) {
                            res = std::regex_replace(line, sc.sre, sc.repl);
                        } else {
                            int count = 0;
                            std::smatch m;
                            std::string rest = line;
                            res.clear();
                            bool done = false;
                            while (!done && std::regex_search(rest, m, sc.sre)) {
                                count++;
                                if (count == sc.nth) {
                                    res += m.prefix().str() + m.format(sc.repl);
                                    res += m.suffix().str();
                                    done = true;
                                } else {
                                    size_t adv = (size_t)m.position(0) + std::max<size_t>(1, (size_t)m.length(0));
                                    res += rest.substr(0, adv);
                                    rest = rest.substr(std::min(adv, rest.size()));
                                }
                            }
                            if (!done) res = line;
                        }
                        bool changed = res != line;
                        line = res;
                        if (changed && sc.print) out += line + "\n";
                        break;
                    }
                    case 'y':
                        for (auto& ch : line) {
                            size_t k = sc.text.find(ch);
                            if (k != std::string::npos && k < sc.repl.size()) ch = sc.repl[k];
                        }
                        break;
                    case 'd': deleted = true; break;
                    case 'p': out += line + "\n"; break;
                    case 'q': quit = true; break;
                    case '=': out += std::to_string(ln + 1) + "\n"; break;
                    case 'a': after += sc.text + "\n"; break;
                    case 'i': before += sc.text + "\n"; break;
                    case 'c': line = sc.text; break;
                }
                if (deleted) break;
            }
            out += before;
            if (!deleted && !quiet) out += line + "\n";
            out += after;
        }
    };
    if (files.empty()) {
        if (inplace) return c.fail("-i needs a file", 2);
        process(*c.in, c.out);
        return 0;
    }
    int status = 0;
    for (auto& f : files) {
        std::string d;
        if (!c.read_input(f, d)) { status = 1; continue; }
        for (auto& sc : cmds) sc.in_range = false;
        if (inplace) {
            std::string out;
            process(d, out);
            // Keep "no final newline" files that way.
            if (!d.empty() && d.back() != '\n' && !out.empty() && out.back() == '\n') out.pop_back();
            c.write_file(c.path(f), out, false);
        } else {
            process(d, c.out);
        }
    }
    return status;
}


int c_basename(Cmd& c) {
    if (c.args.size() < 2) return c.fail("missing operand", 2);
    std::string b = vfs::basename(c.args[1]);
    if (b.empty() && c.args[1].size() > 1) b = vfs::basename(c.args[1].substr(0, c.args[1].size() - 1));
    if (c.args.size() > 2 && ends_with(b, c.args[2]) && b != c.args[2]) b = b.substr(0, b.size() - c.args[2].size());
    c.out += b + "\n";
    return 0;
}
int c_dirname(Cmd& c) {
    if (c.args.size() < 2) return c.fail("missing operand", 2);
    std::string d = vfs::dirname(c.args[1]);
    c.out += d + "\n";
    return 0;
}
int c_realpath(Cmd& c) {
    for (size_t i = 1; i < c.args.size(); i++) c.out += c.path(c.args[i]) + "\n";
    return 0;
}







int c_whoami(Cmd& c) { c.out += "switch\n"; return 0; }
int c_hostname(Cmd& c) { c.out += std::string(platform::is_switch() ? "nintendo-switch" : "nxsh-host") + "\n"; return 0; }

int c_sysinfo(Cmd& c) {
    Json s = platform::system_info();
    for (auto& m : s.items()) c.out += m.first + ": " + (m.second.is_string() ? m.second.str() : m.second.dump()) + "\n";
    return 0;
}


int c_help(Cmd& c) {
    const auto& h = help_table();
    if (c.args.size() > 1) {
        auto it = h.find(c.args[1]);
        if (it == h.end()) return c.fail("no such command: " + c.args[1]);
        c.out += it->second + "\n";
        return 0;
    }
    c.out += "nxsh: the OpenCodeNX shell, written to run bash scripts as bash does. Pipes |, redirects < > >> 2>&1 &>\n"
             "<<EOF <<< exec 3>file, <(cmd) >(cmd), && || ;, functions, local, arrays and declare -A, [[ ]] with =~,\n"
             "case, for/while/until/select, $VAR ${VAR:-x} ${VAR//a/b} ${#VAR} $(cmd) $((1+2)), globs * ? [..] {a,b} {1..9}\n"
             "and extglob @(a|b), set -euo pipefail, trap, getopts, read, printf, jobs with & and wait.\n"
             "The filesystem is the SD card (\"/\").\n\nCommands:\n";
    for (auto& kv : h) c.out += "  " + kv.second + "\n";
    return 0;
}








int c_base64(Cmd& c) {
    Opts o = getopts(c.args, "w");
    std::string d;
    if (!c.read_input(o.ops.empty() ? "-" : o.ops[0], d)) return 1;
    if (o.has('d')) c.out += base64_decode(d);
    else {
        std::string e = base64_encode(d);
        for (size_t i = 0; i < e.size(); i += 76) c.out += e.substr(i, 76) + "\n";
    }
    return 0;
}

int c_curl(Cmd& c) {
    Opts o = getopts(c.args, "oXdHAmw", {"output", "data", "header", "max-time", "request", "user-agent"});
    if (o.ops.empty()) return c.fail("usage: curl [-sSLfI] [-o FILE|-O] [-X METHOD] [-H HEADER] [-d DATA] URL", 2);
    std::string url = o.ops[0];
    if (url.find("://") == std::string::npos) url = "https://" + url;
    http::Request req;
    req.url = url;
    req.method = o.val('X', o.long_val("request", (o.vals.count('d') || o.has_long("data")) ? "POST" : "GET"));
    if (o.has('I')) req.method = "HEAD";
    req.body = o.val('d', o.long_val("data"));
    if (o.vals.count('H')) {
        std::string h = o.val('H');
        size_t colon = h.find(':');
        if (colon != std::string::npos) req.headers.emplace_back(trim(h.substr(0, colon)), trim(h.substr(colon + 1)));
    }
    for (size_t i = 1; i + 1 < c.args.size(); i++) {   // repeated -H
        if (c.args[i] != "-H" && c.args[i] != "--header") continue;
        if (o.vals.count('H') && c.args[i + 1] == o.val('H')) continue;
        std::string h = c.args[i + 1];
        size_t colon = h.find(':');
        if (colon != std::string::npos) req.headers.emplace_back(trim(h.substr(0, colon)), trim(h.substr(colon + 1)));
    }
    long maxt = atol(o.val('m', o.long_val("max-time", "60")).c_str());
    req.timeout_sec = maxt > 0 ? maxt : 60;
    req.cancel = c.sh->opt.cancel;
    std::string out_file = o.val('o', o.long_val("output"));
    if (o.has('O')) out_file = vfs::basename(url.substr(0, url.find('?')));
    if (!out_file.empty()) {
        std::string p = c.path(out_file);
        c.before_write(p);
        http::Response r = http::download(url, p, nullptr, c.sh->opt.cancel);
        if (!r.ok()) return c.fail(r.error.empty() ? "HTTP " + std::to_string(r.status) : r.error, 22);
        if (!o.has('s')) c.err += "saved " + human_bytes(vfs::stat(p).size) + " to " + p + "\n";
        return 0;
    }
    req.max_body = 8u << 20;
    http::Response r = http::perform(req);
    if (!r.error.empty() && r.status == 0) return c.fail(r.error, 6);
    if (o.has('I') || o.has('i')) {
        c.out += "HTTP " + std::to_string(r.status) + "\n";
        for (auto& h : r.headers) c.out += h.first + ": " + h.second + "\n";
        if (o.has('I')) return 0;
        c.out += "\n";
    }
    if (o.has('f') && r.status >= 400) return c.fail("HTTP " + std::to_string(r.status), 22);
    if (vfs::looks_binary(r.body)) {
        c.err += "curl: binary response (" + human_bytes(r.body.size()) + "); use -o FILE to save it\n";
        return 0;
    }
    c.out += r.body;
    return r.status >= 400 ? 22 : 0;
}

int c_wget(Cmd& c) {
    Opts o = getopts(c.args, "OP");
    if (o.ops.empty()) return c.fail("usage: wget [-q] [-O FILE] [-P DIR] URL", 2);
    std::string url = o.ops[0];
    std::string name = o.val('O');
    if (name == "-") {
        http::Request req;
        req.url = url;
        req.cancel = c.sh->opt.cancel;
        http::Response r = http::perform(req);
        if (!r.ok()) return c.fail(r.error.empty() ? "HTTP " + std::to_string(r.status) : r.error, 8);
        c.out += r.body;
        return 0;
    }
    if (name.empty()) {
        name = vfs::basename(url.substr(0, url.find('?')));
        if (name.empty()) name = "index.html";
    }
    std::string dir = o.vals.count('P') ? c.path(o.val('P')) : c.sh->cwd;
    std::string p = vfs::normalize(dir, name);
    c.before_write(p);
    http::Response r = http::download(url, p, nullptr, c.sh->opt.cancel);
    if (!r.ok()) return c.fail(r.error.empty() ? "HTTP " + std::to_string(r.status) : r.error, 8);
    if (!o.has('q')) c.err += "saved '" + p + "' (" + human_bytes(vfs::stat(p).size) + ")\n";
    return 0;
}

int c_tee(Cmd& c) {
    Opts o = getopts(c.args, "");
    for (auto& f : o.ops) c.write_file(c.path(f), *c.in, o.has('a'));
    c.out += *c.in;
    return 0;
}


std::string detect_type(const std::string& vp, const std::string& head) {
    auto at = [&](size_t off, const char* magic) { return head.size() >= off + strlen(magic) && head.compare(off, strlen(magic), magic) == 0; };
    std::string ext = vfs::extension(vp);
    if (at(0x10, "NRO0")) return "Nintendo Switch homebrew executable (NRO)";
    if (at(0, "PFS0")) return "Nintendo Switch package (PFS0" + std::string(ext == ".nsp" ? ", NSP)" : ")");
    if (at(0, "NSO0")) return "Nintendo Switch executable (NSO)";
    if (at(0x100, "HEAD")) return "Nintendo Switch game card image (XCI)";
    if (at(0, "PK\x03\x04")) return "Zip archive";
    if (at(0, "\x89PNG")) return "PNG image";
    if (at(0, "\xFF\xD8\xFF")) return "JPEG image";
    if (at(0, "GIF8")) return "GIF image";
    if (at(0, "RIFF") && at(8, "WEBP")) return "WebP image";
    if (at(0, "\x1F\x8B")) return "gzip compressed data";
    if (at(0, "7z\xBC\xAF")) return "7-zip archive";
    if (at(0, "Rar!")) return "RAR archive";
    if (at(0, "KIP1")) return "Nintendo Switch kernel initial process (KIP)";
    if (at(0, "\x7F" "ELF")) return "ELF executable";
    if (at(0, "%PDF")) return "PDF document";
    if (head.empty()) return "empty";
    if (vfs::looks_binary(head)) {
        if (ext == ".bin") return "binary data (payload or firmware blob?)";
        return "binary data";
    }
    std::string t = trim(head);
    if (!t.empty() && (t[0] == '{' || t[0] == '[') && Json::parse_or(head).type() != Json::Type::Null) return "JSON text";
    if (ext == ".ini" || (!t.empty() && t[0] == '[')) return "INI configuration text";
    if (ext == ".lua") return "Lua script";
    if (ext == ".md") return "Markdown text";
    return "UTF-8 text";
}

int c_file(Cmd& c) {
    int status = 0;
    for (size_t i = 1; i < c.args.size(); i++) {
        std::string p = c.path(c.args[i]);
        vfs::Stat st = vfs::stat(p);
        if (!st.exists) { c.out += c.args[i] + ": cannot open (No such file or directory)\n"; status = 1; continue; }
        if (st.is_dir) { c.out += c.args[i] + ": directory\n"; continue; }
        std::string head;
        vfs::read_file(p, head, st.size > (1 << 20) ? 4096 : (1 << 20));
        c.out += c.args[i] + ": " + detect_type(p, head) + "\n";
    }
    return status;
}

int c_strings(Cmd& c) {
    Opts o = getopts(c.args, "n");
    size_t minlen = (size_t)atoi(o.val('n', "4").c_str());
    std::string d;
    if (!c.read_input(o.ops.empty() ? "-" : o.ops[0], d)) return 1;
    std::string cur;
    size_t count = 0;
    for (char ch : d) {
        if (ch >= 32 && ch < 127) { cur += ch; continue; }
        if (cur.size() >= minlen) { c.out += cur + "\n"; if (++count > 20000) break; }
        cur.clear();
    }
    if (cur.size() >= minlen) c.out += cur + "\n";
    return 0;
}

int c_rev(Cmd& c) {
    std::string d;
    if (!c.read_input(c.args.size() > 1 ? c.args[1] : "-", d)) return 1;
    for (auto& l : text_lines(d)) { std::string r(l.rbegin(), l.rend()); c.out += r + "\n"; }
    return 0;
}

int c_nl(Cmd& c) {
    std::string d;
    if (!c.read_input(c.args.size() > 1 ? c.args[1] : "-", d)) return 1;
    int n = 1;
    for (auto& l : text_lines(d)) {
        char buf[16];
        if (trim(l).empty()) { c.out += "\n"; continue; }
        snprintf(buf, sizeof buf, "%6d\t", n++);
        c.out += buf + l + "\n";
    }
    return 0;
}

// Minimal jq: . .a .a.b .a[0] .[] .a[] keys length, joined with |.
bool jq_apply(const Json& in, const std::string& f, std::vector<Json>& out, std::string& err) {
    std::string filt = trim(f);
    if (filt == "." || filt.empty()) { out.push_back(in); return true; }
    if (filt == "keys") {
        Json k = Json::array();
        for (auto& m : in.items()) k.push_back(m.first);
        out.push_back(k);
        return true;
    }
    if (filt == "length") { out.push_back(Json((int64_t)(in.is_string() ? in.str().size() : in.size()))); return true; }
    if (filt == "type") {
        const char* names[] = {"null", "boolean", "number", "string", "array", "object"};
        out.push_back(Json(names[(int)in.type()]));
        return true;
    }
    if (filt[0] != '.') { err = "unsupported filter: " + filt; return false; }
    std::vector<Json> cur = {in};
    size_t i = 1;
    while (i <= filt.size()) {
        if (i == filt.size()) break;
        std::vector<Json> next;
        if (filt[i] == '[') {
            size_t close = filt.find(']', i);
            if (close == std::string::npos) { err = "missing ]"; return false; }
            std::string idx = filt.substr(i + 1, close - i - 1);
            for (auto& v : cur) {
                if (idx.empty()) {
                    if (v.is_array()) for (auto& e : v.elements()) next.push_back(e);
                    else if (v.is_object()) for (auto& m : v.items()) next.push_back(m.second);
                } else if (idx[0] == '"') {
                    next.push_back(v[idx.substr(1, idx.size() - 2)]);
                } else {
                    long k = atol(idx.c_str());
                    if (k < 0) k += (long)v.size();
                    next.push_back(v[(size_t)std::max<long>(0, k)]);
                }
            }
            i = close + 1;
        } else {
            if (filt[i] == '.') i++;
            size_t j = i;
            while (j < filt.size() && filt[j] != '.' && filt[j] != '[') j++;
            std::string key = filt.substr(i, j - i);
            if (key.empty()) { i = j; continue; }
            for (auto& v : cur) next.push_back(v[key]);
            i = j;
        }
        cur.swap(next);
    }
    out.insert(out.end(), cur.begin(), cur.end());
    return true;
}

int c_jq(Cmd& c) {
    Opts o = getopts(c.args, "");
    std::string filter = o.ops.empty() ? "." : o.ops[0];
    std::string d;
    if (!c.read_input(o.ops.size() > 1 ? o.ops[1] : "-", d)) return 1;
    Json in;
    std::string err;
    if (!Json::parse(d, in, &err, true)) return c.fail("parse error: " + err, 2);
    std::vector<Json> vals = {in};
    for (auto& stage : split(filter, '|')) {
        std::vector<Json> next;
        for (auto& v : vals)
            if (!jq_apply(v, stage, next, err)) return c.fail(err, 3);
        vals.swap(next);
    }
    for (auto& v : vals) {
        if (o.has('r') && v.is_string()) c.out += v.str() + "\n";
        else c.out += v.dump(o.has('c') ? -1 : 2) + "\n";
    }
    return 0;
}

int c_noop(Cmd&) { return 0; }
int c_ln(Cmd& c) { return c.fail("the SD card (FAT32/exFAT) does not support links; use cp instead"); }

}  // namespace

const std::map<std::string, std::string>& help_table() {
    static const std::map<std::string, std::string> k = [] {
        std::map<std::string, std::string> m = {
        {"base64", "base64 [-d] [FILE]                 encode/decode base64"},
        {"basename", "basename PATH [SUFFIX]             file name part of a path"},
        {"break", "break [N]                          leave a for/while loop"},
        {"cd", "cd [DIR]                           change directory"},
        {"continue", "continue                           next loop iteration"},
        {"cp", "cp [-rnv] SRC... DEST              copy files and folders"},
        {"curl", "curl [-sSLfIi] [-o F|-O] [-X M] [-H H] [-d D] URL   HTTP requests"},
        {"cut", "cut -d C -f LIST | -c LIST [FILE]  select columns"},
        {"df", "df [-h]                            SD card free space"},
        {"dirname", "dirname PATH                       folder part of a path"},
        {"du", "du [-sha] [-d N] [PATH...]         disk usage"},
        {"echo", "echo [-ne] ARGS...                 print arguments"},
        {"env", "env                                list variables"},
        {"exit", "exit [N]                           stop the script"},
        {"sh", "sh|bash [-c SCRIPT | FILE] [ARGS]   run a script ($1…, $#, $@); ./script.sh works too"},
        {"source", "source|. FILE [ARGS]                run a file in the current shell"},
        {"export", "export NAME=VALUE                  set a variable"},
        {"false", "false                              exit with status 1"},
        {"file", "file FILE...                       detect file types (NRO, NSP, XCI, zip...)"},
        {"grep", "grep [-rinvlcEFwoqh] [-A/-B/-C N] [--include G] PATTERN [FILE...]"},
        {"head", "head [-n N] [FILE...]              first lines"},
        {"help", "help [COMMAND]                     this list"},
        {"jq", "jq [-rc] FILTER [FILE]             query JSON (. .a.b .a[0] .[] keys length)"},
        {"mkdir", "mkdir [-p] DIR...                  create folders"},
        {"mv", "mv [-nv] SRC... DEST               move/rename"},
        {"nl", "nl [FILE]                          number lines"},
        {"printf", "printf FORMAT [ARGS...]            formatted output"},
        {"pwd", "pwd                                current directory"},
        {"read", "read [NAME...]                     read a line of input into variables"},
        {"realpath", "realpath PATH...                   absolute path"},
        {"rev", "rev [FILE]                         reverse lines"},
        {"rm", "rm [-rf] PATH...                   remove files and folders"},
        {"rmdir", "rmdir DIR...                       remove empty folders"},
        {"sed", "sed [-n] [-i] [-E] SCRIPT [FILE]   stream editor (s///g, d, p, q, =, a, i, c, y; addresses)"},
        {"strings", "strings [-n N] FILE                printable strings in a binary"},
        {"sysinfo", "sysinfo                            console facts (firmware, CFW, battery, storage)"},
        {"tail", "tail [-n N|+N] [FILE...]           last lines"},
        {"tee", "tee [-a] FILE...                   copy input to files"},
        {"test", "test EXPR / [ EXPR ]               -e -f -d -s -z -n = != -eq -lt -gt ..."},
        {"tr", "tr [-ds] SET1 [SET2]               translate characters"},
        {"tree", "tree [-a] [-d] [-L N] [DIR]        folder tree"},
        {"true", "true                               exit with status 0"},
        {"truncate", "truncate -s SIZE FILE              set a file's size"},
        {"uniq", "uniq [-cdui] [FILE]                collapse repeated lines"},
        {"unset", "unset NAME...                      remove variables"},
        {"wc", "wc [-lwc] [FILE...]                count lines/words/bytes"},
        {"wget", "wget [-q] [-O FILE|-] [-P DIR] URL download a file"},
        {"which", "which NAME...                      is it a built-in?"},
        };
        lang_help(m);
        util_help(m);
        return m;
    }();
    return k;
}

const std::map<std::string, Builtin>& builtins() {
    static const std::map<std::string, Builtin> k = [] {
        std::map<std::string, Builtin> m = {
            {"echo", c_echo}, {"pwd", c_pwd},
            {"head", c_head}, {"tail", c_tail}, {"wc", c_wc}, {"grep", c_grep}, {"egrep", c_grep},
            {"mkdir", c_mkdir}, {"rmdir", c_rmdir}, {"rm", c_rm}, {"cp", c_cp}, {"mv", c_mv},
            {"truncate", c_truncate}, {"du", c_du}, {"df", c_df},
            {"tree", c_tree}, {"uniq", c_uniq}, {"cut", c_cut}, {"tr", c_tr}, {"sed", c_sed},
            {"basename", c_basename}, {"dirname", c_dirname}, {"realpath", c_realpath},
            {"readlink", c_realpath},
            {"whoami", c_whoami}, {"hostname", c_hostname}, {"sysinfo", c_sysinfo}, {"help", c_help},
            {"base64", c_base64},
            {"curl", c_curl}, {"wget", c_wget}, {"tee", c_tee}, {"file", c_file},
            {"strings", c_strings}, {"rev", c_rev}, {"nl", c_nl}, {"jq", c_jq}, {"chmod", c_noop},
            {"chown", c_noop}, {"sync", c_noop}, {"clear", c_noop}, {"ln", c_ln}, {"fgrep", c_grep},
        };
        lang_builtins(m);
        util_builtins(m);
        return m;
    }();
    return k;
}

std::vector<std::string> builtin_names() {
    std::vector<std::string> v;
    for (auto& kv : builtins()) v.push_back(kv.first);
    return v;
}

bool is_builtin(const std::string& name) { return builtins().count(name) > 0; }

}  // namespace oc::nxsh
