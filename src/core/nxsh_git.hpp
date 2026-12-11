// nxsh_git.hpp — what git's commands share (src/core/nxsh_git*.cpp): the
// repository, paths, revisions, dates and diffs as git prints them.
#pragma once
#include <git2.h>

#include <cstdint>
#include <exception>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "nxsh.hpp"

namespace oc::nxsh::git {

// libgit2 objects, freed when they go.
inline void gfree(git_repository* p) { git_repository_free(p); }
inline void gfree(git_object* p) { git_object_free(p); }
inline void gfree(git_commit* p) { git_commit_free(p); }
inline void gfree(git_tree* p) { git_tree_free(p); }
inline void gfree(git_tree_entry* p) { git_tree_entry_free(p); }
inline void gfree(git_blob* p) { git_blob_free(p); }
inline void gfree(git_tag* p) { git_tag_free(p); }
inline void gfree(git_reference* p) { git_reference_free(p); }
inline void gfree(git_index* p) { git_index_free(p); }
inline void gfree(git_diff* p) { git_diff_free(p); }
inline void gfree(git_patch* p) { git_patch_free(p); }
inline void gfree(git_status_list* p) { git_status_list_free(p); }
inline void gfree(git_revwalk* p) { git_revwalk_free(p); }
inline void gfree(git_config* p) { git_config_free(p); }
inline void gfree(git_signature* p) { git_signature_free(p); }
inline void gfree(git_branch_iterator* p) { git_branch_iterator_free(p); }
inline void gfree(git_reference_iterator* p) { git_reference_iterator_free(p); }
inline void gfree(git_annotated_commit* p) { git_annotated_commit_free(p); }
inline void gfree(git_remote* p) { git_remote_free(p); }
inline void gfree(git_describe_result* p) { git_describe_result_free(p); }
inline void gfree(git_blame* p) { git_blame_free(p); }
inline void gfree(git_reflog* p) { git_reflog_free(p); }
inline void gfree(git_odb* p) { git_odb_free(p); }
inline void gfree(git_odb_object* p) { git_odb_object_free(p); }
inline void gfree(git_config_iterator* p) { git_config_iterator_free(p); }
inline void gfree(git_pathspec* p) { git_pathspec_free(p); }
inline void gfree(git_treebuilder* p) { git_treebuilder_free(p); }
inline void gfree(git_worktree* p) { git_worktree_free(p); }
inline void gfree(git_packbuilder* p) { git_packbuilder_free(p); }

template <class T>
struct G {
    T* p = nullptr;
    G() = default;
    explicit G(T* x) : p(x) {}
    ~G() { reset(); }
    G(const G&) = delete;
    G& operator=(const G&) = delete;
    G(G&& o) noexcept : p(o.p) { o.p = nullptr; }
    G& operator=(G&& o) noexcept {
        if (this != &o) {
            reset();
            p = o.p;
            o.p = nullptr;
        }
        return *this;
    }
    void reset() {
        if (p) gfree(p);
        p = nullptr;
    }
    T** out() {
        reset();
        return &p;
    }
    T* get() const { return p; }
    T* operator->() const { return p; }
    explicit operator bool() const { return p != nullptr; }
    T* release() {
        T* x = p;
        p = nullptr;
        return x;
    }
};

struct Buf {
    git_buf b = GIT_BUF_INIT;
    Buf() = default;
    ~Buf() { git_buf_dispose(&b); }
    Buf(const Buf&) = delete;
    Buf& operator=(const Buf&) = delete;
    std::string str() const { return b.ptr ? std::string(b.ptr, b.size) : std::string(); }
};

struct StrArray {
    git_strarray a = {nullptr, 0};
    StrArray() = default;
    ~StrArray() { git_strarray_dispose(&a); }
    StrArray(const StrArray&) = delete;
    StrArray& operator=(const StrArray&) = delete;
};

// Pathspecs for libgit2, kept alive while it reads them.
struct Specs {
    std::vector<std::string> v;
    std::vector<char*> p;
    git_strarray arr() {
        p.clear();
        for (auto& s : v) p.push_back(const_cast<char*>(s.c_str()));
        return git_strarray{p.data(), p.size()};
    }
    bool empty() const { return v.empty(); }
};

// A file's change in a diff, for --stat and the summaries.
struct FileStat {
    std::string old_path, new_path;
    char status = 'M';          // A D M R C T U
    uint32_t old_mode = 0, new_mode = 0;
    size_t added = 0, deleted = 0;
    bool binary = false;
    uint64_t old_size = 0, new_size = 0;
    int similarity = 0;
};

// A path with conflicts in a diff: git's "Unmerged" entry.
struct UnmergedPath {
    std::string path;
    uint32_t old_mode = 0, new_mode = 0;
    git_oid old_id{}, new_id{};
};

// What `git log` and `git show` print for each commit.
struct LogOpts {
    std::string pretty = "medium";   // oneline short medium full fuller raw reference email format
    std::string format;              // with pretty == "format": the user's format
    bool tformat = true;             // a newline after each (--format), else between (--pretty=format:)
    std::string date = "default";    // default iso iso-strict rfc short raw unix relative local human format:...
    bool abbrev_commit = false;
    int abbrev = 7;
    int decorate = 0;                // 0 no, 1 short, 2 full
    std::string diff_filter;         // --diff-filter: letters to keep (upper) or leave out (lower)
    int ignore_sub = -1;             // --ignore-submodules: 0 none, 1 untracked, 2 dirty, 3 all (-1: untracked)
    int submodule = -1;              // --submodule: 0 short, 1 log, 2 diff (-1: diff.submodule)
    std::string src_prefix = "a/", dst_prefix = "b/";   // --src-prefix, --dst-prefix, --no-prefix
    bool workdir_side = false;       // the diff's new side is the work tree
    bool patch = false, stat = false, shortstat = false, name_only = false, name_status = false,
         numstat = false, summary = false, raw = false, no_patch = false;
    bool show_merge_diff = false;    // -m / --first-parent / --cc: patches for merges
    bool first_parent = false;
    bool graph = false;
    int order = 0;                   // 0 by date, 1 --topo-order, 2 --date-order, 3 --author-date-order
    bool show_signature = false;
    int context = 3;
    bool find_renames = true;
    bool full_index = false;
    bool binary = false;
    uint32_t ws = 0;                 // GIT_DIFF_IGNORE_WHITESPACE* flags
    std::vector<std::string> paths;  // repository-relative pathspecs
    bool reflog = false;             // -g
    bool show_source = false;        // --source: the ref each commit was reached from
    bool show_parents = false;       // --parents
    bool date_given = false;         // --date was on the command line
    bool pretty_given = false;       // --pretty, --format or --oneline
    // Notes shown under each commit (--notes, --no-notes, ...): which refs,
    // filled in by notes_display_setup once the options are read.
    bool show_notes = false, show_notes_given = false;
    int use_default_notes = -1;
    std::vector<std::string> extra_notes_refs, notes_refs;
};

struct Git {
    Cmd& c;
    git_repository* repo = nullptr;
    std::string cwd;        // virtual, after -C
    std::string workdir;    // virtual work tree, "" when bare
    std::string gitdir;     // virtual .git (a linked work tree's own .git/worktrees/<name>)
    std::string commondir;  // virtual .git that holds refs, objects and config
    std::string prefix;     // cwd within the work tree: "" or "sub/dir/"
    std::vector<std::string> overrides;   // -c name=value
    std::string git_dir_opt, work_tree_opt;
    std::exception_ptr pending;           // thrown in a libgit2 callback, rethrown after it
    bool color = false;
    bool deny_local = false;              // a submodule's clone: no local repositories (protocol.file.allow)

