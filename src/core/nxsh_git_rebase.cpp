// nxsh_git_rebase.cpp — git rebase as git 2.43 runs it: the commits to
// replay go in a todo list in .git/rebase-merge, which a sequencer works
// through, stopping on conflicts, `edit`, `break` and failed `exec`s; -i
// hands the list to the sequence editor first. --continue, --skip, --abort,
// --quit, --edit-todo and --show-current-patch pick up from that state. The
// behavior and every message follow git's output; none of git's code is used.
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "nxsh_cmd.hpp"
#include "nxsh_git.hpp"
#include "nxsh_git_internal.hpp"
#include "util.hpp"
#include "vfs.hpp"

#pragma GCC diagnostic ignored "-Wmissing-field-initializers"

namespace oc::nxsh::git {

namespace {

bool starts(const std::string& s, const char* p) { return s.compare(0, strlen(p), p) == 0; }

// ── the todo list ──

enum Cmd { C_PICK, C_REVERT, C_EDIT, C_REWORD, C_FIXUP, C_SQUASH, C_EXEC, C_BREAK, C_LABEL, C_RESET, C_MERGE,
           C_UPDATE_REF, C_NOOP, C_DROP, C_COMMENT, C_INVALID };

struct CmdName {
    char nick;
    const char* name;
};
const CmdName kCmds[] = {{'p', "pick"},  {0, "revert"}, {'e', "edit"},  {'r', "reword"}, {'f', "fixup"},
                         {'s', "squash"}, {'x', "exec"}, {'b', "break"}, {'l', "label"},  {'t', "reset"},
                         {'m', "merge"},  {'u', "update-ref"}, {0, "noop"}, {'d', "drop"}};

struct Item {
    Cmd cmd = C_COMMENT;
    git_oid id{};
    bool commit = false;   // has a commit
    std::string arg;       // after the commit (its subject), exec's command; comments: the line
    int fixup_flag = 0;    // fixup -C 1, -c 2
    std::string line;      // as it stands in the file, with its newline
};

bool is_fixup(Cmd c) { return c == C_FIXUP || c == C_SQUASH; }
bool is_noop(Cmd c) { return c >= C_NOOP; }

const char kTodoHelp[] =
    "\n"
    "Commands:\n"
    "p, pick <commit> = use commit\n"
    "r, reword <commit> = use commit, but edit the commit message\n"
    "e, edit <commit> = use commit, but stop for amending\n"
    "s, squash <commit> = use commit, but meld into previous commit\n"
    "f, fixup [-C | -c] <commit> = like \"squash\" but keep only the previous\n"
    "                   commit's log message, unless -C is used, in which case\n"
    "                   keep only this commit's message; -c is same as -C but\n"
    "                   opens the editor\n"
    "x, exec <command> = run command (the rest of the line) using shell\n"
    "b, break = stop here (continue rebase later with 'git rebase --continue')\n"
    "d, drop <commit> = remove commit\n"
    "l, label <label> = label current HEAD with a name\n"
    "t, reset <label> = reset HEAD to a label\n"
    "m, merge [-C <commit> | -c <commit>] <label> [# <oneline>]\n"
    "        create a merge commit using the original merge commit's\n"
    "        message (or the oneline, if no original merge commit was\n"
    "        specified); use -c <commit> to reword the commit message\n"
    "u, update-ref <ref> = track a placeholder for the <ref> to be updated\n"
    "                      to this position in the new commits. The <ref> is\n"
    "                      updated at the end of the rebase\n"
    "\n"
    "These lines can be re-ordered; they are executed from top to bottom.\n";

// Each line behind "# " ("#" for a blank one).
std::string commented(const std::string& text) {
    std::string o;
    size_t at = 0;
    while (at < text.size()) {
        size_t e = text.find('\n', at);
        size_t next = e == std::string::npos ? text.size() : e + 1;
        o += text[at] == '\n' ? "#" : "# ";
        o += text.substr(at, next - at);
        at = next;
    }
    if (!o.empty() && o.back() != '\n') o += "\n";
    return o;
}

int count_commands(const std::vector<Item>& v) {
    int n = 0;
    for (auto& it : v)
        if (it.cmd != C_COMMENT) n++;
    return n;
}

std::string todo_help(int count, const std::string& revs, const std::string& onto) {
    std::string o;
    bool editing = revs.empty();
    if (!editing)
        o += "\n# Rebase " + revs + " onto " + onto + " (" + std::to_string(count) + " command" + (count == 1 ? "" : "s") +
             ")\n";
    o += commented(kTodoHelp);
    o += commented("\nIf you remove a line here THAT COMMIT WILL BE LOST.\n");
    o += commented(editing ? "\nYou are editing the todo file of an ongoing interactive rebase.\n"
                             "To continue rebase after editing, run:\n    git rebase --continue\n\n"
                           : "\nHowever, if you remove everything, the rebase will be aborted.\n\n");
    return o;
}

// git's strbuf_stripspace with comments: no '#' lines, no trailing blanks,
// runs of blank lines squeezed, none at either end.
std::string strip_space(const std::string& s) {
    std::string o;
    int empties = 0;
    size_t at = 0;
    while (at < s.size()) {
        size_t e = s.find('\n', at);
        if (e == std::string::npos) e = s.size();
        std::string l = s.substr(at, e - at);
        at = e + 1;
        if (!l.empty() && l[0] == '#') continue;
        while (!l.empty() && isspace((unsigned char)l.back())) l.pop_back();
        if (l.empty()) {
            empties++;
            continue;
        }
        if (empties && !o.empty()) o += "\n";
        empties = 0;
        o += l + "\n";
    }
    return o;
}

}   // namespace

// ── the state in .git/rebase-merge ──

namespace {

struct Rb {
    Git& g;
    bool quiet = false, verbose = false, signoff = false, cdate = false, ignore_date = false, allow_ff = true;
    bool keep_redundant = false, drop_redundant = false, reschedule_exec = false;
    std::vector<std::string> xopts;   // -X
    std::string strategy;
    std::string action = "rebase";    // GIT_REFLOG_ACTION, or rebase
    std::string reflog_msg;           // "rebase (pick)": the action of the commit being made
    bool have_squash_onto = false;
    git_oid squash_onto{};
    std::string current_fixups;       // "fixup <hex>" lines of the chain being squashed
    int fixup_count = 0;
    std::vector<Item> items;
    size_t cur = 0;
    int done_nr = 0, total_nr = 0;
    std::string sd = "rebase-merge";  // the state's folder: rebase-apply for --apply
    explicit Rb(Git& gi) : g(gi) {}
};

std::string sp(Rb& r, const std::string& f) { return r.sd + "/" + f; }
bool has(Rb& r, const std::string& f) { return vfs::exists(r.g.gitdir + "/" + sp(r, f)); }
std::string rd(Rb& r, const std::string& f) { return r.g.read_git_file(sp(r, f)); }
std::string rd1(Rb& r, const std::string& f) {
    std::string s = rd(r, f);
    size_t nl = s.find('\n');
    return trim(nl == std::string::npos ? s : s.substr(0, nl));
}
void wr(Rb& r, const std::string& f, const std::string& d) { r.g.write_git_file(sp(r, f), d); }
void rm(Rb& r, const std::string& f) {
    if (has(r, f)) r.g.remove_git_file(sp(r, f));
}
void rm_git(Git& g, const char* f) {
    if (vfs::exists(g.gitdir + "/" + f)) {
        g.c.before_write(g.gitdir + "/" + f);
        g.remove_git_file(f);
    }
}

// stderr now, after what is already on stdout (git's order).
void say(Git& g, const std::string& s) {
    std::string e;
    e.swap(g.c.err);
    live_err(g.c, e + s);
}
void flush_err(Git& g) { say(g, ""); }

// git's term_clear_line: spaces over the progress on a dumb terminal.
void clear_line(Rb& r) {
    std::string term = r.g.c.sh->get("TERM");
    if (term.empty() || term == "dumb") {
        long cols = atol(r.g.c.sh->get("COLUMNS").c_str());
        if (cols <= 0) cols = 80;
        say(r.g, "\r" + std::string((size_t)cols, ' ') + "\r");
    } else {
        say(r.g, "\r\033[K");
    }
}

bool lookup(Git& g, const git_oid* id, G<git_commit>& out) { return git_commit_lookup(out.out(), g.repo, id) == 0; }

bool parse_line(Git& g, const std::string& line0, Item& it, std::string& err) {
    size_t b = line0.find_first_not_of(" \t");
    std::string line = b == std::string::npos ? "" : line0.substr(b);
    if (line.empty() || line[0] == '#' || line[0] == '\r') {
        it.cmd = C_COMMENT;
        it.arg = line;
        return true;
    }
    int found = -1;
    size_t p = 0;
    for (int i = 0; i < (int)(sizeof kCmds / sizeof kCmds[0]); i++) {
        size_t n = strlen(kCmds[i].name), q;
        if (line.compare(0, n, kCmds[i].name) == 0) q = n;
        else if (kCmds[i].nick && line[0] == kCmds[i].nick) q = 1;
        else continue;
        if (q < line.size() && line[q] != ' ' && line[q] != '\t' && line[q] != '\r') continue;
        found = i;
        p = q;
        break;
    }
    if (found < 0) {
        err = "invalid command '" + line.substr(0, line.find_first_of(" \t\r\n")) + "'";
        return false;
    }
    it.cmd = (Cmd)found;
    size_t pad = line.find_first_not_of(" \t", p);
    if (pad == std::string::npos) pad = line.size();
    std::string rest = line.substr(pad);
    if (it.cmd == C_NOOP || it.cmd == C_BREAK) {
        if (!rest.empty()) {
            err = std::string(kCmds[found].name) + " does not accept arguments: '" + rest + "'";
            return false;
        }
        it.arg.clear();
        return true;
    }
    if (pad == p) {
        err = std::string("missing arguments for ") + kCmds[found].name;
        return false;
    }
    if (it.cmd == C_MERGE && (starts(rest, "-C") || starts(rest, "-c")) && rest.size() > 2 &&
        (rest[2] == ' ' || rest[2] == '\t')) {
        // merge -C <commit> <label>...: the commit whose message (and author) the merge gets.
        it.fixup_flag = rest[1] == 'C' ? 1 : 2;
        size_t q = rest.find_first_not_of(" \t", 2);
        if (q == std::string::npos) {
            err = "missing arguments for merge";
            return false;
        }
        size_t eon = rest.find_first_of(" \t", q);
        std::string name = rest.substr(q, eon == std::string::npos ? std::string::npos : eon - q);
        git_object* o = g.rev(name, GIT_OBJECT_COMMIT);
        if (!o) {
            err = "could not parse '" + name + "'";
            return false;
        }
        git_oid_cpy(&it.id, git_object_id(o));
        git_object_free(o);
        it.commit = true;
        size_t a = eon == std::string::npos ? std::string::npos : rest.find_first_not_of(" \t", eon);
        it.arg = a == std::string::npos ? "" : rest.substr(a);
        return true;
    }
    if (it.cmd == C_LABEL || it.cmd == C_UPDATE_REF) {
        // '#' can't be a label: merge lines use it before the subject.
        std::string ref = it.cmd == C_LABEL ? "refs/rewritten/" + rest : rest;
        int valid = 0;
        git_reference_name_is_valid(&valid, ref.c_str());
        if (it.cmd == C_UPDATE_REF && !starts(rest, "refs/")) {
            err = "update-ref requires a fully qualified refname e.g. refs/heads/" + rest;
            return false;
        }
        if (!valid || rest == "#") {
            err = "'" + rest + "' is not a valid " + (it.cmd == C_LABEL ? "label" : "refname");
            return false;
        }
    }
    if (it.cmd == C_EXEC || it.cmd == C_LABEL || it.cmd == C_RESET || it.cmd == C_UPDATE_REF || it.cmd == C_MERGE) {
        it.arg = rest;
        return true;
    }
    if (it.cmd == C_FIXUP && (starts(rest, "-C") || starts(rest, "-c"))) {
        it.fixup_flag = rest[1] == 'C' ? 1 : 2;
        rest = rest.substr(2);
        size_t q = rest.find_first_not_of(" \t");
        rest = q == std::string::npos ? "" : rest.substr(q);
    }
    size_t eon = rest.find_first_of(" \t\n");
    std::string name = rest.substr(0, eon);
    git_object* o = g.rev(name, GIT_OBJECT_COMMIT);
    if (!o) {
        err = "could not parse '" + name + "'";
        return false;
    }
    git_oid_cpy(&it.id, git_object_id(o));
    git_object_free(o);
    it.commit = true;
    size_t q = eon == std::string::npos ? std::string::npos : rest.find_first_not_of(" \t", eon);
    it.arg = q == std::string::npos ? "" : rest.substr(q);
    return true;
}

// A todo list; false (git's errors buffered) when a line is wrong.
bool parse_todo(Rb& r, const std::string& buf, std::vector<Item>& out) {
    out.clear();
    bool ok = true;
    bool fixup_okay = has(r, "done");
    size_t at = 0;
    int lineno = 0;
    while (at < buf.size()) {
        lineno++;
        size_t e = buf.find('\n', at);
        size_t next = e == std::string::npos ? buf.size() : e + 1;
        if (e == std::string::npos) e = buf.size();
        std::string line = buf.substr(at, e - at);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        Item it;
        it.line = buf.substr(at, next - at);
        std::string err;
        if (!parse_line(r.g, line, it, err)) {
            r.g.c.err += "error: " + err + "\n";
            r.g.c.err += "error: invalid line " + std::to_string(lineno) + ": " + line + "\n";
            it.cmd = C_INVALID;
            it.commit = false;
            it.arg = line;
            ok = false;
        }
        if (fixup_okay) {
        } else if (is_fixup(it.cmd)) {
            r.g.c.err += std::string("error: cannot '") + kCmds[it.cmd].name + "' without a previous commit\n";
            ok = false;
        } else if (!is_noop(it.cmd)) {
            fixup_okay = true;
        }
        out.push_back(it);
        at = next;
    }
    return ok;
}

std::string item_text(Git& g, const Item& it, bool shorten) {
    if (it.cmd >= C_COMMENT) return it.arg + "\n";
    std::string s = kCmds[it.cmd].name;
    if (it.commit) {
        if ((it.cmd == C_FIXUP || it.cmd == C_MERGE) && it.fixup_flag) s += it.fixup_flag == 2 ? " -c" : " -C";
        s += " " + (shorten ? g.abbrev(&it.id) : g.hex(&it.id));
    }
    if (!it.arg.empty()) s += " " + it.arg;
    return s + "\n";
}

std::string todo_text(Git& g, const std::vector<Item>& v, size_t from, bool shorten) {
    std::string s;
    for (size_t i = from; i < v.size(); i++) s += item_text(g, v[i], shorten);
    return s;
}

// The list again from its own text, so that each line is as written.
void relines(Rb& r, std::vector<Item>& v) {
    for (auto& it : v) it.line = item_text(r.g, it, false);
}

// "rebase-merge/git-rebase-todo" without the command being run, which goes
// to "done" (unless it is being rescheduled).
void save_todo(Rb& r, bool reschedule) {
    size_t next = reschedule ? r.cur : r.cur + 1;
    std::string t;
    for (size_t i = next; i < r.items.size(); i++) t += r.items[i].line;
    wr(r, "git-rebase-todo", t);
    if (!reschedule && next > 0) wr(r, "done", rd(r, "done") + r.items[next - 1].line);
}

void read_opts(Rb& r) {
    r.verbose = has(r, "verbose");
    r.quiet = has(r, "quiet");
    if (has(r, "signoff")) r.signoff = true, r.allow_ff = false;
    if (has(r, "cdate_is_adate")) r.cdate = true, r.allow_ff = false;
    if (has(r, "ignore_date")) r.ignore_date = true, r.allow_ff = false;
    r.reschedule_exec = has(r, "reschedule-failed-exec");
    r.drop_redundant = has(r, "drop_redundant_commits");
    r.keep_redundant = has(r, "keep_redundant_commits");
    r.strategy = rd1(r, "strategy");
    r.xopts.clear();
    for (auto& w : split(trim(rd(r, "strategy_opts")), ' ', false))
        if (starts(w, "--")) r.xopts.push_back(w.substr(2));
    r.current_fixups = has(r, "current-fixups") ? rd(r, "current-fixups") : "";
    while (!r.current_fixups.empty() && r.current_fixups.back() == '\n') r.current_fixups.pop_back();
    r.fixup_count = r.current_fixups.empty() ? 0 : (int)std::count(r.current_fixups.begin(), r.current_fixups.end(), '\n') + 1;
    std::string so = rd1(r, "squash-onto");
    r.have_squash_onto = !so.empty() && git_oid_fromstr(&r.squash_onto, so.c_str()) == 0;
}

void write_opts(Rb& r, const std::string& head_name, const git_oid* onto, const git_oid* orig) {
    wr(r, "head-name", head_name + "\n");
    wr(r, "onto", r.g.hex(onto) + "\n");
    wr(r, "orig-head", r.g.hex(orig) + "\n");
    if (r.quiet) wr(r, "quiet", "");
    if (r.verbose) wr(r, "verbose", "");
    if (!r.strategy.empty()) wr(r, "strategy", r.strategy + "\n");
    if (!r.xopts.empty()) {
        std::string s;
        for (auto& x : r.xopts) s += " --" + x;
        wr(r, "strategy_opts", s + "\n");
    }
    if (r.signoff) wr(r, "signoff", "--signoff\n");
    if (r.drop_redundant) wr(r, "drop_redundant_commits", "");
    if (r.keep_redundant) wr(r, "keep_redundant_commits", "");
    if (r.cdate) wr(r, "cdate_is_adate", "");
    if (r.ignore_date) wr(r, "ignore_date", "");
    wr(r, r.reschedule_exec ? "reschedule-failed-exec" : "no-reschedule-failed-exec", "");
}

void remove_state(Git& g) {
    // The labels of a --rebase-merges todo list go with it.
    for (auto& name : split(g.read_git_file("rebase-merge/refs-to-delete"), '\n', false)) {
        G<git_reference> ref;
        if (!name.empty() && git_reference_lookup(ref.out(), g.repo, name.c_str()) == 0) {
            g.c.before_write(g.gitdir + "/" + name);
            git_reference_delete(ref.get());
        }
    }
    if (vfs::exists(g.gitdir + "/rebase-merge")) vfs::remove_tree(g.gitdir + "/rebase-merge");
    // git rebase --apply's (not a git am's).
    if (vfs::exists(g.gitdir + "/rebase-apply/rebasing")) {
        std::string d = g.gitdir + "/rebase-apply";
        std::vector<vfs::Entry> es;
        if (vfs::list_dir(d, es))
            for (auto& e : es) {
                g.c.before_write(d + "/" + e.name);
                vfs::remove_file(d + "/" + e.name);
            }
        vfs::remove_tree(d);
    }
}

std::string reflog_message(Rb& r, const std::string& sub, const std::string& rest = "") {
    std::string s = r.action;
    if (!sub.empty()) s += " (" + sub + ")";
    if (!rest.empty()) s += ": " + rest;
    return s;
}

// HEAD at a commit, detached, with a reflog message.
bool detach_head(Git& g, const git_oid* id, const std::string& msg) {
    G<git_reference> out;
    g.c.before_write(g.gitdir + "/HEAD");
    return git_reference_create(out.out(), g.repo, "HEAD", id, 1, msg.c_str()) == 0;
}

void write_rebase_head(Git& g, const git_oid* id) {
    G<git_reference> out;
    git_reference_create(out.out(), g.repo, "REBASE_HEAD", id, 1, nullptr);
}

void delete_ref(Git& g, const char* name) {
    G<git_reference> ref;
    if (git_reference_lookup(ref.out(), g.repo, name) == 0) git_reference_delete(ref.get());
}

// ── autostash ──

// git stash create + reset --hard: "Created autostash: 6cb3bef".
bool create_autostash(Rb& r, git_oid& out) {
    Git& g = r.g;
    G<git_signature> who;
    if (!g.signature(true, who)) return false;
    g.c.before_write(g.gitdir + "/index");
    git_stash_save_options o = GIT_STASH_SAVE_OPTIONS_INIT;
    o.stasher = who.get();
    o.message = "autostash";
    int rc = git_stash_save_with_opts(&out, g.repo, &o);
    g.rethrow();
    if (rc == GIT_ENOTFOUND) return false;   // nothing to stash
    if (rc < 0) {
        g.gfail("Cannot autostash");
        return false;
    }
    git_stash_drop(g.repo, 0);   // "create": not kept in refs/stash
    g.c.out += "Created autostash: " + g.abbrev(&out) + "\n";
    return true;
}

// Puts the autostash back: "Applied autostash.", or keeps it in the stash.
void apply_autostash(Git& g, const std::string& hexid, bool attempt = true) {
    if (hexid.empty()) return;
    git_oid id;
    if (git_oid_fromstr(&id, hexid.c_str()) < 0) return;
    g.c.before_write(g.commondir + "/refs/stash");
    git_reference_ensure_log(g.repo, "refs/stash");
    G<git_reference> ref;
    if (git_reference_create(ref.out(), g.repo, "refs/stash", &id, 1, "autostash") < 0) {
        g.error("cannot store " + hexid);
        flush_err(g);
        return;
    }
    bool ok = false;
    if (attempt) {
        git_stash_apply_options o = GIT_STASH_APPLY_OPTIONS_INIT;
        o.checkout_options.checkout_strategy = GIT_CHECKOUT_SAFE | GIT_CHECKOUT_ALLOW_CONFLICTS;
        CoCtx x{&g};
        co_setup(o.checkout_options, x);
        g.c.before_write(g.gitdir + "/index");
        int rc = git_stash_apply(g.repo, 0, &o);
        g.rethrow();
        G<git_index> idx;
        git_repository_index(idx.out(), g.repo);
        ok = rc == 0 && !(idx && git_index_has_conflicts(idx.get()));
        if (ok) git_stash_drop(g.repo, 0);
    }
    if (ok)
        say(g, "Applied autostash.\n");
    else
        say(g, std::string(attempt ? "Applying autostash resulted in conflicts."
                                   : "Autostash exists; creating a new stash entry.") +
                   "\nYour changes are safe in the stash.\nYou can run \"git stash pop\" or \"git stash drop\" at any time.\n");
}

void apply_state_autostash(Rb& r) { apply_autostash(r.g, rd1(r, "autostash")); }

// ── the work tree ──

bool index_tree(Git& g, git_oid& tree) {
    G<git_index> idx;
    if (git_repository_index(idx.out(), g.repo) < 0) return false;
    if (git_index_has_conflicts(idx.get())) return false;
    return git_index_write_tree(&tree, idx.get()) == 0;
}

bool has_unmerged(Git& g) {
    G<git_index> idx;
    return git_repository_index(idx.out(), g.repo) == 0 && git_index_has_conflicts(idx.get());
}

// Changes in the index (against HEAD) or the work tree (against the index).
void dirty(Git& g, bool& unstaged, bool& staged) {
    unstaged = staged = false;
    git_status_options o = GIT_STATUS_OPTIONS_INIT;
    o.show = GIT_STATUS_SHOW_INDEX_AND_WORKDIR;
    o.flags = GIT_STATUS_OPT_EXCLUDE_SUBMODULES;
    G<git_status_list> list;
    if (git_status_list_new(list.out(), g.repo, &o) < 0) return;
    for (size_t i = 0, n = git_status_list_entrycount(list.get()); i < n; i++) {
        unsigned s = git_status_byindex(list.get(), i)->status;
        if (s & GIT_STATUS_CONFLICTED) unstaged = true;
        if (s & (GIT_STATUS_WT_MODIFIED | GIT_STATUS_WT_DELETED | GIT_STATUS_WT_TYPECHANGE | GIT_STATUS_WT_RENAMED))
            unstaged = true;
        if (s & (GIT_STATUS_INDEX_NEW | GIT_STATUS_INDEX_MODIFIED | GIT_STATUS_INDEX_DELETED | GIT_STATUS_INDEX_RENAMED |
                 GIT_STATUS_INDEX_TYPECHANGE))
            staged = true;
    }
}

// git's require_clean_work_tree("rebase").
bool require_clean(Git& g, bool hint) {
    bool unstaged, staged;
    dirty(g, unstaged, staged);
    if (unstaged) g.c.err += "error: cannot rebase: You have unstaged changes.\n";
    if (staged)
        g.c.err += unstaged ? "error: additionally, your index contains uncommitted changes.\n"
                            : "error: cannot rebase: Your index contains uncommitted changes.\n";
    if ((unstaged || staged) && hint) g.c.err += "error: Please commit or stash them.\n";
    return !unstaged && !staged;
}

bool index_differs_from_head(Git& g, bool unborn) {
    git_oid t;
    G<git_index> idx;
    if (git_repository_index(idx.out(), g.repo) < 0) return true;
    if (git_index_has_conflicts(idx.get())) return true;
    if (git_index_write_tree(&t, idx.get()) < 0) return true;
    if (unborn) return git_index_entrycount(idx.get()) != 0;
    G<git_commit> h;
    if (!g.head_commit(h)) return true;
    return !git_oid_equal(&t, git_commit_tree_id(h.get()));
}

// The work tree and index to a commit (git's reset --hard, or a checkout
// that keeps local changes); false with git's refusal printed.
bool reset_to(Git& g, const git_oid* id, bool hard) {
    G<git_commit> cm;
    if (!lookup(g, id, cm)) return false;
    if (!hard) return checkout_to(g, (git_object*)cm.get(), false, "checkout");
    git_checkout_options co = GIT_CHECKOUT_OPTIONS_INIT;
    co.checkout_strategy = GIT_CHECKOUT_FORCE;
    CoCtx x{&g};
    co_setup(co, x);
    g.c.before_write(g.gitdir + "/index");
    G<git_tree> t;
    git_commit_tree(t.out(), cm.get());
    G<git_index> idx;
    git_repository_index(idx.out(), g.repo);
    if (git_index_read_tree(idx.get(), t.get()) < 0 || git_index_write(idx.get()) < 0) return false;
    int rc = git_checkout_tree(g.repo, (git_object*)cm.get(), &co);
    g.rethrow();
    return rc == 0;
}

std::string tree_refusal(Git& g, std::vector<std::string> conflicts, const std::string& verb) {
    G<git_index> idx;
    git_repository_index(idx.out(), g.repo);
    std::vector<std::string> tracked, untracked;
    std::sort(conflicts.begin(), conflicts.end());
    conflicts.erase(std::unique(conflicts.begin(), conflicts.end()), conflicts.end());
    for (auto& p : conflicts) {
        if (idx && git_index_get_bypath(idx.get(), p.c_str(), 0)) tracked.push_back(p);
        else untracked.push_back(p);
    }
    std::string o;
    if (!tracked.empty()) {
        o += "error: Your local changes to the following files would be overwritten by " + verb + ":\n";
        for (auto& p : tracked) o += "\t" + g.quote(g.rel(p)) + "\n";
        o += "Please commit your changes or stash them before you " + verb + ".\n";
    }
    if (!untracked.empty()) {
        o += "error: The following untracked working tree files would be overwritten by " + verb + ":\n";
        for (auto& p : untracked) o += "\t" + g.quote(g.rel(p)) + "\n";
        o += "Please move or remove them before you " + verb + ".\n";
    }
    return o + "Aborting\n";
}

// ── commits ──

std::string q_shell(const std::string& s) {
    std::string o = "'";
    for (char ch : s) o += ch == '\'' ? std::string("'\\''") : std::string(1, ch);
    return o + "'";
}

void write_author_script(Rb& r, const git_signature* a) {
    int off = a->when.offset;
    char tz[16];
    snprintf(tz, sizeof tz, "%c%02d%02d", off < 0 ? '-' : '+', abs(off) / 60, abs(off) % 60);
    wr(r, "author-script", "GIT_AUTHOR_NAME=" + q_shell(a->name) + "\nGIT_AUTHOR_EMAIL=" + q_shell(a->email) +
                               "\nGIT_AUTHOR_DATE=" + q_shell("@" + std::to_string((long long)a->when.time) + " " + tz) + "\n");
}
void write_author_script(Rb& r, git_commit* cm) { write_author_script(r, git_commit_author(cm)); }

bool read_author_script(Rb& r, std::map<std::string, std::string>& env) {
    if (!has(r, "author-script")) return false;
    for (auto& l : split(rd(r, "author-script"), '\n', false)) {
        size_t eq = l.find('=');
        if (eq == std::string::npos) return false;
        std::string v = l.substr(eq + 1), o;
        // 'a'\''b'
        for (size_t i = 0; i < v.size(); i++) {
            if (v[i] == '\'') {
                size_t e = v.find('\'', i + 1);
                if (e == std::string::npos) return false;
                o += v.substr(i + 1, e - i - 1);
                i = e;
            } else if (v[i] == '\\' && i + 1 < v.size()) {
                o += v[++i];
            } else {
                o += v[i];
            }
        }
        env[l.substr(0, eq)] = o;
    }
    return env.count("GIT_AUTHOR_NAME") && env.count("GIT_AUTHOR_EMAIL") && env.count("GIT_AUTHOR_DATE");
}

// Shell variables for one git command, put back afterwards.
struct EnvScope {
    Git& g;
    std::vector<std::pair<std::string, std::pair<bool, std::string>>> saved;
    explicit EnvScope(Git& gi) : g(gi) {}
    void set(const std::string& k, const std::string& v) {
        saved.push_back({k, {g.c.sh->isset(k), g.c.sh->get(k)}});
        g.c.sh->setvar(k, v);
    }
    ~EnvScope() {
        for (auto it = saved.rbegin(); it != saved.rend(); ++it) {
            if (it->second.first) g.c.sh->setvar(it->first, it->second.second);
            else g.c.sh->unsetvar(it->first);
        }
    }
};

enum { F_EDIT = 1, F_AMEND = 2, F_ALLOW_EMPTY = 4, F_VERIFY = 8, F_CLEANUP = 16, F_VERBATIM = 32, F_ROOT = 64,
       F_SHOW_DATE = 128 };

const char kStagedAdvice[] =
    "error: you have staged changes in your working tree\n"
    "If these changes are meant to be squashed into the previous commit, run:\n\n"
    "  git commit --amend \n\n"
    "If they are meant to go into a new commit, run:\n\n"
    "  git commit \n\n"
    "In both cases, once you're done, continue with:\n\n"
    "  git rebase --continue\n\n";

// `git commit`, as the sequencer runs it (with the author of the commit
// being replayed); silent on success unless the message is edited.
int run_git_commit(Rb& r, const std::string& msg_file, unsigned flags) {
    Git& g = r.g;
    EnvScope env(g);
    std::map<std::string, std::string> au;
    if ((r.cdate && !r.ignore_date) || !(msg_file.empty() && (flags & F_AMEND))) {
        if (!read_author_script(r, au)) {
            say(g, kStagedAdvice);
            return -1;
        }
        for (auto& kv : au) env.set(kv.first, kv.second);
    }
    env.set("GIT_REFLOG_ACTION", r.reflog_msg);
    if (r.cdate) env.set("GIT_COMMITTER_DATE", r.ignore_date ? "" : au["GIT_AUTHOR_DATE"]);
    if (r.ignore_date) env.set("GIT_AUTHOR_DATE", "");
    std::vector<std::string> a;
    if (!(flags & F_VERIFY)) a.push_back("-n");
    if (flags & F_AMEND) a.push_back("--amend");
    a.push_back("--no-gpg-sign");
    if (!msg_file.empty()) a.insert(a.end(), {"-F", msg_file});
    else if (!(flags & F_EDIT)) a.insert(a.end(), {"-C", "HEAD"});
    if (flags & F_CLEANUP) a.push_back("--cleanup=strip");
    if (flags & F_VERBATIM) a.push_back("--cleanup=verbatim");
    if (flags & F_EDIT) a.push_back("-e");
    else if (!(flags & F_CLEANUP) && !r.signoff) a.push_back("--cleanup=verbatim");
    if (flags & F_ALLOW_EMPTY) a.push_back("--allow-empty");
    if ((flags & F_SHOW_DATE) && !au["GIT_AUTHOR_DATE"].empty()) a.push_back("--date=" + au["GIT_AUTHOR_DATE"]);
    if (!(flags & F_EDIT)) a.push_back("--allow-empty-message");
    size_t out0 = g.c.out.size(), err0 = g.c.err.size();
    int rc = g.cmd_commit(a);
    if (rc == 0 && !(flags & F_EDIT)) {
        g.c.out.resize(std::min(out0, g.c.out.size()));
        g.c.err.resize(std::min(err0, g.c.err.size()));
    }
    flush_err(g);
    return rc;
}

// The sequencer's own commit of a replayed change: 1 when it would be empty
// and that is not allowed (git commit then says why).
int try_to_commit(Rb& r, std::string msg, unsigned flags, git_commit* src) {
    Git& g = r.g;
    G<git_commit> head;
    bool born = g.head_commit(head);
    std::vector<G<git_commit>> parents;
    const git_signature* orig_author = src ? git_commit_author(src) : nullptr;
    if (flags & F_AMEND) {
        if (!born) return -1;
        for (unsigned i = 0; i < git_commit_parentcount(head.get()); i++) {
            G<git_commit> p;
            if (git_commit_parent(p.out(), head.get(), i) == 0) parents.push_back(std::move(p));
        }
        orig_author = git_commit_author(head.get());
        if (msg.empty()) msg = git_commit_message(head.get());
    } else if (born && !(flags & F_ROOT)) {
        G<git_commit> h;
        git_commit_lookup(h.out(), g.repo, git_commit_id(head.get()));
        parents.push_back(std::move(h));
    }
    git_oid tree_id;
    if (!index_tree(g, tree_id)) return g.error("git write-tree failed to write a tree");
    if (!(flags & F_ALLOW_EMPTY)) {
        const git_oid* first = nullptr;
        if (flags & F_AMEND) first = parents.empty() ? nullptr : git_commit_tree_id(parents[0].get());
        else if (born && !(flags & F_ROOT)) first = git_commit_tree_id(head.get());
        git_oid empty;
        git_oid_fromstr(&empty, "4b825dc642cb6eb9a060e54bf8d69288fbee4904");
        if (git_oid_equal(first ? first : &empty, &tree_id)) return 1;
    }
    if (flags & F_CLEANUP) msg = clean_message(msg, true);
    else if (!(flags & F_VERBATIM) && r.signoff) msg = clean_message(msg, false);
    if ((flags & F_EDIT) && trim(clean_message(msg, true)).empty()) return 1;
    G<git_signature> author, committer, base;
    if (!g.signature(true, base)) return -1;
    if (!orig_author) {
        if (!g.signature(false, author)) return -1;
    } else if (r.ignore_date) {
        // --ignore-date: now, as the clock says (not GIT_AUTHOR_DATE).
        git_signature_now(author.out(), orig_author->name, orig_author->email);
    } else {
        git_signature_dup(author.out(), orig_author);
    }
    if (r.cdate)
        git_signature_new(committer.out(), base->name, base->email, author->when.time, author->when.offset);
    else
        committer = std::move(base);
    G<git_tree> tree;
    git_tree_lookup(tree.out(), g.repo, &tree_id);
    std::vector<const git_commit*> pp;
    for (auto& p : parents) pp.push_back(p.get());
    git_oid id;
    if (git_commit_create(&id, g.repo, nullptr, author.get(), committer.get(), nullptr, msg.c_str(), tree.get(), pp.size(),
                          pp.data()) < 0)
        return g.error("failed to write commit object");
    if (!move_head(g, &id, r.reflog_msg + ": " + first_line(msg))) return g.error("could not update HEAD");
    return 0;
}

int do_commit(Rb& r, const std::string& msg_file, unsigned flags, git_commit* src) {
    Git& g = r.g;
    int res = 1;
    if (!(flags & F_EDIT) && !(flags & F_VERIFY)) {
        std::string msg;
        if (!msg_file.empty()) msg = g.read_git_file(msg_file.substr(g.gitdir.size() + 1));
        res = try_to_commit(r, msg, flags, src);
        if (res == 0) {
            delete_ref(g, "CHERRY_PICK_HEAD");
            rm_git(g, "MERGE_MSG");
            return 0;
        }
    }
    if (res == 1) {
        if (src) write_rebase_head(g, git_commit_id(src));
        return run_git_commit(r, msg_file, flags & ~F_ROOT);
    }
    return res;
}

// "Auto-merging x", the CONFLICT lines and the conflicted index of a pick,
// done by libgit2's cherry-pick: 0 clean, 1 conflicts, -1 refused.
int do_merge(Rb& r, git_commit* cm, git_commit* parent, const std::string& label, std::string& msgbuf) {
    Git& g = r.g;
    G<git_commit> head;
    g.head_commit(head);
    git_merge_options mo = GIT_MERGE_OPTIONS_INIT;
    for (auto& x : r.xopts) {
        if (x == "ours") mo.file_favor = GIT_MERGE_FILE_FAVOR_OURS;
        else if (x == "theirs") mo.file_favor = GIT_MERGE_FILE_FAVOR_THEIRS;
        else if (x == "ignore-all-space") mo.file_flags |= GIT_MERGE_FILE_IGNORE_WHITESPACE;
        else if (x == "ignore-space-change") mo.file_flags |= GIT_MERGE_FILE_IGNORE_WHITESPACE_CHANGE;
        else if (x == "ignore-space-at-eol") mo.file_flags |= GIT_MERGE_FILE_IGNORE_WHITESPACE_EOL;
        else if (x == "patience") mo.file_flags |= GIT_MERGE_FILE_DIFF_PATIENCE;
        else if (x == "diff-algorithm=minimal") mo.file_flags |= GIT_MERGE_FILE_DIFF_MINIMAL;
    }
    git_checkout_options co = GIT_CHECKOUT_OPTIONS_INIT;
    co.checkout_strategy = GIT_CHECKOUT_SAFE | GIT_CHECKOUT_ALLOW_CONFLICTS;
    co.our_label = "HEAD";
    co.their_label = label.c_str();
    CoCtx x{&g};
    co_setup(co, x);
    g.c.before_write(g.gitdir + "/index");
    git_cherrypick_options po = GIT_CHERRYPICK_OPTIONS_INIT;
    po.merge_opts = mo;
    po.checkout_opts = co;
    int rc = git_cherrypick(g.repo, cm, &po);
    g.rethrow();
    delete_ref(g, "CHERRY_PICK_HEAD");
    if (rc < 0) {
        g.finish_merge_state();
        if (!x.conflicts.empty()) g.c.err += tree_refusal(g, x.conflicts, "merge");
        else g.c.err += "error: " + g.lasterr() + "\n";
        return -1;
    }
    G<git_index> idx;
    git_repository_index(idx.out(), g.repo);
    if (!idx || !git_index_has_conflicts(idx.get())) return 0;
    // Only when it did not merge cleanly does a rebase show the merge.
    g.c.out += merge_report(g, parent ? git_commit_id(parent) : nullptr, head ? git_commit_id(head.get()) : nullptr,
                            git_commit_id(cm), label);
    msgbuf += "\n# Conflicts:\n";
    std::set<std::string> seen;
    for (size_t i = 0; i < git_index_entrycount(idx.get()); i++) {
        const git_index_entry* e = git_index_get_byindex(idx.get(), i);
        if (GIT_INDEX_ENTRY_STAGE(e) && seen.insert(e->path).second) msgbuf += std::string("#\t") + e->path + "\n";
    }
    return 1;
}

// The patch, message and stopped-sha of a commit the rebase stopped at.
void make_patch(Rb& r, git_commit* cm) {
    Git& g = r.g;
    wr(r, "stopped-sha", g.hex(git_commit_id(cm)) + "\n");
    write_rebase_head(g, git_commit_id(cm));
    G<git_tree> t, pt;
    git_commit_tree(t.out(), cm);
    G<git_commit> p;
    if (git_commit_parentcount(cm) && git_commit_parent(p.out(), cm, 0) == 0) git_commit_tree(pt.out(), p.get());
    LogOpts lo;
    lo.patch = true;
    G<git_diff> d(g.diff_trees(pt.get(), t.get(), lo, true));
    bool color = g.color;
    g.color = false;
    wr(r, "patch", d ? g.patch_text(d.get()) : "");
    g.color = color;
    if (!has(r, "message")) {
        wr(r, "message", std::string(git_commit_message(cm)) + "\n");   // git adds a newline
    }
}

// Which commit became which, for the post-rewrite bookkeeping: a commit
// waits in rewritten-pending while a fixup/squash chain goes on.
void flush_rewritten_pending(Rb& r) {
    std::string p = rd(r, "rewritten-pending");
    G<git_commit> h;
    if (p.empty() || !r.g.head_commit(h)) return;
    std::string head = r.g.hex(git_commit_id(h.get())), list;
    for (auto& l : split(p, '\n', false))
        if (!l.empty()) list += l + " " + head + "\n";
    wr(r, "rewritten-list", rd(r, "rewritten-list") + list);
    rm(r, "rewritten-pending");
}

void record_in_rewritten(Rb& r, const git_oid* id, int next) {
    wr(r, "rewritten-pending", rd(r, "rewritten-pending") + r.g.hex(id) + "\n");
    if (next < 0 || !is_fixup((Cmd)next)) flush_rewritten_pending(r);
}

int peek_cmd(Rb& r, size_t off) { return r.cur + off < r.items.size() ? (int)r.items[r.cur + off].cmd : -1; }

void intend_to_amend(Rb& r) {
    G<git_commit> h;
    if (r.g.head_commit(h)) wr(r, "amend", r.g.hex(git_commit_id(h.get())) + "\n");
}

int error_with_patch(Rb& r, git_commit* cm, const std::string& subject, int exit_code, bool to_amend) {
    if (cm) make_patch(r, cm);
    else wr(r, "message", r.g.read_git_file("MERGE_MSG"));
    if (to_amend) {
        intend_to_amend(r);
        say(r.g, "You can amend the commit now, with\n\n  git commit --amend \n\n"
                 "Once you are satisfied with your changes, run\n\n  git rebase --continue\n");
    } else if (exit_code) {
        // A merge with no commit: the todo line is all there is to name it.
        say(r.g, cm ? "Could not apply " + r.g.abbrev(git_commit_id(cm)) + "... " + subject + "\n" : "Could not merge " + subject + "\n");
    }
    return exit_code;
}

int error_failed_squash(Rb& r, git_commit* cm, const std::string& subject) {
    // The chain's message so far is what --continue commits.
    wr(r, "message", rd(r, "message-squash"));
    rm_git(r.g, "MERGE_MSG");
    r.g.write_git_file("MERGE_MSG", rd(r, "message"));
    return error_with_patch(r, cm, subject, 1, false);
}

// The message of a squash/fixup chain: every commit's, the fixups' commented.
bool update_squash_messages(Rb& r, Cmd cmd, git_commit* cm, int flag) {
    Git& g = r.g;
    std::string buf;
    bool fixup_flag = cmd == C_FIXUP && flag != 0;
    auto nth = [](int n) {
        return n == 1 ? std::string("1st") : n == 2 ? "2nd" : n == 3 ? "3rd" : std::to_string(n) + "th";
    };
    (void)nth;
    if (r.fixup_count > 0) {
        buf = rd(r, "message-squash");
        size_t eol = buf.empty() || buf[0] != '#' ? 0 : buf.find('\n');
        if (eol == std::string::npos) eol = buf.size();
        buf = "# This is a combination of " + std::to_string(r.fixup_count + 2) + " commits." + buf.substr(eol);
    } else {
        G<git_commit> head;
        if (!g.head_commit(head)) {
            g.error("need a HEAD to fixup");
            return false;
        }
        std::string body = git_commit_message(head.get());
        if (cmd == C_FIXUP && !flag) wr(r, "message-fixup", body);
        buf = "# This is a combination of 2 commits.\n# ";
        buf += fixup_flag ? "The 1st commit message will be skipped:" : "This is the 1st commit message:";
        buf += "\n\n";
        buf += fixup_flag ? commented(body) : body;
    }
    std::string body = git_commit_message(cm);
    if (cmd == C_SQUASH || fixup_flag) {
        rm(r, "message-fixup");
        // The subject of a "squash!"/"fixup!" commit melded after a squash
        // (or any "amend!") goes in commented out.
        bool seen_squash = starts(r.current_fixups, "squash") || r.current_fixups.find("\nsquash") != std::string::npos;
        size_t sub_len = 0;
        if (starts(body, "amend!") ||
            ((cmd == C_SQUASH || seen_squash) && (starts(body, "squash!") || starts(body, "fixup!")))) {
            size_t p = 0;
            while (p < body.size()) {
                size_t e = body.find('\n', p);
                std::string l = body.substr(p, e == std::string::npos ? std::string::npos : e - p);
                if (trim(l).empty()) break;
                p = e == std::string::npos ? body.size() : e + 1;
            }
            sub_len = p;
        }
        buf += "\n# This is the commit message #" + std::to_string(++r.fixup_count + 1) + ":\n\n" +
               commented(body.substr(0, sub_len)) + body.substr(sub_len);
    } else {
        buf += "\n# The commit message #" + std::to_string(++r.fixup_count + 1) + " will be skipped:\n\n" + commented(body);
    }
    wr(r, "message-squash", buf);
    r.current_fixups += (r.current_fixups.empty() ? "" : "\n") + std::string(kCmds[cmd].name) + " " + g.hex(git_commit_id(cm));
    wr(r, "current-fixups", r.current_fixups);
    return true;
}

void drop_fixup_state(Rb& r) {
    rm(r, "message-fixup");
    rm(r, "message-squash");
    rm(r, "current-fixups");
    r.current_fixups.clear();
    r.fixup_count = 0;
}

bool is_final_fixup(Rb& r) {
    size_t i = r.cur;
    if (!is_fixup(r.items[i].cmd)) return false;
    while (++i < r.items.size())
        if (is_fixup(r.items[i].cmd)) return false;
        else if (!is_noop(r.items[i].cmd)) break;
    return true;
}

bool commit_is_empty(git_commit* cm) {
    G<git_commit> p;
    if (git_commit_parentcount(cm) == 0) {
        G<git_tree> t;
        git_commit_tree(t.out(), cm);
        return git_tree_entrycount(t.get()) == 0;
    }
    if (git_commit_parent(p.out(), cm, 0) < 0) return false;
    return git_oid_equal(git_commit_tree_id(cm), git_commit_tree_id(p.get()));
}

// HEAD moved to a commit whose parent it is: no new commit.
int fast_forward_to(Rb& r, const git_oid* to) {
    Git& g = r.g;
    G<git_commit> cm;
    if (!lookup(g, to, cm)) return -1;
    if (!checkout_to(g, (git_object*)cm.get(), false, "merge")) {
        flush_err(g);
        return -1;
    }
    if (!move_head(g, to, "rebase: fast-forward")) return -1;
    return 0;
}

// ── label, reset, merge (git rebase -r) ──

// label <name>: refs/rewritten/<name> at HEAD, deleted with the rebase.
int do_label(Rb& r, const std::string& name) {
    Git& g = r.g;
    git_oid head;
    if (git_reference_name_to_id(&head, g.repo, "HEAD") < 0) return g.error("could not read HEAD");
    std::string ref = "refs/rewritten/" + name;
    G<git_reference> out;
    g.c.before_write(g.gitdir + "/" + ref);
    // git's reflog message stays for the commits that follow, as its does.
    r.reflog_msg = reflog_message(r, "label", "'" + name + "'");
    if (git_reference_create(out.out(), g.repo, ref.c_str(), &head, 1, r.reflog_msg.c_str()) < 0)
        return g.error("could not write ref '" + ref + "'");
    std::string list = rd(r, "refs-to-delete");
    if (("\n" + list).find("\n" + ref + "\n") == std::string::npos) wr(r, "refs-to-delete", list + ref + "\n");
    return 0;
}

// What a label of a merge or reset names: refs/rewritten/<label>, or else
// the label read as a revision. ref_name: how a merge's conflicts call it.
bool resolve_label(Rb& r, const std::string& name, git_oid& out, std::string& ref_name) {
    ref_name = "refs/rewritten/" + name;
    if (git_reference_name_to_id(&out, r.g.repo, ref_name.c_str()) == 0) return true;
    G<git_object> o(r.g.rev(name, GIT_OBJECT_COMMIT));
    if (!o) return false;
    out = *git_object_id(o.get());
    ref_name = name;
    return true;
}

// reset <label>: HEAD (detached), the index and the files to the label.
int do_reset(Rb& r, const std::string& arg) {
    Git& g = r.g;
    git_oid to;
    std::string name;
    if (starts(arg, "[new root]")) {
        name = "[new root]";
        if (!r.have_squash_onto) {
            G<git_signature> who;
            if (!g.signature(true, who)) return -1;
            git_oid et;
            G<git_treebuilder> tb;
            git_treebuilder_new(tb.out(), g.repo, nullptr);
            git_treebuilder_write(&et, tb.get());
            G<git_tree> tree;
            git_tree_lookup(tree.out(), g.repo, &et);
            if (git_commit_create(&r.squash_onto, g.repo, nullptr, who.get(), who.get(), nullptr, "", tree.get(), 0, nullptr) < 0)
                return g.error("writing fake root commit");
            r.have_squash_onto = true;
            wr(r, "squash-onto", g.hex(&r.squash_onto) + "\n");
        }
        to = r.squash_onto;
    } else {
        name = arg.substr(0, arg.find_first_of(" \t\r\n"));
        std::string ref_name;
        if (!resolve_label(r, name, to, ref_name)) {
            g.error("could not resolve '" + name + "'");
            flush_err(g);
            return -1;
        }
    }
    G<git_commit> cm;
    if (!lookup(g, &to, cm)) return g.error("could not read '" + name + "'");
    if (!checkout_to(g, (git_object*)cm.get(), false, "checkout")) {
        flush_err(g);
        return -1;
    }
    r.reflog_msg = reflog_message(r, "reset", "'" + name + "'");
    if (!detach_head(g, &to, r.reflog_msg)) return g.error("could not update HEAD");
    return 0;
}

// merge with several labels: git merge's octopus does it, given the commits
// (as hex), the message in MERGE_MSG and the original merge's author.
int do_octopus(Rb& r, Item& it, git_commit* head, const std::vector<std::string>& names, const std::string& oneline) {
    Git& g = r.g;
    std::vector<git_oid> mids;
    for (auto& n : names) {
        git_oid m;
        std::string ref_name;
        if (!resolve_label(r, n, m, ref_name)) {
            g.error("could not resolve '" + n + "'");
            g.error("unable to parse '" + n + "'");
            flush_err(g);
            return -1;
        }
        mids.push_back(m);
    }
    G<git_commit> src;
    if (it.commit && !lookup(g, &it.id, src)) return g.error("could not read '" + g.hex(&it.id) + "'");
    // The original merge fits as it is: HEAD and the labels are its parents.
    if (r.allow_ff && src && it.fixup_flag != 2 && git_commit_parentcount(src.get()) == mids.size() + 1 &&
        git_oid_equal(git_commit_parent_id(src.get(), 0), git_commit_id(head))) {
        bool all = true;
        for (size_t i = 0; i < mids.size() && all; i++) all = git_oid_equal(git_commit_parent_id(src.get(), (unsigned)i + 1), &mids[i]);
        if (all) return fast_forward_to(r, git_commit_id(src.get())) < 0 ? -1 : 0;
    }
    std::string msg = src ? std::string(git_commit_message(src.get()))
                          : !oneline.empty() ? oneline : "Merge branches '" + join(names, " ") + "'";
    G<git_signature> me;
    const git_signature* au = src ? git_commit_author(src.get()) : nullptr;
    if (!au) {
        if (!g.signature(false, me)) return -1;
        au = me.get();
    }
    write_author_script(r, au);
    g.write_git_file("MERGE_MSG", msg);
    rm_git(g, "CHERRY_PICK_HEAD");
    // merge -C takes the message as it is; merge -c, or one with no commit, is edited.
    std::vector<std::string> a = {"-s", "octopus", it.fixup_flag == 1 ? "--no-edit" : "--edit", "--no-ff", "--no-log",
                                  "--no-stat", "-F", g.gitdir + "/MERGE_MSG"};
    for (auto& m : mids) a.push_back(g.hex(&m));
    if (src) {
        int off = au->when.offset;
        char tz[8];
        snprintf(tz, sizeof tz, "%c%02d%02d", off < 0 ? '-' : '+', std::abs(off) / 60, std::abs(off) % 60);
        g.merge_author = std::string(au->name) + " <" + au->email + ">";
        g.merge_author_date = "@" + std::to_string((long long)au->when.time) + " " + tz;
    }
    int rc = g.cmd_merge(a);
    g.merge_author.clear();
    g.merge_author_date.clear();
    if (rc == 0) rm(r, "author-script");
    return rc;
}

// merge [-C <commit> | -c <commit>] <label> [# <oneline>]: the merge redone
// (or the original one again, when its parents are where HEAD and the label
// are). 1 on conflicts, -1 when it couldn't start (the line is rescheduled).
int do_merge_cmd(Rb& r, Item& it) {
    Git& g = r.g;
    G<git_commit> head;
    if (!g.head_commit(head)) {
        g.error("cannot merge without a current revision");
        flush_err(g);
        return -1;
    }
    std::vector<std::string> names;
    std::string oneline;
    {
        size_t p = 0;
        const std::string& a = it.arg;
        while (p < a.size()) {
            size_t b = a.find_first_not_of(" \t", p);
            if (b == std::string::npos) break;
            size_t e = a.find_first_of(" \t", b);
            std::string w = a.substr(b, e == std::string::npos ? std::string::npos : e - b);
            if (w == "#") {
                size_t m = e == std::string::npos ? std::string::npos : a.find_first_not_of(" \t", e);
                oneline = m == std::string::npos ? "" : a.substr(m);
                break;
            }
            names.push_back(w);
            p = e == std::string::npos ? a.size() : e;
        }
    }
    if (names.empty()) {
        g.error("nothing to merge: '" + it.arg + "'");
        flush_err(g);
        return -1;
    }
    if (names.size() > 1) return do_octopus(r, it, head.get(), names, oneline);
    git_oid mid;
    std::string ref_name;
    if (!resolve_label(r, names[0], mid, ref_name)) {
        g.error("could not resolve '" + names[0] + "'");
        g.error("unable to parse '" + names[0] + "'");
        flush_err(g);
        return -1;
    }
    G<git_commit> src, mc;
    if (it.commit && !lookup(g, &it.id, src)) return g.error("could not read '" + g.hex(&it.id) + "'");
    if (!lookup(g, &mid, mc)) return g.error("could not read '" + names[0] + "'");
    const git_oid* hid = git_commit_id(head.get());
    // The original merge fits as it is: HEAD and the label are its parents.
    if (r.allow_ff && src && it.fixup_flag != 2 && git_commit_parentcount(src.get()) == 2 &&
        git_oid_equal(git_commit_parent_id(src.get(), 0), hid) && git_oid_equal(git_commit_parent_id(src.get(), 1), &mid))
        return fast_forward_to(r, git_commit_id(src.get())) < 0 ? -1 : 0;
    std::string msg = src ? std::string(git_commit_message(src.get()))
                          : !oneline.empty() ? oneline : "Merge branch '" + names[0] + "'";
    // Already merged: nothing to do.
    git_oid base;
    bool have_base = git_merge_base(&base, g.repo, hid, &mid) == 0;
    if (have_base && git_oid_equal(&base, &mid)) return 0;
    if (src) write_author_script(r, src.get());
    else {
        G<git_signature> me;
        if (!g.signature(false, me)) return -1;
        write_author_script(r, me.get());
    }
    G<git_annotated_commit> ac;
    if (git_annotated_commit_lookup(ac.out(), g.repo, &mid) < 0) return g.error("could not read '" + names[0] + "'");
    git_merge_options mo = GIT_MERGE_OPTIONS_INIT;
    for (auto& x : r.xopts) {
        if (x == "ours") mo.file_favor = GIT_MERGE_FILE_FAVOR_OURS;
        else if (x == "theirs") mo.file_favor = GIT_MERGE_FILE_FAVOR_THEIRS;
    }
    git_checkout_options co = GIT_CHECKOUT_OPTIONS_INIT;
    co.checkout_strategy = GIT_CHECKOUT_SAFE | GIT_CHECKOUT_ALLOW_CONFLICTS;
    co.our_label = "HEAD";
    co.their_label = ref_name.c_str();
    CoCtx x{&g};
    co_setup(co, x);
    g.c.before_write(g.gitdir + "/index");
    const git_annotated_commit* heads[] = {ac.get()};
    int rc = git_merge(g.repo, heads, 1, &mo, &co);
    g.rethrow();
    if (rc < 0) {
        g.finish_merge_state();
        if (!x.conflicts.empty()) g.c.err += tree_refusal(g, x.conflicts, "merge");
        else g.c.err += "error: " + g.lasterr() + "\n";
        flush_err(g);
        return -1;
    }
    g.write_git_file("MERGE_MSG", msg);
    G<git_index> idx;
    git_repository_index(idx.out(), g.repo);
    g.c.out += merge_report(g, have_base ? &base : nullptr, hid, &mid, ref_name);
    if (idx && git_index_has_conflicts(idx.get())) return 1;
    // merge -c, or a merge with no commit to take the message from: edited.
    unsigned flags = it.fixup_flag == 2 || !src ? F_EDIT | F_VERIFY | F_SHOW_DATE : 0;
    if (run_git_commit(r, g.gitdir + "/MERGE_MSG", flags)) return 1;
    g.finish_merge_state();
    rm(r, "author-script");
    return 0;
}

int do_pick_commit(Rb& r, Item& it, bool final_fixup, bool& check_todo) {
    Git& g = r.g;
    Cmd cmd = it.cmd;
    unsigned flags = 0;
    std::string msg_file = g.gitdir + "/MERGE_MSG";
    G<git_commit> head, cm, parent;
    bool unborn = !g.head_commit(head);
    if (!lookup(g, &it.id, cm)) return g.error("could not parse commit " + g.hex(&it.id), -1);
    if (r.have_squash_onto && !unborn && git_oid_equal(git_commit_id(head.get()), &r.squash_onto)) {
        if (is_fixup(cmd)) return g.error("cannot fixup root commit", -1);
        flags |= F_ROOT;
        unborn = true;
    }
    if (index_differs_from_head(g, unborn)) {
        if (has_unmerged(g)) {
            g.c.err += "error: Rebasing is not possible because you have unmerged files.\n";
            g.hint("Fix them up in the work tree, and then use 'git add/rm <file>'\n"
                   "as appropriate to mark resolution and make a commit.");
        } else {
            g.c.err += "error: your local changes would be overwritten by rebase.\n";
            g.hint("commit your changes or stash them to proceed.");
        }
        flush_err(g);
        return -1;
    }
    unsigned np = git_commit_parentcount(cm.get());
    if (np > 1) {
        g.error("commit " + g.hex(&it.id) + " is a merge but no -m option was given.");
        flush_err(g);
        return -1;
    }
    if (np == 1) git_commit_parent(parent.out(), cm.get(), 0);
    std::string subject = subject_of(git_commit_message(cm.get()));
    std::string label = g.abbrev(&it.id) + " (" + subject + ")";
    bool reword = false;
    if (r.allow_ff && !is_fixup(cmd) &&
        ((parent && !unborn && git_oid_equal(git_commit_id(parent.get()), git_commit_id(head.get()))) || (!parent && unborn))) {
        write_author_script(r, cm.get());
        int res = fast_forward_to(r, &it.id);
        if (res || cmd != C_REWORD) return res;
        res = run_git_commit(r, "", F_EDIT | F_VERIFY | F_AMEND);
        check_todo = true;
        return res;
    }
    std::string msgbuf = git_commit_message(cm.get());
    if (cmd == C_REWORD) {
        reword = true;
    } else if (is_fixup(cmd)) {
        if (!update_squash_messages(r, cmd, cm.get(), it.fixup_flag)) return -1;
        flags |= F_AMEND;
        if (!final_fixup) {
            msg_file = g.gitdir + "/rebase-merge/message-squash";
        } else if (has(r, "message-fixup")) {
            flags |= F_VERBATIM;
            msg_file = g.gitdir + "/rebase-merge/message-fixup";
        } else {
            std::string sq = rd(r, "message-squash");
            if (it.fixup_flag == 1) {
                // fixup -C: this commit's message, as it is.
                flags |= F_CLEANUP;
            } else {
                flags |= F_EDIT;
            }
            g.write_git_file("SQUASH_MSG", sq);
            rm_git(g, "MERGE_MSG");
            msg_file = g.gitdir + "/SQUASH_MSG";
        }
    }
    if (r.signoff && !is_fixup(cmd)) {
        G<git_signature> who;
        if (g.signature(true, who)) {
            std::string so = std::string("Signed-off-by: ") + who->name + " <" + who->email + ">";
            if (msgbuf.find(so) == std::string::npos) {
                while (!msgbuf.empty() && msgbuf.back() == '\n') msgbuf.pop_back();
                msgbuf += "\n\n" + so + "\n";
            }
        }
    }
    write_author_script(r, cm.get());
    int res = do_merge(r, cm.get(), parent ? parent.get() : nullptr, label, msgbuf);
    if (res < 0) {
        flush_err(g);
        return res;
    }
    g.write_git_file("MERGE_MSG", msgbuf);
    if (res) {
        live_out(g.c);
        g.c.err += "error: could not apply " + g.abbrev(&it.id) + "... " + subject + "\n";
        g.hint("Resolve all conflicts manually, mark them as resolved with\n"
               "\"git add/rm <conflicted_files>\", then run \"git rebase --continue\".\n"
               "You can instead skip this commit: run \"git rebase --skip\".\n"
               "To abort and get back to the state before \"git rebase\", run \"git rebase --abort\".");
        flush_err(g);
        return res;
    }
    // Empty now? Kept when it was empty to start with, else as --empty says.
    bool drop = false;
    git_oid tree;
    G<git_commit> h2;
    bool born2 = g.head_commit(h2);
    if (index_tree(g, tree) && born2 && !(flags & F_ROOT) && !(flags & F_AMEND) &&
        git_oid_equal(&tree, git_commit_tree_id(h2.get()))) {
        if (commit_is_empty(cm.get()) || r.keep_redundant) {
            flags |= F_ALLOW_EMPTY;
        } else if (r.drop_redundant) {
            drop = true;
            delete_ref(g, "CHERRY_PICK_HEAD");
            rm_git(g, "MERGE_MSG");
            say(g, "dropping " + g.hex(&it.id) + " " + subject + " -- patch contents already upstream\n");
        }
    }
    if (!drop) {
        res = do_commit(r, msg_file, flags, cm.get());
        check_todo = (flags & F_EDIT) != 0;
        if (!res && reword) {
            res = run_git_commit(r, "", F_EDIT | F_VERIFY | F_AMEND | (flags & F_ALLOW_EMPTY));
            check_todo = true;
        }
    }
    if (!res && final_fixup) drop_fixup_state(r);
    return res;
}

int pick_one_commit(Rb& r, Item& it, bool& check_todo, bool& reschedule) {
    Git& g = r.g;
    r.reflog_msg = reflog_message(r, kCmds[it.cmd].name);
    int res = do_pick_commit(r, it, is_final_fixup(r), check_todo);
    if (res < 0) {
        reschedule = true;
        return -1;
    }
    G<git_commit> cm;
    lookup(g, &it.id, cm);
    if (it.cmd == C_EDIT) {
        if (!res) {
            if (!r.verbose) clear_line(r);
            say(g, "Stopped at " + g.abbrev(&it.id) + "...  " + it.arg + "\n");
        }
        return error_with_patch(r, cm.get(), it.arg, res, !res);
    }
    if (!res) record_in_rewritten(r, &it.id, peek_cmd(r, 1));
    if (res && is_fixup(it.cmd)) {
        if (res == 1) intend_to_amend(r);
        return error_failed_squash(r, cm.get(), it.arg);
    }
    if (res) {
        bool to_amend = false;
        G<git_commit> h;
        if (it.cmd == C_REWORD && g.head_commit(h) &&
            (git_oid_equal(git_commit_id(h.get()), &it.id) ||
             (r.have_squash_onto && git_oid_equal(git_commit_id(h.get()), &r.squash_onto))))
            to_amend = true;
        return res | error_with_patch(r, cm.get(), it.arg, res, to_amend);
    }
    return res;
}

int do_exec(Rb& r, const std::string& cmdline) {
    Git& g = r.g;
    say(g, "Executing: " + cmdline + "\n");
    std::string out;
    int st = g.c.sh->run_script(cmdline, {"sh"}, nullptr, false, out, true);
    g.c.out += out;
    live_out(g.c);
    bool unstaged, staged;
    dirty(g, unstaged, staged);
    bool is_dirty = unstaged || staged;
    if (is_dirty) require_clean(g, false);
    if (st) {
        g.warning("execution failed: " + cmdline + "\n" +
                  (is_dirty ? "and made changes to the index and/or the working tree\n" : "") +
                  "You can fix the problem, and then run\n\n  git rebase --continue\n\n");
        if (st == 127) st = 1;
    } else if (is_dirty) {
        g.warning("execution succeeded: " + cmdline + "\nbut left changes to the index and/or the working tree.\n"
                  "Commit or stash your changes, and then run\n\n  git rebase --continue\n\n");
        st = 1;
    }
    flush_err(g);
    return st;
}

int stopped_at_head(Rb& r) {
    G<git_commit> h;
    if (!r.g.head_commit(h)) say(r.g, "Stopped at HEAD\n");
    else
        say(r.g, "Stopped at " + r.g.abbrev(git_commit_id(h.get())) + " (" + subject_of(git_commit_message(h.get())) + ")\n");
    return 0;
}

// The end: the branch moved to HEAD and checked out again.
// ── --update-refs ──

// rebase-merge/update-refs: each ref, its value before the rebase and the
// one the rebase gives it (zeros until its update-ref line runs).
struct UpdRef {
    std::string ref;
    git_oid before{}, after{};
};

std::vector<UpdRef> read_update_refs(Rb& r) {
    std::vector<UpdRef> v;
    std::vector<std::string> l = split(rd(r, "update-refs"), '\n', false);
    for (size_t i = 0; i + 2 < l.size(); i += 3) {
        UpdRef u;
        u.ref = l[i];
        git_oid_fromstr(&u.before, l[i + 1].c_str());
        git_oid_fromstr(&u.after, l[i + 2].c_str());
        v.push_back(u);
    }
    return v;
}

void write_update_refs(Rb& r, std::vector<UpdRef> v) {
    if (v.empty()) {
        rm(r, "update-refs");
        return;
    }
    std::sort(v.begin(), v.end(), [](const UpdRef& a, const UpdRef& b) { return a.ref < b.ref; });
    std::string t;
    for (auto& u : v) t += u.ref + "\n" + r.g.hex(&u.before) + "\n" + r.g.hex(&u.after) + "\n";
    wr(r, "update-refs", t);
}

// Keeps the refs the todo list still updates, and adds the ones it now does.
void sync_update_refs(Rb& r, const std::vector<Item>& todo) {
    std::vector<UpdRef> old = read_update_refs(r), now;
    for (auto& it : todo) {
        if (it.cmd != C_UPDATE_REF) continue;
        bool dup = false;
        for (auto& u : now) dup = dup || u.ref == it.arg;
        if (dup) continue;
        UpdRef u;
        u.ref = it.arg;
        bool kept = false;
        for (auto& o : old)
            if (o.ref == it.arg) {
                u = o;
                kept = true;
            }
        if (!kept) git_reference_name_to_id(&u.before, r.g.repo, u.ref.c_str());
        now.push_back(u);
    }
    // The ones that already ran stay.
    for (auto& o : old) {
        bool in = false;
        for (auto& u : now) in = in || u.ref == o.ref;
        if (!in && !git_oid_is_zero(&o.after)) now.push_back(o);
    }
    write_update_refs(r, now);
}

// Branches HEAD of another work tree is on: ref -> that work tree.
std::map<std::string, std::string> checked_out_elsewhere(Git& g) {
    std::map<std::string, std::string> m;
    auto add = [&](git_repository* wr, const std::string& path) {
        G<git_reference> h;
        if (git_reference_lookup(h.out(), wr, "HEAD") == 0 && git_reference_type(h.get()) == GIT_REFERENCE_SYMBOLIC)
            m[git_reference_symbolic_target(h.get())] = path;
    };
    std::string self = git_repository_path(g.repo);
    if (git_repository_is_worktree(g.repo)) {
        const char* common = git_repository_commondir(g.repo);
        G<git_repository> main;
        if (common && git_repository_open_ext(main.out(), common, GIT_REPOSITORY_OPEN_NO_SEARCH, nullptr) == 0) {
            const char* wd = git_repository_workdir(main.get());
            std::string p = wd ? wd : common;
            if (p.size() > 1 && p.back() == '/') p.pop_back();
            add(main.get(), p);
        }
    }
    git_strarray names{};
    if (git_worktree_list(&names, g.repo) == 0) {
        for (size_t i = 0; i < names.count; i++) {
            G<git_worktree> wt;
            G<git_repository> wr;
            if (git_worktree_lookup(wt.out(), g.repo, names.strings[i]) < 0) continue;
            if (git_repository_open_from_worktree(wr.out(), wt.get()) < 0) continue;
            if (std::string(git_repository_path(wr.get())) == self) continue;
            add(wr.get(), git_worktree_path(wt.get()));
        }
        git_strarray_dispose(&names);
    }
    return m;
}

// An "update-ref" line (and a blank one) after each commit that a local
// branch points at, but the one being rebased; a branch another work tree
// has checked out gets a comment instead.
void add_update_refs(Rb& r, std::vector<Item>& todo, const std::string& head_ref) {
    Git& g = r.g;
    std::map<std::string, std::vector<std::string>> at;   // commit -> branches
    G<git_reference_iterator> it;
    git_reference* ref;
    if (git_reference_iterator_glob_new(it.out(), g.repo, "refs/heads/*") == 0)
        while (git_reference_next(&ref, it.get()) == 0) {
            G<git_object> o;
            if (git_reference_peel(o.out(), ref, GIT_OBJECT_COMMIT) == 0)
                at[g.hex(git_object_id(o.get()))].push_back(git_reference_name(ref));
            git_reference_free(ref);
        }
    for (auto& kv : at) std::sort(kv.second.rbegin(), kv.second.rend());
    std::map<std::string, std::string> busy = checked_out_elsewhere(g);
    std::vector<Item> v;
    for (auto& t : todo) {
        v.push_back(t);
        if (!t.commit) continue;
        auto f = at.find(g.hex(&t.id));
        if (f == at.end()) continue;
        for (auto& name : f->second) {
            if (name == head_ref) continue;
            Item u, blank;
            auto b = busy.find(name);
            if (b != busy.end()) {
                u.cmd = C_COMMENT;
                u.arg = "# Ref " + name + " checked out at '" + g.vp(b->second) + "'";
            } else {
                u.cmd = C_UPDATE_REF;
                u.arg = name;
            }
            blank.cmd = C_COMMENT;
            v.push_back(u);
            v.push_back(blank);
        }
    }
    todo.swap(v);
}

// The update-ref command: the ref is to point where HEAD is now.
int do_update_ref(Rb& r, const std::string& name) {
    std::vector<UpdRef> v = read_update_refs(r);
    git_oid head;
    if (git_reference_name_to_id(&head, r.g.repo, "HEAD") < 0) return r.g.error("cannot read HEAD");
    bool found = false;
    for (auto& u : v)
        if (u.ref == name) {
            u.after = head;
            found = true;
        }
    if (!found) {
        UpdRef u;
        u.ref = name;
        git_reference_name_to_id(&u.before, r.g.repo, name.c_str());
        u.after = head;
        v.push_back(u);
    }
    write_update_refs(r, v);
    return 0;
}

// At the end: each ref to its new place, if it is still where it was.
void do_update_refs(Rb& r) {
    Git& g = r.g;
    std::vector<UpdRef> v = read_update_refs(r);
    std::string ok, bad;
    for (auto& u : v) {
        if (git_oid_is_zero(&u.after)) continue;
        G<git_reference> out;
        g.c.before_write(g.gitdir + "/" + u.ref);
        if (git_reference_create_matching(out.out(), g.repo, u.ref.c_str(), &u.after, 1, &u.before,
                                          "rewritten during rebase") == 0)
            ok += "\t" + u.ref + "\n";
        else
            bad += "\t" + u.ref + "\n";
    }
    if (!ok.empty() && !r.quiet) say(g, "Updated the following refs with --update-refs:\n" + ok);
    if (!bad.empty()) say(g, "Failed to update the following refs with --update-refs:\n" + bad);
}

// The branch to where HEAD is now, and HEAD back on it.
bool move_to_original_branch(Rb& r, const std::string& head_name, const std::string& onto, const git_oid* head) {
    Git& g = r.g;
    if (starts(head_name, "refs/")) {
        G<git_reference> br, out;
        bool moved = true;
        if (git_reference_lookup(br.out(), g.repo, head_name.c_str()) == 0 && git_reference_target(br.get()) &&
            git_oid_equal(git_reference_target(br.get()), head))
            moved = false;
        if (moved) {
            g.c.before_write(g.gitdir + "/" + head_name);
            if (git_reference_create(out.out(), g.repo, head_name.c_str(), head, 1,
                                     reflog_message(r, "finish", head_name + " onto " + onto).c_str()) < 0) {
                g.error("could not update " + head_name);
                return false;
            }
        }
        G<git_reference> sym;
        g.c.before_write(g.gitdir + "/HEAD");
        if (git_reference_symbolic_create(sym.out(), g.repo, "HEAD", head_name.c_str(), 1,
                                          reflog_message(r, "finish", "returning to " + head_name).c_str()) < 0) {
            g.error("could not update HEAD to " + head_name);
            return false;
        }
    }
    return true;
}

int finish(Rb& r) {
    Git& g = r.g;
    std::string head_name = rd1(r, "head-name");
    G<git_commit> h;
    if (!g.head_commit(h)) return g.error("cannot read HEAD");
    if (!move_to_original_branch(r, head_name, rd1(r, "onto"), git_commit_id(h.get()))) return 1;
    if (r.verbose) {
        git_oid orig;
        G<git_commit> oc;
        if (git_oid_fromstr(&orig, rd1(r, "orig-head").c_str()) == 0 && lookup(g, &orig, oc)) {
            G<git_tree> a, b;
            git_commit_tree(a.out(), oc.get());
            git_commit_tree(b.out(), h.get());
            LogOpts lo;
            G<git_diff> d(g.diff_trees(a.get(), b.get(), lo, true));
            std::vector<FileStat> fs;
            if (d) g.stats(d.get(), fs);
            if (!fs.empty()) g.c.out += g.stat_text(fs);
        }
    }
    flush_rewritten_pending(r);
    {
        std::string list = rd(r, "rewritten-list");
        if (!list.empty()) notes_copy_for_rewrite(g, "rebase", list);
    }
    apply_state_autostash(r);
    if (!r.quiet) {
        if (!r.verbose) clear_line(r);
        say(g, "Successfully rebased and updated " + (starts(head_name, "refs/") ? head_name : std::string("detached HEAD")) +
                   ".\n");
    }
    do_update_refs(r);
    delete_ref(g, "REBASE_HEAD");
    remove_state(g);
    return 0;
}

// git rebase --apply is done: the branch moved, the stash back.
int finish_apply(Rb& r) {
    Git& g = r.g;
    G<git_commit> h;
    if (!g.head_commit(h)) return g.error("cannot read HEAD");
    if (!move_to_original_branch(r, rd1(r, "head-name"), rd1(r, "onto"), git_commit_id(h.get()))) return 1;
    apply_state_autostash(r);
    delete_ref(g, "REBASE_HEAD");
    remove_state(g);
    return 0;
}

int pick_commits(Rb& r) {
    Git& g = r.g;
    rm(r, "message");
    rm(r, "stopped-sha");
    rm(r, "amend");
    rm(r, "patch");
    while (r.cur < r.items.size()) {
        Item& it = r.items[r.cur];
        save_todo(r, false);
        if (it.cmd != C_COMMENT) {
            r.done_nr++;
            wr(r, "msgnum", std::to_string(r.done_nr) + "\n");
            if (!r.quiet)
                say(g, "Rebasing (" + std::to_string(r.done_nr) + "/" + std::to_string(r.total_nr) + ")" +
                           (r.verbose ? "\n" : "\r"));
        }
        rm(r, "author-script");
        rm_git(g, "MERGE_HEAD");
        rm_git(g, "AUTO_MERGE");
        delete_ref(g, "REBASE_HEAD");
        if (it.cmd == C_BREAK) {
            if (!r.verbose) clear_line(r);
            return stopped_at_head(r);
        }
        int res = 0;
        bool check_todo = false, reschedule = false;
        if (it.cmd <= C_SQUASH) {
            if (it.cmd == C_REVERT) {
                g.error("OpenCodeNX's git can't run 'revert' in a rebase");
                flush_err(g);
                return 1;
            }
            res = pick_one_commit(r, it, check_todo, reschedule);
            if (!res && it.cmd == C_EDIT) return 0;
        } else if (it.cmd == C_EXEC) {
            if (!r.verbose) clear_line(r);
            res = do_exec(r, it.arg);
            if (res && r.reschedule_exec) reschedule = true;
            check_todo = true;
        } else if (it.cmd == C_UPDATE_REF) {
            res = do_update_ref(r, it.arg);
        } else if (it.cmd == C_LABEL) {
            if ((res = do_label(r, it.arg))) reschedule = true;
        } else if (it.cmd == C_RESET) {
            if ((res = do_reset(r, it.arg))) reschedule = true;
        } else if (it.cmd == C_MERGE) {
            res = do_merge_cmd(r, it);
            if (res < 0) reschedule = true;
            else if (it.commit) record_in_rewritten(r, &it.id, peek_cmd(r, 1));
            if (res > 0) {
                G<git_commit> cm;
                if (it.commit) lookup(g, &it.id, cm);
                return error_with_patch(r, cm.get(), it.arg, res, false);
            }
        }
        if (reschedule) {
            std::string line = it.line;
            if (line.empty() || line.back() != '\n') line += "\n";
            g.hint("Could not execute the todo command\n\n    " + line +
                   "\nIt has been rescheduled; To edit the command before continuing, please\n"
                   "edit the todo list first:\n\n    git rebase --edit-todo\n    git rebase --continue");
            flush_err(g);
            save_todo(r, true);
            if (it.commit) write_rebase_head(g, &it.id);
        } else if (check_todo && !res) {
            // The todo list changed under us (exec edited it): read it again.
            std::string now = rd(r, "git-rebase-todo");
            std::string mine;
            for (size_t i = r.cur + 1; i < r.items.size(); i++) mine += r.items[i].line;
            if (now != mine) {
                std::vector<Item> v;
                if (!parse_todo(r, now, v)) {
                    flush_err(g);
                    return -1;
                }
                r.items.erase(r.items.begin() + r.cur + 1, r.items.end());
                r.items.insert(r.items.end(), v.begin(), v.end());
                r.total_nr = r.done_nr + count_commands(v);
                wr(r, "end", std::to_string(r.total_nr) + "\n");
            }
        }
        if (res) return res;
        r.cur++;
    }
    return finish(r);
}

// The todo list and counts of a rebase that stopped.
bool read_todo(Rb& r) {
    std::vector<Item> done;
    if (!parse_todo(r, rd(r, "git-rebase-todo"), r.items)) return false;
    std::vector<Item> dv;
    std::string d = rd(r, "done");
    std::string saved = r.g.c.err;
    r.done_nr = parse_todo(r, d, dv) ? count_commands(dv) : 0;
    r.g.c.err = saved;
    r.total_nr = r.done_nr + count_commands(r.items);
    wr(r, "end", std::to_string(r.total_nr) + "\n");
    r.cur = 0;
    return true;
}

// --continue's commit of what the user staged after a stop.
int commit_staged_changes(Rb& r) {
    Git& g = r.g;
    bool unstaged, staged;
    dirty(g, unstaged, staged);
    if (unstaged) {
        g.error("cannot rebase: You have unstaged changes.");
        flush_err(g);
        return -1;
    }
    bool is_clean = !staged;
    if (!is_clean && !has(r, "message")) {
        say(g, kStagedAdvice);
        return -1;
    }
    unsigned flags = F_ALLOW_EMPTY | F_EDIT;
    bool final_fixup = false;
    int next = r.items.empty() ? -1 : (int)r.items[0].cmd;
    bool next_fixup = next >= 0 && is_fixup((Cmd)next);
    if (has(r, "amend")) {
        G<git_commit> h;
        if (!g.head_commit(h)) return g.error("cannot amend non-existing commit");
        std::string to_amend = rd1(r, "amend");
        std::string head = g.hex(git_commit_id(h.get()));
        if (!is_clean && head != to_amend) {
            g.error("\nYou have uncommitted changes in your working tree. Please, commit them\n"
                    "first and then run 'git rebase --continue' again.");
            flush_err(g);
            return -1;
        }
        // A failed fixup/squash that was skipped: the chain's message and
        // count lose it, and the last of a chain is committed again with
        // the message cleaned up (in the editor if there was a squash).
        if (!is_clean || !r.fixup_count) {
        } else if (head != to_amend || !has(r, "stopped-sha")) {
            if (!next_fixup) drop_fixup_state(r);
        } else {
            std::string& p = r.current_fixups;
            r.fixup_count--;
            size_t nl = p.rfind('\n');
            p = nl == std::string::npos ? "" : p.substr(0, nl + 1);
            wr(r, "current-fixups", p);
            if (r.fixup_count > 0 && !next_fixup) {
                final_fixup = true;
                if (!starts(p, "squash ") && p.find("\nsquash ") == std::string::npos)
                    flags = (flags & ~F_EDIT) | F_CLEANUP;
            } else if (next_fixup) {
                std::string m = git_commit_message(h.get());
                wr(r, "message-squash", m);
            }
            while (!p.empty() && p.back() == '\n') p.pop_back();
        }
        flags |= F_AMEND;
    }
    if (is_clean) {
        delete_ref(g, "CHERRY_PICK_HEAD");
        rm_git(g, "MERGE_MSG");
        if (!final_fixup) return 0;
    }
    if (run_git_commit(r, final_fixup ? "" : g.gitdir + "/rebase-merge/message", flags)) {
        g.error("could not commit staged changes.");
        flush_err(g);
        return -1;
    }
    rm(r, "amend");
    rm_git(g, "MERGE_HEAD");
    rm_git(g, "AUTO_MERGE");
    if (final_fixup) {
        rm(r, "message-fixup");
        rm(r, "message-squash");
    }
    if (r.fixup_count > 0) {
        rm(r, "current-fixups");
        r.current_fixups.clear();
        r.fixup_count = 0;
    }
    return 0;
}

int sequencer_continue(Rb& r) {
    read_opts(r);
    if (!read_todo(r)) {
        flush_err(r.g);
        return 1;
    }
    r.reflog_msg = reflog_message(r, "continue");
    if (commit_staged_changes(r)) return 1;
    git_oid stopped;
    std::string ss = rd1(r, "stopped-sha");
    if (!ss.empty() && git_oid_fromstr(&stopped, ss.c_str()) == 0) record_in_rewritten(r, &stopped, peek_cmd(r, 0));
    return pick_commits(r) ? 1 : 0;
}

// ── which commits ──

struct PatchIds {
    std::set<std::string> ids;
};

bool patch_id(Git& g, git_commit* cm, std::string& out) {
    G<git_tree> t, pt;
    git_commit_tree(t.out(), cm);
    G<git_commit> p;
    if (git_commit_parentcount(cm) == 1 && git_commit_parent(p.out(), cm, 0) == 0) git_commit_tree(pt.out(), p.get());
    G<git_diff> d;
    git_diff_options o = GIT_DIFF_OPTIONS_INIT;
    if (git_diff_tree_to_tree(d.out(), g.repo, pt.get(), t.get(), &o) < 0) return false;
    git_oid id;
    if (git_diff_patchid(&id, d.get(), nullptr) < 0) return false;
    out = g.hex(&id);
    return true;
}

// "pick <hex> <subject>" for each commit of base..head (merges left out,
// those already upstream skipped unless reapply), oldest first.
// The commits of the branch that aren't upstream, oldest first, in the
// order git lists them: its date order, then its --topo-order (no commit
// before its children; the parents taken last come out first), reversed.
std::vector<git_oid> rebase_order(Git& g, const git_oid* base, const git_oid* head, const git_oid* restrict) {
    std::set<std::string> in;
    {
        G<git_revwalk> w;
        git_revwalk_new(w.out(), g.repo);
        git_revwalk_push(w.get(), head);
        if (base) git_revwalk_hide(w.get(), base);
        if (restrict) git_revwalk_hide(w.get(), restrict);
        git_oid id;
        while (git_revwalk_next(&id, w.get()) == 0) in.insert(g.hex(&id));
    }
    // Newest first; equal dates in the order they were reached.
    struct QI {
        int64_t t;
        uint64_t n;
        git_oid id;
    };
    std::vector<QI> q;
    std::set<std::string> queued;
    std::map<std::string, std::vector<git_oid>> parents;
    uint64_t n = 0;
    auto push = [&](const git_oid& id) {
        std::string h = g.hex(&id);
        if (!in.count(h) || !queued.insert(h).second) return;
        G<git_commit> cm;
        if (!lookup(g, &id, cm)) return;
        std::vector<git_oid> ps;
        for (unsigned k = 0; k < git_commit_parentcount(cm.get()); k++) ps.push_back(*git_commit_parent_id(cm.get(), k));
        parents[h] = ps;
        q.push_back({(int64_t)git_commit_time(cm.get()), n++, id});
    };
    push(*head);
    std::vector<git_oid> dated;
    while (!q.empty()) {
        size_t best = 0;
        for (size_t k = 1; k < q.size(); k++)
            if (q[k].t > q[best].t || (q[k].t == q[best].t && q[k].n < q[best].n)) best = k;
        git_oid id = q[best].id;
        q.erase(q.begin() + (long)best);
        dated.push_back(id);
        for (auto& p : parents[g.hex(&id)]) push(p);
    }
    // Topological: a stack of the commits whose children are all out.
    std::map<std::string, int> kids;
    for (auto& c : dated) kids[g.hex(&c)];
    for (auto& c : dated)
        for (auto& p : parents[g.hex(&c)]) {
            auto f = kids.find(g.hex(&p));
            if (f != kids.end()) f->second++;
        }
    std::vector<git_oid> stack, out;
    for (auto it = dated.rbegin(); it != dated.rend(); ++it)
        if (kids[g.hex(&*it)] == 0) stack.push_back(*it);
    while (!stack.empty()) {
        git_oid c = stack.back();
        stack.pop_back();
        out.push_back(c);
        for (auto& p : parents[g.hex(&c)]) {
            auto f = kids.find(g.hex(&p));
            if (f != kids.end() && --f->second == 0) stack.push_back(p);
        }
    }
    std::reverse(out.begin(), out.end());
    return out;
}

// Patch ids of the upstream commits, to leave out the branch's commits
// already applied there (--reapply-cherry-picks keeps them).
std::set<std::string> upstream_patch_ids(Rb& r, const git_oid* base, const git_oid* head, const git_oid* restrict) {
    std::set<std::string> upstream;
    G<git_revwalk> w;
    git_revwalk_new(w.out(), r.g.repo);
    git_revwalk_push(w.get(), base);
    git_revwalk_hide(w.get(), head);
    if (restrict) git_revwalk_hide(w.get(), restrict);
    git_oid id;
    while (git_revwalk_next(&id, w.get()) == 0) {
        G<git_commit> cm;
        if (!lookup(r.g, &id, cm) || git_commit_parentcount(cm.get()) > 1) continue;
        std::string pid;
        if (patch_id(r.g, cm.get(), pid)) upstream.insert(pid);
    }
    return upstream;
}

// Whether a commit of the branch is left out: already upstream (with git's
// warning), or empty when empty ones aren't kept.
bool leave_out(Rb& r, git_commit* cm, const std::set<std::string>& upstream, bool keep_empty, bool& skipped,
               bool& empty) {
    empty = commit_is_empty(cm);
    std::string pid;
    if (!empty && !upstream.empty() && patch_id(r.g, cm, pid) && upstream.count(pid)) {
        if (!r.quiet) r.g.warning("skipped previously applied commit " + r.g.abbrev(git_commit_id(cm)));
        skipped = true;
        return true;
    }
    return empty && !keep_empty;
}

void skipped_advice(Rb& r, bool skipped) {
    if (skipped && r.g.cfg_bool("advice.skippedCherryPicks", true))
        r.g.hint("use --reapply-cherry-picks to include skipped commits\n"
                 "Disable this message with \"git config advice.skippedCherryPicks false\"");
    flush_err(r.g);
}

std::string make_script(Rb& r, const git_oid* base, const git_oid* head, const git_oid* restrict, bool reapply,
                        bool keep_empty) {
    Git& g = r.g;
    std::set<std::string> upstream;
    if (!reapply && base) upstream = upstream_patch_ids(r, base, head, restrict);
    std::string out;
    bool skipped = false;
    for (auto& id : rebase_order(g, base, head, restrict)) {
        G<git_commit> cm;
        if (!lookup(g, &id, cm) || git_commit_parentcount(cm.get()) > 1) continue;
        bool empty;
        if (leave_out(r, cm.get(), upstream, keep_empty, skipped, empty)) continue;
        out += "pick " + g.hex(&id) + " " + subject_of(git_commit_message(cm.get())) + (empty ? " # empty" : "") + "\n";
    }
    skipped_advice(r, skipped);
    return out;
}

// ── --rebase-merges ──

// The labels of a todo list: one per commit, unique without regard to case.
struct Labels {
    Git& g;
    std::map<std::string, std::string> of;   // commit -> label
    std::set<std::string> taken;             // lowercased
    explicit Labels(Git& gi) : g(gi) {}
    static std::string lower(std::string s) {
        for (auto& ch : s) ch = (char)tolower((unsigned char)ch);
        return s;
    }
    bool used(const std::string& l) const { return taken.count(lower(l)) > 0; }
    void set(const std::string& hex, const std::string& l) {
        of[hex] = l;
        taken.insert(lower(l));
    }
    const std::string* find(const git_oid& id) const {
        auto f = of.find(g.hex(&id));
        return f == of.end() ? nullptr : &f->second;
    }
    // A commit's label: from the name wanted (letters and digits kept,
    // UTF-8 too, the rest a single dash; "-2"... when taken), or its short id.
    std::string get(const git_oid& id, const char* want) {
        if (const std::string* l = find(id)) return *l;
        std::string hex = g.hex(&id), l;
        if (!want) {
            l = g.abbrev(&id);
            for (size_t n = l.size() + 1; used(l) && n <= hex.size(); n++) l = hex.substr(0, n);
        } else {
            const size_t kMax = 250;
            std::string w = want;
            bool utf8 = true;
            for (size_t i = 0; i < w.size() && l.size() + 1 < kMax; i++) {
                unsigned char ch = (unsigned char)w[i];
                if ((ch < 0x80 && isalnum(ch)) || (!utf8 && ch >= 0x80)) {
                    l += (char)ch;
                } else if (ch >= 0x80) {
                    size_t len = (ch & 0xE0) == 0xC0 ? 2 : (ch & 0xF0) == 0xE0 ? 3 : (ch & 0xF8) == 0xF0 ? 4 : 0;
                    bool ok = len && i + len <= w.size();
                    for (size_t k = 1; ok && k < len; k++) ok = ((unsigned char)w[i + k] & 0xC0) == 0x80;
                    if (ok) {
                        if (l.size() + len > kMax) break;
                        l += w.substr(i, len);
                        i += len - 1;
                    } else {
                        utf8 = false;
                        l += (char)ch;
                    }
                } else if (!l.empty() && l.back() != '-') {
                    l += '-';
                }
            }
            if (l.empty()) l = "rev-" + g.abbrev(&id);
            bool full_hex = l.size() == hex.size() && l.find_first_not_of("0123456789abcdefABCDEF") == std::string::npos;
            if (full_hex || l == "#" || used(l)) {
                std::string stem = l;
                for (int k = 2;; k++) {
                    l = stem + "-" + std::to_string(k);
                    if (!used(l)) break;
                }
            }
        }
        set(hex, l);
        return l;
    }
};

// The todo list of `git rebase -r`: each branch picked after a reset to
// where it starts, labels for the commits merges and branches come back
// to, and the merges redone with merge -C.
std::string make_script_merges(Rb& r, const git_oid* base, const git_oid* head, const git_oid* restrict, bool reapply,
                               bool keep_empty, const git_oid* onto_base, bool cousins, bool root_with_onto) {
    Git& g = r.g;
    std::set<std::string> upstream;
    if (!reapply && base) upstream = upstream_patch_ids(r, base, head, restrict);
    std::vector<git_oid> commits = rebase_order(g, base, head, restrict);
    Labels labels(g);
    if (onto_base) labels.set(g.hex(onto_base), "onto");
    std::set<std::string> interesting, shown, child_seen;
    std::map<std::string, std::string> line;   // commit -> its todo line
    std::vector<git_oid> tips;
    bool skipped = false;
    auto oneline = [&](git_commit* cm) { return subject_of(git_commit_message(cm)); };
    // Each commit's line, and the labels of the branches merges bring in.
    for (auto& id : commits) {
        std::string hex = g.hex(&id);
        interesting.insert(hex);
        G<git_commit> cm;
        if (!lookup(g, &id, cm)) continue;
        bool empty;
        if (leave_out(r, cm.get(), upstream, keep_empty, skipped, empty)) continue;
        std::string subj = oneline(cm.get());
        unsigned np = git_commit_parentcount(cm.get());
        if (np < 2) {
            line[hex] = "pick " + hex + " " + subj + (empty ? " # empty" : "");
            continue;
        }
        // "Merge branch 'topic'" names the branch topic; a pull request,
        // what it came from; anything else, the whole subject.
        std::string want = subj;
        size_t q1, q2, from;
        if (starts(subj, "Merge ") && (q1 = subj.find('\'', 6)) != std::string::npos &&
            (q2 = subj.find('\'', q1 + 1)) != std::string::npos)
            want = subj.substr(q1 + 1, q2 - q1 - 1);
        else if (starts(subj, "Merge pull request ") && (from = subj.find(" from ", 19)) != std::string::npos)
            want = subj.substr(from + 6);
        std::string l = "merge -C " + hex;
        for (unsigned k = 1; k < np; k++) {
            git_oid p = *git_commit_parent_id(cm.get(), k);
            if (!interesting.count(g.hex(&p))) {
                l += " " + labels.get(p, nullptr);
                continue;
            }
            tips.push_back(p);
            l += " " + labels.get(p, want.c_str());
        }
        line[hex] = l + " # " + subj;
    }
    skipped_advice(r, skipped);
    // Commits more than one branch starts from, and HEAD as the last tip.
    for (size_t i = 0; i < commits.size(); i++) {
        G<git_commit> cm;
        if (!lookup(g, &commits[i], cm)) continue;
        for (unsigned k = 0; k < git_commit_parentcount(cm.get()); k++) {
            git_oid p = *git_commit_parent_id(cm.get(), k);
            if (!interesting.count(g.hex(&p))) continue;
            if (!child_seen.insert(g.hex(&p)).second) labels.get(p, "branch-point");
        }
        if (i + 1 == commits.size()) tips.push_back(commits[i]);
    }
    // Each tip's branch, back along first parents to what is already done.
    std::string out = "label onto\n";
    for (auto& tip : tips) {
        if (shown.count(g.hex(&tip))) continue;
        const std::string* tl = labels.find(tip);
        out += tl ? "\n# Branch " + *tl + "\n" : "\n";
        std::vector<git_oid> chain;
        git_oid cur = tip;
        bool at_root = false;
        while (interesting.count(g.hex(&cur)) && !shown.count(g.hex(&cur))) {
            chain.push_back(cur);
            G<git_commit> cm;
            if (!lookup(g, &cur, cm) || git_commit_parentcount(cm.get()) == 0) {
                at_root = true;
                break;
            }
            cur = *git_commit_parent_id(cm.get(), 0);
        }
        if (at_root) {
            out += std::string("reset ") + (cousins || root_with_onto ? "onto" : "[new root]") + "\n";
        } else {
            std::string to;
            if (const std::string* l = labels.find(cur)) to = *l;
            else if (!cousins) to = labels.get(cur, nullptr);
            if (to.empty() || to == "onto") {
                out += "reset onto\n";
            } else {
                G<git_commit> cm;
                out += "reset " + to + " # " + (lookup(g, &cur, cm) ? oneline(cm.get()) : std::string()) + "\n";
            }
        }
        for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
            std::string hex = g.hex(&*it);
            auto f = line.find(hex);
            if (f != line.end()) out += f->second + "\n";
            if (const std::string* l = labels.find(*it)) out += "label " + *l + "\n";
            shown.insert(hex);
        }
    }
    return out;
}

// fixup!/squash! commits moved after the commit they name (--autosquash).
void rearrange_squash(Rb& r, std::vector<Item>& v) {
    Git& g = r.g;
    std::vector<std::string> subj(v.size());
    std::map<std::string, size_t> by_subject, by_id;
    std::vector<std::vector<size_t>> after(v.size());
    std::vector<bool> moved(v.size(), false);
    for (size_t i = 0; i < v.size(); i++) {
        if (!v[i].commit) continue;
        G<git_commit> cm;
        if (!lookup(g, &v[i].id, cm)) continue;
        subj[i] = subject_of(git_commit_message(cm.get()));
        std::string s = subj[i];
        bool fix = false, squash = false;
        // "fixup! fixup! x" counts as "fixup! x".
        while (true) {
            if (starts(s, "fixup! ")) s = s.substr(7), fix = true;
            else if (starts(s, "squash! ")) s = s.substr(8), squash = !fix ? true : squash;
            else if (starts(s, "amend! ")) s = s.substr(7), fix = true;
            else break;
        }
        bool target_found = false;
        if (fix || squash) {
            size_t t = SIZE_MAX;
            auto bs = by_subject.find(s);
            if (bs != by_subject.end()) t = bs->second;
            else {
                for (auto& kv : by_id)
                    if (s.size() >= 4 && kv.first.compare(0, s.size(), s) == 0) t = kv.second;
            }
            if (t != SIZE_MAX) {
                v[i].cmd = starts(subj[i], "squash! ") ? C_SQUASH : C_FIXUP;
                after[t].push_back(i);
                moved[i] = true;
                target_found = true;
            }
        }
        if (!target_found) {
            by_subject.emplace(subj[i], i);
            by_id.emplace(g.hex(&v[i].id), i);
        }
    }
    std::vector<Item> out;
    std::function<void(size_t)> add = [&](size_t i) {
        out.push_back(v[i]);
        for (size_t k : after[i]) add(k);
    };
    for (size_t i = 0; i < v.size(); i++)
        if (!moved[i]) add(i);
    v.swap(out);
}

std::string state_ab(Git& g, const std::string& hexid) {
    git_oid id;
    return git_oid_fromstr(&id, hexid.c_str()) == 0 ? g.abbrev(&id) : hexid;
}

}   // namespace

