// nxsh_git_work.cpp — git's commands that change the work tree, the index
// and the branches: status, add, rm, mv, commit, branch, checkout, switch,
// restore, reset, tag, stash, merge, cherry-pick, revert, clean and apply,
// with git 2.43's messages. Every file they write in the work tree goes past
// before_write first (permission and the session's undo snapshot), and so do
// the small files in .git that say where things are (index, HEAD, refs).
#include <algorithm>
#include <cstdio>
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

std::string plural(size_t n, const char* one, const char* many) { return std::to_string(n) + " " + (n == 1 ? one : many); }

}   // namespace

// The first line of a message, as reflogs use it.
std::string first_line(const std::string& msg) {
    size_t nl = msg.find('\n');
    return nl == std::string::npos ? msg : msg.substr(0, nl);
}

// Subject: the first paragraph, its lines joined with spaces (git's %s).
std::string subject_of(const char* msg) {
    std::string s, m = msg ? msg : "";
    size_t i = 0;
    while (i < m.size() && m[i] == '\n') i++;
    while (i < m.size()) {
        size_t nl = m.find('\n', i);
        std::string line = m.substr(i, nl == std::string::npos ? std::string::npos : nl - i);
        if (trim(line).empty()) break;
        if (!s.empty()) s += " ";
        s += line;
        if (nl == std::string::npos) break;
        i = nl + 1;
    }
    return s;
}

// "Your local changes would be overwritten" and the like: the paths a
// checkout refused, and before_write for the ones it will change.
static int co_notify(git_checkout_notify_t why, const char* path, const git_diff_file*, const git_diff_file*,
                     const git_diff_file*, void* payload) {
    CoCtx* x = (CoCtx*)payload;
    if (why == GIT_CHECKOUT_NOTIFY_CONFLICT) {
        x->conflicts.push_back(path);
        return 0;
    }
    try {
        std::string v = x->g->workdir == "/" ? "/" + std::string(path) : x->g->workdir + "/" + path;
        x->g->c.before_write(v);
        x->updated++;
    } catch (...) {
        x->g->pending = std::current_exception();
        return -1;
    }
    return 0;
}

void co_setup(git_checkout_options& o, CoCtx& x) {
    o.notify_flags = GIT_CHECKOUT_NOTIFY_UPDATED | GIT_CHECKOUT_NOTIFY_CONFLICT;
    o.notify_cb = co_notify;
    o.notify_payload = &x;
}

// ── where things stand ──

namespace {

struct SEntry {
    std::string path, orig;      // repository paths; orig: renamed from
    char x = ' ', y = ' ';
    int stagemask = 0;           // unmerged: 1 base, 2 ours, 4 theirs
    int score = 0;
    uint32_t mh = 0, mi = 0, mw = 0;
    git_oid hh{}, hi{};
    bool is_sub = false;                              // a submodule (gitlink) somewhere
    bool sub_commits = false, sub_mod = false, sub_untr = false;   // its new commits, changes, untracked files
};

struct SData {
    std::vector<SEntry> tracked, untracked, ignored;
};

enum class State { None, Merge, CherryPick, Revert };

}   // namespace

static State repo_state(Git& g) {
    if (vfs::exists(g.gitdir + "/MERGE_HEAD")) return State::Merge;
    if (vfs::exists(g.gitdir + "/CHERRY_PICK_HEAD")) return State::CherryPick;
    if (vfs::exists(g.gitdir + "/REVERT_HEAD")) return State::Revert;
    return State::None;
}

// --ignore-submodules for the status being shown: 0 none, 1 untracked, 2 dirty, 3 all.
static int g_ignore_sub = 0;

static int ignore_sub_level(const std::string& v) {
    if (v == "untracked") return 1;
    if (v == "dirty") return 2;
    if (v == "all" || v.empty()) return 3;
    return 0;
}

// untracked: 0 no, 1 normal (folders collapsed), 2 all.
static bool collect_status(Git& g, SData& sd, int untracked, bool ignored, const Specs* sp_in,
                           git_tree* baseline = nullptr) {
    git_status_options o = GIT_STATUS_OPTIONS_INIT;
    o.baseline = baseline;
    o.show = GIT_STATUS_SHOW_INDEX_AND_WORKDIR;
    o.flags = GIT_STATUS_OPT_RENAMES_HEAD_TO_INDEX | GIT_STATUS_OPT_SORT_CASE_SENSITIVELY;
    if (untracked) o.flags |= GIT_STATUS_OPT_INCLUDE_UNTRACKED;
    if (untracked == 2) o.flags |= GIT_STATUS_OPT_RECURSE_UNTRACKED_DIRS;
    if (ignored) o.flags |= GIT_STATUS_OPT_INCLUDE_IGNORED;
    Specs sp;
    if (sp_in) sp.v = sp_in->v;
    if (!sp.empty()) o.pathspec = sp.arr();
    G<git_status_list> list;
    if (git_status_list_new(list.out(), g.repo, &o) < 0) return false;
    G<git_index> idx;
    git_repository_index(idx.out(), g.repo);
    size_t n = git_status_list_entrycount(list.get());
    for (size_t i = 0; i < n; i++) {
        const git_status_entry* e = git_status_byindex(list.get(), i);
        unsigned s = e->status;
        SEntry en;
        if (e->head_to_index) {
            en.path = e->head_to_index->new_file.path;
            en.mh = e->head_to_index->old_file.mode;
            en.mi = e->head_to_index->new_file.mode;
            en.hh = e->head_to_index->old_file.id;
            en.hi = e->head_to_index->new_file.id;
            if (s & GIT_STATUS_INDEX_RENAMED) {
                en.orig = e->head_to_index->old_file.path;
                en.score = e->head_to_index->similarity;
            }
        } else if (e->index_to_workdir) {
            en.path = e->index_to_workdir->old_file.path;
            en.mh = en.mi = e->index_to_workdir->old_file.mode;
            en.hh = en.hi = e->index_to_workdir->old_file.id;
        }
        if (e->index_to_workdir) en.mw = e->index_to_workdir->new_file.mode;
        else en.mw = en.mi;
        if (s & GIT_STATUS_IGNORED) {
            if (e->index_to_workdir) en.path = e->index_to_workdir->old_file.path;
            sd.ignored.push_back(en);
            continue;
        }
        if (s & GIT_STATUS_CONFLICTED) {
            const git_index_entry *anc = nullptr, *our = nullptr, *their = nullptr;
            if (idx) git_index_conflict_get(&anc, &our, &their, idx.get(), en.path.c_str());
            en.stagemask = (anc ? 1 : 0) | (our ? 2 : 0) | (their ? 4 : 0);
            static const char* xy[] = {"  ", "DD", "AU", "UD", "UA", "DU", "AA", "UU"};
            en.x = xy[en.stagemask][0];
            en.y = xy[en.stagemask][1];
            if (our) en.mi = our->mode;
            sd.tracked.push_back(en);
            continue;
        }
        if (s == GIT_STATUS_WT_NEW) {
            sd.untracked.push_back(en);
            continue;
        }
        if (s & GIT_STATUS_INDEX_NEW) en.x = 'A';
        else if (s & GIT_STATUS_INDEX_MODIFIED) en.x = 'M';
        else if (s & GIT_STATUS_INDEX_DELETED) en.x = 'D';
        else if (s & GIT_STATUS_INDEX_RENAMED) en.x = 'R';
        else if (s & GIT_STATUS_INDEX_TYPECHANGE) en.x = 'T';
        if (s & GIT_STATUS_WT_MODIFIED) en.y = 'M';
        else if (s & GIT_STATUS_WT_DELETED) en.y = 'D';
        else if (s & GIT_STATUS_WT_TYPECHANGE) en.y = 'T';
        en.is_sub = (en.mh & 0170000) == 0160000 || (en.mi & 0170000) == 0160000 || (en.mw & 0170000) == 0160000;
        if (en.is_sub && en.y == 'M' && (en.mi & 0170000) == 0160000) {
            // What changed in the submodule: its commit, its files, untracked files.
            bool mod = false, untr = false;
            git_oid h{};
            if (submodule_dirt(g, en.path, mod, untr, &h)) {
                en.sub_commits = !git_oid_equal(&h, &en.hi);
                en.sub_mod = mod && g_ignore_sub < 2;
                en.sub_untr = untr && g_ignore_sub < 1;
                if (!en.sub_commits && !en.sub_mod && !en.sub_untr) en.y = ' ';
            }
        }
        if (en.is_sub && g_ignore_sub == 3) en.x = en.y = ' ';
        if ((s & GIT_STATUS_WT_NEW) && en.x == 'D') {
            // Deleted from the index but still in the work tree: git lists it
            // twice, staged for deletion and untracked.
            SEntry u;
            u.path = en.path;
            sd.untracked.push_back(u);
        }
        if (en.x == ' ' && en.y == ' ') continue;
        sd.tracked.push_back(en);
    }
    return true;
}

bool Git::tracking(const std::string& branch, std::string& upstream, size_t& ahead, size_t& behind, bool& gone) {
    ahead = behind = 0;
    gone = false;
    std::string remote = cfg_str("branch." + branch + ".remote"), merge = cfg_str("branch." + branch + ".merge");
    if (remote.empty() || merge.empty()) return false;
    std::string short_merge = starts(merge, "refs/heads/") ? merge.substr(11) : merge;
    std::string refname;
    if (remote == ".") {
        upstream = short_merge;
        refname = merge;
    } else {
        upstream = remote + "/" + short_merge;
        refname = "refs/remotes/" + upstream;
    }
    git_oid up, local;
    if (git_reference_name_to_id(&up, repo, refname.c_str()) < 0) {
        gone = true;
        return true;
    }
    if (git_reference_name_to_id(&local, repo, ("refs/heads/" + branch).c_str()) < 0) return true;
    git_graph_ahead_behind(&ahead, &behind, repo, &local, &up);
    return true;
}

std::string Git::tracking_text(const std::string& branch, bool long_form) {
    std::string up;
    size_t ahead, behind;
    bool gone;
    if (branch.empty() || !tracking(branch, up, ahead, behind, gone)) return "";
    if (!long_form) {
        std::string s = "..." + up;
        if (gone) return s + " [gone]";
        if (ahead && behind) return s + " [ahead " + std::to_string(ahead) + ", behind " + std::to_string(behind) + "]";
        if (ahead) return s + " [ahead " + std::to_string(ahead) + "]";
        if (behind) return s + " [behind " + std::to_string(behind) + "]";
        return s;
    }
    if (gone)
        return "Your branch is based on '" + up + "', but the upstream is gone.\n"
               "  (use \"git branch --unset-upstream\" to fixup)\n";
    if (!ahead && !behind) return "Your branch is up to date with '" + up + "'.\n";
    if (!behind)
        return "Your branch is ahead of '" + up + "' by " + plural(ahead, "commit", "commits") +
               ".\n  (use \"git push\" to publish your local commits)\n";
    if (!ahead)
        return "Your branch is behind '" + up + "' by " + plural(behind, "commit", "commits") +
               ", and can be fast-forwarded.\n  (use \"git pull\" to update your local branch)\n";
    return "Your branch and '" + up + "' have diverged,\nand have " + std::to_string(ahead) + " and " +
           std::to_string(behind) + " different commit" + (ahead + behind == 1 ? "" : "s") +
           " each, respectively.\n  (use \"git pull\" if you want to integrate the remote branch with yours)\n";
}

bool Git::dirty_worktree() {
    SData sd;
    if (!collect_status(*this, sd, 0, false, nullptr)) return false;
    return !sd.tracked.empty();
}

// Where a detached HEAD came from: the last checkout in HEAD's reflog
// ("v1", "refs/heads/main", "83c5103"); at when HEAD is still there.
std::string detached_from(Git& g, bool& at) {
    at = false;
    G<git_commit> head;
    if (!g.head_commit(head)) return "";
    G<git_reflog> log;
    if (git_reflog_read(log.out(), g.repo, "HEAD") == 0) {
        size_t n = git_reflog_entrycount(log.get());
        for (size_t i = 0; i < n; i++) {
            const git_reflog_entry* e = git_reflog_entry_byindex(log.get(), i);
            const char* m = git_reflog_entry_message(e);
            if (!m || !starts(m, "checkout: moving from ")) continue;
            std::string msg = m;
            size_t to = msg.rfind(" to ");
            if (to == std::string::npos) break;
            std::string name = trim(msg.substr(to + 4));
            const git_oid* noid = git_reflog_entry_id_new(e);
            std::string from;
            G<git_reference> ref;
            if (name != "HEAD" && git_reference_dwim(ref.out(), g.repo, name.c_str()) == 0) {
                G<git_object> o;
                if (git_reference_peel(o.out(), ref.get(), GIT_OBJECT_COMMIT) == 0 && git_oid_equal(git_object_id(o.get()), noid)) {
                    from = git_reference_name(ref.get());
                    // Not refs/heads/: git says "HEAD detached at refs/heads/main".
                    for (const char* p : {"refs/tags/", "refs/remotes/"})
                        if (starts(from, p)) {
                            from = from.substr(strlen(p));
                            break;
                        }
                }
            }
            if (from.empty()) from = g.abbrev(noid);
            at = git_oid_equal(git_commit_id(head.get()), noid);
            return from;
        }
    }
    at = true;
    return g.abbrev(git_commit_id(head.get()));
}

// "HEAD detached at v1" / "from 83c5103".
static std::string detached_text(Git& g) {
    G<git_commit> head;
    if (!g.head_commit(head)) return "HEAD (no branch)";
    bool at;
    std::string from = detached_from(g, at);
    return std::string("HEAD detached ") + (at ? "at " : "from ") + from;
}

// tmpl: the status in a commit message's comments: no hints, "Initial
// commit", and nothing after the lists.
static std::string status_long(Git& g, const SData& sd, int untracked_mode, bool show_ignored, bool amend = false,
                               bool tmpl = false) {
    std::string o;
    std::string branch = g.head_name();
    bool initial = g.unborn() && !amend;
    if (amend) {
        // --amend compares with the commit's parent: none for a root commit.
        G<git_commit> h;
        initial = g.head_commit(h) && git_commit_parentcount(h.get()) == 0;
    }
    bool detached = branch.empty();
    RebaseInfo rb = rebase_info(g);
    if (detached && rb.active)
        o += std::string(rb.apply ? "rebase" : "interactive rebase") + " in progress; onto " + rb.onto + "\n";
    else if (detached)
        o += detached_text(g) + "\n";
    else
        o += "On branch " + branch + "\n";
    if (!detached && !initial) {
        std::string t = g.tracking_text(branch, true);
        if (!t.empty()) o += t + "\n";
    }
    State st = repo_state(g);
    bool unmerged = false;
    for (auto& e : sd.tracked)
        if (e.stagemask) unmerged = true;
    bool am = vfs::exists(g.gitdir + "/rebase-apply/applying");
    if (am && st != State::Merge) {
        // git am stopped at a patch (an empty one: nothing to fix).
        std::string patch;
        bool empty = vfs::exists(g.gitdir + "/rebase-apply/patch") &&
                     vfs::read_file(g.gitdir + "/rebase-apply/patch", patch) && patch.empty();
        o += "You are in the middle of an am session.\n";
        if (empty) o += "The current patch is empty.\n";
        if (!empty) o += "  (fix conflicts and then run \"git am --continue\")\n";
        o += "  (use \"git am --skip\" to skip this patch)\n";
        if (empty) o += "  (use \"git am --allow-empty\" to record this patch as an empty commit)\n";
        o += "  (use \"git am --abort\" to restore the original branch)\n\n";
    } else if (rb.active && st != State::Merge) {
        if (!rb.apply) o += rebase_todo_text(g);
        std::string on = rb.branch.empty() ? "" : " '" + rb.branch + "' on '" + rb.onto + "'";
        if (unmerged) {
            o += rb.branch.empty() ? "You are currently rebasing.\n" : "You are currently rebasing branch" + on + ".\n";
            o += "  (fix conflicts and then run \"git rebase --continue\")\n"
                 "  (use \"git rebase --skip\" to skip this patch)\n"
                 "  (use \"git rebase --abort\" to check out the original branch)\n";
        } else if (rb.apply || vfs::exists(g.gitdir + "/MERGE_MSG")) {
            o += rb.branch.empty() ? "You are currently rebasing.\n" : "You are currently rebasing branch" + on + ".\n";
            o += "  (all conflicts fixed: run \"git rebase --continue\")\n";
        } else {
            o += rb.branch.empty() ? "You are currently editing a commit during a rebase.\n"
                                   : "You are currently editing a commit while rebasing branch" + on + ".\n";
            if (!amend)
                o += "  (use \"git commit --amend\" to amend the current commit)\n"
                     "  (use \"git rebase --continue\" once you are satisfied with your changes)\n";
        }
        o += "\n";
    } else if (st == State::Merge) {
        // A merge of git rebase -r: the todo list first.
        if (rb.active) o += rebase_todo_text(g) + "\n";
        if (unmerged)
            o += "You have unmerged paths.\n  (fix conflicts and run \"git commit\")\n"
                 "  (use \"git merge --abort\" to abort the merge)\n\n";
        else
            o += "All conflicts fixed but you are still merging.\n  (use \"git commit\" to conclude merge)\n\n";
    } else if (st == State::CherryPick || st == State::Revert) {
        bool pick = st == State::CherryPick;
        std::string head = trim(g.read_git_file(pick ? "CHERRY_PICK_HEAD" : "REVERT_HEAD"));
        git_oid id;
        std::string ab = git_oid_fromstr(&id, head.c_str()) == 0 ? g.abbrev(&id) : head.substr(0, 7);
        std::string op = pick ? "cherry-pick" : "revert";
        o += std::string("You are currently ") + (pick ? "cherry-picking" : "reverting") + " commit " + ab + ".\n";
        if (unmerged)
            o += "  (fix conflicts and run \"git " + op + " --continue\")\n";
        else
            o += "  (all conflicts fixed: run \"git " + op + " --continue\")\n";
        o += "  (use \"git " + op + " --skip\" to skip this patch)\n";
        o += "  (use \"git " + op + " --abort\" to cancel the " + op + " operation)\n\n";
    }
    std::string bisect_from;
    if (bisecting(g, bisect_from)) {
        o += bisect_from.empty() ? "You are currently bisecting.\n"
                                 : "You are currently bisecting, started from branch '" + bisect_from + "'.\n";
        o += "  (use \"git bisect reset\" to get back to the original branch)\n\n";
    }
    if (initial) o += tmpl ? "\nInitial commit\n\n" : "\nNo commits yet\n\n";
    bool from_commit = st != State::Merge && st != State::CherryPick;
    auto label = [](const SEntry& e, bool staged) -> std::string {
        char c = staged ? e.x : e.y;
        switch (c) {
        case 'A': return "new file:";
        case 'M': return "modified:";
        case 'D': return "deleted:";
        case 'R': return "renamed:";
        case 'C': return "copied:";
        case 'T': return "typechange:";
        default: return "unknown:";
        }
    };
    auto pad = [](const std::string& s, size_t w) { return s + std::string(w > s.size() ? w - s.size() : 1, ' '); };
    // Changes to be committed.
    std::string staged;
    for (auto& e : sd.tracked) {
        if (e.stagemask || e.x == ' ') continue;
        std::string p = g.quote(g.rel(e.path));
        if (!e.orig.empty()) p = g.quote(g.rel(e.orig)) + " -> " + p;
        staged += "\t" + pad(label(e, true), 12) + p + "\n";
    }
    bool committable = !staged.empty();
    if (!staged.empty()) {
        o += "Changes to be committed:\n";
        if (from_commit)
            o += initial ? "  (use \"git rm --cached <file>...\" to unstage)\n"
                         : "  (use \"git restore --staged <file>...\" to unstage)\n";
        o += staged + "\n";
    }
    // Unmerged paths.
    if (unmerged) {
        bool both_deleted = false, del_mod = false, not_deleted = false;
        std::string lines;
        for (auto& e : sd.tracked) {
            if (!e.stagemask) continue;
            static const char* how[] = {"", "both deleted:", "added by us:", "deleted by them:", "added by them:",
                                        "deleted by us:", "both added:", "both modified:"};
            if (e.stagemask == 1) both_deleted = true;
            else if (e.stagemask == 3 || e.stagemask == 5) del_mod = true;
            else not_deleted = true;
            lines += "\t" + pad(how[e.stagemask], 17) + g.quote(g.rel(e.path)) + "\n";
        }
        o += "Unmerged paths:\n";
        if (from_commit)
            o += initial ? "  (use \"git rm --cached <file>...\" to unstage)\n"
                         : "  (use \"git restore --staged <file>...\" to unstage)\n";
        if (!both_deleted)
            o += !del_mod ? "  (use \"git add <file>...\" to mark resolution)\n"
                          : "  (use \"git add/rm <file>...\" as appropriate to mark resolution)\n";
        else if (!del_mod && !not_deleted)
            o += "  (use \"git rm <file>...\" to mark resolution)\n";
        else
            o += "  (use \"git add/rm <file>...\" as appropriate to mark resolution)\n";
        o += lines + "\n";
    }
    // Changes not staged.
    std::string changed;
    bool has_deleted = false, dirty_sub = false;
    for (auto& e : sd.tracked) {
        if (e.stagemask || e.y == ' ') continue;
        if (e.y == 'D') has_deleted = true;
        std::string extra;
        if (e.is_sub && e.y == 'M' && (e.sub_commits || e.sub_mod || e.sub_untr)) {
            if (e.sub_commits) extra += "new commits, ";
            if (e.sub_mod) extra += "modified content, ";
            if (e.sub_untr) extra += "untracked content, ";
            extra = " (" + extra.substr(0, extra.size() - 2) + ")";
            if (e.sub_mod || e.sub_untr) dirty_sub = true;
        }
        changed += "\t" + pad(label(e, false), 12) + g.quote(g.rel(e.path)) + extra + "\n";
    }
    if (!changed.empty()) {
        o += "Changes not staged for commit:\n";
        o += has_deleted ? "  (use \"git add/rm <file>...\" to update what will be committed)\n"
                         : "  (use \"git add <file>...\" to update what will be committed)\n";
        o += "  (use \"git restore <file>...\" to discard changes in working directory)\n";
        if (dirty_sub) o += "  (commit or discard the untracked or modified content in submodules)\n";
        o += changed + "\n";
    }
    if (untracked_mode) {
        if (!sd.untracked.empty()) {
            o += "Untracked files:\n  (use \"git add <file>...\" to include in what will be committed)\n";
            for (auto& e : sd.untracked) o += "\t" + g.quote(g.rel(e.path)) + "\n";
            o += "\n";
        }
        if (show_ignored && !sd.ignored.empty()) {
            o += "Ignored files:\n  (use \"git add -f <file>...\" to include in what will be committed)\n";
            for (auto& e : sd.ignored) o += "\t" + g.quote(g.rel(e.path)) + "\n";
            o += "\n";
        }
    } else if (committable && !tmpl) {
        o += "Untracked files not listed (use -u option to show untracked files)\n";
    }
    if (tmpl) {
        // Without the hints.
        std::string t;
        for (size_t at = 0; at < o.size();) {
            size_t e = o.find('\n', at);
            if (e == std::string::npos) e = o.size();
            std::string l = o.substr(at, e - at);
            if (!starts(l, "  (")) t += l + "\n";
            at = e + 1;
        }
        return t;
    }
    if (committable) return o;
    if (amend)
        o += "No changes\n";
    else if (!changed.empty() || unmerged)
        o += "no changes added to commit (use \"git add\" and/or \"git commit -a\")\n";
    else if (untracked_mode && !sd.untracked.empty())
        o += "nothing added to commit but untracked files present (use \"git add\" to track)\n";
    else if (initial)
        o += "nothing to commit (create/copy files and use \"git add\" to track)\n";
    else if (!untracked_mode)
        o += "nothing to commit (use -u to show untracked files)\n";
    else
        o += "nothing to commit, working tree clean\n";
    return o;
}

