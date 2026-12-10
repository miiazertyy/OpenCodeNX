// nxsh_git_submodule.cpp — git submodule as git 2.43 runs it: add, status,
// init, update (checkout, rebase, merge, --remote, --recursive), deinit,
// sync, foreach, set-url, set-branch, absorbgitdirs and summary, with git's
// messages and the order git prints them in (its stdout is flushed when it
// starts a child process; its stderr goes out at once). Submodules keep
// their repositories in .git/modules/<name>, with a .git file in the work
// tree. Behaviour follows git's documentation and output; none of git's
// code is used.
#include <algorithm>
#include <cstring>
#include <functional>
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

// libgit2's own (not in its public headers): drops a whole config section.
extern "C" int git_config_rename_section(git_repository* repo, const char* old_name, const char* new_name);

namespace oc::nxsh::git {

namespace {

bool starts(const std::string& s, const char* p) { return s.compare(0, strlen(p), p) == 0; }

const char kUsage[] =
    "usage: git submodule [--quiet] [--cached]\n"
    "   or: git submodule [--quiet] add [-b <branch>] [-f|--force] [--name <name>] [--reference <repository>] [--] "
    "<repository> [<path>]\n"
    "   or: git submodule [--quiet] status [--cached] [--recursive] [--] [<path>...]\n"
    "   or: git submodule [--quiet] init [--] [<path>...]\n"
    "   or: git submodule [--quiet] deinit [-f|--force] (--all| [--] <path>...)\n"
    "   or: git submodule [--quiet] update [--init [--filter=<filter-spec>]] [--remote] [-N|--no-fetch] [-f|--force] "
    "[--checkout|--merge|--rebase] [--[no-]recommend-shallow] [--reference <repository>] [--recursive] "
    "[--[no-]single-branch] [--] [<path>...]\n"
    "   or: git submodule [--quiet] set-branch (--default|--branch <branch>) [--] <path>\n"
    "   or: git submodule [--quiet] set-url [--] <path> <newurl>\n"
    "   or: git submodule [--quiet] summary [--cached|--files] [--summary-limit <n>] [commit] [--] [<path>...]\n"
    "   or: git submodule [--quiet] foreach [--recursive] <command>\n"
    "   or: git submodule [--quiet] sync [--recursive] [--] [<path>...]\n"
    "   or: git submodule [--quiet] absorbgitdirs [--] [<path>...]\n";

const char kDeinitUsage[] =
    "usage: git submodule deinit [--quiet] [-f | --force] [--all | [--] [<path>...]]\n"
    "\n"
    "    -q, --[no-]quiet      suppress submodule status output\n"
    "    -f, --[no-]force      remove submodule working trees even if they contain local changes\n"
    "    --[no-]all            unregister all submodules\n"
    "\n";

const char kSetUrlUsage[] =
    "usage: git submodule set-url [--quiet] <path> <newurl>\n"
    "\n"
    "    -q, --[no-]quiet      suppress output for setting url of a submodule\n"
    "\n";

// ── git's stdio, as a process has it ──
// stdout is c.out, which goes out when git would flush it (before a child
// process starts, and at the end); stderr is written at once.

void err_now(Git& g, const std::string& s) {
    std::string keep;
    keep.swap(g.c.out);
    if (!g.c.err.empty()) {
        live_err(g.c, g.c.err);
        g.c.err.clear();
    }
    if (!s.empty()) live_err(g.c, s);
    g.c.out.swap(keep);
}
void sync_err(Git& g) { err_now(g, ""); }
int die(Git& g, const std::string& msg, int code = 128) {
    err_now(g, "fatal: " + msg + "\n");
    return code;
}
// A child process starts: what stdout holds goes out first.
void child(Git& g) {
    sync_err(g);
    live_out(g.c);
}

// What a nested command prints to stdout, kept apart (its stderr dropped).
std::string capture(Git& g, const std::function<int()>& f, int* rc) {
    std::string so, se;
    so.swap(g.c.out);
    se.swap(g.c.err);
    int r = f();
    std::string got;
    got.swap(g.c.out);
    g.c.out.swap(so);
    g.c.err.swap(se);
    if (rc) *rc = r;
    return got;
}

std::string hexof(const git_oid& id) {
    char b[GIT_OID_HEXSZ + 1];
    git_oid_tostr(b, sizeof b, &id);
    return b;
}

// ── .gitmodules ──

struct ConfEntry {
    std::string section, sub, key, value;
};

// git's config syntax: [section "sub"], key = value, quotes, escapes,
// comments, continued lines.
void parse_conf(const std::string& t, std::vector<ConfEntry>& out) {
    size_t i = 0, n = t.size();
    std::string section, sub;
    auto blank = [&]() {
        while (i < n && (t[i] == ' ' || t[i] == '\t' || t[i] == '\r')) i++;
    };
    while (i < n) {
        blank();
        if (i >= n) break;
        char ch = t[i];
        if (ch == '\n') {
            i++;
            continue;
        }
        if (ch == '#' || ch == ';') {
            while (i < n && t[i] != '\n') i++;
            continue;
        }
        if (ch == '[') {
            i++;
            section.clear();
            sub.clear();
            while (i < n && (isalnum((unsigned char)t[i]) || t[i] == '-' || t[i] == '.'))
                section += (char)tolower((unsigned char)t[i++]);
            blank();
            if (i < n && t[i] == '"') {
                i++;
                while (i < n && t[i] != '"' && t[i] != '\n') {
                    if (t[i] == '\\' && i + 1 < n) i++;
                    sub += t[i++];
                }
                if (i < n && t[i] == '"') i++;
            } else if (size_t dot = section.find('.'); dot != std::string::npos) {
                sub = section.substr(dot + 1);
                section.resize(dot);
            }
            while (i < n && t[i] != ']' && t[i] != '\n') i++;
            if (i < n && t[i] == ']') i++;
            continue;
        }
        std::string key;
        while (i < n && (isalnum((unsigned char)t[i]) || t[i] == '-')) key += (char)tolower((unsigned char)t[i++]);
        if (key.empty()) {
            while (i < n && t[i] != '\n') i++;
            continue;
        }
        blank();
        std::string val;
        if (i < n && t[i] == '=') {
            i++;
            blank();
            bool q = false;
            std::string ws;
            while (i < n && t[i] != '\n') {
                char c2 = t[i];
                if (c2 == '\r') {
                    i++;
                    continue;
                }
                if (!q && (c2 == '#' || c2 == ';')) {
                    while (i < n && t[i] != '\n') i++;
                    break;
                }
                if (c2 == '"') {
                    q = !q;
                    val += ws;
                    ws.clear();
                    i++;
                    continue;
                }
                if (c2 == '\\' && i + 1 < n) {
                    char e = t[i + 1];
                    i += 2;
                    if (e == '\n') continue;
                    val += ws;
                    ws.clear();
                    val += e == 'n' ? '\n' : e == 't' ? '\t' : e == 'b' ? '\b' : e;
                    continue;
                }
                if (!q && (c2 == ' ' || c2 == '\t')) {
                    ws += c2;
                    i++;
                    continue;
                }
                val += ws;
                ws.clear();
                val += c2;
                i++;
            }
        } else {
            val = "true";
        }
        out.push_back({section, sub, key, val});
    }
}

struct Module {
    std::string name, path, url, branch, update, ignore;
    bool has_url = false, has_branch = false;
};

std::string blob_text(Git& g, const git_oid& id) {
    G<git_blob> b;
    if (git_blob_lookup(b.out(), g.repo, &id) < 0) return "";
    return std::string((const char*)git_blob_rawcontent(b.get()), (size_t)git_blob_rawsize(b.get()));
}

// .gitmodules from the work tree, else the index, else HEAD (as git reads it).
std::string gitmodules_text(Git& g) {
    std::string t, f = vfs::join(g.workdir, ".gitmodules");
    if (vfs::is_file(f)) {
        vfs::read_file(f, t);
        return t;
    }
    G<git_index> idx;
    if (git_repository_index(idx.out(), g.repo) == 0)
        if (const git_index_entry* e = git_index_get_bypath(idx.get(), ".gitmodules", 0)) return blob_text(g, e->id);
    G<git_commit> h;
    G<git_tree> tr;
    G<git_tree_entry> te;
    if (g.head_commit(h) && git_commit_tree(tr.out(), h.get()) == 0 &&
        git_tree_entry_bypath(te.out(), tr.get(), ".gitmodules") == 0)
        return blob_text(g, *git_tree_entry_id(te.get()));
    return "";
}

bool valid_name(const std::string& name) {
    if (name.empty()) return false;
    for (size_t p = 0;;) {
        size_t q = name.find('/', p);
        std::string part = name.substr(p, q == std::string::npos ? std::string::npos : q - p);
        if (part == "..") return false;
        if (q == std::string::npos) break;
        p = q + 1;
    }
    return true;
}

std::vector<Module> read_modules(Git& g) {
    std::vector<ConfEntry> es;
    parse_conf(gitmodules_text(g), es);
    std::vector<Module> mods;
    for (auto& e : es) {
        if (e.section != "submodule" || e.sub.empty() || !valid_name(e.sub)) continue;
        Module* m = nullptr;
        for (auto& x : mods)
            if (x.name == e.sub) m = &x;
        if (!m) {
            mods.push_back(Module());
            m = &mods.back();
            m->name = e.sub;
        }
        if (e.key == "path") m->path = e.value;
        else if (e.key == "url") m->url = e.value, m->has_url = true;
        else if (e.key == "branch") m->branch = e.value, m->has_branch = true;
        else if (e.key == "update") m->update = e.value;
        else if (e.key == "ignore") m->ignore = e.value;
    }
    return mods;
}

// ── one superproject ──

struct Sup {
    Git& g;
    bool quiet = false;
    std::string super_prefix;   // "lib/sub/" when run for a submodule's submodules
    std::vector<Module> mods;