bool commit_patch_id(Git& g, git_commit* cm, std::string& out) { return patch_id(g, cm, out); }

namespace {

const char kRebaseUsage[] =
    "usage: git rebase [-i] [options] [--exec <cmd>] [--onto <newbase> | --keep-base] [<upstream> [<branch>]]\n"
    "   or: git rebase [-i] [options] [--exec <cmd>] [--onto <newbase>] --root [<branch>]\n"
    "   or: git rebase --continue | --abort | --skip | --edit-todo\n"
    "\n"
    "    --[no-]onto <revision>\n"
    "                          rebase onto given branch instead of upstream\n"
    "    --[no-]keep-base      use the merge-base of upstream and branch as the current base\n"
    "    --no-verify           allow pre-rebase hook to run\n"
    "    --verify              opposite of --no-verify\n"
    "    -q, --[no-]quiet      be quiet. implies --no-stat\n"
    "    -v, --[no-]verbose    display a diffstat of what changed upstream\n"
    "    -n, --no-stat         do not show diffstat of what changed upstream\n"
    "    --stat                opposite of --no-stat\n"
    "    --[no-]signoff        add a Signed-off-by trailer to each commit\n"
    "    --[no-]committer-date-is-author-date\n"
    "                          make committer date match author date\n"
    "    --[no-]reset-author-date\n"
    "                          ignore author date and use current date\n"
    "    -C <n>                passed to 'git apply'\n"
    "    --[no-]ignore-whitespace\n"
    "                          ignore changes in whitespace\n"
    "    --[no-]whitespace <action>\n"
    "                          passed to 'git apply'\n"
    "    -f, --[no-]force-rebase\n"
    "                          cherry-pick all commits, even if unchanged\n"
    "    --no-ff               cherry-pick all commits, even if unchanged\n"
    "    --ff                  opposite of --no-ff\n"
    "    --continue            continue\n"
    "    --skip                skip current patch and continue\n"
    "    --abort               abort and check out the original branch\n"
    "    --quit                abort but keep HEAD where it is\n"
    "    --edit-todo           edit the todo list during an interactive rebase\n"
    "    --show-current-patch  show the patch file being applied or merged\n"
    "    --apply               use apply strategies to rebase\n"
    "    -m, --merge           use merging strategies to rebase\n"
    "    -i, --interactive     let the user edit the list of commits to rebase\n"
    "    --[no-]rerere-autoupdate\n"
    "                          update the index with reused conflict resolution if possible\n"
    "    --empty (drop|keep|ask)\n"
    "                          how to handle commits that become empty\n"
    "    --[no-]autosquash     move commits that begin with squash!/fixup! under -i\n"
    "    --[no-]update-refs    update branches that point to commits that are being rebased\n"
    "    -S, --[no-]gpg-sign[=<key-id>]\n"
    "                          GPG-sign commits\n"
    "    --[no-]autostash      automatically stash/stash pop before and after\n"
    "    -x, --[no-]exec <exec>\n"
    "                          add exec lines after each commit of the editable list\n"
    "    -r, --[no-]rebase-merges[=<mode>]\n"
    "                          try to rebase merges instead of skipping them\n"
    "    --[no-]fork-point     use 'merge-base --fork-point' to refine upstream\n"
    "    -s, --[no-]strategy <strategy>\n"
    "                          use the given merge strategy\n"
    "    -X, --[no-]strategy-option <option>\n"
    "                          pass the argument through to the merge strategy\n"
    "    --[no-]root           rebase all reachable commits up to the root(s)\n"
    "    --[no-]reschedule-failed-exec\n"
    "                          automatically re-schedule any `exec` that fails\n"
    "    --[no-]reapply-cherry-picks\n"
    "                          apply all changes, even those already present upstream\n"
    "\n";

}   // namespace