int Git::cmd_status(std::vector<std::string> a) {
    int fmt = 0;   // 0 long, 1 short, 2 porcelain v1, 3 porcelain v2
    bool branch = false, z = false, show_ignored = false, long_set = false;
    int ignore_sub = -1;
    int untracked = 1;
    std::vector<std::string> paths;
    bool dashdash = false;
    for (size_t i = 0; i < a.size(); i++) {
        const std::string& s = a[i];
        if (dashdash || s.empty() || s[0] != '-' || s == "-") {
            paths.push_back(s);
            continue;
        }
        if (s == "--") dashdash = true;
        else if (s == "-s" || s == "--short") fmt = 1;
        else if (s == "--long") long_set = true, fmt = 0;
        else if (s == "--porcelain" || s == "--porcelain=v1" || s == "--porcelain=1") fmt = 2;
        else if (s == "--porcelain=v2" || s == "--porcelain=2") fmt = 3;
        else if (s == "-b" || s == "--branch") branch = true;
        else if (s == "--no-branch") branch = false;
        else if (s == "-z") z = true;
        else if (s == "-u" || s == "-uall" || s == "--untracked-files" || s == "--untracked-files=all") untracked = 2;
        else if (s == "-unormal" || s == "--untracked-files=normal") untracked = 1;
        else if (s == "-uno" || s == "--untracked-files=no") untracked = 0;
        else if (s == "--ignored" || starts(s, "--ignored=")) show_ignored = true;
        else if (s == "-sb" || s == "-bs") fmt = 1, branch = true;
        else if (s == "--ignore-submodules") ignore_sub = 3;
        else if (starts(s, "--ignore-submodules=")) ignore_sub = ignore_sub_level(s.substr(20));
        else if (s == "--show-stash" || s == "--no-renames" || s == "--renames" || s == "-v" || s == "--verbose" ||
                 starts(s, "--column") || s == "--no-column" ||
                 s == "--ahead-behind" || s == "--no-ahead-behind" || starts(s, "--find-renames") || s == "--no-optional-locks") {
        } else {
            c.err += "error: unknown option `" + s.substr(s.find_first_not_of('-')) + "'\n";
            return 129;
        }
    }
    (void)long_set;
    if (z && fmt == 0) fmt = 2;
    if (!open()) return 128;
    Specs sp;
    if (!pathspecs(paths, sp)) return 128;
    SData sd;
    struct IgnoreScope {
        explicit IgnoreScope(int v) { g_ignore_sub = v; }
        ~IgnoreScope() { g_ignore_sub = 0; }
    } iscope(ignore_sub >= 0 ? ignore_sub : ignore_sub_level(cfg_str("diff.ignoresubmodules", "none")));
    if (!collect_status(*this, sd, untracked, show_ignored, &sp)) return gfail();
    if (fmt == 0) {
        c.out += status_long(*this, sd, untracked, show_ignored);
        return 0;
    }
    std::string head = head_name();
    char eol = z ? '\0' : '\n';
    auto path_out = [&](const std::string& p) { return z ? p : quote(fmt == 1 ? rel(p) : p); };
    if (fmt == 3) {
        if (branch) {
            G<git_commit> hc;
            bool born = head_commit(hc);
            c.out += "# branch.oid " + (born ? hex(git_commit_id(hc.get())) : std::string("(initial)")) + eol;
            c.out += "# branch.head " + (head.empty() ? std::string("(detached)") : head) + eol;
            std::string up;
            size_t ah, bh;
            bool gone;
            if (!head.empty() && tracking(head, up, ah, bh, gone)) {
                c.out += "# branch.upstream " + up + eol;
                if (!gone) c.out += "# branch.ab +" + std::to_string(ah) + " -" + std::to_string(bh) + eol;
            }
        }
        char m[64];
        for (auto& e : sd.tracked) {
            if (e.stagemask) {
                G<git_index> idx;
                git_repository_index(idx.out(), repo);
                const git_index_entry *x1 = nullptr, *x2 = nullptr, *x3 = nullptr;
                git_index_conflict_get(&x1, &x2, &x3, idx.get(), e.path.c_str());
                git_oid zero{};
                snprintf(m, sizeof m, "%06o %06o %06o %06o", x1 ? x1->mode : 0, x2 ? x2->mode : 0, x3 ? x3->mode : 0, e.mw);
                c.out += std::string("u ") + e.x + e.y + " N... " + m + " " + hex(x1 ? &x1->id : &zero) + " " +
                         hex(x2 ? &x2->id : &zero) + " " + hex(x3 ? &x3->id : &zero) + " " + path_out(e.path) + eol;
                continue;
            }
            char xc = e.x == ' ' ? '.' : e.x, yc = e.y == ' ' ? '.' : e.y;
            snprintf(m, sizeof m, "%06o %06o %06o", e.mh, e.mi, e.mw);
            std::string sub = !e.is_sub ? "N..." : std::string("S") + (e.sub_commits ? 'C' : '.') +
                                                       (e.sub_mod ? 'M' : '.') + (e.sub_untr ? 'U' : '.');
            if (!e.orig.empty()) {
                c.out += std::string("2 ") + xc + yc + " " + sub + " " + m + " " + hex(&e.hh) + " " + hex(&e.hi) + " R" +
                         std::to_string(e.score) + " " + path_out(e.path) + (z ? '\0' : '\t') + path_out(e.orig) + eol;
            } else {
                c.out += std::string("1 ") + xc + yc + " " + sub + " " + m + " " + hex(&e.hh) + " " + hex(&e.hi) + " " +
                         path_out(e.path) + eol;
            }
        }
        for (auto& e : sd.untracked) c.out += "? " + path_out(e.path) + eol;
        for (auto& e : sd.ignored) c.out += "! " + path_out(e.path) + eol;
        return 0;
    }
    if (branch) {
        if (unborn())
            c.out += "## No commits yet on " + head + eol;
        else if (head.empty())
            c.out += std::string("## HEAD (no branch)") + eol;
        else
            c.out += "## " + head + tracking_text(head, false) + eol;
    }
    for (auto& e : sd.tracked) {
        char y = e.y;
        if (fmt == 1 && e.is_sub && y == 'M' && !e.sub_commits) y = e.sub_mod ? 'm' : e.sub_untr ? '?' : 'M';
        std::string line = std::string(1, e.x) + y + " ";
        if (!e.orig.empty()) {
            if (z)
                line += e.path + '\0' + e.orig;
            else
                line += path_out(e.orig) + " -> " + path_out(e.path);
        } else {
            line += path_out(e.path);
        }
        c.out += line + eol;
    }
    for (auto& e : sd.untracked) c.out += "?? " + path_out(e.path) + eol;
    for (auto& e : sd.ignored) c.out += "!! " + path_out(e.path) + eol;
    return 0;
}

// ── the index ──

namespace {

struct AddCtx {
    Git* g;
    bool dry = false, verbose = false;
    std::string* out;
};

int add_cb(const char* path, const char*, void* payload) {
    AddCtx* x = (AddCtx*)payload;
    std::string v = x->g->workdir == "/" ? "/" + std::string(path) : x->g->workdir + "/" + path;
    bool exists = vfs::exists(v) || vfs::stat(v).exists;
    if (x->dry || x->verbose) *x->out += std::string(exists ? "add '" : "remove '") + path + "'\n";
    return x->dry ? 1 : 0;
}

bool index_has(git_index* idx, const std::string& r) {
    if (r.empty()) return git_index_entrycount(idx) > 0;
    if (git_index_get_bypath(idx, r.c_str(), 0)) return true;
    for (int stage = 1; stage <= 3; stage++)
        if (git_index_get_bypath(idx, r.c_str(), stage)) return true;
    std::string pre = r + "/";
    size_t at = 0;
    if (git_index_find_prefix(&at, idx, pre.c_str()) == 0) return true;
    return false;
}

}   // namespace

static bool pathspec_matches(Git& g, git_index* idx, const std::string& r) {
    if (r.empty()) return true;
    std::string v = g.workdir == "/" ? "/" + r : g.workdir + "/" + r;
    if (vfs::exists(v) || vfs::stat(v).exists) return true;
    if (index_has(idx, r)) return true;
    if (has_glob_chars(r)) {
        Specs sp;
        sp.v = {r};
        git_strarray arr = sp.arr();
        G<git_pathspec> ps;
        if (git_pathspec_new(ps.out(), &arr) < 0) return false;
        git_pathspec_match_list* ml = nullptr;
        bool any = false;
        if (git_pathspec_match_index(&ml, idx, GIT_PATHSPEC_NO_MATCH_ERROR, ps.get()) == 0) {
            any = git_pathspec_match_list_entrycount(ml) > 0;
            git_pathspec_match_list_free(ml);
        }
        if (!any && git_pathspec_match_workdir(&ml, g.repo, 0, ps.get()) == 0) {
            any = git_pathspec_match_list_entrycount(ml) > 0;
            git_pathspec_match_list_free(ml);
        }
        return any;
    }
    return false;
}

int Git::cmd_add(std::vector<std::string> a) {
    bool all = false, update = false, force = false, dry = false, verbose = false, no_all = false, intent = false;
    std::string chmod_arg;
    bool has_chmod = false, chmod_failed = false;
    std::vector<std::string> paths;
    bool dashdash = false;
    for (size_t i = 0; i < a.size(); i++) {
        const std::string& s = a[i];
        if (dashdash || s.empty() || s[0] != '-' || s == "-") {
            paths.push_back(s);
            continue;
        }
        if (s == "--") dashdash = true;
        else if (s == "-A" || s == "--all" || s == "--no-ignore-removal") all = true;
        else if (s == "--no-all" || s == "--ignore-removal") no_all = true;
        else if (s == "-u" || s == "--update") update = true;
        else if (s == "-f" || s == "--force") force = true;
        else if (s == "-n" || s == "--dry-run") dry = true;
        else if (s == "-v" || s == "--verbose") verbose = true;
        else if (s == "-N" || s == "--intent-to-add") intent = true;
        else if (starts(s, "--chmod=")) chmod_arg = s.substr(8);
        else if (s == "--chmod" && i + 1 < a.size()) chmod_arg = a[++i];
        else if (s == "--ignore-errors" || s == "--ignore-missing" || s == "--refresh" || s == "--renormalize" ||
                 s == "--sparse")
            ;
        else if (s == "-p" || s == "--patch" || s == "-i" || s == "--interactive" || s == "-e" || s == "--edit")
            return fatal("'git add " + s + "' asks questions on a terminal, which OpenCodeNX's git can't: add whole files, "
                         "or edit them first");
        else if (s.size() > 2 && s[1] != '-') {
            // Bundled short options: -Av, -fn, ...
            std::string word = s;
            for (size_t k = 1; k < word.size(); k++) a.push_back(std::string("-") + word[k]);
        } else {
            c.err += "error: unknown option `" + s.substr(s.find_first_not_of('-')) + "'\n";
            return 129;
        }
    }
    for (const std::string& s : a)
        if (starts(s, "--chmod")) has_chmod = true;
    if (has_chmod && (chmod_arg.size() != 2 || (chmod_arg[0] != '+' && chmod_arg[0] != '-') || chmod_arg[1] != 'x'))
        return fatal("--chmod param '" + chmod_arg + "' must be either -x or +x");
    if (!open()) return 128;
    if (paths.empty() && !all && !update) {
        c.err += "Nothing specified, nothing added.\n";
        hint("Maybe you wanted to say 'git add .'?\nTurn this message off by running\n"
             "\"git config advice.addEmptyPathspec false\"");
        return 0;
    }
    G<git_index> idx;
    if (git_repository_index(idx.out(), repo) < 0) return gfail();
    std::vector<std::string> ignored_paths, keep;
    for (const std::string& p : paths) {
        std::string r;
        if (!repo_path(p, r)) return 128;
        if (!pathspec_matches(*this, idx.get(), r)) return fatal("pathspec '" + p + "' did not match any files");
        int ign = 0;
        std::string v = r.empty() ? workdir : (workdir == "/" ? "/" + r : workdir + "/" + r);
        if (!force && !r.empty() && vfs::exists(v) && !index_has(idx.get(), r) &&
            git_ignore_path_is_ignored(&ign, repo, (vfs::is_dir(v) ? r + "/" : r).c_str()) == 0 && ign) {
            ignored_paths.push_back(r);
            continue;
        }
        keep.push_back(p);
    }
    if (!dry) c.before_write(gitdir + "/index");
    AddCtx x{this, dry, verbose, &c.out};
    if (!keep.empty() || all || update) {
        Specs sp;
        if (!pathspecs(keep, sp)) return 128;
        git_strarray arr = sp.arr();
        if (intent) {
            for (const std::string& r : sp.v) {
                if (git_index_get_bypath(idx.get(), r.c_str(), 0)) continue;
                git_index_entry e{};
                e.path = r.c_str();
                e.mode = GIT_FILEMODE_BLOB;
                GIT_INDEX_ENTRY_STAGE_SET(&e, 0);
                e.flags_extended |= GIT_INDEX_ENTRY_INTENT_TO_ADD;
                git_oid empty;
                git_blob_create_from_buffer(&empty, repo, "", 0);
                e.id = empty;
                if (!dry && git_index_add(idx.get(), &e) < 0) return gfail();
                if (dry || verbose) c.out += "add '" + r + "'\n";
            }
        } else {
            if (!update && git_index_add_all(idx.get(), &arr, force ? GIT_INDEX_ADD_FORCE : GIT_INDEX_ADD_DEFAULT, add_cb, &x) < 0)
                return gfail();
            if (!no_all && git_index_update_all(idx.get(), &arr, add_cb, &x) < 0) return gfail();
        }
        rethrow();
        if (has_chmod) {
            // Like git's chmod_pathspec: flip the executable bit of every regular file the paths match.
            G<git_pathspec> ps;
            if (git_pathspec_new(ps.out(), &arr) < 0) return gfail();
            std::vector<std::string> bad;
            for (size_t k = 0; k < git_index_entrycount(idx.get()); k++) {
                const git_index_entry* e = git_index_get_byindex(idx.get(), k);
                if (!e || !git_pathspec_matches_path(ps.get(), 0, e->path)) continue;
                if ((e->mode & 0170000) != 0100000) {
                    bad.push_back(e->path);
                    continue;
                }
                if (dry) continue;
                git_index_entry ne = *e;
                ne.mode = chmod_arg[0] == '+' ? GIT_FILEMODE_BLOB_EXECUTABLE : GIT_FILEMODE_BLOB;
                if (ne.mode == e->mode) continue;
                if (git_index_add(idx.get(), &ne) < 0) return gfail();
            }
            for (auto& b : bad) c.err += std::string("error: cannot chmod ") + chmod_arg[0] + "x '" + b + "'\n";
            if (!bad.empty()) chmod_failed = true;
        }
        if (!dry && git_index_write(idx.get()) < 0) return gfail();
    }
    if (!ignored_paths.empty()) {
        c.err += "The following paths are ignored by one of your .gitignore files:\n";
        for (auto& r : ignored_paths) c.err += r + "\n";
        hint("Use -f if you really want to add them.\nTurn this message off by running\n"
             "\"git config advice.addIgnoredFile false\"");
        return 1;
    }
    return chmod_failed ? 1 : 0;
}

int Git::cmd_rm(std::vector<std::string> a) {
    bool cached = false, force = false, recursive = false, dry = false, quiet = false, ignore_unmatch = false;
    std::vector<std::string> paths;
    bool dashdash = false;
    for (size_t i = 0; i < a.size(); i++) {
        const std::string& s = a[i];
        if (dashdash || s.empty() || s[0] != '-' || s == "-") {
            paths.push_back(s);
            continue;
        }
        if (s == "--") dashdash = true;
        else if (s == "--cached") cached = true;
        else if (s == "-f" || s == "--force") force = true;
        else if (s == "-r") recursive = true;
        else if (s == "-n" || s == "--dry-run") dry = true;
        else if (s == "-q" || s == "--quiet") quiet = true;
        else if (s == "--ignore-unmatch") ignore_unmatch = true;
        else if (s == "--sparse") ;
        else if (s.size() > 2 && s[1] != '-') {
            std::string word = s;
            for (size_t k = 1; k < word.size(); k++) a.push_back(std::string("-") + word[k]);
        } else {
            c.err += "error: unknown option `" + s.substr(s.find_first_not_of('-')) + "'\n";
            return 129;
        }
    }
    if (!open()) return 128;
    if (paths.empty()) {
        c.err += "usage: git rm [-f | --force] [-n] [-r] [--cached] [--ignore-unmatch]\n"
                 "              [--quiet] [--pathspec-from-file=<file> [--pathspec-file-nul]]\n"
                 "              [--] [<pathspec>...]\n\n";
        return 129;
    }
    G<git_index> idx;
    if (git_repository_index(idx.out(), repo) < 0) return gfail();
    std::vector<std::string> victims;
    std::set<std::string> seen;
    for (const std::string& p : paths) {
        std::string r;
        if (!repo_path(p, r)) return 128;
        std::vector<std::string> hits;
        size_t n = git_index_entrycount(idx.get());
        bool dir_hit = false;
        for (size_t i = 0; i < n; i++) {
            const git_index_entry* e = git_index_get_byindex(idx.get(), i);
            std::string ep = e->path;
            bool m = false;
            if (r.empty()) {
                m = true;
                dir_hit = true;
            } else if (ep == r) {
                m = true;
            } else if (ep.compare(0, r.size() + 1, r + "/") == 0) {
                m = true;
                dir_hit = true;
            } else if (has_glob_chars(r) && fnmatch_case(r, ep, false)) {
                m = true;
            }
            if (m) hits.push_back(ep);
        }
        if (hits.empty()) {
            if (ignore_unmatch) continue;
            return fatal("pathspec '" + p + "' did not match any files");
        }
        if (dir_hit && !recursive) return fatal("not removing '" + (r.empty() ? p : r) + "' recursively without -r");
        for (auto& h : hits)
            if (seen.insert(h).second) victims.push_back(h);
    }
    // A submodule goes from .gitmodules too, so that file must be staged.
    for (auto& p : victims) {
        const git_index_entry* ie = git_index_get_bypath(idx.get(), p.c_str(), 0);
        if (ie && (ie->mode & 0170000) == 0160000 && !gitmodules_staged_ok(*this))
            return fatal("please stage your changes to .gitmodules or stash them to proceed");
    }
    // git's safety checks: don't lose what is only in the index or the file.
    if (!force) {
        G<git_commit> hc;
        G<git_tree> ht;
        if (head_commit(hc)) git_commit_tree(ht.out(), hc.get());
        std::vector<std::string> both, staged, local;
        for (auto& p : victims) {
            const git_index_entry* ie = git_index_get_bypath(idx.get(), p.c_str(), 0);
            if (!ie) continue;
            bool in_head = false, same_head = false;
            if (ht) {
                G<git_tree_entry> te;
                if (git_tree_entry_bypath(te.out(), ht.get(), p.c_str()) == 0) {
                    in_head = true;
                    same_head = git_oid_equal(git_tree_entry_id(te.get()), &ie->id) && git_tree_entry_filemode(te.get()) == (git_filemode_t)ie->mode;
                }
            }
            std::string v = workdir == "/" ? "/" + p : workdir + "/" + p;
            bool wt_exists = vfs::exists(v);
            bool same_wt = true;
            if ((ie->mode & 0170000) == 0160000) {
                // A submodule: its checked-out commit, its changes, its untracked files.
                bool mod = false, untr = false;
                git_oid h{};
                if (submodule_dirt(*this, p, mod, untr, &h)) same_wt = git_oid_equal(&h, &ie->id) && !mod && !untr;
            } else if (wt_exists) {
                git_oid wid;
                if (git_blob_create_from_workdir(&wid, repo, p.c_str()) == 0) same_wt = git_oid_equal(&wid, &ie->id);
                // Writing the blob just to compare is what libgit2 offers; it lands in the object store.
            }
            bool staged_change = !in_head || !same_head;
            if (!in_head && !wt_exists) staged_change = false;
            if (staged_change && wt_exists && !same_wt)
                both.push_back(p);
            else if (!cached && staged_change && (in_head || wt_exists))
                staged.push_back(p);
            else if (!cached && wt_exists && !same_wt)
                local.push_back(p);
        }
        auto report = [&](const std::vector<std::string>& v, const char* one, const char* many, const char* tail) {
            if (v.empty()) return;
            c.err += std::string("error: ") + (v.size() == 1 ? one : many) + "\n";
            for (auto& p : v) c.err += "    " + p + "\n";
            c.err += tail;
        };
        if (!cached && !staged.empty()) {
            // A new file only staged (not in HEAD) needs --cached or -f too.
        }
        report(both, "the following file has staged content different from both the\nfile and the HEAD:",
               "the following files have staged content different from both the\nfile and the HEAD:", "(use -f to force removal)\n");
        report(staged, "the following file has changes staged in the index:",
               "the following files have changes staged in the index:",
               "(use --cached to keep the file, or -f to force removal)\n");
        report(local, "the following file has local modifications:", "the following files have local modifications:",
               "(use --cached to keep the file, or -f to force removal)\n");
        if (!both.empty() || !staged.empty() || !local.empty()) return 1;
    }
    for (auto& p : victims)
        if (!quiet) c.out += "rm '" + p + "'\n";
    if (dry) return 0;
    c.before_write(gitdir + "/index");
    bool gitmodules_changed = false;
    for (auto& p : victims) {
        const git_index_entry* ie = git_index_get_bypath(idx.get(), p.c_str(), 0);
        if (!cached && ie && (ie->mode & 0170000) == 0160000) {
            // The submodule's work tree goes (its repository stays in .git/modules).
            std::string v = workdir == "/" ? "/" + p : workdir + "/" + p;
            if (vfs::is_dir(v + "/.git") && !absorb_submodule_gitdir(*this, p)) return 128;
            if (vfs::exists(v)) {
                c.before_write(v);
                vfs::remove_tree(v);
            }
            if (remove_from_gitmodules(*this, p)) gitmodules_changed = true;
            git_index_remove_bypath(idx.get(), p.c_str());
            continue;
        }
        if (!cached) {
            std::string v = workdir == "/" ? "/" + p : workdir + "/" + p;
            if (vfs::exists(v) || vfs::stat(v).exists) {
                c.before_write(v);
                vfs::remove_file(v);
                // Folders left empty go too, as git removes them.
                std::string d = vfs::dirname(v);
                while (d.size() > workdir.size() && d != workdir) {
                    std::vector<vfs::Entry> ents;
                    if (!vfs::list_dir(d, ents) || !ents.empty()) break;
                    if (!vfs::remove_tree(d)) break;
                    d = vfs::dirname(d);
                }
            }
        }
        git_index_remove_bypath(idx.get(), p.c_str());
    }
    if (gitmodules_changed) git_index_add_bypath(idx.get(), ".gitmodules");
    if (git_index_write(idx.get()) < 0) return gfail();
    return 0;
}

int Git::cmd_mv(std::vector<std::string> a) {
    bool force = false, dry = false, verbose = false, skip = false;
    std::vector<std::string> args;
    bool dashdash = false;
    for (const std::string& s : a) {
        if (dashdash || s.empty() || s[0] != '-' || s == "-") {
            args.push_back(s);
            continue;
        }
        if (s == "--") dashdash = true;
        else if (s == "-f" || s == "--force") force = true;
        else if (s == "-n" || s == "--dry-run") dry = true;
        else if (s == "-v" || s == "--verbose") verbose = true;
        else if (s == "-k") skip = true;
        else if (s == "--sparse") ;
        else {
            c.err += "error: unknown option `" + s.substr(s.find_first_not_of('-')) + "'\n";
            return 129;
        }
    }
    if (!open()) return 128;
    if (args.size() < 2) {
        c.err += "usage: git mv [<options>] <source>... <destination>\n\n";
        return 129;
    }
    G<git_index> idx;
    if (git_repository_index(idx.out(), repo) < 0) return gfail();
    std::string dst_arg = args.back();
    args.pop_back();
    std::string dst;
    if (!repo_path(dst_arg, dst)) return 128;
    auto vpath = [&](const std::string& r) { return r.empty() ? workdir : (workdir == "/" ? "/" + r : workdir + "/" + r); };
    bool dst_dir = vfs::is_dir(vpath(dst));
    if (args.size() > 1 && !dst_dir) return fatal("destination '" + dst + "' is not a directory");
    struct Move { std::string from, to; };
    std::vector<Move> moves;
    for (const std::string& s : args) {
        std::string src;
        if (!repo_path(s, src)) return 128;
        std::string to = dst_dir ? (dst.empty() ? vfs::basename(src) : dst + "/" + vfs::basename(src)) : dst;
        std::string err;
        bool src_exists = vfs::exists(vpath(src)) || vfs::stat(vpath(src)).exists;
        bool src_dir = vfs::is_dir(vpath(src));
        if (!src_exists)
            err = "bad source";
        else if (src == to || (src_dir && starts(to + "/", (src + "/").c_str())))
            err = src == to ? "can not move directory into itself" : "can not move directory into itself";
        else if (!src_dir && !git_index_get_bypath(idx.get(), src.c_str(), 0))
            err = "not under version control";
        else if (src_dir && !index_has(idx.get(), src))
            err = "source directory is empty";
        else if (vfs::exists(vpath(to)) && !force)
            err = "destination exists";
        if (!err.empty()) {
            if (skip) continue;
            return fatal(err + ", source=" + src + ", destination=" + to);
        }
        // Moving a submodule rewrites .gitmodules, which must be staged.
        bool has_sub = false;
        for (size_t i = 0, n = git_index_entrycount(idx.get()); i < n; i++) {
            const git_index_entry* e = git_index_get_byindex(idx.get(), i);
            std::string p = e->path;
            if (e->mode == GIT_FILEMODE_COMMIT && (p == src || p.compare(0, src.size() + 1, src + "/") == 0)) has_sub = true;
        }
        if (has_sub && !gitmodules_staged_ok(*this))
            return fatal("Please stage your changes to .gitmodules or stash them to proceed");
        moves.push_back({src, to});
    }
    for (auto& m : moves) {
        if (dry) c.out += "Checking rename of '" + m.from + "' to '" + m.to + "'\n";
        if (dry || verbose) c.out += "Renaming " + m.from + " to " + m.to + "\n";
    }
    if (dry) return 0;
    c.before_write(gitdir + "/index");
    bool gitmodules_changed = false;
    for (auto& m : moves) {
        // Submodules in the move, with the git dirs their .git files name.
        struct Sub { std::string from, to, gitdir; };
        std::vector<Sub> subs;
        for (size_t i = 0, n = git_index_entrycount(idx.get()); i < n; i++) {
            const git_index_entry* e = git_index_get_byindex(idx.get(), i);
            std::string p = e->path;
            if (e->mode != GIT_FILEMODE_COMMIT) continue;
            if (p == m.from) subs.push_back({p, m.to, submodule_gitfile(*this, p)});
            else if (p.compare(0, m.from.size() + 1, m.from + "/") == 0)
                subs.push_back({p, m.to + p.substr(m.from.size()), submodule_gitfile(*this, p)});
        }
        c.before_write(vpath(m.from));
        c.before_write(vpath(m.to));
        if (force && vfs::is_file(vpath(m.to))) vfs::remove_file(vpath(m.to));
        std::string err;
        if (!vfs::rename(vpath(m.from), vpath(m.to), &err))
            return fatal("renaming '" + m.from + "' failed: " + err);
        // The index entries move with it.
        std::vector<std::pair<std::string, std::string>> ren;
        size_t n = git_index_entrycount(idx.get());
        for (size_t i = 0; i < n; i++) {
            const git_index_entry* e = git_index_get_byindex(idx.get(), i);
            std::string p = e->path;
            if (p == m.from) ren.push_back({p, m.to});
            else if (p.compare(0, m.from.size() + 1, m.from + "/") == 0) ren.push_back({p, m.to + p.substr(m.from.size())});
        }
        for (auto& r : ren) {
            const git_index_entry* e = git_index_get_bypath(idx.get(), r.first.c_str(), 0);
            if (!e) continue;
            git_index_entry ne = *e;
            ne.path = r.second.c_str();
            if (git_index_add(idx.get(), &ne) < 0) return gfail();
            git_index_remove(idx.get(), r.first.c_str(), 0);
        }
        for (auto& sm : subs) {
            if (gitmodules_set_path(*this, sm.from, sm.to)) gitmodules_changed = true;
            if (!sm.gitdir.empty()) connect_submodule(*this, sm.to, sm.gitdir);
        }
    }
    if (gitmodules_changed && git_index_add_bypath(idx.get(), ".gitmodules") < 0) return gfail();
    if (git_index_write(idx.get()) < 0) return gfail();
    return 0;
}

// ── commits ──

// Moves HEAD (its branch, or HEAD itself when detached) to a commit.
bool move_head(Git& g, const git_oid* id, const std::string& msg) {
    G<git_reference> head, out;
    if (git_reference_lookup(head.out(), g.repo, "HEAD") < 0) return false;
    if (git_reference_type(head.get()) == GIT_REFERENCE_SYMBOLIC) {
        std::string target = git_reference_symbolic_target(head.get());
        g.c.before_write(g.gitdir + "/" + target);
        return git_reference_create(out.out(), g.repo, target.c_str(), id, 1, msg.c_str()) == 0;
    }
    g.c.before_write(g.gitdir + "/HEAD");
    return git_reference_create(out.out(), g.repo, "HEAD", id, 1, msg.c_str()) == 0;
}

void write_orig_head(Git& g, const git_oid* id) {
    g.c.before_write(g.gitdir + "/ORIG_HEAD");
    g.write_git_file("ORIG_HEAD", g.hex(id) + "\n");
}

std::string clean_message(const std::string& msg, bool strip_comments) {
    git_buf b = GIT_BUF_INIT;
    if (git_message_prettify(&b, msg.c_str(), strip_comments, '#') < 0) return msg;
    std::string s(b.ptr, b.size);
    git_buf_dispose(&b);
    return s;
}

