// git worktree: add, list, lock, unlock, move, remove, prune and repair.
//
// Written for OpenCodeNX from git 2.43's documented behaviour and checked
// against what git 2.43 prints. A linked work tree is the folder plus
// .git/worktrees/<name> (HEAD, index, gitdir, commondir, locked), and the
// folder's .git file points back there.
#include <algorithm>
#include <climits>
#include <cstdint>
#include <ctime>
#include <string>
#include <vector>

#include "nxsh.hpp"
#include "nxsh_cmd.hpp"
#include "nxsh_git.hpp"
#include "nxsh_git_internal.hpp"
#include "util.hpp"
#include "vfs.hpp"

namespace oc::nxsh::git {

namespace {

bool starts(const std::string& s, const std::string& p) { return s.compare(0, p.size(), p) == 0; }

const char* kUsage =
    "usage: git worktree add [-f] [--detach] [--checkout] [--lock [--reason <string>]]\n"
    "                        [--orphan] [(-b | -B) <new-branch>] <path> [<commit-ish>]\n"
    "   or: git worktree list [-v | --porcelain [-z]]\n"
    "   or: git worktree lock [--reason <string>] <worktree>\n"
    "   or: git worktree move <worktree> <new-path>\n"
    "   or: git worktree prune [-n] [-v] [--expire <expire>]\n"
    "   or: git worktree remove [-f] <worktree>\n"
    "   or: git worktree repair [<path>...]\n"
    "   or: git worktree unlock <worktree>\n"
    "\n";

const char* kAddUsage =
    "usage: git worktree add [-f] [--detach] [--checkout] [--lock [--reason <string>]]\n"
    "                        [--orphan] [(-b | -B) <new-branch>] <path> [<commit-ish>]\n"
    "\n"
    "    -f, --[no-]force      checkout <branch> even if already checked out in other worktree\n"
    "    -b <branch>           create a new branch\n"
    "    -B <branch>           create or reset a branch\n"
    "    --[no-]orphan         create unborn/orphaned branch\n"
    "    -d, --[no-]detach     detach HEAD at named commit\n"
    "    --[no-]checkout       populate the new working tree\n"
    "    --[no-]lock           keep the new working tree locked\n"
    "    --[no-]reason <string>\n"
    "                          reason for locking\n"
    "    -q, --[no-]quiet      suppress progress reporting\n"
    "    --[no-]track          set up tracking mode (see git-branch(1))\n"
    "    --[no-]guess-remote   try to match the new branch name with a remote-tracking branch\n"
    "\n";

const char* kListUsage =
    "usage: git worktree list [-v | --porcelain [-z]]\n"
    "\n"
    "    --[no-]porcelain      machine-readable output\n"
    "    -v, --[no-]verbose    show extended annotations and reasons, if available\n"
    "    --[no-]expire <expiry-date>\n"
    "                          add 'prunable' annotation to worktrees older than <time>\n"
    "    -z                    terminate records with a NUL character\n"
    "\n";

const char* kLockUsage =
    "usage: git worktree lock [--reason <string>] <worktree>\n"
    "\n"
    "    --[no-]reason <string>\n"
    "                          reason for locking\n"
    "\n";

const char* kMoveUsage =
    "usage: git worktree move <worktree> <new-path>\n"
    "\n"
    "    -f, --[no-]force      force move even if worktree is dirty or locked\n"
    "\n";

const char* kRemoveUsage =
    "usage: git worktree remove [-f] <worktree>\n"
    "\n"
    "    -f, --[no-]force      force removal even if worktree is dirty or locked\n"
    "\n";

const char* kPruneUsage =
    "usage: git worktree prune [-n] [-v] [--expire <expire>]\n"
    "\n"
    "    -n, --[no-]dry-run    do not remove, show only\n"
    "    -v, --[no-]verbose    report pruned working trees\n"
    "    --[no-]expire <expiry-date>\n"
    "                          expire working trees older than <time>\n"
    "\n";

const char* kUnlockUsage = "usage: git worktree unlock <worktree>\n\n";
const char* kRepairUsage = "usage: git worktree repair [<path>...]\n\n";

// git's stdio: what stdout holds goes out first (git's children flush it
// when they exit), then stderr at once.
void say(Git& g, const std::string& s) {
    std::string& o = live_out(g.c);
    (void)o;
    if (!g.c.err.empty()) {
        live_err(g.c, g.c.err);
        g.c.err.clear();
    }
    if (!s.empty()) live_err(g.c, s);
}
int die(Git& g, const std::string& msg, int code = 128) {
    say(g, "fatal: " + msg + "\n");
    return code;
}

// ── a small parse-options ──

struct Opt {
    char sh = 0;               // short name, 0 for none
    const char* lng = nullptr; // long name
    enum Kind { FLAG, COUNT, VALUE, PASS, SETZ } kind = FLAG;
    bool* flag = nullptr;
    int* count = nullptr;
    std::string* value = nullptr;
    bool* is_set = nullptr;    // VALUE: given (and not --no-)
    bool neg = true;           // --no-<lng> allowed
};

int usage_error(Git& g, const std::string& msg, const char* usage) {
    say(g, (msg.empty() ? "" : "error: " + msg + "\n") + (usage ? usage : ""));
    return 129;
}

// Fills pos with the arguments that aren't options. 0, or the exit code.
int parse_opts(Git& g, const std::vector<std::string>& a, std::vector<Opt>& opts, const char* usage,
               std::vector<std::string>& pos) {
    auto take = [&](Opt& o, bool negated, const std::string* val) {
        switch (o.kind) {
        case Opt::FLAG: *o.flag = !negated; break;
        case Opt::COUNT: *o.count = negated ? 0 : *o.count + 1; break;
        case Opt::SETZ: *o.flag = true; break;
        case Opt::PASS: *o.value = std::string(negated ? "--no-" : "--") + o.lng; break;
        case Opt::VALUE:
            if (negated) {
                o.value->clear();
                if (o.is_set) *o.is_set = false;
            } else {
                *o.value = *val;
                if (o.is_set) *o.is_set = true;
            }
            break;
        }
    };
    for (size_t i = 0; i < a.size(); i++) {
        const std::string& s = a[i];
        if (s == "--") {
            pos.insert(pos.end(), a.begin() + i + 1, a.end());
            break;
        }
        if (s == "-h" || s == "--help" || s == "--help-all") {
            g.c.out += usage;
            return 129;
        }
        if (starts(s, "--")) {
            std::string name = s.substr(2), val;
            size_t eq = name.find('=');
            bool has_val = eq != std::string::npos;
            if (has_val) val = name.substr(eq + 1), name = name.substr(0, eq);
            // Exact names first, then a unique abbreviation (of a name or its --no- form).
            Opt* hit = nullptr;
            bool negated = false;
            for (auto& o : opts) {
                if (!o.lng) continue;
                if (name == o.lng) hit = &o, negated = false;
                else if (o.neg && name == std::string("no-") + o.lng) hit = &o, negated = true;
            }
            if (!hit) {
                std::vector<std::pair<Opt*, bool>> cands;
                for (auto& o : opts) {
                    if (!o.lng || name.empty()) continue;
                    if (starts(o.lng, name.c_str())) cands.push_back({&o, false});
                    else if (o.neg && starts(std::string("no-") + o.lng, name)) cands.push_back({&o, true});
                }
                if (cands.size() > 1) {
                    auto nm = [](const std::pair<Opt*, bool>& c) { return std::string(c.second ? "--no-" : "--") + c.first->lng; };
                    return usage_error(g, "ambiguous option: " + name + " (could be " + nm(cands[cands.size() - 2]) +
                                              " or " + nm(cands.back()) + ")", usage);
                }
                if (cands.size() == 1) hit = cands[0].first, negated = cands[0].second;
            }
            if (!hit) return usage_error(g, "unknown option `" + s.substr(2) + "'", usage);
            std::string shown = std::string(negated ? "no-" : "") + hit->lng;
            if (hit->kind == Opt::VALUE && !negated) {
                if (!has_val) {
                    if (i + 1 >= a.size()) return usage_error(g, "option `" + shown + "' requires a value", nullptr);
                    val = a[++i];
                }
            } else if (has_val) {
                return usage_error(g, "option `" + shown + "' takes no value", nullptr);
            }
            take(*hit, negated, &val);
            continue;
        }
        if (s.size() > 1 && s[0] == '-') {
            for (size_t k = 1; k < s.size(); k++) {
                Opt* hit = nullptr;
                for (auto& o : opts)
                    if (o.sh == s[k]) hit = &o;
                if (!hit) return usage_error(g, std::string("unknown switch `") + s[k] + "'", usage);
                if (hit->kind == Opt::VALUE) {
                    std::string val = s.substr(k + 1);
                    if (val.empty()) {
                        if (i + 1 >= a.size()) return usage_error(g, std::string("switch `") + s[k] + "' requires a value", nullptr);
                        val = a[++i];
                    }
                    take(*hit, false, &val);
                    break;
                }
                take(*hit, false, nullptr);
            }
            continue;
        }
        pos.push_back(s);
    }
    return 0;
}

Opt flag(char sh, const char* lng, bool* p) {
    Opt o;
    o.sh = sh, o.lng = lng, o.kind = Opt::FLAG, o.flag = p;
    return o;
}
Opt count(char sh, const char* lng, int* p) {
    Opt o;
    o.sh = sh, o.lng = lng, o.kind = Opt::COUNT, o.count = p;
    return o;
}
Opt value(char sh, const char* lng, std::string* p, bool* set = nullptr, bool neg = true) {
    Opt o;
    o.sh = sh, o.lng = lng, o.kind = Opt::VALUE, o.value = p, o.is_set = set, o.neg = neg;
    return o;
}

// ── paths ──

// The argument as git's prefix_filename makes it: relative ones get the
// folder the command runs in (within the work tree) in front.
std::string prefixed(Git& g, const std::string& arg) {
    if (!arg.empty() && arg[0] == '/') return arg;
    return g.prefix + arg;
}
std::string absolute(Git& g, const std::string& arg) { return vfs::normalize(g.cwd, arg); }

std::string strip_slashes(std::string p) {
    while (p.size() > 1 && p.back() == '/') p.pop_back();
    return p;
}

// The last part of a path, as the default branch and admin folder name.
std::string base_name(const std::string& path) {
    std::string p = strip_slashes(path);
    size_t sl = p.rfind('/');
    return sl == std::string::npos ? p : p.substr(sl + 1);
}

// The name git guesses a branch from: the last part, with any trailing
// slashes kept (git measures it from the whole path).
std::string guess_name(const std::string& path) {
    std::string p = strip_slashes(path);
    size_t sl = p.rfind('/');
    return path.substr(sl == std::string::npos ? 0 : sl + 1);
}

bool is_empty_dir(const std::string& p) {
    std::vector<vfs::Entry> ents;
    if (!vfs::is_dir(p) || !vfs::list_dir(p, ents)) return false;
    for (auto& e : ents)
        if (e.name != "." && e.name != "..") return false;
    return true;
}

// A work tree's admin folder name: the path's last part with what a ref
// name can't hold replaced.
std::string admin_name(const std::string& path) {
    std::string b = base_name(path), out;
    for (size_t i = 0; i < b.size(); i++) {
        unsigned char ch = b[i];
        bool bad = ch <= ' ' || ch == 0x7f || ch == '~' || ch == '^' || ch == ':' || ch == '?' || ch == '*' ||
                   ch == '[' || ch == '\\' || (ch == '.' && (out.empty() || (i + 1 < b.size() && b[i + 1] == '.'))) ||
                   (ch == '@' && i + 1 < b.size() && b[i + 1] == '{');
        out += bad ? '-' : (char)ch;
    }
    if (out.size() >= 5 && out.compare(out.size() - 5, 5, ".lock") == 0) out.replace(out.size() - 5, 1, "-");
    if (out.empty()) out = "worktree";
    return out;
}

std::string common_dir(Git& g) { return g.commondir; }

// What a .git file names: the folder (virtual), with an error code like
// git's read_gitfile (0 when it names a repository).
enum { GF_OK = 0, GF_STAT = 1, GF_NOT_FILE = 2, GF_OPEN = 3, GF_READ = 4, GF_FORMAT = 5, GF_NO_PATH = 6, GF_NOT_REPO = 7 };
int read_gitfile(Git& g, const std::string& dotgit, std::string& out) {
    if (!vfs::exists(dotgit)) return GF_STAT;
    if (vfs::is_dir(dotgit)) return GF_NOT_FILE;
    std::string t;
    if (!vfs::read_file(dotgit, t)) return GF_OPEN;
    if (!starts(t, "gitdir: ")) return GF_FORMAT;
    std::string p = t.substr(8);
    while (!p.empty() && (p.back() == '\n' || p.back() == '\r')) p.pop_back();
    if (p.empty()) return GF_NO_PATH;
    std::string v = p[0] == '/' ? g.vp(p) : vfs::normalize(vfs::dirname(dotgit), p);
    out = strip_slashes(v);
    if (!vfs::is_dir(out) || !vfs::exists(out + "/HEAD")) return GF_NOT_REPO;
    return GF_OK;
}

// The work tree an argument names: by a unique ending of its path, else by
// the path itself.
const WorktreeInfo* find_worktree(Git& g, const std::vector<WorktreeInfo>& wts, const std::string& arg) {
    std::string suffix = strip_slashes(arg);
    if (!suffix.empty()) {
        const WorktreeInfo* found = nullptr;
        int n = 0;
        for (auto& w : wts) {
            if (w.path.size() < suffix.size()) continue;
            size_t start = w.path.size() - suffix.size();
            if (w.path.compare(start, std::string::npos, suffix) == 0 && (start == 0 || w.path[start - 1] == '/'))
                found = &w, n++;
        }
        if (n == 1) return found;
    }
    std::string p = absolute(g, arg);
    for (auto& w : wts)
        if (w.path == p) return &w;
    return nullptr;
}

bool is_main(const WorktreeInfo& w) { return w.name.empty(); }

// "fatal: cannot <verb> a locked working tree ..." when w is locked.
int refuse_locked(Git& g, const WorktreeInfo& w, const char* verb) {
    std::string v = verb;
    if (!w.lock_reason.empty())
        return die(g, "cannot " + v + " a locked working tree, lock reason: " + w.lock_reason + "\nuse '" + v +
                          " -f -f' to override or unlock first");
    return die(g, "cannot " + v + " a locked working tree;\nuse '" + v + " -f -f' to override or unlock first");
}

// git's check_candidate_path: the place must be free (or an empty folder),
// and not a registered work tree that went missing (unless forced).
int check_candidate(Git& g, const std::string& shown, const std::string& abs, int force,
                    const std::vector<WorktreeInfo>& wts, const char* cmd) {
    if (vfs::exists(abs) && !is_empty_dir(abs)) return die(g, "'" + shown + "' already exists");
    for (auto& w : wts) {
        if (is_main(w) || w.path != abs) continue;
        if ((!w.locked && force) || (w.locked && force > 1)) {
            if (!vfs::remove_tree(w.gitdir)) return die(g, "unusable worktree destination '" + shown + "'");
            return 0;
        }
        std::string c = cmd;
        if (w.locked)
            return die(g, "'" + shown + "' is a missing but locked worktree;\nuse '" + c +
                              " -f -f' to override, or 'unlock' and 'prune' or 'remove' to clear");
        return die(g, "'" + shown + "' is a missing but already registered worktree;\nuse '" + c +
                          " -f' to override, or 'prune' or 'remove' to clear");
    }
    return 0;
}

// git's validate_worktree: the folder's .git file points back to its admin folder.
bool validate(Git& g, const WorktreeInfo& w, bool missing_ok, std::string& err) {
    if (missing_ok && !vfs::exists(w.path)) return true;
    if (!vfs::exists(w.path + "/.git")) {
        err = "'" + w.path + "/.git' does not exist";
        return false;
    }
    std::string back;
    int code = read_gitfile(g, w.path + "/.git", back);
    if (code && code != GF_NOT_REPO) {
        err = "'" + w.path + "/.git' is not a .git file, error code " + std::to_string(code);
        return false;
    }
    if (back != w.gitdir) {
        err = "'" + w.path + "' does not point back to '" + w.gitdir + "'";
        return false;
    }
    return true;
}

// A work tree with submodules can't be moved or removed (git's rule).
bool has_submodules(Git& g, const WorktreeInfo& w) {
    if (vfs::is_dir(w.gitdir + "/modules")) return true;
    G<git_index> idx;
    if (git_index_open(idx.out(), g.gp(w.gitdir + "/index").c_str()) < 0) return false;
    for (size_t i = 0, n = git_index_entrycount(idx.get()); i < n; i++) {
        const git_index_entry* e = git_index_get_byindex(idx.get(), i);
        if (e && (e->mode & 0170000) == 0160000 && vfs::exists(w.path + "/" + e->path + "/.git")) return true;
    }
    return false;
}

// Anything git status --porcelain would show (ignored files don't count).
bool is_dirty(Git& g, const WorktreeInfo& w) {
    G<git_repository> r;
    if (git_repository_open(r.out(), g.gp(w.path).c_str()) < 0) return true;
    git_status_options so = GIT_STATUS_OPTIONS_INIT;
    so.show = GIT_STATUS_SHOW_INDEX_AND_WORKDIR;
    so.flags = GIT_STATUS_OPT_INCLUDE_UNTRACKED | GIT_STATUS_OPT_RECURSE_UNTRACKED_DIRS;
    G<git_status_list> st;
    if (git_status_list_new(st.out(), r.get(), &so) < 0) return true;
    return git_status_list_entrycount(st.get()) > 0;
}

// --expire: "never" keeps everything, "now" / "all" nothing.
bool parse_expiry(const std::string& s, int64_t& out) {
    if (s == "never" || s == "false") return out = 0, true;
    if (s == "all" || s == "now") return out = INT64_MAX, true;
    return approxidate(s, out);
}

// Prunable once its folder is gone, and (with --expire) not used since then.
bool prunable_now(const WorktreeInfo& w, int64_t expire, std::string& reason) {
    if (!w.prunable) return false;
    if (w.prune_reason == "gitdir file points to non-existent location" && expire != INT64_MAX) {
        vfs::Stat st = vfs::stat(w.gitdir + "/index");
        if (st.exists && st.mtime > expire) return false;
    }
    reason = w.prune_reason;
    return true;
}

// ── list ──

int wt_list(Git& g, const std::vector<std::string>& a) {
    bool porcelain = false, z = false;
    int verbose = 0;
    std::string expire_s;
    bool expire_set = false;
    std::vector<Opt> opts = {flag(0, "porcelain", &porcelain), count('v', "verbose", &verbose),
                             value(0, "expire", &expire_s, &expire_set)};
    Opt oz;
    oz.sh = 'z', oz.kind = Opt::SETZ, oz.flag = &z;
    opts.push_back(oz);
    std::vector<std::string> pos;
    if (int rc = parse_opts(g, a, opts, kListUsage, pos)) return rc;
    if (!pos.empty()) return usage_error(g, "", kListUsage);
    int64_t expire = INT64_MAX;
    if (expire_set && !parse_expiry(expire_s, expire)) return die(g, "malformed expiration date '" + expire_s + "'");
    if (verbose && porcelain) return die(g, "options '--verbose' and '--porcelain' cannot be used together");
    if (z && !porcelain) return die(g, "the option '-z' requires '--porcelain'");
    std::vector<WorktreeInfo> wts = list_worktrees(g);
    std::sort(wts.begin() + 1, wts.end(), [](const WorktreeInfo& x, const WorktreeInfo& y) { return x.path < y.path; });
    std::string out;
    if (porcelain) {
        char nl = z ? '\0' : '\n';
        for (auto& w : wts) {
            out += "worktree " + w.path + nl;
            if (w.bare) {
                out += std::string("bare") + nl;
            } else {
                out += "HEAD " + (w.has_head ? g.hex(&w.head) : std::string(40, '0')) + nl;
                if (w.detached) out += std::string("detached") + nl;
                else if (!w.branch.empty()) out += "branch " + w.branch + nl;
            }
            if (w.locked) out += (w.lock_reason.empty() ? std::string("locked") : "locked " + (z ? w.lock_reason : g.quote(w.lock_reason))) + nl;
            std::string why;
            if (prunable_now(w, expire, why)) out += "prunable " + why + nl;
            out += nl;
        }
        g.c.out += out;
        return 0;
    }
    size_t pathw = 0, abbrevw = 0;
    std::vector<std::string> abbrevs;
    for (auto& w : wts) {
        pathw = std::max(pathw, (size_t)utf8_width(w.path));
        std::string ab = w.has_head ? g.abbrev(&w.head) : std::string(7, '0');
        abbrevs.push_back(ab);
        if (!w.bare) abbrevw = std::max(abbrevw, ab.size());
    }
    for (size_t i = 0; i < wts.size(); i++) {
        auto& w = wts[i];
        std::string line = w.path + std::string(pathw + 1 - (size_t)utf8_width(w.path), ' ') + " ";
        if (w.bare) {
            line += "(bare)";
        } else {
            line += abbrevs[i] + std::string(abbrevw - abbrevs[i].size(), ' ') + " ";
            if (w.detached) line += "(detached HEAD)";
            else if (!w.branch.empty()) line += "[" + short_ref_name(g, w.branch) + "]";
            else line += "(error)";
        }
        if (verbose && w.locked && !w.lock_reason.empty()) line += "\n\tlocked: " + w.lock_reason;
        else if (w.locked) line += " locked";
        std::string why;
        if (prunable_now(w, expire, why)) line += verbose ? "\n\tprunable: " + why : std::string(" prunable");
        out += line + "\n";
    }
    g.c.out += out;
    return 0;
}

// ── add ──

// The one remote-tracking branch called name (checkout.defaultRemote breaks
// a tie): its full ref name, or "".
std::string unique_tracking(Git& g, const std::string& name) {
    std::vector<std::string> hits;
    git_strarray remotes{};
    if (git_remote_list(&remotes, g.repo) == 0) {
        for (size_t i = 0; i < remotes.count; i++) {
            std::string ref = std::string("refs/remotes/") + remotes.strings[i] + "/" + name;
            git_oid id;
            if (git_reference_name_to_id(&id, g.repo, ref.c_str()) == 0) hits.push_back(ref);
        }
        git_strarray_dispose(&remotes);
    }
    if (hits.size() == 1) return hits[0];
    std::string def = g.cfg_str("checkout.defaultRemote");
    if (!def.empty())
        for (auto& h : hits)
            if (h == "refs/remotes/" + def + "/" + name) return h;
    return "";
}

bool local_branch_exists(Git& g, const std::string& name) {
    if (name.empty() || name == "HEAD" || name[0] == '-') return false;
    git_oid id;
    return git_reference_name_to_id(&id, g.repo, ("refs/heads/" + name).c_str()) == 0;
}

bool commit_named(Git& g, const std::string& spec, git_oid* out = nullptr) {
    git_object* o = g.rev(spec, GIT_OBJECT_COMMIT);
    if (!o) return false;
    if (out) git_oid_cpy(out, git_object_id(o));
    git_object_free(o);
    return true;
}

// git's can_use_local_refs: HEAD names a commit, or some branch does (then
// warn that HEAD doesn't).
bool can_use_local_refs(Git& g, bool quiet) {
    if (commit_named(g, "HEAD")) return true;
    bool any = false;
    G<git_branch_iterator> it;
    if (git_branch_iterator_new(it.out(), g.repo, GIT_BRANCH_LOCAL) == 0) {
        git_reference* ref;
        git_branch_t t;
        while (!any && git_branch_next(&ref, &t, it.get()) == 0) {
            G<git_reference> rg(ref);
            G<git_object> o;
            if (git_reference_peel(o.out(), ref, GIT_OBJECT_COMMIT) == 0) any = true;
        }
    }
    if (!any) return false;
    if (!quiet) {
        std::string h;
        vfs::read_file(g.gitdir + "/HEAD", h);
        if (h.size() > 64) h.resize(64);
        h = trim(h);
        say(g, "warning: HEAD points to an invalid (or orphaned) reference.\nHEAD path: '" + g.gitdir +
                   "/HEAD'\nHEAD contents: '" + h + "'\n");
    }
    return true;
}

bool can_use_remote_refs(Git& g, bool guess_remote) {
    if (!guess_remote) return false;
    G<git_branch_iterator> it;
    if (git_branch_iterator_new(it.out(), g.repo, GIT_BRANCH_REMOTE) < 0) return false;
    git_reference* ref;
    git_branch_t t;
    bool any = false;
    while (!any && git_branch_next(&ref, &t, it.get()) == 0) {
        G<git_reference> rg(ref);
        if (git_reference_type(ref) == GIT_REFERENCE_DIRECT) any = true;
    }
    return any;
}

int wt_add(Git& g, const std::vector<std::string>& a) {
    int force = 0;
    bool detach = false, checkout = true, lock = false, quiet = false, orphan = false;
    bool guess_remote = g.cfg_bool("worktree.guessRemote", false);
    std::string new_branch, force_branch, reason, track;
    bool nb_set = false, fb_set = false, reason_set = false;
    std::vector<Opt> opts = {count('f', "force", &force),
                             value('b', nullptr, &new_branch, &nb_set, false),
                             value('B', nullptr, &force_branch, &fb_set, false),
                             flag(0, "orphan", &orphan),
                             flag('d', "detach", &detach),
                             flag(0, "checkout", &checkout),
                             flag(0, "lock", &lock),
                             value(0, "reason", &reason, &reason_set),
                             flag('q', "quiet", &quiet)};
    Opt ot;
    ot.lng = "track", ot.kind = Opt::PASS, ot.value = &track;
    opts.push_back(ot);
    opts.push_back(flag(0, "guess-remote", &guess_remote));
    std::vector<std::string> pos;
    if (int rc = parse_opts(g, a, opts, kAddUsage, pos)) return rc;
    if ((int)detach + (int)nb_set + (int)fb_set > 1)
        return die(g, "options '-b', '-B', and '--detach' cannot be used together");
    if (detach && orphan) return die(g, "options '--orphan', and '--detach' cannot be used together");
    if (orphan && !track.empty()) return die(g, "'--orphan' and '--track' cannot be used together");
    if (orphan && !checkout) return die(g, "'--orphan' and '--no-checkout' cannot be used together");
    if (orphan && pos.size() == 2) return die(g, "'--orphan' and '<commit-ish>' cannot be used together");
    if (reason_set && !lock) return die(g, "the option '--reason' requires '--lock'");
    std::string keep_locked = reason_set ? reason : lock ? "added with --lock" : "";
    if (pos.size() < 1 || pos.size() > 2) return usage_error(g, "", kAddUsage);
    const std::string typed = pos[0];
    std::string shown = prefixed(g, typed), abs = absolute(g, typed);
    std::string branch = pos.size() < 2 ? "HEAD" : pos[1];
    bool used_new_branch_options = nb_set || fb_set;
    if (branch == "-") branch = "@{-1}";
    std::vector<WorktreeInfo> wts = list_worktrees(g);
    if (fb_set) {
        new_branch = force_branch, nb_set = true;
        if (!force && local_branch_exists(g, new_branch)) {
            std::string at = worktree_using(g, "refs/heads/" + new_branch, false);
            if (!at.empty()) return die(g, "'" + new_branch + "' is already used by worktree at '" + at + "'");
        }
    }
    // git's guesses: the branch named like the folder, a remote-tracking
    // branch, or --orphan in a repository with no commits yet.
    auto dwim_orphan = [&](bool remote) {
        if (can_use_local_refs(g, quiet)) return false;
        if (remote && can_use_remote_refs(g, guess_remote)) return false;
        if (!quiet) say(g, "No possible source branch, inferring '--orphan'\n");
        return true;
    };
    if (orphan && !nb_set) {
        new_branch = guess_name(shown), nb_set = true;
    } else if (orphan) {
    } else if (detach) {
        if (branch == "HEAD") can_use_local_refs(g, quiet);
    } else if (pos.size() < 2 && nb_set) {
        orphan = dwim_orphan(false);
    } else if (pos.size() < 2) {
        std::string name = guess_name(shown);
        std::string s;
        if (local_branch_exists(g, name)) {
            s = name;
        } else {
            new_branch = name, nb_set = true;
            if (guess_remote) s = unique_tracking(g, name);
        }
        if (!s.empty()) branch = s;
        orphan = s.empty() && dwim_orphan(true);
    } else if (!commit_named(g, branch)) {
        std::string remote = unique_tracking(g, branch);
        if (!remote.empty()) new_branch = branch, nb_set = true, branch = remote;
    }
    if (!orphan && !commit_named(g, branch)) {
        if (!quiet && pos.size() < 2 && g.cfg_bool("advice.worktreeAddOrphan", true)) {
            std::string cmdline = used_new_branch_options ? "--orphan -b " + new_branch + " " + typed : "--orphan " + typed;
            g.hint("If you meant to create a worktree containing a new orphan branch\n"
                   "(branch with no commits) for this repository, you can do so\n"
                   "using the --orphan flag:\n\n"
                   "    git worktree add " + cmdline + "\n\n"
                   "Disable this message with \"git config advice.worktreeAddOrphan false\"");
        }
        return die(g, "invalid reference: " + branch);
    }
    if (!quiet) {
        if (fb_set) {
            git_oid was;
            if (commit_named(g, new_branch, &was))
                say(g, "Preparing worktree (resetting branch '" + new_branch + "'; was at " + g.abbrev(&was) + ")\n");
            else
                say(g, "Preparing worktree (new branch '" + new_branch + "')\n");
        } else if (nb_set) {
            say(g, "Preparing worktree (new branch '" + new_branch + "')\n");
        } else if (!detach && local_branch_exists(g, branch)) {
            say(g, "Preparing worktree (checking out '" + branch + "')\n");
        } else {
            git_oid at;
            commit_named(g, branch, &at);
            say(g, "Preparing worktree (detached HEAD " + g.abbrev(&at) + ")\n");
        }
    }
    if (nb_set && !orphan) {
        // git runs git branch here: its messages, its reflog entry.
        std::vector<std::string> ba;
        if (fb_set) ba.push_back("--force");
        if (quiet) ba.push_back("--quiet");
        ba.push_back(new_branch);
        ba.push_back(branch);
        if (!track.empty()) ba.push_back(track);
        int rc = g.cmd_branch(ba);
        live_out(g.c);
        say(g, "");
        if (rc) return 255;
        branch = new_branch;
    } else if (!track.empty()) {
        return die(g, "--[no-]track can only be used if a new branch is created");
    }
    if (orphan) branch = new_branch;
    // add_worktree: the place, then the branch, then the admin folder.
    if (int rc = check_candidate(g, shown, abs, force, wts, "add")) return rc;
    wts = list_worktrees(g);
    bool is_branch = false;
    if (!detach && local_branch_exists(g, branch)) {
        is_branch = true;
        if (!force) {
            std::string at = worktree_using(g, "refs/heads/" + branch, false);
            if (!at.empty()) return die(g, "'" + branch + "' is already used by worktree at '" + at + "'");
        }
    }
    git_oid commit{};
    bool have_commit = commit_named(g, branch, &commit);
    if (!have_commit && !orphan) return die(g, "invalid reference: " + branch);
    std::string cdir = common_dir(g);
    g.c.before_write(cdir + "/worktrees");
    g.c.before_write(abs);
    vfs::mkdirs(cdir + "/worktrees");
    std::string name = admin_name(abs), admin = cdir + "/worktrees/" + name;
    for (int n = 1; vfs::exists(admin); n++) admin = cdir + "/worktrees/" + name + std::to_string(n);
    if (!vfs::mkdirs(admin)) return die(g, "could not create directory of '" + admin + "'");
    bool made_tree = !vfs::exists(abs);
    auto junk = [&]() {
        vfs::remove_tree(admin);
        if (made_tree) vfs::remove_tree(abs);
        std::vector<vfs::Entry> left;
        if (vfs::list_dir(cdir + "/worktrees", left) && left.empty()) vfs::remove_tree(cdir + "/worktrees");
    };
    vfs::write_file(admin + "/locked", keep_locked.empty() ? std::string("initializing\n") : keep_locked + "\n");
    vfs::mkdirs(abs);
    vfs::write_file(admin + "/gitdir", g.gp(abs) + "/.git\n");
    vfs::write_file(abs + "/.git", "gitdir: " + g.gp(admin) + "\n");
    vfs::write_file(admin + "/commondir", "../..\n");
    std::string symref = "refs/heads/" + branch;
    vfs::write_file(admin + "/HEAD", is_branch || orphan ? "ref: " + symref + "\n" : g.hex(&commit) + "\n");
    Git wg(g.c);
    wg.cwd = abs;
    wg.overrides = g.overrides;
    if (!wg.open()) {
        say(g, "");
        junk();
        return 128;
    }
    // Who the reflog names: lenient, like git's reflog ident.
    G<git_signature> sig;
    size_t errlen = g.c.err.size();
    if (!wg.signature(true, sig)) {
        g.c.err.resize(errlen);
        git_signature_now(sig.out(), "unknown", "unknown@unknown");
    }
    auto log_head = [&](const char* msg) {
        G<git_reflog> rl;
        if (git_reflog_read(rl.out(), wg.repo, "HEAD") == 0 && git_reflog_append(rl.get(), &commit, sig.get(), msg) == 0)
            git_reflog_write(rl.get());
    };
    if (have_commit && !orphan) log_head(nullptr);   // git's update-ref / symbolic-ref HEAD
    if (!orphan && checkout) {
        // git reset --hard in the new work tree.
        G<git_commit> cm;
        if (git_commit_lookup(cm.out(), wg.repo, &commit) < 0) {
            wg.gfail();
            say(g, "");
            junk();
            return 128;
        }
        git_checkout_options o = GIT_CHECKOUT_OPTIONS_INIT;
        o.checkout_strategy = GIT_CHECKOUT_FORCE;
        wg.checkout_guard(o);
        int rc = git_checkout_tree(wg.repo, (git_object*)cm.get(), &o);
        wg.rethrow();
        if (rc < 0) {
            wg.gfail();
            say(g, "");
            junk();
            return 128;
        }
        vfs::write_file(admin + "/ORIG_HEAD", g.hex(&commit) + "\n");
        if (is_branch) log_head("reset: moving to HEAD");
        if (!quiet) {
            g.c.out += "HEAD is now at " + g.abbrev(&commit) + " " + subject_of(git_commit_message(cm.get())) + "\n";
            live_out(g.c);
        }
    }
    if (keep_locked.empty()) vfs::remove_file(admin + "/locked");
    return 0;
}

// ── lock, unlock ──

int wt_lock(Git& g, const std::vector<std::string>& a, bool lock) {
    std::string reason;
    bool reason_set = false;
    std::vector<Opt> opts;
    if (lock) opts.push_back(value(0, "reason", &reason, &reason_set));
    const char* usage = lock ? kLockUsage : kUnlockUsage;
    std::vector<std::string> pos;
    if (int rc = parse_opts(g, a, opts, usage, pos)) return rc;
    if (pos.size() != 1) return usage_error(g, "", usage);
    std::vector<WorktreeInfo> wts = list_worktrees(g);
    const WorktreeInfo* w = find_worktree(g, wts, pos[0]);
    if (!w) return die(g, "'" + pos[0] + "' is not a working tree");
    if (is_main(*w)) return die(g, "The main working tree cannot be locked or unlocked");
    if (lock) {
        if (w->locked) {
            if (!w->lock_reason.empty()) return die(g, "'" + pos[0] + "' is already locked, reason: " + w->lock_reason);
            return die(g, "'" + pos[0] + "' is already locked");
        }
        g.c.before_write(w->gitdir + "/locked");
        vfs::write_file(w->gitdir + "/locked", reason.empty() ? reason : reason + "\n");
        return 0;
    }
    if (!w->locked) return die(g, "'" + pos[0] + "' is not locked");
    g.c.before_write(w->gitdir + "/locked");
    return vfs::remove_file(w->gitdir + "/locked") ? 0 : 1;
}

// ── move, remove ──

void drop_worktrees_dir_if_empty(Git& g) {
    std::vector<vfs::Entry> left;
    std::string d = common_dir(g) + "/worktrees";
    if (vfs::list_dir(d, left) && left.empty()) vfs::remove_tree(d);
}

int wt_move(Git& g, const std::vector<std::string>& a) {
    int force = 0;
    std::vector<Opt> opts = {count('f', "force", &force)};
    std::vector<std::string> pos;
    if (int rc = parse_opts(g, a, opts, kMoveUsage, pos)) return rc;
    if (pos.size() != 2) return usage_error(g, "", kMoveUsage);
    std::vector<WorktreeInfo> wts = list_worktrees(g);
    const WorktreeInfo* w = find_worktree(g, wts, pos[0]);
    if (!w) return die(g, "'" + pos[0] + "' is not a working tree");
    if (is_main(*w)) return die(g, "'" + pos[0] + "' is a main working tree");
    std::string shown = prefixed(g, pos[1]), abs = absolute(g, pos[1]);
    if (vfs::is_dir(abs)) {
        shown = strip_slashes(shown) + "/" + base_name(w->path);
        abs = vfs::join(abs, base_name(w->path));
    }
    if (int rc = check_candidate(g, shown, abs, force, wts, "move")) return rc;
    if (has_submodules(g, *w)) return die(g, "working trees containing submodules cannot be moved or removed");
    if (force < 2 && w->locked) return refuse_locked(g, *w, "move");
    std::string err;
    if (!validate(g, *w, false, err)) return die(g, "validation failed, cannot move working tree: " + err);
    g.c.before_write(w->path);
    g.c.before_write(abs);
    std::string why;
    if (!vfs::rename(w->path, abs, &why)) return die(g, "failed to move '" + w->path + "' to '" + abs + "': " + why);
    vfs::write_file(w->gitdir + "/gitdir", g.gp(abs) + "/.git\n");
    return 0;
}

int wt_remove(Git& g, const std::vector<std::string>& a) {
    int force = 0;
    std::vector<Opt> opts = {count('f', "force", &force)};
    std::vector<std::string> pos;
    if (int rc = parse_opts(g, a, opts, kRemoveUsage, pos)) return rc;
    if (pos.size() != 1) return usage_error(g, "", kRemoveUsage);
    std::vector<WorktreeInfo> wts = list_worktrees(g);
    const WorktreeInfo* w = find_worktree(g, wts, pos[0]);
    if (!w) return die(g, "'" + pos[0] + "' is not a working tree");
    if (is_main(*w)) return die(g, "'" + pos[0] + "' is a main working tree");
    if (force < 2 && w->locked) return refuse_locked(g, *w, "remove");
    std::string err;
    if (!validate(g, *w, true, err)) return die(g, "validation failed, cannot remove working tree: " + err);
    if (!force && vfs::exists(w->path)) {
        if (has_submodules(g, *w)) return die(g, "working trees containing submodules cannot be moved or removed");
        if (is_dirty(g, *w)) return die(g, "'" + pos[0] + "' contains modified or untracked files, use --force to delete it");
    }
    int rc = 0;
    g.c.before_write(w->path);
    g.c.before_write(w->gitdir);
    if (vfs::exists(w->path) && !vfs::remove_tree(w->path)) {
        say(g, "error: failed to delete '" + w->path + "'\n");
        rc = 1;
    }
    if (!vfs::remove_tree(w->gitdir)) {
        say(g, "error: failed to delete '" + w->gitdir + "'\n");
        rc = 1;
    }
    drop_worktrees_dir_if_empty(g);
    return rc;
}

// ── prune ──

int wt_prune(Git& g, const std::vector<std::string>& a) {
    bool dry = false;
    int verbose = 0;
    std::string expire_s;
    bool expire_set = false;
    std::vector<Opt> opts = {flag('n', "dry-run", &dry), count('v', "verbose", &verbose),
                             value(0, "expire", &expire_s, &expire_set)};
    std::vector<std::string> pos;
    if (int rc = parse_opts(g, a, opts, kPruneUsage, pos)) return rc;
    if (!pos.empty()) return usage_error(g, "", kPruneUsage);
    int64_t expire = INT64_MAX;
    if (expire_set && !parse_expiry(expire_s, expire)) return die(g, "malformed expiration date '" + expire_s + "'");
    std::string cdir = common_dir(g);
    std::vector<vfs::Entry> ents;
    if (!vfs::list_dir(cdir + "/worktrees", ents)) return 0;
    std::sort(ents.begin(), ents.end(), [](const vfs::Entry& x, const vfs::Entry& y) { return x.name < y.name; });
    std::vector<WorktreeInfo> wts = list_worktrees(g, true);
    std::vector<std::pair<std::string, std::string>> kept;   // gitdir file, admin name
    auto prune = [&](const std::string& id, const std::string& why) {
        if (dry || verbose) say(g, "Removing worktrees/" + id + ": " + why + "\n");
        if (!dry) {
            g.c.before_write(cdir + "/worktrees/" + id);
            vfs::remove_tree(cdir + "/worktrees/" + id);
        }
    };
    for (auto& e : ents) {
        if (!e.is_dir) {
            prune(e.name, "not a valid directory");
            continue;
        }
        const WorktreeInfo* w = nullptr;
        for (auto& x : wts)
            if (x.name == e.name) w = &x;
        if (!w) continue;
        std::string why;
        if (prunable_now(*w, expire, why)) prune(e.name, why);
        else if (!w->locked && !w->path.empty()) kept.push_back({w->path + "/.git", e.name});
    }
    // Two admin folders for one place: the later ones go.
    std::stable_sort(kept.begin(), kept.end());
    for (size_t i = 1; i < kept.size(); i++)
        if (kept[i].first == kept[i - 1].first) prune(kept[i].second, "duplicate entry");
    if (!dry) drop_worktrees_dir_if_empty(g);
    return 0;
}

// ── repair ──

int wt_repair(Git& g, const std::vector<std::string>& a) {
    std::vector<Opt> opts;
    std::vector<std::string> pos;
    if (int rc = parse_opts(g, a, opts, kRepairUsage, pos)) return rc;
    if (pos.empty()) pos.push_back(".");
    int rc = 0;
    auto report = [&](bool is_err, const std::string& path, const std::string& msg) {
        if (is_err) {
            say(g, "error: " + msg + ": " + path + "\n");
            rc = 1;
        } else {
            say(g, "repair: " + msg + ": " + path + "\n");
        }
    };
    std::vector<WorktreeInfo> wts = list_worktrees(g);
    std::string cdir = common_dir(g);
    // A linked work tree's folder, possibly moved: point its admin folder back at it.
    for (auto& p : pos) {
        std::string abs = absolute(g, p);
        if (abs == wts[0].path) continue;
        if (!vfs::is_dir(abs)) {
            report(true, p, "not a valid path");
            continue;
        }
        std::string dotgit = abs == "/" ? "/.git" : abs + "/.git", back;
        int code = read_gitfile(g, dotgit, back);
        if (code == GF_NOT_FILE) {
            report(true, dotgit, "unable to locate repository; .git is not a file");
            continue;
        }
        if (code == GF_NOT_REPO) {
            report(true, dotgit, "unable to locate repository; .git file does not reference a repository");
            continue;
        }
        if (code) {
            report(true, dotgit, "unable to locate repository; .git file broken");
            continue;
        }
        std::string gitdir_file = back + "/gitdir", old;
        const char* repair = nullptr;
        if (!vfs::read_file(gitdir_file, old)) {
            repair = "gitdir unreadable";
        } else {
            while (!old.empty() && isspace((unsigned char)old.back())) old.pop_back();
            if (g.vp(old) != dotgit) repair = "gitdir incorrect";
        }
        if (repair) {
            report(false, gitdir_file, repair);
            g.c.before_write(gitdir_file);
            vfs::write_file(gitdir_file, g.gp(dotgit) + "\n");
        }
    }
    // Every linked work tree that is there: its .git file points here.
    wts = list_worktrees(g);
    for (size_t i = 1; i < wts.size(); i++) {
        auto& w = wts[i];
        if (!vfs::exists(w.path)) continue;
        if (!vfs::is_dir(w.path)) {
            report(true, w.path, "not a directory");
            continue;
        }
        std::string back;
        int code = read_gitfile(g, w.path + "/.git", back);
        const char* repair = nullptr;
        if (code == GF_NOT_FILE) report(true, w.path, ".git is not a file");
        else if (code && code != GF_NOT_REPO) repair = ".git file broken";
        else if (back != w.gitdir) repair = ".git file incorrect";
        if (repair) {
            report(false, w.path, repair);
            g.c.before_write(w.path + "/.git");
            vfs::write_file(w.path + "/.git", "gitdir: " + g.gp(w.gitdir) + "\n");
        }
    }
    return rc;
}

}   // namespace

int Git::cmd_worktree(std::vector<std::string> a) {
    if (a.empty()) {
        say(*this, std::string("error: need a subcommand\n") + kUsage);
        return 129;
    }
    if (a[0] == "-h" || a[0] == "--help") {
        c.out += kUsage;
        return 129;
    }
    std::string sub = a[0];
    std::vector<std::string> rest(a.begin() + 1, a.end());
    static const char* subs[] = {"add", "list", "lock", "move", "prune", "remove", "repair", "unlock"};
    bool known = false;
    for (auto s : subs)
        if (sub == s) known = true;
    if (!known) {
        say(*this, (sub[0] == '-' ? "error: unknown option `" + sub.substr(sub.find_first_not_of('-')) + "'\n"
                                  : "error: unknown subcommand: `" + sub + "'\n") +
                       kUsage);
        return 129;
    }
    if (!open(false)) return 128;
    if (sub == "add") return wt_add(*this, rest);
    if (sub == "list") return wt_list(*this, rest);
    if (sub == "lock") return wt_lock(*this, rest, true);
    if (sub == "unlock") return wt_lock(*this, rest, false);
    if (sub == "move") return wt_move(*this, rest);
    if (sub == "remove") return wt_remove(*this, rest);
    if (sub == "prune") return wt_prune(*this, rest);
    return wt_repair(*this, rest);
}

}   // namespace oc::nxsh::git