// ── shared with git pull ──

// git merge-base --fork-point: the commit where head forked from what the
// ref's reflog says it once was.
bool fork_point_of(Git& g, const std::string& refname, const git_oid* head, git_oid& out) {
    G<git_reference> ref;
    if (git_reference_dwim(ref.out(), g.repo, refname.c_str()) < 0) return false;
    std::vector<git_oid> entries;
    G<git_reflog> log;
    if (git_reflog_read(log.out(), g.repo, git_reference_name(ref.get())) == 0) {
        size_t n = git_reflog_entrycount(log.get());
        for (size_t i = n; i-- > 0;) {
            const git_reflog_entry* e = git_reflog_entry_byindex(log.get(), i);
            if (i == n - 1 && !git_oid_is_zero(git_reflog_entry_id_old(e))) entries.push_back(*git_reflog_entry_id_old(e));
            entries.push_back(*git_reflog_entry_id_new(e));
        }
    }
    G<git_object> tip;
    if (entries.empty() && git_reference_peel(tip.out(), ref.get(), GIT_OBJECT_COMMIT) == 0)
        entries.push_back(*git_object_id(tip.get()));
    std::vector<git_oid> in{*head};
    for (auto& e : entries) {
        G<git_commit> tmp;
        bool dup = false;
        for (size_t k = 1; k < in.size(); k++)
            if (git_oid_equal(&in[k], &e)) dup = true;
        if (!dup && lookup(g, &e, tmp)) in.push_back(e);
    }
    if (in.size() < 2) return false;
    git_oidarray bases = {nullptr, 0};
    bool ok = false;
    if (git_merge_bases_many(&bases, g.repo, in.size(), in.data()) == 0 && bases.count == 1) {
        for (size_t i = 1; i < in.size(); i++)
            if (git_oid_equal(&in[i], &bases.ids[0])) ok = true;
        if (ok) out = bases.ids[0];
    }
    git_oidarray_dispose(&bases);
    return ok;
}