// "[master (root-commit) 5bc8df5] first", then the stats, as git commit,
// cherry-pick and revert print them.
std::string commit_summary(Git& g, git_commit* cm, bool show_date, bool amended) {
    std::string head = g.head_name();
    if (head.empty()) head = "detached HEAD";
    unsigned np = git_commit_parentcount(cm);
    std::string o = "[" + head + (np == 0 && !amended ? " (root-commit)" : "") + " " + g.abbrev(git_commit_id(cm)) + "] " +
                    subject_of(git_commit_message(cm)) + "\n";
    const git_signature* au = git_commit_author(cm);
    const git_signature* co = git_commit_committer(cm);
    if (std::string(au->name) != co->name || std::string(au->email) != co->email)
        o += std::string(" Author: ") + au->name + " <" + au->email + ">\n";
    if (show_date) o += " Date: " + g.date(au->when, "default") + "\n";
    if (np > 1) return o;
    G<git_tree> t, pt;
    git_commit_tree(t.out(), cm);
    if (np == 1) {
        G<git_commit> p;
        if (git_commit_parent(p.out(), cm, 0) == 0) git_commit_tree(pt.out(), p.get());
    }
    LogOpts lo;
    G<git_diff> d(g.diff_trees(pt.get(), t.get(), lo, true));
    if (!d) return o;
    std::vector<FileStat> fs;
    g.stats(d.get(), fs);
    if (fs.empty()) return o;
    return o + g.shortstat_text(fs) + g.summary_text(fs);
}

int Git::finish_merge_state() {
    for (const char* f : {"MERGE_HEAD", "MERGE_MSG", "MERGE_MODE", "CHERRY_PICK_HEAD", "REVERT_HEAD", "SQUASH_MSG",
                          "AUTO_MERGE"})
        if (vfs::exists(gitdir + "/" + f)) {
            c.before_write(gitdir + "/" + f);
            remove_git_file(f);
        }
    return 0;
}

// git's choice of editor: "" when the terminal is dumb and none is set.
std::string editor_name(Git& g, bool sequence) {
    auto env = [&](const char* n) { return g.c.sh->isset(n) ? g.c.sh->get(n) : std::string(); };
    std::string e;
    if (sequence) {
        e = env("GIT_SEQUENCE_EDITOR");
        if (e.empty()) e = g.cfg_str("sequence.editor");
        if (!e.empty()) return e;
    }
    std::string term = env("TERM");
    bool dumb = term.empty() || term == "dumb";
    e = env("GIT_EDITOR");
    if (e.empty()) e = g.cfg_str("core.editor");
    if (e.empty() && !dumb) e = env("VISUAL");
    if (e.empty()) e = env("EDITOR");
    if (e.empty() && !dumb) e = "vi";
    return e;
}

int launch_editor(Git& g, const std::string& vpath, bool sequence) {
    std::string e = editor_name(g, sequence);
    if (e.empty()) {
        g.c.err += "error: Terminal is dumb, but EDITOR unset\n";
        return -1;
    }
    if (e == ":") return 0;
    // git runs it through the shell, the file as "$1". A plain name that
    // isn't a command can't be started at all.
    bool plain = e.find_first_of("|&;<>()$`\\\"' \t\n*?[#~=%") == std::string::npos;
    std::string out;
    if (plain && g.c.sh->run_script("command -v \"$1\" >/dev/null 2>&1", {"sh", e}, nullptr, false, out, true) != 0) {
        g.c.err += "error: cannot run " + e + ": No such file or directory\n";
        g.c.err += "error: unable to start editor '" + e + "'\n";
        return -1;
    }
    live_out(g.c);
    out.clear();
    int st = g.c.sh->run_script(e + " \"$@\"", {e, vpath}, nullptr, false, out, true);
    g.c.out += out;
    live_out(g.c);
    if (st != 0) {
        g.c.err += "error: There was a problem with the editor '" + e + "'.\n";
        return -1;
    }
    return 0;
}

static int no_editor(Git& g) {
    if (!editor_name(g).empty()) g.c.err += "error: There was a problem with the editor '" + editor_name(g) + "'.\n";
    else g.c.err += "error: Terminal is dumb, but EDITOR unset\n";
    g.c.err += "Please supply the message using either -m or -F option.\n";
    return 1;
}

static int unmerged_fail(Git& g, const std::string& what) {
    g.c.err += "error: " + what + " is not possible because you have unmerged files.\n";
    g.hint("Fix them up in the work tree, and then use 'git add/rm <file>'\n"
           "as appropriate to mark resolution and make a commit.");
    return g.fatal("Exiting because of an unresolved conflict.");
}

int Git::cmd_commit(std::vector<std::string> a) {
    std::vector<std::string> msgs, paths, trailers;
    std::string file, reuse, author, date_opt, fixup, squash, cleanup = "default";
    bool all = false, amend = false, allow_empty = false, allow_empty_msg = false, quiet = false, signoff = false;
    bool reset_author = false, include = false, dry = false, reuse_edit = false, verbose = false;
    int edit_flag = -1;   // -e 1, --no-edit 0
    std::string tmpl_file;
    bool dashdash = false;
    for (size_t i = 0; i < a.size(); i++) {
        const std::string& s = a[i];
        std::string v;
        if (dashdash || s.empty() || s[0] != '-' || s == "-") {
            paths.push_back(s);
            continue;
        }
        if (s == "--") dashdash = true;
        else if (take_value(a, i, "-m", "--message", v)) msgs.push_back(v);
        else if (take_value(a, i, "-F", "--file", v)) file = v;
        else if (take_value(a, i, "-C", "--reuse-message", v)) reuse = v;
        else if (take_value(a, i, "-c", "--reedit-message", v)) reuse = v, reuse_edit = true;
        else if (take_value(a, i, "", "--author", v)) author = v;
        else if (take_value(a, i, "", "--date", v)) date_opt = v;
        else if (take_value(a, i, "", "--fixup", v)) fixup = v;
        else if (take_value(a, i, "", "--squash", v)) squash = v;
        else if (take_value(a, i, "", "--cleanup", v)) cleanup = v;
        else if (take_value(a, i, "", "--trailer", v)) trailers.push_back(v);
        else if (take_value(a, i, "-t", "--template", v)) tmpl_file = v;
        else if (s == "-a" || s == "--all") all = true;
        else if (s == "--amend") amend = true;
        else if (s == "--allow-empty") allow_empty = true;
        else if (s == "--allow-empty-message") allow_empty_msg = true;
        else if (s == "-q" || s == "--quiet") quiet = true;
        else if (s == "-s" || s == "--signoff") signoff = true;
        else if (s == "--no-edit") edit_flag = 0;
        else if (s == "-e" || s == "--edit") edit_flag = 1;
        else if (s == "-v" || s == "--verbose") verbose = true;
        else if (s == "--reset-author") reset_author = true;
        else if (s == "-i" || s == "--include") include = true;
        else if (s == "-o" || s == "--only") ;
        else if (s == "--dry-run") dry = true;
        else if (s == "-n" || s == "--no-verify" || s == "--verify" ||
                 s == "--no-gpg-sign" || s == "--status" || s == "--no-status" || s == "--short" || s == "--porcelain" ||
                 s == "--long" || s == "-z" || starts(s, "-u") || starts(s, "--untracked-files") || s == "--no-post-rewrite")
            ;
        else if (s == "-S" || starts(s, "--gpg-sign"))
            return fatal("OpenCodeNX's git can't sign commits");
        else if (s == "-p" || s == "--patch" || s == "--interactive")
            return fatal("'git commit " + s + "' asks questions on a terminal, which OpenCodeNX's git can't");
        else if (s.size() > 2 && s[1] != '-' && s[1] != 'm' && s[1] != 'F' && s[1] != 'C' && s[1] != 'c') {
            // -am "msg", -qa, ...
            std::string word = s;
            size_t at = i + 1;
            for (size_t k = 1; k < word.size(); k++) {
                if (word[k] == 'm' || word[k] == 'F' || word[k] == 'C' || word[k] == 'c') {
                    std::string opt = std::string("-") + word[k];
                    a.insert(a.begin() + at++, opt);
                    if (k + 1 < word.size()) a.insert(a.begin() + at++, word.substr(k + 1));
                    break;
                }
                a.insert(a.begin() + at++, std::string("-") + word[k]);
            }
        } else {
            c.err += "error: unknown option `" + s.substr(s.find_first_not_of('-')) + "'\n";
            return 129;
        }
    }
    if (!open()) return 128;
    if (all && !paths.empty()) return fatal("paths '" + paths[0] + " ...' with -a does not make sense");
    State st = repo_state(*this);
    if (!paths.empty() && st == State::Merge && !include) return fatal("cannot do a partial commit during a merge.");
    G<git_index> idx;
    if (git_repository_index(idx.out(), repo) < 0) return gfail();
    G<git_commit> head;
    bool born = head_commit(head);
    if (amend && !born) return fatal("You have nothing to amend.");
    if (amend && st == State::Merge) return fatal("You are in the middle of a merge -- cannot amend.");
    if (!dry) c.before_write(gitdir + "/index");
    // -a: everything tracked, conflicts included.
    if (all) {
        std::vector<std::string> conflicted;
        size_t n = git_index_entrycount(idx.get());
        for (size_t i = 0; i < n; i++) {
            const git_index_entry* e = git_index_get_byindex(idx.get(), i);
            if (GIT_INDEX_ENTRY_STAGE(e) > 0) conflicted.push_back(e->path);
        }
        for (auto& p : conflicted) {
            std::string v = workdir == "/" ? "/" + p : workdir + "/" + p;
            if (vfs::exists(v)) git_index_add_bypath(idx.get(), p.c_str());
            else git_index_remove_bypath(idx.get(), p.c_str());
        }
        if (git_index_update_all(idx.get(), nullptr, nullptr, nullptr) < 0) return gfail();
    }
    // Paths: those files as they are in the work tree, the rest as in HEAD.
    G<git_index> only;
    if (!paths.empty()) {
        std::set<std::string> chosen;
        G<git_tree> ht;
        if (born) git_commit_tree(ht.out(), head.get());
        for (const std::string& p : paths) {
            std::string r;
            if (!repo_path(p, r)) return 128;
            bool hit = false;
            size_t n = git_index_entrycount(idx.get());
            for (size_t i = 0; i < n; i++) {
                const git_index_entry* e = git_index_get_byindex(idx.get(), i);
                std::string ep = e->path;
                if (r.empty() || ep == r || ep.compare(0, r.size() + 1, r + "/") == 0 ||
                    (has_glob_chars(r) && fnmatch_case(r, ep, false))) {
                    chosen.insert(ep);
                    hit = true;
                }
            }
            if (!hit && ht) {
                G<git_tree_entry> te;
                if (git_tree_entry_bypath(te.out(), ht.get(), r.c_str()) == 0) {
                    chosen.insert(r);
                    hit = true;
                }
            }
            if (!hit) return error("pathspec '" + p + "' did not match any file(s) known to git");
        }
        for (auto& p : chosen) {
            std::string v = workdir == "/" ? "/" + p : workdir + "/" + p;
            if (vfs::exists(v)) git_index_add_bypath(idx.get(), p.c_str());
            else git_index_remove_bypath(idx.get(), p.c_str());
        }
        if (!include) {
            if (git_index_new(only.out()) < 0) return gfail();
            if (ht && git_index_read_tree(only.get(), ht.get()) < 0) return gfail();
            for (auto& p : chosen) {
                const git_index_entry* e = git_index_get_bypath(idx.get(), p.c_str(), 0);
                if (e) git_index_add(only.get(), e);
                else git_index_remove_bypath(only.get(), p.c_str());
            }
        }
    }
    if (git_index_has_conflicts(idx.get())) {
        if (!dry && (all || !paths.empty())) git_index_write(idx.get());
        return unmerged_fail(*this, "Committing");
    }
    // The tree.
    git_oid tree_id;
    if (git_index_write_tree_to(&tree_id, only ? only.get() : idx.get(), repo) < 0) return gfail();
    if (!dry && git_index_write(idx.get()) < 0) return gfail();
    G<git_tree> tree;
    if (git_tree_lookup(tree.out(), repo, &tree_id) < 0) return gfail();
    // What it is compared with: HEAD, or HEAD's parent when amending.
    std::vector<G<git_commit>> parents;
    if (amend) {
        for (unsigned i = 0; i < git_commit_parentcount(head.get()); i++) {
            G<git_commit> p;
            if (git_commit_parent(p.out(), head.get(), i) == 0) parents.push_back(std::move(p));
        }
    } else if (born) {
        G<git_commit> h;
        git_commit_lookup(h.out(), repo, git_commit_id(head.get()));
        parents.push_back(std::move(h));
    }
    if (st == State::Merge) {
        for (const std::string& line : split(read_git_file("MERGE_HEAD"), '\n')) {
            git_oid id;
            if (trim(line).empty() || git_oid_fromstr(&id, trim(line).c_str()) < 0) continue;
            G<git_commit> p;
            if (git_commit_lookup(p.out(), repo, &id) == 0) parents.push_back(std::move(p));
        }
    }
    bool same_tree;
    if (parents.empty()) {
        same_tree = git_tree_entrycount(tree.get()) == 0;
    } else {
        same_tree = git_oid_equal(git_commit_tree_id(parents[0].get()), &tree_id);
    }
    if (dry) {
        SData sd;
        collect_status(*this, sd, 1, false, nullptr);
        c.out += status_long(*this, sd, 1, false, amend);
        return same_tree && !allow_empty ? 1 : 0;
    }
    if (same_tree && !allow_empty && st != State::Merge && !(amend && parents.size() > 1)) {
        SData sd;
        collect_status(*this, sd, 1, false, nullptr);
        c.out += status_long(*this, sd, 1, false, amend);
        if (amend)
            c.err += "You asked to amend the most recent commit, but doing so would make\n"
                     "it empty. You can repeat your command with --allow-empty, or you can\n"
                     "remove the commit entirely with \"git reset HEAD^\".\n";
        else if (st == State::CherryPick)
            c.err += "The previous cherry-pick is now empty, possibly due to conflict resolution.\n"
                     "If you wish to commit it anyway, use:\n\n    git commit --allow-empty\n\n"
                     "Otherwise, please use 'git cherry-pick --skip'\n";
        return 1;
    }
    // Who: the author first, as git asks.
    G<git_commit> reuse_commit;
    if (!reuse.empty() && !commit_of(reuse, reuse_commit)) return 128;
    G<git_signature> committer, auth;
    bool show_date = !date_opt.empty();
    const git_signature* keep_author = nullptr;
    G<git_commit> pick_src;
    if (!reset_author) {
        if (reuse_commit) keep_author = git_commit_author(reuse_commit.get());
        else if (amend) keep_author = git_commit_author(head.get());
        else if (st == State::CherryPick) {
            git_oid id;
            if (git_oid_fromstr(&id, trim(read_git_file("CHERRY_PICK_HEAD")).c_str()) == 0 &&
                git_commit_lookup(pick_src.out(), repo, &id) == 0)
                keep_author = git_commit_author(pick_src.get());
        }
    }
    if (!author.empty() && author.find('<') == std::string::npos)
        return fatal("--author '" + author + "' is not 'Name <email>' and matches no existing author");
    if (keep_author && author.empty()) {
        show_date = show_date || amend || reuse_commit || st == State::CherryPick;
        if (!date_opt.empty()) {
            G<git_signature> tmp;
            std::string who = std::string(keep_author->name) + " <" + keep_author->email + ">";
            if (!signature(false, tmp, who, date_opt)) return 128;
            auth = std::move(tmp);
        } else if (git_signature_dup(auth.out(), keep_author) < 0)
            return gfail();
    } else if (!signature(false, auth, author, date_opt)) {
        return 128;
    }
    if (!signature(true, committer)) return 128;
    // The message: -m, -F, -C/-c, MERGE_MSG, SQUASH_MSG, the commit amended
    // or the template, then the editor unless -m, -F, -C or --fixup.
    std::string msg, tmpl_text;
    bool use_editor = msgs.empty() && file.empty() && (reuse.empty() || reuse_edit) && fixup.empty();
    if (edit_flag >= 0) use_editor = edit_flag == 1;
    if (!msgs.empty()) {
        msg = join(msgs, "\n\n");
    } else if (!file.empty()) {
        if (!c.read_input(file == "-" ? "-" : vfs::normalize(cwd, file), msg))
            return fatal("could not read log file '" + file + "': No such file or directory");
    } else if (reuse_commit) {
        msg = git_commit_message(reuse_commit.get());
    } else if (!fixup.empty() || !squash.empty()) {
    } else if (st == State::Merge || st == State::CherryPick || st == State::Revert) {
        msg = read_git_file("MERGE_MSG");
    } else if (vfs::exists(gitdir + "/SQUASH_MSG")) {
        msg = read_git_file("SQUASH_MSG");
    } else if (amend) {
        msg = git_commit_message(head.get());
    } else if (use_editor) {
        if (tmpl_file.empty()) tmpl_file = cfg_str("commit.template");
        if (!tmpl_file.empty()) {
            std::string tp = tmpl_file;
            if (starts(tp, "~/")) tp = c.sh->get("HOME") + tp.substr(1);
            if (!c.read_input(vfs::normalize(cwd, tp), tmpl_text))
                return fatal("could not read '" + tmpl_file + "': No such file or directory");
            msg = tmpl_text;
        }
    }
    if (!fixup.empty() || !squash.empty()) {
        G<git_commit> t;
        if (!commit_of(fixup.empty() ? squash : fixup, t)) return 128;
        std::string pre = std::string(fixup.empty() ? "squash! " : "fixup! ") + subject_of(git_commit_message(t.get()));
        msg = msg.empty() ? pre : pre + "\n\n" + msg;
    }
    auto add_trailer = [&](const std::string& t) {
        std::string m = msg;
        while (!m.empty() && m.back() == '\n') m.pop_back();
        // A new paragraph unless the last one is already trailers.
        size_t last = m.rfind("\n\n");
        std::string para = last == std::string::npos ? "" : m.substr(last + 2);
        bool trailers_para = !para.empty();
        for (auto& l : split(para, '\n'))
            if (l.find(": ") == std::string::npos) trailers_para = false;
        if (m.find(t) != std::string::npos && trailers_para) return;
        msg = m + (trailers_para ? "\n" : "\n\n") + t + "\n";
    };
    for (auto& t : trailers) {
        size_t colon = t.find_first_of(":=");
        add_trailer(colon == std::string::npos ? t : trim(t.substr(0, colon)) + ": " + trim(t.substr(colon + 1)));
    }
    if (signoff) add_trailer(std::string("Signed-off-by: ") + committer->name + " <" + committer->email + ">");
    if (cleanup == "default") cleanup = use_editor ? "strip" : "whitespace";
    if (use_editor) {
        // What git puts in COMMIT_EDITMSG: the message, a note on a merge or
        // cherry-pick, how to write it, who and when, and the status.
        std::string f = msg.empty() ? "" : clean_message(msg, false);
        if (st == State::Merge || st == State::CherryPick) {
            bool merge = st == State::Merge;
            f += std::string("#\n# It looks like you may be committing a ") + (merge ? "merge" : "cherry-pick") +
                 ".\n# If this is not correct, please run\n#\tgit update-ref -d " +
                 (merge ? "MERGE_HEAD" : "CHERRY_PICK_HEAD") + "\n# and try again.\n\n";
        }
        f += "\n";
        if (cleanup == "strip" || cleanup == "scissors")
            f += std::string("# Please enter the commit message for your changes. Lines starting\n") +
                 (allow_empty_msg ? "# with '#' will be ignored.\n"
                                  : "# with '#' will be ignored, and an empty message aborts the commit.\n");
        else
            f += "# Please enter the commit message for your changes. Lines starting\n"
                 "# with '#' will be kept; you may remove them yourself if you want to.\n" +
                 std::string(allow_empty_msg ? "" : "# An empty message aborts the commit.\n");
        std::string who;
        if (std::string(auth->name) != committer->name || std::string(auth->email) != committer->email)
            who += std::string("# Author:    ") + auth->name + " <" + auth->email + ">\n";
        if (show_date) who += "# Date:      " + date(auth->when, "default") + "\n";
        f += "#\n";
        if (!who.empty()) f += who + "#\n";
        // What is committed is shown against HEAD, or HEAD's parent (the
        // empty tree for a root commit) when amending.
        G<git_tree> base;
        if (amend) {
            G<git_commit> h, p;
            if (head_commit(h) && git_commit_parentcount(h.get()) && git_commit_parent(p.out(), h.get(), 0) == 0)
                git_commit_tree(base.out(), p.get());
            else {
                G<git_treebuilder> tb;
                git_oid et;
                if (git_treebuilder_new(tb.out(), repo, nullptr) == 0 && git_treebuilder_write(&et, tb.get()) == 0)
                    git_tree_lookup(base.out(), repo, &et);
            }
        } else {
            G<git_commit> h;
            if (head_commit(h)) git_commit_tree(base.out(), h.get());
        }
        SData sd;
        collect_status(*this, sd, 1, false, nullptr, amend ? base.get() : nullptr);
        std::string stx = status_long(*this, sd, 1, false, amend, true);
        for (size_t at = 0; at < stx.size();) {
            size_t e = stx.find('\n', at);
            if (e == std::string::npos) e = stx.size();
            std::string l = stx.substr(at, e - at);
            f += l.empty() ? "#\n" : l[0] == '\t' ? "#" + l + "\n" : "# " + l + "\n";
            at = e + 1;
        }
        if (verbose) {
            f += "# ------------------------ >8 ------------------------\n"
                 "# Do not modify or remove the line above.\n"
                 "# Everything below it will be ignored.\n";
            G<git_index> ix;
            G<git_diff> d;
            git_diff_options o = GIT_DIFF_OPTIONS_INIT;
            LogOpts lo;
            lo.patch = true;
            diff_options(o, lo);
            if (git_repository_index(ix.out(), repo) == 0 &&
                git_diff_tree_to_index(d.out(), repo, base.get(), ix.get(), &o) == 0) {
                git_diff_find_options fo = GIT_DIFF_FIND_OPTIONS_INIT;
                fo.flags = GIT_DIFF_FIND_RENAMES;
                git_diff_find_similar(d.get(), &fo);
                bool col = color;
                color = false;
                f += patch_text(d.get());
                color = col;
            }
        }
        std::string path = gitdir + "/COMMIT_EDITMSG";
        c.before_write(path);
        write_git_file("COMMIT_EDITMSG", f);
        if (launch_editor(*this, path) != 0) {
            c.err += "Please supply the message using either -m or -F option.\n";
            return 1;
        }
        if (!c.read_input(path, msg)) msg.clear();
        size_t cut = msg.find("# ------------------------ >8 ------------------------\n");
        if (cut != std::string::npos && (cut == 0 || msg[cut - 1] == '\n')) msg.erase(cut);
    }
    if (cleanup == "scissors" && !use_editor) {
        size_t cut = msg.find("# ------------------------ >8 ------------------------\n");
        if (cut != std::string::npos && (cut == 0 || msg[cut - 1] == '\n')) msg.erase(cut);
    }
    if (cleanup == "verbatim") {
        if (!msg.empty() && msg.back() != '\n') msg += "\n";
    } else {
        msg = clean_message(msg, cleanup == "strip" || cleanup == "scissors");
    }
    if (trim(msg).empty() && !allow_empty_msg) {
        c.err += "Aborting commit due to empty commit message.\n";
        return 1;
    }
    if (use_editor && !tmpl_text.empty() && msg == clean_message(tmpl_text, cleanup == "strip" || cleanup == "scissors")) {
        c.err += "Aborting commit; you did not edit the message.\n";
        return 1;
    }
    std::vector<const git_commit*> pp;
    for (auto& p : parents) pp.push_back(p.get());
    git_oid id;
    if (git_commit_create(&id, repo, nullptr, auth.get(), committer.get(), nullptr, msg.c_str(), tree.get(), pp.size(),
                          pp.data()) < 0)
        return gfail();
    std::string kind = parents.empty() ? "commit (initial): "
                       : amend          ? "commit (amend): "
                       : st == State::Merge ? "commit (merge): "
                       : st == State::CherryPick ? "commit (cherry-pick): "
                                                 : "commit: ";
    if (c.sh->isset("GIT_REFLOG_ACTION") && !c.sh->get("GIT_REFLOG_ACTION").empty()) kind = c.sh->get("GIT_REFLOG_ACTION") + ": ";
    if (!move_head(*this, &id, kind + first_line(msg))) return gfail();
    finish_merge_state();
    if (!quiet) {
        G<git_commit> cm;
        if (git_commit_lookup(cm.out(), repo, &id) == 0) c.out += commit_summary(*this, cm.get(), show_date, amend);
    }
    // The amended commit's notes move along when notes.rewriteRef asks.
    if (amend) notes_copy_for_rewrite(*this, "amend", hex(git_commit_id(head.get())) + " " + hex(&id) + "\n",
                                      "Notes added by 'git commit --amend'");
    return 0;
}

// ── branches ──

static bool valid_branch(const std::string& name) {
    int ok = 0;
    if (name.empty() || name == "HEAD" || name[0] == '-') return false;
    return git_branch_name_is_valid(&ok, name.c_str()) == 0 && ok;
}