    explicit Git(Cmd& cmd);
    ~Git();
    Git(const Git&) = delete;
    Git& operator=(const Git&) = delete;

    // Messages, git's way. Return the exit code to use.
    int fatal(const std::string& msg, int code = 128);
    int error(const std::string& msg, int code = 1);
    void warning(const std::string& msg);
    void hint(const std::string& msg);
    int gfail(const std::string& what = "", int code = 128);   // fatal: <what>: <libgit2's error>
    std::string lasterr() const;
    void rethrow();

    // The repository. False (fatal printed) outside one.
    bool open(bool need_worktree = true);
    git_config* config();       // the repository's (with -c), or the global one
    G<git_config> cfg_snapshot();
    std::string cfg_str(const std::string& key, const std::string& def = "");
    bool cfg_bool(const std::string& key, bool def);
    int64_t cfg_int(const std::string& key, int64_t def);
    std::vector<std::string> cfg_multi(const std::string& key);   // every value of a multi-valued key

    // Paths.
    std::string gp(const std::string& vpath) const;      // as libgit2 is given it
    std::string vp(const std::string& gpath) const;      // as people see it
    std::string vtext(const std::string& s) const;       // every real path in a message, virtual
    // A path argument (relative to cwd) as a path in the repository ("" for
    // the top). False when it is outside the work tree (message printed).
    bool repo_path(const std::string& arg, std::string& out, bool quiet = false);
    // A repository path as shown to people in cwd ("../a.txt").
    std::string rel(const std::string& rpath) const;
    // Pathspecs from arguments (relative to cwd). "." in a subfolder is the subfolder.
    bool pathspecs(const std::vector<std::string>& args, Specs& out);
    std::string quote(const std::string& path) const;    // core.quotePath's quoting

