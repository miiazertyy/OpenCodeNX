// nxsh_git_merge.cpp — what git merge calls a merge ("Merge branches 'a'
// and 'b' into c", the title git fmt-merge-msg gives it) and git's octopus
// strategy: several branches merged into HEAD in one commit. They are taken
// one after another, each as a three-way merge of whole files (no renames);
// a file both sides changed is merged line by line, and only the last branch
// may leave conflicts to resolve. Behaviour and messages follow git 2.43's
// output; none of git's code is used.
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <random>
#include <set>
#include <string>
#include <vector>

#include "nxsh.hpp"
#include "nxsh_cmd.hpp"
#include "nxsh_git.hpp"
#include "nxsh_git_internal.hpp"
#include "util.hpp"
#include "vfs.hpp"

#pragma GCC diagnostic ignored "-Wmissing-field-initializers"

namespace oc::nxsh::git {

namespace {

bool starts(const std::string& s, const char* p) { return s.compare(0, strlen(p), p) == 0; }

// A path in one tree: its blob (or link, or submodule commit) and mode;
// mode 0 when the tree has no file there.
struct Ent {
    git_oid id{};
    uint32_t mode = 0;
    bool present() const { return mode != 0; }
};

bool same(const Ent& a, const Ent& b) { return a.mode == b.mode && (!a.mode || git_oid_equal(&a.id, &b.id)); }

Ent entry_in(git_tree* t, const std::string& path) {
    Ent e;
    G<git_tree_entry> te;
    if (!t || git_tree_entry_bypath(te.out(), t, path.c_str()) < 0) return e;
    if (git_tree_entry_type(te.get()) == GIT_OBJECT_TREE) return e;
    e.id = *git_tree_entry_id(te.get());
    e.mode = git_tree_entry_filemode(te.get());
    return e;
}

std::string mode_str(uint32_t m) {
    if (!m) return "";
    char b[16];
    snprintf(b, sizeof b, "%06o", (unsigned)m);
    return b;
}

// A tree: `base` with each path set to its entry, or taken out when absent.
bool write_tree(Git& g, git_tree* base, const std::vector<std::pair<std::string, Ent>>& set, git_oid& out) {
    G<git_index> idx;
    if (git_index_new(idx.out()) < 0) return false;
    if (base && git_index_read_tree(idx.get(), base) < 0) return false;
    // Removals first: a file can give way to a folder of the same name.
    for (auto& [p, e] : set)
        if (!e.present()) git_index_remove(idx.get(), p.c_str(), 0);
    for (auto& [p, e] : set) {
        if (!e.present()) continue;
        git_index_entry ie{};
        ie.path = p.c_str();
        ie.mode = e.mode;
        ie.id = e.id;
        if (git_index_add(idx.get(), &ie) < 0) return false;
    }
    return git_index_write_tree_to(&out, idx.get(), g.repo) == 0;
}

// git merge-base A B C ...: the best common ancestors of `one` and any of `others`.
std::vector<git_oid> bases_with(Git& g, const git_oid& one, const std::vector<git_oid>& others) {
    std::vector<git_oid> all;
    for (auto& o : others) {
        git_oidarray arr{};
        if (git_merge_bases(&arr, g.repo, &one, &o) < 0) continue;
        for (size_t i = 0; i < arr.count; i++) {
            bool dup = false;
            for (auto& x : all) dup = dup || git_oid_equal(&x, &arr.ids[i]);
            if (!dup) all.push_back(arr.ids[i]);
        }
        git_oidarray_dispose(&arr);
    }
    std::vector<git_oid> best;
    for (size_t i = 0; i < all.size(); i++) {
        bool below = false;
        for (size_t j = 0; j < all.size() && !below; j++)
            below = i != j && git_graph_descendant_of(g.repo, &all[j], &all[i]) == 1;
        if (!below) best.push_back(all[i]);
    }
    return best;
}

// The names git's line merge gives the two sides: its temporary files'.
std::string temp_name() {
    static const char cs[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789";
    static std::mt19937 rng((unsigned)time(nullptr) ^ (unsigned)(uintptr_t)&rng);
    std::string s = ".merge_file_";
    for (int i = 0; i < 6; i++) s += cs[rng() % 62];
    return s;
}

std::string hex_or_empty(Git& g, const Ent& e) { return e.present() ? g.hex(&e.id) : ""; }

}  // namespace

std::string merge_title(Git& g, const std::vector<std::string>& names) {
    // Where each name comes from: this repository's branches, remote-tracking
    // branches and tags are listed together; any other commit stands alone.
    struct Src {
        std::string own;   // a lone commit: "commit '<name>'"
        std::vector<std::string> branch, rbranch, tag;
    };
    std::vector<Src> srcs;
    auto local = [&]() -> Src& {
        for (auto& s : srcs)
            if (s.own.empty()) return s;
        srcs.push_back({});
        return srcs.back();
    };
    for (const std::string& n : names) {
        // <branch>~<n> and <branch>^...: "branch '<branch>' (early part)".
        size_t len = 0;
        bool early = false;
        while (len < n.size() && n[n.size() - 1 - len] == '^') len++;
        if (len) {
            early = true;
        } else if (size_t t = n.rfind('~'); t != std::string::npos) {
            bool digits = true, nonzero = false;
            for (size_t k = t + 1; k < n.size() && digits; k++) {
                digits = isdigit((unsigned char)n[k]) != 0;
                nonzero = nonzero || n[k] != '0';
            }
            if (digits) {
                len = n.size() - t;
                early = nonzero || len == 1;
            }
        }
        if (len && len < n.size()) {
            std::string br = n.substr(0, n.size() - len);
            G<git_reference> r;
            if (git_reference_lookup(r.out(), g.repo, ("refs/heads/" + br).c_str()) == 0) {
                local().branch.push_back("'" + br + "'" + (early ? " (early part)" : ""));
                continue;
            }
        }
        G<git_reference> ref;
        if (git_reference_dwim(ref.out(), g.repo, n.c_str()) == 0) {
            std::string rn = git_reference_name(ref.get());
            if (starts(rn, "refs/heads/")) {
                local().branch.push_back("'" + n + "'");
                continue;
            }
            if (starts(rn, "refs/tags/")) {
                local().tag.push_back("'" + n + "'");
                continue;
            }
            if (starts(rn, "refs/remotes/")) {
                local().rbranch.push_back("'" + n + "'");
                continue;
            }
        }
        std::string own = "commit '" + n + "'";
        bool seen = false;
        for (auto& s : srcs) seen = seen || s.own == own;
        if (!seen) srcs.push_back({own, {}, {}, {}});
    }
    auto joined = [](const char* one, const char* many, const std::vector<std::string>& v) -> std::string {
        if (v.size() == 1) return one + v[0];
        std::string o = many;
        for (size_t k = 0; k + 1 < v.size(); k++) o += (k ? ", " : "") + v[k];
        return o + " and " + v.back();
    };
    std::string t = "Merge ";
    for (size_t i = 0; i < srcs.size(); i++) {
        if (i) t += "; ";
        const Src& s = srcs[i];
        if (!s.own.empty()) {
            t += s.own;
            continue;
        }
        std::vector<std::string> parts;
        if (!s.branch.empty()) parts.push_back(joined("branch ", "branches ", s.branch));
        if (!s.rbranch.empty()) parts.push_back(joined("remote-tracking branch ", "remote-tracking branches ", s.rbranch));
        if (!s.tag.empty()) parts.push_back(joined("tag ", "tags ", s.tag));
        t += join(parts, ", ");
    }
    std::string cur = g.head_name();
    if (cur.empty()) cur = "HEAD";
    if (cur != "master" && cur != "main") t += " into " + cur;
    return t;
}

std::string squash_message(Git& g, const std::vector<git_oid>& heads) {
    std::vector<std::string> a = {"--no-decorate", "--no-color", "--pretty=medium", "--date=default", "^HEAD"};
    for (auto& id : heads) a.push_back(g.hex(&id));
    size_t o0 = g.c.out.size(), e0 = g.c.err.size();
    g.cmd_log(a, false);
    std::string log = g.c.out.substr(o0);
    g.c.out.resize(o0);
    g.c.err.resize(e0);
    return "Squashed commit of the following:\n\n" + log;
}

bool edit_merge_message(Git& g, std::string& msg) {
    g.write_git_file("MERGE_MSG", msg +
                                      "\n# Please enter a commit message to explain why this merge is necessary,\n"
                                      "# especially if it merges an updated upstream into a topic branch.\n#\n"
                                      "# Lines starting with '#' will be ignored, and an empty message aborts\n"
                                      "# the commit.\n");
    std::string edited;
    if (launch_editor(g, g.gitdir + "/MERGE_MSG") == 0) {
        edited = clean_message(g.read_git_file("MERGE_MSG"), true);
        if (edited.empty()) g.c.err += "error: Empty commit message.\n";
    }
    if (edited.empty()) {
        // The merge is left to commit, with the message as it was.
        g.c.err += "Not committing merge; use 'git commit' to complete the merge.\n";
        g.write_git_file("MERGE_MSG", msg);
        return false;
    }
    msg = edited;
    return true;
}

bool trivial_merge_tree(Git& g, git_tree* base, git_tree* ours, git_tree* theirs, git_oid& out) {
    std::set<std::string> paths;
    for (git_tree* side : {ours, theirs}) {
        G<git_diff> d;
        git_diff_options dop = GIT_DIFF_OPTIONS_INIT;
        if (git_diff_tree_to_tree(d.out(), g.repo, base, side, &dop) < 0) return false;
        for (size_t i = 0, n = git_diff_num_deltas(d.get()); i < n; i++) {
            const git_diff_delta* dd = git_diff_get_delta(d.get(), i);
            paths.insert(dd->old_file.path);
            paths.insert(dd->new_file.path);
        }
    }
    std::vector<std::pair<std::string, Ent>> set;
    for (auto& p : paths) {
        Ent b = entry_in(base, p), h = entry_in(ours, p), r = entry_in(theirs, p);
        if (same(h, r)) {
            if (!h.present()) return false;   // taken out on both sides
        } else if (same(b, h) && r.present()) {
            set.push_back({p, r});
        } else if (!same(b, r) || !h.present()) {
            return false;
        }
    }
    return write_tree(g, ours, set, out);
}

int octopus_merge(Git& g, const Octopus& o) {
    // git runs the strategy as a process of its own: what it prints goes out
    // as it comes, before what git merge itself says at the end.
    auto flush = [&]() {
        std::string e;
        e.swap(g.c.err);
        live_err(g.c, e);
    };
    auto failed = [&]() {
        g.c.err += "Merge with strategy octopus failed.\n";
        flush();
        return 2;
    };
    G<git_commit> head;
    if (!g.head_commit(head)) return g.fatal("Can merge only exactly one commit into empty head");
    const git_oid head_id = *git_commit_id(head.get());
    G<git_tree> head_tree;
    if (git_commit_tree(head_tree.out(), head.get()) < 0) return g.gfail();
    write_orig_head(g, &head_id);
    // The octopus merges over an index that is HEAD's: staged changes stop it.
    {
        G<git_index> idx;
        G<git_diff> d;
        git_diff_options dop = GIT_DIFF_OPTIONS_INIT;
        if (git_repository_index(idx.out(), g.repo) < 0 ||
            git_diff_tree_to_index(d.out(), g.repo, head_tree.get(), idx.get(), &dop) < 0)
            return g.gfail();
        if (size_t n = git_diff_num_deltas(d.get())) {
            std::set<std::string> ps;
            for (size_t i = 0; i < n; i++) ps.insert(git_diff_get_delta(d.get(), i)->new_file.path);
            g.c.out += "Error: Your local changes to the following files would be overwritten by merge\n";
            for (auto& p : ps) g.c.out += "    " + p + "\n";
            return failed();
        }
    }
    struct Conflict {
        std::string path;
        Ent base, ours, theirs;
        bool resolved = false;
        bool write = false;   // the work tree gets `text` (the line merge, markers and all)
        std::string text;
    };
    std::vector<git_oid> mrc{head_id};   // the commits merged so far
    G<git_tree> mrt;                     // and their merged tree
    git_tree_lookup(mrt.out(), g.repo, git_tree_id(head_tree.get()));
    bool non_ff = false, broken = false;
    std::set<std::string> touched;   // written in the work tree by an earlier step
    std::vector<Conflict> conflicts;
    std::vector<std::pair<std::string, Ent>> set;   // this step's results
    const std::string style = g.cfg_str("merge.conflictstyle", "merge");

    for (size_t k = 0; k < o.ids.size(); k++) {
        const git_oid& id = o.ids[k];
        const std::string& pretty = o.names[k];
        if (broken) {
            g.c.out += "Automated merge did not work.\nShould not be doing an octopus.\n";
            return failed();
        }
        std::vector<git_oid> common = bases_with(g, id, mrc);
        if (common.empty()) {
            g.c.err += "fatal: Unable to find common commit with " + pretty + "\n";
            return failed();
        }
        bool up = false;
        for (auto& c : common) up = up || git_oid_equal(&c, &id);
        if (up) {
            g.c.out += "Already up to date with " + pretty + "\n";
            continue;
        }
        G<git_commit> tc;
        G<git_tree> tt;
        if (git_commit_lookup(tc.out(), g.repo, &id) < 0 || git_commit_tree(tt.out(), tc.get()) < 0) return g.gfail();
        std::set<std::string> paths;   // where the result so far and this branch differ
        {
            G<git_diff> d;
            git_diff_options dop = GIT_DIFF_OPTIONS_INIT;
            if (git_diff_tree_to_tree(d.out(), g.repo, mrt.get(), tt.get(), &dop) < 0) return g.gfail();
            for (size_t i = 0, n = git_diff_num_deltas(d.get()); i < n; i++) {
                const git_diff_delta* dd = git_diff_get_delta(d.get(), i);
                paths.insert(dd->old_file.path);
                paths.insert(dd->new_file.path);
            }
        }
        set.clear();
        conflicts.clear();
        bool ff = !non_ff && common.size() == 1 && mrc.size() == 1 && git_oid_equal(&common[0], &mrc[0]);
        if (ff) {
            // The first branches may be ahead of HEAD: their tree, as it is.
            g.c.out += "Fast-forwarding to: " + pretty + "\n";
            for (auto& p : paths) set.push_back({p, entry_in(tt.get(), p)});
        } else {
            non_ff = true;
            g.c.out += "Trying simple merge with " + pretty + "\n";
            std::vector<G<git_tree>> bt(common.size());
            for (size_t b = 0; b < common.size(); b++) {
                G<git_commit> bc;
                if (git_commit_lookup(bc.out(), g.repo, &common[b]) < 0 || git_commit_tree(bt[b].out(), bc.get()) < 0)
                    return g.gfail();
            }
            // A side that left a file as it was takes the other side's.
            for (auto& p : paths) {
                Ent ours = entry_in(mrt.get(), p), theirs = entry_in(tt.get(), p);
                if (same(ours, theirs)) continue;
                bool base_ours = false, base_theirs = false;
                Ent stage1;
                for (auto& t : bt) {
                    Ent b = entry_in(t.get(), p);
                    if (!stage1.present()) stage1 = b;
                    base_ours = base_ours || same(b, ours);
                    base_theirs = base_theirs || same(b, theirs);
                }
                if (base_ours) set.push_back({p, theirs});
                else if (!base_theirs) conflicts.push_back({p, stage1, ours, theirs});
            }
        }
        // What this step writes must not lose local edits or untracked files.
        std::set<std::string> changing;
        for (auto& s : set) changing.insert(s.first);
        for (auto& c : conflicts) changing.insert(c.path);
        for (auto& p : changing) {
            if (touched.count(p)) continue;
            bool tracked = entry_in(mrt.get(), p).present();
            unsigned int st = 0;
            if (git_status_file(&st, g.repo, p.c_str()) < 0) continue;
            if (tracked && (st & (GIT_STATUS_WT_MODIFIED | GIT_STATUS_WT_TYPECHANGE))) {
                g.c.err += "error: Entry '" + p + "' not uptodate. Cannot merge.\n";
                return failed();
            }
            if (!tracked && (st & GIT_STATUS_WT_NEW)) {
                g.c.err += "error: Untracked working tree file '" + p + "' would be overwritten by merge.\n";
                return failed();
            }
        }
        if (!conflicts.empty()) {
            g.c.out += "Simple merge did not work, trying automatic merge.\n";
            bool bad = false;
            for (auto& c : conflicts) {
                const std::string& p = c.path;
                if (!c.ours.present() || !c.theirs.present()) {
                    // Taken out on one side, changed on the other.
                    g.c.err += "ERROR: " + p + ": Not handling case " + hex_or_empty(g, c.base) + " -> " +
                               hex_or_empty(g, c.ours) + " -> " + hex_or_empty(g, c.theirs) + "\n";
                    bad = true;
                    continue;
                }
                if (c.ours.mode == GIT_FILEMODE_LINK || c.theirs.mode == GIT_FILEMODE_LINK) {
                    g.c.err += "ERROR: " + p + ": Not merging symbolic link changes.\n";
                    bad = true;
                    continue;
                }
                if (c.ours.mode == GIT_FILEMODE_COMMIT || c.theirs.mode == GIT_FILEMODE_COMMIT) {
                    g.c.err += "ERROR: " + p + ": Not merging conflicting submodule changes.\n";
                    bad = true;
                    continue;
                }
                if (c.base.present()) g.c.out += "Auto-merging " + p + "\n";
                else g.c.out += "Added " + p + " in both, but differently.\n";
                G<git_blob> bb, ob, tb;
                git_merge_file_input in[3];
                const Ent* side[3] = {&c.base, &c.ours, &c.theirs};
                G<git_blob>* blob[3] = {&bb, &ob, &tb};
                for (int s = 0; s < 3; s++) {
                    git_merge_file_input_init(&in[s], GIT_MERGE_FILE_INPUT_VERSION);
                    in[s].path = p.c_str();
                    in[s].mode = side[s]->mode;
                    in[s].ptr = "";
                    in[s].size = 0;
                    if (side[s]->present() && git_blob_lookup(blob[s]->out(), g.repo, &side[s]->id) == 0) {
                        in[s].ptr = (const char*)git_blob_rawcontent(blob[s]->get());
                        in[s].size = (size_t)git_blob_rawsize(blob[s]->get());
                    }
                }
                std::string l0 = temp_name(), l1 = temp_name(), l2 = temp_name();
                git_merge_file_options mo = GIT_MERGE_FILE_OPTIONS_INIT;
                mo.ancestor_label = l0.c_str();
                mo.our_label = l1.c_str();
                mo.their_label = l2.c_str();
                mo.flags = GIT_MERGE_FILE_SIMPLIFY_ALNUM;
                if (style == "diff3") mo.flags |= GIT_MERGE_FILE_STYLE_DIFF3;
                else if (style == "zdiff3") mo.flags |= GIT_MERGE_FILE_STYLE_ZDIFF3;
                git_merge_file_result res{};
                int rc = git_merge_file(&res, &in[0], &in[1], &in[2], &mo);
                std::string why;
                if (rc < 0 || !res.automergeable || !c.base.present()) why = "content conflict";
                if (c.ours.mode != c.theirs.mode)
                    why += (why.empty() ? "" : ", ") + std::string("permissions conflict: ") + mode_str(c.base.mode) + "->" +
                           mode_str(c.ours.mode) + "," + mode_str(c.theirs.mode);
                if (why.empty()) {
                    Ent m;
                    m.mode = c.ours.mode;
                    if (git_blob_create_from_buffer(&m.id, g.repo, res.ptr ? res.ptr : "", res.len) < 0) {
                        git_merge_file_result_free(&res);
                        return g.gfail();
                    }
                    set.push_back({p, m});
                    c.resolved = true;
                } else {
                    g.c.err += "ERROR: " + why + " in " + p + "\n";
                    if (rc == 0 && res.ptr) {
                        c.write = true;
                        c.text.assign(res.ptr, res.len);
                    }
                    bad = true;
                }
                git_merge_file_result_free(&res);
            }
            if (bad) {
                g.c.err += "fatal: merge program failed\n";
                broken = true;
            }
        }
        flush();
        for (auto& s : set) touched.insert(s.first);
        for (auto& c : conflicts) touched.insert(c.path);
        if (ff) mrc.assign(1, id);
        else mrc.push_back(id);
        if (!broken) {
            git_oid nt;
            G<git_tree> n;
            if (!write_tree(g, mrt.get(), set, nt) || git_tree_lookup(n.out(), g.repo, &nt) < 0) return g.gfail();
            mrt = std::move(n);
        }
    }

    // The work tree and index: the merged tree, or with conflicts our side of
    // each conflicted file until the stages go in.
    G<git_tree> wtree;
    if (broken) {
        git_oid wt;
        if (!write_tree(g, mrt.get(), set, wt) || git_tree_lookup(wtree.out(), g.repo, &wt) < 0) return g.gfail();
    } else {
        git_tree_lookup(wtree.out(), g.repo, git_tree_id(mrt.get()));
    }
    if (!checkout_to(g, (git_object*)wtree.get(), false, "merge")) return failed();
    std::string heads_file;
    for (auto& id : o.ids) heads_file += g.hex(&id) + "\n";
    if (broken) {
        G<git_index> idx;
        if (git_repository_index(idx.out(), g.repo) < 0) return g.gfail();
        std::string list;
        for (auto& c : conflicts) {
            if (c.resolved) continue;
            git_index_entry e[3];
            const Ent* side[3] = {&c.base, &c.ours, &c.theirs};
            for (int s = 0; s < 3; s++) {
                memset(&e[s], 0, sizeof e[s]);
                e[s].path = c.path.c_str();
                e[s].mode = side[s]->mode;
                e[s].id = side[s]->id;
            }
            if (git_index_conflict_add(idx.get(), c.base.present() ? &e[0] : nullptr, c.ours.present() ? &e[1] : nullptr,
                                       c.theirs.present() ? &e[2] : nullptr) < 0)
                return g.gfail();
            if (c.write) {
                std::string v = g.workdir == "/" ? "/" + c.path : g.workdir + "/" + c.path;
                g.c.before_write(v);
                vfs::mkdirs(vfs::dirname(v));
                if (!vfs::write_file(v, c.text)) return g.error("unable to write file " + c.path);
            }
            list += "#\t" + c.path + "\n";
        }
        g.c.before_write(g.gitdir + "/index");
        if (git_index_write(idx.get()) < 0) return g.gfail();
        if (o.squash) {
            // A squash keeps no merge state: just the commits' log and the conflicts.
            g.write_git_file("SQUASH_MSG", squash_message(g, o.ids));
            g.c.out += "Squash commit -- not updating HEAD\n";
            g.write_git_file("MERGE_MSG", "\n# Conflicts:\n" + list);
        } else {
            g.write_git_file("MERGE_HEAD", heads_file);
            g.write_git_file("MERGE_MODE", o.no_ff ? "no-ff" : "");
            g.write_git_file("MERGE_MSG", o.msg + "\n# Conflicts:\n" + list);
        }
        g.c.out += "Automatic merge failed; fix conflicts and then commit the result.\n";
        return 1;
    }
    if (o.squash) {
        g.write_git_file("SQUASH_MSG", squash_message(g, o.ids));
        g.c.out += "Squash commit -- not updating HEAD\n";
        g.c.err += "Automatic merge went well; stopped before committing as requested\n";
        return 0;
    }
    if (o.no_commit) {
        g.write_git_file("MERGE_HEAD", heads_file);
        g.write_git_file("MERGE_MODE", o.no_ff ? "no-ff" : "");
        g.write_git_file("MERGE_MSG", o.msg);
        g.c.err += "Automatic merge went well; stopped before committing as requested\n";
        return 0;
    }
    std::string msg = clean_message(o.msg, false);
    if (o.edit) {
        msg = o.msg;
        if (!edit_merge_message(g, msg)) {
            g.write_git_file("MERGE_HEAD", heads_file);
            g.write_git_file("MERGE_MODE", o.no_ff ? "no-ff" : "");
            return 1;
        }
    }
    G<git_signature> au, cm;
    if (!g.signature(false, au, g.merge_author, g.merge_author_date) || !g.signature(true, cm)) return 128;
    std::vector<G<git_commit>> owned;
    std::vector<const git_commit*> parents;
    if (o.head_parent) parents.push_back(head.get());
    for (auto& id : o.ids) {
        G<git_commit> p;
        if (git_commit_lookup(p.out(), g.repo, &id) < 0) return g.gfail();
        parents.push_back(p.get());
        owned.push_back(std::move(p));
    }
    git_oid nid;
    if (git_commit_create(&nid, g.repo, nullptr, au.get(), cm.get(), nullptr, msg.c_str(), mrt.get(), parents.size(),
                          parents.data()) < 0)
        return g.gfail();
    if (!move_head(g, &nid, o.action + ": Merge made by the 'octopus' strategy.")) return g.gfail();
    g.finish_merge_state();
    if (!o.quiet) g.c.out += "Merge made by the 'octopus' strategy.\n";
    if (!o.quiet && o.stat) {
        LogOpts lo;
        G<git_diff> d(g.diff_trees(head_tree.get(), mrt.get(), lo, true));
        if (d) {
            std::vector<FileStat> fs;
            g.stats(d.get(), fs);
            if (!fs.empty()) g.c.out += g.stat_text(fs) + g.summary_text(fs);
        }
    }
    return 0;
}

}  // namespace oc::nxsh::git
