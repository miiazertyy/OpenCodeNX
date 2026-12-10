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

}   // namespace oc::nxsh::git