    // Revisions.
    git_object* rev(const std::string& spec, git_object_t want = GIT_OBJECT_ANY);   // owned by caller; null: not found
    bool commit_of(const std::string& spec, G<git_commit>& out, bool print = true);
    std::string hex(const git_oid* id) const;
    std::string abbrev(const git_oid* id, int min_len = 7) const;
    bool head_commit(G<git_commit>& out);   // false on an unborn branch
    std::string head_name() const;          // "master", or "" when detached
    bool unborn() const;

    // Who: user.name/user.email and GIT_AUTHOR_* / GIT_COMMITTER_*. False
    // (git's message printed) when nobody is set.
    bool signature(bool committer, G<git_signature>& out, const std::string& override_author = "",
                   const std::string& override_date = "");

    // Work-tree writes: asks before_write for each file a checkout changes.
    void checkout_guard(git_checkout_options& o);
    std::vector<std::string> guard_paths;

    // Dates.
    std::string date(const git_time& t, const std::string& mode) const;

    // Diffs.
    git_diff* diff_trees(git_tree* a, git_tree* b, const LogOpts& lo, bool renames);
    void stats(git_diff* d, std::vector<FileStat>& out);
    std::string stat_text(const std::vector<FileStat>& fs, int width = 80) const;
    std::string shortstat_text(const std::vector<FileStat>& fs) const;
    std::string summary_text(const std::vector<FileStat>& fs) const;
    std::string patch_text(git_diff* d, const std::vector<UnmergedPath>* um = nullptr, const LogOpts* lo = nullptr);
    std::string name_status_text(const std::vector<FileStat>& fs, bool status) const;
    std::string numstat_text(const std::vector<FileStat>& fs) const;
    std::string raw_text(git_diff* d, int abbrev, const std::vector<UnmergedPath>* um = nullptr) const;
    // --stat, --shortstat, --name-only, ... or the patch, as asked.
    std::string diff_output(git_diff* d, const LogOpts& lo, const std::vector<UnmergedPath>* um = nullptr);
    void diff_options(git_diff_options& o, const LogOpts& lo) const;

    // Log formatting.
    std::string format_commit(git_commit* cm, const LogOpts& lo, const std::string& fmt);
    std::string pretty_commit(git_commit* cm, const LogOpts& lo);
    std::map<std::string, std::vector<std::string>> decorations(int full);
    std::map<std::string, std::vector<std::string>> decor_cache;
    // --raw of a diff into the work tree: git names the files there with
    // zeros (1 always; 2 unless the index has the same blob, in raw_index).
    int raw_worktree = 0;
    git_index* raw_index = nullptr;
    bool decor_loaded = false;
    // --decorate-refs, --decorate-refs-exclude and --clear-decorations.
    std::vector<std::string> decor_include, decor_exclude;
    bool decor_clear = false;
    std::string decoration(const git_oid* id, int full, bool paren = true, int use_color = -1);
    // For the commit being printed: its --source name and its parents.
    std::string cur_source;
    std::string format_die;   // a --pretty format git refuses: the fatal message
    std::vector<git_oid> cur_parents;
    // The reflog entry being printed (git log -g): %gd, %gD, %gs and who.
    std::string rl_sel, rl_full, rl_msg;
    const git_signature* rl_who = nullptr;
    // The notes refs git log has read: object (hex) -> note blob.
    std::map<std::string, std::map<std::string, git_oid>> notes_cache;

    // Status helpers.
    bool tracking(const std::string& branch, std::string& upstream, size_t& ahead, size_t& behind, bool& gone);
    std::string tracking_text(const std::string& branch, bool long_form);
    bool dirty_worktree();   // changes that a branch switch could lose