int Git::cmd_branch(std::vector<std::string> a) {
    enum { LIST, CREATE, DELETE, MOVE, COPY, SHOW_CURRENT, SET_UP, UNSET_UP } mode = LIST;
    bool force = false, remotes = false, all = false, quiet = false, list_flag = false;
    int verbose = 0;
    std::string upstream, format, contains, merged, no_merged, track;
    std::vector<std::string> sorts;
    bool merged_set = false, no_merged_set = false, contains_set = false;
    std::vector<std::string> args;
    for (size_t i = 0; i < a.size(); i++) {
        const std::string& s = a[i];
        std::string v;
        if (s.empty() || s[0] != '-' || s == "-") {
            args.push_back(s);
            continue;
        }
        if (s == "-d" || s == "--delete") mode = DELETE;
        else if (s == "-D") mode = DELETE, force = true;
        else if (s == "-m" || s == "--move") mode = MOVE;
        else if (s == "-M") mode = MOVE, force = true;
        else if (s == "-c" || s == "--copy") mode = COPY;
        else if (s == "-C") mode = COPY, force = true;
        else if (s == "-f" || s == "--force") force = true;
        else if (s == "-r" || s == "--remotes") remotes = true;
        else if (s == "-a" || s == "--all") all = true;
        else if (s == "-q" || s == "--quiet") quiet = true;
        else if (s == "-v" || s == "--verbose") verbose++;
        else if (s == "-vv") verbose = 2;
        else if (s == "-l" || s == "--list") list_flag = true;
        else if (s == "--show-current") mode = SHOW_CURRENT;
        else if (s == "--unset-upstream") mode = UNSET_UP;
        else if (take_value(a, i, "-u", "--set-upstream-to", v)) mode = SET_UP, upstream = v;
        else if (take_value(a, i, "", "--format", v)) format = v;
        else if (take_value(a, i, "", "--sort", v)) sorts.push_back(v);
        else if (s == "--no-sort") sorts.clear();
        else if (s == "--merged") merged_set = true;
        else if (starts(s, "--merged=")) merged_set = true, merged = s.substr(9);
        else if (s == "--no-merged") no_merged_set = true;
        else if (starts(s, "--no-merged=")) no_merged_set = true, no_merged = s.substr(12);
        else if (s == "--contains") contains_set = true;
        else if (starts(s, "--contains=")) contains_set = true, contains = s.substr(11);
        else if (s == "-t" || s == "--track" || starts(s, "--track=")) track = "direct";
        else if (s == "--no-track") track = "no";
        else if (s == "--no-color" || starts(s, "--color") || starts(s, "--column") || s == "--no-column" ||
                 s == "-i" || s == "--ignore-case" || starts(s, "--abbrev") || s == "--no-abbrev")
            ;
        else if (s.size() > 2 && s[1] != '-') {
            std::string word = s;
            for (size_t k = 1; k < word.size(); k++) a.insert(a.begin() + i + 1 + (k - 1), std::string("-") + word[k]);
        } else {
            c.err += "error: unknown option `" + s.substr(s.find_first_not_of('-')) + "'\n";
            return 129;
        }
    }
    // --merged/--contains take the next word as a commit when it is one.
    if ((merged_set && merged.empty()) || (no_merged_set && no_merged.empty()) || (contains_set && contains.empty())) {
        if (!args.empty() && mode == LIST && !open(false)) return 128;
        std::string& slot = contains_set && contains.empty() ? contains : merged_set && merged.empty() ? merged : no_merged;
        if (!args.empty() && repo) {
            git_object* o = rev(args[0]);
            if (o) {
                git_object_free(o);
                slot = args[0];
                args.erase(args.begin());
            }
        }
        if (slot.empty()) slot = "HEAD";
    }
    if (!args.empty() && mode == LIST && !list_flag && !merged_set && !no_merged_set && !contains_set && format.empty() &&
        !verbose && !remotes && !all)
        mode = CREATE;
    if (!open(false)) return 128;
    std::string cur = head_name();
    if (unborn() && mode != SHOW_CURRENT && mode != MOVE && mode != CREATE && mode != LIST) {
    }
    if (mode == SHOW_CURRENT) {
        if (!cur.empty()) c.out += cur + "\n";
        return 0;
    }
    if (mode == CREATE) {
        const std::string& name = args[0];
        if (!valid_branch(name)) return fatal("'" + name + "' is not a valid branch name");
        std::string start = args.size() > 1 ? args[1] : "HEAD";
        G<git_commit> target;
        git_object* o = rev(start, GIT_OBJECT_COMMIT);
        if (!o) {
            if (start == "HEAD") return fatal("not a valid object name: '" + (cur.empty() ? std::string("HEAD") : cur) + "'");
            return fatal("not a valid object name: '" + start + "'");
        }
        target = G<git_commit>((git_commit*)o);
        G<git_reference> existing;
        bool exists = git_branch_lookup(existing.out(), repo, name.c_str(), GIT_BRANCH_LOCAL) == 0;
        if (exists && !force) return fatal("a branch named '" + name + "' already exists");
        if (exists) {
            std::string at = worktree_using(*this, "refs/heads/" + name, false);
            if (!at.empty()) return fatal("cannot force update the branch '" + name + "' used by worktree at '" + at + "'");
        }
        c.before_write(commondir + "/refs/heads/" + name);
        G<git_reference> out;
        // git names the current branch when no start point is given.
        std::string from = args.size() > 1 ? start : cur.empty() ? std::string("HEAD") : cur;
        std::string msg = exists ? "branch: Reset to " + from : "branch: Created from " + from;
        if (git_reference_create(out.out(), repo, ("refs/heads/" + name).c_str(), git_commit_id(target.get()), 1, msg.c_str()) < 0)
            return gfail();
        // --track, or a start point that is a remote-tracking branch.
        G<git_reference> sref;
        if (track != "no" && git_reference_dwim(sref.out(), repo, start.c_str()) == 0 &&
            git_reference_is_remote(sref.get())) {
            const char* sn = git_reference_shorthand(sref.get());
            if (git_branch_set_upstream(out.get(), sn) == 0 && !quiet)
                c.out += "branch '" + name + "' set up to track '" + sn + "'.\n";
        } else if (track == "direct" && git_reference_dwim(sref.out(), repo, start.c_str()) == 0 && git_reference_is_branch(sref.get())) {
            const char* sn = git_reference_shorthand(sref.get());
            if (git_branch_set_upstream(out.get(), sn) == 0 && !quiet)
                c.out += "branch '" + name + "' set up to track '" + sn + "'.\n";
        }
        return 0;
    }
    if (mode == DELETE) {
        if (args.empty()) return fatal("branch name required");
        int rc = 0;
        G<git_commit> head;
        bool born = head_commit(head);
        for (const std::string& name : args) {
            G<git_reference> ref;
            if (git_branch_lookup(ref.out(), repo, name.c_str(), remotes ? GIT_BRANCH_REMOTE : GIT_BRANCH_LOCAL) < 0) {
                c.err += "error: " + std::string(remotes ? "remote-tracking branch '" : "branch '") + name + "' not found\n";
                rc = 1;
                continue;
            }
            if (!remotes) {
                std::string at = worktree_using(*this, "refs/heads/" + name, false);
                if (!at.empty()) {
                    c.err += "error: cannot delete branch '" + name + "' used by worktree at '" + at + "'\n";
                    rc = 1;
                    continue;
                }
            }
            const git_oid* tip = git_reference_target(ref.get());
            if (!force && !remotes) {
                // Merged into its upstream, else into HEAD.
                git_oid base;
                bool have = false;
                std::string up;
                size_t ah, bh;
                bool gone;
                if (tracking(name, up, ah, bh, gone) && !gone) {
                    have = git_reference_name_to_id(&base, repo, ("refs/remotes/" + up).c_str()) == 0 ||
                           git_reference_name_to_id(&base, repo, ("refs/heads/" + up).c_str()) == 0;
                }
                if (!have && born) {
                    git_oid_cpy(&base, git_commit_id(head.get()));
                    have = true;
                }
                bool ok = have && (git_oid_equal(&base, tip) || git_graph_descendant_of(repo, &base, tip) == 1);
                if (!ok) {
                    c.err += "error: the branch '" + name + "' is not fully merged.\n";
                    c.err += "If you are sure you want to delete it, run 'git branch -D " + name + "'\n";
                    rc = 1;
                    continue;
                }
            }
            std::string was = abbrev(tip);
            c.before_write(gitdir + "/" + git_reference_name(ref.get()));
            if (git_branch_delete(ref.get()) < 0) {
                gfail();
                rc = 1;
                continue;
            }
            if (!quiet)
                c.out += std::string(remotes ? "Deleted remote-tracking branch " : "Deleted branch ") + name + " (was " + was + ").\n";
        }
        return rc;
    }
    if (mode == MOVE || mode == COPY) {
        std::string from, to;
        if (args.size() == 1) from = cur, to = args[0];
        else if (args.size() == 2) from = args[0], to = args[1];
        else return fatal("too many arguments for a rename operation");
        if (from.empty()) return fatal("cannot rename the current branch while not on any");
        G<git_reference> ref;
        bool exists = git_branch_lookup(ref.out(), repo, from.c_str(), GIT_BRANCH_LOCAL) == 0;
        // Some work tree's HEAD names it (born or not).
        bool is_head = from == cur || !worktree_using(*this, "refs/heads/" + from, false).empty();
        if ((mode == COPY || !is_head) && !exists)
            return fatal(is_head ? "no commit on branch '" + from + "' yet" : "no branch named '" + from + "'");
        if (!valid_branch(to)) return fatal("'" + to + "' is not a valid branch name");
        G<git_reference> other;
        if (from != to && git_branch_lookup(other.out(), repo, to.c_str(), GIT_BRANCH_LOCAL) == 0 && !force)
            return fatal("a branch named '" + to + "' already exists");
        c.before_write(commondir + "/refs/heads/" + to);
        if (!exists) {
            // An unborn branch: only HEAD changes.
            c.before_write(gitdir + "/HEAD");
            G<git_reference> out;
            if (git_reference_symbolic_create(out.out(), repo, "HEAD", ("refs/heads/" + to).c_str(), 1, nullptr) < 0)
                return gfail();
            return 0;
        }
        G<git_reference> out;
        if (mode == MOVE) {
            c.before_write(commondir + "/refs/heads/" + from);
            std::string msg = "Branch: renamed refs/heads/" + from + " to refs/heads/" + to;
            if (git_branch_move(out.out(), ref.get(), to.c_str(), force) < 0) return gfail();
            (void)msg;
        } else {
            if (git_reference_create(out.out(), repo, ("refs/heads/" + to).c_str(), git_reference_target(ref.get()), force,
                                     ("Branch: copied refs/heads/" + from + " to refs/heads/" + to).c_str()) < 0)
                return gfail();
        }
        return 0;
    }
    if (mode == SET_UP || mode == UNSET_UP) {
        std::string name = args.empty() ? cur : args[0];
        if (name.empty()) return fatal("could not set upstream of HEAD to " + upstream + " when it does not point to any branch.");
        G<git_reference> ref;
        if (git_branch_lookup(ref.out(), repo, name.c_str(), GIT_BRANCH_LOCAL) < 0) return fatal("branch '" + name + "' does not exist");
        if (mode == UNSET_UP) {
            if (cfg_str("branch." + name + ".merge").empty())
                return fatal("branch '" + name + "' has no upstream information");
            git_branch_set_upstream(ref.get(), nullptr);
            return 0;
        }
        G<git_reference> up;
        if (git_reference_dwim(up.out(), repo, upstream.c_str()) < 0 ||
            !(git_reference_is_remote(up.get()) || git_reference_is_branch(up.get())))
            return fatal("the requested upstream branch '" + upstream + "' does not exist");
        if (git_branch_set_upstream(ref.get(), git_reference_shorthand(up.get())) < 0) return gfail();
        if (!quiet) c.out += "branch '" + name + "' set up to track '" + git_reference_shorthand(up.get()) + "'.\n";
        return 0;
    }
    // Listing.
    struct Row { std::string name, refname, symtarget, symfull; git_oid id{}; bool head = false, detached = false, remote = false; };
    std::vector<Row> rows;
    G<git_commit> hc;
    bool born = head_commit(hc);
    if (cur.empty() && born && !remotes) {
        Row r;
        RebaseInfo rb = rebase_info(*this);
        if (rb.active) {
            bool at;
            r.name = rb.branch.empty() ? "(no branch, rebasing detached HEAD " + detached_from(*this, at) + ")"
                                       : "(no branch, rebasing " + rb.branch + ")";
        } else if (std::string from; bisecting(*this, from)) {
            r.name = "(no branch, bisect started on " + from + ")";
        } else {
            r.name = "(" + detached_text(*this) + ")";
        }
        r.head = r.detached = true;
        git_oid_cpy(&r.id, git_commit_id(hc.get()));
        rows.push_back(r);
    }
    auto add_kind = [&](git_branch_t kind) {
        G<git_branch_iterator> it;
        if (git_branch_iterator_new(it.out(), repo, kind) < 0) return;
        git_reference* ref = nullptr;
        git_branch_t t;
        std::vector<Row> got;
        while (git_branch_next(&ref, &t, it.get()) == 0) {
            G<git_reference> rg(ref);
            Row r;
            r.refname = git_reference_name(ref);
            r.remote = t == GIT_BRANCH_REMOTE;
            r.name = r.remote ? r.refname.substr(13) : r.refname.substr(11);
            if (git_reference_type(ref) == GIT_REFERENCE_SYMBOLIC) {
                std::string tg = git_reference_symbolic_target(ref);
                r.symfull = tg;
                r.symtarget = starts(tg, "refs/remotes/") ? tg.substr(13) : tg;
                G<git_reference> res;
                if (git_reference_resolve(res.out(), ref) == 0) git_oid_cpy(&r.id, git_reference_target(res.get()));
            } else {
                git_oid_cpy(&r.id, git_reference_target(ref));
            }
            r.head = !r.remote && r.name == cur;
            got.push_back(r);
        }
        std::sort(got.begin(), got.end(), [](const Row& x, const Row& y) { return x.refname < y.refname; });
        rows.insert(rows.end(), got.begin(), got.end());
    };
    if (!remotes || all) add_kind(GIT_BRANCH_LOCAL);
    if (remotes || all) add_kind(GIT_BRANCH_REMOTE);
    if (cur.size() && unborn() && !remotes) {
        // git lists nothing for an unborn branch.
    }
    // Filters.
    std::vector<std::string> patterns = args;
    auto commit_id = [&](const std::string& spec, git_oid& out) -> bool {
        git_object* o = rev(spec, GIT_OBJECT_COMMIT);
        if (!o) return false;
        git_oid_cpy(&out, git_object_id(o));
        git_object_free(o);
        return true;
    };
    git_oid mid{}, nmid{}, cid{};
    if (merged_set && !commit_id(merged, mid)) return error("malformed object name " + merged, 129);
    if (no_merged_set && !commit_id(no_merged, nmid)) return error("malformed object name " + no_merged, 129);
    if (contains_set && !commit_id(contains, cid)) return error("malformed object name " + contains, 129);
    std::vector<Row> shown;
    for (auto& r : rows) {
        if (!patterns.empty()) {
            bool m = false;
            std::string nm = r.remote && all ? "remotes/" + r.name : r.name;
            for (auto& p : patterns)
                if (fnmatch_case(p, r.name, false) || fnmatch_case(p, nm, false)) m = true;
            if (!m) continue;
        }
        auto reach = [&](const git_oid& tip, const git_oid& base) {
            return git_oid_equal(&tip, &base) || git_graph_descendant_of(repo, &tip, &base) == 1;
        };
        if (merged_set && !reach(mid, r.id)) continue;
        if (no_merged_set && reach(nmid, r.id)) continue;
        if (contains_set && !reach(r.id, cid)) continue;
        shown.push_back(r);
    }
    // --sort (or branch.sort) and --format: git's ref formats.
    if (sorts.empty()) sorts = cfg_multi("branch.sort");
    if (!format.empty() || !sorts.empty()) {
        RefFormat fmt;
        std::vector<SortKey> keys;
        if (sorts.empty()) sorts.push_back("refname");
        for (auto it = sorts.rbegin(); it != sorts.rend(); ++it) {
            SortKey k;
            if (int rc = parse_sort_key(*this, fmt, *it, k)) return rc;
            keys.push_back(k);
        }
        if (int rc = fmt.parse(*this, format.empty() ? "%(refname)" : format, 0, false, false))
            return rc == 129 ? fatal("unable to parse format string") : rc;
        std::vector<RefItem> items;
        for (auto& r : shown) {
            RefItem it;
            it.name = r.detached ? "HEAD" : r.refname;
            it.kind = r.detached ? 5 : r.remote ? 2 : 1;
            it.desc = r.name;
            it.symref = r.symfull;
            it.id = r.id;
            items.push_back(it);
        }
        RefContext ctx(*this);
        std::string die;
        if (!sort_refs(ctx, fmt, keys, false, items, die)) return fatal(die);
        if (!format.empty()) {
            std::string out;
            for (auto& it : items) {
                std::string line;
                if (!format_ref(ctx, fmt, it, line, die)) {
                    c.out += out;
                    return fatal(die);
                }
                out += line + "\n";
            }
            c.out += out;
            return 0;
        }
        std::vector<Row> sorted;
        for (auto& it : items)
            for (auto& r : shown)
                if ((r.detached ? std::string("HEAD") : r.refname) == it.name) sorted.push_back(r);
        shown.swap(sorted);
    }
    size_t width = 0;
    for (auto& r : shown) width = std::max(width, (r.remote && all ? r.name.size() + 8 : r.name.size()));
    // Branches checked out in another work tree: "+ ", and with -vv its path.
    std::map<std::string, std::string> wt_at;
    for (auto& w : list_worktrees(*this))
        if (!w.bare && !w.detached && !w.branch.empty() && !wt_at.count(w.branch)) wt_at[w.branch] = w.path;
    for (auto& r : shown) {
        std::string nm = r.remote && all ? "remotes/" + r.name : r.name;
        std::string at;
        if (!r.remote && !r.detached && wt_at.count(r.refname)) at = wt_at[r.refname];
        std::string line = std::string(r.head ? "* " : !at.empty() ? "+ " : "  ");
        if (!r.symtarget.empty()) {
            line += nm + " -> " + r.symtarget;
            c.out += line + "\n";
            continue;
        }
        if (!verbose) {
            c.out += line + nm + "\n";
            continue;
        }
        line += nm + std::string(width - nm.size(), ' ') + " " + abbrev(&r.id) + " ";
        if (verbose >= 2 && !r.head && !at.empty()) line += "(" + at + ") ";
        if (!r.remote && !r.detached) {
            std::string up;
            size_t ah, bh;
            bool gone;
            if (tracking(r.name, up, ah, bh, gone)) {
                std::string t;
                if (gone) t = "gone";
                else if (ah && bh) t = "ahead " + std::to_string(ah) + ", behind " + std::to_string(bh);
                else if (ah) t = "ahead " + std::to_string(ah);
                else if (bh) t = "behind " + std::to_string(bh);
                if (verbose >= 2) line += "[" + up + (t.empty() ? "" : ": " + t) + "] ";
                else if (!t.empty()) line += "[" + t + "] ";
            }
        }
        G<git_commit> cm;
        if (git_commit_lookup(cm.out(), repo, &r.id) == 0) line += subject_of(git_commit_message(cm.get()));
        c.out += line + "\n";
    }
    return 0;
}

// ── checkout, switch, restore ──

// "M\ta.txt" for what the work tree and index change against HEAD.
static std::string local_changes(Git& g) {
    G<git_commit> hc;
    G<git_tree> ht;
    if (g.head_commit(hc)) git_commit_tree(ht.out(), hc.get());
    git_diff_options o = GIT_DIFF_OPTIONS_INIT;
    G<git_diff> d;
    if (git_diff_tree_to_workdir_with_index(d.out(), g.repo, ht.get(), &o) < 0) return "";
    std::string out;
    size_t n = git_diff_num_deltas(d.get());
    for (size_t i = 0; i < n; i++) {
        const git_diff_delta* dl = git_diff_get_delta(d.get(), i);
        out += std::string(1, git_diff_status_char(dl->status)) + "\t" +
               g.quote(dl->new_file.path ? dl->new_file.path : dl->old_file.path) + "\n";
    }
    return out;
}

// Leaving a detached HEAD: "Previous HEAD position was ...", or git's warning
// about commits no branch holds.
static std::string leaving_detached(Git& g, git_commit* old) {
    G<git_revwalk> w;
    std::vector<std::string> lost;
    size_t count = 0;
    if (git_revwalk_new(w.out(), g.repo) == 0) {
        git_revwalk_push(w.get(), git_commit_id(old));
        git_revwalk_hide_glob(w.get(), "refs/heads/*");
        git_revwalk_hide_glob(w.get(), "refs/tags/*");
        git_revwalk_hide_glob(w.get(), "refs/remotes/*");
        git_oid id;
        while (git_revwalk_next(&id, w.get()) == 0) {
            count++;
            G<git_commit> cm;
            if (git_commit_lookup(cm.out(), g.repo, &id) == 0)
                lost.push_back("  " + g.abbrev(&id) + " " + subject_of(git_commit_message(cm.get())) + "\n");
        }
    }
    std::string ab = g.abbrev(git_commit_id(old));
    if (!count) return "Previous HEAD position was " + ab + " " + subject_of(git_commit_message(old)) + "\n";
    std::string list;
    if (count <= 5) {
        for (auto& l : lost) list += l;
    } else {
        for (size_t i = 0; i < 4; i++) list += lost[i];
        list += " ... and " + std::to_string(count - 4) + " more.\n";
    }
    std::string o = "Warning: you are leaving " + plural(count, "commit", "commits") +
                    " behind, not connected to\nany of your branches:\n\n" + list + "\n";
    o += std::string("If you want to keep ") + (count == 1 ? "it" : "them") +
         " by creating a new branch, this may be a good time\nto do so with:\n\n git branch <new-branch-name> " + ab + "\n\n";
    return o;
}

static const char* kDetachAdvice =
    "You are in 'detached HEAD' state. You can look around, make experimental\n"
    "changes and commit them, and you can discard any commits you make in this\n"
    "state without impacting any branches by switching back to a branch.\n\n"
    "If you want to create a new branch to retain commits you create, you may\n"
    "do so (now or later) by using -c with the switch command. Example:\n\n"
    "  git switch -c <new-branch-name>\n\n"
    "Or undo this operation with:\n\n"
    "  git switch -\n\n"
    "Turn off this advice by setting config variable advice.detachedHead to false\n\n";

// Checks a tree out over the work tree and index, git's way: refuses to
// lose local changes unless forced. Prints git's refusal; false then.
bool checkout_to(Git& g, git_object* tree_ish, bool force, const char* what) {
    if (!force) {
        // git's refresh_cache names each unmerged path (on stdout), then
        // merge_working_tree refuses.
        G<git_index> idx;
        if (git_repository_index(idx.out(), g.repo) == 0 && git_index_has_conflicts(idx.get())) {
            std::string last;
            for (size_t i = 0, n = git_index_entrycount(idx.get()); i < n; i++) {
                const git_index_entry* e = git_index_get_byindex(idx.get(), i);
                if (!e || git_index_entry_stage(e) == 0 || last == e->path) continue;
                last = e->path;
                g.c.out += last + ": needs merge\n";
            }
            g.c.err += "error: you need to resolve your current index first\n";
            return false;
        }
    }
    git_checkout_options o = GIT_CHECKOUT_OPTIONS_INIT;
    o.checkout_strategy = force ? GIT_CHECKOUT_FORCE : GIT_CHECKOUT_SAFE;
    CoCtx x{&g};
    co_setup(o, x);
    int rc = git_checkout_tree(g.repo, tree_ish, &o);
    g.rethrow();
    if (rc == 0) return true;
    if (rc != GIT_ECONFLICT || x.conflicts.empty()) {
        g.gfail();
        return false;
    }
    G<git_index> idx;
    git_repository_index(idx.out(), g.repo);
    std::vector<std::string> tracked, untracked;
    std::sort(x.conflicts.begin(), x.conflicts.end());
    for (auto& p : x.conflicts) {
        if (idx && git_index_get_bypath(idx.get(), p.c_str(), 0)) tracked.push_back(p);
        else untracked.push_back(p);
    }
    std::string verb = what;
    bool sw = verb == "checkout";
    if (!tracked.empty()) {
        g.c.err += "error: Your local changes to the following files would be overwritten by " + verb + ":\n";
        for (auto& p : tracked) g.c.err += "\t" + g.quote(g.rel(p)) + "\n";
        g.c.err += std::string("Please commit your changes or stash them before you ") + (sw ? "switch branches" : verb) + ".\n";
    }
    if (!untracked.empty()) {
        g.c.err += "error: The following untracked working tree files would be overwritten by " + verb + ":\n";
        for (auto& p : untracked) g.c.err += "\t" + g.quote(g.rel(p)) + "\n";
        g.c.err += std::string("Please move or remove them before you ") + (sw ? "switch branches" : verb) + ".\n";
    }
    g.c.err += "Aborting\n";
    return false;
}

int Git::switch_branch(const SwitchOpts& so) {
    std::string old_branch = head_name();
    G<git_commit> old;
    bool born = head_commit(old);
    G<git_commit> target;
    std::string branch;   // the branch HEAD ends on, "" when detached
    if (so.create || so.orphan) {
        if (!valid_branch(so.name)) return fatal("'" + so.name + "' is not a valid branch name");
        G<git_reference> ex;
        bool exists = git_branch_lookup(ex.out(), repo, so.name.c_str(), GIT_BRANCH_LOCAL) == 0;
        if (exists && !so.force_create) return fatal("a branch named '" + so.name + "' already exists");
        if (exists && so.name == old_branch && so.force_create && !so.start.empty()) {
        }
        if (so.orphan) {
            c.before_write(gitdir + "/HEAD");
            G<git_reference> out;
            if (git_reference_symbolic_create(out.out(), repo, "HEAD", ("refs/heads/" + so.name).c_str(), 1, nullptr) < 0)
                return gfail();
            if (!so.quiet) c.err += "Switched to a new branch '" + so.name + "'\n";
            return 0;
        }
        std::string start = so.start.empty() ? "HEAD" : so.start;
        git_object* o = rev(start, GIT_OBJECT_COMMIT);
        if (!o) {
            if (so.start.empty()) return fatal("You are on a branch yet to be born");
            return fatal("'" + start + "' is not a commit and a branch '" + so.name + "' cannot be created from it");
        }
        target = G<git_commit>((git_commit*)o);
        if (!checkout_to(*this, (git_object*)target.get(), so.force, "checkout")) return 1;
        c.before_write(commondir + "/refs/heads/" + so.name);
        G<git_reference> ref;
        std::string msg = exists ? "branch: Reset to " + start : "branch: Created from " + start;
        if (git_reference_create(ref.out(), repo, ("refs/heads/" + so.name).c_str(), git_commit_id(target.get()), 1, msg.c_str()) < 0)
            return gfail();
        G<git_reference> sref;
        if (git_reference_dwim(sref.out(), repo, start.c_str()) == 0 &&
            (git_reference_is_remote(sref.get()) || (so.track && git_reference_is_branch(sref.get())))) {
            const char* sn = git_reference_shorthand(sref.get());
            if (git_branch_set_upstream(ref.get(), sn) == 0 && !so.quiet)
                c.out += "branch '" + so.name + "' set up to track '" + sn + "'.\n";
        }
        branch = so.name;
        c.before_write(gitdir + "/HEAD");
        G<git_reference> h;
        std::string from = !old_branch.empty() ? old_branch : born ? hex(git_commit_id(old.get())) : "HEAD";
        git_reference_symbolic_create(h.out(), repo, "HEAD", ("refs/heads/" + branch).c_str(), 1,
                                      ("checkout: moving from " + from + " to " + so.name).c_str());
        if (!so.quiet) {
            if (born && old_branch.empty() && !git_oid_equal(git_commit_id(old.get()), git_commit_id(target.get())))
                c.err += leaving_detached(*this, old.get());
            c.err += std::string(exists ? "Switched to and reset branch '" : "Switched to a new branch '") + so.name + "'\n";
            if (!so.force) c.out += local_changes(*this);
            std::string t = tracking_text(branch, true);
            c.out += t;
        }
        return 0;
    }
    if (so.detach) {
        git_object* o = rev(so.name.empty() ? "HEAD" : so.name, GIT_OBJECT_COMMIT);
        if (!o) return fatal("invalid reference: " + so.typed);
        target = G<git_commit>((git_commit*)o);
    } else {
        G<git_reference> ref;
        if (git_branch_lookup(ref.out(), repo, so.name.c_str(), GIT_BRANCH_LOCAL) < 0) return fatal("invalid reference: " + so.typed);
        if (!so.ignore_other && so.name != old_branch) {
            std::string at = worktree_using(*this, "refs/heads/" + so.name, true);
            if (!at.empty()) return fatal("'" + so.name + "' is already used by worktree at '" + at + "'");
        }
        G<git_object> o;
        if (git_reference_peel(o.out(), ref.get(), GIT_OBJECT_COMMIT) < 0) return gfail();
        target = G<git_commit>((git_commit*)o.release());
        branch = so.name;
    }
    if (!checkout_to(*this, (git_object*)target.get(), so.force, "checkout")) return 1;
    // `git checkout HEAD` leaves HEAD as it is (on its branch, or detached).
    if (so.detach && !so.force_detach && (so.typed.empty() ? so.name : so.typed) == "HEAD") {
        if (!so.quiet) {
            if (!so.force) c.out += local_changes(*this);
            if (!old_branch.empty()) c.out += tracking_text(old_branch, true);
        }
        return 0;
    }
    std::string from = !old_branch.empty() ? old_branch : born ? hex(git_commit_id(old.get())) : "HEAD";
    std::string msg = "checkout: moving from " + from + " to " + (so.typed.empty() ? so.name : so.typed);
    c.before_write(gitdir + "/HEAD");
    G<git_reference> h;
    int rc = branch.empty()
                 ? git_reference_create(h.out(), repo, "HEAD", git_commit_id(target.get()), 1, msg.c_str())
                 : git_reference_symbolic_create(h.out(), repo, "HEAD", ("refs/heads/" + branch).c_str(), 1, msg.c_str());
    if (rc < 0) return gfail();
    if (so.quiet) return 0;
    std::string changes = so.force ? "" : local_changes(*this);
    bool same = born && git_oid_equal(git_commit_id(old.get()), git_commit_id(target.get()));
    if (born && old_branch.empty() && !same) c.err += leaving_detached(*this, old.get());
    if (branch.empty()) {
        if (!old_branch.empty() && !so.force_detach)
            c.err += "Note: switching to '" + (so.typed.empty() ? so.name : so.typed) + "'.\n\n" + kDetachAdvice;
        c.err += "HEAD is now at " + abbrev(git_commit_id(target.get())) + " " + subject_of(git_commit_message(target.get())) + "\n";
        c.out += changes;
        return 0;
    }
    c.out += changes;
    if (branch == old_branch)
        c.err += "Already on '" + branch + "'\n";
    else
        c.err += "Switched to branch '" + branch + "'\n";
    c.out += tracking_text(branch, true);
    return 0;
}

