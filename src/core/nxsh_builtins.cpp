// nxsh_builtins.cpp — the built-in commands of nxsh.
#include <algorithm>
#include <cstring>
#include <ctime>
#include <functional>
#include <regex>
#include <set>

#include "../platform/platform.hpp"
#include "diff.hpp"
#include "http.hpp"
#include "json.hpp"
#include "nxsh.hpp"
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

void Cmd::before_write(const std::string& vpath) {
    if (sh->opt.before_write) sh->opt.before_write(vpath);
}

void Cmd::write_file(const std::string& vpath, const std::string& data, bool append) {
    before_write(vpath);
    std::string e;
    if (!vfs::write_file(vpath, data, append, &e)) err += args[0] + ": " + vpath + ": " + e + "\n";
}

bool Cmd::read_input(const std::string& file, std::string& data) {
    if (file == "-") { data = *in; return true; }
    std::string p = path(file);
    vfs::Stat st = vfs::stat(p);
    if (!st.exists) { fail(file + ": No such file or directory"); return false; }
    if (st.is_dir) { fail(file + ": Is a directory"); return false; }
    std::string e;
    if (!vfs::read_file(p, data, 256u << 20, &e)) { fail(file + ": " + e); return false; }
    return true;
}

const std::map<std::string, std::string>& help_table();