    // Commands.
    int run();
    int cmd_init(std::vector<std::string> a);
    int cmd_status(std::vector<std::string> a);
    int cmd_add(std::vector<std::string> a);
    int cmd_rm(std::vector<std::string> a);
    int cmd_mv(std::vector<std::string> a);
    int cmd_commit(std::vector<std::string> a);
    int cmd_rebase(std::vector<std::string> a);
    int cmd_log(std::vector<std::string> a, bool show);
    int cmd_diff(std::vector<std::string> a);
    int cmd_branch(std::vector<std::string> a);
    int cmd_checkout(std::vector<std::string> a, bool is_switch);
    int cmd_restore(std::vector<std::string> a);
    int cmd_reset(std::vector<std::string> a);
    int cmd_tag(std::vector<std::string> a);
    int cmd_config(std::vector<std::string> a);
    int cmd_rev_parse(std::vector<std::string> a);
    int cmd_ls_files(std::vector<std::string> a);
    int cmd_ls_tree(std::vector<std::string> a);
    int cmd_cat_file(std::vector<std::string> a);
    int cmd_stash(std::vector<std::string> a);
    int cmd_merge(std::vector<std::string> a);
    int cmd_clean(std::vector<std::string> a);
    int cmd_blame(std::vector<std::string> a);
    int cmd_pick(std::vector<std::string> a, bool revert);
    int cmd_describe(std::vector<std::string> a);
    int cmd_rev_list(std::vector<std::string> a);
    int cmd_reflog(std::vector<std::string> a);
    int cmd_show_ref(std::vector<std::string> a);
    int cmd_symbolic_ref(std::vector<std::string> a);
    int cmd_update_ref(std::vector<std::string> a);
    int cmd_hash_object(std::vector<std::string> a);
    int cmd_shortlog(std::vector<std::string> a);
    int cmd_apply(std::vector<std::string> a);
    int cmd_grep(std::vector<std::string> a);
    int cmd_count_objects(std::vector<std::string> a);
    int cmd_write_tree(std::vector<std::string> a);
    int cmd_commit_tree(std::vector<std::string> a);
    int cmd_merge_base(std::vector<std::string> a);
    int cmd_check_ignore(std::vector<std::string> a);
    int cmd_archive(std::vector<std::string> a);
    int cmd_submodule(std::vector<std::string> a);
    int cmd_format_patch(std::vector<std::string> a);
    int cmd_for_each_ref(std::vector<std::string> a);   // nxsh_git_refs.cpp
    int cmd_worktree(std::vector<std::string> a);
    int cmd_bisect(std::vector<std::string> a);       // nxsh_git_bisect.cpp
    int cmd_notes(std::vector<std::string> a);        // nxsh_git_notes.cpp
    int cmd_am(std::vector<std::string> a);           // nxsh_git_am.cpp
    // Housekeeping (nxsh_git_gc.cpp).
    int cmd_gc(std::vector<std::string> a);
    int cmd_prune(std::vector<std::string> a);
    int cmd_prune_packed(std::vector<std::string> a);
    int cmd_repack(std::vector<std::string> a);
    int cmd_pack_refs(std::vector<std::string> a);
    int cmd_fsck(std::vector<std::string> a);
    int cmd_maintenance(std::vector<std::string> a);
    int cmd_commit_graph(std::vector<std::string> a);
    // Other repositories (nxsh_git_remote.cpp).
    int cmd_clone(std::vector<std::string> a);
    int cmd_fetch(std::vector<std::string> a);
    int cmd_pull(std::vector<std::string> a);
    int cmd_push(std::vector<std::string> a);
    int cmd_remote(std::vector<std::string> a);
    int cmd_ls_remote(std::vector<std::string> a);
    // git pull's merge: the reflog action ("pull"), the message ("Merge
    // branch 'x' of <url>") and the name in conflict markers (the commit).
    std::string merge_action, merge_msg, merge_label;
    // A rebase's octopus merge: the original merge's author ("Name <email>", date).
    std::string merge_author, merge_author_date;

    // Shared by checkout and switch.
    struct SwitchOpts {
        std::string name;        // the branch, or the commit to detach at
        std::string typed;       // as the user wrote it (messages, reflog)
        std::string start;       // -b/-c: where the new branch starts ("" = HEAD)
        bool create = false, force_create = false, orphan = false;
        bool force = false, detach = false, force_detach = false, quiet = false, track = false;
        bool ignore_other = false;   // --ignore-other-worktrees
    };
    int switch_branch(const SwitchOpts& o);
    int finish_merge_state();   // removes MERGE_HEAD and friends
    std::string read_git_file(const std::string& name) const;   // .git/<name>, "" when missing
    bool write_git_file(const std::string& name, const std::string& data);
    void remove_git_file(const std::string& name);
};

// The files of the work tree holding vdir (a virtual path) that differ from
// HEAD, staged or not, and the untracked ones: for the explorer and the
// WebUI's Files tab (OpenCode's /file/status). Status 'A' (new or
// untracked), 'M' or 'D'; paths virtual. False outside a work tree.
struct WorkFile {
    std::string path;
    char status = 'M';
    size_t added = 0, removed = 0;
};
// Without lines, the added and removed counts stay 0 (faster on the console).
bool work_status(const std::string& vdir, std::vector<WorkFile>& out, std::string* workdir = nullptr, bool lines = true);

// Which of these paths (virtual, in one folder) the work tree's .gitignore
// rules leave out; all false outside a work tree.
std::vector<bool> ignored_paths(const std::vector<std::string>& vpaths);

// A submodule's change as git diff --submodule=log (fmt 1) or =diff (fmt 2)
// prints it; "" when the change isn't one between two submodule commits.
std::string submodule_diff_text(Git& g, const git_diff_delta* dl, const LogOpts& lo, bool color);

// Parses "-n5", "-n 5", "--max-count=5" and the like.
bool take_value(const std::vector<std::string>& a, size_t& i, const std::string& shortopt, const std::string& longopt,
                std::string& out);

}   // namespace oc::nxsh::git