// git's require_clean_work_tree: "cannot <action>: You have unstaged changes."
bool clean_work_tree(Git& g, const std::string& action, bool hint) {
    bool unstaged, staged;
    dirty(g, unstaged, staged);
    if (unstaged) g.c.err += "error: cannot " + action + ": You have unstaged changes.\n";
    if (staged)
        g.c.err += unstaged ? "error: additionally, your index contains uncommitted changes.\n"
                            : "error: cannot " + action + ": Your index contains uncommitted changes.\n";
    if ((unstaged || staged) && hint) g.c.err += "error: Please commit or stash them.\n";
    return !unstaged && !staged;
}

// ── for git status and git branch ──

RebaseInfo rebase_info(Git& g) {
    RebaseInfo r;
    std::string d = "rebase-merge";
    if (vfs::exists(g.gitdir + "/rebase-apply/rebasing")) d = "rebase-apply", r.apply = true;
    else if (!vfs::is_dir(g.gitdir + "/rebase-merge")) return r;
    r.active = true;
    std::string hn = trim(g.read_git_file(d + "/head-name"));
    git_oid id;
    if (starts(hn, "refs/heads/")) r.branch = hn.substr(11);
    else if (starts(hn, "refs/")) r.branch = hn;
    else if (git_oid_fromstr(&id, hn.c_str()) == 0) r.branch = g.abbrev(&id);
    r.onto = state_ab(g, trim(g.read_git_file(d + "/onto")));
    return r;
}