namespace {

// Minimal getopt: flags may be combined (-la); options listed in `with_value`
// take a value (-n 5 / -n5). "--" ends options. Long options are kept as-is
// in `longs` ("--max-time=5" → {"max-time", "5"}).
struct Opts {
    std::set<char> flags;
    std::map<char, std::string> vals;
    std::vector<std::pair<std::string, std::string>> longs;
    std::vector<std::string> ops;
    bool has(char c) const { return flags.count(c) > 0; }
    std::string val(char c, const std::string& def = "") const {
        auto it = vals.find(c);
        return it == vals.end() ? def : it->second;
    }
    bool has_long(const std::string& n) const {
        for (auto& l : longs) if (l.first == n) return true;
        return false;
    }
    std::string long_val(const std::string& n, const std::string& def = "") const {
        for (auto& l : longs) if (l.first == n) return l.second;
        return def;
    }
};

Opts getopts(const std::vector<std::string>& args, const char* with_value, const std::vector<std::string>& long_with_value = {}) {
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

std::string fmt_time(int64_t sec) {
    time_t t = (time_t)sec;
    struct tm tmv;
    localtime_r(&t, &tmv);
    char buf[32];
    strftime(buf, sizeof buf, "%Y-%m-%d %H:%M", &tmv);
    return buf;
}

std::string size_str(uint64_t n, bool human) { return human ? human_bytes(n) : std::to_string(n); }

// GNU basic regular expression → ECMAScript.
std::string bre_to_ecma(const std::string& p) {
    std::string out;
    for (size_t i = 0; i < p.size(); i++) {
        char c = p[i];
        if (c == '\\' && i + 1 < p.size()) {
            char n = p[++i];
            if (strchr("(){}|+?", n)) out += n;
            else { out += '\\'; out += n; }
        } else if (strchr("(){}|+?", c)) {
            out += '\\';
            out += c;
        } else {
            out += c;
        }
    }
    return out;
}

bool make_regex(const std::string& pat, bool extended, bool icase, bool word, bool fixed, std::regex& re, std::string& err) {
    std::string p;
    if (fixed) {
        for (char c : pat) {
            if (strchr("\\^$.|?*+()[]{}", c)) p += '\\';
            p += c;
        }
    } else {
        p = extended ? pat : bre_to_ecma(pat);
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

int c_printf(Cmd& c) {
    if (c.args.size() < 2) return c.fail("usage: printf FORMAT [ARGS...]", 2);
    std::string fmt = c.args[1];
    size_t ai = 2;
    do {
        for (size_t i = 0; i < fmt.size(); i++) {
            char ch = fmt[i];
            if (ch == '\\' && i + 1 < fmt.size()) { c.out += unescape(fmt.substr(i, 2)); i++; continue; }
            if (ch != '%' || i + 1 >= fmt.size()) { c.out += ch; continue; }
            size_t j = i + 1;
            std::string spec = "%";
            while (j < fmt.size() && strchr("-+ 0#.0123456789", fmt[j])) spec += fmt[j++];
            if (j >= fmt.size()) break;
            char conv = fmt[j];
            std::string arg = ai < c.args.size() ? c.args[ai] : "";
            char buf[512];
            switch (conv) {
                case '%': c.out += '%'; break;
                case 's': snprintf(buf, sizeof buf, (spec + "s").c_str(), arg.c_str()); c.out += buf; ai++; break;
                case 'b': c.out += unescape(arg); ai++; break;
                case 'c': if (!arg.empty()) c.out += arg[0]; ai++; break;
                case 'd': case 'i': snprintf(buf, sizeof buf, (spec + "lld").c_str(), strtoll(arg.c_str(), nullptr, 0)); c.out += buf; ai++; break;
                case 'u': snprintf(buf, sizeof buf, (spec + "llu").c_str(), strtoull(arg.c_str(), nullptr, 0)); c.out += buf; ai++; break;
                case 'x': case 'X': case 'o':
                    snprintf(buf, sizeof buf, (spec + "ll" + conv).c_str(), strtoll(arg.c_str(), nullptr, 0)); c.out += buf; ai++; break;
                case 'f': case 'g': case 'e':
                    snprintf(buf, sizeof buf, (spec + conv).c_str(), strtod(arg.c_str(), nullptr)); c.out += buf; ai++; break;
                default: c.out += spec + conv;
            }
            i = j;
        }
    } while (ai < c.args.size() && ai > 2);
    return 0;
}

int c_pwd(Cmd& c) { c.out += c.sh->cwd + "\n"; return 0; }

int c_cd(Cmd& c) {
    std::string target = c.args.size() > 1 ? c.args[1] : vfs::home();
    std::string p = c.path(target);
    if (!vfs::is_dir(p)) return c.fail(target + ": No such directory");
    c.sh->cwd = p;
    return 0;
}

int c_ls(Cmd& c) {
    Opts o = getopts(c.args, "");
    bool lng = o.has('l'), all = o.has('a') || o.has('A'), human = o.has('h'), rec = o.has('R');
    bool by_size = o.has('S'), by_time = o.has('t'), rev = o.has('r'), dir_only = o.has('d');
    if (o.ops.empty()) o.ops.push_back(".");
    int status = 0;
    std::function<void(const std::string&, const std::string&, bool)> list = [&](const std::string& vp, const std::string& label, bool header) {
        std::vector<vfs::Entry> es;
        std::string e;
        if (!vfs::list_dir(vp, es, &e)) { c.fail(label + ": " + e); status = 1; return; }
        if (by_size) std::stable_sort(es.begin(), es.end(), [](auto& a, auto& b) { return a.size > b.size; });
        if (by_time) std::stable_sort(es.begin(), es.end(), [](auto& a, auto& b) { return a.mtime > b.mtime; });
        if (rev) std::reverse(es.begin(), es.end());
        if (header) c.out += label + ":\n";
        for (auto& en : es) {
            if (!all && !en.name.empty() && en.name[0] == '.') continue;
            if (lng) {
                char buf[64];
                snprintf(buf, sizeof buf, "%c %10s  %s  ", en.is_dir ? 'd' : '-', size_str(en.size, human).c_str(), fmt_time(en.mtime).c_str());
                c.out += buf;
            }
            c.out += en.name + (en.is_dir ? "/" : "") + "\n";
            if (!c.alive()) return;
        }
        if (rec) {
            for (auto& en : es) {
                if (!en.is_dir || (!all && en.name[0] == '.')) continue;
                c.out += "\n";
                list(vfs::join(vp, en.name), vfs::join(label, en.name), true);
            }
        }
    };
    bool many = o.ops.size() > 1 || rec;
    for (size_t i = 0; i < o.ops.size(); i++) {
        std::string p = c.path(o.ops[i]);
        vfs::Stat st = vfs::stat(p);
        if (!st.exists) { c.fail(o.ops[i] + ": No such file or directory"); status = 1; continue; }
        if (!st.is_dir || dir_only) {
            if (lng) {
                char buf[64];
                snprintf(buf, sizeof buf, "%c %10s  %s  ", st.is_dir ? 'd' : '-', size_str(st.size, human).c_str(), fmt_time(st.mtime).c_str());
                c.out += buf;
            }
            c.out += o.ops[i] + "\n";
            continue;
        }
        if (i > 0) c.out += "\n";
        list(p, o.ops[i], many);
    }
    return status;
}

int c_cat(Cmd& c) {
    Opts o = getopts(c.args, "");
    if (o.ops.empty()) o.ops.push_back("-");
    int status = 0;
    int line_no = 1;
    for (auto& f : o.ops) {
        std::string d;
        if (!c.read_input(f, d)) { status = 1; continue; }
        if (o.has('n')) {
            for (auto& l : split_lines(d)) {
                char buf[16];
                snprintf(buf, sizeof buf, "%6d\t", line_no++);
                c.out += buf + l + "\n";
            }
        } else {
            c.out += d;
        }
    }
    return status;
}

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
        auto lines = split_lines(d);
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
        auto lines = split_lines(d);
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
        auto lines = split_lines(data);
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

int c_find(Cmd& c) {
    std::vector<std::string> roots;
    size_t i = 1;
    while (i < c.args.size() && (c.args[i].empty() || (c.args[i][0] != '-' && c.args[i] != "!" && c.args[i] != "("))) roots.push_back(c.args[i++]);
    if (roots.empty()) roots.push_back(".");
    struct Pred { std::string kind, arg; bool neg = false; };
    std::vector<Pred> preds;
    int maxdepth = -1, mindepth = 0;
    bool del = false, print0 = false;
    bool neg = false;
    for (; i < c.args.size(); i++) {
        const std::string& a = c.args[i];
        auto need = [&]() -> std::string { return i + 1 < c.args.size() ? c.args[++i] : std::string(); };
        if (a == "!" || a == "-not") { neg = true; continue; }
        if (a == "-name" || a == "-iname" || a == "-path" || a == "-ipath" || a == "-type" || a == "-size" || a == "-mtime" || a == "-mmin" || a == "-newer") {
            preds.push_back({a, need(), neg});
            neg = false;
        } else if (a == "-maxdepth") maxdepth = atoi(need().c_str());
        else if (a == "-mindepth") mindepth = atoi(need().c_str());
        else if (a == "-delete") del = true;
        else if (a == "-print") {}
        else if (a == "-print0") print0 = true;
        else if (a == "-empty") { preds.push_back({"-empty", "", neg}); neg = false; }
        else if (a == "-o" || a == "-a" || a == "(" || a == ")") {}
        else return c.fail("unsupported expression '" + a + "' (supported: -name -iname -path -type -size -mtime -mmin -newer -empty -maxdepth -mindepth -delete -not)", 2);
    }
    int64_t now = now_ms() / 1000;
    int status = 0;
    std::vector<std::string> to_delete;
    for (auto& r : roots) {
        std::string rp = c.path(r);
        vfs::Stat rst = vfs::stat(rp);
        if (!rst.exists) { c.fail(r + ": No such file or directory"); status = 1; continue; }
        auto test = [&](const std::string& label, const std::string& vp, const vfs::Entry& e, int depth) {
            if (depth < mindepth) return;
            for (auto& p : preds) {
                bool ok = true;
                if (p.kind == "-name") ok = glob_match(p.arg, e.name);
                else if (p.kind == "-iname") ok = glob_match(to_lower(p.arg), to_lower(e.name));
                else if (p.kind == "-path") ok = wildcard_match(p.arg, label);
                else if (p.kind == "-ipath") ok = wildcard_match(to_lower(p.arg), to_lower(label));
                else if (p.kind == "-type") ok = (p.arg == "d") == e.is_dir;
                else if (p.kind == "-size") {
                    std::string a = p.arg;
                    char cmpc = (a[0] == '+' || a[0] == '-') ? a[0] : '=';
                    if (cmpc != '=') a = a.substr(1);
                    uint64_t n = parse_size(a);
                    if (isdigit((unsigned char)a.back())) n *= 512;   // POSIX blocks
                    ok = cmpc == '+' ? e.size > n : cmpc == '-' ? e.size < n : e.size == n;
                } else if (p.kind == "-mtime" || p.kind == "-mmin") {
                    std::string a = p.arg;
                    char cmpc = (a[0] == '+' || a[0] == '-') ? a[0] : '=';
                    if (cmpc != '=') a = a.substr(1);
                    int64_t unit = p.kind == "-mtime" ? 86400 : 60;
                    int64_t age = (now - e.mtime) / unit, n = atoll(a.c_str());
                    ok = cmpc == '+' ? age > n : cmpc == '-' ? age < n : age == n;
                } else if (p.kind == "-newer") {
                    ok = e.mtime > vfs::stat(c.path(p.arg)).mtime;
                } else if (p.kind == "-empty") {
                    if (e.is_dir) { std::vector<vfs::Entry> es; vfs::list_dir(vp, es); ok = es.empty(); }
                    else ok = e.size == 0;
                }
                if (ok == p.neg) return;
            }
            if (del) to_delete.push_back(vp);
            else c.out += label + (print0 ? std::string(1, '\0') : "\n");
        };
        vfs::Entry re;
        re.name = vfs::basename(rp);
        re.is_dir = rst.is_dir;
        re.size = rst.size;
        re.mtime = rst.mtime;
        test(r, rp, re, 0);
        if (!rst.is_dir || maxdepth == 0) continue;
        vfs::WalkOptions wo;
        wo.max_depth = maxdepth;
        // Track depth by counting separators relative to the root.
        vfs::walk(rp, wo, [&](const std::string& vp, const vfs::Entry& e) {
            if (!c.alive() || c.out.size() > (8u << 20)) return false;
            std::string rel = vp.substr(rp == "/" ? 1 : rp.size() + 1);
            int depth = 1 + (int)std::count(rel.begin(), rel.end(), '/');
            std::string label = (r == "/" ? "/" : r + "/") + rel;
            if (r == ".") label = "./" + rel;
            test(label, vp, e, depth);
            return true;
        });
    }
    if (del) {
        std::sort(to_delete.begin(), to_delete.end(), [](auto& a, auto& b) { return a.size() > b.size(); });
        for (auto& p : to_delete) {
            c.before_write(p);
            std::string e;
            if (!vfs::remove_tree(p, &e)) { c.fail(p + ": " + e); status = 1; }
        }
    }
    return status;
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

int c_touch(Cmd& c) {
    Opts o = getopts(c.args, "");
    int status = 0;
    for (auto& f : o.ops) {
        std::string p = c.path(f);
        if (vfs::exists(p)) {
            // Rewrite the content to bump the modification time.
            std::string d;
            if (vfs::is_file(p) && vfs::read_file(p, d)) vfs::write_file(p, d, false);
            continue;
        }
        c.before_write(p);
        std::string e;
        if (!vfs::write_file(p, "", false, &e)) { c.fail(f + ": " + e); status = 1; }
    }
    return status;
}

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

int c_stat(Cmd& c) {
    Opts o = getopts(c.args, "c");
    int status = 0;
    for (auto& f : o.ops) {
        std::string p = c.path(f);
        vfs::Stat st = vfs::stat(p);
        if (!st.exists) { c.fail(f + ": No such file or directory"); status = 1; continue; }
        c.out += "  File: " + p + "\n  Type: " + (st.is_dir ? "directory" : "regular file") + "\n  Size: " +
                 std::to_string(st.size) + " (" + human_bytes(st.size) + ")\nModify: " + fmt_time(st.mtime) + "\n";
    }
    return status;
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

int c_sort(Cmd& c) {
    Opts o = getopts(c.args, "kto");
    bool rev = o.has('r'), num = o.has('n') || o.has('h'), uniq = o.has('u'), fold = o.has('f');
    int key = o.vals.count('k') ? atoi(o.val('k').c_str()) : 0;
    std::string sep = o.val('t');
    std::vector<std::string> lines;
    if (o.ops.empty()) o.ops.push_back("-");
    for (auto& f : o.ops) {
        std::string d;
        if (!c.read_input(f, d)) return 1;
        auto ls = split_lines(d);
        lines.insert(lines.end(), ls.begin(), ls.end());
    }
    auto field = [&](const std::string& l) -> std::string {
        if (key <= 0) return l;
        std::vector<std::string> f = sep.empty() ? split(l, ' ', false) : split(l, sep[0]);
        return (size_t)key <= f.size() ? f[(size_t)key - 1] : std::string();
    };
    auto numval = [&](const std::string& s) {
        double v = atof(s.c_str());
        if (o.has('h') && !s.empty()) {
            std::string t = trim(s);
            char u = t.empty() ? 0 : t.back();
            if (u == 'K' || u == 'k') v *= 1e3; else if (u == 'M') v *= 1e6; else if (u == 'G') v *= 1e9;
        }
        return v;
    };
    std::stable_sort(lines.begin(), lines.end(), [&](const std::string& a, const std::string& b) {
        std::string fa = field(a), fb = field(b);
        if (num) return numval(fa) < numval(fb);
        if (fold) return to_lower(fa) < to_lower(fb);
        return fa < fb;
    });
    if (rev) std::reverse(lines.begin(), lines.end());
    std::string prev;
    bool first = true;
    std::string result;
    for (auto& l : lines) {
        if (uniq && !first && field(l) == field(prev)) continue;
        result += l + "\n";
        prev = l;
        first = false;
    }
    if (o.vals.count('o')) c.write_file(c.path(o.val('o')), result, false);
    else c.out += result;
    return 0;
}

int c_uniq(Cmd& c) {
    Opts o = getopts(c.args, "");
    std::string d;
    if (!c.read_input(o.ops.empty() ? "-" : o.ops[0], d)) return 1;
    auto lines = split_lines(d);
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
    for (auto& l : split_lines(d)) {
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
        auto lines = split_lines(data);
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

int c_diff(Cmd& c) {
    Opts o = getopts(c.args, "U");
    if (o.ops.size() != 2) return c.fail("usage: diff [-u] FILE1 FILE2", 2);
    std::string a, b;
    if (!c.read_input(o.ops[0], a) || !c.read_input(o.ops[1], b)) return 2;
    if (o.has('q')) { if (a != b) { c.out += "Files " + o.ops[0] + " and " + o.ops[1] + " differ\n"; return 1; } return 0; }
    std::string d = unified_diff(a, b, o.ops[0], o.ops[1], o.vals.count('U') ? atoi(o.val('U').c_str()) : 3);
    c.out += d;
    return d.empty() ? 0 : 1;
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

int c_env(Cmd& c) {
    for (auto& kv : c.sh->vars) c.out += kv.first + "=" + kv.second + "\n";
    c.out += "PWD=" + c.sh->cwd + "\nHOME=" + vfs::home() + "\n";
    return 0;
}
int c_export(Cmd& c) {
    for (size_t i = 1; i < c.args.size(); i++) {
        size_t eq = c.args[i].find('=');
        if (eq != std::string::npos) c.sh->vars[c.args[i].substr(0, eq)] = c.args[i].substr(eq + 1);
    }
    return 0;
}
int c_unset(Cmd& c) {
    for (size_t i = 1; i < c.args.size(); i++) c.sh->vars.erase(c.args[i]);
    return 0;
}
int c_true(Cmd&) { return 0; }
int c_false(Cmd&) { return 1; }

bool test_expr(Cmd& c, std::vector<std::string> a) {
    if (a.empty()) return false;
    if (a[0] == "!") { a.erase(a.begin()); return !test_expr(c, a); }
    for (size_t i = 0; i < a.size(); i++) {
        if (a[i] == "-a") return test_expr(c, {a.begin(), a.begin() + (long)i}) && test_expr(c, {a.begin() + (long)i + 1, a.end()});
        if (a[i] == "-o") return test_expr(c, {a.begin(), a.begin() + (long)i}) || test_expr(c, {a.begin() + (long)i + 1, a.end()});
    }
    if (a.size() == 1) return !a[0].empty();
    if (a.size() == 2) {
        const std::string& op = a[0];
        std::string p = c.path(a[1]);
        if (op == "-e") return vfs::exists(p);
        if (op == "-f") return vfs::is_file(p);
        if (op == "-d") return vfs::is_dir(p);
        if (op == "-s") { auto st = vfs::stat(p); return st.exists && st.size > 0; }
        if (op == "-r" || op == "-w" || op == "-x") return vfs::exists(p);
        if (op == "-z") return a[1].empty();
        if (op == "-n") return !a[1].empty();
        return false;
    }
    if (a.size() == 3) {
        const std::string& op = a[1];
        if (op == "=" || op == "==") return a[0] == a[2];
        if (op == "!=") return a[0] != a[2];
        long long x = strtoll(a[0].c_str(), nullptr, 0), y = strtoll(a[2].c_str(), nullptr, 0);
        if (op == "-eq") return x == y;
        if (op == "-ne") return x != y;
        if (op == "-lt") return x < y;
        if (op == "-le") return x <= y;
        if (op == "-gt") return x > y;
        if (op == "-ge") return x >= y;
        if (op == "-nt") return vfs::stat(c.path(a[0])).mtime > vfs::stat(c.path(a[2])).mtime;
    }
    return false;
}

int c_test(Cmd& c) {
    std::vector<std::string> a(c.args.begin() + 1, c.args.end());
    if (c.args[0] == "[") {
        if (a.empty() || a.back() != "]") return c.fail("missing ']'", 2);
        a.pop_back();
    }
    return test_expr(c, a) ? 0 : 1;
}

int c_seq(Cmd& c) {
    Opts o = getopts(c.args, "s");
    if (o.ops.empty()) return c.fail("usage: seq [FIRST [INCR]] LAST", 2);
    double first = 1, incr = 1, last;
    if (o.ops.size() == 1) last = atof(o.ops[0].c_str());
    else if (o.ops.size() == 2) { first = atof(o.ops[0].c_str()); last = atof(o.ops[1].c_str()); }
    else { first = atof(o.ops[0].c_str()); incr = atof(o.ops[1].c_str()); last = atof(o.ops[2].c_str()); }
    if (incr == 0) return c.fail("increment must not be 0", 2);
    std::string sep = o.vals.count('s') ? unescape(o.val('s')) : "\n";
    int n = 0;
    for (double v = first; incr > 0 ? v <= last : v >= last; v += incr) {
        if (++n > 1000000) break;
        char buf[64];
        snprintf(buf, sizeof buf, "%g", v);
        if (n > 1) c.out += sep;
        c.out += buf;
    }
    if (n) c.out += "\n";
    return 0;
}

int c_sleep(Cmd& c) {
    double s = c.args.size() > 1 ? atof(c.args[1].c_str()) : 1;
    int64_t until = now_ms() + (int64_t)(s * 1000);
    while (now_ms() < until && c.alive()) {
        struct timespec ts = {0, 50 * 1000 * 1000};
        nanosleep(&ts, nullptr);
    }
    return 0;
}

int c_date(Cmd& c) {
    std::string fmt = "%a %b %e %H:%M:%S %Z %Y";
    bool utc = false;
    for (size_t i = 1; i < c.args.size(); i++) {
        if (c.args[i] == "-u") utc = true;
        else if (!c.args[i].empty() && c.args[i][0] == '+') fmt = c.args[i].substr(1);
        else if (c.args[i] == "-I") fmt = "%Y-%m-%d";
    }
    time_t t = time(nullptr);
    struct tm tmv;
    if (utc) gmtime_r(&t, &tmv); else localtime_r(&t, &tmv);
    char buf[256];
    strftime(buf, sizeof buf, fmt.c_str(), &tmv);
    c.out += std::string(buf) + "\n";
    return 0;
}

int c_uname(Cmd& c) {
    Opts o = getopts(c.args, "");
    if (o.has('a')) c.out += std::string(platform::is_switch() ? "Horizon nx 1.0 aarch64 Nintendo Switch" : "nxsh host simulation") + "\n";
    else c.out += std::string(platform::is_switch() ? "Horizon" : "nxsh-host") + "\n";
    return 0;
}
int c_whoami(Cmd& c) { c.out += "switch\n"; return 0; }
int c_hostname(Cmd& c) { c.out += std::string(platform::is_switch() ? "nintendo-switch" : "nxsh-host") + "\n"; return 0; }

int c_sysinfo(Cmd& c) {
    Json s = platform::system_info();
    for (auto& m : s.items()) c.out += m.first + ": " + (m.second.is_string() ? m.second.str() : m.second.dump()) + "\n";
    return 0;
}

int c_which(Cmd& c) {
    int status = 0;
    for (size_t i = 1; i < c.args.size(); i++) {
        if (c.args[i] == "-v" || c.args[i] == "-a") continue;
        if (is_builtin(c.args[i])) c.out += c.args[i] + ": nxsh built-in\n";
        else { c.err += c.args[i] + " not found\n"; status = 1; }
    }
    return status;
}

int c_help(Cmd& c) {
    const auto& h = help_table();
    if (c.args.size() > 1) {
        auto it = h.find(c.args[1]);
        if (it == h.end()) return c.fail("no such command: " + c.args[1]);
        c.out += it->second + "\n";
        return 0;
    }
    c.out += "nxsh: the OpenCodeNX shell. Pipes |, redirects < > >> 2> 2>&1 &>, && || ;, $VAR ${VAR:-x} $? $(cmd) $((1+2)),\n"
             "globs * ? [..] {a,b}, ~, for/while/until/if, { } and ( ). The filesystem is the SD card (\"/\").\n\nCommands:\n";
    for (auto& kv : h) c.out += "  " + kv.second + "\n";
    return 0;
}

int c_exit(Cmd& c) {
    c.sh->exit_requested = true;
    c.sh->exit_code = c.args.size() > 1 ? atoi(c.args[1].c_str()) : c.sh->last_status;
    return c.sh->exit_code;
}
// Runs a script in this shell with its own $0, $1…, $#, $@. `scoped` (sh,
// bash) keeps an `exit` inside the script from ending the caller.
int run_script(Cmd& c, const std::string& script, const std::vector<std::string>& args, bool scoped) {
    auto& v = c.sh->vars;
    std::vector<std::string> keys = {"0", "#", "@", "*"};
    for (int i = 1; i <= 9; i++) keys.push_back(std::to_string(i));
    std::map<std::string, std::pair<bool, std::string>> saved;
    for (const auto& k : keys) {
        auto it = v.find(k);
        saved[k] = it == v.end() ? std::make_pair(false, std::string()) : std::make_pair(true, it->second);
        v.erase(k);
    }
    v["0"] = args.empty() ? "nxsh" : args[0];
    std::string all;
    for (size_t i = 1; i < args.size(); i++) {
        if (i <= 9) v[std::to_string(i)] = args[i];
        all += (i > 1 ? " " : "") + args[i];
    }
    v["#"] = std::to_string(args.empty() ? 0 : args.size() - 1);
    v["@"] = all;
    v["*"] = all;
    int st = c.sh->run_capture(script, c.has_in ? c.in : nullptr, c.out);
    if (scoped && c.sh->exit_requested) {
        st = c.sh->exit_code;
        c.sh->exit_requested = false;
    }
    for (const auto& k : keys) {
        if (saved[k].first) v[k] = saved[k].second;
        else v.erase(k);
    }
    return st;
}

// sh / bash: `sh -c 'script' [name args…]`, `sh file [args…]`, or a script on stdin.
int c_sh(Cmd& c) {
    size_t i = 1;
    while (i < c.args.size() && c.args[i].size() > 1 && c.args[i][0] == '-' && c.args[i] != "-c") i++;   // -e, -x, -l…
    if (i < c.args.size() && c.args[i] == "-c") {
        if (i + 1 >= c.args.size()) return c.fail("-c: option requires an argument", 2);
        std::vector<std::string> args(c.args.begin() + (long)i + 2, c.args.end());
        if (args.empty()) args.push_back(c.args[0]);
        return run_script(c, c.args[i + 1], args, true);
    }
    if (i >= c.args.size()) {
        if (!c.has_in) return 0;
        std::string script = *c.in;
        Cmd sub = c;
        sub.has_in = false;
        int st = run_script(sub, script, {c.args[0]}, true);
        c.out += sub.out;
        c.err += sub.err;
        return st;
    }
    std::string script;
    if (!vfs::read_file(c.path(c.args[i]), script)) return c.fail(c.args[i] + ": No such file or directory", 127);
    std::vector<std::string> args(c.args.begin() + (long)i, c.args.end());
    return run_script(c, script, args, true);
}

// source / . : runs a file in the current shell (its variables and `cd` stay).
int c_source(Cmd& c) {
    if (c.args.size() < 2) return c.fail("filename argument required", 2);
    std::string script;
    if (!vfs::read_file(c.path(c.args[1]), script)) return c.fail(c.args[1] + ": No such file or directory");
    std::vector<std::string> args(c.args.begin() + 1, c.args.end());
    return run_script(c, script, args, false);
}

int c_break(Cmd& c) { c.sh->break_depth = c.args.size() > 1 ? std::max(1, atoi(c.args[1].c_str())) : 1; return 0; }
int c_continue(Cmd& c) { c.sh->continue_flag = 1; return 0; }

int c_read(Cmd& c) {
    Opts o = getopts(c.args, "p");
    if (!c.has_in) return 1;
    size_t& pos = c.sh->read_pos[c.in];
    if (pos >= c.in->size()) return 1;
    size_t nl = c.in->find('\n', pos);
    std::string line = c.in->substr(pos, nl == std::string::npos ? std::string::npos : nl - pos);
    pos = nl == std::string::npos ? c.in->size() : nl + 1;
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (o.ops.empty()) { c.sh->vars["REPLY"] = line; return 0; }
    // Split into the named variables; the last one takes the rest.
    std::vector<std::string> words;
    size_t i = 0;
    for (size_t v = 0; v < o.ops.size(); v++) {
        while (i < line.size() && isspace((unsigned char)line[i])) i++;
        if (v + 1 == o.ops.size()) { c.sh->vars[o.ops[v]] = trim_right(line.substr(std::min(i, line.size()))); break; }
        size_t j = i;
        while (j < line.size() && !isspace((unsigned char)line[j])) j++;
        c.sh->vars[o.ops[v]] = line.substr(std::min(i, line.size()), j - std::min(i, line.size()));
        i = j;
    }
    return 0;
}

int c_hash(Cmd& c, int kind) {
    Opts o = getopts(c.args, "");
    if (o.ops.empty()) o.ops.push_back("-");
    int status = 0;
    for (auto& f : o.ops) {
        std::string d;
        if (!c.read_input(f, d)) { status = 1; continue; }
        std::string h;
        if (kind == 0) h = sha256_hex(d);
        else if (kind == 1) h = md5_hex(d);
        else {
            char buf[16];
            snprintf(buf, sizeof buf, "%08x", crc32_update(0, d.data(), d.size()));
            h = buf;
        }
        c.out += h + "  " + f + "\n";
    }
    return status;
}
int c_sha256sum(Cmd& c) { return c_hash(c, 0); }
int c_md5sum(Cmd& c) { return c_hash(c, 1); }
int c_crc32(Cmd& c) { return c_hash(c, 2); }

int c_hexdump(Cmd& c) {
    Opts o = getopts(c.args, "ns");
    std::string d;
    if (!c.read_input(o.ops.empty() ? "-" : o.ops[0], d)) return 1;
    size_t skip = o.vals.count('s') ? (size_t)strtoull(o.val('s').c_str(), nullptr, 0) : 0;
    size_t len = o.vals.count('n') ? (size_t)strtoull(o.val('n').c_str(), nullptr, 0) : 4096;
    if (skip > d.size()) skip = d.size();
    d = d.substr(skip, len);
    for (size_t i = 0; i < d.size(); i += 16) {
        char buf[100];
        int n = snprintf(buf, sizeof buf, "%08zx  ", skip + i);
        std::string line(buf, (size_t)n);
        std::string ascii;
        for (size_t k = 0; k < 16; k++) {
            if (i + k < d.size()) {
                unsigned char ch = (unsigned char)d[i + k];
                snprintf(buf, sizeof buf, "%02x ", ch);
                line += buf;
                ascii += (ch >= 32 && ch < 127) ? (char)ch : '.';
            } else {
                line += "   ";
            }
            if (k == 7) line += " ";
        }
        c.out += line + " |" + ascii + "|\n";
    }
    if (!o.vals.count('n') && d.size() == 4096) c.out += "(showing the first 4096 bytes; use -n LEN -s OFFSET)\n";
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

int c_unzip(Cmd& c) {
    Opts o = getopts(c.args, "d");
    if (o.ops.empty()) return c.fail("usage: unzip [-l] [-o] [-q] [-d DIR] FILE.zip [PATTERN...]", 2);
    std::string zpath = c.path(o.ops[0]);
    zip::Reader r;
    std::string e;
    if (!r.open(zpath, &e)) return c.fail(e);
    std::vector<std::string> pats(o.ops.begin() + 1, o.ops.end());
    auto wanted = [&](const zip::Entry& en) {
        if (pats.empty()) return true;
        for (auto& p : pats) if (wildcard_match(p, en.name)) return true;
        return false;
    };
    if (o.has('l')) {
        uint64_t total = 0;
        int n = 0;
        c.out += "    Length  Name\n----------  ----\n";
        for (auto& en : r.entries()) {
            if (!wanted(en)) continue;
            char buf[32];
            snprintf(buf, sizeof buf, "%10llu  ", (unsigned long long)en.size);
            c.out += buf + en.name + "\n";
            total += en.size;
            n++;
        }
        c.out += "----------  ----\n" + std::to_string(total) + "  " + std::to_string(n) + " files\n";
        return 0;
    }
    std::string dest = o.vals.count('d') ? c.path(o.val('d')) : c.sh->cwd;
    int n = 0;
    for (auto& en : r.entries()) {
        if (!c.alive()) break;
        if (!wanted(en)) continue;
        std::string rel = zip::sanitize_entry_path(en.name);
        if (rel.empty()) continue;
        std::string target = vfs::join(dest, rel);
        if (!en.is_dir) c.before_write(target);
        if (!r.extract_to(en, target, &e)) return c.fail(e);
        if (!o.has('q') && !en.is_dir) c.out += "  inflating: " + target + "\n";
        if (!en.is_dir) n++;
    }
    if (!o.has('q')) c.out += std::to_string(n) + " files extracted to " + dest + "\n";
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

int c_xargs(Cmd& c) {
    size_t i = 1;
    int n = 0;
    std::string repl;
    while (i < c.args.size() && c.args[i].size() > 1 && c.args[i][0] == '-') {
        if (c.args[i] == "-n" && i + 1 < c.args.size()) { n = atoi(c.args[++i].c_str()); }
        else if (c.args[i] == "-I" && i + 1 < c.args.size()) { repl = c.args[++i]; }
        else if (starts_with(c.args[i], "-n")) n = atoi(c.args[i].c_str() + 2);
        i++;
    }
    std::vector<std::string> base(c.args.begin() + (long)i, c.args.end());
    if (base.empty()) base.push_back("echo");
    std::vector<std::string> items;
    if (!repl.empty()) {
        for (auto& l : split_lines(*c.in)) if (!trim(l).empty()) items.push_back(trim(l));
    } else {
        std::string cur;
        char q = 0;
        for (char ch : *c.in) {
            if (q) { if (ch == q) q = 0; else cur += ch; continue; }
            if (ch == '"' || ch == '\'') { q = ch; continue; }
            if (isspace((unsigned char)ch)) { if (!cur.empty()) { items.push_back(cur); cur.clear(); } continue; }
            cur += ch;
        }
        if (!cur.empty()) items.push_back(cur);
    }
    int status = 0;
    auto run = [&](std::vector<std::string> argv) {
        int st = c.sh->run_argv(argv, nullptr, false, c.out);
        if (st) status = 123;
    };
    if (!repl.empty()) {
        for (auto& it : items) {
            if (!c.alive()) break;
            std::vector<std::string> argv;
            for (auto& b : base) argv.push_back(replace_all(b, repl, it));
            run(argv);
        }
    } else if (n > 0) {
        for (size_t k = 0; k < items.size(); k += (size_t)n) {
            std::vector<std::string> argv = base;
            for (size_t j = k; j < std::min(items.size(), k + (size_t)n); j++) argv.push_back(items[j]);
            run(argv);
        }
    } else if (!items.empty()) {
        std::vector<std::string> argv = base;
        argv.insert(argv.end(), items.begin(), items.end());
        run(argv);
    }
    return status;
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
    for (auto& l : split_lines(d)) { std::string r(l.rbegin(), l.rend()); c.out += r + "\n"; }
    return 0;
}

int c_nl(Cmd& c) {
    std::string d;
    if (!c.read_input(c.args.size() > 1 ? c.args[1] : "-", d)) return 1;
    int n = 1;
    for (auto& l : split_lines(d)) {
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
    static const std::map<std::string, std::string> k = {
        {"base64", "base64 [-d] [FILE]                 encode/decode base64"},
        {"basename", "basename PATH [SUFFIX]             file name part of a path"},
        {"break", "break [N]                          leave a for/while loop"},
        {"cat", "cat [-n] [FILE...]                 print files"},
        {"cd", "cd [DIR]                           change directory"},
        {"continue", "continue                           next loop iteration"},
        {"cp", "cp [-rnv] SRC... DEST              copy files and folders"},
        {"crc32", "crc32 [FILE...]                    CRC-32 checksums"},
        {"curl", "curl [-sSLfIi] [-o F|-O] [-X M] [-H H] [-d D] URL   HTTP requests"},
        {"cut", "cut -d C -f LIST | -c LIST [FILE]  select columns"},
        {"date", "date [-u] [+FORMAT]                current date/time"},
        {"df", "df [-h]                            SD card free space"},
        {"diff", "diff [-u|-q] A B                   compare files (unified diff)"},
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
        {"find", "find [PATH...] [-name P] [-type f|d] [-size +N] [-mtime -N] [-maxdepth N] [-delete]"},
        {"grep", "grep [-rinvlcEFwoqh] [-A/-B/-C N] [--include G] PATTERN [FILE...]"},
        {"head", "head [-n N] [FILE...]              first lines"},
        {"help", "help [COMMAND]                     this list"},
        {"hexdump", "hexdump [-n LEN] [-s OFF] FILE     hex view (also xxd)"},
        {"jq", "jq [-rc] FILTER [FILE]             query JSON (. .a.b .a[0] .[] keys length)"},
        {"ls", "ls [-laRhStrd] [PATH...]           list folders"},
        {"md5sum", "md5sum [FILE...]                   MD5 checksums"},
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
        {"seq", "seq [FIRST [INCR]] LAST            number sequences"},
        {"sha256sum", "sha256sum [FILE...]                SHA-256 checksums"},
        {"sleep", "sleep SECONDS                      wait"},
        {"sort", "sort [-rnufh] [-k N] [-t C] [FILE] sort lines"},
        {"stat", "stat PATH...                       file details"},
        {"strings", "strings [-n N] FILE                printable strings in a binary"},
        {"sysinfo", "sysinfo                            console facts (firmware, CFW, battery, storage)"},
        {"tail", "tail [-n N|+N] [FILE...]           last lines"},
        {"tee", "tee [-a] FILE...                   copy input to files"},
        {"test", "test EXPR / [ EXPR ]               -e -f -d -s -z -n = != -eq -lt -gt ..."},
        {"touch", "touch FILE...                      create empty files"},
        {"tr", "tr [-ds] SET1 [SET2]               translate characters"},
        {"tree", "tree [-a] [-d] [-L N] [DIR]        folder tree"},
        {"true", "true                               exit with status 0"},
        {"truncate", "truncate -s SIZE FILE              set a file's size"},
        {"uname", "uname [-a]                         system name"},
        {"uniq", "uniq [-cdui] [FILE]                collapse repeated lines"},
        {"unset", "unset NAME...                      remove variables"},
        {"unzip", "unzip [-l] [-q] [-d DIR] FILE.zip [PATTERN...]   extract archives"},
        {"wc", "wc [-lwc] [FILE...]                count lines/words/bytes"},
        {"wget", "wget [-q] [-O FILE|-] [-P DIR] URL download a file"},
        {"which", "which NAME...                      is it a built-in?"},
        {"xargs", "xargs [-n N] [-I R] CMD...         build commands from input"},
    };
    return k;
}

const std::map<std::string, Builtin>& builtins() {
    static const std::map<std::string, Builtin> k = {
        {"echo", c_echo}, {"printf", c_printf}, {"pwd", c_pwd}, {"cd", c_cd}, {"ls", c_ls}, {"dir", c_ls},
        {"cat", c_cat}, {"head", c_head}, {"tail", c_tail}, {"wc", c_wc}, {"grep", c_grep}, {"egrep", c_grep},
        {"find", c_find}, {"mkdir", c_mkdir}, {"rmdir", c_rmdir}, {"rm", c_rm}, {"cp", c_cp}, {"mv", c_mv},
        {"touch", c_touch}, {"truncate", c_truncate}, {"stat", c_stat}, {"du", c_du}, {"df", c_df},
        {"tree", c_tree}, {"sort", c_sort}, {"uniq", c_uniq}, {"cut", c_cut}, {"tr", c_tr}, {"sed", c_sed},
        {"diff", c_diff}, {"basename", c_basename}, {"dirname", c_dirname}, {"realpath", c_realpath},
        {"readlink", c_realpath}, {"env", c_env}, {"printenv", c_env}, {"export", c_export}, {"unset", c_unset},
        {"set", c_noop}, {"true", c_true}, {":", c_true}, {"false", c_false}, {"test", c_test}, {"[", c_test},
        {"seq", c_seq}, {"sleep", c_sleep}, {"date", c_date}, {"uname", c_uname}, {"whoami", c_whoami},
        {"hostname", c_hostname}, {"sysinfo", c_sysinfo}, {"which", c_which}, {"type", c_which},
        {"command", c_which}, {"help", c_help}, {"exit", c_exit}, {"sh", c_sh}, {"bash", c_sh}, {"source", c_source}, {".", c_source}, {"break", c_break}, {"continue", c_continue},
        {"read", c_read}, {"sha256sum", c_sha256sum}, {"md5sum", c_md5sum}, {"crc32", c_crc32},
        {"hexdump", c_hexdump}, {"xxd", c_hexdump}, {"od", c_hexdump}, {"base64", c_base64}, {"unzip", c_unzip},
        {"curl", c_curl}, {"wget", c_wget}, {"tee", c_tee}, {"xargs", c_xargs}, {"file", c_file},
        {"strings", c_strings}, {"rev", c_rev}, {"nl", c_nl}, {"jq", c_jq}, {"chmod", c_noop},
        {"chown", c_noop}, {"sync", c_noop}, {"clear", c_noop}, {"ln", c_ln}, {"fgrep", c_grep},
    };
    return k;
}

std::vector<std::string> builtin_names() {
    std::vector<std::string> v;
    for (auto& kv : builtins()) v.push_back(kv.first);
    return v;
}

bool is_builtin(const std::string& name) { return builtins().count(name) > 0; }

}  // namespace oc::nxsh
