// nxsh_git_internal.hpp — helpers the git command files share (work tree,
// commits, merges, the editor). Not part of the git command's interface.
#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "nxsh_git.hpp"

// libgit2's own wildmatch (src/util/wildmatch.c), which matches git's.
extern "C" int wildmatch(const char* pattern, const char* text, unsigned int flags);

namespace oc::nxsh::git {

// "Your local changes would be overwritten" and the like: the paths a
// checkout refused, and before_write for the ones it will change.
struct CoCtx {
    Git* g;
    std::vector<std::string> conflicts;
    int updated = 0;
};
void co_setup(git_checkout_options& o, CoCtx& x);

std::string first_line(const std::string& msg);   // as reflogs use it
std::string subject_of(const char* msg);           // git's %s

// Moves HEAD (its branch, or HEAD itself when detached) to a commit.
bool move_head(Git& g, const git_oid* id, const std::string& msg);
void write_orig_head(Git& g, const git_oid* id);
std::string clean_message(const std::string& msg, bool strip_comments);
// "[master 5bc8df5] subject" and the stats.
std::string commit_summary(Git& g, git_commit* cm, bool show_date, bool amended = false);
// "Auto-merging x" and the CONFLICT lines of a merge just done.
std::string merge_report(Git& g, const git_oid* base, const git_oid* ours, const git_oid* theirs,
                         const std::string& their_name);
// A tree over the work tree and index; git's refusal printed when false.
bool checkout_to(Git& g, git_object* tree_ish, bool force, const char* what);

// The title git merge gives a merge of `names` (as typed) into HEAD's branch:
// "Merge branches 'a' and 'b', tag 'v1'; commit '83c5103' into topic".
std::string merge_title(Git& g, const std::vector<std::string>& names);
// .git/SQUASH_MSG for git merge --squash: the commits HEAD lacks, as git log shows them.
std::string squash_message(Git& g, const std::vector<git_oid>& heads);
// git's octopus strategy, for a merge of several branches: `ids` (`names` as
// typed) merged into HEAD in turn; the merge's parents are HEAD (unless
// head_parent is false: HEAD is in their history) and then each of them.
// `msg` is what goes in .git/MERGE_MSG; `action` starts the reflog message.
// Prints git's messages; returns git merge's exit code.
struct Octopus {
    std::vector<git_oid> ids;
    std::vector<std::string> names;
    bool head_parent = true, no_ff = false, no_commit = false, squash = false, quiet = false, stat = true, edit = false;
    std::string msg, action;
};
int octopus_merge(Git& g, const Octopus& o);
// git merge -e: `msg` with git's guidance in .git/MERGE_MSG, edited and
// cleaned up. False (git's message printed, MERGE_MSG back as it was) when
// the editor failed or the message came back empty: the merge is not committed.
bool edit_merge_message(Git& g, std::string& msg);
// git's "really trivial in-index merge": the tree when each file was changed
// on one side only (and neither took it out); false when it takes more.
bool trivial_merge_tree(Git& g, git_tree* base, git_tree* ours, git_tree* theirs, git_oid& out);

// git's editor (GIT_EDITOR, core.editor, VISUAL, EDITOR; for the todo list
// GIT_SEQUENCE_EDITOR and sequence.editor first), run on a file through the
// shell. 0 when it ran; else git's error is printed and it returns -1.
std::string editor_name(Git& g, bool sequence = false);
int launch_editor(Git& g, const std::string& vpath, bool sequence = false);

// A rebase in progress (.git/rebase-merge): the branch being rebased ("" for
// a detached HEAD) and where to, abbreviated.
struct RebaseInfo {
    bool active = false;
    bool apply = false;   // git rebase --apply (.git/rebase-apply), not interactive
    std::string branch, onto;
};
RebaseInfo rebase_info(Git& g);
// git am's engine for git rebase --apply, in .git/rebase-apply (the
// rebase's own state files already there): the mails of the commits made
// again in turn. 0 all made (the caller moves the branch and cleans up),
// 1 stopped with git's messages.
struct AmRebase {
    bool quiet = false, signoff = false, cdate = false, ignore_date = false;
    std::string action = "rebase (pick)";
};
int am_rebase_start(Git& g, const std::vector<std::string>& mails, const AmRebase& o);
// --continue ("continue") and --skip ("skip") after a stop.
int am_rebase_resume(Git& g, const std::string& mode, const AmRebase& o);
// --show-current-patch: the commit being made again.
int am_rebase_show(Git& g);
// "Last command done (1 command done):" and what is left, for git status.
std::string rebase_todo_text(Git& g);
// Where a detached HEAD came from ("v1", "refs/heads/main", "83c5103").
std::string detached_from(Git& g, bool& at);
bool fork_point_of(Git& g, const std::string& refname, const git_oid* head, git_oid& out);
bool clean_work_tree(Git& g, const std::string& action, bool hint);
// git's guess_dir_name: "https://host/a/b.git" → "b".
std::string guess_dir(const std::string& repo, bool bare);
// A submodule checked out at path: false when it has no repository there;
// else whether it has changes (index or files) and untracked files, and its HEAD.
bool submodule_dirt(Git& g, const std::string& path, bool& modified, bool& untracked, git_oid* head);
// .gitmodules in the work tree is what the index has (or the index has none).
bool gitmodules_staged_ok(Git& g);
// git rm of a submodule: its section leaves .gitmodules, which is staged.
bool remove_from_gitmodules(Git& g, const std::string& path);   // (the caller stages it)
// A submodule's .git folder moves to .git/modules/<name>, a .git file in its place.
bool absorb_submodule_gitdir(Git& g, const std::string& path);
// The git dir a submodule's .git file names, or "" when it has none.
std::string submodule_gitfile(Git& g, const std::string& path);
// Points submodule.<name>.path in .gitmodules at a new path (the caller stages it).
bool gitmodules_set_path(Git& g, const std::string& from, const std::string& to);
// Writes the work tree's .git file and the git dir's core.worktree.
bool connect_submodule(Git& g, const std::string& path, const std::string& gitdir);

// ── ref formats (nxsh_git_refs.cpp): git for-each-ref, branch and tag lists ──

// git's color words ("bold red", "#ff0000", "reset") as an escape sequence.
bool parse_color_spec(const std::string& spec, std::string& out);
// glibc's strverscmp, git's version sort ("v1.2" < "v1.10"), with
// versionsort.suffix's prerelease suffixes when given.
int version_compare(const std::string& a, const std::string& b, const std::vector<std::string>* suffixes = nullptr);
// %(trailers) and its options, for a message from its subject on.
struct TrailerFormat {
    bool only = false, unfold = false, key_only = false, value_only = false;
    bool filter = false, has_sep = false, has_kvsep = false;
    std::vector<std::string> keys;
    std::string sep, kvsep;
};
std::string format_trailers(const std::string& msg, const TrailerFormat& o);
// git's %f: "Fix the thing" -> "Fix-the-thing".
std::string sanitize_subject(const std::string& s);

// The work trees of the repository: the main one first, then the linked ones by name.
struct WorktreeInfo {
    std::string name, path, gitdir;   // name "" for the main work tree; paths virtual
    std::string branch;               // refs/heads/x when a branch is checked out
    git_oid head{};
    bool has_head = false, detached = false, bare = false, locked = false, prunable = false;
    std::string lock_reason, prune_reason;
};
// git bisect's terms (BISECT_TERMS: the bad one, then the good one); false when none.
bool bisect_terms(Git& g, std::string& bad, std::string& good);
// A bisect in progress (BISECT_LOG), and where it started: a branch, or a
// commit abbreviated (BISECT_START), as git status and git branch show it.
bool bisecting(Git& g, std::string& from);
// The refs a glob matches, sorted.
std::vector<std::string> refs_matching(Git& g, const std::string& glob);
// A date as git's approxidate reads it: "2.weeks.ago" is "2 weeks ago".
bool approxidate(const std::string& s, int64_t& out);

// Every work tree, the main one first; all: also linked ones git can't list
// (no gitdir file), as git worktree prune sees them.
std::vector<WorktreeInfo> list_worktrees(Git& g, bool all = false);
// The work tree whose HEAD (or rebase) has ref checked out: its path, or "".
std::string worktree_using(Git& g, const std::string& ref, bool skip_self);
// refs/heads/x as "x", unless that is ambiguous (git's shorten_unambiguous_ref).
std::string short_ref_name(Git& g, const std::string& ref);

// A ref as the formats see it, with its values once they are worked out.
struct RefItem {
    std::string name, symref;   // symref: what a symbolic ref points at
    git_oid id{};
    int kind = 0;               // 1 branch, 2 remote-tracking branch, 3 tag, 4 other, 5 git branch's detached HEAD
    std::string desc;           // kind 5: "(HEAD detached at 83c5103)", what %(refname) shows
    bool packed = false;
    bool filled = false;
    std::vector<std::string> vals;
    std::vector<uint64_t> nums;
};
// Which refs: patterns (a prefix up to a slash, or a wildmatch glob), and the commit filters.
struct RefFilter {
    std::vector<std::string> patterns, excludes;
    bool icase = false;
    std::vector<git_oid> points_at, merged, no_merged, contains, no_contains;
};
bool list_refs(Git& g, const RefFilter& f, std::vector<RefItem>& out);

class RefFormat {
public:
    struct Impl;
    Impl* p;
    RefFormat();
    ~RefFormat();
    RefFormat(const RefFormat&) = delete;
    RefFormat& operator=(const RefFormat&) = delete;
    // 0, or git's exit code with its message printed (129: a malformed
    // format, after which the command prints its usage).
    int parse(Git& g, const std::string& fmt, int quote, bool color_on, bool reject_rest);
    int add_atom(Git& g, const std::string& text, int& idx);   // a --sort key's atom
    bool numeric(int idx) const;
};
struct SortKey {
    int atom = 0;
    bool reverse = false, version = false;
};
// "-version:refname" and the like, into the format's atoms; 0 or git's exit code.
int parse_sort_key(Git& g, RefFormat& fmt, const std::string& spec, SortKey& k);

// What the formats look up once for all refs.
struct RefContext {
    Git& g;
    explicit RefContext(Git& gi) : g(gi) {}
    bool color = false;
    int quote = 0;   // 1 shell, 2 perl, 4 python, 8 tcl
    std::string head;
    bool head_read = false;
    std::map<std::string, std::string> wt;   // branch -> the work tree it is checked out in
    bool wt_read = false;
    struct MM {
        std::string new_name, new_email, old_name, old_email;
    };
    std::vector<MM> mailmap;
    bool mm_read = false;
    struct Pack {
        std::string path;
        uint64_t size = 0;
        std::vector<std::pair<uint64_t, git_oid>> by_off;
    };
    std::vector<Pack> packs;
    bool packs_read = false;
};
// Sorted by the keys (the first is the main one), then by name; false with git's message.
bool sort_refs(RefContext& x, const RefFormat& fmt, const std::vector<SortKey>& keys, bool icase,
               std::vector<RefItem>& items, std::string& die);
bool format_ref(RefContext& x, const RefFormat& fmt, RefItem& it, std::string& out, std::string& die);

// ── notes (nxsh_git_notes.cpp) ──

// git notes copy --for-rewrite=<cmd> ("amend", "rebase"): copies the notes
// of each "old new" line as notes.rewriteRef and friends say; msg names the
// notes commit ("Notes added by 'git commit --amend'").
int notes_copy_for_rewrite(Git& g, const std::string& cmd, const std::string& pairs,
                           const std::string& msg = "Notes added by 'git notes copy'");
// git log's --notes, --no-notes, --show-notes[=], --notes=, --standard-notes.
void notes_option(LogOpts& lo, const std::string& arg);
// Which notes refs to show, once the options are read; log_default: git log
// and git show, which show the default notes unless --pretty/--format is given.
void notes_display_setup(Git& g, LogOpts& lo, bool log_default);
// "\nNotes:\n    text\n" for each notes ref with a note on the commit;
// raw (for %N): the notes' text alone.
std::string notes_display(Git& g, const git_oid* id, const LogOpts& lo, bool raw);

// The patch id of a commit's change (nxsh_git_rebase.cpp).
bool commit_patch_id(Git& g, git_commit* cm, std::string& out);

// git reflog expire and git reflog delete (nxsh_git_gc.cpp).
int reflog_expire_cmd(Git& g, std::vector<std::string> a);
int reflog_delete_cmd(Git& g, std::vector<std::string> a);

// ── apply (nxsh_git_work.cpp) ──

// A plain "diff -u" patch with git's headers, -p<strip> taken off its paths.
std::string gitify_patch(const std::string& in, int strip);
// git apply's checks, then the patch applied where loc says, with git's
// messages: 0, or 1 when it does not apply.
int apply_diff(Git& g, git_diff* d, const std::vector<FileStat>& fs, git_apply_location_t loc, bool check, bool verbose,
               bool reverse = false);

}   // namespace oc::nxsh::git