    explicit Sup(Git& gg) : g(gg) {}
    void load() { mods = read_modules(g); }
    const Module* by_path(const std::string& p) const {
        for (auto& m : mods)
            if (m.path == p) return &m;
        return nullptr;
    }
    const Module* by_name(const std::string& n) const {
        for (auto& m : mods)
            if (m.name == n) return &m;
        return nullptr;
    }
    // A path as git shows it here: under super_prefix, or relative to cwd.
    std::string display(const std::string& path) const {
        if (!super_prefix.empty()) return super_prefix + path;
        return g.rel(path);
    }
    std::string wt(const std::string& path) const { return vfs::join(g.workdir, path); }
    std::string moddir(const std::string& name) const { return g.gitdir + "/modules/" + name; }
};

G<git_config> local_config(Git& g) {
    G<git_config> all, loc;
    if (git_repository_config(all.out(), g.repo) == 0) git_config_open_level(loc.out(), all.get(), GIT_CONFIG_LEVEL_LOCAL);
    return loc;
}

bool cfg_has(Git& g, const std::string& key) {
    G<git_config> snap = g.cfg_snapshot();
    git_config_entry* e = nullptr;
    if (!snap || git_config_get_entry(&e, snap.get(), key.c_str()) < 0) return false;
    git_config_entry_free(e);
    return true;
}

bool set_cfg(Git& g, const std::string& key, const std::string& value) {
    g.c.before_write(g.commondir + "/config");
    G<git_config> cfg = local_config(g);
    return cfg && git_config_set_string(cfg.get(), key.c_str(), value.c_str()) == 0;
}

// Pathspec matching for one argument (relative to the top).
bool spec_match(const std::string& spec, const std::string& path) {
    G<git_pathspec> ps;
    char* p = const_cast<char*>(spec.c_str());
    git_strarray arr{&p, 1};
    if (git_pathspec_new(ps.out(), &arr) < 0) return false;
    return git_pathspec_matches_path(ps.get(), 0, path.c_str()) == 1;
}

bool is_active(Git& g, const Module* m, const std::string& path) {
    if (!m) return false;
    std::string key = "submodule." + m->name + ".active";
    if (cfg_has(g, key)) return g.cfg_bool(key, false);
    std::vector<std::string> act = g.cfg_multi("submodule.active");
    if (!act.empty()) {
        for (auto& a : act)
            if (spec_match(a, path)) return true;
        return false;
    }
    return cfg_has(g, "submodule." + m->name + ".url");
}

// The submodule's own repository, when it has one checked out at path.
bool open_sub(Sup& s, const std::string& path, G<git_repository>& out) {
    std::string v = s.wt(path);
    if (!vfs::exists(vfs::join(v, ".git"))) return false;
    if (git_repository_open_ext(out.out(), s.g.gp(v).c_str(), GIT_REPOSITORY_OPEN_NO_SEARCH, nullptr) < 0) return false;
    const char* w = git_repository_workdir(out.get());
    return w != nullptr;
}

struct Item {
    std::string path;
    git_oid id{};
    int stage = 0;
};

// The submodules (gitlinks in the index) the pathspecs pick; false with
// git's error when one of them matches nothing in the index.
bool module_list(Sup& s, const std::vector<std::string>& args, std::vector<Item>& out) {
    Git& g = s.g;
    G<git_index> idx;
    if (git_repository_index(idx.out(), g.repo) < 0) {
        g.gfail();
        sync_err(g);
        return false;
    }
    Specs sp;
    if (!g.pathspecs(args, sp)) {
        sync_err(g);
        return false;
    }
    std::vector<bool> hit(sp.v.size(), false);
    size_t n = git_index_entrycount(idx.get());
    for (size_t i = 0; i < n; i++) {
        const git_index_entry* e = git_index_get_byindex(idx.get(), i);
        bool m = sp.v.empty();
        for (size_t k = 0; k < sp.v.size(); k++)
            if (spec_match(sp.v[k], e->path)) m = hit[k] = true;
        if (!m || (e->mode & 0170000) != 0160000) continue;
        if (!out.empty() && out.back().path == e->path) continue;
        Item it;
        it.path = e->path;
        it.id = e->id;
        it.stage = GIT_INDEX_ENTRY_STAGE(e);
        out.push_back(it);
    }
    bool ok = true;
    for (size_t k = 0; k < sp.v.size(); k++)
        if (!hit[k]) {
            err_now(g, "error: pathspec '" + (k < args.size() ? args[k] : sp.v[k]) +
                           "' did not match any file(s) known to git\n");
            ok = false;
        }
    return ok;
}

// ── URLs ──

bool local_not_ssh(const std::string& u) {
    size_t colon = u.find(':'), slash = u.find('/');
    return colon == std::string::npos || (slash != std::string::npos && slash < colon);
}

// "../x" or "./x" taken from the superproject's remote URL, as git does it:
// each "../" drops a component of the remote ("host:path" loses its path).
bool join_url(Git& g, std::string remote, std::string url, std::string& out) {
    if (!remote.empty() && remote.back() == '/') remote.pop_back();
    bool rel = local_not_ssh(remote) && !(remote.size() && remote[0] == '/');
    if (rel && !starts(remote, "./") && !starts(remote, "../")) remote = "./" + remote;
    char sep = '/';
    for (;;) {
        if (starts(url, "../")) {
            url.erase(0, 3);
            size_t sl = remote.rfind('/');
            if (sl != std::string::npos) {
                remote.resize(sl);
                sep = '/';
            } else if (size_t co = remote.rfind(':'); co != std::string::npos) {
                remote.resize(co);
                sep = ':';
            } else if (rel || remote == ".") {
                die(g, "cannot strip one component off url '" + remote + "'");
                return false;
            } else {
                remote = ".";
            }
        } else if (starts(url, "./")) {
            url.erase(0, 2);
        } else {
            break;
        }
    }
    out = remote + sep + url;
    if (!url.empty() && url.back() == '/') out.pop_back();
    if (starts(out, "./")) out.erase(0, 2);
    return true;
}

// The superproject's remote: its branch's remote, else origin. Without a
// URL there, git takes the superproject itself as the upstream.
std::string super_url(Sup& s, bool warn) {
    Git& g = s.g;
    std::string remote = "origin", b = g.head_name();
    if (!b.empty()) {
        std::string r = g.cfg_str("branch." + b + ".remote");
        if (!r.empty()) remote = r;
    }
    std::string u = g.cfg_str("remote." + remote + ".url");
    if (!u.empty()) return u;
    if (warn)
        err_now(g, "warning: could not look up configuration 'remote." + remote +
                       ".url'. Assuming this repository is its own authoritative upstream.\n");
    return g.workdir;
}

bool resolve_url(Sup& s, const std::string& url, bool warn, std::string& out) {
    if (!starts(url, "./") && !starts(url, "../")) {
        out = url;
        return true;
    }
    return join_url(s.g, super_url(s, warn), url, out);
}

bool file_allowed(Git& g) {
    std::string v = g.cfg_str("protocol.file.allow");
    if (v.empty()) v = g.cfg_str("protocol.allow");
    return v == "always";
}

// ── the submodule's repository ──

bool is_git_dir(Git& g, const std::string& v) {
    if (!vfs::is_dir(v) || !vfs::exists(v + "/HEAD")) return false;
    G<git_repository> r;
    return git_repository_open_ext(r.out(), g.gp(v).c_str(), GIT_REPOSITORY_OPEN_NO_SEARCH | GIT_REPOSITORY_OPEN_NO_DOTGIT,
                                   nullptr) == 0;
}

// "../.." from a folder back to the top of the virtual file system's path.
std::string relative_to(const std::string& from_dir, const std::string& to) {
    std::vector<std::string> a = split(from_dir, '/'), b = split(to, '/');
    a.erase(std::remove(a.begin(), a.end(), ""), a.end());
    b.erase(std::remove(b.begin(), b.end(), ""), b.end());
    size_t k = 0;
    while (k < a.size() && k < b.size() && a[k] == b[k]) k++;
    std::string r;
    for (size_t i = k; i < a.size(); i++) r += "../";
    for (size_t i = k; i < b.size(); i++) r += b[i] + (i + 1 < b.size() ? "/" : "");
    if (r.empty()) return ".";
    if (r.back() == '/') r.pop_back();
    return r;
}

// The work tree's .git file names the repository, and the repository's
// core.worktree names the work tree, both relative.
bool connect_dirs(Git& g, const std::string& wt, const std::string& gd) {
    g.c.before_write(wt + "/.git");
    g.c.before_write(gd + "/config");
    if (!vfs::is_dir(wt)) vfs::mkdirs(wt);
    if (!vfs::write_file(wt + "/.git", "gitdir: " + relative_to(wt, gd) + "\n")) return false;
    G<git_config> cfg;
    if (git_config_open_ondisk(cfg.out(), g.gp(gd + "/config").c_str()) < 0) return false;
    return git_config_set_string(cfg.get(), "core.worktree", relative_to(gd, wt).c_str()) == 0;
}

// Moves a .git folder in the submodule's work tree to .git/modules/<name>.
bool absorb(Sup& s, const Module& m, const std::string& path) {
    Git& g = s.g;
    std::string wt = s.wt(path), from = wt + "/.git", to = s.moddir(m.name);
    if (vfs::exists(to)) {
        die(g, "could not create directory '" + to + "'");
        return false;
    }
    g.c.before_write(from);
    g.c.before_write(to);
    vfs::mkdirs(vfs::dirname(to));
    if (!vfs::rename(from, to)) {
        die(g, "could not migrate git directory from '" + from + "' to '" + to + "'");
        return false;
    }
    return connect_dirs(g, wt, to);
}

// ── submodule status ──

std::string contains_name(Git& sg, const git_oid& id) {
    // git describe --contains: the nearest tag that has the commit in its
    // first-parent history, as "tag~N".
    G<git_reference_iterator> it;
    if (git_reference_iterator_glob_new(it.out(), sg.repo, "refs/tags/*") < 0) return "";
    std::string best;
    size_t best_n = (size_t)-1;
    git_reference* r = nullptr;
    while (git_reference_next(&r, it.get()) == 0) {
        G<git_reference> ref(r);
        G<git_object> o;
        if (git_reference_peel(o.out(), ref.get(), GIT_OBJECT_COMMIT) < 0) continue;
        G<git_commit> c((git_commit*)o.release());
        for (size_t n = 0; c && n < 100000 && n <= best_n; n++) {
            if (git_oid_equal(git_commit_id(c.get()), &id)) {
                std::string name = git_reference_shorthand(ref.get());
                if (n < best_n || (n == best_n && name < best)) best_n = n, best = name;
                break;
            }
            G<git_commit> p;
            if (git_commit_parentcount(c.get()) == 0 || git_commit_parent(p.out(), c.get(), 0) < 0) break;
            c = std::move(p);
        }
    }
    if (best.empty()) return "";
    return best_n ? best + "~" + std::to_string(best_n) : best + "^0";
}

// What git status shows after the commit: git describe, then --tags, then
// --contains, then --all --always, the first that works.
std::string rev_name(Sup& s, const std::string& path, const git_oid& id) {
    Git sg(s.g.c);
    sg.cwd = s.wt(path);
    sg.overrides = s.g.overrides;
    child(s.g);
    std::string hx = hexof(id);
    const std::vector<std::vector<std::string>> tries = {{}, {"--tags"}, {"--contains"}, {"--all", "--always"}};
    for (auto& t : tries) {
        if (t.size() == 1 && t[0] == "--contains") {
            if (!sg.repo && !capture(sg, [&]() { return sg.open(false) ? 0 : 1; }, nullptr).empty()) {}
            if (sg.repo) {
                std::string nm = contains_name(sg, id);
                if (!nm.empty()) return nm;
            }
            continue;
        }
        std::vector<std::string> a = t;
        a.push_back(hx);
        int rc = 1;
        std::string o = capture(sg, [&]() { return sg.cmd_describe(a); }, &rc);
        while (!o.empty() && o.back() == '\n') o.pop_back();
        if (rc == 0 && !o.empty()) return o;
    }
    return "";
}

void print_status(Sup& s, char state, const std::string& path, const git_oid& id, const std::string& dp) {
    if (s.quiet) return;
    std::string line = std::string(1, state) + hexof(id) + " " + dp;
    if (state == ' ' || state == '+') {
        std::string nm = rev_name(s, path, id);
        if (!nm.empty()) line += " (" + nm + ")";
    }
    s.g.c.out += line + "\n";
}

int run_in(Sup& s, const std::string& path, const std::string& dp, const std::vector<std::string>& args);
int submodule_main(Sup& s, std::vector<std::string> a);

int do_status(Sup& s, bool cached, bool recursive, const std::vector<std::string>& paths) {
    std::vector<Item> list;
    if (!module_list(s, paths, list)) return 1;
    for (auto& it : list) {
        const Module* m = s.by_path(it.path);
        if (!m) return die(s.g, "no submodule mapping found in .gitmodules for path '" + it.path + "'");
        std::string dp = s.display(it.path);
        if (it.stage) {
            git_oid z{};
            print_status(s, 'U', it.path, z, dp);
            continue;
        }
        G<git_repository> r;
        if (!is_active(s.g, m, it.path) || !open_sub(s, it.path, r)) {
            print_status(s, '-', it.path, it.id, dp);
            continue;
        }
        git_oid head;
        bool hh = git_reference_name_to_id(&head, r.get(), "HEAD") == 0;
        if (hh && git_oid_equal(&head, &it.id)) {
            print_status(s, ' ', it.path, it.id, dp);
        } else if (!cached) {
            if (!hh) return die(s.g, "could not resolve HEAD ref inside the submodule '" + it.path + "'");
            print_status(s, '+', it.path, head, dp);
        } else {
            print_status(s, '+', it.path, it.id, dp);
        }
        if (recursive) {
            std::vector<std::string> a = {"status", "--recursive"};
            if (cached) a.push_back("--cached");
            if (s.quiet) a.insert(a.begin(), "--quiet");
            int rc = run_in(s, it.path, dp, a);
            if (rc) return die(s.g, "failed to recurse into submodule '" + it.path + "'");
        }
    }
    return 0;
}

// ── submodule init ──

int init_one(Sup& s, const std::string& path) {
    Git& g = s.g;
    const Module* m = s.by_path(path);
    std::string dp = s.display(path);
    if (!m) return die(g, "No url found for submodule path '" + dp + "' in .gitmodules");
    if (!is_active(g, m, path)) set_cfg(g, "submodule." + m->name + ".active", "true");
    std::string key = "submodule." + m->name + ".url";
    if (!cfg_has(g, key)) {
        if (!m->has_url) return die(g, "No url found for submodule path '" + dp + "' in .gitmodules");
        std::string url;
        if (!resolve_url(s, m->url, true, url)) return 128;
        if (!set_cfg(g, key, url)) return die(g, "Failed to register url for submodule path '" + dp + "'");
        if (!s.quiet) err_now(g, "Submodule '" + m->name + "' (" + url + ") registered for path '" + dp + "'\n");
    }
    std::string ukey = "submodule." + m->name + ".update";
    if (!cfg_has(g, ukey) && !m->update.empty()) {
        std::string u = m->update;
        if (u[0] == '!') {
            err_now(g, "warning: command update mode suggested for submodule '" + m->name + "'\n");
            u = "none";
        }
        if (u == "checkout" || u == "rebase" || u == "merge" || u == "none")
            if (!set_cfg(g, ukey, u)) return die(g, "Failed to register update mode for submodule path '" + dp + "'");
    }
    return 0;
}

int do_init(Sup& s, const std::vector<std::string>& paths) {
    std::vector<Item> list;
    if (!module_list(s, paths, list)) return 1;
    bool only_active = paths.empty() && !s.g.cfg_multi("submodule.active").empty();
    for (auto& it : list) {
        if (only_active && !is_active(s.g, s.by_path(it.path), it.path)) continue;
        int rc = init_one(s, it.path);
        if (rc) return rc;
    }
    return 0;
}

// ── submodule update ──

enum Mode { M_UNSET, M_CHECKOUT, M_REBASE, M_MERGE, M_NONE, M_COMMAND };

struct UpdOpts {
    bool init = false, remote = false, no_fetch = false, force = false, recursive = false;
    Mode mode = M_UNSET;
    int depth = 0;
    std::string single_branch;   // "--single-branch" / "--no-single-branch" / ""
    std::vector<std::string> paths;
};

Mode parse_mode(const std::string& v, std::string* cmd = nullptr) {
    if (v.empty()) return M_UNSET;
    if (v == "checkout") return M_CHECKOUT;
    if (v == "rebase") return M_REBASE;
    if (v == "merge") return M_MERGE;
    if (v == "none") return M_NONE;
    if (v[0] == '!') {
        if (cmd) *cmd = v.substr(1);
        return M_COMMAND;
    }
    return M_UNSET;
}

// git clone --no-checkout --separate-git-dir .git/modules/<name> into path.
bool clone_one(Sup& s, const Module& m, const std::string& path, const std::string& url, int depth,
               const std::string& single_branch) {
    Git& g = s.g;
    std::string gd = s.moddir(m.name), wt = s.wt(path);
    if (is_git_dir(g, gd)) return connect_dirs(g, wt, gd);
    child(g);
    Git cg(g.c);
    cg.cwd = g.workdir;
    cg.overrides = g.overrides;
    cg.deny_local = !file_allowed(g);
    std::vector<std::string> a = {"--no-checkout"};
    if (s.quiet) a.push_back("--quiet");
    if (depth > 0) a.push_back("--depth=" + std::to_string(depth));
    if (!single_branch.empty()) a.push_back(single_branch);
    a.insert(a.end(), {"--separate-git-dir", gd, "--", url, wt});
    int rc = cg.cmd_clone(a);
    sync_err(g);
    if (rc) {
        err_now(g, "fatal: clone of '" + url + "' into submodule path '" + wt + "' failed\n");
        return false;
    }
    return connect_dirs(g, wt, gd);
}

std::string squote(const std::string& s) {
    std::string r = "'";
    for (char ch : s) {
        if (ch == '\'') r += "'\\''";
        else r += ch;
    }
    return r + "'";
}

bool has_commit(Git& sg, const git_oid& id) {
    G<git_commit> c;
    return git_commit_lookup(c.out(), sg.repo, &id) == 0;
}

struct Todo {
    Item it;
    const Module* m = nullptr;
    std::string dp;
    bool just_cloned = false;
    Mode mode = M_CHECKOUT;
    std::string command;
};

int update_one(Sup& s, Todo& t, const UpdOpts& o) {
    Git& g = s.g;
    std::string wt = s.wt(t.it.path);
    Git sg(g.c);
    sg.cwd = wt;
    sg.overrides = g.overrides;
    if (!sg.open()) {
        sync_err(g);
        return 128;
    }
    git_oid target = t.it.id;
    if (o.remote) {
        // The remote's branch: submodule.<name>.branch, "." for the
        // superproject's, else what its HEAD names.
        std::string branch = g.cfg_str("submodule." + t.m->name + ".branch");
        if (branch.empty() && t.m->has_branch) branch = t.m->branch;
        if (branch == ".") branch = g.head_name();
        std::string remote = "origin", sb = sg.head_name();
        if (!sb.empty()) {
            std::string r = sg.cfg_str("branch." + sb + ".remote");
            if (!r.empty()) remote = r;
        }
        if (!o.no_fetch) {
            child(g);
            std::vector<std::string> fa;
            if (s.quiet) fa.push_back("--quiet");
            fa.push_back(remote);
            int frc = sg.cmd_fetch(fa);
            sync_err(g);
            if (frc) return die(g, "Unable to fetch in submodule path '" + t.it.path + "'");
        }
        std::string ref = "refs/remotes/" + remote + "/" + (branch.empty() ? "HEAD" : branch);
        if (git_reference_name_to_id(&target, sg.repo, ref.c_str()) < 0)
            return die(g, "Unable to find current " + remote + "/" + (branch.empty() ? "HEAD" : branch) +
                              " revision in submodule path '" + t.it.path + "'");
    }
    git_oid head;
    bool hh = git_reference_name_to_id(&head, sg.repo, "HEAD") == 0;
    if (!t.just_cloned && hh && git_oid_equal(&head, &target) && !o.force) return 0;
    std::string hx = hexof(target);
    if (!has_commit(sg, target) && !o.no_fetch) {
        // Not there yet: fetch, then the commit itself.
        child(g);
        std::vector<std::string> fa;
        if (s.quiet) fa.push_back("--quiet");
        int frc = sg.cmd_fetch(fa);
        sync_err(g);
        if (frc == 0 && !has_commit(sg, target)) {
            child(g);
            std::vector<std::string> fb;
            if (s.quiet) fb.push_back("--quiet");
            fb.insert(fb.end(), {"origin", hx});
            capture(sg, [&]() { return sg.cmd_fetch(fb); }, nullptr);
        }
        if (!has_commit(sg, target))
            return die(g, "Fetched in submodule path '" + t.dp + "', but it did not contain " + hx +
                              ". Direct fetching of that commit failed.");
    }
    child(g);
    int rc = 0;
    std::string done;
    switch (t.mode) {
        case M_REBASE: {
            std::vector<std::string> a;
            if (s.quiet) a.push_back("--quiet");
            a.push_back(hx);
            rc = sg.cmd_rebase(a);
            sync_err(g);
            if (rc) return die(g, "Unable to rebase '" + hx + "' in submodule path '" + t.dp + "'");
            done = "rebased into";
            break;
        }
        case M_MERGE: {
            std::vector<std::string> a;
            if (s.quiet) a.push_back("--quiet");
            a.push_back(hx);
            rc = sg.cmd_merge(a);
            sync_err(g);
            if (rc) return die(g, "Unable to merge '" + hx + "' in submodule path '" + t.dp + "'");
            done = "merged in";
            break;
        }
        case M_COMMAND: {
            std::string out;
            std::string script = "cd " + squote(wt) + " || exit 1\n" + t.command + " \"$@\"";
            rc = g.c.sh->run_script(script, {"sh", hx}, nullptr, false, out, true);
            g.c.out += out;
            live_out(g.c);
            if (rc)
                return die(g, "Execution of '" + t.command + " " + hx + "' failed in submodule path '" + t.dp + "'");
            if (!s.quiet) g.c.out += "Submodule path '" + t.dp + "': '" + t.command + " " + hx + "'\n";
            break;
        }
        default: {
            std::vector<std::string> a = {"-q"};
            if (o.force || t.just_cloned) a.push_back("-f");
            a.push_back(hx);
            rc = sg.cmd_checkout(a, false);
            sync_err(g);
            if (rc) return die(g, "Unable to checkout '" + hx + "' in submodule path '" + t.dp + "'");
            done = "checked out";
        }
    }
    if (!done.empty() && !s.quiet) g.c.out += "Submodule path '" + t.dp + "': " + done + " '" + hx + "'\n";
    return 0;
}

int do_update(Sup& s, UpdOpts& o) {
    Git& g = s.g;
    if (o.init) {
        int rc = do_init(s, o.paths);
        if (rc) return rc;
        s.load();
    }
    std::vector<Item> list;
    if (!module_list(s, o.paths, list)) return 1;
    std::vector<Todo> todo;
    // Clones first, as git does them all before checking anything out.
    for (auto& it : list) {
        std::string dp = s.display(it.path);
        if (it.stage) {
            err_now(g, "Skipping unmerged submodule " + dp + "\n");
            continue;
        }
        const Module* m = s.by_path(it.path);
        auto missing = [&]() {
            if (!o.paths.empty())
                err_now(g, "Submodule path '" + dp + "' not initialized\nMaybe you want to use 'update --init'?\n");
        };
        if (!m) {
            missing();
            continue;
        }
        Todo t;
        t.it = it;
        t.m = m;
        t.dp = dp;
        std::string ukey = "submodule." + m->name + ".update";
        Mode cfg_mode = parse_mode(cfg_has(g, ukey) ? g.cfg_str(ukey) : m->update, &t.command);
        t.mode = o.mode != M_UNSET ? o.mode : cfg_mode != M_UNSET ? cfg_mode : M_CHECKOUT;
        if (!is_active(g, m, it.path)) {
            missing();
            continue;
        }
        bool need_clone = !vfs::exists(vfs::join(s.wt(it.path), ".git"));
        if (t.mode == M_NONE && !need_clone) {
            if (!s.quiet) g.c.out += "Skipping submodule '" + dp + "'\n";
            continue;
        }
        if (need_clone) {
            std::string url = g.cfg_str("submodule." + m->name + ".url");
            if (url.empty()) {
                missing();
                continue;
            }
            if (!clone_one(s, *m, it.path, url, o.depth, o.single_branch)) {
                err_now(g, "Failed to clone '" + it.path + "'. Retry scheduled\n");
                if (!clone_one(s, *m, it.path, url, o.depth, o.single_branch)) {
                    err_now(g, "Failed to clone '" + it.path + "' a second time, aborting\n");
                    return 1;
                }
            }
            t.just_cloned = true;
            if (t.mode == M_REBASE || t.mode == M_MERGE || t.mode == M_NONE) t.mode = M_CHECKOUT;
        }
        todo.push_back(t);
    }
    for (auto& t : todo) {
        int rc = update_one(s, t, o);
        if (rc) return rc;
        if (o.recursive) {
            std::vector<std::string> a = {"update", "--recursive"};
            if (s.quiet) a.insert(a.begin(), "--quiet");
            if (o.init) a.push_back("--init");
            if (o.remote) a.push_back("--remote");
            if (o.no_fetch) a.push_back("--no-fetch");
            if (o.force) a.push_back("--force");
            if (o.mode == M_REBASE) a.push_back("--rebase");
            if (o.mode == M_MERGE) a.push_back("--merge");
            if (o.mode == M_CHECKOUT) a.push_back("--checkout");
            if (o.depth) a.push_back("--depth=" + std::to_string(o.depth));
            rc = run_in(s, t.it.path, t.dp, a);
            if (rc) return die(g, "Failed to recurse into submodule path '" + t.dp + "'", rc == 128 ? 128 : 1);
        }
    }
    return 0;
}

// ── submodule add ──

int do_add(Sup& s, const std::vector<std::string>& a) {
    Git& g = s.g;
    std::string branch, name, repo, path;
    bool force = false;
    int depth = 0;
    std::vector<std::string> pos;
    bool dashdash = false;
    for (size_t i = 0; i < a.size(); i++) {
        const std::string& x = a[i];
        std::string v;
        if (dashdash || x.empty() || x[0] != '-') pos.push_back(x);
        else if (x == "--") dashdash = true;
        else if (take_value(a, i, "-b", "--branch", v)) branch = v;
        else if (take_value(a, i, "", "--name", v)) name = v;
        else if (take_value(a, i, "", "--depth", v)) depth = atoi(v.c_str());
        else if (take_value(a, i, "", "--reference", v)) {}
        else if (x == "-f" || x == "--force") force = true;
        else if (x == "-q" || x == "--quiet") s.quiet = true;
        else if (x == "--progress" || x == "--dissociate") {}
        else {
            err_now(g, kUsage);
            return 1;
        }
    }
    if (pos.empty() || pos.size() > 2) {
        err_now(g, kUsage);
        return 1;
    }
    repo = pos[0];
    std::string realrepo;
    bool relative = starts(repo, "./") || starts(repo, "../");
    if (relative) {
        if (!g.prefix.empty()) return die(g, "Relative path can only be used from the toplevel of the working tree");
        if (!resolve_url(s, repo, false, realrepo)) return 128;
    } else if (!repo.empty() && (repo[0] == '/' || repo.find(':') != std::string::npos)) {
        realrepo = repo;
    } else {
        return die(g, "repo URL: '" + repo + "' must be absolute or begin with ./|../");
    }
    if (pos.size() > 1) path = pos[1];
    else path = guess_dir(repo, false);
    if (path.empty()) return die(g, "No directory name could be guessed.\nPlease specify a directory on the command line");
    std::string r;
    if (!g.repo_path(path, r)) {
        sync_err(g);
        return 128;
    }
    while (!r.empty() && r.back() == '/') r.pop_back();
    path = r;
    {
        G<git_index> idx;
        git_repository_index(idx.out(), g.repo);
        size_t n = idx ? git_index_entrycount(idx.get()) : 0;
        for (size_t i = 0; i < n; i++) {
            const git_index_entry* e = git_index_get_byindex(idx.get(), i);
            std::string ep = e->path;
            if (ep == path && !force) return die(g, "'" + path + "' already exists in the index");
            if (starts(ep, (path + "/").c_str()) && !force)
                return die(g, "'" + path + "' already exists in the index and is not a submodule");
        }
    }
    if (!force) {
        int ign = 0;
        if (git_ignore_path_is_ignored(&ign, g.repo, path.c_str()) == 0 && ign) {
            err_now(g, "The following paths are ignored by one of your .gitignore files:\n" + path + "\n");
            g.hint("Use -f if you really want to add them.\nTurn this message off by running\n"
                   "\"git config advice.addIgnoredFile false\"");
            sync_err(g);
            return 1;
        }
    }
    if (name.empty()) name = path;
    if (!valid_name(name)) return die(g, "'" + name + "' is not a valid submodule name");
    std::string wt = s.wt(path), gd = s.moddir(name);
    if (vfs::exists(wt) && !(vfs::is_dir(wt) && [&]() {
            std::vector<vfs::Entry> es;
            return vfs::list_dir(wt, es) && es.empty();
        }())) {
        G<git_repository> sr;
        if (!open_sub(s, path, sr)) return die(g, "'" + path + "' already exists and is not a valid git repo");
        git_oid h;
        if (git_reference_name_to_id(&h, sr.get(), "HEAD") < 0)
            return die(g, "'" + path + "' does not have a commit checked out");
        err_now(g, "Adding existing repo at '" + path + "' to the index\n");
    } else {
        if (is_git_dir(g, gd)) {
            if (!force) {
                std::string msg = "A git directory for '" + name + "' is found locally with remote(s):\n";
                G<git_repository> mr;
                if (git_repository_open_ext(mr.out(), g.gp(gd).c_str(), GIT_REPOSITORY_OPEN_NO_SEARCH, nullptr) == 0) {
                    git_strarray names{};
                    if (git_remote_list(&names, mr.get()) == 0) {
                        for (size_t k = 0; k < names.count; k++) {
                            G<git_remote> rm;
                            if (git_remote_lookup(rm.out(), mr.get(), names.strings[k]) == 0)
                                msg += std::string("  ") + names.strings[k] + "\t" +
                                       (git_remote_url(rm.get()) ? git_remote_url(rm.get()) : "") + "\n";
                        }
                        git_strarray_dispose(&names);
                    }
                }
                msg += "If you want to reuse this local git directory instead of cloning again from\n  " + realrepo +
                       "\nuse the '--force' option. If the local git directory is not the correct repo\n"
                       "or you are unsure what this means choose another name with the '--name' option.\n";
                err_now(g, "error: " + msg);
                return 1;
            }
            err_now(g, "Reactivating local git directory for submodule '" + name + "'\n");
        }
        Module m;
        m.name = name;
        if (!clone_one(s, m, path, realrepo, depth, "")) return 128;
        Git sg(g.c);
        sg.cwd = wt;
        sg.overrides = g.overrides;
        child(g);
        int rc;
        if (!branch.empty()) rc = sg.cmd_checkout({"-f", "-q", "-B", branch, "origin/" + branch}, false);
        else {
            if (!sg.open()) rc = 128;
            else {
                git_checkout_options co = GIT_CHECKOUT_OPTIONS_INIT;
                co.checkout_strategy = GIT_CHECKOUT_FORCE;
                rc = git_checkout_head(sg.repo, &co) < 0 ? sg.gfail("unable to checkout working tree") : 0;
            }
        }
        sync_err(g);
        if (rc) return die(g, "Unable to checkout submodule '" + path + "'");
    }
    // Register it: .git/config, .gitmodules, and both in the index.
    set_cfg(g, "submodule." + name + ".url", realrepo);
    bool by_active = false;
    for (auto& act : g.cfg_multi("submodule.active"))
        if (spec_match(act, path)) by_active = true;
    if (!by_active) set_cfg(g, "submodule." + name + ".active", "true");
    std::string gm = vfs::join(g.workdir, ".gitmodules");
    g.c.before_write(gm);
    {
        if (!vfs::exists(gm)) vfs::write_file(gm, "");
        G<git_config> mc;
        if (git_config_open_ondisk(mc.out(), g.gp(gm).c_str()) < 0) return die(g, "Failed to register submodule '" + path + "'");
        git_config_set_string(mc.get(), ("submodule." + name + ".path").c_str(), path.c_str());
        git_config_set_string(mc.get(), ("submodule." + name + ".url").c_str(), repo.c_str());
        if (!branch.empty()) git_config_set_string(mc.get(), ("submodule." + name + ".branch").c_str(), branch.c_str());
    }
    G<git_repository> sr;
    git_oid head{};
    if (!open_sub(s, path, sr) || git_reference_name_to_id(&head, sr.get(), "HEAD") < 0)
        return die(g, "Failed to add submodule '" + path + "'");
    g.c.before_write(g.gitdir + "/index");
    G<git_index> idx;
    if (git_repository_index(idx.out(), g.repo) < 0) return g.gfail();
    git_index_entry e{};
    e.path = path.c_str();
    e.mode = GIT_FILEMODE_COMMIT;
    e.id = head;
    if (git_index_add(idx.get(), &e) < 0 || git_index_add_bypath(idx.get(), ".gitmodules") < 0 ||
        git_index_write(idx.get()) < 0) {
        g.gfail();
        sync_err(g);
        return die(g, "Failed to add submodule '" + path + "'");
    }
    return 0;
}

// ── submodule deinit ──

int do_deinit(Sup& s, const std::vector<std::string>& a) {
    Git& g = s.g;
    bool force = false, all = false, dashdash = false;
    std::vector<std::string> paths;
    for (auto& x : a) {
        if (dashdash || x.empty() || x[0] != '-') paths.push_back(x);
        else if (x == "--") dashdash = true;
        else if (x == "-f" || x == "--force") force = true;
        else if (x == "--all") all = true;
        else if (x == "-q" || x == "--quiet") s.quiet = true;
        else {
            err_now(g, "error: unknown option `" + x.substr(x.find_first_not_of('-')) + "'\n");
            g.c.err += kDeinitUsage;
            sync_err(g);
            return 129;
        }
    }
    if (!paths.empty() && all) {
        err_now(g, "error: pathspec and --all are incompatible\n");
        g.c.err += kDeinitUsage;
        sync_err(g);
        return 129;
    }
    if (paths.empty() && !all) return die(g, "Use '--all' if you really want to deinitialize all submodules");
    std::vector<Item> list;
    if (!module_list(s, paths, list)) return 1;
    for (auto& it : list) {
        const Module* m = s.by_path(it.path);
        if (!m) {
            err_now(g, "warning: Could not find submodule for path '" + it.path + "'\n");
            continue;
        }
        std::string dp = s.display(it.path), wt = s.wt(it.path);
        if (vfs::is_dir(wt)) {
            if (vfs::is_dir(wt + "/.git")) {
                if (!s.quiet)
                    err_now(g, "warning: Submodule work tree '" + dp +
                                   "' contains a .git directory. This will be replaced with a .git file by using "
                                   "absorbgitdirs.\n");
                if (!absorb(s, *m, it.path)) return 128;
            }
            if (!force) {
                // git rm -qn: refuses to lose what the submodule has.
                child(g);
                Git rg(g.c);
                rg.cwd = g.workdir;
                rg.overrides = g.overrides;
                int rc = rg.cmd_rm({"-q", "-n", "--", it.path});
                sync_err(g);
                if (rc)
                    return die(g, "Submodule work tree '" + dp + "' contains local modifications; use '-f' to discard them");
            }
            g.c.before_write(wt);
            bool ok = vfs::remove_tree(wt);
            if (!s.quiet)
                g.c.out += ok ? "Cleared directory '" + dp + "'\n" : "Could not remove submodule work tree '" + dp + "'\n";
            // core.worktree of the submodule's repository goes.
            bool unset = false;
            std::string cfgf = s.moddir(m->name) + "/config";
            if (vfs::is_file(cfgf)) {
                g.c.before_write(cfgf);
                G<git_config> mc;
                if (git_config_open_ondisk(mc.out(), g.gp(cfgf).c_str()) == 0)
                    unset = git_config_delete_entry(mc.get(), "core.worktree") == 0;
            }
            if (!unset) err_now(g, "warning: Could not unset core.worktree setting in submodule '" + it.path + "'\n");
        }
        if (!vfs::is_dir(wt) && !vfs::mkdirs(wt)) g.c.out += "could not create empty submodule directory " + dp;
        child(g);
        bool any = false;
        {
            G<git_config> loc = local_config(g);
            G<git_config_iterator> ci;
            std::string re = "^submodule\\." + std::string() + "";
            if (loc && git_config_iterator_new(ci.out(), loc.get()) == 0) {
                git_config_entry* e = nullptr;
                std::string pre = "submodule." + m->name + ".";
                while (git_config_next(&e, ci.get()) == 0)
                    if (strncmp(e->name, pre.c_str(), pre.size()) == 0 && strchr(e->name + pre.size(), '.') == nullptr)
                        any = true;
            }
        }
        if (any) {
            g.c.before_write(g.commondir + "/config");
            git_config_rename_section(g.repo, ("submodule." + m->name).c_str(), nullptr);
            if (!s.quiet)
                g.c.out += "Submodule '" + m->name + "' (" + m->url + ") unregistered for path '" + dp + "'\n";
        }
    }
    return 0;
}

// ── submodule sync ──

int do_sync(Sup& s, bool recursive, const std::vector<std::string>& paths) {
    Git& g = s.g;
    std::vector<Item> list;
    if (!module_list(s, paths, list)) return 1;
    for (auto& it : list) {
        const Module* m = s.by_path(it.path);
        if (!m || !is_active(g, m, it.path)) continue;
        std::string dp = s.display(it.path);
        std::string sub_url, super_cfg_url;
        if (m->has_url && (starts(m->url, "./") || starts(m->url, "../"))) {
            if (!resolve_url(s, m->url, false, super_cfg_url)) return 128;
            sub_url = super_cfg_url;
        } else {
            sub_url = super_cfg_url = m->url;
        }
        if (!s.quiet) g.c.out += "Synchronizing submodule url for '" + dp + "'\n";
        if (!set_cfg(g, "submodule." + m->name + ".url", super_cfg_url))
            return die(g, "failed to register url for submodule path '" + dp + "'");
        G<git_repository> sr;
        if (open_sub(s, it.path, sr)) {
            Git sg(g.c);
            sg.cwd = s.wt(it.path);
            sg.overrides = g.overrides;
            if (sg.open()) {
                std::string remote = "origin", sb = sg.head_name();
                if (!sb.empty()) {
                    std::string rr = sg.cfg_str("branch." + sb + ".remote");
                    if (!rr.empty()) remote = rr;
                }
                set_cfg(sg, "remote." + remote + ".url", sub_url);
            }
            sync_err(g);
            if (recursive) {
                std::vector<std::string> a = {"sync", "--recursive"};
                if (s.quiet) a.insert(a.begin(), "--quiet");
                int rc = run_in(s, it.path, dp, a);
                if (rc) return die(g, "failed to recurse into submodule '" + it.path + "'");
            }
        }
    }
    return 0;
}

// ── submodule foreach ──

int do_foreach(Sup& s, bool recursive, const std::vector<std::string>& cmd) {
    Git& g = s.g;
    std::vector<Item> list;
    if (!module_list(s, {}, list)) return 1;
    for (auto& it : list) {
        G<git_repository> sr;
        if (it.stage || !open_sub(s, it.path, sr)) continue;
        const Module* m = s.by_path(it.path);
        std::string name = m ? m->name : it.path;
        std::string dp = s.display(it.path), wt = s.wt(it.path);
        if (!s.quiet) g.c.out += "Entering '" + dp + "'\n";
        child(g);
        if (!cmd.empty()) {
            std::string script = "unset GIT_DIR GIT_WORK_TREE GIT_INDEX_FILE\ncd " + squote(wt) +
                                 " || exit 1\nexport name=" + squote(name) + " sm_path=" + squote(it.path) +
                                 " displaypath=" + squote(dp) + " sha1=" + squote(hexof(it.id)) +
                                 " toplevel=" + squote(g.workdir) + " path=" + squote(it.path) + "\n";
            std::vector<std::string> args = {"sh"};
            if (cmd.size() == 1) script += cmd[0];
            else {
                script += cmd[0] + " \"$@\"";
                args.insert(args.end(), cmd.begin() + 1, cmd.end());
            }
            std::string out;
            int st = g.c.sh->run_script(script, args, nullptr, false, out, true);
            g.c.out += out;
            live_out(g.c);
            if (st) return die(g, "run_command returned non-zero status for " + dp + "\n.");
        }
        if (recursive) {
            std::vector<std::string> a = {"foreach", "--recursive"};
            if (s.quiet) a.insert(a.begin(), "--quiet");
            a.push_back("--");
            a.insert(a.end(), cmd.begin(), cmd.end());
            int rc = run_in(s, it.path, dp, a);
            if (rc) return die(g, "run_command returned non-zero status while recursing in the nested submodules of " + dp + "\n.");
        }
    }
    return 0;
}

// ── set-url, set-branch ──

bool set_gitmodules(Git& g, const std::string& key, const std::string* value) {
    std::string gm = vfs::join(g.workdir, ".gitmodules");
    g.c.before_write(gm);
    if (!vfs::exists(gm)) vfs::write_file(gm, "");
    G<git_config> mc;
    if (git_config_open_ondisk(mc.out(), g.gp(gm).c_str()) < 0) return false;
    if (value) return git_config_set_string(mc.get(), key.c_str(), value->c_str()) == 0;
    int rc = git_config_delete_entry(mc.get(), key.c_str());
    return rc == 0 || rc == GIT_ENOTFOUND;
}

// ── absorbgitdirs ──

int do_absorb(Sup& s, const std::vector<std::string>& paths) {
    Git& g = s.g;
    std::vector<Item> list;
    if (!module_list(s, paths, list)) return 1;
    for (auto& it : list) {
        const Module* m = s.by_path(it.path);
        std::string wt = s.wt(it.path);
        if (!m || !vfs::is_dir(wt + "/.git")) continue;
        if (!absorb(s, *m, it.path)) return 128;
        if (!s.quiet)
            err_now(g, "Migrating git directory of '" + s.display(it.path) + "' from\n'" + wt + "/.git' to\n'" +
                           s.moddir(m->name) + "'\n");
    }
    return 0;
}

// ── summary ──

int do_summary(Sup& s, const std::vector<std::string>& a) {
    Git& g = s.g;
    bool cached = false, files = false, dashdash = false;
    int limit = -1;
    std::vector<std::string> pos;
    for (size_t i = 0; i < a.size(); i++) {
        std::string v;
        if (dashdash || a[i].empty() || a[i][0] != '-') pos.push_back(a[i]);
        else if (a[i] == "--") dashdash = true;
        else if (a[i] == "--cached") cached = true;
        else if (a[i] == "--files") files = true;
        else if (take_value(a, i, "-n", "--summary-limit", v)) limit = atoi(v.c_str());
        else if (a[i] == "-q" || a[i] == "--quiet") s.quiet = true;
        else {
            err_now(g, kUsage);
            return 1;
        }
    }
    if (cached && files) return die(g, "options '--cached' and '--files' cannot be used together");
    // The commit to compare with: the first argument when it names one.
    G<git_commit> base;
    std::vector<std::string> paths = pos;
    if (!pos.empty() && !files) {
        G<git_commit> c;
        if (g.commit_of(pos[0], c, false)) {
            base = std::move(c);
            paths.erase(paths.begin());
        }
    }
    if (!base && !files) g.head_commit(base);
    G<git_tree> bt;
    if (base) git_commit_tree(bt.out(), base.get());
    std::vector<Item> list;
    if (!module_list(s, paths, list)) return 1;
    std::string out;
    for (auto& it : list) {
        git_oid src{}, dst{};
        bool have_src = false, have_dst = false;
        if (files) {
            src = it.id;
            have_src = true;
        } else if (bt) {
            G<git_tree_entry> te;
            if (git_tree_entry_bypath(te.out(), bt.get(), it.path.c_str()) == 0 &&
                git_tree_entry_filemode(te.get()) == GIT_FILEMODE_COMMIT) {
                src = *git_tree_entry_id(te.get());
                have_src = true;
            }
        }
        G<git_repository> sr;
        bool populated = open_sub(s, it.path, sr);
        if (cached || !populated) {
            dst = it.id;
            have_dst = true;
        } else {
            have_dst = git_reference_name_to_id(&dst, sr.get(), "HEAD") == 0;
        }
        if (have_src && have_dst && git_oid_equal(&src, &dst)) continue;
        if (!populated && !files) {
            // Nothing to count the commits in.
        }
        std::string sa = have_src ? hexof(src).substr(0, 7) : "0000000", sb = have_dst ? hexof(dst).substr(0, 7) : "0000000";
        std::string head = "* " + s.display(it.path) + " " + sa + "..." + sb;
        std::string body;
        if (populated && have_src && have_dst) {
            size_t ahead = 0, behind = 0;
            if (git_graph_ahead_behind(&ahead, &behind, sr.get(), &dst, &src) == 0) {
                head += " (" + std::to_string(ahead + behind) + "):\n";
                if (behind && ahead) head = "* " + s.display(it.path) + " " + sa + "..." + sb + " (" +
                                            std::to_string(ahead) + "/" + std::to_string(behind) + "):\n";
                auto walk = [&](const git_oid& from, const git_oid& hide, const char* mark) {
                    G<git_revwalk> w;
                    git_revwalk_new(w.out(), sr.get());
                    git_revwalk_sorting(w.get(), GIT_SORT_TOPOLOGICAL);
                    git_revwalk_push(w.get(), &from);
                    git_revwalk_hide(w.get(), &hide);
                    git_oid id;
                    int n = 0;
                    while (git_revwalk_next(&id, w.get()) == 0) {
                        if (limit >= 0 && n >= limit) break;
                        G<git_commit> c;
                        if (git_commit_lookup(c.out(), sr.get(), &id) < 0) continue;
                        body += std::string("  ") + mark + " " + subject_of(git_commit_message(c.get())) + "\n";
                        n++;
                    }
                };
                walk(dst, src, ">");
                walk(src, dst, "<");
            } else {
                head += ":\n";
                body = "  Warn: " + it.path + " doesn't contain commit " + hexof(src) + "\n";
            }
        } else if (!have_src) {
            head = "* " + s.display(it.path) + " 0000000...0000000:\n";
            if (have_dst) head = "* " + s.display(it.path) + " 0000000..." + sb + " (" + "1" + "):\n";
        } else {
            head += ":\n";
        }
        out += head + body + "\n";
    }
    if (!s.quiet && !out.empty()) g.c.out += out;
    return 0;
}

// Runs a submodule command in a submodule, for --recursive.
int run_in(Sup& s, const std::string& path, const std::string& dp, const std::vector<std::string>& args) {
    child(s.g);
    Git sg(s.g.c);
    sg.cwd = s.wt(path);
    sg.overrides = s.g.overrides;
    if (!sg.open()) {
        sync_err(s.g);
        return 128;
    }
    Sup sub(sg);
    sub.super_prefix = dp + "/";
    int rc = submodule_main(sub, args);
    sync_err(s.g);
    return rc;
}

int submodule_main(Sup& s, std::vector<std::string> a) {
    Git& g = s.g;
    bool cached = false;
    size_t i = 0;
    for (; i < a.size(); i++) {
        if (a[i] == "-q" || a[i] == "--quiet") s.quiet = true;
        else if (a[i] == "--cached") cached = true;
        else if (a[i] == "-h" || a[i] == "--help") {
            g.c.out += kUsage;
            return 0;
        } else break;
    }
    std::string sub = i < a.size() ? a[i] : "";
    std::vector<std::string> rest(a.begin() + (long)std::min(a.size(), i + 1), a.end());
    if (!sub.empty() && sub[0] == '-') {
        // Options without a command: status with them.
        rest.assign(a.begin() + (long)i, a.end());
        sub = "status";
    }
    if (sub.empty()) sub = "status";
    s.load();
    auto parse = [&](const std::vector<std::string>& args, const std::vector<std::string>& flags,
                     std::set<std::string>& got, std::vector<std::string>& paths, std::string* bad) {
        bool dd = false;
        for (size_t k = 0; k < args.size(); k++) {
            const std::string& x = args[k];
            if (dd || x.empty() || x[0] != '-') paths.push_back(x);
            else if (x == "--") dd = true;
            else if (x == "-q" || x == "--quiet") s.quiet = true;
            else if (std::find(flags.begin(), flags.end(), x) != flags.end()) got.insert(x);
            else {
                if (bad) *bad = x;
                return false;
            }
        }
        return true;
    };
    std::set<std::string> got;
    std::vector<std::string> paths;
    std::string bad;
    if (sub == "status") {
        if (!parse(rest, {"--cached", "--recursive"}, got, paths, &bad)) {
            err_now(g, kUsage);
            return 1;
        }
        return do_status(s, cached || got.count("--cached"), got.count("--recursive") > 0, paths);
    }
    if (cached) {
        err_now(g, kUsage);
        return 1;
    }
    if (sub == "init") {
        if (!parse(rest, {}, got, paths, &bad)) {
            err_now(g, kUsage);
            return 1;
        }
        return do_init(s, paths);
    }
    if (sub == "update") {
        UpdOpts o;
        bool dd = false;
        for (size_t k = 0; k < rest.size(); k++) {
            const std::string& x = rest[k];
            std::string v;
            if (dd || x.empty() || x[0] != '-') o.paths.push_back(x);
            else if (x == "--") dd = true;
            else if (x == "-q" || x == "--quiet") s.quiet = true;
            else if (x == "--init") o.init = true;
            else if (x == "--remote") o.remote = true;
            else if (x == "-N" || x == "--no-fetch") o.no_fetch = true;
            else if (x == "-f" || x == "--force") o.force = true;
            else if (x == "--recursive") o.recursive = true;
            else if (x == "--checkout") o.mode = M_CHECKOUT;
            else if (x == "--rebase" || x == "-r") o.mode = M_REBASE;
            else if (x == "--merge" || x == "-m") o.mode = M_MERGE;
            else if (x == "--single-branch" || x == "--no-single-branch") o.single_branch = x;
            else if (take_value(rest, k, "", "--depth", v)) o.depth = atoi(v.c_str());
            else if (take_value(rest, k, "", "--reference", v) || take_value(rest, k, "-j", "--jobs", v) ||
                     take_value(rest, k, "", "--filter", v) || x == "--progress" || x == "--recommend-shallow" ||
                     x == "--no-recommend-shallow" || x == "--dissociate" || x == "--no-recursive") {
            } else {
                err_now(g, kUsage);
                return 1;
            }
        }
        return do_update(s, o);
    }
    if (sub == "add") return do_add(s, rest);
    if (sub == "deinit") return do_deinit(s, rest);
    if (sub == "sync") {
        if (!parse(rest, {"--recursive"}, got, paths, &bad)) {
            err_now(g, kUsage);
            return 1;
        }
        return do_sync(s, got.count("--recursive") > 0, paths);
    }
    if (sub == "foreach") {
        bool recursive = false;
        size_t k = 0;
        for (; k < rest.size(); k++) {
            if (rest[k] == "--recursive") recursive = true;
            else if (rest[k] == "-q" || rest[k] == "--quiet") s.quiet = true;
            else if (rest[k] == "--") {
                k++;
                break;
            } else break;
        }
        return do_foreach(s, recursive, std::vector<std::string>(rest.begin() + (long)k, rest.end()));
    }
    if (sub == "set-url") {
        if (!parse(rest, {}, got, paths, &bad) || paths.size() != 2) {
            g.c.err += kSetUrlUsage;
            sync_err(g);
            return 129;
        }
        std::string r;
        if (!g.repo_path(paths[0], r)) {
            sync_err(g);
            return 128;
        }
        while (!r.empty() && r.back() == '/') r.pop_back();
        const Module* m = s.by_path(r);
        if (!m) return die(g, "no submodule mapping found in .gitmodules for path '" + r + "'");
        if (!set_gitmodules(g, "submodule." + m->name + ".url", &paths[1]))
            return die(g, "Failed to set url for submodule path '" + r + "'");
        s.load();
        return submodule_main(s, {"sync", "--", paths[0]}) ? 1 : 0;
    }
    if (sub == "set-branch") {
        std::string branch, path;
        bool def = false, has_branch = false;
        bool dd = false;
        std::vector<std::string> ps;
        for (size_t k = 0; k < rest.size(); k++) {
            std::string v;
            if (dd || rest[k].empty() || rest[k][0] != '-') ps.push_back(rest[k]);
            else if (rest[k] == "--") dd = true;
            else if (rest[k] == "-q" || rest[k] == "--quiet") s.quiet = true;
            else if (rest[k] == "-d" || rest[k] == "--default") def = true;
            else if (take_value(rest, k, "-b", "--branch", v)) branch = v, has_branch = true;
            else {
                err_now(g, kUsage);
                return 1;
            }
        }
        if (def && has_branch) return die(g, "options '--branch' and '--default' cannot be used together");
        if (!def && !has_branch) return die(g, "--branch or --default required");
        if (ps.size() != 1) {
            err_now(g, kUsage);
            return 1;
        }
        std::string r;
        if (!g.repo_path(ps[0], r)) {
            sync_err(g);
            return 128;
        }
        while (!r.empty() && r.back() == '/') r.pop_back();
        const Module* m = s.by_path(r);
        if (!m) return die(g, "no submodule mapping found in .gitmodules for path '" + r + "'");
        if (!set_gitmodules(g, "submodule." + m->name + ".branch", def ? nullptr : &branch)) return 1;
        return 0;
    }
    if (sub == "absorbgitdirs") {
        if (!parse(rest, {}, got, paths, &bad)) {
            err_now(g, kUsage);
            return 1;
        }
        return do_absorb(s, paths);
    }
    if (sub == "summary") return do_summary(s, rest);
    err_now(g, kUsage);
    return 1;
}

}   // namespace

bool submodule_dirt(Git& g, const std::string& path, bool& modified, bool& untracked, git_oid* head) {
    modified = untracked = false;
    std::string v = vfs::join(g.workdir, path);
    if (!vfs::exists(vfs::join(v, ".git"))) return false;
    G<git_repository> r;
    if (git_repository_open_ext(r.out(), g.gp(v).c_str(), GIT_REPOSITORY_OPEN_NO_SEARCH, nullptr) < 0 ||
        !git_repository_workdir(r.get()))
        return false;
    if (head && git_reference_name_to_id(head, r.get(), "HEAD") < 0) memset(head, 0, sizeof *head);
    git_status_options o = GIT_STATUS_OPTIONS_INIT;
    o.show = GIT_STATUS_SHOW_INDEX_AND_WORKDIR;
    o.flags = GIT_STATUS_OPT_INCLUDE_UNTRACKED;
    G<git_status_list> list;
    if (git_status_list_new(list.out(), r.get(), &o) < 0) return true;
    for (size_t i = 0; i < git_status_list_entrycount(list.get()); i++) {
        unsigned st = git_status_byindex(list.get(), i)->status;
        if (st == GIT_STATUS_WT_NEW) untracked = true;
        else if (st & ~GIT_STATUS_IGNORED) modified = true;
    }
    return true;
}

bool gitmodules_staged_ok(Git& g) {
    std::string f = vfs::join(g.workdir, ".gitmodules");
    G<git_index> idx;
    if (git_repository_index(idx.out(), g.repo) < 0) return true;
    const git_index_entry* e = git_index_get_bypath(idx.get(), ".gitmodules", 0);
    if (!e) return true;
    if (!vfs::is_file(f)) return false;
    git_oid w;
    if (git_blob_create_from_workdir(&w, g.repo, ".gitmodules") < 0) return false;
    return git_oid_equal(&w, &e->id);
}

bool remove_from_gitmodules(Git& g, const std::string& path) {
    std::vector<Module> mods = read_modules(g);
    const Module* m = nullptr;
    for (auto& x : mods)
        if (x.path == path) m = &x;
    std::string gm = vfs::join(g.workdir, ".gitmodules");
    if (!m || !vfs::is_file(gm)) {
        g.warning("Could not find section in .gitmodules where path=" + path);
        return false;
    }
    g.c.before_write(gm);
    std::string text;
    vfs::read_file(gm, text);
    // Drop the section's lines: from its header to the next header.
    std::string out, want = "submodule \"" + m->name + "\"";
    bool skipping = false;
    size_t p = 0;
    while (p < text.size()) {
        size_t q = text.find('\n', p);
        std::string line = text.substr(p, q == std::string::npos ? std::string::npos : q - p + 1);
        p = q == std::string::npos ? text.size() : q + 1;
        std::string t = line;
        t.erase(0, t.find_first_not_of(" \t"));
        if (!t.empty() && t[0] == '[') {
            std::string hdr = t.substr(1, t.find(']') == std::string::npos ? std::string::npos : t.find(']') - 1);
            skipping = hdr == want;
        }
        if (!skipping) out += line;
    }
    vfs::write_file(gm, out);
    return true;
}

std::string submodule_gitfile(Git& g, const std::string& path) {
    std::string wt = vfs::join(g.workdir, path), text;
    if (!vfs::is_file(wt + "/.git") || !vfs::read_file(wt + "/.git", text)) return "";
    if (text.compare(0, 8, "gitdir: ") != 0) return "";
    std::string rel = text.substr(8);
    while (!rel.empty() && (rel.back() == '\n' || rel.back() == '\r')) rel.pop_back();
    return vfs::normalize(wt, rel);
}

bool gitmodules_set_path(Git& g, const std::string& from, const std::string& to) {
    std::string gm = vfs::join(g.workdir, ".gitmodules");
    if (!vfs::is_file(gm)) return false;
    const Module* m = nullptr;
    std::vector<Module> mods = read_modules(g);
    for (auto& x : mods)
        if (x.path == from) m = &x;
    if (!m) {
        g.warning("Could not find section in .gitmodules where path=" + from);
        return false;
    }
    g.c.before_write(gm);
    G<git_config> cfg;
    if (git_config_open_ondisk(cfg.out(), g.gp(gm).c_str()) < 0) return false;
    return git_config_set_string(cfg.get(), ("submodule." + m->name + ".path").c_str(), to.c_str()) == 0;
}

bool connect_submodule(Git& g, const std::string& path, const std::string& gitdir) {
    return connect_dirs(g, vfs::join(g.workdir, path), gitdir);
}

bool absorb_submodule_gitdir(Git& g, const std::string& path) {
    Sup s(g);
    s.load();
    const Module* m = s.by_path(path);
    Module tmp;
    if (!m) {
        tmp.name = path;
        m = &tmp;
    }
    if (!absorb(s, *m, path)) {
        sync_err(g);
        return false;
    }
    return true;
}

std::string submodule_diff_text(Git& g, const git_diff_delta* dl, const LogOpts& lo, bool color) {
    int fmt = lo.submodule;
    bool one_null = dl->old_file.mode == 0 || dl->status == GIT_DELTA_ADDED || dl->status == GIT_DELTA_UNTRACKED;
    bool two_null = dl->new_file.mode == 0 || dl->status == GIT_DELTA_DELETED;
    if ((!one_null && dl->old_file.mode != GIT_FILEMODE_COMMIT) || (!two_null && dl->new_file.mode != GIT_FILEMODE_COMMIT))
        return "";
    std::string path = !one_null ? dl->old_file.path : dl->new_file.path;
    git_oid one{}, two{};
    if (!one_null) one = dl->old_file.id;
    if (!two_null) two = dl->new_file.id;
    std::string out;
    // The work tree's submodule: what changed in it.
    bool dirty_mod = false, dirty_untr = false;
    if (lo.workdir_side && !two_null) {
        bool m = false, u = false;
        int lvl = lo.ignore_sub < 0 ? 1 : lo.ignore_sub;
        if (lvl < 3 && submodule_dirt(g, path, m, u, nullptr)) {
            dirty_mod = m && lvl < 2;
            dirty_untr = u && lvl < 1;
        }
    }
    if (dirty_untr) out += "Submodule " + path + " contains untracked content\n";
    if (dirty_mod) out += "Submodule " + path + " contains modified content\n";
    // The submodule's repository: its work tree, or .git/modules/<name>.
    G<git_repository> sr;
    std::string wt = vfs::join(g.workdir, path), sub_dir;
    if (vfs::exists(wt + "/.git") &&
        git_repository_open_ext(sr.out(), g.gp(wt).c_str(), GIT_REPOSITORY_OPEN_NO_SEARCH, nullptr) == 0) {
        sub_dir = wt;
    } else {
        std::string name = path;
        for (auto& m : read_modules(g))
            if (m.path == path) name = m.name;
        std::string md = g.gitdir + "/modules/" + name;
        if (vfs::is_dir(md) && git_repository_open_ext(sr.out(), g.gp(md).c_str(),
                                                       GIT_REPOSITORY_OPEN_NO_SEARCH | GIT_REPOSITORY_OPEN_BARE, nullptr) == 0)
            sub_dir = md;
    }
    std::string message = one_null ? "(new submodule)" : two_null ? "(submodule deleted)" : "";
    G<git_commit> left, right;
    bool ff = false, back = false;
    std::vector<git_oid> bases;
    if (!sr) {
        if (message.empty()) message = "(commits not present)";
    } else {
        if (!one_null) git_commit_lookup(left.out(), sr.get(), &one);
        if (!two_null) git_commit_lookup(right.out(), sr.get(), &two);
        if ((!one_null && !left) || (!two_null && !right)) message = "(commits not present)";
        if (left && right) {
            git_oidarray arr{};
            if (git_merge_bases(&arr, sr.get(), &one, &two) == 0) {
                for (size_t i = 0; i < arr.count; i++) bases.push_back(arr.ids[i]);
                git_oidarray_dispose(&arr);
            }
            if (!bases.empty()) {
                ff = git_oid_equal(&bases[0], &one);
                back = !ff && git_oid_equal(&bases[0], &two);
            }
        }
    }
    bool same = !one_null && !two_null && git_oid_equal(&one, &two);
    if (!same || !sr) {
        std::string h = "Submodule " + path + " " + (one_null ? "0000000" : hexof(one).substr(0, 7)) +
                        (ff || back ? ".." : "...") + (two_null ? "0000000" : hexof(two).substr(0, 7));
        h += !message.empty() ? " " + message + "\n" : std::string(back ? " (rewind)" : "") + ":\n";
        out += h;
    }
    if (fmt == 1) {
        // The commits on each side, first parents only, newest first.
        if (!left || !right) return out;
        auto side = [&](const git_oid& tip, std::set<std::string>* keep, std::vector<git_oid>* order) {
            G<git_revwalk> w;
            if (git_revwalk_new(w.out(), sr.get()) < 0) return;
            git_revwalk_sorting(w.get(), GIT_SORT_TIME);
            git_revwalk_simplify_first_parent(w.get());
            git_revwalk_push(w.get(), &tip);
            for (auto& b : bases) git_revwalk_hide(w.get(), &b);
            git_oid id;
            while (git_revwalk_next(&id, w.get()) == 0) {
                if (keep) keep->insert(hexof(id));
                if (order) order->push_back(id);
            }
        };
        std::set<std::string> lefts, all;
        side(one, &lefts, nullptr);
        side(two, &all, nullptr);
        all.insert(lefts.begin(), lefts.end());
        // Newest first; on a tie, the one queued first (the left side's).
        struct Q { git_oid id; int64_t when; long seq; };
        std::vector<Q> q;
        long seq = 0;
        std::set<std::string> seen;
        auto queue = [&](const git_oid& id) {
            std::string h = hexof(id);
            if (!all.count(h) || seen.count(h)) return;
            seen.insert(h);
            G<git_commit> cm;
            if (git_commit_lookup(cm.out(), sr.get(), &id) < 0) return;
            q.push_back({id, (int64_t)git_commit_time(cm.get()), seq++});
        };
        queue(one);
        queue(two);
        while (!q.empty()) {
            size_t best = 0;
            for (size_t i = 1; i < q.size(); i++)
                if (q[i].when > q[best].when || (q[i].when == q[best].when && q[i].seq < q[best].seq)) best = i;
            Q cur = q[best];
            q.erase(q.begin() + (long)best);
            G<git_commit> cm;
            if (git_commit_lookup(cm.out(), sr.get(), &cur.id) < 0) continue;
            bool is_left = lefts.count(hexof(cur.id)) > 0;
            std::string line = std::string("  ") + (is_left ? "<" : ">") + " " + subject_of(git_commit_message(cm.get()));
            if (color) line = std::string(is_left ? "\033[31m" : "\033[32m") + line + "\033[m";
            out += line + "\n";
            if (git_commit_parentcount(cm.get()) > 0) queue(*git_commit_parent_id(cm.get(), 0));
        }
        return out;
    }
    // --submodule=diff: the submodule's own diff, its paths under the submodule's.
    if ((!left && !one_null) || (!right && !two_null) || !sr) return out;
    static const char* kEmptyTree = "4b825dc642cb6eb9a060e54bf8d69288fbee4904";
    std::vector<std::string> args = {"--submodule=diff", color ? "--color=always" : "--color=never",
                                     "--src-prefix=" + lo.src_prefix + path + "/", "--dst-prefix=" + lo.dst_prefix + path + "/",
                                     one_null ? kEmptyTree : hexof(one)};
    if (!dirty_mod) args.push_back(two_null ? kEmptyTree : hexof(two));
    Git sg(g.c);
    sg.cwd = sub_dir;
    sg.overrides = g.overrides;
    int rc = 0;
    out += capture(sg, [&]() { return sg.cmd_diff(args); }, &rc);
    if (rc > 1) out += "Submodule " + path + " (diff failed)\n";
    return out;
}

int Git::cmd_submodule(std::vector<std::string> a) {
    if (!open()) return 128;
    Sup s(*this);
    int rc = submodule_main(s, std::move(a));
    sync_err(*this);
    return rc;
}

}   // namespace oc::nxsh::git
