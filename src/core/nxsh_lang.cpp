// nxsh_lang.cpp — the built-in commands that are part of the shell language:
// variables (local, declare, export, readonly, unset), control (return, exit,
// break, shift, set, shopt, eval, source, sh/bash, exec, trap), jobs (jobs,
// wait, kill), input (read, mapfile, getopts), printf, test and friends.
#include <algorithm>
#include <cstring>
#include <ctime>

#include "nxsh.hpp"
#include "nxsh_ast.hpp"
#include "nxsh_cmd.hpp"
#include "nxsh_tty.hpp"
#include "util.hpp"
#include "vfs.hpp"

namespace oc::nxsh {

namespace {

std::string to_upper(const std::string& s) {
    std::string o = s;
    for (auto& ch : o) ch = (char)toupper((unsigned char)ch);
    return o;
}

std::string& dest(Cmd& c) {
    if (c.sink) return *c.sink;
    return c.tty && c.sh->top_out ? *c.sh->top_out : c.out;
}

bool is_keyword(const std::string& s) {
    static const std::set<std::string> k = {"if", "then", "else", "elif", "fi", "case", "esac", "for", "select", "while", "until",
                                            "do", "done", "in", "function", "time", "{", "}", "!", "[[", "]]", "coproc"};
    return k.count(s) > 0;
}

// NAME or NAME[SUB] = value.
bool assign_name(Cmd& c, const std::string& name, const std::string& value) {
    Shell& sh = *c.sh;
    size_t b = name.find('[');
    if (b != std::string::npos && name.back() == ']') {
        std::string base = name.substr(0, b), sub = name.substr(b + 1, name.size() - b - 2);
        if (!valid_name(base)) { c.fail("`" + name + "': not a valid identifier"); return false; }
        if (sh.readonly.count(base)) { c.fail(base + ": readonly variable"); return false; }
        Array& a = sh.arrays[base];
        if (a.assoc) a.keys[sub] = value;
        else {
            long long k = sh.arith(sub);
            if (k < 0 && !a.idx.empty()) k += a.idx.rbegin()->first + 1;
            a.idx[k] = value;
        }
        sh.vars.erase(base);
        return true;
    }
    if (!valid_name(name)) { c.fail("`" + name + "': not a valid identifier"); return false; }
    std::string err;
    if (!sh.setvar(name, value, &err)) { c.fail(err); return false; }
    return true;
}

std::string dq(const std::string& v) {
    std::string o = "\"";
    for (char ch : v) {
        if (ch == '"' || ch == '\\' || ch == '$' || ch == '`') o += '\\';
        o += ch;
    }
    return o + "\"";
}

std::string declare_line(Shell& sh, const std::string& name) {
    std::string f;
    auto a = sh.arrays.find(name);
    if (a != sh.arrays.end()) f += a->second.assoc ? "A" : "a";
    if (sh.namerefs.count(name)) f += "n";
    if (sh.integer.count(name)) f += "i";
    if (sh.readonly.count(name)) f += "r";
    if (sh.exported.count(name)) f += "x";
    std::string line = "declare -" + (f.empty() ? std::string("-") : f) + " " + name;
    if (a != sh.arrays.end()) {
        line += "=(";
        bool first = true;
        if (a->second.assoc)
            for (auto& kv : a->second.keys) { line += (first ? "" : " ") + std::string("[") + kv.first + "]=" + dq(kv.second); first = false; }
        else
            for (auto& kv : a->second.idx) { line += (first ? "" : " ") + std::string("[") + std::to_string(kv.first) + "]=" + dq(kv.second); first = false; }
        if (a->second.assoc && !a->second.keys.empty()) line += " ";
        return line + ")";
    }
    auto v = sh.vars.find(name);
    if (v != sh.vars.end()) line += "=" + dq(v->second);
    return line;
}

// ─── Variables ───────────────────────────────────────────────────────────────

int declare_impl(Cmd& c, bool local_cmd) {
    Shell& sh = *c.sh;
    std::set<char> on, off;
    std::vector<std::string> names;
    bool opts_done = false;
    for (size_t i = 1; i < c.args.size(); i++) {
        const std::string& a = c.args[i];
        if (!opts_done && a == "--") { opts_done = true; continue; }
        if (!opts_done && a.size() > 1 && (a[0] == '-' || a[0] == '+') && a.find('=') == std::string::npos) {
            for (size_t k = 1; k < a.size(); k++) (a[0] == '-' ? on : off).insert(a[k]);
            continue;
        }
        opts_done = true;
        names.push_back(a);
    }
    bool in_func = !sh.funcnames.empty();
    if (local_cmd && !in_func) return c.fail("can only be used in a function");
    if (on.count('f') || on.count('F')) {
        if (names.empty())
            for (auto& kv : sh.funcs) c.out += (on.count('F') ? "declare -f " + kv.first : kv.first + " () { … }") + "\n";
        int st = 0;
        for (auto& n : names) {
            if (!sh.funcs.count(n)) { st = 1; continue; }
            c.out += (on.count('F') ? n : n + " () { … }") + "\n";
        }
        return st;
    }
    if (names.empty()) {
        if (local_cmd) {
            for (auto& kv : sh.frames.back()) c.out += kv.first + "=" + sh.get(kv.first) + "\n";
            return 0;
        }
        std::set<std::string> all;
        for (auto& kv : sh.vars) all.insert(kv.first);
        for (auto& kv : sh.arrays) all.insert(kv.first);
        for (auto& n : all) {
            if (on.count('x') && !sh.exported.count(n)) continue;
            if (on.count('r') && !sh.readonly.count(n)) continue;
            if (on.count('a') && !(sh.arrays.count(n) && !sh.arrays[n].assoc)) continue;
            if (on.count('A') && !(sh.arrays.count(n) && sh.arrays[n].assoc)) continue;
            if (on.count('i') && !sh.integer.count(n)) continue;
            c.out += (on.count('p') || !on.empty() ? declare_line(sh, n) : n + "=" + sh.get(n)) + "\n";
        }
        return 0;
    }
    int status = 0;
    for (auto& spec : names) {
        size_t eq = spec.find('=');
        std::string name = eq == std::string::npos ? spec : spec.substr(0, eq);
        bool append = !name.empty() && name.back() == '+';
        if (append) name.pop_back();
        std::string base = name.substr(0, name.find('['));
        if (!valid_name(base)) { c.fail("`" + spec + "': not a valid identifier"); status = 1; continue; }
        if (on.count('p')) {
            if (!sh.vars.count(base) && !sh.arrays.count(base)) { c.fail(base + ": not found"); status = 1; continue; }
            c.out += declare_line(sh, base) + "\n";
            continue;
        }
        if ((local_cmd || in_func) && !on.count('g')) sh.make_local(base);
        if (on.count('n') || off.count('n')) {
            // declare -n ref=name: ref stands for name from now on.
            if (off.count('n')) { sh.namerefs.erase(base); continue; }
            sh.arrays.erase(base);
            if (eq != std::string::npos) {
                std::string target = spec.substr(eq + 1);
                if (target == base) { c.fail(base + ": nameref variable self references not allowed"); status = 1; continue; }
                sh.vars[base] = target;
            } else if (local_cmd) {
                sh.vars.erase(base);
            }
            sh.namerefs.insert(base);
            if (on.count('r')) sh.readonly.insert(base);
            continue;
        }
        if (local_cmd && eq == std::string::npos && !on.count('a') && !on.count('A')) {
            // `local x` hides the caller's x until it is assigned.
            sh.vars.erase(base);
            sh.arrays.erase(base);
        }
        if (on.count('A')) {
            auto it = sh.arrays.find(base);
            if (it != sh.arrays.end() && !it->second.assoc && !it->second.idx.empty()) {
                c.fail(base + ": cannot convert indexed to associative array");
                status = 1;
                continue;
            }
            if (it == sh.arrays.end() || !it->second.assoc) {
                Array a;
                a.assoc = true;
                sh.arrays[base] = a;
                sh.vars.erase(base);
            }
        } else if (on.count('a') && !sh.arrays.count(base)) {
            Array a;
            auto v = sh.vars.find(base);
            if (v != sh.vars.end()) { a.idx[0] = v->second; sh.vars.erase(v); }
            sh.arrays[base] = a;
        }
        if (on.count('i')) sh.integer.insert(base);
        if (off.count('i')) sh.integer.erase(base);
        if (eq != std::string::npos) {
            if (sh.readonly.count(base)) { c.fail(base + ": readonly variable"); status = 1; continue; }
            std::string v = spec.substr(eq + 1);
            if (on.count('l')) v = to_lower(v);
            if (on.count('u')) v = to_upper(v);
            if (append) {
                if (sh.integer.count(base)) v = std::to_string(sh.arith(sh.get(base)) + sh.arith(v));
                else v = sh.get(name) + v;
                bool was = sh.integer.erase(base) > 0;
                if (!assign_name(c, name, v)) status = 1;
                if (was) sh.integer.insert(base);
            } else if (!assign_name(c, name, v)) {
                status = 1;
            }
        } else if (!sh.vars.count(base) && !sh.arrays.count(base) && !local_cmd && (on.count('x') || on.count('r') || on.count('i'))) {
            // declare -x NAME: declared, not yet set.
        }
        if (on.count('x')) sh.exported.insert(base);
        if (off.count('x')) sh.exported.erase(base);
        if (on.count('r')) sh.readonly.insert(base);
    }
    return status;
}

int c_declare(Cmd& c) { return declare_impl(c, false); }
int c_local(Cmd& c) { return declare_impl(c, true); }

int c_export(Cmd& c) {
    Shell& sh = *c.sh;
    bool unexport = false, print = false;
    std::vector<std::string> names;
    for (size_t i = 1; i < c.args.size(); i++) {
        const std::string& a = c.args[i];
        if (a == "-n") { unexport = true; continue; }
        if (a == "-p") { print = true; continue; }
        if (a == "-f" || a == "--") continue;
        names.push_back(a);
    }
    if (names.empty() || print) {
        for (auto& n : sh.exported)
            if (sh.vars.count(n) || sh.arrays.count(n)) c.out += "declare -x " + n + (sh.vars.count(n) ? "=" + dq(sh.vars[n]) : "") + "\n";
        return 0;
    }
    int st = 0;
    for (auto& spec : names) {
        size_t eq = spec.find('=');
        std::string name = eq == std::string::npos ? spec : spec.substr(0, eq);
        bool append = !name.empty() && name.back() == '+';
        if (append) name.pop_back();
        if (!valid_name(name)) { c.fail("`" + spec + "': not a valid identifier"); st = 1; continue; }
        if (unexport) { sh.exported.erase(name); continue; }
        if (eq != std::string::npos && !assign_name(c, name, append ? sh.get(name) + spec.substr(eq + 1) : spec.substr(eq + 1))) { st = 1; continue; }
        sh.exported.insert(name);
    }
    return st;
}

int c_readonly(Cmd& c) {
    Shell& sh = *c.sh;
    std::vector<std::string> names;
    bool print = false;
    for (size_t i = 1; i < c.args.size(); i++) {
        if (c.args[i] == "-p") { print = true; continue; }
        if (c.args[i] == "-a" || c.args[i] == "-A" || c.args[i] == "-f" || c.args[i] == "--") continue;
        names.push_back(c.args[i]);
    }
    if (names.empty() || print) {
        for (auto& n : sh.readonly) c.out += declare_line(sh, n) + "\n";
        return 0;
    }
    int st = 0;
    for (auto& spec : names) {
        size_t eq = spec.find('=');
        std::string name = eq == std::string::npos ? spec : spec.substr(0, eq);
        if (sh.readonly.count(name) && eq != std::string::npos) { c.fail(name + ": readonly variable"); st = 1; continue; }
        if (eq != std::string::npos && !assign_name(c, name, spec.substr(eq + 1))) { st = 1; continue; }
        sh.readonly.insert(name);
    }
    return st;
}

int c_unset(Cmd& c) {
    Shell& sh = *c.sh;
    bool funcs = false, vars_only = false, refs = false;
    int st = 0;
    for (size_t i = 1; i < c.args.size(); i++) {
        const std::string& a = c.args[i];
        if (a == "-f") { funcs = true; continue; }
        if (a == "-v") { vars_only = true; continue; }
        if (a == "-n") { refs = true; continue; }
        if (a == "--") continue;
        if (funcs) { sh.funcs.erase(a); continue; }
        if (refs && sh.namerefs.count(a)) {
            sh.namerefs.erase(a);
            sh.vars.erase(a);
            continue;
        }
        size_t b = a.find('[');
        if (b != std::string::npos && a.back() == ']') {
            std::string base = a.substr(0, b), sub = a.substr(b + 1, a.size() - b - 2);
            if (sh.readonly.count(base)) { c.fail(base + ": cannot unset: readonly variable"); st = 1; continue; }
            auto it = sh.arrays.find(base);
            if (sub == "@" || sub == "*") { sh.arrays.erase(base); continue; }
            if (it == sh.arrays.end()) {
                if (sh.arith(sub) == 0) sh.vars.erase(base);
                continue;
            }
            if (it->second.assoc) it->second.keys.erase(sub);
            else {
                long long k = sh.arith(sub);
                if (k < 0 && !it->second.idx.empty()) k += it->second.idx.rbegin()->first + 1;
                it->second.idx.erase(k);
            }
            continue;
        }
        if (sh.readonly.count(a)) { c.fail(a + ": cannot unset: readonly variable"); st = 1; continue; }
        bool had = sh.vars.count(a) || sh.arrays.count(a);
        sh.unsetvar(a);
        if (!had && !vars_only) sh.funcs.erase(a);
    }
    return st;
}

int c_env(Cmd& c) {
    Shell& sh = *c.sh;
    size_t i = 1;
    bool clear = false;
    std::vector<std::string> unset;
    std::vector<std::pair<std::string, std::string>> set;
    for (; i < c.args.size(); i++) {
        const std::string& a = c.args[i];
        if (a == "-i" || a == "-") { clear = true; continue; }
        if (a == "-u" && i + 1 < c.args.size()) { unset.push_back(c.args[++i]); continue; }
        if (a == "--") { i++; break; }
        size_t eq = a.find('=');
        if (eq != std::string::npos && eq > 0 && a[0] != '-') { set.push_back({a.substr(0, eq), a.substr(eq + 1)}); continue; }
        break;
    }
    if (i >= c.args.size()) {
        std::map<std::string, std::string> env;
        if (!clear)
            for (auto& n : sh.exported)
                if (sh.vars.count(n)) env[n] = sh.vars[n];
        if (!clear) env["PWD"] = sh.cwd;
        for (auto& u : unset) env.erase(u);
        for (auto& kv : set) env[kv.first] = kv.second;
        for (auto& kv : env) c.out += kv.first + "=" + kv.second + "\n";
        return 0;
    }
    // env [NAME=VALUE...] COMMAND ARGS: the variables only last for COMMAND.
    auto saved = sh.vars;
    auto saved_exp = sh.exported;
    if (clear) {
        for (auto& n : saved_exp) sh.vars.erase(n);
        sh.exported.clear();
    }
    for (auto& u : unset) { sh.vars.erase(u); sh.exported.erase(u); }
    for (auto& kv : set) { sh.vars[kv.first] = kv.second; sh.exported.insert(kv.first); }
    std::vector<std::string> argv(c.args.begin() + (long)i, c.args.end());
    int st = sh.run_argv(argv, c.in, c.has_in, c.out, false);
    sh.vars = saved;
    sh.exported = saved_exp;
    return st;
}

// ─── Control ─────────────────────────────────────────────────────────────────

int c_exit(Cmd& c) {
    Shell& sh = *c.sh;
    int code = sh.last_status;
    if (c.args.size() > 1) {
        char* end = nullptr;
        long v = strtol(c.args[1].c_str(), &end, 10);
        if (!end || *end) { c.fail(c.args[1] + ": numeric argument required"); code = 2; }
        else code = (int)(v & 0xff);
    }
    sh.exit_requested = true;
    sh.exit_code = code;
    return code;
}

int c_return(Cmd& c) {
    Shell& sh = *c.sh;
    if (sh.funcnames.empty() && sh.source_depth == 0) return c.fail("can only `return' from a function or sourced script");
    int code = sh.last_status;
    if (c.args.size() > 1) {
        char* end = nullptr;
        long v = strtol(c.args[1].c_str(), &end, 10);
        if (!end || *end) { c.fail(c.args[1] + ": numeric argument required"); code = 2; }
        else code = (int)(v & 0xff);
    }
    sh.return_flag = true;
    sh.return_code = code;
    return 0;
}

int loop_ctl(Cmd& c, bool brk) {
    Shell& sh = *c.sh;
    int n = 1;
    if (c.args.size() > 1) {
        n = atoi(c.args[1].c_str());
        if (n < 1) return c.fail(c.args[1] + ": loop count out of range");
    }
    if (sh.loop_depth == 0) {
        c.err += c.args[0] + ": only meaningful in a `for', `while', or `until' loop\n";
        return 0;
    }
    n = std::min(n, sh.loop_depth);
    if (brk) sh.break_depth = n;
    else sh.continue_depth = n;
    return 0;
}
int c_break(Cmd& c) { return loop_ctl(c, true); }
int c_continue(Cmd& c) { return loop_ctl(c, false); }

int c_shift(Cmd& c) {
    Shell& sh = *c.sh;
    long n = c.args.size() > 1 ? atol(c.args[1].c_str()) : 1;
    if (n < 0) return c.fail(c.args[1] + ": shift count out of range");
    if ((size_t)n > sh.pos.size()) return 1;
    sh.pos.erase(sh.pos.begin(), sh.pos.begin() + n);
    return 0;
}

bool set_option(Shell& sh, const std::string& name, bool on) {
    Flags& f = sh.flags;
    if (name == "errexit") f.errexit = on;
    else if (name == "nounset") f.nounset = on;
    else if (name == "xtrace") f.xtrace = on;
    else if (name == "pipefail") f.pipefail = on;
    else if (name == "noglob") f.noglob = on;
    else if (name == "noclobber") f.noclobber = on;
    else if (name == "allexport") f.allexport = on;
    else if (name == "posix" || name == "vi" || name == "emacs" || name == "verbose" || name == "noexec" || name == "monitor" ||
             name == "hashall" || name == "braceexpand" || name == "histexpand" || name == "history" || name == "ignoreeof" ||
             name == "interactive-comments" || name == "keyword" || name == "notify" || name == "nolog" || name == "onecmd" ||
             name == "physical" || name == "privileged" || name == "functrace" || name == "errtrace")
        ;
    else return false;
    return true;
}

int c_set(Cmd& c) {
    Shell& sh = *c.sh;
    if (c.args.size() == 1) {
        std::set<std::string> all;
        for (auto& kv : sh.vars) all.insert(kv.first);
        for (auto& kv : sh.arrays) all.insert(kv.first);
        for (auto& n : all) {
            if (sh.arrays.count(n)) {
                std::string l = declare_line(sh, n);
                c.out += n + l.substr(l.find('=')) + "\n";
            } else {
                c.out += n + "=" + shell_quote(sh.vars[n]) + "\n";
            }
        }
        return 0;
    }
    size_t i = 1;
    for (; i < c.args.size(); i++) {
        const std::string& a = c.args[i];
        if (a == "--") { i++; sh.pos.assign(c.args.begin() + (long)i, c.args.end()); return 0; }
        if (a == "-") { i++; break; }
        if (a.size() < 2 || (a[0] != '-' && a[0] != '+')) break;
        bool on = a[0] == '-';
        if (a == "-o" || a == "+o") {
            if (i + 1 >= c.args.size()) {
                const char* names[] = {"allexport", "errexit", "noclobber", "noglob", "nounset", "pipefail", "xtrace"};
                bool vals[] = {sh.flags.allexport, sh.flags.errexit, sh.flags.noclobber, sh.flags.noglob, sh.flags.nounset, sh.flags.pipefail, sh.flags.xtrace};
                for (int k = 0; k < 7; k++) {
                    if (on) {
                        char b[64];
                        snprintf(b, sizeof b, "%-15s\t%s\n", names[k], vals[k] ? "on" : "off");
                        c.out += b;
                    } else {
                        c.out += std::string("set ") + (vals[k] ? "-o " : "+o ") + names[k] + "\n";
                    }
                }
                return 0;
            }
            if (!set_option(sh, c.args[++i], on)) return c.fail(c.args[i] + ": invalid option name", 2);
            continue;
        }
        for (size_t k = 1; k < a.size(); k++) {
            switch (a[k]) {
                case 'e': sh.flags.errexit = on; break;
                case 'u': sh.flags.nounset = on; break;
                case 'x': sh.flags.xtrace = on; break;
                case 'f': sh.flags.noglob = on; break;
                case 'C': sh.flags.noclobber = on; break;
                case 'a': sh.flags.allexport = on; break;
                case 'v': case 'n': case 'h': case 'm': case 'B': case 'H': case 'b': case 'k': case 'p': case 'P': case 'T': case 'E': case 't': break;
                default: return c.fail(std::string(1, a[0]) + a[k] + ": invalid option", 2);
            }
        }
    }
    if (i < c.args.size()) sh.pos.assign(c.args.begin() + (long)i, c.args.end());
    return 0;
}

int c_shopt(Cmd& c) {
    Shell& sh = *c.sh;
    Flags& f = sh.flags;
    int mode = 0;   // 1 set, -1 unset, 2 print
    bool quiet = false, opt_o = false;
    std::vector<std::string> names;
    for (size_t i = 1; i < c.args.size(); i++) {
        const std::string& a = c.args[i];
        if (a == "-s") mode = 1;
        else if (a == "-u") mode = -1;
        else if (a == "-p") mode = 2;
        else if (a == "-q") quiet = true;
        else if (a == "-o") opt_o = true;
        else names.push_back(a);
    }
    struct Opt { const char* name; bool* v; };
    bool dummy = false;
    std::vector<Opt> opts = {{"nullglob", &f.nullglob}, {"dotglob", &f.dotglob}, {"nocaseglob", &f.nocaseglob},
                             {"nocasematch", &f.nocasematch}, {"globstar", &f.globstar}, {"failglob", &f.failglob},
                             {"lastpipe", &f.lastpipe}, {"expand_aliases", &f.expand_aliases}};
    const char* accepted[] = {"extglob", "checkwinsize", "histappend", "cmdhist", "progcomp", "promptvars", "sourcepath",
                              "interactive_comments", "checkhash", "cdspell", "autocd", "inherit_errexit", "extquote",
                              "patsub_replacement", "globasciiranges", "nocaseglob", "xpg_echo", "login_shell", "shift_verbose"};
    if (opt_o) {
        int st = 0;
        for (auto& n : names)
            if (mode != 0 && !set_option(sh, n, mode == 1)) { c.fail(n + ": invalid option name"); st = 1; }
        return st;
    }
    auto find = [&](const std::string& n) -> bool* {
        for (auto& o : opts) if (n == o.name) return o.v;
        for (auto* a : accepted) if (n == a) return &dummy;
        return nullptr;
    };
    if (names.empty()) {
        for (auto& o : opts) {
            if (mode == 1 && !*o.v) continue;
            if (mode == -1 && *o.v) continue;
            char b[64];
            snprintf(b, sizeof b, "%-20s\t%s\n", o.name, *o.v ? "on" : "off");
            if (!quiet) c.out += b;
        }
        return 0;
    }
    int st = 0;
    for (auto& n : names) {
        bool* v = find(n);
        if (!v) { c.fail(n + ": invalid shell option name"); st = 1; continue; }
        if (mode == 1) *v = true;
        else if (mode == -1) *v = false;
        else {
            if (!*v) st = 1;
            if (!quiet) c.out += n + "\t" + (*v ? "on" : "off") + "\n";
        }
        dummy = false;
    }
    return st;
}

int c_eval(Cmd& c) {
    std::vector<std::string> rest(c.args.begin() + 1, c.args.end());
    std::string script = join(rest, " ");
    if (trim(script).empty()) return 0;
    Shell& sh = *c.sh;
    int saved_base = sh.line_base, saved_line = sh.lineno;
    sh.line_base = sh.lineno > 0 ? sh.lineno - 1 : 0;
    int st = sh.eval(script, c.in, c.has_in, dest(c));
    sh.line_base = saved_base;
    sh.lineno = saved_line;
    return st;
}

std::string find_script(Cmd& c, const std::string& name) {
    return c.path(name);
}

int c_source(Cmd& c) {
    if (c.args.size() < 2) {
        c.fail("filename argument required");
        c.err += c.args[0] + ": usage: " + c.args[0] + " filename [arguments]\n";
        return 2;
    }
    std::string p = find_script(c, c.args[1]);
    std::string script;
    if (vfs::is_dir(p)) return c.fail(c.args[1] + ": is a directory");
    if (!vfs::read_file(p, script)) {
        // file_error(): no builtin's name, as in bash.
        c.err += c.sh->where() + c.args[1] + ": No such file or directory\n";
        return 1;
    }
    std::vector<std::string> args(c.args.begin() + 1, c.args.end());
    return c.sh->run_script(script, args, c.in, c.has_in, dest(c), false, c.args[1]);
}

// sh / bash: `sh -c 'script' [name args…]`, `sh file [args…]`, a script on
// stdin, or `bash -n file` to check the syntax.
int c_sh(Cmd& c) {
    Shell& sh = *c.sh;
    Flags flags = sh.flags;
    flags.errexit = flags.xtrace = flags.nounset = flags.pipefail = false;
    bool check_only = false, cmd = false;
    size_t i = 1;
    for (; i < c.args.size(); i++) {
        const std::string& a = c.args[i];
        if (a == "--") { i++; break; }
        if (a == "-o" || a == "+o") {
            if (i + 1 < c.args.size()) {
                std::string n = c.args[++i];
                if (n == "pipefail") flags.pipefail = a[0] == '-';
                if (n == "errexit") flags.errexit = a[0] == '-';
                if (n == "nounset") flags.nounset = a[0] == '-';
                if (n == "xtrace") flags.xtrace = a[0] == '-';
            }
            continue;
        }
        if (a.size() < 2 || (a[0] != '-' && a[0] != '+') || starts_with(a, "--")) {
            if (starts_with(a, "--")) continue;   // --norc, --posix, --login…
            break;
        }
        for (size_t k = 1; k < a.size(); k++) {
            bool on = a[0] == '-';
            switch (a[k]) {
                case 'c': cmd = true; break;
                case 'e': flags.errexit = on; break;
                case 'x': flags.xtrace = on; break;
                case 'u': flags.nounset = on; break;
                case 'f': flags.noglob = on; break;
                case 'n': check_only = true; break;
                default: break;   // -s -l -i -v
            }
        }
    }
    std::string script, script_file;
    std::vector<std::string> args;
    const std::string* in = c.in;
    bool has_in = c.has_in;
    if (cmd) {
        if (i >= c.args.size()) return c.fail("-c: option requires an argument", 2);
        script = c.args[i];
        args.assign(c.args.begin() + (long)i + 1, c.args.end());
        if (args.empty()) args.push_back(c.args[0]);
    } else if (i >= c.args.size()) {
        if (!c.has_in) return 0;
        script = *c.in;
        args.push_back(c.args[0]);
        in = nullptr;
        has_in = false;
    } else {
        std::string p = c.path(c.args[i]);
        if (vfs::is_dir(p)) return c.fail(c.args[i] + ": is a directory", 126);
        if (!vfs::read_file(p, script)) return c.fail(c.args[i] + ": No such file or directory", 127);
        args.assign(c.args.begin() + (long)i, c.args.end());
        script_file = c.args[i];
    }
    if (check_only) {
        std::string err;
        if (!parse_script(script, err)) return c.fail(err, 2);
        return 0;
    }
    Flags saved = sh.flags;
    sh.flags = flags;
    int st = sh.run_script(script, args, in, has_in, dest(c), true, script_file);
    sh.flags = saved;
    return st;
}

int c_exec(Cmd& c) {
    if (c.args.size() < 2) return 0;
    size_t i = 1;
    while (i < c.args.size() && c.args[i][0] == '-') i++;   // -c -l -a NAME
    std::vector<std::string> argv(c.args.begin() + (long)i, c.args.end());
    if (argv.empty()) return 0;
    int st = c.sh->run_argv(argv, c.in, c.has_in, dest(c), false);
    c.sh->exit_requested = true;
    c.sh->exit_code = st;
    return st;
}

std::string sig_name(std::string s) {
    s = to_upper(s);
    if (starts_with(s, "SIG")) s = s.substr(3);
    static const std::map<std::string, std::string> nums = {{"0", "EXIT"}, {"1", "HUP"}, {"2", "INT"}, {"3", "QUIT"}, {"9", "KILL"},
                                                            {"13", "PIPE"}, {"14", "ALRM"}, {"15", "TERM"}, {"10", "USR1"}, {"12", "USR2"}, {"17", "CHLD"}};
    auto it = nums.find(s);
    return it == nums.end() ? s : it->second;
}

int c_trap(Cmd& c) {
    Shell& sh = *c.sh;
    std::vector<std::string> a(c.args.begin() + 1, c.args.end());
    if (!a.empty() && a[0] == "--") a.erase(a.begin());
    if (!a.empty() && a[0] == "-l") {
        c.out += " 1) SIGHUP\t 2) SIGINT\t 3) SIGQUIT\t 9) SIGKILL\t10) SIGUSR1\n12) SIGUSR2\t13) SIGPIPE\t14) SIGALRM\t15) SIGTERM\t17) SIGCHLD\n";
        return 0;
    }
    if (a.empty() || a[0] == "-p") {
        std::set<std::string> only;
        for (size_t i = 1; i < a.size(); i++) only.insert(sig_name(a[i]));
        for (auto& kv : sh.traps) {
            if (!only.empty() && !only.count(kv.first)) continue;
            c.out += "trap -- " + shell_quote(kv.second) + " " + kv.first + "\n";
        }
        return 0;
    }
    std::string action = a[0];
    std::vector<std::string> sigs(a.begin() + 1, a.end());
    if (sigs.empty()) { sigs.push_back(action); action = "-"; }
    int st = 0;
    for (auto& s : sigs) {
        std::string n = sig_name(s);
        static const std::set<std::string> known = {"EXIT", "ERR", "DEBUG", "RETURN", "HUP", "INT", "QUIT", "KILL", "PIPE", "ALRM", "TERM", "USR1", "USR2", "CHLD", "WINCH", "CONT", "STOP", "TSTP"};
        if (!known.count(n)) { c.fail(s + ": invalid signal specification"); st = 1; continue; }
        if (action == "-") sh.traps.erase(n);
        else sh.traps[n] = action;
    }
    return st;
}

// ─── Jobs ────────────────────────────────────────────────────────────────────
// As bash's jobs, wait, kill, fg and disown (builtins/*.def, jobs.c).

// get_job_spec(): %N, %%, %+, %, %-, %name (prefix of the command), %?text.
// Null with no such job; *ambiguous when a name fits more than one.
Shell::Job* find_job(Shell& sh, const std::string& spec, bool* ambiguous = nullptr) {
    if (ambiguous) *ambiguous = false;
    std::string w = spec;
    if (w.empty()) return nullptr;
    if (w[0] == '%') w = w.substr(1);
    if (!w.empty() && std::all_of(w.begin(), w.end(), [](char ch) { return ch >= '0' && ch <= '9'; }))
        return w.size() < 9 ? sh.job_by_id(atoi(w.c_str())) : nullptr;
    if (w.empty() || w == "%" || w == "+") return sh.job_by_id(sh.cur_job);
    if (w == "-") return sh.job_by_id(sh.prev_job);
    bool sub = w[0] == '?';
    if (sub) w = w.substr(1);
    Shell::Job* found = nullptr;
    for (auto& j : sh.jobs) {
        bool match = sub ? j.cmd.find(w) != std::string::npos : j.cmd.compare(0, w.size(), w) == 0;
        if (!match) continue;
        if (found) {
            if (ambiguous) *ambiguous = true;
            return nullptr;
        }
        found = &j;
    }
    return found;
}

// get_job_by_name() names the job without its % (and ?) when it is ambiguous.
static std::string ambiguous(const std::string& cmd, std::string spec) {
    if (!spec.empty() && spec[0] == '%') spec = spec.substr(1);
    if (!spec.empty() && spec[0] == '?') spec = spec.substr(1);
    return cmd + ": " + spec + ": ambiguous job spec\n";
}

static Shell::Job* job_by_pid(Shell& sh, int pid) {
    for (auto& j : sh.jobs)
        if (j.pid == pid) return &j;
    return nullptr;
}

int c_jobs(Cmd& c) {
    Shell& sh = *c.sh;
    bool pids = false, only_running = false, only_stopped = false, longf = false, changed = false;
    size_t i = 1;
    for (; i < c.args.size(); i++) {
        const std::string& a = c.args[i];
        if (a == "--") { i++; break; }
        if (a.size() < 2 || a[0] != '-') break;
        for (size_t k = 1; k < a.size(); k++) {
            switch (a[k]) {
                case 'p': pids = true; break;
                case 'r': only_running = true; break;
                case 's': only_stopped = true; break;
                case 'l': longf = true; break;
                case 'n': changed = true; break;
                case 'x': break;
                default:
                    c.err += "jobs: -" + std::string(1, a[k]) + ": invalid option\n"
                             "jobs: usage: jobs [-lnprs] [jobspec ...] or jobs -x command [args]\n";
                    return 2;
            }
        }
    }
    // pretty_print_job(): a job printed after it finished counts as reported.
    auto print = [&](Shell::Job& j) {
        bool done = sh.job_done(j);
        if (changed && j.notified) return;
        if (pids) {
            c.out += std::to_string(j.pid) + "\n";
            return;
        }
        std::string state = "Running", cmd = j.cmd + " &";
        if (done) {
            int st = sh.job_status(j);
            state = st == 0 ? "Done" : st == 143 ? "Terminated" : "Exit " + std::to_string(st);
            cmd = j.cmd;
        }
        char mark = j.id == sh.cur_job ? '+' : j.id == sh.prev_job ? '-' : ' ';
        char b[512];
        if (longf) snprintf(b, sizeof b, "[%d]%c %5d %-27s%s\n", j.id, mark, j.pid, state.c_str(), cmd.c_str());
        else snprintf(b, sizeof b, "[%d]%c  %-27s%s\n", j.id, mark, state.c_str(), cmd.c_str());
        c.out += b;
        if (done) j.notified = true;
    };
    int st = 0;
    if (i >= c.args.size()) {
        sh.cleanup_jobs();
        std::vector<int> ids;
        for (auto& j : sh.jobs) ids.push_back(j.id);
        for (int id : ids) {
            Shell::Job* j = sh.job_by_id(id);
            if (!j) continue;
            bool done = sh.job_done(*j);
            if (only_stopped || (only_running && done)) continue;
            print(*j);
        }
        if (!only_running && !only_stopped) sh.cleanup_jobs();
        return 0;
    }
    for (; i < c.args.size(); i++) {
        bool amb = false;
        Shell::Job* j = find_job(sh, c.args[i], &amb);
        if (!j) {
            if (amb) c.err += ambiguous("jobs", c.args[i]);
            c.err += "jobs: " + c.args[i] + ": no such job\n";
            st = 1;
            continue;
        }
        print(*j);
        sh.cleanup_jobs();
    }
    return st;
}

int c_wait(Cmd& c) {
    Shell& sh = *c.sh;
    bool any = false;
    std::string var;
    size_t i = 1;
    for (; i < c.args.size(); i++) {
        const std::string& a = c.args[i];
        if (a == "--") { i++; break; }
        if (a.size() < 2 || a[0] != '-') break;
        bool stop = false;
        for (size_t k = 1; k < a.size() && !stop; k++) {
            if (a[k] == 'n') any = true;
            else if (a[k] == 'f') {}
            else if (a[k] == 'p') {
                if (k + 1 < a.size()) var = a.substr(k + 1);
                else if (i + 1 < c.args.size()) var = c.args[++i];
                else {
                    c.err += "wait: -p: option requires an argument\n"
                             "wait: usage: wait [-fn] [-p var] [id ...]\n";
                    return 2;
                }
                stop = true;
            } else {
                c.err += "wait: -" + std::string(1, a[k]) + ": invalid option\n"
                         "wait: usage: wait [-fn] [-p var] [id ...]\n";
                return 2;
            }
        }
    }
    std::vector<std::string> ids(c.args.begin() + (long)std::min(i, c.args.size()), c.args.end());
    if (!var.empty()) sh.unsetvar(var);
    auto set_pid = [&](int pid) {
        if (!var.empty()) sh.setvar(var, std::to_string(pid));
    };
    // The job a pid or a job spec names, or null after saying why.
    auto pick = [&](const std::string& w, int& saved) -> Shell::Job* {
        saved = -1;
        if (!w.empty() && w[0] >= '0' && w[0] <= '9') {
            if (!std::all_of(w.begin(), w.end(), [](char ch) { return ch >= '0' && ch <= '9'; }) || w.size() > 9) {
                c.err += "wait: `" + w + "': not a pid or valid job spec\n";
                return nullptr;
            }
            int pid = atoi(w.c_str());
            if (Shell::Job* j = job_by_pid(sh, pid)) return j;
            auto b = sh.bgp.find(pid);
            if (b != sh.bgp.end()) { saved = b->second; return nullptr; }
            c.err += "wait: pid " + w + " is not a child of this shell\n";
            return nullptr;
        }
        if (!w.empty() && w[0] == '%') {
            bool amb = false;
            Shell::Job* j = find_job(sh, w, &amb);
            if (!j) c.err += amb ? ambiguous("wait", w) : "wait: " + w + ": no such job\n";
            return j;
        }
        c.err += "wait: `" + w + "': not a pid or valid job spec\n";
        return nullptr;
    };
    if (any) {
        // wait_for_any_job(): a finished job not yet reported, else the next
        // one to finish; it leaves the table.
        std::vector<int> want;
        for (auto& w : ids) {
            int saved;
            Shell::Job* j = pick(w, saved);
            if (saved >= 0) {
                set_pid(atoi(w.c_str()));
                return saved;
            }
            if (j) want.push_back(j->id);
        }
        if (!ids.empty() && want.empty()) return 127;
        for (;;) {
            bool running = false;
            for (auto& j : sh.jobs) {
                if (!want.empty() && std::find(want.begin(), want.end(), j.id) == want.end()) continue;
                if (!sh.job_done(j)) { running = true; continue; }
                if (j.notified) continue;
                int st = sh.job_status(j), pid = j.pid;
                sh.delete_job(j.id);
                set_pid(pid);
                return st;
            }
            if (!running || !c.alive()) return 127;
            struct timespec ts = {0, 20 * 1000 * 1000};
            nanosleep(&ts, nullptr);
        }
    }
    if (ids.empty()) {
        // wait_for_background_pids(): the running jobs, each reported once
        // waited for; of those that had finished, all but $!'s are dropped.
        for (;;) {
            Shell::Job* r = nullptr;
            for (auto& j : sh.jobs)
                if (!sh.job_done(j)) { r = &j; break; }
            if (!r) break;
            sh.wait_job(*r);
            if (!sh.job_done(*r)) return 130;   // interrupted
            r->notified = true;
        }
        for (auto& j : sh.jobs)
            if (sh.job_done(j) && j.pid != sh.last_bg_pid) j.notified = true;
        sh.cleanup_jobs();
        sh.bgp.clear();
        return 0;
    }
    int st = 0;
    for (auto& w : ids) {
        int saved;
        Shell::Job* j = pick(w, saved);
        if (saved >= 0) {
            st = saved;
            set_pid(atoi(w.c_str()));
            continue;
        }
        if (!j) {
            st = !w.empty() && (w[0] == '%' || (w[0] >= '0' && w[0] <= '9' &&
                                std::all_of(w.begin(), w.end(), [](char ch) { return ch >= '0' && ch <= '9'; })))
                     ? 127 : 1;
            if (st == 1 && !w.empty() && w[0] >= '0' && w[0] <= '9') return 1;
            continue;
        }
        st = sh.wait_job(*j);
        if (sh.job_done(*j)) j->notified = true;
        set_pid(j->pid);
    }
    return st;
}

int c_kill(Cmd& c) {
    Shell& sh = *c.sh;
    std::vector<std::string> targets;
    bool check = false;
    for (size_t i = 1; i < c.args.size(); i++) {
        const std::string& a = c.args[i];
        if (a == "-l" || a == "-L") {
            c.out += "HUP INT QUIT ILL TRAP ABRT BUS FPE KILL USR1 SEGV USR2 PIPE ALRM TERM STKFLT CHLD CONT STOP TSTP\n";
            return 0;
        }
        if (a == "-s" || a == "-n") { i++; continue; }
        if (a == "-0") { check = true; continue; }
        if (a.size() > 1 && a[0] == '-' && !isdigit((unsigned char)a[1])) continue;   // -TERM -KILL
        if (a.size() > 1 && a[0] == '-' && isdigit((unsigned char)a[1])) continue;
        targets.push_back(a);
    }
    if (targets.empty()) return c.fail("usage: kill [-s sigspec | -n signum | -sigspec] pid | jobspec ... or kill -l [sigspec]", 2);
    int st = 0;
    for (auto& t : targets) {
        Shell::Job* j = nullptr;
        if (!t.empty() && t[0] == '%') {
            bool amb = false;
            j = find_job(sh, t, &amb);
            if (!j) {
                if (amb) c.err += ambiguous("kill", t);
                else c.fail(t + ": no such job");
                st = 1;
                continue;
            }
        } else {
            if (t.empty() || !std::all_of(t.begin(), t.end(), [](char ch) { return ch >= '0' && ch <= '9'; })) {
                c.fail(t + ": arguments must be process or job IDs");
                st = 1;
                continue;
            }
            j = job_by_pid(sh, atoi(t.c_str()));
            // A disowned job, or a command's own background process (ssh -f),
            // is still a process kill can reach.
            for (auto& o : sh.orphans)
                if (!j && o.pid == atoi(t.c_str())) j = &o;
        }
        if (!j && t[0] != '%' && (check ? [&] {
                for (auto& d : daemons())
                    if (d.first == atoi(t.c_str())) return true;
                return false;
            }() : stop_daemon(atoi(t.c_str()))))
            continue;   // a daemon (ssh-agent)
        if (!j || sh.job_done(*j)) {
            c.fail("(" + (j ? std::to_string(j->pid) : t) + ") - No such process");
            st = 1;
            continue;
        }
        if (!check) sh.kill_job(*j);
    }
    return st;
}

// disown [-ar] [jobspec ...]: the jobs leave the table.
int c_disown(Cmd& c) {
    Shell& sh = *c.sh;
    bool all = false, running = false;
    std::vector<std::string> specs;
    for (size_t i = 1; i < c.args.size(); i++) {
        const std::string& a = c.args[i];
        if (a.size() > 1 && a[0] == '-' && specs.empty()) {
            for (size_t k = 1; k < a.size(); k++) {
                if (a[k] == 'a') all = true;
                else if (a[k] == 'r') running = true;
                else if (a[k] != 'h') {
                    c.err += "disown: -" + std::string(1, a[k]) + ": invalid option\n"
                             "disown: usage: disown [-h] [-ar] [jobspec ... | pid ...]\n";
                    return 2;
                }
            }
            continue;
        }
        specs.push_back(a);
    }
    std::vector<int> gone;
    if (specs.empty()) {
        for (auto& j : sh.jobs) {
            bool r = !sh.job_done(j);
            if (all || running ? (!running || r) : j.id == sh.cur_job) gone.push_back(j.id);
        }
        if (!all && !running && gone.empty()) return c.fail("current: no such job");
    }
    int st = 0;
    for (auto& s : specs) {
        Shell::Job* j = !s.empty() && s[0] != '%' && isdigit((unsigned char)s[0]) ? job_by_pid(sh, atoi(s.c_str()))
                                                                                   : find_job(sh, s);
        if (!j) {
            c.fail(s + ": no such job");
            st = 1;
            continue;
        }
        gone.push_back(j->id);
    }
    // The job keeps running; only the shell forgets it (the end still stops it).
    for (int id : gone) {
        if (Shell::Job* j = sh.job_by_id(id)) {
            sh.orphans.push_back(*j);
            sh.jobs.erase(sh.jobs.begin() + (j - sh.jobs.data()));
            if (id == sh.cur_job || id == sh.prev_job) sh.reset_current();
        }
    }
    return st;
}

int c_fg(Cmd& c) {
    Shell& sh = *c.sh;
    std::string spec = c.args.size() > 1 ? c.args[1] : "%%";
    bool amb = false;
    Shell::Job* j = find_job(sh, spec, &amb);
    if (amb) {
        c.err += ambiguous(c.args[0], spec);
        return 1;
    }
    if (!j) return c.fail((c.args.size() > 1 ? spec : "current") + ": no such job");
    c.out += j->cmd + "\n";
    c.flush();
    int st = sh.wait_job(*j);
    if (sh.job_done(*j)) sh.delete_job(j->id);
    return st;
}

// ─── Input ───────────────────────────────────────────────────────────────────

int c_read(Cmd& c) {
    Shell& sh = *c.sh;
    bool raw = false, have_delim = false, silent = false;
    char delim = '\n';
    long nchars = -1;
    bool exact = false;
    std::string array, prompt;
    std::vector<std::string> names;
    size_t i = 1;
    for (; i < c.args.size(); i++) {
        const std::string& a = c.args[i];
        if (a == "--") { i++; break; }
        if (a.size() < 2 || a[0] != '-') break;
        for (size_t k = 1; k < a.size(); k++) {
            char o = a[k];
            if (strchr("adnNptu", o)) {
                std::string v = k + 1 < a.size() ? a.substr(k + 1) : (i + 1 < c.args.size() ? c.args[++i] : "");
                if (o == 'a') array = v;
                else if (o == 'p') prompt = v;
                else if (o == 'd') { delim = v.empty() ? '\0' : v[0]; have_delim = true; }
                else if (o == 'n' || o == 'N') {
                    if (v.empty() || !std::all_of(v.begin(), v.end(), ::isdigit)) return c.fail(v + ": invalid number");
                    nchars = atol(v.c_str());
                    exact = o == 'N';
                } else if (o == 't' && !v.empty()) {
                    // uconvert(): digits, a point, digits.
                    size_t d = v.find_first_not_of("0123456789");
                    bool ok = v.find_first_of("0123456789") != std::string::npos;
                    if (d != std::string::npos)
                        ok = ok && v[d] == '.' && v.find_first_not_of("0123456789", d + 1) == std::string::npos;
                    if (!ok) return c.fail(v + ": invalid timeout specification");
                }
                break;
            }
            if (o == 'r') raw = true;
            if (o == 's') silent = true;
        }
    }
    (void)have_delim;
    for (; i < c.args.size(); i++) names.push_back(c.args[i]);
    // At a terminal (interactive()), the line is typed now: -p's prompt
    // first, -s for no echo, -n without waiting for Enter.
    std::string typed;
    size_t typed_pos = 0;
    if (!c.has_in) {
        Tty* t = sh.opt.tty;
        if (!t) return 1;
        live_out(c);
        bool intr = false, ok;
        std::string line;
        if (nchars >= 0) {
            if (!prompt.empty()) t->write(prompt);
            ok = t->read_chars((size_t)nchars, exact ? '\0' : delim, !silent, line, &intr);
            if (ok && !intr && (size_t)nchars > 0) line += exact ? "" : std::string(1, delim);
        } else {
            Tty::LineOpts lo;
            lo.echo = !silent;
            ok = t->read_line(prompt, line, lo, &intr);
            if (ok && !intr) line += delim;
        }
        if (intr) {
            t->interrupted = true;   // as SIGINT: the command line stops
            return 130;
        }
        if (!ok) return 1;
        typed = line;
    }
    size_t& pos = c.has_in ? sh.read_pos[c.in] : typed_pos;
    const std::string& data = c.has_in ? *c.in : typed;
    std::string line, mask;   // mask: 1 = escaped (not split)
    bool found = false;
    bool eof_at_start = pos >= data.size();
    long count = 0;
    while (pos < data.size()) {
        char ch = data[pos];
        if (nchars >= 0 && count >= nchars) { found = true; break; }
        if (!exact && ch == delim) { pos++; found = true; break; }
        if (!raw && ch == '\\' && pos + 1 < data.size()) {
            if (data[pos + 1] == '\n') { pos += 2; continue; }
            line += data[pos + 1];
            mask += (char)1;
            pos += 2;
            count++;
            continue;
        }
        line += ch;
        mask += (char)0;
        pos++;
        count++;
    }
    if (nchars >= 0 && count >= nchars) found = true;
    if (delim == '\n' && !line.empty() && line.back() == '\r' && !raw) { line.pop_back(); mask.pop_back(); }
    std::string ifs = sh.ifs();
    auto is_ifs = [&](size_t k) { return !mask[k] && ifs.find(line[k]) != std::string::npos; };
    auto is_ws = [&](size_t k) { return is_ifs(k) && (line[k] == ' ' || line[k] == '\t' || line[k] == '\n'); };
    if (names.empty() && array.empty()) {
        if (!assign_name(c, "REPLY", line)) return 1;
        return found && !eof_at_start ? 0 : (line.empty() ? 1 : (found ? 0 : 1));
    }
    // Split into fields.
    std::vector<std::string> fields;
    size_t k = 0;
    size_t want = array.empty() ? names.size() : (size_t)-1;
    while (k < line.size() && is_ws(k)) k++;
    while (k < line.size()) {
        if (fields.size() + 1 == want) {
            // The last name takes the rest, minus trailing IFS whitespace.
            size_t e = line.size();
            while (e > k && is_ws(e - 1)) e--;
            if (e > k && is_ifs(e - 1) && !is_ws(e - 1)) {
                // A single trailing non-whitespace delimiter is dropped when it ends the line.
                size_t cnt = 0;
                for (size_t t = k; t < e; t++) if (is_ifs(t) && !is_ws(t)) cnt++;
                if (cnt == 1) e--;
            }
            fields.push_back(line.substr(k, e - k));
            k = line.size();
            break;
        }
        size_t s = k;
        while (k < line.size() && !is_ifs(k)) k++;
        fields.push_back(line.substr(s, k - s));
        if (k < line.size()) {
            bool hard = !is_ws(k);
            while (k < line.size() && is_ws(k)) k++;
            if (!hard && k < line.size() && is_ifs(k) && !is_ws(k)) {
                k++;
                while (k < line.size() && is_ws(k)) k++;
            } else if (hard) {
                k++;
                while (k < line.size() && is_ws(k)) k++;
            }
        }
    }
    if (!array.empty()) {
        Array a;
        for (size_t f = 0; f < fields.size(); f++) a.idx[(long long)f] = fields[f];
        sh.vars.erase(array);
        sh.arrays[array] = a;
    } else {
        for (size_t n = 0; n < names.size(); n++)
            if (!assign_name(c, names[n], n < fields.size() ? fields[n] : "")) return 1;
    }
    if (eof_at_start) return 1;
    return found ? 0 : 1;
}

int c_mapfile(Cmd& c) {
    Shell& sh = *c.sh;
    bool strip = false;
    long count = 0, skip = 0, origin = 0;
    char delim = '\n';
    std::string name = "MAPFILE";
    for (size_t i = 1; i < c.args.size(); i++) {
        const std::string& a = c.args[i];
        auto val = [&]() { return i + 1 < c.args.size() ? c.args[++i] : std::string(); };
        if (a == "-t") strip = true;
        else if (a == "-n") count = atol(val().c_str());
        else if (a == "-s") skip = atol(val().c_str());
        else if (a == "-O") origin = atol(val().c_str());
        else if (a == "-d") { std::string v = val(); delim = v.empty() ? '\0' : v[0]; }
        else if (a == "-u" || a == "-C" || a == "-c") val();
        else name = a;
    }
    Array arr;
    auto it = sh.arrays.find(name);
    if (origin > 0 && it != sh.arrays.end()) arr = it->second;
    if (c.has_in) {
        size_t& pos = sh.read_pos[c.in];
        const std::string& d = *c.in;
        long n = 0, idx = origin;
        while (pos < d.size()) {
            size_t e = d.find(delim, pos);
            std::string item = d.substr(pos, e == std::string::npos ? std::string::npos : e - pos + (strip ? 0 : 1));
            pos = e == std::string::npos ? d.size() : e + 1;
            if (n++ < skip) continue;
            arr.idx[idx++] = item;
            if (count > 0 && idx - origin >= count) break;
        }
    }
    sh.vars.erase(name);
    sh.arrays[name] = arr;
    return 0;
}

int c_getopts(Cmd& c) {
    Shell& sh = *c.sh;
    if (c.args.size() < 3) return c.fail("usage: getopts optstring name [arg ...]", 2);
    std::string spec = c.args[1], var = c.args[2];
    std::vector<std::string> args = c.args.size() > 3 ? std::vector<std::string>(c.args.begin() + 3, c.args.end()) : sh.pos;
    bool silent = !spec.empty() && spec[0] == ':';
    int optind = atoi(sh.get("OPTIND").c_str());
    if (optind < 1) optind = 1;
    if (optind != sh.getopts_ind) sh.getopts_sub = 0;
    size_t idx = (size_t)optind - 1;
    auto finish = [&](size_t i2) {
        sh.setvar("OPTIND", std::to_string(i2 + 1));
        sh.getopts_ind = (int)i2 + 1;
    };
    if (sh.getopts_sub == 0) {
        if (idx >= args.size() || args[idx].size() < 2 || args[idx][0] != '-') {
            sh.setvar(var, "?");
            finish(idx);
            return 1;
        }
        if (args[idx] == "--") {
            sh.setvar(var, "?");
            finish(idx + 1);
            return 1;
        }
        sh.getopts_sub = 1;
    }
    const std::string& cur = args[idx];
    char o = cur[(size_t)sh.getopts_sub++];
    auto advance = [&]() {
        if ((size_t)sh.getopts_sub >= cur.size()) { idx++; sh.getopts_sub = 0; }
    };
    size_t p = spec.find(o);
    if (o == ':' || p == std::string::npos) {
        sh.setvar(var, "?");
        if (silent) sh.setvar("OPTARG", std::string(1, o));
        else { sh.unsetvar("OPTARG"); c.err += sh.arg0 + ": illegal option -- " + std::string(1, o) + "\n"; }
        advance();
        finish(idx);
        return 0;
    }
    if (p + 1 < spec.size() && spec[p + 1] == ':') {
        if ((size_t)sh.getopts_sub < cur.size()) {
            sh.setvar("OPTARG", cur.substr((size_t)sh.getopts_sub));
            idx++;
            sh.getopts_sub = 0;
        } else if (idx + 1 < args.size()) {
            sh.setvar("OPTARG", args[idx + 1]);
            idx += 2;
            sh.getopts_sub = 0;
        } else {
            if (silent) { sh.setvar(var, ":"); sh.setvar("OPTARG", std::string(1, o)); }
            else { sh.setvar(var, "?"); sh.unsetvar("OPTARG"); c.err += sh.arg0 + ": option requires an argument -- " + std::string(1, o) + "\n"; }
            idx++;
            sh.getopts_sub = 0;
            finish(idx);
            return 0;
        }
        sh.setvar(var, std::string(1, o));
        finish(idx);
        return 0;
    }
    sh.unsetvar("OPTARG");
    sh.setvar(var, std::string(1, o));
    advance();
    finish(idx);
    return 0;
}

int c_let(Cmd& c) {
    if (c.args.size() < 2) return c.fail("expression expected");
    long long v = 0;
    for (size_t i = 1; i < c.args.size(); i++) {
        bool ok = true;
        std::string err;
        v = c.sh->arith(c.args[i], &ok, &err);
        if (!ok) return c.fail(err);
    }
    return v != 0 ? 0 : 1;
}

int c_alias(Cmd& c) {
    Shell& sh = *c.sh;
    if (c.args.size() == 1 || (c.args.size() == 2 && c.args[1] == "-p")) {
        for (auto& kv : sh.aliases) c.out += "alias " + kv.first + "=" + shell_quote(kv.second) + "\n";
        return 0;
    }
    int st = 0;
    for (size_t i = 1; i < c.args.size(); i++) {
        const std::string& a = c.args[i];
        if (a == "-p") continue;
        size_t eq = a.find('=');
        if (eq == std::string::npos) {
            auto it = sh.aliases.find(a);
            if (it == sh.aliases.end()) { c.fail(a + ": not found"); st = 1; continue; }
            c.out += "alias " + a + "=" + shell_quote(it->second) + "\n";
            continue;
        }
        sh.aliases[a.substr(0, eq)] = a.substr(eq + 1);
    }
    return st;
}

int c_unalias(Cmd& c) {
    Shell& sh = *c.sh;
    int st = 0;
    for (size_t i = 1; i < c.args.size(); i++) {
        if (c.args[i] == "-a") { sh.aliases.clear(); continue; }
        if (!sh.aliases.erase(c.args[i])) { c.fail(c.args[i] + ": not found"); st = 1; }
    }
    return st;
}

int c_cd(Cmd& c) {
    Shell& sh = *c.sh;
    std::vector<std::string> a;
    for (size_t i = 1; i < c.args.size(); i++)
        if (c.args[i] != "-L" && c.args[i] != "-P" && c.args[i] != "-e" && c.args[i] != "--") a.push_back(c.args[i]);
    std::string target = a.empty() ? sh.get("HOME") : a[0];
    bool print = false;
    if (target == "-") {
        target = sh.get("OLDPWD");
        if (target.empty()) return c.fail("OLDPWD not set");
        print = true;
    }
    std::string p = c.path(target);
    if (!vfs::exists(p)) return c.fail(target + ": No such file or directory");
    if (!vfs::is_dir(p)) return c.fail(target + ": Not a directory");
    sh.vars["OLDPWD"] = sh.cwd;
    sh.cwd = p;
    if (print) c.out += p + "\n";
    return 0;
}

std::string dirs_line(Shell& sh) {
    std::string home = sh.get("HOME");
    auto tilde = [&](const std::string& d) {
        if (!home.empty() && home != "/" && (d == home || starts_with(d, home + "/"))) return "~" + d.substr(home.size());
        return d;
    };
    std::string s = tilde(sh.cwd);
    for (auto it = sh.dirs.rbegin(); it != sh.dirs.rend(); ++it) s += " " + tilde(*it);
    return s + "\n";
}

int c_pushd(Cmd& c) {
    Shell& sh = *c.sh;
    std::string target;
    for (size_t i = 1; i < c.args.size(); i++)
        if (c.args[i] != "-n") target = c.args[i];
    if (target.empty()) {
        if (sh.dirs.empty()) return c.fail("no other directory");
        std::string top = sh.dirs.back();
        sh.dirs.back() = sh.cwd;
        sh.cwd = top;
    } else {
        std::string p = c.path(target);
        if (!vfs::is_dir(p)) return c.fail(target + ": No such file or directory");
        sh.dirs.push_back(sh.cwd);
        sh.vars["OLDPWD"] = sh.cwd;
        sh.cwd = p;
    }
    c.out += dirs_line(sh);
    return 0;
}

int c_popd(Cmd& c) {
    Shell& sh = *c.sh;
    if (sh.dirs.empty()) return c.fail("directory stack empty");
    sh.vars["OLDPWD"] = sh.cwd;
    sh.cwd = sh.dirs.back();
    sh.dirs.pop_back();
    c.out += dirs_line(sh);
    return 0;
}

int c_dirs(Cmd& c) {
    Shell& sh = *c.sh;
    for (size_t i = 1; i < c.args.size(); i++) {
        if (c.args[i] == "-c") { sh.dirs.clear(); return 0; }
        if (c.args[i] == "-v" || c.args[i] == "-p") {
            std::vector<std::string> all = {sh.cwd};
            all.insert(all.end(), sh.dirs.rbegin(), sh.dirs.rend());
            for (size_t k = 0; k < all.size(); k++) c.out += (c.args[i] == "-v" ? " " + std::to_string(k) + "  " : "") + all[k] + "\n";
            return 0;
        }
    }
    c.out += dirs_line(sh);
    return 0;
}

// ─── Lookup ──────────────────────────────────────────────────────────────────

// What NAME is: 'a' alias, 'k' keyword, 'f' function, 'b' built-in, 's' script, 0 none.
char kind_of(Shell& sh, const std::string& name, bool functions = true) {
    if (sh.aliases.count(name)) return 'a';
    if (is_keyword(name)) return 'k';
    if (functions && sh.funcs.count(name)) return 'f';
    if (is_builtin(name)) return 'b';
    if (name.find('/') != std::string::npos && vfs::is_file(vfs::normalize(sh.cwd, name))) return 's';
    return 0;
}

int c_type(Cmd& c) {
    Shell& sh = *c.sh;
    bool t = false, p = false, all = false;
    int st = 0;
    for (size_t i = 1; i < c.args.size(); i++) {
        const std::string& a = c.args[i];
        if (a == "-t") { t = true; continue; }
        if (a == "-p" || a == "-P") { p = true; continue; }
        if (a == "-a") { all = true; continue; }
        if (a == "-f" || a == "--") continue;
        char k = kind_of(sh, a);
        if (!k) {
            if (!t && !p) c.err += c.args[0] + ": " + a + ": not found\n";
            st = 1;
            continue;
        }
        if (t) {
            c.out += std::string(k == 'a' ? "alias" : k == 'k' ? "keyword" : k == 'f' ? "function" : k == 'b' ? "builtin" : "file") + "\n";
            continue;
        }
        if (p) {
            if (k == 'b') c.out += "/usr/bin/" + a + "\n";
            else if (k == 's') c.out += vfs::normalize(sh.cwd, a) + "\n";
            continue;
        }
        if (k == 'a') c.out += a + " is aliased to `" + sh.aliases[a] + "'\n";
        else if (k == 'k') c.out += a + " is a shell keyword\n";
        else if (k == 'f') c.out += a + " is a function\n";
        else if (k == 'b') c.out += a + " is a shell builtin\n";
        else c.out += a + " is " + vfs::normalize(sh.cwd, a) + "\n";
        (void)all;
    }
    return st;
}

int c_which(Cmd& c) {
    Shell& sh = *c.sh;
    int st = 0;
    for (size_t i = 1; i < c.args.size(); i++) {
        const std::string& a = c.args[i];
        if (a[0] == '-') continue;
        if (is_builtin(a)) c.out += "/usr/bin/" + a + "\n";
        else if (a.find('/') != std::string::npos && vfs::is_file(c.path(a))) c.out += c.path(a) + "\n";
        else { st = 1; (void)sh; }
    }
    return st;
}

int c_command(Cmd& c) {
    Shell& sh = *c.sh;
    size_t i = 1;
    bool v = false, V = false;
    for (; i < c.args.size() && c.args[i].size() > 1 && c.args[i][0] == '-'; i++) {
        if (c.args[i] == "--") { i++; break; }
        if (c.args[i].find('v') != std::string::npos) v = true;
        if (c.args[i].find('V') != std::string::npos) V = true;
    }
    if (i >= c.args.size()) return 0;
    if (v || V) {
        int st = 0;
        for (; i < c.args.size(); i++) {
            const std::string& a = c.args[i];
            char k = kind_of(sh, a);
            if (!k) { if (V) c.err += "command: " + a + ": not found\n"; st = 1; continue; }
            if (V) {
                Cmd t = c;
                t.args = {"type", a};
                t.out.clear();
                c_type(t);
                c.out += t.out;
            } else if (k == 'a') c.out += "alias " + a + "=" + shell_quote(sh.aliases[a]) + "\n";
            else if (k == 's') c.out += vfs::normalize(sh.cwd, a) + "\n";
            else c.out += a + "\n";
        }
        return st;
    }
    std::vector<std::string> argv(c.args.begin() + (long)i, c.args.end());
    return sh.run_argv(argv, c.in, c.has_in, dest(c), false);
}

int c_builtin(Cmd& c) {
    if (c.args.size() < 2) return 0;
    if (!is_builtin(c.args[1])) return c.fail(c.args[1] + ": not a shell builtin");
    std::vector<std::string> argv(c.args.begin() + 1, c.args.end());
    return c.sh->run_argv(argv, c.in, c.has_in, dest(c), false);
}

int c_compgen(Cmd& c) {
    Shell& sh = *c.sh;
    std::set<std::string> out;
    std::string prefix;
    std::vector<std::string> what;
    for (size_t i = 1; i < c.args.size(); i++) {
        const std::string& a = c.args[i];
        if (a == "-A" && i + 1 < c.args.size()) { what.push_back(c.args[++i]); continue; }
        if (a == "-W" && i + 1 < c.args.size()) {
            for (auto& w : split(c.args[++i], ' ', true)) out.insert(w);
            continue;
        }
        if (a.size() > 1 && a[0] == '-') {
            for (size_t k = 1; k < a.size(); k++) {
                switch (a[k]) {
                    case 'c': what.push_back("command"); break;
                    case 'b': what.push_back("builtin"); break;
                    case 'a': what.push_back("alias"); break;
                    case 'k': what.push_back("keyword"); break;
                    case 'v': what.push_back("variable"); break;
                    case 'f': what.push_back("file"); break;
                    case 'd': what.push_back("directory"); break;
                    case 'e': what.push_back("export"); break;
                }
            }
            continue;
        }
        prefix = a;
    }
    for (auto& w : what) {
        if (w == "command" || w == "builtin") for (auto& n : builtin_names()) out.insert(n);
        if (w == "command" || w == "function") for (auto& kv : sh.funcs) out.insert(kv.first);
        if (w == "command" || w == "alias") for (auto& kv : sh.aliases) out.insert(kv.first);
        if (w == "command" || w == "keyword") for (auto* k : {"if", "then", "else", "elif", "fi", "case", "esac", "for", "while", "until", "do", "done", "in", "function", "time", "select"}) out.insert(k);
        if (w == "variable") { for (auto& kv : sh.vars) out.insert(kv.first); for (auto& kv : sh.arrays) out.insert(kv.first); }
        if (w == "export") for (auto& n : sh.exported) out.insert(n);
        if (w == "file" || w == "directory") {
            std::string dir = prefix.find('/') == std::string::npos ? "." : vfs::dirname(prefix);
            std::vector<vfs::Entry> es;
            vfs::list_dir(c.path(dir), es);
            for (auto& e : es) {
                if (w == "directory" && !e.is_dir) continue;
                out.insert(dir == "." ? e.name : vfs::join(dir, e.name));
            }
        }
    }
    int st = 1;
    for (auto& s : out)
        if (starts_with(s, prefix)) { c.out += s + "\n"; st = 0; }
    return st;
}

int c_history(Cmd& c) {
    Shell& sh = *c.sh;
    const auto& h = sh.opt.history;
    size_t from = 0;
    if (c.args.size() > 1 && isdigit((unsigned char)c.args[1][0])) {
        size_t n = (size_t)atol(c.args[1].c_str());
        if (n < h.size()) from = h.size() - n;
    }
    if (c.args.size() > 1 && c.args[1] == "-c") return 0;
    for (size_t i = from; i < h.size(); i++) {
        char b[32];
        snprintf(b, sizeof b, "%5zu  ", i + 1);
        c.out += b + h[i] + "\n";
    }
    return 0;
}

int c_true(Cmd&) { return 0; }
int c_false(Cmd&) { return 1; }
int c_umask(Cmd& c) { if (c.args.size() == 1) c.out += "0022\n"; return 0; }
int c_ulimit(Cmd& c) { if (c.args.size() == 1 || c.args.back()[0] == '-') c.out += "unlimited\n"; return 0; }
int c_times(Cmd& c) { c.out += "0m0.000s 0m0.000s\n0m0.000s 0m0.000s\n"; return 0; }
int c_caller(Cmd& c) {
    Shell& sh = *c.sh;
    if (sh.funcnames.empty()) return 1;
    c.out += std::to_string(sh.lineno) + " " + (sh.funcnames.size() > 1 ? sh.funcnames[sh.funcnames.size() - 2] : "main") + "\n";
    return 0;
}

// ─── test / [ ───────────────────────────────────────────────────────────────

struct Test {
    Cmd& c;
    const std::vector<std::string>& a;
    size_t i = 0;
    bool err = false;