// The branch @{-1} names: from the last "checkout: moving from X to Y".
static std::string previous_branch(Git& g, int n = 1) {
    G<git_reflog> log;
    if (git_reflog_read(log.out(), g.repo, "HEAD") < 0) return "";
    size_t cnt = git_reflog_entrycount(log.get());
    for (size_t i = 0; i < cnt; i++) {
        const char* m = git_reflog_entry_message(git_reflog_entry_byindex(log.get(), i));
        if (!m || !starts(m, "checkout: moving from ")) continue;
        if (--n > 0) continue;
        std::string s = m + 22;
        size_t to = s.find(" to ");
        return to == std::string::npos ? "" : s.substr(0, to);
    }
    return "";
}

// A remote-tracking branch <remote>/<name> for exactly one remote: git's guess.
static std::string guess_remote(Git& g, const std::string& name) {
    std::string found;
    int hits = 0;
    G<git_reference_iterator> it;
    if (git_reference_iterator_glob_new(it.out(), g.repo, "refs/remotes/*") < 0) return "";
    git_reference* r = nullptr;
    while (git_reference_next(&r, it.get()) == 0) {
        G<git_reference> rg(r);
        std::string n = git_reference_name(r) + 13;
        size_t slash = n.find('/');
        if (slash != std::string::npos && n.substr(slash + 1) == name && git_reference_type(r) == GIT_REFERENCE_DIRECT) {
            found = n;
            hits++;
        }
    }
    return hits == 1 ? found : "";
}

namespace {
bool spec_hits(git_repository* repo, git_index* idx, git_tree* tree, const std::string& r) {
    if (r.empty()) return true;
    Specs sp;
    sp.v = {r};
    git_strarray arr = sp.arr();
    G<git_pathspec> ps;
    if (git_pathspec_new(ps.out(), &arr) < 0) return false;
    git_pathspec_match_list* ml = nullptr;
    bool any = false;
    if (idx && git_pathspec_match_index(&ml, idx, 0, ps.get()) == 0) {
        any = git_pathspec_match_list_entrycount(ml) > 0;
        git_pathspec_match_list_free(ml);
    }
    if (!any && idx && git_index_has_conflicts(idx)) {
        // Unmerged paths are in the index too, though not at stage 0.
        size_t n = git_index_entrycount(idx);
        for (size_t i = 0; i < n && !any; i++) {
            const git_index_entry* e = git_index_get_byindex(idx, i);
            if (GIT_INDEX_ENTRY_STAGE(e) && git_pathspec_matches_path(ps.get(), 0, e->path)) any = true;
        }
    }
    if (!any && tree && git_pathspec_match_tree(&ml, tree, 0, ps.get()) == 0) {
        any = git_pathspec_match_list_entrycount(ml) > 0;
        git_pathspec_match_list_free(ml);
    }
    (void)repo;
    return any;
}
}   // namespace

// Files from the index or a tree into the work tree and/or the index.
// stage: 2 --ours, 3 --theirs, -1 -m (the conflict made again).
// overlay: checkout's; restore removes files that lack the stage asked for.
static int checkout_paths(Git& g, const std::string& source, const std::vector<std::string>& args, bool to_index,
                          bool to_worktree, int stage, bool count_msg, bool overlay = true) {
    G<git_index> idx;
    if (git_repository_index(idx.out(), g.repo) < 0) return g.gfail();
    G<git_object> src;
    G<git_tree> tree;
    if (!source.empty()) {
        git_object* o = g.rev(source);
        if (!o) {
            if (source == "HEAD" && g.unborn()) {
            } else {
                return g.fatal("could not resolve " + source);
            }
        } else {
            src = G<git_object>(o);
            G<git_object> t;
            if (git_object_peel(t.out(), o, GIT_OBJECT_TREE) < 0) return g.fatal("reference is not a tree: " + source);
            tree = G<git_tree>((git_tree*)t.release());
        }
    }
    Specs sp;
    int bad = 0;
    for (const std::string& a : args) {
        std::string r;
        if (!g.repo_path(a, r)) return 128;
        bool hit = source.empty() || (to_index && !to_worktree) ? spec_hits(g.repo, idx.get(), tree.get(), r)
                                                                 : spec_hits(g.repo, nullptr, tree.get(), r);
        if (!hit) {
            g.error("pathspec '" + a + "' did not match any file(s) known to git");
            bad = 1;
        }
        if (r.empty()) {
            sp.v.clear();
            sp.v.push_back("*");
        } else if (!(sp.v.size() == 1 && sp.v[0] == "*")) {
            sp.v.push_back(r);
        }
    }
    if (bad) return 1;
    if (sp.v.size() == 1 && sp.v[0] == "*") sp.v.clear();
    git_strarray arr = sp.arr();
    // Unmerged files come from the index only with --ours, --theirs or -m,
    // which git checks for every one before writing any.
    size_t nr_unmerged = 0, nr_staged = 0;
    bool skip_unmerged = false;
    if (source.empty() && to_worktree && git_index_has_conflicts(idx.get())) {
        G<git_pathspec> ps;
        git_pathspec_new(ps.out(), &arr);
        size_t n = git_index_entrycount(idx.get());
        struct U {
            std::string path;
            const git_index_entry* st[4];
        };
        std::vector<U> us;
        for (size_t i = 0; i < n;) {
            const git_index_entry* e = git_index_get_byindex(idx.get(), i);
            if (!GIT_INDEX_ENTRY_STAGE(e)) {
                i++;
                continue;
            }
            U u{e->path, {nullptr, nullptr, nullptr, nullptr}};
            for (; i < n; i++) {
                const git_index_entry* x = git_index_get_byindex(idx.get(), i);
                if (u.path != x->path) break;
                u.st[GIT_INDEX_ENTRY_STAGE(x) & 3] = x;
            }
            if (sp.v.empty() || git_pathspec_matches_path(ps.get(), 0, u.path.c_str())) us.push_back(u);
        }
        int rc = 0;
        for (auto& u : us) {
            if (stage == 2 || stage == 3) {
                if (!u.st[stage] && overlay)
                    rc |= g.error("path '" + u.path + "' does not have " + (stage == 2 ? "our" : "their") + " version");
            } else if (stage == -1) {
                if (!u.st[2] || !u.st[3]) rc |= g.error("path '" + u.path + "' does not have all necessary versions");
            } else {
                rc |= g.error("path '" + u.path + "' is unmerged");
            }
        }
        if (rc) return 1;
        std::string style = g.cfg_str("merge.conflictstyle", "merge");
        for (auto& u : us) {
            std::string v = g.workdir == "/" ? "/" + u.path : g.workdir + "/" + u.path;
            std::string data;
            if (stage == -1) {
                git_merge_file_options mo = GIT_MERGE_FILE_OPTIONS_INIT;
                mo.ancestor_label = "base";
                mo.our_label = "ours";
                mo.their_label = "theirs";
                if (style == "diff3") mo.flags |= GIT_MERGE_FILE_STYLE_DIFF3;
                else if (style == "zdiff3") mo.flags |= GIT_MERGE_FILE_STYLE_ZDIFF3;
                git_merge_file_result res{};
                if (git_merge_file_from_index(&res, g.repo, u.st[1], u.st[2], u.st[3], &mo) < 0) return g.gfail();
                data.assign(res.ptr ? res.ptr : "", res.len);
                git_merge_file_result_free(&res);
                nr_unmerged++;
            } else {
                const git_index_entry* e = u.st[stage];
                if (!e) {
                    // git restore: the side that deleted it wins.
                    if (vfs::exists(v)) {
                        g.c.before_write(v);
                        vfs::remove_file(v);
                    }
                    continue;
                }
                G<git_blob> b;
                if (git_blob_lookup(b.out(), g.repo, &e->id) < 0) return g.gfail();
                data.assign((const char*)git_blob_rawcontent(b.get()), (size_t)git_blob_rawsize(b.get()));
                nr_staged++;
            }
            g.c.before_write(v);
            vfs::mkdirs(vfs::dirname(v));
            if (!vfs::write_file(v, data)) return g.error("unable to write file " + u.path);
        }
        skip_unmerged = true;
    }
    if (to_index && !to_worktree) {
        g.c.before_write(g.gitdir + "/index");
        G<git_object> commit;
        if (src) git_object_peel(commit.out(), src.get(), GIT_OBJECT_COMMIT);
        if (git_reset_default(g.repo, commit.get(), &arr) < 0) return g.gfail();
        return 0;
    }
    git_checkout_options o = GIT_CHECKOUT_OPTIONS_INIT;
    o.checkout_strategy = GIT_CHECKOUT_FORCE;
    if (stage == 2) o.checkout_strategy |= GIT_CHECKOUT_USE_OURS;
    if (stage == 3) o.checkout_strategy |= GIT_CHECKOUT_USE_THEIRS;
    if (!to_index) o.checkout_strategy |= GIT_CHECKOUT_DONT_UPDATE_INDEX;
    else g.c.before_write(g.gitdir + "/index");
    o.paths = arr;
    // With unmerged paths written above, the rest by exact name: libgit2
    // would take the unmerged ones for untracked files and remove them.
    Specs exact;
    if (skip_unmerged) {
        o.checkout_strategy |= GIT_CHECKOUT_SKIP_UNMERGED;
        G<git_pathspec> ps;
        git_pathspec_new(ps.out(), &arr);
        for (size_t i = 0; i < git_index_entrycount(idx.get()); i++) {
            const git_index_entry* e = git_index_get_byindex(idx.get(), i);
            if (!GIT_INDEX_ENTRY_STAGE(e) && (sp.v.empty() || git_pathspec_matches_path(ps.get(), 0, e->path)))
                exact.v.push_back(e->path);
        }
        if (exact.v.empty()) {
            if (count_msg) {
                if (nr_unmerged) g.c.err += "Recreated " + plural(nr_unmerged, "merge conflict", "merge conflicts") + "\n";
                if (!nr_unmerged || nr_staged) g.c.err += "Updated " + plural(nr_staged, "path", "paths") + " from the index\n";
            }
            return 0;
        }
        o.paths = exact.arr();
        o.checkout_strategy |= GIT_CHECKOUT_DISABLE_PATHSPEC_MATCH;
    }
    CoCtx x{&g};
    co_setup(o, x);
    int rc;
    if (tree)
        rc = git_checkout_tree(g.repo, (git_object*)tree.get(), &o);
    else if (!source.empty()) {
        // An unborn HEAD: nothing to restore from but emptiness.
        rc = 0;
    } else
        rc = git_checkout_index(g.repo, idx.get(), &o);
    g.rethrow();
    if (rc < 0) return g.gfail();
    if (count_msg) {
        size_t nr = x.updated + nr_staged;
        if (nr_unmerged)
            g.c.err += "Recreated " + plural(nr_unmerged, "merge conflict", "merge conflicts") + "\n";
        if (tree)
            g.c.err += "Updated " + plural(nr, "path", "paths") + " from " + g.abbrev(git_tree_id(tree.get())) + "\n";
        else if (!nr_unmerged || nr)
            g.c.err += "Updated " + plural(nr, "path", "paths") + " from the index\n";
    }
    return 0;
}

int Git::cmd_checkout(std::vector<std::string> a, bool is_switch) {
    SwitchOpts so;
    int stage = 0;
    bool dashdash = false, guess = true, any_create = false, merge = false;
    std::vector<std::string> pos, paths;
    for (size_t i = 0; i < a.size(); i++) {
        const std::string& s = a[i];
        std::string v;
        if (dashdash) {
            paths.push_back(s);
            continue;
        }
        if (s.empty() || s[0] != '-' || s == "-") {
            pos.push_back(s);
            continue;
        }
        if (s == "--") dashdash = true;
        else if (s == "-q" || s == "--quiet") so.quiet = true;
        else if (s == "-f" || s == "--force" || s == "--discard-changes") so.force = true;
        else if (!is_switch && take_value(a, i, "-b", "", v)) so.name = v, so.create = true, any_create = true;
        else if (!is_switch && take_value(a, i, "-B", "", v)) so.name = v, so.create = so.force_create = true, any_create = true;
        else if (is_switch && take_value(a, i, "-c", "--create", v)) so.name = v, so.create = true, any_create = true;
        else if (is_switch && take_value(a, i, "-C", "--force-create", v)) so.name = v, so.create = so.force_create = true, any_create = true;
        else if (take_value(a, i, "", "--orphan", v)) so.name = v, so.orphan = true, any_create = true;
        else if (s == "--detach" || (is_switch && s == "-d")) so.detach = so.force_detach = true;
        else if (s == "-t" || s == "--track" || starts(s, "--track=")) so.track = true;
        else if (s == "--no-track") so.track = false;
        else if (s == "--guess") guess = true;
        else if (s == "--no-guess") guess = false;
        else if (s == "--ours" || s == "-2") stage = 2;
        else if (s == "--theirs" || s == "-3") stage = 3;
        else if (s == "-m" || s == "--merge") merge = true;
        else if (s == "-p" || s == "--patch")
            return fatal("'git checkout -p' asks questions on a terminal, which OpenCodeNX's git can't");
        else if (starts(s, "--conflict") || s == "--progress" || s == "--no-progress" || s == "--overlay" ||
                 s == "--no-overlay" || starts(s, "--recurse-submodules") || s == "--no-recurse-submodules" ||
                 s == "--ignore-skip-worktree-bits" || s == "-l")
            ;
        else if (s == "--ignore-other-worktrees") so.ignore_other = true;
        else {
            c.err += "error: unknown option `" + s.substr(s.find_first_not_of('-')) + "'\n";
            return 129;
        }
    }
    if (!open()) return 128;
    if (any_create) {
        if (!pos.empty()) so.start = pos[0];
        so.typed = so.name;
        if (pos.size() > 1 || !paths.empty()) return fatal("'" + so.name + "' is not a commit and a branch cannot be created from it");
        if (so.detach) return fatal("'--detach' cannot be used with '-b/-B/--orphan'");
        return switch_branch(so);
    }
    std::string first = pos.empty() ? "" : pos[0];
    if (first == "-" || first == "@{-1}") {
        std::string prev = previous_branch(*this);
        if (prev.empty()) return fatal(is_switch ? "invalid reference: @{-1}" : "invalid reference: @{-1}");
        first = prev;
        pos[0] = prev;
    }
    auto is_branch = [&](const std::string& n) {
        G<git_reference> r;
        return !n.empty() && git_branch_lookup(r.out(), repo, n.c_str(), GIT_BRANCH_LOCAL) == 0;
    };
    if (is_switch) {
        if (!paths.empty() || pos.size() > 1) return fatal("only one reference expected");
        if (first.empty() && !so.detach) return fatal("missing branch or commit argument");
        so.typed = pos.empty() ? "HEAD" : pos[0];
        so.name = first;
        if (so.detach) return switch_branch(so);
        if (is_branch(first)) return switch_branch(so);
        G<git_reference> ref;
        git_object* o = rev(first);
        if (o) {
            git_object_free(o);
            std::string kind = "commit";
            if (git_reference_dwim(ref.out(), repo, first.c_str()) == 0) {
                if (git_reference_is_tag(ref.get())) kind = "tag";
                else if (git_reference_is_remote(ref.get())) kind = "remote branch";
            }
            fatal("a branch is expected, got " + kind + " '" + first + "'");
            hint("If you want to detach HEAD at the commit, try again with the --detach option.");
            return 128;
        }
        std::string remote = guess ? guess_remote(*this, first) : "";
        if (!remote.empty()) {
            so.create = true;
            so.start = remote;
            so.track = true;
            return switch_branch(so);
        }
        return fatal("invalid reference: " + first);
    }
    // checkout
    if (dashdash) {
        if (pos.size() > 1) return fatal("only one reference expected, " + std::to_string(pos.size()) + " given.");
        if (paths.empty()) {
            if (pos.empty()) return 0;
            // "git checkout <branch> --"
        } else {
            return checkout_paths(*this, pos.empty() ? "" : pos[0], paths, !pos.empty(), true, merge ? -1 : stage, false);
        }
    }
    if (pos.empty()) {
        if (so.detach) {
            so.name = "HEAD";
            so.typed = "HEAD";
            return switch_branch(so);
        }
        // Nothing to switch to: git reports where the branch stands.
        std::string b = head_name();
        if (!so.quiet) {
            c.out += local_changes(*this);
            if (!b.empty()) c.out += tracking_text(b, true);
        }
        return 0;
    }
    so.typed = pos[0];
    so.name = first;
    if (pos.size() == 1 && is_branch(first) && !so.detach) return switch_branch(so);
    git_object* o = rev(first);
    if (o) {
        git_object_free(o);
        if (pos.size() > 1) {
            std::vector<std::string> rest(pos.begin() + 1, pos.end());
            return checkout_paths(*this, first, rest, true, true, merge ? -1 : stage, !so.quiet);
        }
        so.detach = true;
        return switch_branch(so);
    }
    if (pos.size() == 1 && guess && !so.detach) {
        std::string remote = guess_remote(*this, first);
        if (!remote.empty()) {
            so.create = true;
            so.start = remote;
            so.track = true;
            return switch_branch(so);
        }
    }
    // git counts what it wrote only when no "--" told it these were paths.
    return checkout_paths(*this, "", pos, false, true, merge ? -1 : stage, !so.quiet);
}

int Git::cmd_restore(std::vector<std::string> a) {
    std::string source;
    bool staged = false, worktree = false, dashdash = false, overlay = false;
    int stage = 0;
    std::vector<std::string> paths;
    for (size_t i = 0; i < a.size(); i++) {
        const std::string& s = a[i];
        std::string v;
        if (dashdash || s.empty() || s[0] != '-' || s == "-") {
            paths.push_back(s);
            continue;
        }
        if (s == "--") dashdash = true;
        else if (take_value(a, i, "-s", "--source", v)) source = v;
        else if (s == "-S" || s == "--staged") staged = true;
        else if (s == "-W" || s == "--worktree") worktree = true;
        else if (s == "-SW" || s == "-WS") staged = worktree = true;
        else if (s == "--ours" || s == "-2") stage = 2;
        else if (s == "--theirs" || s == "-3") stage = 3;
        else if (s == "-m" || s == "--merge") stage = -1;
        else if (s == "--overlay") overlay = true;
        else if (s == "--no-overlay") overlay = false;
        else if (s == "-q" || s == "--quiet" || s == "--progress" || s == "--no-progress" || starts(s, "--conflict") ||
                 starts(s, "--recurse-submodules") || s == "--ignore-unmerged" || s == "--ignore-skip-worktree-bits")
            ;
        else if (s == "-p" || s == "--patch")
            return fatal("'git restore -p' asks questions on a terminal, which OpenCodeNX's git can't");
        else {
            c.err += "error: unknown option `" + s.substr(s.find_first_not_of('-')) + "'\n";
            return 129;
        }
    }
    if (!open()) return 128;
    if (paths.empty()) return fatal("you must specify path(s) to restore");
    if (!staged) worktree = true;
    if (source.empty() && staged) source = "HEAD";
    if (!source.empty()) {
        git_object* o = rev(source);
        if (!o && !(source == "HEAD" && unborn())) return fatal("could not resolve " + source);
        git_object_free(o);
    }
    return checkout_paths(*this, source, paths, staged, worktree, stage, false, overlay);
}

// ── reset ──

// git reset --merge (and merge --abort): the index becomes `to`, and so do
// the files that differ between them, but changes never staged are kept;
// a file that would lose them stops it all, before anything is written.
static bool reset_merge(Git& g, git_commit* to) {
    G<git_index> idx;
    G<git_tree> tree;
    if (git_repository_index(idx.out(), g.repo) < 0 || git_commit_tree(tree.out(), to) < 0) {
        g.gfail();
        return false;
    }
    struct E {
        const git_index_entry* ie = nullptr;
        bool conflicted = false;
        bool in_tree = false;
        git_oid id{};
        uint32_t mode = 0;
    };
    std::map<std::string, E> m;
    for (size_t i = 0; i < git_index_entrycount(idx.get()); i++) {
        const git_index_entry* e = git_index_get_byindex(idx.get(), i);
        E& x = m[e->path];
        if (GIT_INDEX_ENTRY_STAGE(e)) x.conflicted = true;
        else x.ie = e;
    }
    struct Walk {
        std::map<std::string, E>* m;
    } w{&m};
    git_tree_walk(tree.get(), GIT_TREEWALK_PRE, [](const char* root, const git_tree_entry* te, void* p) -> int {
        if (git_tree_entry_type(te) != GIT_OBJECT_BLOB) return 0;
        E& x = (*((Walk*)p)->m)[std::string(root) + git_tree_entry_name(te)];
        x.in_tree = true;
        x.id = *git_tree_entry_id(te);
        x.mode = git_tree_entry_filemode(te);
        return 0;
    }, &w);
    auto vpath = [&](const std::string& p) { return g.workdir == "/" ? "/" + p : g.workdir + "/" + p; };
    // A file matches its index entry, or is gone.
    auto uptodate = [&](const std::string& p, const git_index_entry* ie) {
        std::string data;
        if (!vfs::read_file(vpath(p), data)) return !vfs::exists(vpath(p));
        git_oid h;
        git_odb_hash(&h, data.data(), data.size(), GIT_OBJECT_BLOB);
        return git_oid_equal(&h, &ie->id) != 0;
    };
    std::vector<std::string> write, remove;
    int bad = 0;
    for (auto& [p, x] : m) {
        bool same = x.ie && !x.conflicted && x.in_tree && git_oid_equal(&x.ie->id, &x.id) && x.ie->mode == x.mode;
        if (same) continue;
        if (!x.in_tree) {
            if (!x.conflicted && x.ie && !uptodate(p, x.ie)) {
                g.error("Entry '" + p + "' not uptodate. Cannot merge.");
                bad = 1;
            } else {
                remove.push_back(p);
            }
        } else if (!x.ie && !x.conflicted) {
            if (vfs::exists(vpath(p))) {
                g.error("Untracked working tree file '" + p + "' would be overwritten by merge.");
                bad = 1;
            } else {
                write.push_back(p);
            }
        } else if (!x.conflicted && !uptodate(p, x.ie)) {
            g.error("Entry '" + p + "' not uptodate. Cannot merge.");
            bad = 1;
        } else {
            write.push_back(p);
        }
    }
    if (bad) return false;
    g.c.before_write(g.gitdir + "/index");
    for (auto& p : remove) {
        std::string v = vpath(p);
        if (vfs::exists(v)) {
            g.c.before_write(v);
            vfs::remove_file(v);
            // Folders it leaves empty go too.
            for (std::string d = vfs::dirname(v); d.size() > g.workdir.size(); d = vfs::dirname(d)) {
                std::vector<vfs::Entry> left;
                if (!vfs::list_dir(d, left) || !left.empty() || !vfs::remove_tree(d)) break;
            }
        }
        git_index_remove_bypath(idx.get(), p.c_str());
    }
    for (auto& p : write) {
        E& x = m[p];
        G<git_blob> b;
        if (git_blob_lookup(b.out(), g.repo, &x.id) < 0) {
            g.gfail();
            return false;
        }
        std::string v = vpath(p);
        g.c.before_write(v);
        vfs::mkdirs(vfs::dirname(v));
        if (!vfs::write_file(v, std::string((const char*)git_blob_rawcontent(b.get()), (size_t)git_blob_rawsize(b.get())))) {
            g.error("unable to write file " + p);
            return false;
        }
        git_index_entry ie{};
        ie.path = p.c_str();
        ie.mode = x.mode;
        ie.id = x.id;
        git_index_conflict_remove(idx.get(), p.c_str());
        // Stat data from the file just written, so git sees it clean.
        if (git_index_add_bypath(idx.get(), p.c_str()) < 0) git_index_add(idx.get(), &ie);
    }
    git_index_conflict_cleanup(idx.get());
    if (git_index_write(idx.get()) < 0) {
        g.gfail();
        return false;
    }
    return true;
}

