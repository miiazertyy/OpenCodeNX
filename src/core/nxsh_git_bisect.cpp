// git bisect, like git 2.43's: start (terms of your own, --no-checkout,
// --first-parent, paths), good/bad or old/new, skip (commits and ranges),
// next, reset, terms, log, replay, visualize/view and run, with git's
// messages and exit codes. The state is kept where git keeps it
// (refs/bisect/*, .git/BISECT_*), so host git and this one can take turns,
// and the commit to test is picked as git picks it: the one that halves the
// commits left, with git's own order for ties and its pseudo-random step
// away from skipped commits.
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <list>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "nxsh.hpp"
#include "nxsh_cmd.hpp"
#include "nxsh_git.hpp"
#include "nxsh_git_internal.hpp"
#include "util.hpp"
#include "vfs.hpp"

namespace oc::nxsh::git {

bool bisect_terms(Git& g, std::string& bad, std::string& good) {
    std::string s = g.read_git_file("BISECT_TERMS");
    if (s.empty()) return false;
    size_t nl = s.find('\n');
    bad = s.substr(0, nl);
    std::string rest = nl == std::string::npos ? "" : s.substr(nl + 1);
    good = rest.substr(0, rest.find('\n'));
    return true;
}

bool bisecting(Git& g, std::string& from) {
    from.clear();
    if (!vfs::exists(g.gitdir + "/BISECT_LOG")) return false;
    std::string s = g.read_git_file("BISECT_START");
    while (!s.empty() && s.back() == '\n') s.pop_back();
    git_oid id;
    if (starts_with(s, "refs/heads/")) from = s.substr(11);
    else if (starts_with(s, "refs/")) from = s;
    else if (s.size() == GIT_OID_HEXSZ && git_oid_fromstr(&id, s.c_str()) == 0) from = g.abbrev(&id);
    else if (s != "detached HEAD") from = s;
    return true;
}

std::vector<std::string> refs_matching(Git& g, const std::string& glob) {
    std::vector<std::string> out;
    G<git_reference_iterator> it;
    if (git_reference_iterator_glob_new(it.out(), g.repo, glob.c_str()) < 0) return out;
    git_reference* r = nullptr;
    while (git_reference_next(&r, it.get()) == 0) {
        out.push_back(git_reference_name(r));
        git_reference_free(r);
    }
    std::sort(out.begin(), out.end());
    return out;
}

namespace {

const char kUsage[] =
    "usage: git bisect start [--term-(new|bad)=<term> --term-(old|good)=<term>]    [--no-checkout] [--first-parent] "
    "[<bad> [<good>...]] [--]    [<pathspec>...]\n"
    "   or: git bisect (good|bad) [<rev>...]\n"
    "   or: git bisect terms [--term-good | --term-bad]\n"
    "   or: git bisect skip [(<rev>|<range>)...]\n"
    "   or: git bisect next\n"
    "   or: git bisect reset [<commit>]\n"
    "   or: git bisect visualize\n"
    "   or: git bisect replay <logfile>\n"
    "   or: git bisect log\n"
    "   or: git bisect run <cmd> [<arg>...]\n";

// git's results; the exit code is minus the result.
enum { OK = 0, FAILED = -1, ONLY_SKIPPED = -2, MB_CHECK = -3, NO_TESTABLE = -4, FOUND = -10, MB_TESTED = -11 };
bool success(int r) { return r == OK || r == FOUND || r == MB_TESTED; }

// Commit flags of the walk.
enum : unsigned { UNINT = 1, TREESAME = 2, SEEN = 4, BOTTOM = 8, LOADED = 16 };

struct OidLess {
    bool operator()(const git_oid& a, const git_oid& b) const { return git_oid_cmp(&a, &b) < 0; }
};

std::string sq(const std::string& s) {   // git's sq_quote_buf
    std::string o = "'";
    for (char ch : s) {
        if (ch == '\'' || ch == '!') {
            o += "'\\";
            o += ch;
            o += '\'';
        } else {
            o += ch;
        }
    }
    return o + "'";
}

std::string sq_argv(const std::vector<std::string>& v, size_t from = 0) {
    std::string o;
    for (size_t i = from; i < v.size(); i++) o += " " + sq(v[i]);
    return o;
}

bool is_space(char ch) { return ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r' || ch == '\f' || ch == '\v'; }

// git's sq_dequote_to_strvec: false at the first thing it can't read, with
// what came before it kept.
bool sq_dequote(const std::string& s, std::vector<std::string>& out) {
    size_t i = 0, n = s.size();
    if (n == 0) return true;
    for (;;) {
        if (i >= n || s[i] != '\'') return false;
        std::string w;
        i++;
        bool end = false;
        for (;;) {
            if (i >= n) return false;
            char ch = s[i++];
            if (ch != '\'') {
                w += ch;
                continue;
            }
            if (i >= n) {
                end = true;
                break;
            }
            if (s[i] == '\\' && i + 2 < n && (s[i + 1] == '\'' || s[i + 1] == '!') && s[i + 2] == '\'') {
                w += s[i + 1];
                i += 3;
                continue;
            }
            if (!is_space(s[i])) return false;
            break;
        }
        out.push_back(w);
        if (end) return true;
        while (i < n && is_space(s[i])) i++;
    }
}

bool one_of(const std::string& s, std::initializer_list<const char*> l) {
    for (const char* x : l)
        if (s == x) return true;
    return false;
}

struct Terms {
    std::string bad = "bad", good = "good";
};

// One commit as the walk sees it.
struct Node {
    std::vector<git_oid> parents;   // with paths, a merge may keep only the parent it equals
    int64_t date = 0;
    unsigned flags = 0;
    int weight = 0;
};

struct Bis {
    Git& g;
    Terms t;
    std::string pend;             // stdout not written yet: git's stdio buffer
    std::string* fd1 = nullptr;   // bisect run: stdout goes to BISECT_RUN
    std::map<git_oid, Node, OidLess> nodes;

    explicit Bis(Git& gi) : g(gi) {}

    // ── output, in git's order: stdout buffered until a child runs ──
    void out(const std::string& s) { pend += s; }
    void put_out(const std::string& s) {
        if (s.empty()) return;
        if (fd1) {
            *fd1 += s;
        } else {
            g.c.out += s;
            live_out(g.c);
        }
    }
    void flush() {
        std::string p;
        p.swap(pend);
        put_out(p);
    }
    void err(const std::string& s) { live_err(g.c, s); }
    int error(const std::string& m) {
        err("error: " + m + "\n");
        return FAILED;
    }
    // A git command, run as git runs a child: what we printed goes first,
    // then what it prints, as it prints it.
    template <class F> int child(F f) {
        flush();
        std::string keep;
        keep.swap(g.c.out);
        int rc = f();
        std::string o;
        o.swap(g.c.out);
        g.c.out.swap(keep);
        put_out(o);
        if (!g.c.err.empty()) {
            std::string e;
            e.swap(g.c.err);
            err(e);
        }
        return rc;
    }
    std::string& script_out() {
        Cmd& c = g.c;
        if (c.sink) return *c.sink;
        return c.tty && c.sh->top_out ? *c.sh->top_out : c.out;
    }

    // ── files, refs and commits ──
    std::string path(const std::string& name) const { return g.gitdir + "/" + name; }
    // git runs bisect from the top of the work tree: paths, replay's file
    // and run's command are taken from there.
    std::string top() const {
        std::string w = g.workdir;
        while (w.size() > 1 && w.back() == '/') w.pop_back();
        return w.empty() ? g.cwd : w;
    }
    bool has(const std::string& name) const { return vfs::exists(path(name)); }
    bool nonempty(const std::string& name) const { return !g.read_git_file(name).empty(); }
    void append(const std::string& name, const std::string& s) { vfs::write_file(path(name), s, true); }
    void unlink(const std::string& name) { g.remove_git_file(name); }
    bool get_oid(const std::string& spec, git_oid& out) {
        if (spec.empty()) return false;
        G<git_object> o(g.rev(spec));
        if (!o) return false;
        git_oid_cpy(&out, git_object_id(o.get()));
        return true;
    }
    bool commit_oid(const std::string& spec, git_oid& out) {
        G<git_object> o(g.rev(spec, GIT_OBJECT_COMMIT));
        if (!o) return false;
        git_oid_cpy(&out, git_object_id(o.get()));
        return true;
    }
    bool ref_exists(const std::string& name) {
        git_oid id;
        return git_reference_name_to_id(&id, g.repo, name.c_str()) == 0;
    }
    std::string subject(const git_oid& id) {
        G<git_commit> cm;
        if (git_commit_lookup(cm.out(), g.repo, &id) < 0) return "";
        return subject_of(git_commit_message(cm.get()));
    }
    bool update_ref(const std::string& name, const git_oid& id) {
        int valid = 0;
        if (git_reference_name_is_valid(&valid, name.c_str()) < 0 || !valid) {
            error("refusing to update ref with bad name '" + name + "'");
            return false;
        }
        G<git_reference> r;
        if (git_reference_create(r.out(), g.repo, name.c_str(), &id, 1, nullptr) < 0) {
            error(g.lasterr());
            return false;
        }
        return true;
    }
    void read_terms() {
        std::string b, gd;
        if (bisect_terms(g, b, gd)) {
            t.bad = b;
            t.good = gd;
        }
    }

    // ── the steps of git's bisect ──
    int write_terms(const std::string& bad, const std::string& good);
    int check_term_format(const std::string& term, const std::string& orig);
    int check_and_set_terms(const std::string& cmd);
    int bisect_write(const std::string& state, const std::string& rev, bool nolog);
    int autostart();
    int next_check(const char* current);
    void print_status();
    int auto_next();
    int next();
    int next_all();
    int checkout(const git_oid& id, bool no_checkout);
    int check_good_are_ancestors(const git_oid& bad, const std::vector<git_oid>& goods,
                                 const std::vector<git_oid>& skips, bool no_checkout);
    int clean_state();
    int reset(const std::string* commit);
    int start(const std::vector<std::string>& a);
    int state(const std::vector<std::string>& a);
    int skip(const std::vector<std::string>& a);
    int terms(const std::string* option);
    int log();
    int replay(const std::string& file);
    int visualize(const std::vector<std::string>& a);
    int run(const std::vector<std::string>& a);
    int show_commit(const git_oid& id);

    // ── the commits to choose from ──
    Node* node(const git_oid& id);
    bool tree_same(const git_oid& parent, const git_oid& commit, const std::vector<std::string>& paths);
    bool same_as_empty(const git_oid& commit, const std::vector<std::string>& paths);
    void simplify(const git_oid& id, const std::vector<std::string>& paths, bool first_parent);
    void mark_uninteresting(Node& n);
    bool walk(const std::vector<git_oid>& pos, const std::vector<git_oid>& neg, const std::vector<std::string>& paths,
              bool first_parent, std::vector<git_oid>& out);
    int count_distance(const git_oid& id);
};

// ── terms ──

int Bis::check_term_format(const std::string& term, const std::string& orig) {
    int valid = 0;
    if (git_reference_name_is_valid(&valid, ("refs/bisect/" + term).c_str()) < 0 || !valid)
        return error("'" + term + "' is not a valid term");
    if (one_of(term, {"help", "start", "skip", "next", "reset", "visualize", "view", "replay", "log", "run", "terms"}))
        return error("can't use the builtin command '" + term + "' as a term");
    // Swapping good and bad would only confuse: git forbids it.
    if ((orig != "bad" && one_of(term, {"bad", "new"})) || (orig != "good" && one_of(term, {"good", "old"})))
        return error("can't change the meaning of the term '" + term + "'");
    return OK;
}

int Bis::write_terms(const std::string& bad, const std::string& good) {
    if (bad == good) return error("please use two different terms");
    if (check_term_format(bad, "bad") || check_term_format(good, "good")) return FAILED;
    g.write_git_file("BISECT_TERMS", bad + "\n" + good + "\n");
    return OK;
}

int Bis::check_and_set_terms(const std::string& cmd) {
    bool has_file = nonempty("BISECT_TERMS");
    if (one_of(cmd, {"skip", "start", "terms"})) return OK;
    if (has_file && cmd != t.bad && cmd != t.good)
        return error("Invalid command: you're currently in a " + t.bad + "/" + t.good + " bisect");
    if (!has_file) {
        if (one_of(cmd, {"bad", "good"})) {
            t.bad = "bad";
            t.good = "good";
            return write_terms(t.bad, t.good);
        }
        if (one_of(cmd, {"new", "old"})) {
            t.bad = "new";
            t.good = "old";
            return write_terms(t.bad, t.good);
        }
    }
    return OK;
}

int Bis::terms(const std::string* option) {
    std::string b, gd;
    if (!bisect_terms(g, b, gd)) return error("no terms defined");
    if (!option) {
        out("Your current terms are " + gd + " for the old state\nand " + b + " for the new state.\n");
        return OK;
    }
    if (one_of(*option, {"--term-good", "--term-old"})) out(gd + "\n");
    else if (one_of(*option, {"--term-bad", "--term-new"})) out(b + "\n");
    else
        return error("invalid argument " + *option +
                     " for 'git bisect terms'.\nSupported options are: --term-good|--term-old and --term-bad|--term-new.");
    return OK;
}

// ── state ──

int Bis::bisect_write(const std::string& st, const std::string& rev, bool nolog) {
    std::string tag;
    if (st == t.bad) tag = "refs/bisect/" + st;
    else if (st == t.good || st == "skip") tag = "refs/bisect/" + st + "-" + rev;
    else return error("Bad bisect_write argument: " + st);
    git_oid id;
    if (!get_oid(rev, id)) return error("couldn't get the oid of the rev '" + rev + "'");
    if (!update_ref(tag, id)) return FAILED;
    git_oid cid = id;
    commit_oid(g.hex(&id), cid);
    std::string line = "# " + st + ": [" + g.hex(&cid) + "] " + subject(cid) + "\n";
    if (!nolog) line += "git bisect " + st + " " + rev + "\n";
    append("BISECT_LOG", line);
    return OK;
}

int Bis::autostart() {
    if (nonempty("BISECT_START")) return OK;
    err("You need to start by \"git bisect start\"\n\n");
    return FAILED;   // no one to ask "Do you want me to do it for you [Y/n]?"
}

int Bis::next_check(const char* current) {
    bool missing_bad = !ref_exists("refs/bisect/" + t.bad);
    bool missing_good = refs_matching(g, "refs/bisect/" + t.good + "-*").empty();
    if (!missing_good && !missing_bad) return 0;
    if (!current) return -1;
    if (missing_good && !missing_bad && t.good == current) {
        // A bad commit but no good one: bisecting works, less well.
        err("warning: bisecting only with a " + t.bad + " commit\n");
        return 0;
    }
    if (nonempty("BISECT_START"))
        return error("You need to give me at least one bad|new and good|old revision.\n"
                     "You can use \"git bisect bad|new\" and \"git bisect good|old\" for that.");
    return error("You need to start by \"git bisect start\".\n"
                 "You then need to give me at least one good|old and bad|new revision.\n"
                 "You can use \"git bisect good|old\" and \"git bisect bad|new\" for that.");
}

void Bis::print_status() {
    bool bad = ref_exists("refs/bisect/" + t.bad);
    size_t good = refs_matching(g, "refs/bisect/" + t.good + "-*").size();
    if (good && bad) return;
    std::string m;
    if (!good && !bad) m = "status: waiting for both good and bad commits\n";
    else if (good)
        m = "status: waiting for bad commit, " + std::to_string(good) + (good == 1 ? " good commit known\n" : " good commits known\n");
    else m = "status: waiting for good commit(s), bad commit known\n";
    out(m);
    append("BISECT_LOG", "# " + m);
}

int Bis::auto_next() {
    if (next_check(nullptr)) {
        print_status();
        return OK;
    }
    return next();
}

int Bis::next() {
    if (autostart()) return FAILED;
    if (next_check(t.good.c_str())) return FAILED;
    int res = next_all();
    if (res == FOUND) {
        git_oid id;
        if (git_reference_name_to_id(&id, g.repo, ("refs/bisect/" + t.bad).c_str()) == 0)
            append("BISECT_LOG", "# first " + t.bad + " commit: [" + g.hex(&id) + "] " + subject(id) + "\n");
        return FOUND;
    }
    if (res == MB_TESTED) res = OK;
    return res;
}

int Bis::state(const std::vector<std::string>& a) {
    if (a.empty()) return error("Please call `--bisect-state` with at least one argument");
    if (autostart()) return FAILED;
    std::string st = a[0];
    if (check_and_set_terms(st) || !one_of(st, {t.good.c_str(), t.bad.c_str(), "skip"})) return FAILED;
    if (a.size() > 2 && st == t.bad) return error("'git bisect " + t.bad + "' can take only one argument.");
    std::vector<git_oid> revs;
    if (a.size() == 1) {
        git_oid id;
        const char* head = "BISECT_HEAD";
        if (!ref_exists(head)) head = "HEAD";
        if (!get_oid(head, id)) return error(std::string("Bad rev input: ") + head);
        revs.push_back(id);
    }
    for (size_t i = 1; i < a.size(); i++) {
        git_oid id;
        if (!get_oid(a[i], id)) return error("Bad rev input: " + a[i]);
        G<git_object> o(g.rev(a[i]));
        G<git_object> cm;
        if (git_object_peel(cm.out(), o.get(), GIT_OBJECT_COMMIT) < 0) {
            git_object_t ty = git_object_type(o.get());
            if (ty == GIT_OBJECT_TAG) {
                G<git_object> target;
                git_object_peel(target.out(), o.get(), GIT_OBJECT_ANY);
                if (target) ty = git_object_type(target.get());
            }
            err("error: object " + g.hex(&id) + " is a " + git_object_type2string(ty) + ", not a commit\n");
            err("fatal: Bad rev input (not a commit): " + a[i] + "\n");
            return -1128;   // a die(): exits 128
        }
        revs.push_back(*git_object_id(cm.get()));
    }
    std::string exp = g.read_git_file("BISECT_EXPECTED_REV");
    git_oid expected;
    bool verify = exp.size() >= GIT_OID_HEXSZ && git_oid_fromstrn(&expected, exp.c_str(), GIT_OID_HEXSZ) == 0;
    for (auto& id : revs) {
        if (bisect_write(st, g.hex(&id), false)) return FAILED;
        if (verify && !git_oid_equal(&id, &expected)) {
            unlink("BISECT_ANCESTORS_OK");
            unlink("BISECT_EXPECTED_REV");
            verify = false;
        }
    }
    return auto_next();
}

int Bis::skip(const std::vector<std::string>& a) {
    std::vector<std::string> st = {"skip"};
    for (auto& s : a) {
        size_t dots = s.find("..");
        if (dots == std::string::npos) {
            st.push_back(s);
            continue;
        }
        // A range: every commit in it, newest first, as rev-list lists them.
        bool three = s.compare(dots, 3, "...") == 0;
        std::string l = s.substr(0, dots), r = s.substr(dots + (three ? 3 : 2));
        git_oid lo, ro;
        if (!commit_oid(l.empty() ? "HEAD" : l, lo) || !commit_oid(r.empty() ? "HEAD" : r, ro)) {
            err("fatal: ambiguous argument '" + s +
                "': unknown revision or path not in the working tree.\n"
                "Use '--' to separate paths from revisions, like this:\n"
                "'git <command> [<revision>...] -- [<file>...]'\n");
            return -1128;
        }
        std::vector<git_oid> pos = {ro}, neg = {lo}, got;
        if (three) {
            pos = {lo, ro};
            neg.clear();
            git_oidarray bases{};
            git_oid two[2] = {lo, ro};
            if (git_merge_bases_many(&bases, g.repo, 2, two) == 0) {
                for (size_t i = 0; i < bases.count; i++) neg.push_back(bases.ids[i]);
                git_oidarray_dispose(&bases);
            }
        }
        nodes.clear();
        walk(pos, neg, {}, false, got);
        for (auto& id : got) st.push_back(g.hex(&id));
        nodes.clear();
    }
    return state(st);
}

// ── the commit to test ──

Node* Bis::node(const git_oid& id) {
    Node& n = nodes[id];
    if (n.flags & LOADED) return &n;
    G<git_commit> cm;
    if (git_commit_lookup(cm.out(), g.repo, &id) < 0) return nullptr;
    n.flags |= LOADED;
    n.date = git_commit_time(cm.get());
    for (unsigned i = 0; i < git_commit_parentcount(cm.get()); i++) n.parents.push_back(*git_commit_parent_id(cm.get(), i));
    return &n;
}

bool Bis::tree_same(const git_oid& parent, const git_oid& commit, const std::vector<std::string>& paths) {
    G<git_commit> a, b;
    G<git_tree> ta, tb;
    if (git_commit_lookup(a.out(), g.repo, &parent) < 0 || git_commit_lookup(b.out(), g.repo, &commit) < 0) return false;
    if (git_commit_tree(ta.out(), a.get()) < 0 || git_commit_tree(tb.out(), b.get()) < 0) return false;
    Specs ps;
    ps.v = paths;
    git_diff_options o = GIT_DIFF_OPTIONS_INIT;
    o.pathspec = ps.arr();
    G<git_diff> d;
    if (git_diff_tree_to_tree(d.out(), g.repo, ta.get(), tb.get(), &o) < 0) return false;
    return git_diff_num_deltas(d.get()) == 0;
}

bool Bis::same_as_empty(const git_oid& commit, const std::vector<std::string>& paths) {
    G<git_commit> b;
    G<git_tree> tb;
    if (git_commit_lookup(b.out(), g.repo, &commit) < 0 || git_commit_tree(tb.out(), b.get()) < 0) return false;
    Specs ps;
    ps.v = paths;
    git_diff_options o = GIT_DIFF_OPTIONS_INIT;
    o.pathspec = ps.arr();
    G<git_diff> d;
    if (git_diff_tree_to_tree(d.out(), g.repo, nullptr, tb.get(), &o) < 0) return false;
    return git_diff_num_deltas(d.get()) == 0;
}

// With paths, history is simplified as git simplifies it: a commit that
// changes none of them is TREESAME, and a merge that equals one of its
// parents keeps only that one.
void Bis::simplify(const git_oid& id, const std::vector<std::string>& paths, bool first_parent) {
    if (paths.empty()) return;
    Node& n = nodes[id];
    if (n.parents.empty()) {
        if (same_as_empty(id, paths)) n.flags |= TREESAME;
        return;
    }
    int relevant_parents = 0;
    bool relevant_change = false, irrelevant_change = false;
    for (size_t i = 0; i < n.parents.size(); i++) {
        git_oid p = n.parents[i];
        Node* pn = node(p);
        if (!pn) continue;
        bool relevant = !(pn->flags & UNINT) || (pn->flags & BOTTOM);
        if (relevant) relevant_parents++;
        if (i == 1 && first_parent) break;
        if (tree_same(p, id, paths)) {
            if (relevant) {
                Node& nn = nodes[id];
                nn.parents = {p};
                nn.flags |= TREESAME;
                return;
            }
            continue;
        }
        if (relevant) relevant_change = true;
        else irrelevant_change = true;
    }
    Node& nn = nodes[id];
    if (relevant_parents ? relevant_change : irrelevant_change) nn.flags &= ~TREESAME;
    else nn.flags |= TREESAME;
}

void Bis::mark_uninteresting(Node& start) {
    std::vector<git_oid> stack(start.parents.begin(), start.parents.end());
    while (!stack.empty()) {
        git_oid id = stack.back();
        stack.pop_back();
        auto it = nodes.find(id);
        if (it == nodes.end()) {
            nodes[id].flags |= UNINT;
            continue;
        }
        if (it->second.flags & UNINT) continue;
        it->second.flags |= UNINT;
        for (auto& p : it->second.parents) stack.push_back(p);
    }
}

// git's limited walk: newest committer date first, equal dates in the order
// they were reached; the interesting commits, in the order they came.
bool Bis::walk(const std::vector<git_oid>& pos, const std::vector<git_oid>& neg, const std::vector<std::string>& paths,
               bool first_parent, std::vector<git_oid>& out) {
    std::list<git_oid> q;
    for (auto& id : neg) {
        Node* n = node(id);
        if (!n) return false;
        n->flags |= UNINT | BOTTOM;
    }
    std::vector<git_oid> start;
    for (auto* v : {&pos, &neg})
        for (auto& id : *v) {
            Node* n = node(id);
            if (!n) return false;
            if (n->flags & SEEN) continue;
            n->flags |= SEEN;
            start.push_back(id);
        }
    std::stable_sort(start.begin(), start.end(),
                     [&](const git_oid& a, const git_oid& b) { return nodes[a].date > nodes[b].date; });
    for (auto& id : start) q.push_back(id);
    auto insert = [&](const git_oid& id) {
        int64_t d = nodes[id].date;
        auto it = q.begin();
        while (it != q.end() && nodes[*it].date >= d) ++it;
        q.insert(it, id);
    };
    auto any_interesting = [&]() {
        for (auto& id : q)
            if (!(nodes[id].flags & UNINT)) return true;
        return false;
    };
    while (!q.empty()) {
        git_oid id = q.front();
        q.pop_front();
        Node* n = node(id);
        if (!n) return false;
        if (n->flags & UNINT) {
            std::vector<git_oid> ps = n->parents;
            for (auto& p : ps) {
                Node* pn = node(p);
                if (!pn) continue;
                if (!(pn->flags & UNINT)) {
                    pn->flags |= UNINT;
                    mark_uninteresting(*pn);
                }
                if (pn->flags & SEEN) continue;
                pn->flags |= SEEN;
                insert(p);
            }
            if (!any_interesting()) break;
            continue;
        }
        simplify(id, paths, first_parent);
        std::vector<git_oid> ps = nodes[id].parents;
        for (auto& p : ps) {
            Node* pn = node(p);
            if (!pn) return false;
            if (!(pn->flags & SEEN)) {
                pn->flags |= SEEN;
                insert(p);
            }
            if (first_parent) break;
        }
        out.push_back(id);
    }
    std::vector<git_oid> kept;
    for (auto& id : out)
        if (!(nodes[id].flags & UNINT)) kept.push_back(id);
    out.swap(kept);
    return true;
}

int Bis::count_distance(const git_oid& start) {
    std::set<git_oid, OidLess> seen;
    std::vector<git_oid> stack = {start};
    int nr = 0;
    while (!stack.empty()) {
        git_oid id = stack.back();
        stack.pop_back();
        Node& n = nodes[id];
        if ((n.flags & UNINT) || !seen.insert(id).second) continue;
        if (!(n.flags & TREESAME)) nr++;
        for (auto& p : n.parents) stack.push_back(p);
    }
    return nr;
}

int isqrt(int val) {   // git's sqrti, in float as git does it
    if (!val) return 0;
    float x = (float)val, d;
    do {
        float y = (x + (float)val / x) / 2;
        d = y > x ? y - x : x - y;
        x = y;
    } while (d >= 0.5f);
    return (int)x;
}

int estimate_steps(int all) {
    if (all < 3) return 0;
    int n = 0;
    while ((2 << n) <= all) n++;   // floor(log2(all))
    int e = 1 << n, x = all - e;
    return e < 3 * x ? n : n - 1;
}

int Bis::checkout(const git_oid& id, bool no_checkout) {
    std::string hx = g.hex(&id);
    g.write_git_file("BISECT_EXPECTED_REV", hx + "\n");
    if (no_checkout) {
        g.write_git_file("BISECT_HEAD", hx + "\n");
    } else {
        int rc = child([&] { return g.cmd_checkout({"-q", hx, "--"}, false); });
        if (rc) return FAILED;
    }
    out("[" + hx + "] " + subject(id) + "\n");
    return OK;
}

int Bis::show_commit(const git_oid& id) {
    return child([&] {
        return g.cmd_log({"--stat", "--summary", "--no-abbrev-commit", "--diff-merges=first-parent", g.hex(&id)}, true);
    });
}

int Bis::check_good_are_ancestors(const git_oid& bad, const std::vector<git_oid>& goods, const std::vector<git_oid>& skips,
                                  bool no_checkout) {
    if (has("BISECT_ANCESTORS_OK") || goods.empty()) return OK;
    bool some_not = false;
    for (auto& gd : goods)
        if (!git_oid_equal(&gd, &bad) && git_graph_descendant_of(g.repo, &bad, &gd) != 1) some_not = true;
    int res = OK;
    if (some_not) {
        std::vector<git_oid> in = {bad};
        in.insert(in.end(), goods.begin(), goods.end());
        git_oidarray bases{};
        std::vector<git_oid> mbs;
        if (git_merge_bases_many(&bases, g.repo, in.size(), in.data()) == 0) {
            for (size_t i = 0; i < bases.count; i++) mbs.push_back(bases.ids[i]);
            git_oidarray_dispose(&bases);
        }
        auto in_set = [](const std::vector<git_oid>& v, const git_oid& id) {
            for (auto& x : v)
                if (git_oid_equal(&x, &id)) return true;
            return false;
        };
        std::vector<std::string> gh;
        for (auto& gd : goods) gh.push_back(g.hex(&gd));
        std::sort(gh.begin(), gh.end());
        std::string good_hex;
        for (auto& h : gh) good_hex += (good_hex.empty() ? "" : " ") + h;
        std::string bad_hex = g.hex(&bad);
        for (auto& mb : mbs) {
            if (git_oid_equal(&mb, &bad)) {
                std::string exp = trim(g.read_git_file("BISECT_EXPECTED_REV"));
                if (exp == bad_hex) {
                    if (t.bad == "bad" && t.good == "good")
                        err("The merge base " + bad_hex + " is bad.\nThis means the bug has been fixed between " + bad_hex +
                            " and [" + good_hex + "].\n");
                    else if (t.bad == "new" && t.good == "old")
                        err("The merge base " + bad_hex + " is new.\nThe property has changed between " + bad_hex + " and [" +
                            good_hex + "].\n");
                    else
                        err("The merge base " + bad_hex + " is " + t.bad + ".\nThis means the first '" + t.good +
                            "' commit is between " + bad_hex + " and [" + good_hex + "].\n");
                    res = MB_CHECK;
                } else {
                    err("Some " + t.good + " revs are not ancestors of the " + t.bad +
                        " rev.\ngit bisect cannot work properly in this case.\nMaybe you mistook " + t.good + " and " + t.bad +
                        " revs?\n");
                    res = FAILED;
                }
                break;
            }
            if (in_set(goods, mb)) continue;
            if (in_set(skips, mb)) {
                std::string mh = g.hex(&mb);
                err("warning: the merge base between " + bad_hex + " and [" + good_hex +
                    "] must be skipped.\nSo we cannot be sure the first " + t.bad + " commit is between " + mh + " and " +
                    bad_hex + ".\nWe continue anyway.\n");
                continue;
            }
            out("Bisecting: a merge base must be tested\n");
            res = checkout(mb, no_checkout);
            if (!res) res = MB_TESTED;
            break;
        }
    }
    if (!res) g.write_git_file("BISECT_ANCESTORS_OK", "");
    return res;
}

int Bis::next_all() {
    bool no_checkout = ref_exists("BISECT_HEAD");
    Terms tm;
    std::string b, gd;
    if (bisect_terms(g, b, gd)) {
        tm.bad = b;
        tm.good = gd;
    }
    git_oid bad;
    bool have_bad = git_reference_name_to_id(&bad, g.repo, ("refs/bisect/" + tm.bad).c_str()) == 0;
    std::vector<git_oid> goods, skips;
    for (auto& r : refs_matching(g, "refs/bisect/" + tm.good + "-*")) {
        git_oid id;
        if (git_reference_name_to_id(&id, g.repo, r.c_str()) == 0) goods.push_back(id);
    }
    for (auto& r : refs_matching(g, "refs/bisect/skip-*")) {
        git_oid id;
        if (git_reference_name_to_id(&id, g.repo, r.c_str()) == 0) skips.push_back(id);
    }
    bool first_parent = has("BISECT_FIRST_PARENT");
    bool all_mode = !skips.empty();
    if (!have_bad) return error("a " + tm.bad + " revision is needed");
    int res = check_good_are_ancestors(bad, goods, skips, no_checkout);
    if (res) return res;
    // The paths given to start, as the command sees them from here.
    std::vector<std::string> paths;
    std::string names = g.read_git_file("BISECT_NAMES");
    for (auto& line : split(names, '\n')) {
        std::string l = trim(line);
        std::vector<std::string> w;
        if (!sq_dequote(l, w)) {
            err("fatal: Badly quoted content in file '.git/BISECT_NAMES': " + l + "\n");
            return -1128;
        }
        // From the top of the work tree, where git runs bisect.
        paths.insert(paths.end(), w.begin(), w.end());
    }
    nodes.clear();
    std::vector<git_oid> list;
    if (!walk({bad}, goods, paths, first_parent, list)) return error(g.lasterr());
    std::reverse(list.begin(), list.end());   // oldest first, as git counts
    int nr = 0;
    for (auto& id : list)
        if (!(nodes[id].flags & TREESAME)) nr++;
    int all = nr;
    // Weights: how many of the commits each one reaches (itself included).
    std::vector<git_oid> picked;   // the commits to try, best first
    if (!list.empty()) {
        int counted = 0;
        for (auto& id : list) {
            Node& n = nodes[id];
            int k = 0;
            for (auto& p : n.parents) {
                if (!(nodes[p].flags & UNINT)) k++;
                if (first_parent) break;
            }
            if (k == 0) {
                n.weight = (n.flags & TREESAME) ? 0 : 1;
                if (!(n.flags & TREESAME)) counted++;
            } else {
                n.weight = k == 1 ? -1 : -2;
            }
        }
        auto halfway = [&](Node& n) {
            if (n.flags & TREESAME) return false;
            int d = 2 * n.weight - nr;
            return d >= -1 && d <= 1;
        };
        const git_oid* best = nullptr;
        for (auto& id : list) {
            Node& n = nodes[id];
            if ((n.flags & UNINT) || n.weight != -2) continue;
            n.weight = count_distance(id);
            if (!all_mode && halfway(n)) {
                best = &id;
                break;
            }
            counted++;
        }
        while (!best && counted < nr) {
            bool progress = false;
            for (auto& id : list) {
                Node& n = nodes[id];
                if (n.weight >= 0) continue;
                const Node* q = nullptr;
                for (auto& p : n.parents) {
                    Node& pn = nodes[p];
                    if (!(pn.flags & UNINT) && pn.weight >= 0) {
                        q = &pn;
                        break;
                    }
                    if (first_parent) break;
                }
                if (!q) continue;
                progress = true;
                if (!(n.flags & TREESAME)) {
                    n.weight = q->weight + 1;
                    counted++;
                } else {
                    n.weight = q->weight;
                }
                if (!all_mode && halfway(n)) {
                    best = &id;
                    break;
                }
            }
            if (!progress) break;
        }
        auto dist = [&](const Node& n) { return std::min(n.weight, nr - n.weight); };
        if (!all_mode) {
            if (!best) {
                best = &list[0];
                int bd = -1;
                for (auto& id : list) {
                    Node& n = nodes[id];
                    if (n.flags & TREESAME) continue;
                    if (dist(n) > bd) {
                        bd = dist(n);
                        best = &id;
                    }
                }
            }
            picked.push_back(*best);
        } else {
            for (auto& id : list)
                if (!(nodes[id].flags & TREESAME)) picked.push_back(id);
            std::stable_sort(picked.begin(), picked.end(), [&](const git_oid& a, const git_oid& c) {
                int da = dist(nodes[a]), dc = dist(nodes[c]);
                if (da != dc) return da > dc;
                return git_oid_cmp(&a, &c) < 0;
            });
            if (picked.empty()) picked.push_back(list[0]);
        }
    }
    int reaches = picked.empty() ? 0 : nodes[picked[0]].weight;
    // Skipped commits: the best one may be one of them; then git steps away
    // from it, pseudo-randomly but always the same way.
    std::vector<git_oid> tried;
    if (!skips.empty() && !picked.empty()) {
        auto skipped = [&](const git_oid& id) {
            for (auto& s : skips)
                if (git_oid_equal(&s, &id)) return true;
            return false;
        };
        if (skipped(picked[0])) {
            std::vector<git_oid> kept;
            for (auto& id : picked) (skipped(id) ? tried : kept).push_back(id);
            int count = (int)kept.size();
            uint32_t x = (uint32_t)count * 1103515245u + 12345u;
            int prn = (int)((x / 65536) % 32768);
            int index = (count * prn / 32768) * isqrt(prn) / isqrt(32768);
            std::vector<git_oid> chosen;
            for (int i = 0; i < count; i++) {
                if (i == index) {
                    if (!git_oid_equal(&kept[i], &bad)) chosen = {kept[i]};
                    else chosen = {i ? kept[i - 1] : kept[0]};
                    break;
                }
            }
            if (chosen.empty() && count) chosen = {kept[0]};
            picked = chosen;
        } else {
            picked.resize(1);
        }
    }
    auto only_skipped = [&](const git_oid* with_bad) {
        if (tried.empty()) return OK;
        out("There are only 'skip'ped commits left to test.\nThe first " + tm.bad + " commit could be any of:\n");
        for (auto& id : tried) out(g.hex(&id) + "\n");
        if (with_bad) out(g.hex(with_bad) + "\n");
        out("We cannot bisect more!\n");
        return ONLY_SKIPPED;
    };
    if (picked.empty()) {
        if (only_skipped(nullptr)) return ONLY_SKIPPED;
        out(g.hex(&bad) + " was both " + tm.good + " and " + tm.bad + "\n");
        return FAILED;
    }
    if (!all) {
        err("No testable commit found.\nMaybe you started with bad path arguments?\n");
        return NO_TESTABLE;
    }
    git_oid rev = picked[0];
    if (git_oid_equal(&rev, &bad)) {
        if (only_skipped(&bad)) return ONLY_SKIPPED;
        out(g.hex(&rev) + " is the first " + tm.bad + " commit\n");
        show_commit(rev);
        return FOUND;
    }
    int left = all - reaches - 1, steps = estimate_steps(all);
    out("Bisecting: " + std::to_string(left) + (left == 1 ? " revision" : " revisions") + " left to test after this (roughly " +
        std::to_string(steps) + (steps == 1 ? " step)\n" : " steps)\n"));
    return checkout(rev, no_checkout);
}

// ── start, reset ──

int Bis::clean_state() {
    for (auto& r : refs_matching(g, "refs/bisect/*")) {
        G<git_reference> ref;
        if (git_reference_lookup(ref.out(), g.repo, r.c_str()) == 0) git_reference_delete(ref.get());
    }
    for (const char* f : {"BISECT_HEAD", "BISECT_EXPECTED_REV", "BISECT_ANCESTORS_OK", "BISECT_LOG", "BISECT_NAMES", "BISECT_RUN",
                          "BISECT_TERMS", "BISECT_FIRST_PARENT", "BISECT_START"})
        unlink(f);
    return OK;
}

int Bis::reset(const std::string* commit) {
    std::string branch;
    if (!commit) {
        branch = g.read_git_file("BISECT_START");
        if (branch.empty()) {
            out("We are not bisecting.\n");
            return OK;
        }
        while (!branch.empty() && is_space(branch.back())) branch.pop_back();
    } else {
        git_oid id;
        if (!commit_oid(*commit, id)) return error("'" + *commit + "' is not a valid commit");
        branch = *commit;
    }
    if (!ref_exists("BISECT_HEAD")) {
        int rc = child([&] { return g.cmd_checkout({"--ignore-other-worktrees", branch, "--"}, false); });
        if (rc) return error("could not check out original HEAD '" + branch + "'. Try 'git bisect reset <commit>'.");
    }
    return clean_state();
}

int Bis::start(const std::vector<std::string>& a) {
    bool no_checkout = false, first_parent = false, must_write_terms = false, dd = false;
    for (auto& s : a)
        if (s == "--") dd = true;
    std::vector<std::string> revs;
    size_t i = 0;
    for (; i < a.size(); i++) {
        const std::string& s = a[i];
        if (s == "--") break;
        if (s == "--no-checkout") no_checkout = true;
        else if (s == "--first-parent") first_parent = true;
        else if (s == "--term-good" || s == "--term-old" || s == "--term-bad" || s == "--term-new") {
            if (++i >= a.size()) return error("'' is not a valid term");
            must_write_terms = true;
            (s == "--term-good" || s == "--term-old" ? t.good : t.bad) = a[i];
        } else if (starts_with(s, "--term-good=") || starts_with(s, "--term-old=")) {
            must_write_terms = true;
            t.good = s.substr(s.find('=') + 1);
        } else if (starts_with(s, "--term-bad=") || starts_with(s, "--term-new=")) {
            must_write_terms = true;
            t.bad = s.substr(s.find('=') + 1);
        } else if (starts_with(s, "--")) {
            return error("unrecognized option: '" + s + "'");
        } else {
            git_oid id;
            if (commit_oid(s + "^{commit}", id)) revs.push_back(g.hex(&id));
            else if (dd) {
                err("fatal: '" + s + "' does not appear to be a valid revision\n");
                return -1128;
            } else break;
        }
    }
    size_t pathspec_pos = i;
    if (!revs.empty()) must_write_terms = true;
    // HEAD, and where the bisect starts from.
    std::string start_head;
    if (nonempty("BISECT_START")) {
        start_head = trim(g.read_git_file("BISECT_START"));
        if (!no_checkout) {
            int rc = child([&] { return g.cmd_checkout({start_head, "--"}, false); });
            if (rc) return error("checking out '" + start_head + "' failed. Try 'git bisect start <valid-branch>'.");
        }
    } else {
        G<git_reference> head;
        if (git_reference_lookup(head.out(), g.repo, "HEAD") < 0) return error("bad HEAD - I need a HEAD");
        git_oid id;
        if (git_reference_type(head.get()) == GIT_REFERENCE_DIRECT) {
            start_head = g.hex(git_reference_target(head.get()));
        } else {
            std::string target = git_reference_symbolic_target(head.get());
            if (starts_with(target, "refs/heads/") && commit_oid(target, id)) start_head = target.substr(11);
            else return error("bad HEAD - strange symbolic ref");
        }
    }
    clean_state();
    g.write_git_file("BISECT_START", start_head + "\n");
    if (no_checkout) {
        git_oid id;
        if (!get_oid(start_head, id)) return error("invalid ref: '" + start_head + "'");
        g.write_git_file("BISECT_HEAD", g.hex(&id) + "\n");
    }
    if (first_parent) g.write_git_file("BISECT_FIRST_PARENT", "\n");
    std::string names;
    if (pathspec_pos + 1 < a.size()) names = sq_argv(a, pathspec_pos);   // (git's: a single path is dropped)
    g.write_git_file("BISECT_NAMES", names + "\n");
    for (size_t k = 0; k < revs.size(); k++)
        if (bisect_write(k == 0 ? t.bad : t.good, revs[k], true)) return FAILED;
    if (must_write_terms && write_terms(t.bad, t.good)) return FAILED;
    append("BISECT_LOG", "git bisect start" + sq_argv(a) + "\n");
    int res = auto_next();
    if (!success(res)) clean_state();
    return res;
}

// ── log, replay, visualize, run ──

int Bis::log() {
    std::string s = g.read_git_file("BISECT_LOG");
    if (s.empty()) return error("We are not bisecting.");
    out(s);
    return OK;
}

int Bis::replay(const std::string& file) {
    std::string data;
    std::string vpath = vfs::normalize(top(), file);
    if (!vfs::read_file(vpath, data) || data.empty()) return error("cannot read file '" + file + "' for replaying");
    if (reset(nullptr)) return FAILED;
    int res = OK;
    for (auto& raw : split(data, '\n')) {
        if (res) break;
        std::string line = raw;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        size_t p = line.find_first_not_of(" \t");
        if (p == std::string::npos) continue;
        std::string rest = line.substr(p);
        if (starts_with(rest, "git bisect")) rest = rest.substr(10);
        else if (starts_with(rest, "git-bisect")) rest = rest.substr(10);
        else continue;
        if (rest.empty() || !is_space(rest[0])) continue;
        size_t ws = rest.find_first_not_of(" \t");
        rest = ws == std::string::npos ? "" : rest.substr(ws);
        size_t we = rest.find_first_of(" \t");
        std::string word = rest.substr(0, we), rev;
        if (we != std::string::npos) {
            size_t rs = rest.find_first_not_of(" \t", we);
            rev = rs == std::string::npos ? "" : rest.substr(rs);
        }
        read_terms();
        if (check_and_set_terms(word)) {
            res = FAILED;
            break;
        }
        if (word == "start") {
            std::vector<std::string> args;
            sq_dequote(rev, args);
            res = start(args);
            continue;
        }
        if (one_of(word, {t.good.c_str(), t.bad.c_str(), "skip"})) {
            res = bisect_write(word, rev, false);
            continue;
        }
        if (word == "terms") {
            std::vector<std::string> args;
            sq_dequote(rev, args);
            res = terms(args.size() == 1 ? &args[0] : nullptr);
            continue;
        }
        res = error("'" + word + "'?? what are you talking about?");
    }
    if (res) return FAILED;
    return auto_next();
}

int Bis::visualize(const std::vector<std::string>& a) {
    if (next_check(nullptr)) return FAILED;
    std::vector<std::string> args;
    bool git_cmd = true;
    if (a.empty()) {
        args.push_back("log");
    } else {
        if (a[0][0] == '-') args.push_back("log");
        else if (a[0] == "tig" || starts_with(a[0], "git")) git_cmd = false;
        args.insert(args.end(), a.begin(), a.end());
    }
    args.push_back("--bisect");
    args.push_back("--");
    std::string cmd;
    for (size_t i = 0; i < args.size(); i++) cmd += (i ? " " : "") + sq(args[i]);
    flush();
    std::string& o = script_out();
    int rc = g.c.sh->run_script("cd " + sq(top()) + " || exit 1\n" + (git_cmd ? "git " : "") + cmd, {"sh"}, nullptr, false, o, true);
    live_out(g.c);
    return rc ? -rc : OK;
}

int Bis::run(const std::vector<std::string>& a) {
    if (next_check(nullptr)) return FAILED;
    if (a.empty()) return error("'git bisect run' failed: no command provided.");
    std::string command = sq_argv(a).substr(1);
    auto run_once = [&]() {
        out("running " + command + "\n");
        flush();
        std::string& o = script_out();
        int rc = g.c.sh->run_script("cd " + sq(top()) + " || exit 1\n" + command, {"sh"}, nullptr, false, o, true);
        live_out(g.c);
        return rc;
    };
    bool first = true;
    int res = OK;
    for (;;) {
        res = run_once();
        // 126 and 127 may come from the shell (no such script): check the
        // command on a good commit before believing them.
        if (first && (res == 126 || res == 127)) {
            first = false;
            bool no_checkout = ref_exists("BISECT_HEAD");
            auto goods = refs_matching(g, "refs/bisect/" + t.good + "-*");
            git_oid good, cur;
            int rc = -1;
            if (!goods.empty() && git_reference_name_to_id(&good, g.repo, goods[0].c_str()) == 0 &&
                git_reference_name_to_id(&cur, g.repo, no_checkout ? "BISECT_HEAD" : "HEAD") == 0 &&
                checkout(good, no_checkout) == OK) {
                rc = run_once();
                if (checkout(cur, no_checkout) != OK) rc = -1;
            }
            if (rc < 0 || rc >= 128) {
                error("unable to verify " + command + " on good revision");
                res = FAILED;
                break;
            }
            if (rc == res) {
                error("bogus exit code " + std::to_string(rc) + " for good revision");
                res = FAILED;
                break;
            }
        }
        if (res < 0 || res >= 128) {
            error("bisect run failed: exit code " + std::to_string(res) + " from " + command + " is < 0 or >= 128");
            break;
        }
        std::string new_state = res == 125 ? "skip" : res == 0 ? t.good : t.bad;
        flush();
        std::string captured;
        fd1 = &captured;
        res = state({new_state});
        flush();
        fd1 = nullptr;
        g.write_git_file("BISECT_RUN", captured);
        put_out(captured);
        if (res == ONLY_SKIPPED) {
            error("bisect run cannot continue any more");
        } else if (res == MB_TESTED) {
            out("bisect run success\n");
            res = OK;
        } else if (res == FOUND) {
            out("bisect found first bad commit\n");
            res = OK;
        } else if (res) {
            error("bisect run failed: 'git bisect " + new_state + "' exited with error code " + std::to_string(res));
        } else {
            continue;
        }
        break;
    }
    return res;
}

}   // namespace

int Git::cmd_bisect(std::vector<std::string> a) {
    Cmd& cc = c;
    if (!open()) return 128;
    Bis b(*this);
    int res = OK;
    auto usage_die = [&](const std::string& msg) {
        b.flush();
        b.err("fatal: " + msg + "\n\n" + kUsage + "\n");
        return 129;
    };
    static const std::set<std::string> subs = {"reset",  "terms",     "start", "next", "log",
                                               "replay", "skip",      "visualize", "view", "run"};
    if (a.empty()) return usage_die("need a command");
    if (a[0] == "-h" || a[0] == "--help") {
        cc.out += std::string(kUsage) + "\n";
        return 129;
    }
    if (a[0].size() > 1 && a[0][0] == '-') {
        std::string o = a[0][1] == '-' ? a[0].substr(2) : a[0].substr(1, 1);
        b.err(std::string("error: unknown ") + (a[0][1] == '-' ? "option `" : "switch `") + o + "'\n" + kUsage + "\n");
        return 129;
    }
    std::string sub = a[0];
    std::vector<std::string> rest(a.begin() + 1, a.end());
    if (!subs.count(sub)) {
        b.read_terms();
        if (b.check_and_set_terms(sub)) return usage_die("unknown command: '" + sub + "'");
        res = b.state(a);
    } else if (sub == "reset") {
        if (rest.size() > 1) res = b.error("'git bisect reset' requires either no argument or a commit");
        else res = b.reset(rest.empty() ? nullptr : &rest[0]);
    } else if (sub == "terms") {
        if (rest.size() > 1) res = b.error("'git bisect terms' requires 0 or 1 argument");
        else res = b.terms(rest.empty() ? nullptr : &rest[0]);
    } else if (sub == "start") {
        res = b.start(rest);
    } else if (sub == "next") {
        if (!rest.empty()) res = b.error("'git bisect next' requires 0 arguments");
        else {
            b.read_terms();
            res = b.next();
        }
    } else if (sub == "log") {
        res = b.log();
    } else if (sub == "replay") {
        if (rest.size() != 1) res = b.error("no logfile given");
        else res = b.replay(rest[0]);
    } else if (sub == "skip") {
        b.read_terms();
        res = b.skip(rest);
    } else if (sub == "visualize" || sub == "view") {
        b.read_terms();
        res = b.visualize(rest);
    } else if (sub == "run") {
        b.read_terms();
        res = b.run(rest);
    }
    b.flush();
    if (res <= -1000) return -(res + 1000);   // a die(): 128
    return success(res) ? 0 : (-res) & 0xff;
}

}   // namespace oc::nxsh::git