    bool unary_op(const std::string& s) {
        static const std::set<std::string> u = {"-e", "-f", "-d", "-s", "-r", "-w", "-x", "-L", "-h", "-n", "-z", "-v", "-a", "-b", "-c", "-p", "-S", "-t", "-g", "-u", "-k", "-O", "-G", "-N", "-o"};
        return u.count(s) > 0;
    }
    bool binary_op(const std::string& s) {
        static const std::set<std::string> b = {"=", "==", "!=", "<", ">", "-eq", "-ne", "-lt", "-le", "-gt", "-ge", "-nt", "-ot", "-ef"};
        return b.count(s) > 0;
    }
    long long num(const std::string& s) {
        std::string t = trim(s);
        char* end = nullptr;
        long long v = strtoll(t.c_str(), &end, 10);
        if (t.empty() || (end && *end)) {
            c.err += c.args[0] + ": " + s + ": integer expression expected\n";
            err = true;
        }
        return v;
    }
    bool unary(const std::string& op, const std::string& x) {
        Shell& sh = *c.sh;
        if (op == "-n") return !x.empty();
        if (op == "-z") return x.empty();
        if (op == "-v") return sh.isset(x) || sh.arrays.count(x);
        if (op == "-t") return false;
        if (op == "-o") return (x == "errexit" && sh.flags.errexit) || (x == "nounset" && sh.flags.nounset) || (x == "xtrace" && sh.flags.xtrace) || (x == "pipefail" && sh.flags.pipefail);
        if (x == "/dev/null" || x == "/dev/stdin" || x == "/dev/stdout" || x == "/dev/stderr") return op == "-e" || op == "-a" || op == "-r" || op == "-w" || op == "-c";
        std::string p = c.path(x);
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
    bool binary(const std::string& x, const std::string& op, const std::string& y) {
        if (op == "=" || op == "==") return x == y;
        if (op == "!=") return x != y;
        if (op == "<") return x < y;
        if (op == ">") return x > y;
        if (op == "-nt" || op == "-ot" || op == "-ef") {
            vfs::Stat s1 = vfs::stat(c.path(x)), s2 = vfs::stat(c.path(y));
            if (op == "-nt") return s1.exists && (!s2.exists || s1.mtime > s2.mtime);
            if (op == "-ot") return s2.exists && (!s1.exists || s1.mtime < s2.mtime);
            return s1.exists && c.path(x) == c.path(y);
        }
        long long p = num(x), q = num(y);
        if (op == "-eq") return p == q;
        if (op == "-ne") return p != q;
        if (op == "-lt") return p < q;
        if (op == "-le") return p <= q;
        if (op == "-gt") return p > q;
        if (op == "-ge") return p >= q;
        return false;
    }
    size_t left() const { return a.size() - i; }
    bool expr() {
        bool v = and_();
        while (!err && i < a.size() && a[i] == "-o") { i++; bool r = and_(); v = v || r; }
        return v;
    }
    bool and_() {
        bool v = not_();
        while (!err && i < a.size() && a[i] == "-a") { i++; bool r = not_(); v = v && r; }
        return v;
    }
    bool not_() {
        if (i < a.size() && a[i] == "!" && left() > 1) { i++; return !not_(); }
        return prim();
    }
    bool prim() {
        if (i >= a.size()) { err = true; c.err += c.args[0] + ": argument expected\n"; return false; }
        if (a[i] == "(" && left() >= 3) {
            // ( EXPR )
            i++;
            bool v = expr();
            if (i >= a.size() || a[i] != ")") { err = true; c.err += c.args[0] + ": `)' expected\n"; return false; }
            i++;
            return v;
        }
        if (left() >= 3 && binary_op(a[i + 1])) {
            bool v = binary(a[i], a[i + 1], a[i + 2]);
            i += 3;
            return v;
        }
        if (left() >= 2 && unary_op(a[i])) {
            bool v = unary(a[i], a[i + 1]);
            i += 2;
            return v;
        }
        return !a[i++].empty();
    }
};

int c_test(Cmd& c) {
    std::vector<std::string> a(c.args.begin() + 1, c.args.end());
    if (c.args[0] == "[") {
        if (a.empty() || a.back() != "]") return c.fail("missing `]'", 2);
        a.pop_back();
    }
    Test t{c, a};
    bool v;
    // POSIX rules by argument count.
    if (a.empty()) v = false;
    else if (a.size() == 1) v = !a[0].empty();
    else if (a.size() == 2) {
        if (a[0] == "!") v = a[1].empty();
        else if (t.unary_op(a[0])) v = t.unary(a[0], a[1]);
        else { c.err += c.args[0] + ": " + a[0] + ": unary operator expected\n"; return 2; }
    } else if (a.size() == 3 && t.binary_op(a[1])) {
        v = t.binary(a[0], a[1], a[2]);
    } else if (a.size() == 3 && a[0] == "!") {
        Test t2{c, a};
        t2.i = 1;
        v = !t2.expr();
        if (t2.err) return 2;
    } else {
        v = t.expr();
        if (!t.err && t.i < a.size()) { c.err += c.args[0] + ": too many arguments\n"; return 2; }
    }
    if (t.err) return 2;
    return v ? 0 : 1;
}

// ─── printf ──────────────────────────────────────────────────────────────────

// Backslash escapes of printf's FORMAT and %b. `stop` is set by \c (%b only).
std::string escapes(const std::string& s, bool percent_b, bool* stop) {
    std::string o;
    for (size_t i = 0; i < s.size(); i++) {
        char c = s[i];
        if (c != '\\' || i + 1 >= s.size()) { o += c; continue; }
        char n = s[++i];
        switch (n) {
            case 'n': o += '\n'; break;
            case 't': o += '\t'; break;
            case 'r': o += '\r'; break;
            case 'a': o += '\a'; break;
            case 'b': o += '\b'; break;
            case 'f': o += '\f'; break;
            case 'v': o += '\v'; break;
            case 'e': case 'E': o += '\x1b'; break;
            case '\\': o += '\\'; break;
            case '"': o += '"'; break;
            case '\'': o += '\''; break;
            case 'c':
                if (percent_b) { if (stop) *stop = true; return o; }
                o += "\\c";
                break;
            case 'x': {
                unsigned v = 0;
                int k = 0;
                while (k < 2 && i + 1 < s.size() && isxdigit((unsigned char)s[i + 1])) { char h = s[++i]; v = v * 16 + (unsigned)(isdigit((unsigned char)h) ? h - '0' : tolower(h) - 'a' + 10); k++; }
                if (!k) o += "\\x"; else o += (char)v;
                break;
            }
            case 'u': case 'U': {
                unsigned v = 0;
                int k = 0, max = n == 'u' ? 4 : 8;
                while (k < max && i + 1 < s.size() && isxdigit((unsigned char)s[i + 1])) { char h = s[++i]; v = v * 16 + (unsigned)(isdigit((unsigned char)h) ? h - '0' : tolower(h) - 'a' + 10); k++; }
                if (!k) { o += '\\'; o += n; } else utf8_append(o, v);
                break;
            }
            default:
                if (n >= '0' && n <= '7') {
                    unsigned v = 0;
                    int k = 0, max = (percent_b && n == '0') ? 4 : 3;
                    i--;
                    while (k < max && i + 1 < s.size() && s[i + 1] >= '0' && s[i + 1] <= '7') { v = v * 8 + (unsigned)(s[++i] - '0'); k++; }
                    o += (char)v;
                } else {
                    o += '\\';
                    o += n;
                }
        }
    }
    return o;
}

int c_printf(Cmd& c) {
    Shell& sh = *c.sh;
    size_t ai = 1;
    std::string var;
    if (ai + 1 < c.args.size() && c.args[ai] == "-v") { var = c.args[ai + 1]; ai += 2; }
    if (ai < c.args.size() && c.args[ai] == "--") ai++;
    if (ai >= c.args.size()) return c.fail("usage: printf [-v var] format [arguments]", 2);
    std::string fmt = c.args[ai++];
    std::vector<std::string> args(c.args.begin() + (long)ai, c.args.end());
    size_t k = 0;
    std::string res;
    int status = 0;
    bool stop = false;
    auto next_arg = [&](bool& had) -> std::string {
        had = k < args.size();
        return had ? args[k++] : std::string();
    };
    auto to_num = [&](const std::string& s) -> long long {
        if (s.empty()) return 0;
        if ((s[0] == '\'' || s[0] == '"') && s.size() > 1) {
            size_t p = 1;
            return (long long)utf8_next(s, p);
        }
        std::string t = trim(s);
        char* end = nullptr;
        long long v = strtoll(t.c_str(), &end, 0);
        if (end == t.c_str() || (end && *end)) {
            c.err += "printf: " + s + ": invalid number\n";
            status = 1;
        }
        return v;
    };
    auto to_dbl = [&](const std::string& s) -> double {
        if (s.empty()) return 0;
        if ((s[0] == '\'' || s[0] == '"') && s.size() > 1) { size_t p = 1; return (double)utf8_next(s, p); }
        char* end = nullptr;
        double v = strtod(s.c_str(), &end);
        if (end == s.c_str() || (end && *end)) { c.err += "printf: " + s + ": invalid number\n"; status = 1; }
        return v;
    };
    do {
        size_t before = k;
        for (size_t i = 0; i < fmt.size() && !stop; i++) {
            char ch = fmt[i];
            if (ch == '\\') {
                size_t j = i + 1;
                // One escape at a time.
                std::string seq = "\\";
                if (j < fmt.size()) {
                    seq += fmt[j];
                    if (fmt[j] == 'x') { size_t e = j + 1; while (e < fmt.size() && e < j + 3 && isxdigit((unsigned char)fmt[e])) seq += fmt[e++]; }
                    else if (fmt[j] == 'u' || fmt[j] == 'U') { size_t e = j + 1, m = fmt[j] == 'u' ? 4 : 8; while (e < fmt.size() && e < j + 1 + m && isxdigit((unsigned char)fmt[e])) seq += fmt[e++]; }
                    else if (fmt[j] >= '0' && fmt[j] <= '7') { size_t e = j + 1; while (e < fmt.size() && e < j + 3 && fmt[e] >= '0' && fmt[e] <= '7') seq += fmt[e++]; }
                }
                res += escapes(seq, false, nullptr);
                i += seq.size() - 1;
                continue;
            }
            if (ch != '%') { res += ch; continue; }
            if (i + 1 < fmt.size() && fmt[i + 1] == '%') { res += '%'; i++; continue; }
            size_t j = i + 1;
            std::string spec = "%";
            while (j < fmt.size() && strchr("-+ 0#'", fmt[j])) { if (fmt[j] != '\'') spec += fmt[j]; j++; }
            bool had;
            if (j < fmt.size() && fmt[j] == '*') { spec += std::to_string(to_num(next_arg(had))); j++; }
            else while (j < fmt.size() && isdigit((unsigned char)fmt[j])) spec += fmt[j++];
            if (j < fmt.size() && fmt[j] == '.') {
                spec += fmt[j++];
                if (j < fmt.size() && fmt[j] == '*') { spec += std::to_string(to_num(next_arg(had))); j++; }
                else while (j < fmt.size() && isdigit((unsigned char)fmt[j])) spec += fmt[j++];
            }
            while (j < fmt.size() && strchr("hlLjzt", fmt[j])) j++;
            if (j >= fmt.size()) { res += spec; break; }
            char conv = fmt[j];
            char buf[1024];
            switch (conv) {
                case 's': { std::string a = next_arg(had); snprintf(buf, sizeof buf, (spec + "s").c_str(), a.c_str()); res += a.size() > 900 ? a : buf; break; }
                case 'b': {
                    std::string e = escapes(next_arg(had), true, &stop);
                    snprintf(buf, sizeof buf, (spec + "s").c_str(), e.c_str());
                    res += e.size() > 900 ? e : buf;
                    break;
                }
                case 'q': {
                    std::string a = next_arg(had);
                    std::string q = a.empty() ? "''" : shell_quote(a);
                    if (q.size() > 1 && q[0] == '\'') {
                        // bash style: backslash escapes rather than quotes.
                        std::string o;
                        for (char x : a) {
                            if (!isalnum((unsigned char)x) && !strchr("_./:=@%+,-", x)) o += '\\';
                            o += x;
                        }
                        q = a.find_first_of("\n\t") == std::string::npos ? o : q;
                    }
                    snprintf(buf, sizeof buf, (spec + "s").c_str(), q.c_str());
                    res += buf;
                    break;
                }
                case 'c': { std::string a = next_arg(had); std::string ch1 = a.empty() ? "" : a.substr(0, 1); snprintf(buf, sizeof buf, (spec + "s").c_str(), ch1.c_str()); res += buf; break; }
                case 'd': case 'i': snprintf(buf, sizeof buf, (spec + "lld").c_str(), to_num(next_arg(had))); res += buf; break;
                case 'u': case 'o': case 'x': case 'X':
                    snprintf(buf, sizeof buf, (spec + "ll" + conv).c_str(), (unsigned long long)to_num(next_arg(had)));
                    res += buf;
                    break;
                case 'f': case 'F': case 'e': case 'E': case 'g': case 'G': case 'a': case 'A':
                    snprintf(buf, sizeof buf, (spec + conv).c_str(), to_dbl(next_arg(had)));
                    res += buf;
                    break;
                case '(': {
                    size_t close = fmt.find(")T", j);
                    if (close == std::string::npos) { res += spec + conv; break; }
                    std::string tf = fmt.substr(j + 1, close - j - 1);
                    std::string a = next_arg(had);
                    time_t t = (!had || a.empty() || a == "-1") ? time(nullptr) : a == "-2" ? (time_t)(sh.start_ms / 1000) : (time_t)atoll(a.c_str());
                    struct tm tmv;
                    localtime_r(&t, &tmv);
                    char tb[256];
                    strftime(tb, sizeof tb, tf.c_str(), &tmv);
                    snprintf(buf, sizeof buf, (spec + "s").c_str(), tb);
                    res += buf;
                    j = close + 1;
                    break;
                }
                default:
                    c.err += std::string("printf: `") + conv + "': invalid format character\n";
                    status = 1;
                    stop = true;
            }
            i = j;
        }
        if (k == before) break;   // no argument used: do not loop
    } while (k < args.size() && !stop);
    if (!var.empty()) {
        if (!assign_name(c, var, res)) return 1;
        return status;
    }
    c.out += res;
    return status;
}

}  // namespace

void lang_builtins(std::map<std::string, Builtin>& m) {
    m["local"] = c_local;
    m["declare"] = c_declare;
    m["typeset"] = c_declare;
    m["export"] = c_export;
    m["readonly"] = c_readonly;
    m["unset"] = c_unset;
    m["env"] = c_env;
    m["printenv"] = c_env;
    m["exit"] = c_exit;
    m["logout"] = c_exit;
    m["return"] = c_return;
    m["break"] = c_break;
    m["continue"] = c_continue;
    m["shift"] = c_shift;
    m["set"] = c_set;
    m["shopt"] = c_shopt;
    m["eval"] = c_eval;
    m["source"] = c_source;
    m["."] = c_source;
    m["sh"] = c_sh;
    m["bash"] = c_sh;
    m["exec"] = c_exec;
    m["trap"] = c_trap;
    m["jobs"] = c_jobs;
    m["wait"] = c_wait;
    m["kill"] = c_kill;
    m["disown"] = c_disown;
    m["fg"] = c_fg;
    m["bg"] = c_disown;
    m["read"] = c_read;
    m["mapfile"] = c_mapfile;
    m["readarray"] = c_mapfile;
    m["getopts"] = c_getopts;
    m["let"] = c_let;
    m["alias"] = c_alias;
    m["unalias"] = c_unalias;
    m["cd"] = c_cd;
    m["pushd"] = c_pushd;
    m["popd"] = c_popd;
    m["dirs"] = c_dirs;
    m["type"] = c_type;
    m["which"] = c_which;
    m["command"] = c_command;
    m["builtin"] = c_builtin;
    m["compgen"] = c_compgen;
    m["history"] = c_history;
    m["true"] = c_true;
    m[":"] = c_true;
    m["false"] = c_false;
    m["umask"] = c_umask;
    m["ulimit"] = c_ulimit;
    m["times"] = c_times;
    m["caller"] = c_caller;
    m["hash"] = c_true;
    m["test"] = c_test;
    m["["] = c_test;
    m["printf"] = c_printf;
}

void lang_help(std::map<std::string, std::string>& h) {
    h["local"] = "local [-aAir] NAME[=VALUE]...       function-local variables";
    h["declare"] = "declare [-aAirxgp] NAME[=VALUE]... variables with attributes (also typeset)";
    h["export"] = "export [-n] NAME[=VALUE]...        export variables to commands";
    h["readonly"] = "readonly NAME[=VALUE]...           constant variables";
    h["unset"] = "unset [-fv] NAME... | 'a[i]'        remove variables, array items or functions";
    h["env"] = "env [-i] [-u N] [N=V...] [CMD...]   list exported variables or run CMD with more";
    h["exit"] = "exit [N]                           stop the script";
    h["return"] = "return [N]                         leave a function or sourced file";
    h["break"] = "break [N]                          leave N loops";
    h["continue"] = "continue [N]                       next iteration (of the Nth loop)";
    h["shift"] = "shift [N]                          drop positional parameters";
    h["set"] = "set [-euxfC] [-o pipefail] [-- ARGS] shell options and $1…";
    h["shopt"] = "shopt [-su] NAME...                nullglob, dotglob, globstar, nocasematch…";
    h["eval"] = "eval ARGS...                       run ARGS as a command";
    h["source"] = "source|. FILE [ARGS]                run a file in the current shell";
    h["sh"] = "sh|bash [-euxn] [-c SCRIPT | FILE] [ARGS]  run a script; ./script.sh works too";
    h["exec"] = "exec CMD [ARGS]                    run CMD, then exit with its status";
    h["trap"] = "trap [CMD] EXIT|ERR|RETURN|INT...  run CMD when the script ends or a command fails";
    h["jobs"] = "jobs [-lp]                         background jobs (cmd &)";
    h["wait"] = "wait [-n] [PID|%N...]              wait for background jobs";
    h["kill"] = "kill [-SIG] PID|%N...              stop background jobs";
    h["read"] = "read [-r] [-a ARR] [-d D] [-n N] [-p P] [NAME...]  read a line into variables";
    h["mapfile"] = "mapfile|readarray [-t] [-n N] ARR  read lines into an array";
    h["getopts"] = "getopts OPTSTRING NAME [ARGS]      parse options in scripts";
    h["let"] = "let EXPR...                        arithmetic (also (( EXPR )))";
    h["alias"] = "alias [NAME=VALUE...]              command shortcuts";
    h["unalias"] = "unalias [-a] NAME...               remove aliases";
    h["cd"] = "cd [DIR|-]                         change directory";
    h["pushd"] = "pushd [DIR]                        change directory, remembering the old one";
    h["popd"] = "popd                               back to the remembered directory";
    h["dirs"] = "dirs [-v|-c]                       the directory stack";
    h["type"] = "type [-t] NAME...                  what a name is (alias, keyword, function, builtin)";
    h["which"] = "which NAME...                      is it a command?";
    h["command"] = "command [-v|-V] CMD [ARGS]         run CMD skipping functions, or describe it";
    h["builtin"] = "builtin CMD [ARGS]                 run a built-in, skipping functions";
    h["compgen"] = "compgen -c|-b|-a|-v|-f|-d [PREFIX]  list commands, variables, files…";
    h["history"] = "history [N]                        commands run before";
    h["test"] = "test EXPR / [ EXPR ] / [[ EXPR ]]  -e -f -d -s -z -n = != < > -eq -lt -gt -nt =~ ...";
    h["printf"] = "printf [-v VAR] FORMAT [ARGS...]   formatted output (%s %d %x %f %b %q %(fmt)T)";
    h["true"] = "true / :                           exit with status 0";
}

}  // namespace oc::nxsh