int Git::cmd_reset(std::vector<std::string> a) {
    git_reset_t type = GIT_RESET_MIXED;
    bool quiet = false, dashdash = false, keep = false, mode_given = false;
    std::vector<std::string> pos, paths;
    std::string mode_name = "mixed";
    for (size_t i = 0; i < a.size(); i++) {
        const std::string& s = a[i];
        if (dashdash) {
            paths.push_back(s);
            continue;
        }
        if (s.empty() || s[0] != '-' || s == "-") {
            pos.push_back(s);
            continue;
        }
        if (s == "--") dashdash = true;
        else if (s == "--soft") type = GIT_RESET_SOFT, mode_given = true, mode_name = "soft";
        else if (s == "--mixed") type = GIT_RESET_MIXED, mode_given = true, mode_name = "mixed";
        else if (s == "--hard") type = GIT_RESET_HARD, mode_given = true, mode_name = "hard";
        else if (s == "--merge") type = GIT_RESET_HARD, mode_given = true, mode_name = "merge";
        else if (s == "--keep") type = GIT_RESET_HARD, keep = true, mode_given = true, mode_name = "keep";
        else if (s == "-q" || s == "--quiet") quiet = true;
        else if (s == "-N" || s == "--intent-to-add" || s == "--no-refresh" || s == "--refresh" ||
                 starts(s, "--recurse-submodules") || s == "--no-recurse-submodules")
            ;
        else if (s == "-p" || s == "--patch")
            return fatal("'git reset -p' asks questions on a terminal, which OpenCodeNX's git can't");
        else {
            c.err += "error: unknown option `" + s.substr(s.find_first_not_of('-')) + "'\n";
            return 129;
        }
    }
    if (!open(false)) return 128;
    std::string target = "HEAD";
    if (!pos.empty()) {
        git_object* o = rev(pos[0]);
        if (o) {
            git_object_free(o);
            target = pos[0];
            pos.erase(pos.begin());
        } else if (dashdash) {
            return fatal("ambiguous argument '" + pos[0] + "': unknown revision or path not in the working tree.\n"
                         "Use '--' to separate paths from revisions, like this:\n"
                         "'git <command> [<revision>...] -- [<file>...]'");
        } else if (!(pos[0] == "HEAD" && unborn())) {
            // Not a revision: paths, if they are.
            G<git_index> idx;
            git_repository_index(idx.out(), repo);
            for (auto& p : pos) {
                std::string r;
                if (!repo_path(p, r, true) || (!vfs::exists(vfs::normalize(cwd, p)) && !(idx && index_has(idx.get(), r))))
                    return fatal("ambiguous argument '" + p + "': unknown revision or path not in the working tree.\n"
                                 "Use '--' to separate paths from revisions, like this:\n"
                                 "'git <command> [<revision>...] -- [<file>...]'");
            }
        } else {
            pos.erase(pos.begin());
        }
    }
    paths.insert(paths.begin(), pos.begin(), pos.end());
    auto unstaged_report = [&]() {
        if (quiet) return;
        SData sd;
        collect_status(*this, sd, 0, false, nullptr);
        std::string l;
        for (auto& e : sd.tracked) {
            if (e.stagemask) l += "U\t" + quote(rel(e.path)) + "\n";
            else if (e.y != ' ') l += std::string(1, e.y) + "\t" + quote(rel(e.path)) + "\n";
        }
        if (!l.empty()) c.out += "Unstaged changes after reset:\n" + l;
    };
    if (!paths.empty()) {
        if (mode_given && type == GIT_RESET_SOFT) return fatal("Cannot do soft reset with paths.");
        if (mode_given && type == GIT_RESET_HARD) return fatal("Cannot do " + mode_name + " reset with paths.");
        if (workdir.empty()) return fatal("this operation must be run in a work tree");
        Specs sp;
        if (!pathspecs(paths, sp)) return 128;
        git_strarray arr = sp.arr();
        G<git_object> commit;
        if (!(target == "HEAD" && unborn())) {
            git_object* o = rev(target, GIT_OBJECT_COMMIT);
            if (!o) return fatal("Failed to resolve '" + target + "' as a valid revision.");
            commit = G<git_object>(o);
        }
        c.before_write(gitdir + "/index");
        if (git_reset_default(repo, commit.get(), &arr) < 0) return gfail();
        unstaged_report();
        return 0;
    }
    if (type != GIT_RESET_SOFT && workdir.empty()) return fatal(mode_name + " reset is not allowed in a bare repository");
    if (target == "HEAD" && unborn()) {
        // Nothing to move to: the index empties.
        if (type == GIT_RESET_SOFT) return 0;
        G<git_index> idx;
        if (git_repository_index(idx.out(), repo) < 0) return gfail();
        c.before_write(gitdir + "/index");
        if (type == GIT_RESET_HARD) {
            size_t n = git_index_entrycount(idx.get());
            for (size_t i = 0; i < n; i++) {
                std::string p = git_index_get_byindex(idx.get(), i)->path;
                std::string v = workdir == "/" ? "/" + p : workdir + "/" + p;
                if (vfs::exists(v)) {
                    c.before_write(v);
                    vfs::remove_file(v);
                }
            }
        }
        git_index_clear(idx.get());
        git_index_write(idx.get());
        finish_merge_state();
        return 0;
    }
    G<git_annotated_commit> ac;
    if (git_annotated_commit_from_revspec(ac.out(), repo, target.c_str()) < 0) {
        return fatal("Failed to resolve '" + target + "' as a valid revision.");
    }
    if (type == GIT_RESET_SOFT && (repo_state(*this) == State::Merge)) return fatal("Cannot do a soft reset in the middle of a merge.");
    G<git_commit> old;
    bool born = head_commit(old);
    G<git_commit> to;
    if (git_commit_lookup(to.out(), repo, git_annotated_commit_id(ac.get())) < 0) return gfail();
    if (keep) {
        // --keep: refuse when a locally changed file would change.
        if (!checkout_to(*this, (git_object*)to.get(), false, "checkout")) {
            return fatal("Could not reset index file to revision '" + target + "'.");
        }
    }
    git_checkout_options co = GIT_CHECKOUT_OPTIONS_INIT;
    CoCtx x{this};
    co_setup(co, x);
    co.notify_flags = GIT_CHECKOUT_NOTIFY_UPDATED;
    c.before_write(gitdir + "/index");
    {
        G<git_reference> h;
        if (git_reference_lookup(h.out(), repo, "HEAD") == 0 && git_reference_type(h.get()) == GIT_REFERENCE_SYMBOLIC)
            c.before_write(commondir + "/" + git_reference_symbolic_target(h.get()));
        else
            c.before_write(gitdir + "/HEAD");
    }
    if (mode_name == "merge") {
        if (!reset_merge(*this, to.get())) return fatal("Could not reset index file to revision '" + target + "'.");
        if (born) write_orig_head(*this, git_commit_id(old.get()));
        finish_merge_state();
        if (!move_head(*this, git_commit_id(to.get()), "reset: moving to " + target)) return gfail();
        return 0;
    }
    if (born) write_orig_head(*this, git_commit_id(old.get()));
    int rc = git_reset_from_annotated(repo, ac.get(), type, &co);
    rethrow();
    if (rc < 0) return gfail();
    if (type != GIT_RESET_SOFT) finish_merge_state();
    if (type == GIT_RESET_HARD) {
        if (!quiet) c.out += "HEAD is now at " + abbrev(git_commit_id(to.get())) + " " + subject_of(git_commit_message(to.get())) + "\n";
    } else if (type == GIT_RESET_MIXED) {
        unstaged_report();
    }
    return 0;
}

// ── tags ──

int Git::cmd_tag(std::vector<std::string> a) {
    bool del = false, list = false, force = false, annotate = false, verify = false;
    int lines = -1;
    std::vector<std::string> msgs, args;
    std::string file, contains, points_at, format;
    std::vector<std::string> sorts;
    bool contains_set = false, points_set = false, merged_set = false;
    std::string merged;
    for (size_t i = 0; i < a.size(); i++) {
        const std::string& s = a[i];
        std::string v;
        if (s.empty() || s[0] != '-' || s == "-") {
            args.push_back(s);
            continue;
        }
        if (s == "-d" || s == "--delete") del = true;
        else if (s == "-l" || s == "--list") list = true;
        else if (s == "-f" || s == "--force") force = true;
        else if (s == "-a" || s == "--annotate") annotate = true;
        else if (s == "-s" || s == "--sign" || s == "-u" || starts(s, "--local-user"))
            return fatal("OpenCodeNX's git can't sign tags");
        else if (s == "-v" || s == "--verify") verify = true;
        else if (s == "-n") lines = 1;
        else if (s.size() > 2 && starts(s, "-n") && isdigit((unsigned char)s[2])) lines = atoi(s.c_str() + 2);
        else if (take_value(a, i, "-m", "--message", v)) msgs.push_back(v), annotate = true;
        else if (take_value(a, i, "-F", "--file", v)) file = v, annotate = true;
        else if (take_value(a, i, "", "--sort", v)) sorts.push_back(v);
        else if (s == "--no-sort") sorts.clear();
        else if (take_value(a, i, "", "--format", v)) format = v;
        else if (s == "--contains") contains_set = true;
        else if (starts(s, "--contains=")) contains_set = true, contains = s.substr(11);
        else if (s == "--points-at") points_set = true;
        else if (starts(s, "--points-at=")) points_set = true, points_at = s.substr(12);
        else if (s == "--merged") merged_set = true;
        else if (starts(s, "--merged=")) merged_set = true, merged = s.substr(9);
        else if (starts(s, "--cleanup") || starts(s, "--color") || s == "--no-color" || starts(s, "--column") ||
                 s == "--no-column" || s == "-i" || s == "--ignore-case" || s == "-e" || s == "--edit" ||
                 s == "--create-reflog")
            ;
        else {
            c.err += "error: unknown option `" + s.substr(s.find_first_not_of('-')) + "'\n";
            return 129;
        }
    }
    if (!open(false)) return 128;
    if (verify) return fatal("OpenCodeNX's git can't verify signatures");
    auto take_commit = [&](std::string& slot) {
        if (slot.empty() && !args.empty()) {
            git_object* o = rev(args[0]);
            if (o) {
                git_object_free(o);
                slot = args[0];
                args.erase(args.begin());
            } else {
                slot = args[0];
                args.erase(args.begin());
            }
        }
        if (slot.empty()) slot = "HEAD";
    };
    if (contains_set) take_commit(contains);
    if (points_set) take_commit(points_at);
    if (merged_set) take_commit(merged);
    if (del) {
        int rc = 0;
        for (auto& name : args) {
            G<git_reference> ref;
            if (git_reference_lookup(ref.out(), repo, ("refs/tags/" + name).c_str()) < 0) {
                c.err += "error: tag '" + name + "' not found.\n";
                rc = 1;
                continue;
            }
            std::string was = abbrev(git_reference_target(ref.get()));
            c.before_write(commondir + "/refs/tags/" + name);
            if (git_reference_delete(ref.get()) < 0) {
                gfail();
                rc = 1;
                continue;
            }
            c.out += "Deleted tag '" + name + "' (was " + was + ")\n";
        }
        return rc;
    }
    if (!list && !args.empty() && !contains_set && !points_set && !merged_set && lines < 0) {
        // Create.
        const std::string& name = args[0];
        std::string target = args.size() > 1 ? args[1] : "HEAD";
        if (args.size() > 2) return fatal("too many arguments");
        if (!git_reference_name_is_valid(nullptr, ("refs/tags/" + name).c_str())) {
        }
        int valid = 0;
        git_reference_name_is_valid(&valid, ("refs/tags/" + name).c_str());
        if (!valid || name.empty() || name[0] == '-') return fatal("'" + name + "' is not a valid tag name.");
        git_object* o = rev(target);
        if (!o) return fatal("Failed to resolve '" + target + "' as a valid ref.");
        G<git_object> obj(o);
        G<git_reference> ex;
        bool exists = git_reference_lookup(ex.out(), repo, ("refs/tags/" + name).c_str()) == 0;
        if (exists && !force) return fatal("tag '" + name + "' already exists");
        std::string was = exists ? abbrev(git_reference_target(ex.get())) : "";
        c.before_write(commondir + "/refs/tags/" + name);
        git_oid id;
        if (annotate) {
            std::string msg;
            if (!msgs.empty()) msg = join(msgs, "\n\n");
            else if (!file.empty()) {
                if (!c.read_input(file == "-" ? "-" : vfs::normalize(cwd, file), msg))
                    return fatal("could not open or read '" + file + "': No such file or directory");
            } else {
                return no_editor(*this);
            }
            msg = clean_message(msg, false);
            G<git_signature> tagger;
            if (!signature(true, tagger)) return 128;
            if (git_object_type(obj.get()) == GIT_OBJECT_TAG && cfg_bool("advice.nestedTag", true))
                hint("You have created a nested tag. The object referred to by your new tag is\n"
                     "already a tag. If you meant to tag the object that it points to, use:\n\n\tgit tag -f " +
                     name + " " + target + "^{}\nDisable this message with \"git config advice.nestedTag false\"");
            if (git_tag_create(&id, repo, name.c_str(), obj.get(), tagger.get(), msg.c_str(), force) < 0) return gfail();
        } else {
            if (git_tag_create_lightweight(&id, repo, name.c_str(), obj.get(), force) < 0) return gfail();
        }
        if (exists && was != abbrev(&id)) c.out += "Updated tag '" + name + "' (was " + was + ")\n";
        return 0;
    }
    // List.
    StrArray names;
    if (git_tag_list(&names.a, repo) < 0) return gfail();
    std::vector<std::string> tags;
    for (size_t i = 0; i < names.a.count; i++) {
        std::string n = names.a.strings[i];
        if (!args.empty()) {
            bool m = false;
            for (auto& p : args)
                if (fnmatch_case(p, n, false)) m = true;
            if (!m) continue;
        }
        tags.push_back(n);
    }
    auto commit_id = [&](const std::string& spec, git_oid& out) -> bool {
        git_object* o = rev(spec, GIT_OBJECT_COMMIT);
        if (!o) return false;
        git_oid_cpy(&out, git_object_id(o));
        git_object_free(o);
        return true;
    };
    auto tag_commit = [&](const std::string& n, git_oid& out) -> bool { return commit_id("refs/tags/" + n, out); };
    git_oid want{};
    if (contains_set && !commit_id(contains, want)) return error("malformed object name " + contains, 129);
    if (merged_set && !commit_id(merged, want)) return error("malformed object name " + merged, 129);
    git_oid point{};
    if (points_set) {
        git_object* o = rev(points_at);
        if (!o) return error("malformed object name '" + points_at + "'", 129);
        git_oid_cpy(&point, git_object_id(o));
        git_object_free(o);
    }
    std::vector<std::string> kept;
    for (auto& n : tags) {
        git_oid tc;
        if (contains_set && !(tag_commit(n, tc) && (git_oid_equal(&tc, &want) || git_graph_descendant_of(repo, &tc, &want) == 1)))
            continue;
        if (merged_set && !(tag_commit(n, tc) && (git_oid_equal(&tc, &want) || git_graph_descendant_of(repo, &want, &tc) == 1)))
            continue;
        if (points_set) {
            git_oid direct;
            bool hit = git_reference_name_to_id(&direct, repo, ("refs/tags/" + n).c_str()) == 0 && git_oid_equal(&direct, &point);
            if (!hit && !(tag_commit(n, tc) && git_oid_equal(&tc, &point))) continue;
        }
        kept.push_back(n);
    }
    // --sort (or tag.sort), then the format: -n's lines, or the name.
    if (sorts.empty()) sorts = cfg_multi("tag.sort");
    if (sorts.empty()) sorts.push_back("refname");
    RefFormat fmt;
    std::vector<SortKey> keys;
    for (auto it = sorts.rbegin(); it != sorts.rend(); ++it) {
        SortKey k;
        if (int rc = parse_sort_key(*this, fmt, *it, k)) return rc;
        keys.push_back(k);
    }
    if (format.empty())
        format = lines > 0 ? "%(align:15)%(refname:lstrip=2)%(end) %(contents:lines=" + std::to_string(lines) + ")"
                           : "%(refname:lstrip=2)";
    if (int rc = fmt.parse(*this, format, 0, false, false)) return rc == 129 ? fatal("unable to parse format string") : rc;
    std::vector<RefItem> items;
    for (auto& n : kept) {
        RefItem it;
        it.name = "refs/tags/" + n;
        it.kind = 3;
        if (git_reference_name_to_id(&it.id, repo, it.name.c_str()) < 0) continue;
        items.push_back(it);
    }
    RefContext ctx(*this);
    std::string die;
    if (!sort_refs(ctx, fmt, keys, false, items, die)) return fatal(die);
    std::string out;
    for (auto& it : items) {
        std::string line;
        if (!format_ref(ctx, fmt, it, line, die)) {
            c.out += out;
            return fatal(die);
        }
        out += line + "\n";
    }
    c.out += out;
    return 0;
}

// ── stash ──

namespace {
struct StashRow { size_t index; std::string msg; git_oid id; };
int stash_cb(size_t index, const char* message, const git_oid* id, void* payload) {
    auto* v = (std::vector<StashRow>*)payload;
    v->push_back({index, message ? message : "", *id});
    return 0;
}
}   // namespace

// "stash@{2}", "2" or "" (the newest). -1 and an error when it names none.
static long stash_index(Git& g, const std::vector<StashRow>& rows, const std::string& arg) {
    if (arg.empty()) {
        if (rows.empty()) {
            g.c.err += "No stash entries found.\n";
            return -1;
        }
        return 0;
    }
    std::string s = arg;
    if (starts(s, "stash@{") && s.back() == '}') s = s.substr(7, s.size() - 8);
    else if (starts(s, "refs/stash@{") && s.back() == '}') s = s.substr(12, s.size() - 13);
    char* end = nullptr;
    long n = strtol(s.c_str(), &end, 10);
    if (s.empty() || *end || n < 0 || (size_t)n >= rows.size()) {
        if (rows.empty()) g.c.err += "No stash entries found.\n";
        else g.error(arg + " is not a valid reference");
        return -1;
    }
    return n;
}

int Git::cmd_stash(std::vector<std::string> a) {
    std::string sub = "push";
    if (!a.empty() && (a[0].empty() || a[0][0] != '-')) {
        sub = a[0];
        a.erase(a.begin());
    }
    if (!open()) return 128;
    std::vector<StashRow> rows;
    git_stash_foreach(repo, stash_cb, &rows);
    if (sub == "list") {
        for (auto& r : rows) c.out += "stash@{" + std::to_string(r.index) + "}: " + r.msg + "\n";
        return 0;
    }
    if (sub == "clear") {
        if (!rows.empty()) {
            c.before_write(commondir + "/refs/stash");
            git_reference_remove(repo, "refs/stash");
        }
        return 0;
    }
    if (sub == "show") {
        LogOpts lo;
        std::string which;
        bool any = false;
        for (auto& s : a) {
            if (s == "-p" || s == "--patch" || s == "-u") lo.patch = any = true;
            else if (s == "--stat") lo.stat = any = true;
            else if (s == "--name-only") lo.name_only = any = true;
            else if (s == "--name-status") lo.name_status = any = true;
            else if (s == "--numstat") lo.numstat = any = true;
            else if (s == "--shortstat") lo.shortstat = any = true;
            else if (s == "--summary") lo.summary = true;
            else if (!s.empty() && s[0] != '-') which = s;
        }
        if (!any) lo.stat = true;
        long n = stash_index(*this, rows, which);
        if (n < 0) return 1;
        G<git_commit> st, base;
        G<git_tree> t, bt;
        if (git_commit_lookup(st.out(), repo, &rows[n].id) < 0 || git_commit_parent(base.out(), st.get(), 0) < 0) return gfail();
        git_commit_tree(t.out(), st.get());
        git_commit_tree(bt.out(), base.get());
        G<git_diff> d(diff_trees(bt.get(), t.get(), lo, true));
        if (!d) return gfail();
        c.out += diff_output(d.get(), lo);
        return 0;
    }
    if (sub == "drop" || sub == "pop" || sub == "apply") {
        bool quiet = false, index = false;
        std::string which;
        for (auto& s : a) {
            if (s == "-q" || s == "--quiet") quiet = true;
            else if (s == "--index") index = true;
            else if (!s.empty() && s[0] != '-') which = s;
        }
        long n = stash_index(*this, rows, which);
        if (n < 0) return 1;
        std::string label = which.empty() ? "refs/stash@{0}" : (starts(which, "stash@{") ? which : "stash@{" + which + "}");
        if (sub != "drop") {
            git_stash_apply_options o = GIT_STASH_APPLY_OPTIONS_INIT;
            if (index) o.flags |= GIT_STASH_APPLY_REINSTATE_INDEX;
            o.checkout_options.checkout_strategy = GIT_CHECKOUT_SAFE | GIT_CHECKOUT_ALLOW_CONFLICTS;
            CoCtx x{this};
            co_setup(o.checkout_options, x);
            c.before_write(gitdir + "/index");
            int rc = git_stash_apply(repo, (size_t)n, &o);
            rethrow();
            if (rc < 0) {
                if (!x.conflicts.empty()) {
                    std::sort(x.conflicts.begin(), x.conflicts.end());
                    c.err += "error: Your local changes to the following files would be overwritten by merge:\n";
                    for (auto& p : x.conflicts) c.err += "\t" + quote(rel(p)) + "\n";
                    c.err += "Please commit your changes or stash them before you merge.\nAborting\n";
                } else {
                    c.err += "error: " + lasterr() + "\n";
                }
                if (sub == "pop") c.out += "The stash entry is kept in case you need it again.\n";
                return 1;
            }
            G<git_index> idx;
            git_repository_index(idx.out(), repo);
            if (idx && git_index_has_conflicts(idx.get())) {
                std::set<std::string> seen;
                size_t cnt = git_index_entrycount(idx.get());
                for (size_t i = 0; i < cnt; i++) {
                    const git_index_entry* e = git_index_get_byindex(idx.get(), i);
                    if (GIT_INDEX_ENTRY_STAGE(e) == 0 || !seen.insert(e->path).second) continue;
                    c.out += std::string("Auto-merging ") + e->path + "\nCONFLICT (content): Merge conflict in " + e->path + "\n";
                }
                if (index) c.err += "Index was not unstashed.\n";
                if (sub == "pop") c.out += "The stash entry is kept in case you need it again.\n";
                return 1;
            }
            if (!quiet) {
                SData sd;
                collect_status(*this, sd, 1, false, nullptr);
                c.out += status_long(*this, sd, 1, false);
            }
            if (sub == "apply") return 0;
        }
        c.before_write(commondir + "/refs/stash");
        if (git_stash_drop(repo, (size_t)n) < 0) return gfail();
        if (!quiet) c.out += "Dropped " + label + " (" + hex(&rows[n].id) + ")\n";
        return 0;
    }
    if (sub == "branch") return fatal("'git stash branch' is not available in OpenCodeNX's git yet: "
                                      "use 'git switch -c <branch> <commit>' and 'git stash pop'");
    if (sub == "create" || sub == "store") return fatal("'git stash " + sub + "' is not available in OpenCodeNX's git yet");
    if (sub != "push" && sub != "save") {
        c.err += "error: unknown subcommand: `" + sub + "'\n";
        return 129;
    }
    // push / save
    std::string msg;
    unsigned flags = GIT_STASH_DEFAULT;
    bool quiet = false, dashdash = false;
    std::vector<std::string> paths, words;
    for (size_t i = 0; i < a.size(); i++) {
        const std::string& s = a[i];
        std::string v;
        if (dashdash || s.empty() || s[0] != '-') {
            if (sub == "save") words.push_back(s);
            else paths.push_back(s);
            continue;
        }
        if (s == "--") dashdash = true;
        else if (take_value(a, i, "-m", "--message", v)) msg = v;
        else if (s == "-u" || s == "--include-untracked") flags |= GIT_STASH_INCLUDE_UNTRACKED;
        else if (s == "-a" || s == "--all") flags |= GIT_STASH_INCLUDE_UNTRACKED | GIT_STASH_INCLUDE_IGNORED;
        else if (s == "-k" || s == "--keep-index") flags |= GIT_STASH_KEEP_INDEX;
        else if (s == "--no-keep-index") flags &= ~GIT_STASH_KEEP_INDEX;
        else if (s == "-q" || s == "--quiet") quiet = true;
        else if (s == "-p" || s == "--patch")
            return fatal("'git stash -p' asks questions on a terminal, which OpenCodeNX's git can't");
        else if (s == "-S" || s == "--staged")
            return fatal("'git stash --staged' is not available in OpenCodeNX's git yet");
        else {
            c.err += "error: unknown option `" + s.substr(s.find_first_not_of('-')) + "'\n";
            return 129;
        }
    }
    if (sub == "save" && !words.empty()) msg = join(words, " ");
    if (unborn()) {
        c.err += "You do not have the initial commit yet\n";
        return 1;
    }
    Specs sp;
    if (!pathspecs(paths, sp)) return 128;
    SData sd;
    collect_status(*this, sd, (flags & GIT_STASH_INCLUDE_UNTRACKED) ? 2 : 0, (flags & GIT_STASH_INCLUDE_IGNORED) != 0, &sp);
    if (sd.tracked.empty() && sd.untracked.empty() && sd.ignored.empty()) {
        if (!paths.empty()) {
            for (auto& p : paths) {
                std::string r;
                G<git_index> idx;
                git_repository_index(idx.out(), repo);
                if (repo_path(p, r, true) && !pathspec_matches(*this, idx.get(), r))
                    return error("pathspec '" + p + "' did not match any file(s) known to git\n"
                                 "Did you forget to 'git add'?");
            }
        }
        if (!quiet) c.out += "No local changes to save\n";
        return 0;
    }
    G<git_index> idx;
    git_repository_index(idx.out(), repo);
    if (idx && git_index_has_conflicts(idx.get())) {
        for (auto& e : sd.tracked)
            if (e.stagemask) c.err += e.path + ": needs merge\n";
        c.err += "error: could not write index\n";
        return 1;
    }
    // The files the stash puts back as in HEAD (or removes).
    c.before_write(gitdir + "/index");
    c.before_write(commondir + "/refs/stash");
    auto vpath = [&](const std::string& r) { return workdir == "/" ? "/" + r : workdir + "/" + r; };
    for (auto& e : sd.tracked) c.before_write(vpath(e.path));
    for (auto& e : sd.untracked) c.before_write(vpath(e.path));
    for (auto& e : sd.ignored) c.before_write(vpath(e.path));
    G<git_signature> who;
    if (!signature(true, who)) return 128;
    git_stash_save_options so = GIT_STASH_SAVE_OPTIONS_INIT;
    so.flags = flags;
    so.stasher = who.get();
    so.message = msg.empty() ? nullptr : msg.c_str();
    so.paths = sp.arr();
    git_oid id;
    int rc = git_stash_save_with_opts(&id, repo, &so);
    if (rc == GIT_ENOTFOUND) {
        if (!quiet) c.out += "No local changes to save\n";
        return 0;
    }
    if (rc < 0) return gfail();
    if (!quiet) {
        G<git_commit> cm;
        std::string m;
        if (git_commit_lookup(cm.out(), repo, &id) == 0) m = first_line(git_commit_message(cm.get()));
        c.out += "Saved working directory and index state " + m + "\n";
    }
    return 0;
}

// ── merge ──