std::string rebase_todo_text(Git& g) {
    auto lines = [&](const char* f, std::vector<std::string>& v) {
        if (!vfs::exists(g.gitdir + "/rebase-merge/" + f)) return false;
        for (auto& l0 : split(g.read_git_file(std::string("rebase-merge/") + f), '\n', false)) {
            if (starts(l0, "#")) continue;
            std::string l = trim(l0);
            if (l.empty()) continue;
            if (!starts(l, "exec ") && !starts(l, "x ") && !starts(l, "label ") && !starts(l, "l ")) {
                size_t a = l.find(' ');
                if (a != std::string::npos) {
                    size_t b = l.find(' ', a + 1);
                    std::string name = l.substr(a + 1, b == std::string::npos ? std::string::npos : b - a - 1);
                    git_object* o = g.rev(name);
                    if (o) {
                        l = l.substr(0, a + 1) + g.abbrev(git_object_id(o)) + (b == std::string::npos ? " " : l.substr(b));
                        git_object_free(o);
                    }
                }
            }
            v.push_back(l);
        }
        return true;
    };
    std::vector<std::string> done, todo;
    std::string o;
    lines("done", done);
    if (!lines("git-rebase-todo", todo)) o += "git-rebase-todo is missing.\n";
    if (done.empty()) {
        o += "No commands done.\n";
    } else {
        size_t n = done.size();
        o += n == 1 ? "Last command done (1 command done):\n"
                    : "Last commands done (" + std::to_string(n) + " commands done):\n";
        for (size_t i = n > 2 ? n - 2 : 0; i < n; i++) o += "   " + done[i] + "\n";
        if (n > 2) {
            std::string path = g.gitdir + "/rebase-merge/done";
            if (g.cwd == g.workdir && g.gitdir == (g.workdir == "/" ? "/.git" : g.workdir + "/.git"))
                path = ".git/rebase-merge/done";
            o += "  (see more in file " + path + ")\n";
        }
    }
    if (todo.empty()) {
        o += "No commands remaining.\n";
    } else {
        size_t n = todo.size();
        o += n == 1 ? "Next command to do (1 remaining command):\n"
                    : "Next commands to do (" + std::to_string(n) + " remaining commands):\n";
        for (size_t i = 0; i < 2 && i < n; i++) o += "   " + todo[i] + "\n";
        o += "  (use \"git rebase --edit-todo\" to view and edit)\n";
    }
    return o;
}

