// nxsh_git_internal.hpp — helpers the git command files share (work tree,
// commits, merges, the editor). Not part of the git command's interface.
#pragma once

#include <string>
#include <vector>

#include "nxsh_git.hpp"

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
    std::string branch, onto;
};
RebaseInfo rebase_info(Git& g);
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

}   // namespace oc::nxsh::git