// The files changed on both sides since the base ("Auto-merging"), and git's
// CONFLICT line for each conflicted file, in path order.
std::string merge_report(Git& g, const git_oid* base, const git_oid* ours, const git_oid* theirs,
                                const std::string& their_name) {
    auto tree_of = [&](const git_oid* id, G<git_tree>& t) {
        G<git_commit> cm;
        if (id && git_commit_lookup(cm.out(), g.repo, id) == 0) git_commit_tree(t.out(), cm.get());
    };
    G<git_tree> bt, ot, tt;
    tree_of(base, bt);
    tree_of(ours, ot);
    tree_of(theirs, tt);
    auto changed = [&](git_tree* a, git_tree* b) {
        std::set<std::string> s;
        G<git_diff> d;
        if (git_diff_tree_to_tree(d.out(), g.repo, a, b, nullptr) == 0)
            for (size_t i = 0; i < git_diff_num_deltas(d.get()); i++) {
                const git_diff_delta* dl = git_diff_get_delta(d.get(), i);
                s.insert(dl->new_file.path ? dl->new_file.path : dl->old_file.path);
            }
        return s;
    };
    std::set<std::string> a = changed(bt.get(), ot.get()), b = changed(bt.get(), tt.get());
    G<git_index> idx;
    git_repository_index(idx.out(), g.repo);
    std::map<std::string, int> conflicts;   // path -> stagemask
    if (idx) {
        size_t n = git_index_entrycount(idx.get());
        for (size_t i = 0; i < n; i++) {
            const git_index_entry* e = git_index_get_byindex(idx.get(), i);
            int st = GIT_INDEX_ENTRY_STAGE(e);
            if (st) conflicts[e->path] |= 1 << (st - 1);
        }
    }
    std::set<std::string> paths;
    for (auto& p : a)
        if (b.count(p)) paths.insert(p);
    for (auto& kv : conflicts) paths.insert(kv.first);
    std::string o;
    for (auto& p : paths) {
        auto it = conflicts.find(p);
        int m = it == conflicts.end() ? 0 : it->second;
        if (m == 3) {
            o += "CONFLICT (modify/delete): " + p + " deleted in " + their_name + " and modified in HEAD.  Version HEAD of " + p +
                 " left in tree.\n";
            continue;
        }
        if (m == 5) {
            o += "CONFLICT (modify/delete): " + p + " deleted in HEAD and modified in " + their_name + ".  Version " +
                 their_name + " of " + p + " left in tree.\n";
            continue;
        }
        if (m == 1) continue;
        o += "Auto-merging " + p + "\n";
        if (m == 7) o += "CONFLICT (content): Merge conflict in " + p + "\n";
        else if (m == 6) o += "CONFLICT (add/add): Merge conflict in " + p + "\n";
    }
    return o;
}

int Git::cmd_merge(std::vector<std::string> a) {
    bool no_ff = false, ff_only = false, squash = false, no_commit = false, quiet = false, abort = false, cont = false,
         quit = false, unrelated = false, stat = true, no_edit = true, commit_given = false;
    std::vector<std::string> msgs, heads;
    std::string favor, file, strategy;
    for (size_t i = 0; i < a.size(); i++) {
        const std::string& s = a[i];
        std::string v;
        if (s.empty() || s[0] != '-' || s == "-") {
            heads.push_back(s);
            continue;
        }
        if (s == "--no-ff") no_ff = true;
        else if (s == "--ff") no_ff = ff_only = false;
        else if (s == "--ff-only") ff_only = true;
        else if (s == "--squash") squash = true;
        else if (s == "--no-squash") squash = false;
        else if (s == "--no-commit") no_commit = true;
        else if (s == "--commit") no_commit = false, commit_given = true;
        else if (s == "-q" || s == "--quiet") quiet = true;
        else if (s == "--abort") abort = true;
        else if (s == "--continue") cont = true;
        else if (s == "--quit") quit = true;
        else if (s == "--allow-unrelated-histories") unrelated = true;
        else if (s == "--stat" || s == "--summary") stat = true;
        else if (s == "-n" || s == "--no-stat" || s == "--no-summary") stat = false;
        else if (s == "--no-edit") no_edit = true;
        else if (s == "-e" || s == "--edit") no_edit = false;
        else if (take_value(a, i, "-m", "--message", v)) msgs.push_back(v);
        else if (take_value(a, i, "-F", "--file", v)) file = v;
        else if (take_value(a, i, "-X", "--strategy-option", v)) favor = v;
        else if (take_value(a, i, "-s", "--strategy", v)) {
            if (v != "ort" && v != "recursive" && v != "resolve" && v != "octopus")
                return fatal("OpenCodeNX's git merges with its own strategy, like 'ort'; '" + v + "' is not available");
            strategy = v;
        } else if (s == "-v" || s == "--verbose" || s == "--progress" || s == "--no-progress" || s == "--no-verify" ||
                   s == "--verify" || starts(s, "--log") || s == "--no-log" || s == "--signoff" || s == "--no-signoff" ||
                   starts(s, "--cleanup") || s == "--rerere-autoupdate" || s == "--no-rerere-autoupdate" ||
                   s == "--autostash" || s == "--no-autostash" || s == "--no-gpg-sign")
            ;
        else {
            c.err += "error: unknown option `" + s.substr(s.find_first_not_of('-')) + "'\n";
            return 129;
        }
    }
    if (!open()) return 128;
    State st = repo_state(*this);
    if (abort || quit) {
        if (st != State::Merge) {
            if (quit) return 0;
            return fatal("There is no merge to abort (MERGE_HEAD missing).");
        }
        // git merge --abort runs "git reset --merge".
        if (abort) return cmd_reset({"--merge"});
        finish_merge_state();
        return 0;
    }
    if (cont) {
        if (st != State::Merge) return fatal("There is no merge in progress (MERGE_HEAD missing).");
        return cmd_commit({});
    }
    G<git_index> idx;
    if (git_repository_index(idx.out(), repo) < 0) return gfail();
    if (st == State::Merge) {
        if (git_index_has_conflicts(idx.get())) return unmerged_fail(*this, "Merging");
        return fatal("You have not concluded your merge (MERGE_HEAD exists).\nPlease, commit your changes before you merge.");
    }
    if (st == State::CherryPick)
        return fatal("You have not concluded your cherry-pick (CHERRY_PICK_HEAD exists).\nPlease, commit your changes before you merge.");
    if (git_index_has_conflicts(idx.get())) return unmerged_fail(*this, "Merging");
    if (squash && no_ff) return fatal("options '--squash' and '--no-ff.' cannot be used together");
    if (squash && commit_given) return fatal("options '--squash' and '--commit.' cannot be used together");
    // The message as given goes to MERGE_MSG as it is, a newline after it.
    std::string given;
    bool have_msg = false;
    if (!msgs.empty()) {
        given = join(msgs, "\n\n") + "\n";
        have_msg = true;
    } else if (!file.empty()) {
        if (!c.read_input(file == "-" ? "-" : vfs::normalize(cwd, file), given)) return fatal("could not read file '" + file + "'");
        given += "\n";
        have_msg = true;
    }
    if (heads.empty()) {
        // The upstream, as git does with merge.defaultToUpstream.
        std::string up;
        size_t ah, bh;
        bool gone;
        std::string b = head_name();
        if (b.empty() || !tracking(b, up, ah, bh, gone) || gone)
            return fatal("No remote for the current branch.");
        heads.push_back(up);
    }
    // Each name must be a commit: git stops at the first that is not.
    std::vector<git_oid> ids;
    for (auto& h : heads) {
        G<git_annotated_commit> x;
        if (git_annotated_commit_from_revspec(x.out(), repo, h.c_str()) < 0) {
            c.err += "merge: " + h + " - not something we can merge\n";
            return 1;
        }
        ids.push_back(*git_annotated_commit_id(x.get()));
    }
    if (heads.size() > 1) {
        if (unborn()) return fatal("Can merge only exactly one commit into empty head");
        // git's reduce_heads: HEAD and the heads, less those in another's history.
        G<git_commit> hc;
        head_commit(hc);
        std::vector<git_oid> list{*git_commit_id(hc.get())};
        std::vector<std::string> names{"HEAD"};
        for (size_t i = 0; i < ids.size(); i++) {
            bool dup = false;
            for (auto& x : list) dup = dup || git_oid_equal(&x, &ids[i]);
            if (!dup) list.push_back(ids[i]), names.push_back(heads[i]);
        }
        Octopus o;
        bool head_kept = false;
        for (size_t i = 0; i < list.size(); i++) {
            bool below = false;
            for (size_t j = 0; j < list.size() && !below; j++)
                below = i != j && git_graph_descendant_of(repo, &list[j], &list[i]) == 1;
            if (below) continue;
            if (!i) head_kept = true;
            else o.ids.push_back(list[i]), o.names.push_back(names[i]);
        }
        if (o.ids.empty()) {
            if (!quiet) c.out += squash ? "Already up to date. (nothing to squash)\n" : "Already up to date.\n";
            return 0;
        }
        if (o.ids.size() > 1) {
            if (ff_only) {
                hint("Diverging branches can't be fast-forwarded, you need to either:\n\n\tgit merge --no-ff\n\nor:\n\n\tgit rebase\n\n"
                     "Disable this message with \"git config advice.diverging false\"");
                return fatal("Not possible to fast-forward, aborting.");
            }
            if (!strategy.empty() && strategy != "octopus") {
                write_orig_head(*this, &list[0]);
                if (strategy != "resolve") c.err += "error: Not handling anything other than two heads merge.\n";
                c.err += "Merge with strategy " + strategy + " failed.\n";
                return 2;
            }
            o.head_parent = head_kept || no_ff;
            o.no_ff = no_ff;
            o.no_commit = no_commit;
            o.squash = squash;
            o.quiet = quiet;
            o.stat = stat;
            o.edit = !no_edit;
            o.msg = have_msg ? given : merge_title(*this, o.names) + "\n";
            o.action = merge_action.empty() ? "merge " + join(o.names, " ") : merge_action;
            return octopus_merge(*this, o);
        }
        heads.assign(1, o.names[0]);
    }
    const std::string& name = heads[0];
    // git pull merges the commit it fetched, and says where it came from.
    const std::string label = merge_label.empty() ? name : merge_label;
    const std::string action = merge_action.empty() ? "merge " + name : merge_action;
    G<git_annotated_commit> ac;
    if (git_annotated_commit_from_revspec(ac.out(), repo, name.c_str()) < 0) {
        c.err += "merge: " + name + " - not something we can merge\n";
        return 1;
    }
    const git_oid* their_id = git_annotated_commit_id(ac.get());
    // The message: "Merge branch 'x'", and " into y" off main and master.
    std::string cur = head_name();
    std::string msg;
    if (have_msg) {
        msg = given;
    } else if (!merge_msg.empty()) {
        msg = merge_msg;
        if (!cur.empty() && cur != "master" && cur != "main") msg += " into " + cur;
        msg += "\n";
    } else {
        msg = merge_title(*this, {name}) + "\n";
    }
    if (unborn()) {
        // Merging into nothing: the branch starts there.
        G<git_commit> tc;
        if (git_commit_lookup(tc.out(), repo, their_id) < 0) return gfail();
        if (!checkout_to(*this, (git_object*)tc.get(), false, "merge")) return 1;
        if (!move_head(*this, their_id, "initial pull")) return gfail();
        return 0;
    }
    G<git_commit> head;
    head_commit(head);
    const git_oid* our_id = git_commit_id(head.get());
    git_merge_analysis_t an;
    git_merge_preference_t pref;
    const git_annotated_commit* heads_arr[] = {ac.get()};
    if (git_merge_analysis(&an, &pref, repo, heads_arr, 1) < 0) return gfail();
    if (an & GIT_MERGE_ANALYSIS_UP_TO_DATE) {
        if (!quiet) c.out += squash ? "Already up to date. (nothing to squash)\n" : "Already up to date.\n";
        return 0;
    }
    git_oid base;
    bool have_base = git_merge_base(&base, repo, our_id, their_id) == 0;
    if (!have_base && !unrelated) return fatal("refusing to merge unrelated histories");
    G<git_commit> theirs;
    if (git_commit_lookup(theirs.out(), repo, their_id) < 0) return gfail();
    auto print_stat = [&](const git_oid* from, const git_oid* to) {
        if (quiet || !stat) return;
        G<git_commit> f, t;
        G<git_tree> ft, tt;
        if (git_commit_lookup(f.out(), repo, from) == 0) git_commit_tree(ft.out(), f.get());
        if (git_commit_lookup(t.out(), repo, to) == 0) git_commit_tree(tt.out(), t.get());
        LogOpts lo;
        G<git_diff> d(diff_trees(ft.get(), tt.get(), lo, true));
        if (!d) return;
        std::vector<FileStat> fs;
        stats(d.get(), fs);
        if (fs.empty()) return;
        c.out += stat_text(fs) + summary_text(fs);
    };
    if ((an & GIT_MERGE_ANALYSIS_FASTFORWARD) && !no_ff) {
        if (!quiet) c.out += "Updating " + abbrev(our_id) + ".." + abbrev(their_id) + "\n";
        if (!checkout_to(*this, (git_object*)theirs.get(), false, "merge")) return 1;
        const std::string ffmsg = have_msg ? "Fast-forward (no commit created; -m option ignored)" : "Fast-forward";
        if (!quiet) c.out += ffmsg + "\n";
        if (squash) {
            c.out += "Squash commit -- not updating HEAD\n";
            c.before_write(gitdir + "/SQUASH_MSG");
            write_git_file("SQUASH_MSG", squash_message(*this, {*their_id}));
            print_stat(our_id, their_id);
            return 0;
        }
        write_orig_head(*this, our_id);
        if (!move_head(*this, their_id, action + ": " + ffmsg)) return gfail();
        print_stat(our_id, their_id);
        return 0;
    }
    if (ff_only) {
        hint("Diverging branches can't be fast-forwarded, you need to either:\n\n\tgit merge --no-ff\n\nor:\n\n\tgit rebase\n\n"
             "Disable this message with \"git config advice.diverging false\"");
        return fatal("Not possible to fast-forward, aborting.");
    }
    if ((strategy == "octopus" || strategy == "resolve") && !no_commit && !squash) {
        // Strategies that allow it try git's "really trivial in-index merge"
        // first: one merge base, and each file changed on one side only.
        git_oidarray bs{};
        bool one = git_merge_bases(&bs, repo, our_id, their_id) == 0 && bs.count == 1;
        G<git_commit> bc;
        G<git_tree> bt, ot, tt;
        if (one) one = git_commit_lookup(bc.out(), repo, &bs.ids[0]) == 0;
        if (bs.count) git_oidarray_dispose(&bs);
        if (one) {
            c.out += "Trying really trivial in-index merge...\n";
            git_oid tid;
            G<git_tree> rt;
            if (git_commit_tree(bt.out(), bc.get()) == 0 && git_commit_tree(ot.out(), head.get()) == 0 &&
                git_commit_tree(tt.out(), theirs.get()) == 0 && trivial_merge_tree(*this, bt.get(), ot.get(), tt.get(), tid) &&
                git_tree_lookup(rt.out(), repo, &tid) == 0) {
                write_orig_head(*this, our_id);
                if (!checkout_to(*this, (git_object*)rt.get(), false, "merge")) return 2;
                c.out += "Wonderful.\n";
                std::string final_msg = clean_message(msg, false);
                if (!no_edit) {
                    final_msg = msg;
                    if (!edit_merge_message(*this, final_msg)) {
                        write_git_file("MERGE_HEAD", hex(their_id) + "\n");
                        write_git_file("MERGE_MODE", no_ff ? "no-ff" : "");
                        return 1;
                    }
                }
                G<git_signature> au, cm;
                if (!signature(false, au) || !signature(true, cm)) return 128;
                const git_commit* parents[] = {head.get(), theirs.get()};
                git_oid id;
                if (git_commit_create(&id, repo, nullptr, au.get(), cm.get(), nullptr, final_msg.c_str(), rt.get(), 2, parents) < 0)
                    return gfail();
                if (!move_head(*this, &id, action + ": In-index merge")) return gfail();
                if (!quiet) c.out += "In-index merge\n";
                print_stat(our_id, &id);
                return 0;
            }
            c.out += "Nope.\n";
        }
        if (strategy == "octopus") {
            write_orig_head(*this, our_id);
            c.err += "Merge with strategy octopus failed.\n";
            return 2;
        }
    }
    // A real merge.
    git_merge_options mo = GIT_MERGE_OPTIONS_INIT;
    if (favor == "ours") mo.file_favor = GIT_MERGE_FILE_FAVOR_OURS;
    else if (favor == "theirs") mo.file_favor = GIT_MERGE_FILE_FAVOR_THEIRS;
    else if (favor == "ignore-all-space" || favor == "ignore-space-change") mo.file_flags |= GIT_MERGE_FILE_IGNORE_WHITESPACE_CHANGE;
    git_checkout_options co = GIT_CHECKOUT_OPTIONS_INIT;
    co.checkout_strategy = GIT_CHECKOUT_SAFE | GIT_CHECKOUT_ALLOW_CONFLICTS;
    co.our_label = "HEAD";
    co.their_label = label.c_str();
    CoCtx x{this};
    co_setup(co, x);
    c.before_write(gitdir + "/index");
    int rc = git_merge(repo, heads_arr, 1, &mo, &co);
    rethrow();
    if (rc < 0) {
        if (!x.conflicts.empty()) {
            std::sort(x.conflicts.begin(), x.conflicts.end());
            c.err += "error: Your local changes to the following files would be overwritten by merge:\n";
            for (auto& p : x.conflicts) c.err += "\t" + quote(rel(p)) + "\n";
            c.err += "Please commit your changes or stash them before you merge.\nAborting\n";
            finish_merge_state();
            return 2;
        }
        finish_merge_state();
        return gfail();
    }
    write_orig_head(*this, our_id);
    std::string report = merge_report(*this, have_base ? &base : nullptr, our_id, their_id, label);
    G<git_index> after;
    git_repository_index(after.out(), repo);
    bool conflicted = after && git_index_has_conflicts(after.get());
    c.out += report;   // even with -q, as git does
    if (conflicted) {
        std::string m = msg + "\n# Conflicts:\n";
        std::set<std::string> seen;
        for (size_t i = 0; i < git_index_entrycount(after.get()); i++) {
            const git_index_entry* e = git_index_get_byindex(after.get(), i);
            if (GIT_INDEX_ENTRY_STAGE(e) && seen.insert(e->path).second) m += std::string("#\t") + e->path + "\n";
        }
        if (squash) {
            // A squash keeps no merge state: just the commits' log and the conflicts.
            remove_git_file("MERGE_HEAD");
            remove_git_file("MERGE_MODE");
            write_git_file("SQUASH_MSG", squash_message(*this, {*their_id}));
            c.out += "Squash commit -- not updating HEAD\n";
            m = m.substr(msg.size());
        }
        write_git_file("MERGE_MSG", m);
        c.out += "Automatic merge failed; fix conflicts and then commit the result.\n";
        return 1;
    }
    write_git_file("MERGE_MSG", msg);
    if (squash) {
        remove_git_file("MERGE_HEAD");
        remove_git_file("MERGE_MODE");
        remove_git_file("MERGE_MSG");
        write_git_file("SQUASH_MSG", squash_message(*this, {*their_id}));
        c.out += "Squash commit -- not updating HEAD\n";
        c.err += "Automatic merge went well; stopped before committing as requested\n";
        return 0;
    }
    if (no_commit) {
        c.err += "Automatic merge went well; stopped before committing as requested\n";
        return 0;
    }
    git_oid tree_id;
    if (git_index_write_tree(&tree_id, after.get()) < 0) return gfail();
    G<git_tree> tree;
    git_tree_lookup(tree.out(), repo, &tree_id);
    G<git_signature> au, cm;
    if (!signature(false, au) || !signature(true, cm)) return 128;
    const git_commit* parents[] = {head.get(), theirs.get()};
    git_oid id;
    std::string final_msg = clean_message(msg, false);
    if (!no_edit) {
        final_msg = msg;
        if (!edit_merge_message(*this, final_msg)) {
            write_git_file("MERGE_MODE", no_ff ? "no-ff" : "");
            return 1;
        }
    }
    if (git_commit_create(&id, repo, nullptr, au.get(), cm.get(), nullptr, final_msg.c_str(), tree.get(), 2, parents) < 0)
        return gfail();
    if (!move_head(*this, &id, action + ": Merge made by the 'ort' strategy.")) return gfail();
    finish_merge_state();
    if (!quiet) c.out += "Merge made by the 'ort' strategy.\n";
    print_stat(our_id, &id);
    return 0;
}

// ── clean ──

int Git::cmd_clean(std::vector<std::string> a) {
    bool force = false, dry = false, dirs = false, quiet = false, ignored = false, only_ignored = false, dashdash = false;
    int force_count = 0;
    std::vector<std::string> paths, excludes;
    for (size_t i = 0; i < a.size(); i++) {
        const std::string& s = a[i];
        std::string v;
        if (dashdash || s.empty() || s[0] != '-' || s == "-") {
            paths.push_back(s);
            continue;
        }
        if (s == "--") dashdash = true;
        else if (s == "-f" || s == "--force") force = true, force_count++;
        else if (s == "-n" || s == "--dry-run") dry = true;
        else if (s == "-d") dirs = true;
        else if (s == "-q" || s == "--quiet") quiet = true;
        else if (s == "-x") ignored = true;
        else if (s == "-X") only_ignored = true;
        else if (take_value(a, i, "-e", "--exclude", v)) excludes.push_back(v);
        else if (s == "-i" || s == "--interactive")
            return fatal("'git clean -i' asks questions on a terminal, which OpenCodeNX's git can't: use -n, then -f");
        else if (s.size() > 2 && s[1] != '-') {
            std::string word = s;
            for (size_t k = 1; k < word.size(); k++) a.insert(a.begin() + i + 1 + (k - 1), std::string("-") + word[k]);
        } else {
            c.err += "error: unknown option `" + s.substr(s.find_first_not_of('-')) + "'\n";
            return 129;
        }
    }
    (void)force_count;
    if (!open()) return 128;
    if (ignored && only_ignored) return fatal("options '-x' and '-X' cannot be used together");
    if (!force && !dry) {
        G<git_config> snap = cfg_snapshot();
        int set = 0;
        bool explicit_set = snap && git_config_get_bool(&set, snap.get(), "clean.requireforce") == 0;
        if (!explicit_set || set)
            return fatal(std::string("clean.requireForce ") + (explicit_set ? "set to true" : "defaults to true") +
                         " and neither -i, -n, nor -f given; refusing to clean");
    }
    Specs sp;
    if (!pathspecs(paths, sp)) return 128;
    SData sd;
    if (!collect_status(*this, sd, 1, ignored || only_ignored, &sp)) return gfail();
    std::vector<std::string> victims;
    auto excluded = [&](const std::string& p) {
        std::string base = p;
        if (!base.empty() && base.back() == '/') base.pop_back();
        for (auto& e : excludes)
            if (fnmatch_case(e, base, false) || fnmatch_case(e, vfs::basename(base), false)) return true;
        return false;
    };
    if (!only_ignored)
        for (auto& e : sd.untracked) {
            if (!dirs && !e.path.empty() && e.path.back() == '/') continue;
            if (!excluded(e.path)) victims.push_back(e.path);
        }
    if (ignored || only_ignored)
        for (auto& e : sd.ignored) {
            if (!dirs && !e.path.empty() && e.path.back() == '/') continue;
            victims.push_back(e.path);
        }
    std::sort(victims.begin(), victims.end(), [](const std::string& x, const std::string& y) {
        // git walks folders before the files beside them: compare without the trailing slash.
        std::string a2 = x, b2 = y;
        return a2 < b2;
    });
    for (auto& p : victims) {
        std::string shown = quote(rel(p));
        if (dry) {
            c.out += "Would remove " + shown + "\n";
            continue;
        }
        std::string v = workdir == "/" ? "/" + p : workdir + "/" + p;
        if (!v.empty() && v.back() == '/') v.pop_back();
        c.before_write(v);
        std::string err;
        bool ok = vfs::is_dir(v) ? vfs::remove_tree(v, &err) : vfs::remove_file(v, &err);
        if (!ok) {
            warning("failed to remove " + shown + ": " + err);
            continue;
        }
        if (!quiet) c.out += "Removing " + shown + "\n";
    }
    return 0;
}

// ── cherry-pick, revert ──

namespace {
struct PickOpts {
    bool revert = false, no_commit = false, xline = false, allow_empty = false, signoff = false;
    unsigned mainline = 0;
    std::string favor;
};
}   // namespace

static void write_sequencer(Git& g, const PickOpts& po, const std::vector<std::string>& todo, const git_oid* head) {
    std::string t;
    for (auto& h : todo) t += std::string(po.revert ? "revert " : "pick ") + h + "\n";
    vfs::mkdirs(g.gitdir + "/sequencer");
    g.write_git_file("sequencer/todo", t);
    if (head && !vfs::exists(g.gitdir + "/sequencer/head")) g.write_git_file("sequencer/head", g.hex(head) + "\n");
    g.write_git_file("sequencer/opts", std::string("x=") + (po.xline ? "1" : "0") + "\nmainline=" + std::to_string(po.mainline) +
                                           "\nno_commit=" + (po.no_commit ? "1" : "0") + "\n");
}

static void drop_sequencer(Git& g) {
    if (vfs::exists(g.gitdir + "/sequencer")) vfs::remove_tree(g.gitdir + "/sequencer");
}