// ── git rebase ──

int Git::cmd_rebase(std::vector<std::string> a) {
    enum { NONE, CONTINUE, SKIP, ABORT, QUIT, EDIT_TODO, SHOW_PATCH } act = NONE;
    std::string onto_name, strategy;
    std::vector<std::string> xopts, execs, pos;
    bool quiet = false, verbose = false, force = false, interactive = false, root = false, autostash = false;
    bool signoff = false, cdate = false, ignore_date = false, keep_base = false, stat = false;
    int fork_point = -1, reapply = -1, autosquash = -1, keep_empty = 1, reschedule = -1, update_refs = -1;
    int rebase_merges = -1, cousins = -1;
    std::string empty_opt;
    bool dashdash = false;
    // The backend: 0 not chosen yet, 1 apply (git am), 2 merge.
    int type = 0;
    bool am_opts = false, ignore_ws = false;   // --whitespace, -C: git am's options
    const char* clash = "apply options and merge options cannot be used together";
    for (size_t i = 0; i < a.size(); i++) {
        const std::string& s = a[i];
        std::string v;
        if (dashdash || s.empty() || s[0] != '-' || s == "-") {
            pos.push_back(s);
            continue;
        }
        if (s == "--") dashdash = true;
        else if (s == "-h") {
            c.out += kRebaseUsage;
            return 129;
        } else if (s == "--continue") act = CONTINUE;
        else if (s == "--skip") act = SKIP;
        else if (s == "--abort") act = ABORT;
        else if (s == "--quit") act = QUIT;
        else if (s == "--edit-todo") act = EDIT_TODO;
        else if (s == "--show-current-patch") act = SHOW_PATCH;
        else if (take_value(a, i, "", "--onto", v)) onto_name = v;
        else if (s == "--keep-base") keep_base = true;
        else if (s == "--no-keep-base") keep_base = false;
        else if (s == "-q" || s == "--quiet") quiet = true, verbose = false;
        else if (s == "-v" || s == "--verbose") verbose = true, quiet = false, stat = true;
        else if (s == "--stat") stat = true;
        else if (s == "-n" || s == "--no-stat") stat = false;
        else if (s == "-f" || s == "--force-rebase" || s == "--no-ff") force = true;
        else if (s == "--ff") force = false;
        else if (s == "-i" || s == "--interactive" || s == "-m" || s == "--merge") {
            if (type == 1) return fatal(clash);
            type = 2;
            if (s == "-i" || s == "--interactive") interactive = true;
        } else if (s == "--apply") {
            if (type == 2) return fatal(clash);
            type = 1;
        }
        else if (s == "--root") root = true;
        else if (s == "--autostash") autostash = true;
        else if (s == "--no-autostash") autostash = false;
        else if (s == "--fork-point") fork_point = 1;
        else if (s == "--no-fork-point") fork_point = 0;
        else if (s == "--reapply-cherry-picks") reapply = 1;
        else if (s == "--no-reapply-cherry-picks") reapply = 0;
        else if (s == "--autosquash") autosquash = 1;
        else if (s == "--no-autosquash") autosquash = 0;
        else if (s == "-k" || s == "--keep-empty" || s == "--no-keep-empty") {
            if (type == 1) return fatal((s == "-k" ? std::string("--keep-empty") : s) + " requires the merge backend");
            type = 2;
            keep_empty = s == "--no-keep-empty" ? 0 : 1;
        }
        else if (s == "--signoff") signoff = true;
        else if (s == "--committer-date-is-author-date") cdate = true;
        else if (s == "--ignore-date" || s == "--reset-author-date") ignore_date = true;
        else if (s == "--reschedule-failed-exec") reschedule = 1;
        else if (s == "--no-reschedule-failed-exec") reschedule = 0;
        else if (take_value(a, i, "", "--empty", v)) empty_opt = v;
        else if (take_value(a, i, "-x", "--exec", v)) execs.push_back(v);
        else if (take_value(a, i, "-X", "--strategy-option", v)) xopts.push_back(v);
        else if (take_value(a, i, "-s", "--strategy", v)) strategy = v;
        else if (s == "--no-verify" || s == "--verify" || s == "--no-gpg-sign" || s == "--rerere-autoupdate" ||
                 s == "--no-rerere-autoupdate" || s == "--allow-empty-message")
            ;
        else if (take_value(a, i, "", "--whitespace", v) || take_value(a, i, "-C", "", v)) am_opts = true;
        else if (s == "--ignore-whitespace") ignore_ws = true;
        else if (s == "--no-ignore-whitespace") ignore_ws = false;
        else if (s == "-r" || s == "--rebase-merges") rebase_merges = 1;
        else if (starts(s, "--rebase-merges=")) {
            std::string m = s.substr(16);
            if (m == "rebase-cousins") rebase_merges = 1, cousins = 1;
            else if (m == "no-rebase-cousins") rebase_merges = 1, cousins = 0;
            else return fatal("Unknown rebase-merges mode: " + m);
        } else if (s == "--no-rebase-merges") rebase_merges = 0;
        else if (s == "--update-refs") update_refs = 1;
        else if (s == "--no-update-refs") update_refs = 0;
        else if (s == "-S" || starts(s, "--gpg-sign"))
            return fatal("OpenCodeNX's git can't sign commits");
        else {
            c.err += "error: unknown option `" + s.substr(s.find_first_not_of('-')) + "'\n";
            c.err += kRebaseUsage;
            return 129;
        }
    }
    if (!open()) return 128;
    Rb r(*this);
    if (c.sh->isset("GIT_REFLOG_ACTION") && !c.sh->get("GIT_REFLOG_ACTION").empty()) r.action = c.sh->get("GIT_REFLOG_ACTION");
    if (vfs::exists(gitdir + "/rebase-apply/applying")) return fatal("It looks like 'git am' is in progress. Cannot rebase.");
    bool apply_state = vfs::is_dir(gitdir + "/rebase-apply");
    if (apply_state) r.sd = "rebase-apply";
    bool in_progress = apply_state || vfs::is_dir(gitdir + "/rebase-merge");
    if (act != NONE && !in_progress) return fatal("No rebase in progress?");
    if (act != NONE && a.size() != 1) {
        c.err += kRebaseUsage;
        return 129;
    }
    if (act == EDIT_TODO && apply_state) return fatal("The --edit-todo action can only be used during interactive rebase.");
    if (act == SHOW_PATCH && apply_state) return am_rebase_show(*this);
    if (act == EDIT_TODO) {
        std::string t = strip_space(rd(r, "git-rebase-todo"));
        std::vector<Item> old;
        parse_todo(r, t, old);
        c.err.clear();
        wr(r, "git-rebase-todo", todo_text(*this, old, 0, true) + todo_help(count_commands(old), "", ""));
        if (launch_editor(*this, gitdir + "/rebase-merge/git-rebase-todo", true) != 0) return 1;
        std::string edited = strip_space(rd(r, "git-rebase-todo"));
        std::vector<Item> v;
        if (!parse_todo(r, edited, v)) {
            c.err += "You can fix this with 'git rebase --edit-todo' and then run 'git rebase --continue'.\n"
                     "Or you can abort the rebase with 'git rebase --abort'.\n";
            return 1;
        }
        wr(r, "git-rebase-todo", todo_text(*this, v, 0, false));
        sync_update_refs(r, v);
        return 0;
    }
    if (act == SHOW_PATCH) return cmd_log({"REBASE_HEAD", "--"}, true);
    if (act == QUIT) {
        std::string as = rd1(r, "autostash");
        if (!as.empty()) apply_autostash(*this, as, false);
        remove_state(*this);
        return 0;
    }
    if (act == ABORT) {
        std::string head_name = rd1(r, "head-name"), orig = rd1(r, "orig-head");
        git_oid oid;
        if (git_oid_fromstr(&oid, orig.c_str()) < 0) return fatal("could not read orig-head");
        std::string msg = reflog_message(r, "abort", "returning to " + (starts(head_name, "refs/") ? head_name : orig));
        if (!reset_to(*this, &oid, true)) return fatal("could not move back to " + orig);
        if (starts(head_name, "refs/")) {
            G<git_reference> br, out;
            if (!(git_reference_lookup(br.out(), repo, head_name.c_str()) == 0 && git_reference_target(br.get()) &&
                  git_oid_equal(git_reference_target(br.get()), &oid))) {
                c.before_write(gitdir + "/" + head_name);
                git_reference_create(out.out(), repo, head_name.c_str(), &oid, 1, msg.c_str());
            }
            G<git_reference> sym;
            c.before_write(gitdir + "/HEAD");
            git_reference_symbolic_create(sym.out(), repo, "HEAD", head_name.c_str(), 1, msg.c_str());
        } else {
            detach_head(*this, &oid, msg);
        }
        finish_merge_state();
        delete_ref(*this, "REBASE_HEAD");
        apply_state_autostash(r);
        remove_state(*this);
        return 0;
    }
    if (act == CONTINUE || act == SKIP) {
        G<git_commit> h;
        if (!head_commit(h)) return fatal("Cannot read HEAD");
        if (act == SKIP) {
            if (!reset_to(*this, git_commit_id(h.get()), true)) return fatal("could not discard worktree changes");
            finish_merge_state();
        } else {
            // git refreshes the index (naming each unmerged path) first.
            G<git_index> idx;
            if (git_repository_index(idx.out(), repo) == 0 && git_index_has_conflicts(idx.get())) {
                std::string last;
                for (size_t i = 0, n = git_index_entrycount(idx.get()); i < n; i++) {
                    const git_index_entry* e = git_index_get_byindex(idx.get(), i);
                    if (!e || git_index_entry_stage(e) == 0 || last == e->path) continue;
                    last = e->path;
                    c.out += last + ": needs merge\n";
                }
            }
            bool unstaged, staged;
            dirty(*this, unstaged, staged);
            if (unstaged) {
                c.out += "You must edit all merge conflicts and then\nmark them as resolved using git add\n";
                return 1;
            }
        }
        if (apply_state) {
            AmRebase ao;
            ao.action = reflog_message(r, "pick");
            ao.cdate = has(r, "cdate_is_adate");
            ao.ignore_date = has(r, "ignore_date");
            if (am_rebase_resume(*this, act == SKIP ? "skip" : "continue", ao)) return 1;
            return finish_apply(r);
        }
        return sequencer_continue(r);
    }
    if (in_progress) {
        std::string d = apply_state ? "rebase-apply" : "rebase-merge";
        return fatal("It seems that there is already a " + d + " directory, and\n"
                     "I wonder if you are in the middle of another rebase.  If that is the\n"
                     "case, please try\n\tgit rebase (--continue | --abort | --skip)\n"
                     "If that is not the case, please\n\trm -fr \".git/" + d + "\"\n"
                     "and run me again.  I am stopping in case you still have something\nvaluable there.\n");
    }
    // The backend, as git picks it: options only the merge backend has
    // choose it, and say so when --apply was asked for.
    auto imply_merge = [&](const std::string& opt) {
        if (type == 1) return fatal(opt + " requires the merge backend"), false;
        type = 2;
        return true;
    };
    if (!empty_opt.empty() && !imply_merge("--empty")) return 128;
    if (reapply >= 0 && !imply_merge(reapply ? "--reapply-cherry-picks" : "--no-reapply-cherry-picks")) return 128;
    if (!execs.empty() && !imply_merge("--exec")) return 128;
    if (type == 2 && ignore_ws) xopts.push_back("ignore-space-change");
    if ((!strategy.empty() || !xopts.empty()) && !imply_merge("--strategy")) return 128;
    if (root && onto_name.empty() && !imply_merge("--root without --onto")) return 128;
    if (am_opts || type == 1) {
        if (type == 2) return fatal(clash);
        auto on = [&](const char* key) {
            std::string v = cfg_str(key);
            for (auto& ch : v) ch = (char)tolower((unsigned char)ch);
            return v == "true" || v == "yes" || v == "on" || v == "1" || v == "rebase-cousins" || v == "no-rebase-cousins";
        };
        if (rebase_merges < 0 && on("rebase.rebaseMerges"))
            return fatal("apply options are incompatible with rebase.rebaseMerges.  Consider adding --no-rebase-merges");
        if (update_refs < 0 && on("rebase.updateRefs"))
            return fatal("apply options are incompatible with rebase.updateRefs.  Consider adding --no-update-refs");
        type = 1;
    }
    if (update_refs == 1 && !imply_merge("--update-refs")) return 128;
    if (rebase_merges == 1 && !imply_merge("--rebase-merges")) return 128;
    if (autosquash == 1 && !imply_merge("--autosquash")) return 128;
    if (type == 0) {
        std::string be = cfg_str("rebase.backend");
        for (auto& ch : be) ch = (char)tolower((unsigned char)ch);
        if (be.empty() || be == "merge") type = 2;
        else if (be == "apply") type = 1;
        else return fatal("Unknown rebase backend: " + cfg_str("rebase.backend"));
        if (type == 2 && ignore_ws) xopts.push_back("ignore-space-change");
    }
    if (reschedule > 0 && type != 2) return fatal("--reschedule-failed-exec requires --exec or --interactive");
    bool apply = type == 1;
    if (apply) {
        update_refs = 0;
        rebase_merges = 0;
    }
    if (empty_opt.empty()) empty_opt = interactive ? "stop" : !execs.empty() ? "keep" : "drop";
    if (empty_opt == "ask") empty_opt = "stop";
    if (empty_opt != "drop" && empty_opt != "keep" && empty_opt != "stop")
        return fatal("unrecognized empty type '" + empty_opt + "'; valid values are \"drop\", \"keep\", and \"stop\".");
    if (autosquash < 0) autosquash = interactive && cfg_bool("rebase.autoSquash", false) ? 1 : 0;
    if (!interactive) autosquash = 0;   // git 2.43: --autosquash only with -i
    if (reschedule < 0) reschedule = cfg_bool("rebase.rescheduleFailedExec", false) ? 1 : 0;
    if (update_refs < 0) update_refs = cfg_bool("rebase.updateRefs", false) ? 1 : 0;
    if (rebase_merges < 0 || (rebase_merges == 1 && cousins < 0)) {
        // rebase.rebaseMerges: true, false, rebase-cousins or no-rebase-cousins.
        std::string v = cfg_str("rebase.rebaseMerges");
        for (auto& ch : v) ch = (char)tolower((unsigned char)ch);
        bool on = v == "true" || v == "yes" || v == "on" || v == "1" || v == "rebase-cousins" || v == "no-rebase-cousins";
        if (rebase_merges < 0) rebase_merges = on ? 1 : 0;
        if (cousins < 0) cousins = v == "rebase-cousins" ? 1 : 0;
    }
    bool onto_given = !onto_name.empty();
    if (!autostash) autostash = cfg_bool("rebase.autoStash", false);
    if (signoff || cdate || ignore_date) force = true;
    if (keep_base && root) return fatal("options '--keep-base' and '--root' cannot be used together");
    if (keep_base && !onto_name.empty()) return fatal("options '--keep-base' and '--onto' cannot be used together");
    if (pos.size() > 2) {
        c.err += kRebaseUsage;
        return 129;
    }
    // Upstream.
    std::string upstream_name;
    G<git_commit> upstream, onto, orig_head;
    git_oid squash_onto{};
    bool have_squash_onto = false;
    if (!root) {
        if (pos.empty()) {
            std::string cur = head_name();
            std::string up;
            if (!cur.empty()) {
                std::string remote = cfg_str("branch." + cur + ".remote"), merge = cfg_str("branch." + cur + ".merge");
                if (!merge.empty()) {
                    if (remote == "." ) up = merge;
                    else if (!remote.empty()) {
                        git_buf b = GIT_BUF_INIT;
                        if (git_branch_upstream_name(&b, repo, ("refs/heads/" + cur).c_str()) == 0) up.assign(b.ptr, b.size);
                        git_buf_dispose(&b);
                    }
                }
            }
            if (up.empty()) {
                c.out += std::string(cur.empty() ? "You are not currently on a branch."
                                                 : "There is no tracking information for the current branch.") +
                         "\nPlease specify which branch you want to rebase against.\nSee git-rebase(1) for details.\n\n"
                         "    git rebase '<branch>'\n\n";
                if (!cur.empty()) {
                    std::string remote = cfg_str("branch." + cur + ".remote");
                    c.out += "If you wish to set tracking information for this branch you can do so with:\n\n"
                             "    git branch --set-upstream-to=" + (remote.empty() ? std::string("<remote>") : remote) +
                             "/<branch> " + cur + "\n\n";
                }
                return 1;
            }
            upstream_name = up;
            if (fork_point < 0) fork_point = 1;
        } else {
            upstream_name = pos[0] == "-" ? "@{-1}" : pos[0];
            pos.erase(pos.begin());
        }
        if (!commit_of(upstream_name, upstream, false)) return fatal("invalid upstream '" + upstream_name + "'");
    } else {
        if (onto_name.empty()) {
            // A commit with the empty tree that the root commits replay onto.
            G<git_signature> who;
            if (!signature(true, who)) return 128;
            git_oid empty_tree;
            G<git_tree> et;
            git_oid_fromstr(&empty_tree, "4b825dc642cb6eb9a060e54bf8d69288fbee4904");
            G<git_treebuilder> tb;
            git_treebuilder_new(tb.out(), repo, nullptr);
            git_treebuilder_write(&empty_tree, tb.get());
            git_tree_lookup(et.out(), repo, &empty_tree);
            if (git_commit_create(&squash_onto, repo, nullptr, who.get(), who.get(), nullptr, "", et.get(), 0, nullptr) < 0)
                return gfail();
            have_squash_onto = true;
            onto_name = hex(&squash_onto);
        }
        if (pos.size() > 1) pos.resize(1);
    }
    if (pos.size() > 1) {
        c.err += kRebaseUsage;
        return 129;
    }
    // Onto.
    git_oid branch_base{};
    bool have_branch_base = false;
    if (keep_base) onto_name = upstream_name + "...";
    else if (onto_name.empty()) onto_name = upstream_name;
    // The branch: the one named, or HEAD.
    std::string head_name_s, branch_name, switch_to;
    if (!pos.empty()) {
        branch_name = switch_to = pos[0];
        G<git_reference> ref;
        if (git_reference_lookup(ref.out(), repo, ("refs/heads/" + branch_name).c_str()) == 0) {
            head_name_s = "refs/heads/" + branch_name;
            G<git_object> o;
            if (git_reference_peel(o.out(), ref.get(), GIT_OBJECT_COMMIT) == 0)
                git_commit_lookup(orig_head.out(), repo, git_object_id(o.get()));
        } else {
            commit_of(branch_name, orig_head, false);
        }
        if (!orig_head) return fatal("no such branch/commit '" + branch_name + "'");
    } else {
        G<git_reference> h;
        if (git_reference_lookup(h.out(), repo, "HEAD") < 0) return fatal("No such ref: HEAD");
        if (git_reference_type(h.get()) == GIT_REFERENCE_SYMBOLIC) {
            head_name_s = git_reference_symbolic_target(h.get());
            branch_name = starts(head_name_s, "refs/heads/") ? head_name_s.substr(11) : head_name_s;
        } else {
            branch_name = "HEAD";
        }
        if (!head_commit(orig_head)) return fatal("Could not resolve HEAD to a commit");
    }
    size_t dots = onto_name.find("...");
    if (dots != std::string::npos) {
        std::string l = onto_name.substr(0, dots), rr = onto_name.substr(dots + 3);
        G<git_commit> lc, rc;
        bool okl = commit_of(l.empty() ? "HEAD" : l, lc, false), okr = commit_of(rr.empty() ? "HEAD" : rr, rc, false);
        git_oidarray bases = {nullptr, 0};
        if (okl && okr) git_merge_bases(&bases, repo, git_commit_id(lc.get()), git_commit_id(rc.get()));
        if (bases.count != 1) {
            git_oidarray_dispose(&bases);
            return fatal(keep_base ? "'" + upstream_name + "': need exactly one merge base with branch"
                                   : "'" + onto_name + "': need exactly one merge base");
        }
        git_commit_lookup(onto.out(), repo, &bases.ids[0]);
        git_oidarray_dispose(&bases);
    } else if (!commit_of(onto_name, onto, false)) {
        return fatal("Does not point to a valid commit '" + onto_name + "'");
    }
    if (keep_base && reapply < 0) reapply = 1;
    if (reapply < 0) reapply = 0;
    {
        git_oidarray bases = {nullptr, 0};
        if (git_merge_bases(&bases, repo, git_commit_id(onto.get()), git_commit_id(orig_head.get())) == 0 && bases.count == 1) {
            git_oid_cpy(&branch_base, &bases.ids[0]);
            have_branch_base = true;
        }
        git_oidarray_dispose(&bases);
    }
    // --fork-point: where the branch forked from the upstream's reflog.
    G<git_commit> restrict_rev;
    git_oid fp;
    if (fork_point > 0 && upstream && fork_point_of(*this, upstream_name, git_commit_id(orig_head.get()), fp))
        git_commit_lookup(restrict_rev.out(), repo, &fp);
    // A clean work tree, or one stashed away.
    r.quiet = quiet;
    r.verbose = verbose;
    git_oid stash_id{};
    bool stashed = false;
    if (autostash) {
        bool unstaged, staged;
        dirty(*this, unstaged, staged);
        if (unstaged || staged) {
            stashed = create_autostash(r, stash_id);
            if (!stashed && (unstaged || staged)) return 128;
        }
    }
    auto finish_up_to_date = [&]() {
        if (stashed) apply_autostash(*this, hex(&stash_id));
        return 0;
    };
    if (!require_clean(*this, true)) return 1;
    // Already on top of onto, in a straight line: nothing to replay.
    bool allow_preemptive_ff = !interactive && execs.empty();
    if (allow_preemptive_ff && have_branch_base && git_oid_equal(&branch_base, git_commit_id(onto.get())) &&
        (!restrict_rev || git_oid_equal(git_commit_id(restrict_rev.get()), &branch_base)) && upstream) {
        git_oidarray mb = {nullptr, 0};
        bool ff = git_merge_bases(&mb, repo, git_commit_id(upstream.get()), git_commit_id(orig_head.get())) == 0 &&
                  mb.count == 1 && git_oid_equal(&mb.ids[0], git_commit_id(onto.get()));
        git_oidarray_dispose(&mb);
        if (ff) {
            // Linear: no merges between onto and the branch.
            G<git_revwalk> w;
            git_revwalk_new(w.out(), repo);
            git_revwalk_push(w.get(), git_commit_id(orig_head.get()));
            git_revwalk_hide(w.get(), git_commit_id(onto.get()));
            git_oid id;
            while (git_revwalk_next(&id, w.get()) == 0) {
                G<git_commit> cm;
                if (lookup(*this, &id, cm) && git_commit_parentcount(cm.get()) > 1) ff = false;
            }
        }
        if (ff) {
            if (!force) {
                if (!switch_to.empty()) {
                    std::string msg = r.action + ": checkout " + switch_to;
                    if (!checkout_to(*this, (git_object*)orig_head.get(), false, "checkout"))
                        return error("could not switch to " + switch_to);
                    if (!head_name_s.empty()) {
                        G<git_reference> sym;
                        c.before_write(gitdir + "/HEAD");
                        git_reference_symbolic_create(sym.out(), repo, "HEAD", head_name_s.c_str(), 1, msg.c_str());
                    } else {
                        detach_head(*this, git_commit_id(orig_head.get()), msg);
                    }
                }
                if (!quiet) {
                    if (branch_name == "HEAD") c.out += "HEAD is up to date.\n";
                    else c.out += "Current branch " + branch_name + " is up to date.\n";
                }
                return finish_up_to_date();
            }
            if (!quiet) {
                if (branch_name == "HEAD") c.out += "HEAD is up to date, rebase forced.\n";
                else c.out += "Current branch " + branch_name + " is up to date, rebase forced.\n";
            }
        }
    }
    if (stat) {
        if (verbose) {
            if (!have_branch_base) c.out += "Changes to " + hex(git_commit_id(onto.get())) + ":\n";
            else c.out += "Changes from " + hex(&branch_base) + " to " + hex(git_commit_id(onto.get())) + ":\n";
        }
        G<git_tree> ta, tb;
        G<git_commit> bb;
        if (have_branch_base && lookup(*this, &branch_base, bb)) git_commit_tree(ta.out(), bb.get());
        git_commit_tree(tb.out(), onto.get());
        LogOpts lo;
        G<git_diff> d(diff_trees(ta.get(), tb.get(), lo, true));
        std::vector<FileStat> fs;
        if (d) stats(d.get(), fs);
        if (!fs.empty()) c.out += stat_text(fs) + summary_text(fs);
    }
    if (apply) {
        // git rebase --apply: HEAD to onto, then the branch's commits as
        // format-patch mails, made again by git am.
        r.sd = "rebase-apply";
        if (!quiet) c.out += "First, rewinding head to replay your work on top of it...\n";
        const git_oid* onto_id = git_commit_id(onto.get());
        const git_oid* orig_id = git_commit_id(orig_head.get());
        if (!checkout_to(*this, (git_object*)onto.get(), false, "checkout")) {
            flush_err(*this);
            if (stashed) apply_autostash(*this, hex(&stash_id));
            return fatal("Could not detach HEAD");
        }
        write_orig_head(*this, orig_id);
        if (!detach_head(*this, onto_id, reflog_message(r, "start", "checkout " + onto_name)))
            return fatal("Could not detach HEAD");
        if (have_branch_base && git_oid_equal(&branch_base, orig_id)) {
            c.out += "Fast-forwarded " + branch_name + " to " + onto_name + ".\n";
            if (!move_to_original_branch(r, head_name_s.empty() ? "detached HEAD" : head_name_s, hex(onto_id), onto_id))
                return 1;
            if (stashed) apply_autostash(*this, hex(&stash_id));
            return 0;
        }
        // format-patch --cherry-pick --right-only <left>...<branch>: no
        // merges, nothing the other side already has.
        const git_oid* left = root ? onto_id : restrict_rev ? git_commit_id(restrict_rev.get()) : git_commit_id(upstream.get());
        std::set<std::string> up = upstream_patch_ids(r, left, orig_id, nullptr);
        std::vector<std::string> mails;
        for (auto& id : rebase_order(*this, left, orig_id, nullptr)) {
            G<git_commit> cm;
            if (!lookup(*this, &id, cm) || git_commit_parentcount(cm.get()) > 1) continue;
            std::string pid;
            if (!up.empty() && !commit_is_empty(cm.get()) && patch_id(*this, cm.get(), pid) && up.count(pid)) continue;
            std::string out, err;
            out.swap(c.out);
            err.swap(c.err);
            int rc = cmd_format_patch({"-k", "--stdout", "--full-index", "--no-renames", "--no-cover-letter", "--no-base",
                                       "--no-signature", "-1", hex(&id)});
            std::string mail;
            mail.swap(c.out);
            c.out.swap(out);
            c.err.swap(err);
            if (rc) return error("could not generate todo list");
            mails.push_back(mail);
        }
        c.before_write(gitdir + "/rebase-apply");
        vfs::mkdirs(gitdir + "/rebase-apply");
        wr(r, "head-name", (head_name_s.empty() ? std::string("detached HEAD") : head_name_s) + "\n");
        wr(r, "onto", hex(onto_id) + "\n");
        wr(r, "orig-head", hex(orig_id) + "\n");
        if (verbose) wr(r, "verbose", "");
        if (signoff) wr(r, "signoff", "--signoff\n");
        if (cdate) wr(r, "cdate_is_adate", "");
        if (ignore_date) wr(r, "ignore_date", "");
        if (stashed) wr(r, "autostash", hex(&stash_id) + "\n");
        AmRebase ao;
        ao.quiet = quiet;
        ao.signoff = signoff;
        ao.cdate = cdate;
        ao.ignore_date = ignore_date;
        ao.action = reflog_message(r, "pick");
        if (am_rebase_start(*this, mails, ao)) {
            // git rebase's own state marks -q with an empty file, which
            // git am then reads as not quiet.
            if (quiet) wr(r, "quiet", "");
            return 1;
        }
        return finish_apply(r);
    }
    // The state directory and the todo list.
    r.signoff = signoff;
    r.cdate = cdate;
    r.ignore_date = ignore_date;
    r.allow_ff = !force;
    r.xopts = xopts;
    r.strategy = strategy;
    r.reschedule_exec = reschedule == 1;
    r.keep_redundant = empty_opt == "keep";
    r.drop_redundant = empty_opt == "drop";
    r.have_squash_onto = have_squash_onto;
    r.squash_onto = squash_onto;
    vfs::mkdirs(gitdir + "/rebase-merge");
    write_opts(r, head_name_s.empty() ? "detached HEAD" : head_name_s, git_commit_id(onto.get()),
               git_commit_id(orig_head.get()));
    wr(r, "interactive", "");
    if (stashed) wr(r, "autostash", hex(&stash_id) + "\n");
    if (have_squash_onto) wr(r, "squash-onto", hex(&squash_onto) + "\n");
    auto bail = [&](int rc) {
        if (stashed) apply_autostash(*this, hex(&stash_id));
        remove_state(*this);
        return rc;
    };
    const git_oid* base = upstream ? git_commit_id(upstream.get()) : git_commit_id(onto.get());
    std::string revs = upstream ? abbrev(base) + ".." + abbrev(git_commit_id(orig_head.get()))
                                : abbrev(git_commit_id(orig_head.get()));
    std::string script;
    if (rebase_merges == 1) {
        // "onto" stands for where the branch and upstream meet.
        git_oid mb;
        bool have_mb = git_merge_base(&mb, repo, root ? git_commit_id(onto.get()) : base, git_commit_id(orig_head.get())) == 0;
        script = make_script_merges(r, base, git_commit_id(orig_head.get()),
                                    restrict_rev ? git_commit_id(restrict_rev.get()) : nullptr, reapply == 1, keep_empty == 1,
                                    have_mb ? &mb : nullptr, cousins == 1, root && onto_given);
    } else {
        script = make_script(r, base, git_commit_id(orig_head.get()),
                             restrict_rev ? git_commit_id(restrict_rev.get()) : nullptr, reapply == 1, keep_empty == 1);
    }
    std::vector<Item> todo;
    parse_todo(r, script, todo);
    c.err.clear();
    if (todo.empty()) {
        Item it;
        it.cmd = C_NOOP;
        todo.push_back(it);
    }
    if (update_refs == 1) {
        G<git_reference> h;
        std::string head_ref;
        if (git_reference_lookup(h.out(), repo, "HEAD") == 0 && git_reference_type(h.get()) == GIT_REFERENCE_SYMBOLIC)
            head_ref = git_reference_symbolic_target(h.get());
        add_update_refs(r, todo, head_ref);
    }
    if (autosquash == 1) rearrange_squash(r, todo);
    if (!execs.empty()) {
        // An exec after each pick (after the last fixup/squash of a chain).
        std::vector<Item> v;
        for (size_t i = 0; i < todo.size(); i++) {
            v.push_back(todo[i]);
            bool pick_like = todo[i].cmd <= C_SQUASH || todo[i].cmd == C_MERGE;
            bool next_fixup = i + 1 < todo.size() && is_fixup(todo[i + 1].cmd);
            if (pick_like && !next_fixup)
                for (auto& e : execs) {
                    Item x;
                    x.cmd = C_EXEC;
                    x.arg = e;
                    v.push_back(x);
                }
        }
        if (!v.empty() && v[0].cmd == C_NOOP && v.size() > 1) {
        }
        todo.swap(v);
    }
    if (count_commands(todo) == 0) {
        bail(0);
        return error("nothing to do");
    }
    std::string onto_ab = abbrev(git_commit_id(onto.get()));
    wr(r, "git-rebase-todo", todo_text(*this, todo, 0, true) + todo_help(count_commands(todo), revs, onto_ab));
    wr(r, "git-rebase-todo.backup", todo_text(*this, todo, 0, false) + todo_help(count_commands(todo), revs, onto_ab));
    std::string edited;
    if (interactive) {
        if (launch_editor(*this, gitdir + "/rebase-merge/git-rebase-todo", true) != 0) return bail(1);
        edited = strip_space(rd(r, "git-rebase-todo"));
        if (edited.empty()) {
            bail(0);
            return error("nothing to do");
        }
    } else {
        edited = strip_space(todo_text(*this, todo, 0, true));
    }
    std::vector<Item> v;
    if (!parse_todo(r, edited, v)) {
        c.err += "You can fix this with 'git rebase --edit-todo' and then run 'git rebase --continue'.\n"
                 "Or you can abort the rebase with 'git rebase --abort'.\n";
        // HEAD to onto, the list left to be fixed.
        if (checkout_to(*this, (git_object*)onto.get(), false, "checkout")) {
            write_orig_head(*this, git_commit_id(orig_head.get()));
            detach_head(*this, git_commit_id(onto.get()), reflog_message(r, "start", "checkout " + onto_name));
        }
        return 1;
    }
    relines(r, v);
    sync_update_refs(r, v);
    r.items = v;
    r.total_nr = count_commands(v);
    r.done_nr = 0;
    // Leading picks already on onto are skipped (moved to done), unless -f.
    git_oid start = *git_commit_id(onto.get());
    if (r.allow_ff) {
        size_t i = 0;
        for (; i < r.items.size(); i++) {
            Item& it = r.items[i];
            if (it.cmd >= C_NOOP) continue;
            if (it.cmd != C_PICK) break;
            G<git_commit> cm;
            if (!lookup(*this, &it.id, cm)) break;
            if (git_commit_parentcount(cm.get()) != 1) break;
            if (!git_oid_equal(git_commit_parent_id(cm.get(), 0), &start)) break;
            start = it.id;
        }
        if (i > 0) {
            std::string d;
            for (size_t k = 0; k < i; k++) d += r.items[k].line;
            wr(r, "done", d);
            for (size_t k = 0; k < i; k++)
                if (r.items[k].cmd != C_COMMENT) r.done_nr++;
            r.items.erase(r.items.begin(), r.items.begin() + i);
        }
    }
    wr(r, "git-rebase-todo", todo_text(*this, r.items, 0, false));
    // HEAD detached at onto.
    G<git_commit> sc;
    lookup(*this, &start, sc);
    if (!checkout_to(*this, (git_object*)sc.get(), false, "checkout")) {
        flush_err(*this);
        bail(1);
        return error("could not detach HEAD");
    }
    write_orig_head(*this, git_commit_id(orig_head.get()));
    if (!detach_head(*this, &start, reflog_message(r, "start", "checkout " + onto_name))) {
        bail(1);
        return error("could not detach HEAD");
    }
    if (!require_clean(*this, false)) return 1;
    wr(r, "end", std::to_string(r.total_nr) + "\n");
    flush_err(*this);
    return pick_commits(r) ? 1 : 0;
}

}   // namespace oc::nxsh::git