// One commit: 0 done, 1 stopped (conflict or empty, state kept), else an exit code.
static int pick_one(Git& g, git_commit* cm, const PickOpts& po) {
    const char* op = po.revert ? "revert" : "cherry-pick";
    std::string hexid = g.hex(git_commit_id(cm));
    std::string ab = g.abbrev(git_commit_id(cm));
    std::string subj = subject_of(git_commit_message(cm));
    unsigned np = git_commit_parentcount(cm);
    if (np > 1 && !po.mainline) {
        g.error("commit " + hexid + " is a merge but no -m option was given.");
        return g.fatal(std::string(op) + " failed");
    }
    if (np <= 1 && po.mainline) {
        g.error("mainline was specified but commit " + hexid + " is not a merge.");
        return g.fatal(std::string(op) + " failed");
    }
    G<git_commit> head;
    bool born = g.head_commit(head);
    std::string their_label = po.revert ? "parent of " + ab + " (" + subj + ")" : ab + " (" + subj + ")";
    git_merge_options mo = GIT_MERGE_OPTIONS_INIT;
    if (po.favor == "ours") mo.file_favor = GIT_MERGE_FILE_FAVOR_OURS;
    else if (po.favor == "theirs") mo.file_favor = GIT_MERGE_FILE_FAVOR_THEIRS;
    git_checkout_options co = GIT_CHECKOUT_OPTIONS_INIT;
    co.checkout_strategy = GIT_CHECKOUT_SAFE | GIT_CHECKOUT_ALLOW_CONFLICTS;
    co.our_label = "HEAD";
    co.their_label = their_label.c_str();
    CoCtx x{&g};
    co_setup(co, x);
    g.c.before_write(g.gitdir + "/index");
    int rc;
    if (po.revert) {
        git_revert_options ro = GIT_REVERT_OPTIONS_INIT;
        ro.mainline = po.mainline;
        ro.merge_opts = mo;
        ro.checkout_opts = co;
        rc = git_revert(g.repo, cm, &ro);
    } else {
        git_cherrypick_options ro = GIT_CHERRYPICK_OPTIONS_INIT;
        ro.mainline = po.mainline;
        ro.merge_opts = mo;
        ro.checkout_opts = co;
        rc = git_cherrypick(g.repo, cm, &ro);
    }
    g.rethrow();
    if (rc < 0) {
        g.finish_merge_state();
        if (!x.conflicts.empty()) {
            g.error(std::string("Your local changes would be overwritten by ") + op + ".");
            g.hint("Commit your changes or stash them to proceed.");
            return g.fatal(std::string(op) + " failed");
        }
        return g.gfail();
    }
    // Which side is which, for the report.
    G<git_commit> parent;
    git_commit_parent(parent.out(), cm, po.mainline ? po.mainline - 1 : 0);
    const git_oid* base = po.revert ? git_commit_id(cm) : (parent ? git_commit_id(parent.get()) : nullptr);
    const git_oid* theirs = po.revert ? (parent ? git_commit_id(parent.get()) : nullptr) : git_commit_id(cm);
    std::string report = merge_report(g, base, born ? git_commit_id(head.get()) : nullptr, theirs, their_label);
    G<git_index> idx;
    git_repository_index(idx.out(), g.repo);
    // The message.
    std::string msg;
    if (po.revert) {
        msg = "Revert \"" + subj + "\"\n\nThis reverts commit " + hexid;
        if (np > 1 && parent) msg += ", reversing\nchanges made to " + g.hex(git_commit_id(parent.get()));
        msg += ".\n";
    } else {
        msg = git_commit_message(cm);
        if (po.xline) {
            while (!msg.empty() && msg.back() == '\n') msg.pop_back();
            msg += "\n\n(cherry picked from commit " + hexid + ")\n";
        }
    }
    if (idx && git_index_has_conflicts(idx.get())) {
        g.c.out += report;
        std::string m = msg + "\n# Conflicts:\n";
        std::set<std::string> seen;
        for (size_t i = 0; i < git_index_entrycount(idx.get()); i++) {
            const git_index_entry* e = git_index_get_byindex(idx.get(), i);
            if (GIT_INDEX_ENTRY_STAGE(e) && seen.insert(e->path).second) m += std::string("#\t") + e->path + "\n";
        }
        g.write_git_file("MERGE_MSG", m);
        if (po.no_commit) {
            g.remove_git_file("CHERRY_PICK_HEAD");
            g.remove_git_file("REVERT_HEAD");
        }
        live_out(g.c);   // git flushes the merge's report before its error
        g.error(std::string("could not ") + (po.revert ? "revert " : "apply ") + ab + "... " + subj);
        g.hint(std::string("After resolving the conflicts, mark them with\n\"git add/rm <pathspec>\", then run\n\"git ") + op +
               " --continue\".\nYou can instead skip this commit with \"git " + op + " --skip\".\n"
               "To abort and get back to the state before \"git " + op + "\",\nrun \"git " + op + " --abort\".");
        return 1;
    }
    g.write_git_file("MERGE_MSG", msg);
    if (po.no_commit) {
        g.remove_git_file("CHERRY_PICK_HEAD");
        g.remove_git_file("REVERT_HEAD");
        return 0;
    }
    git_oid tree_id;
    if (git_index_write_tree(&tree_id, idx.get()) < 0) return g.gfail();
    if (born && git_oid_equal(git_commit_tree_id(head.get()), &tree_id) && !po.allow_empty) {
        SData sd;
        collect_status(g, sd, 1, false, nullptr);
        g.c.out += status_long(g, sd, 1, false);
        if (!po.revert)
            g.c.err += "The previous cherry-pick is now empty, possibly due to conflict resolution.\n"
                       "If you wish to commit it anyway, use:\n\n    git commit --allow-empty\n\n"
                       "Otherwise, please use 'git cherry-pick --skip'\n";
        return 1;
    }
    G<git_tree> tree;
    git_tree_lookup(tree.out(), g.repo, &tree_id);
    G<git_signature> committer, author;
    if (!g.signature(true, committer)) return 128;
    if (po.revert) {
        if (!g.signature(false, author)) return 128;
    } else if (git_signature_dup(author.out(), git_commit_author(cm)) < 0) {
        return g.gfail();
    }
    if (po.signoff) {
        std::string so = std::string("Signed-off-by: ") + committer->name + " <" + committer->email + ">";
        while (!msg.empty() && msg.back() == '\n') msg.pop_back();
        msg += "\n\n" + so + "\n";
    }
    std::vector<const git_commit*> parents;
    if (born) parents.push_back(head.get());
    git_oid id;
    if (git_commit_create(&id, g.repo, nullptr, author.get(), committer.get(), nullptr, msg.c_str(), tree.get(), parents.size(),
                          parents.data()) < 0)
        return g.gfail();
    if (!move_head(g, &id, std::string(po.revert ? "revert: " : "cherry-pick: ") + first_line(msg))) return g.gfail();
    g.finish_merge_state();
    G<git_commit> made;
    if (git_commit_lookup(made.out(), g.repo, &id) == 0) g.c.out += commit_summary(g, made.get(), true);
    return 0;
}

static int run_todo(Git& g, PickOpts po, std::vector<std::string> todo) {
    G<git_commit> h;
    bool born = g.head_commit(h);
    while (!todo.empty()) {
        std::string next = todo.front();
        todo.erase(todo.begin());
        G<git_commit> cm;
        git_oid id;
        if (git_oid_fromstr(&id, next.c_str()) < 0 || git_commit_lookup(cm.out(), g.repo, &id) < 0) return g.gfail();
        int rc = pick_one(g, cm.get(), po);
        if (rc != 0) {
            if (rc == 1 && !todo.empty()) write_sequencer(g, po, todo, born ? git_commit_id(h.get()) : nullptr);
            else if (rc == 1 && vfs::exists(g.gitdir + "/sequencer")) write_sequencer(g, po, todo, nullptr);
            return rc;
        }
    }
    drop_sequencer(g);
    return 0;
}

int Git::cmd_pick(std::vector<std::string> a, bool revert) {
    PickOpts po;
    po.revert = revert;
    const char* op = revert ? "revert" : "cherry-pick";
    enum { RUN, CONTINUE, ABORT, SKIP, QUIT } act = RUN;
    std::vector<std::string> specs;
    for (size_t i = 0; i < a.size(); i++) {
        const std::string& s = a[i];
        std::string v;
        if (s.empty() || s[0] != '-' || s == "-") {
            specs.push_back(s);
            continue;
        }
        if (s == "-n" || s == "--no-commit") po.no_commit = true;
        else if (s == "-x") po.xline = true;
        else if (s == "--allow-empty" || s == "--keep-redundant-commits" || s == "--allow-empty-message") po.allow_empty = true;
        else if (s == "-s" || s == "--signoff") po.signoff = true;
        else if (s == "--continue") act = CONTINUE;
        else if (s == "--abort") act = ABORT;
        else if (s == "--skip") act = SKIP;
        else if (s == "--quit") act = QUIT;
        else if (take_value(a, i, "-m", "--mainline", v)) po.mainline = (unsigned)atoi(v.c_str());
        else if (take_value(a, i, "-X", "--strategy-option", v)) po.favor = v;
        else if (take_value(a, i, "", "--strategy", v)) ;
        else if (s == "-e" || s == "--edit" || s == "--no-edit" || s == "--ff" || s == "--rerere-autoupdate" ||
                 s == "--no-rerere-autoupdate" || starts(s, "--cleanup") || s == "--no-gpg-sign")
            ;
        else {
            c.err += "error: unknown option `" + s.substr(s.find_first_not_of('-')) + "'\n";
            return 129;
        }
    }
    if (!open()) return 128;
    bool in_progress = vfs::exists(gitdir + "/CHERRY_PICK_HEAD") || vfs::exists(gitdir + "/REVERT_HEAD");
    bool seq = vfs::exists(gitdir + "/sequencer");
    auto read_todo = [&](PickOpts& p) {
        std::vector<std::string> t;
        for (auto& l : split(read_git_file("sequencer/todo"), '\n')) {
            std::vector<std::string> w = split(trim(l), ' ', false);
            if (w.size() >= 2) {
                p.revert = w[0] == "revert";
                t.push_back(w[1]);
            }
        }
        for (auto& l : split(read_git_file("sequencer/opts"), '\n')) {
            if (l == "x=1") p.xline = true;
            if (starts(l, "mainline=")) p.mainline = (unsigned)atoi(l.c_str() + 9);
            if (l == "no_commit=1") p.no_commit = true;
        }
        return t;
    };
    if (act == QUIT) {
        drop_sequencer(*this);
        if (in_progress) finish_merge_state();
        return 0;
    }
    if (act == ABORT || act == SKIP) {
        if (!in_progress && !seq) {
            error("no cherry-pick or revert in progress");
            return fatal(std::string(op) + " failed");
        }
        std::string to;
        if (act == ABORT && seq) to = trim(read_git_file("sequencer/head"));
        G<git_object> target;
        if (!to.empty()) {
            git_oid id;
            if (git_oid_fromstr(&id, to.c_str()) == 0) git_object_lookup(target.out(), repo, &id, GIT_OBJECT_COMMIT);
        }
        if (!target) {
            G<git_commit> h;
            if (head_commit(h)) target = G<git_object>((git_object*)h.release());
        }
        if (target) {
            git_checkout_options co = GIT_CHECKOUT_OPTIONS_INIT;
            CoCtx x{this};
            co_setup(co, x);
            co.notify_flags = GIT_CHECKOUT_NOTIFY_UPDATED;
            c.before_write(gitdir + "/index");
            int rc = git_reset(repo, target.get(), GIT_RESET_HARD, &co);
            rethrow();
            if (rc < 0) return gfail();
        }
        finish_merge_state();
        if (act == ABORT) {
            drop_sequencer(*this);
            return 0;
        }
        PickOpts p2 = po;
        std::vector<std::string> todo = read_todo(p2);
        if (todo.empty()) {
            drop_sequencer(*this);
            return 0;
        }
        return run_todo(*this, p2, todo);
    }
    if (act == CONTINUE) {
        if (!in_progress && !seq) {
            error("no cherry-pick or revert in progress");
            return fatal(std::string(op) + " failed");
        }
        if (in_progress) {
            G<git_index> idx;
            git_repository_index(idx.out(), repo);
            if (idx && git_index_has_conflicts(idx.get())) return unmerged_fail(*this, "Committing");
            int rc = cmd_commit({"--no-edit", "--cleanup=strip"});
            if (rc != 0) return rc;
        }
        PickOpts p2 = po;
        std::vector<std::string> todo = read_todo(p2);
        if (todo.empty()) {
            drop_sequencer(*this);
            return 0;
        }
        return run_todo(*this, p2, todo);
    }
    if (in_progress || seq) {
        bool pick_running = vfs::exists(gitdir + "/CHERRY_PICK_HEAD");
        error(std::string(pick_running || (!vfs::exists(gitdir + "/REVERT_HEAD") && !revert) ? "cherry-pick" : "revert") +
              " is already in progress");
        hint(std::string("try \"git ") + op + " (--continue | --abort | --quit)\"");
        return fatal(std::string(op) + " failed");
    }
    if (specs.empty()) {
        c.err += std::string("usage: git ") + op + " [--edit] [-n] [-m <parent-number>] [-s] [-x] [--ff]\n"
                 "                   [-S[<keyid>]] <commit>...\n\n";
        return 129;
    }
    // The commits, oldest first for ranges.
    std::vector<std::string> todo;
    for (auto& s : specs) {
        size_t dots = s.find("..");
        if (dots != std::string::npos) {
            G<git_revwalk> w;
            git_revwalk_new(w.out(), repo);
            git_revwalk_sorting(w.get(), GIT_SORT_TOPOLOGICAL | GIT_SORT_REVERSE);
            if (git_revwalk_push_range(w.get(), s.c_str()) < 0) return fatal("bad revision '" + s + "'");
            git_oid id;
            while (git_revwalk_next(&id, w.get()) == 0) todo.push_back(hex(&id));
            continue;
        }
        G<git_commit> cm;
        git_object* o = rev(s, GIT_OBJECT_COMMIT);
        if (!o) return fatal("bad revision '" + s + "'");
        todo.push_back(hex(git_object_id(o)));
        git_object_free(o);
    }
    if (todo.empty()) {
        error("empty commit set passed");
        return fatal(std::string(op) + " failed");
    }
    if (todo.size() > 1) {
        G<git_commit> h;
        bool born = head_commit(h);
        write_sequencer(*this, po, todo, born ? git_commit_id(h.get()) : nullptr);
    }
    return run_todo(*this, po, todo);
}

// ── apply ──

// A patch the other way round: what `git apply -R` applies.
static std::string reverse_patch(const std::string& in) {
    std::vector<std::string> lines = split(in, '\n');
    std::string out;
    bool in_hunk = false;
    for (size_t i = 0; i < lines.size(); i++) {
        std::string l = lines[i];
        if (i + 1 == lines.size() && l.empty()) break;
        if (starts(l, "diff --git ")) {
            in_hunk = false;
            size_t b = l.find(" b/");
            if (b != std::string::npos) l = "diff --git a/" + l.substr(b + 3) + " b/" + l.substr(13, b - 13);
        } else if (!in_hunk && starts(l, "--- ") && i + 1 < lines.size() && starts(lines[i + 1], "+++ ")) {
            std::string from = l.substr(4), to = lines[i + 1].substr(4);
            auto flip = [](std::string p, char want) {
                if (p == "/dev/null") return p;
                if (p.size() > 2 && (p[0] == 'a' || p[0] == 'b') && p[1] == '/') p[0] = want;
                return p;
            };
            out += "--- " + flip(to, 'a') + "\n+++ " + flip(from, 'b') + "\n";
            i++;
            continue;
        } else if (starts(l, "new file mode ")) {
            l = "deleted file mode " + l.substr(14);
        } else if (starts(l, "deleted file mode ")) {
            l = "new file mode " + l.substr(18);
        } else if (starts(l, "old mode ")) {
            l = "new mode " + l.substr(9);
        } else if (starts(l, "new mode ")) {
            l = "old mode " + l.substr(9);
        } else if (starts(l, "rename from ")) {
            l = "rename to " + l.substr(12);
        } else if (starts(l, "rename to ")) {
            l = "rename from " + l.substr(10);
        } else if (starts(l, "index ") && !in_hunk) {
            size_t dd = l.find("..");
            if (dd != std::string::npos) {
                size_t sp = l.find(' ', dd);
                std::string a = l.substr(6, dd - 6), b = l.substr(dd + 2, sp == std::string::npos ? std::string::npos : sp - dd - 2);
                l = "index " + b + ".." + a + (sp == std::string::npos ? "" : l.substr(sp));
            }
        } else if (starts(l, "@@ -")) {
            in_hunk = true;
            size_t plus = l.find(" +"), end = l.find(" @@", 4);
            if (plus != std::string::npos && end != std::string::npos) {
                std::string oldr = l.substr(4, plus - 4), newr = l.substr(plus + 2, end - plus - 2);
                l = "@@ -" + newr + " +" + oldr + l.substr(end);
            }
        } else if (in_hunk && !l.empty() && (l[0] == '+' || l[0] == '-')) {
            l[0] = l[0] == '+' ? '-' : '+';
        } else if (in_hunk && !(l.empty() || l[0] == ' ' || l[0] == '\\')) {
            in_hunk = false;
        }
        out += l + "\n";
    }
    return out;
}

// Plain "diff -u" patches get git's headers, with -p<n> stripped.
std::string gitify_patch(const std::string& in, int strip) {
    if (in.find("diff --git ") != std::string::npos && strip == 1) return in;
    std::vector<std::string> lines = split(in, '\n');
    std::string out;
    auto strip_path = [&](std::string p) {
        size_t tab = p.find('\t');
        if (tab != std::string::npos) p = p.substr(0, tab);
        if (p == "/dev/null") return p;
        for (int k = 0; k < strip; k++) {
            size_t s = p.find('/');
            if (s == std::string::npos) break;
            p = p.substr(s + 1);
        }
        return p;
    };
    for (size_t i = 0; i < lines.size(); i++) {
        const std::string& l = lines[i];
        if (starts(l, "diff --git ")) continue;
        if (starts(l, "--- ") && i + 1 < lines.size() && starts(lines[i + 1], "+++ ")) {
            std::string a = strip_path(l.substr(4)), b = strip_path(lines[i + 1].substr(4));
            std::string name = b == "/dev/null" ? a : b;
            out += "diff --git a/" + name + " b/" + name + "\n";
            if (a == "/dev/null") out += "new file mode 100644\n";
            if (b == "/dev/null") out += "deleted file mode 100644\n";
            out += "--- " + (a == "/dev/null" ? a : "a/" + a) + "\n+++ " + (b == "/dev/null" ? b : "b/" + b) + "\n";
            i++;
            continue;
        }
        if (i + 1 == lines.size() && l.empty()) break;
        out += l + "\n";
    }
    return out;
}

namespace {
struct ApplyTrack {
    std::string path;
    int line = 0;
    int nth = 0;                // the hunk's number in its file, from 1
    std::string* verbose = nullptr;   // git apply -v's lines go here
    bool reverse = false;             // -R: git counts the offset the other way
};
int apply_delta_cb(const git_diff_delta* d, void* payload) {
    ApplyTrack* t = (ApplyTrack*)payload;
    t->path = d->new_file.path ? d->new_file.path : d->old_file.path;
    t->line = 0;
    t->nth = 0;
    if (t->verbose) *t->verbose += "Checking patch " + t->path + "...\n";
    return 0;
}
int apply_hunk_cb(const git_diff_hunk* h, void* payload) {
    ApplyTrack* t = (ApplyTrack*)payload;
    t->line = h->old_start;
    t->nth++;
    return 0;
}
// Where git apply -v says a hunk went: only a hunk that moved, or the lines
// looked for when it was not found.
void apply_result_cb(const git_diff_hunk*, size_t expected, size_t applied, const char* pre, size_t len, void* payload) {
    ApplyTrack* t = (ApplyTrack*)payload;
    if (!t->verbose) return;
    if (applied == (size_t)-1) {
        *t->verbose += "error: while searching for:\n" + std::string(pre, len) + "\n";
    } else if (applied != expected) {
        long off = (long)applied - (long)expected;
        if (t->reverse) off = -off;
        *t->verbose += "Hunk #" + std::to_string(t->nth) + " succeeded at " + std::to_string(applied + 1) + " (offset " +
                       std::to_string(off) + (off == 1 ? " line).\n" : " lines).\n");   // git: -1 is "lines"
    }
}
}   // namespace

// git apply's checks and the patch applied, with git's messages: 0, or 1
// when it does not apply.
int apply_diff(Git& g, git_diff* d, const std::vector<FileStat>& fs, git_apply_location_t loc, bool check, bool verbose,
               bool reverse) {
    G<git_index> idx;
    git_repository_index(idx.out(), g.repo);
    auto vpath = [&](const std::string& r) { return g.workdir == "/" ? "/" + r : g.workdir + "/" + r; };
    int bad = 0;
    size_t mark = g.c.err.size();
    for (auto& f : fs) {
        if (verbose) g.c.err += "Checking patch " + (f.new_path.empty() ? f.old_path : f.new_path) + "...\n";
        bool wt = loc != GIT_APPLY_LOCATION_INDEX, ix = loc != GIT_APPLY_LOCATION_WORKDIR;
        if (f.status == 'A') {
            if (wt && vfs::exists(vpath(f.new_path))) {
                g.c.err += "error: " + f.new_path + ": already exists in working directory\n";
                bad = 1;
            } else if (ix && idx && git_index_get_bypath(idx.get(), f.new_path.c_str(), 0)) {
                g.c.err += "error: " + f.new_path + ": already exists in index\n";
                bad = 1;
            }
        } else {
            if (wt && !vfs::exists(vpath(f.old_path))) {
                g.c.err += "error: " + f.old_path + ": No such file or directory\n";
                bad = 1;
            } else if (ix && idx && !git_index_get_bypath(idx.get(), f.old_path.c_str(), 0)) {
                g.c.err += "error: " + f.old_path + ": does not exist in index\n";
                bad = 1;
            } else if (wt && ix && idx) {   // --index: the file as the index has it
                const git_index_entry* e = git_index_get_bypath(idx.get(), f.old_path.c_str(), 0);
                std::string data;
                git_oid id;
                if (e && vfs::read_file(vpath(f.old_path), data) &&
                    git_odb_hash(&id, data.data(), data.size(), GIT_OBJECT_BLOB) == 0 && !git_oid_equal(&id, &e->id)) {
                    g.c.err += "error: " + f.old_path + ": does not match index\n";
                    bad = 1;
                }
            }
        }
    }
    if (bad) return 1;
    g.c.err.resize(mark);   // the patch's own checks say "Checking patch" again, in their order
    git_apply_options ao = GIT_APPLY_OPTIONS_INIT;
    ApplyTrack tr;
    if (verbose) tr.verbose = &g.c.err;
    tr.reverse = reverse;
    ao.delta_cb = apply_delta_cb;
    ao.hunk_cb = apply_hunk_cb;
    ao.hunk_result_cb = apply_result_cb;
    ao.payload = &tr;
    if (check) ao.flags |= GIT_APPLY_CHECK;
    if (!check) {
        if (loc != GIT_APPLY_LOCATION_WORKDIR) g.c.before_write(g.gitdir + "/index");
        if (loc != GIT_APPLY_LOCATION_INDEX)
            for (auto& f : fs) {
                if (!f.old_path.empty()) g.c.before_write(vpath(f.old_path));
                if (!f.new_path.empty() && f.new_path != f.old_path) g.c.before_write(vpath(f.new_path));
            }
    }
    if (git_apply(g.repo, d, loc, &ao) < 0) {
        g.c.err += "error: patch failed: " + tr.path + ":" + std::to_string(tr.line) + "\n";
        g.c.err += "error: " + tr.path + ": patch does not apply\n";
        return 1;
    }
    if (verbose && !check)
        for (auto& f : fs) g.c.err += "Applied patch " + (f.new_path.empty() ? f.old_path : f.new_path) + " cleanly.\n";
    return 0;
}

int Git::cmd_apply(std::vector<std::string> a) {
    bool stat = false, numstat = false, summary = false, check = false, index = false, cached = false, reverse = false,
         verbose = false, apply_too = false, allow_empty = false;
    int strip = 1;
    std::vector<std::string> files;
    for (size_t i = 0; i < a.size(); i++) {
        const std::string& s = a[i];
        if (s.empty() || s[0] != '-' || s == "-") {
            files.push_back(s);
            continue;
        }
        if (s == "--stat") stat = true;
        else if (s == "--numstat") numstat = true;
        else if (s == "--summary") summary = true;
        else if (s == "--check") check = true;
        else if (s == "--index") index = true;
        else if (s == "--cached") cached = true;
        else if (s == "-R" || s == "--reverse") reverse = true;
        else if (s == "-v" || s == "--verbose") verbose = true;
        else if (s == "--apply") apply_too = true;
        else if (s == "--allow-empty") allow_empty = true;
        else if (starts(s, "-p")) strip = atoi(s.c_str() + 2);
        else if (s == "-3" || s == "--3way") return fatal("'git apply --3way' is not available in OpenCodeNX's git yet");
        else if (s == "-q" || s == "--quiet" || starts(s, "--whitespace") || s == "--recount" || s == "--unidiff-zero" ||
                 s == "--inaccurate-eof" || starts(s, "-C") || s == "--ignore-whitespace" || s == "--ignore-space-change" ||
                 s == "--no-add" || s == "--binary" || s == "--allow-binary-replacement")
            ;
        else {
            c.err += "error: unknown option `" + s.substr(s.find_first_not_of('-')) + "'\n";
            return 129;
        }
    }
    bool apply = apply_too || !(stat || numstat || summary || check);
    if (check) apply = false;
    git_repository* probe = nullptr;
    bool in_repo = git_repository_open_ext(&probe, gp(cwd).c_str(), 0, nullptr) == 0;
    if (probe) git_repository_free(probe);
    if ((index || cached || in_repo) && !open()) return 128;
    if (!in_repo && !index && !cached)
        return fatal("'git apply' outside a repository is not available in OpenCodeNX's git yet: use patch -p1");
    if (files.empty()) files.push_back("-");
    std::string text;
    for (auto& f : files) {
        std::string t;
        if (!c.read_input(f == "-" ? "-" : vfs::normalize(cwd, f), t))
            return fatal("can't open patch '" + f + "': No such file or directory");
        text += t;
    }
    text = gitify_patch(text, strip);
    if (reverse) text = reverse_patch(text);
    if (trim(text).empty()) {
        if (allow_empty) return 0;
        c.err += "error: No valid patches in input (allow with \"--allow-empty\")\n";
        return 128;
    }
    G<git_diff> d;
    if (git_diff_from_buffer(d.out(), text.data(), text.size()) < 0) {
        c.err += "error: " + lasterr() + "\n";
        return 128;
    }
    std::vector<FileStat> fs;
    stats(d.get(), fs);
    if (stat) {
        size_t maxlen = 0, maxch = 0;
        for (auto& f : fs) {
            maxlen = std::max(maxlen, quote(f.new_path.empty() ? f.old_path : f.new_path).size());
            maxch = std::max(maxch, f.added + f.deleted);
        }
        size_t files_n = 0, adds = 0, dels = 0;
        for (auto& f : fs) {
            files_n++;
            adds += f.added;
            dels += f.deleted;
            std::string q = quote(f.new_path.empty() ? f.old_path : f.new_path);
            size_t max = std::min<size_t>(maxlen, 50);
            if (q.size() > max) {
                size_t from = q.size() + 3 - max;
                size_t sl = q.find('/', from);
                q = "..." + q.substr(sl == std::string::npos ? from : sl);
            }
            char buf[128];
            if (f.binary) {
                snprintf(buf, sizeof buf, " %-*s |  Bin\n", (int)max, q.c_str());
                c.out += buf;
                continue;
            }
            snprintf(buf, sizeof buf, " %-*s |", (int)max, q.c_str());
            c.out += buf;
            size_t width = max + maxch > 70 ? 70 - max : maxch;
            size_t add = f.added, del = f.deleted;
            if (maxch > 0) {
                size_t total = ((f.added + f.deleted) * width + maxch / 2) / maxch;
                add = (f.added * width + maxch / 2) / maxch;
                del = total - add;
            }
            snprintf(buf, sizeof buf, "%5zu ", f.added + f.deleted);
            c.out += buf + std::string(add, '+') + std::string(del, '-') + "\n";
        }
        std::string s = " " + plural(files_n, "file changed", "files changed");
        if (adds || !dels) s += ", " + plural(adds, "insertion(+)", "insertions(+)");
        if (dels || !adds) s += ", " + plural(dels, "deletion(-)", "deletions(-)");
        c.out += s + "\n";
    }
    if (numstat)
        for (auto& f : fs) {
            if (f.binary) c.out += "-\t-\t";
            else c.out += std::to_string(f.added) + "\t" + std::to_string(f.deleted) + "\t";
            c.out += quote(f.new_path.empty() ? f.old_path : f.new_path) + "\n";
        }
    if (summary) c.out += summary_text(fs);
    if (!apply && !check) return 0;
    git_apply_location_t loc = cached ? GIT_APPLY_LOCATION_INDEX : index ? GIT_APPLY_LOCATION_BOTH : GIT_APPLY_LOCATION_WORKDIR;
    return apply_diff(*this, d.get(), fs, loc, check, verbose, reverse);
}

}   // namespace oc::nxsh::git
