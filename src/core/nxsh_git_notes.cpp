// git notes, like git 2.43's: list, add, copy (and --stdin, --for-rewrite),
// append, edit, show, merge (manual, ours, theirs, union, cat_sort_uniq,
// then --commit or --abort), remove, prune and get-ref; and the notes that
// git log, git show and git format-patch print (--notes, --no-notes, %N,
// core.notesRef, notes.displayRef, GIT_NOTES_REF).
//
// A notes ref holds commits whose trees name each annotated object by its
// hash, as git lays them out: flat while there are few, then split into
// "ab/cdef..." folders once every first digit is busy, so the trees (and the
// commits, with the same dates) come out with git's hashes.
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <tuple>
#include <vector>

#include "nxsh.hpp"
#include "nxsh_cmd.hpp"
#include "nxsh_git.hpp"
#include "nxsh_git_internal.hpp"
#include "util.hpp"
#include "vfs.hpp"

namespace oc::nxsh::git {

namespace {

const char kDefaultRef[] = "refs/notes/commits";

bool is_hex(const std::string& s) {
    if (s.empty()) return false;
    for (char ch : s)
        if (!isxdigit((unsigned char)ch)) return false;
    return true;
}

bool null_oid(const git_oid& o) { return git_oid_is_zero(&o); }

std::vector<vfs::Entry> entries(const std::string& dir) {
    std::vector<vfs::Entry> v;
    vfs::list_dir(dir, v);
    return v;
}

// Lines as git's strbuf_getline reads them: no empty one after the last newline.
std::vector<std::string> input_lines(const std::string& in) {
    std::vector<std::string> v;
    size_t at = 0;
    while (at < in.size()) {
        size_t e = in.find('\n', at);
        if (e == std::string::npos) {
            v.push_back(in.substr(at));
            break;
        }
        v.push_back(in.substr(at, e - at));
        at = e + 1;
    }
    return v;
}

git_oid zero_oid() {
    git_oid z;
    memset(&z, 0, sizeof z);
    return z;
}

// A notes tree in memory: each annotated object (40 hex digits) and its
// note's blob, and whatever else the tree holds, which is kept as it is.
struct Notes {
    std::string ref;
    std::map<std::string, git_oid> notes;
    std::map<std::string, std::pair<uint32_t, git_oid>> others;
    bool dirty = false;
};

void load_tree(Git& g, git_tree* t, const std::string& prefix, const std::string& dir, Notes& n) {
    size_t plen = prefix.size() / 2;
    for (size_t i = 0; i < git_tree_entrycount(t); i++) {
        const git_tree_entry* e = git_tree_entry_byindex(t, i);
        std::string name = git_tree_entry_name(e);
        git_filemode_t m = git_tree_entry_filemode(e);
        bool reg = m == GIT_FILEMODE_BLOB || m == GIT_FILEMODE_BLOB_EXECUTABLE;
        if (plen < 20 && name.size() == 2 * (20 - plen) && reg && is_hex(name)) {
            n.notes[to_lower(prefix + name)] = *git_tree_entry_id(e);
            continue;
        }
        if (name.size() == 2 && m == GIT_FILEMODE_TREE && is_hex(name)) {
            G<git_tree> sub;
            if (git_tree_lookup(sub.out(), g.repo, git_tree_entry_id(e)) == 0)
                load_tree(g, sub.get(), prefix + name, dir + name + "/", n);
            continue;
        }
        n.others[dir + name] = {(uint32_t)m, *git_tree_entry_id(e)};
    }
}

// The notes in a commit (or tree) named by spec; empty when it names nothing.
void load_spec(Git& g, const std::string& spec, Notes& n) {
    G<git_object> o;
    if (git_revparse_single(o.out(), g.repo, spec.c_str()) < 0) return;
    G<git_object> t;
    if (git_object_peel(t.out(), o.get(), GIT_OBJECT_TREE) < 0) return;
    load_tree(g, (git_tree*)t.get(), "", "", n);
}

void load_oid_tree(Git& g, const git_oid& tree, Notes& n) {
    G<git_tree> t;
    if (git_tree_lookup(t.out(), g.repo, &tree) == 0) load_tree(g, t.get(), "", "", n);
}

// ── writing a notes tree, with git's fan-out ──

struct TNode {
    std::map<std::string, TNode> dirs;
    std::map<std::string, std::pair<uint32_t, git_oid>> files;
};

using NoteList = std::vector<std::pair<std::string, git_oid>>;

int nibble(const std::string& k, int n) {
    char ch = k[n];
    return ch <= '9' ? ch - '0' : ch - 'a' + 10;
}

void put_leaf(TNode& root, const std::string& key, const git_oid& id, int fanout) {
    TNode* t = &root;
    int at = 0;
    for (int f = 0; f < fanout; f++, at += 2) t = &t->dirs[key.substr(at, 2)];
    t->files[key.substr(at)] = {GIT_FILEMODE_BLOB, id};
}

// git keeps notes in a tree of 16-way nodes, a note at the first level where
// it is alone; a folder level is added where all 16 slots of a node at an
// even level hold more than one note.
void place(const NoteList& v, size_t lo, size_t hi, int n, int fanout, TNode& root) {
    size_t start[17];
    size_t at = lo;
    for (int d = 0; d < 16; d++) {
        start[d] = at;
        while (at < hi && nibble(v[at].first, n) == d) at++;
    }
    start[16] = hi;
    if (n % 2 == 0 && n <= 2 * fanout) {
        bool all = true;
        for (int d = 0; d < 16 && all; d++)
            if (start[d + 1] - start[d] < 2) all = false;
        if (all) fanout++;
    }
    for (int d = 0; d < 16; d++) {
        size_t cnt = start[d + 1] - start[d];
        if (cnt == 1) put_leaf(root, v[start[d]].first, v[start[d]].second, fanout);
        else if (cnt > 1) place(v, start[d], start[d + 1], n + 1, fanout, root);
    }
}

bool write_tnode(Git& g, TNode& t, git_oid& out) {
    G<git_treebuilder> b;
    if (git_treebuilder_new(b.out(), g.repo, nullptr) < 0) return false;
    for (auto& d : t.dirs) {
        git_oid sub;
        if (!write_tnode(g, d.second, sub)) return false;
        if (git_treebuilder_insert(nullptr, b.get(), d.first.c_str(), &sub, GIT_FILEMODE_TREE) < 0) return false;
    }
    for (auto& f : t.files)
        if (git_treebuilder_insert(nullptr, b.get(), f.first.c_str(), &f.second.second, (git_filemode_t)f.second.first) < 0)
            return false;
    return git_treebuilder_write(&out, b.get()) == 0;
}

bool write_notes_tree(Git& g, const Notes& n, git_oid& out) {
    NoteList v(n.notes.begin(), n.notes.end());
    TNode root;
    if (!v.empty()) place(v, 0, v.size(), 0, 0, root);
    for (auto& o : n.others) {
        TNode* t = &root;
        std::vector<std::string> parts = split(o.first, '/');
        for (size_t i = 0; i + 1 < parts.size(); i++) t = &t->dirs[parts[i]];
        t->files[parts.back()] = o.second;
    }
    return write_tnode(g, root, out);
}

bool ref_oid(Git& g, const std::string& ref, git_oid& out) {
    G<git_reference> r, res;
    if (git_reference_lookup(r.out(), g.repo, ref.c_str()) < 0) return false;
    if (git_reference_resolve(res.out(), r.get()) < 0) return false;
    git_oid_cpy(&out, git_reference_target(res.get()));
    return true;
}

// A commit of the notes tree: its parents given, or the ref's commit.
bool create_notes_commit(Git& g, const Notes& n, const std::vector<git_oid>* parents, const std::string& msg, git_oid& out) {
    git_oid tree;
    if (!write_notes_tree(g, n, tree)) {
        g.fatal("Failed to write notes tree to database");
        return false;
    }
    std::vector<git_oid> ps;
    if (parents) {
        ps = *parents;
    } else {
        git_oid p;
        if (ref_oid(g, n.ref, p)) ps.push_back(p);
    }
    G<git_signature> au, co;
    if (!g.signature(false, au) || !g.signature(true, co)) return false;
    G<git_tree> t;
    if (git_tree_lookup(t.out(), g.repo, &tree) < 0) return g.gfail(), false;
    std::vector<G<git_commit>> pc(ps.size());
    std::vector<const git_commit*> pp;
    for (size_t i = 0; i < ps.size(); i++) {
        if (git_commit_lookup(pc[i].out(), g.repo, &ps[i]) < 0) {
            g.fatal("Failed to find/parse commit " + n.ref);
            return false;
        }
        pp.push_back(pc[i].get());
    }
    if (git_commit_create(&out, g.repo, nullptr, au.get(), co.get(), nullptr, msg.c_str(), t.get(), pp.size(),
                          pp.empty() ? nullptr : pp.data()) < 0) {
        g.fatal("Failed to commit notes tree to database");
        return false;
    }
    return true;
}

bool set_ref(Git& g, const std::string& ref, const git_oid& id, const std::string& logmsg) {
    G<git_reference> r;
    g.c.before_write(g.commondir + "/" + ref);
    if (git_reference_create(r.out(), g.repo, ref.c_str(), &id, 1, logmsg.empty() ? nullptr : logmsg.c_str()) < 0) {
        g.gfail();
        return false;
    }
    return true;
}

// git's commit_notes: nothing when the tree wasn't touched.
bool commit_notes(Git& g, Notes& n, std::string msg) {
    if (!n.dirty) return true;
    if (msg.empty() || msg.back() != '\n') msg += "\n";
    git_oid cm;
    if (!create_notes_commit(g, n, nullptr, msg, cm)) return false;
    msg.pop_back();
    return set_ref(g, n.ref, cm, "notes: " + msg);
}

// ── changing a notes tree ──

std::string blob_text(Git& g, const git_oid& id, bool* is_blob = nullptr) {
    G<git_object> o;
    if (is_blob) *is_blob = false;
    if (git_object_lookup(o.out(), g.repo, &id, GIT_OBJECT_ANY) < 0) return "";
    if (git_object_type(o.get()) != GIT_OBJECT_BLOB) return "";
    if (is_blob) *is_blob = true;
    git_blob* b = (git_blob*)o.get();
    return std::string((const char*)git_blob_rawcontent(b), (size_t)git_blob_rawsize(b));
}

bool write_blob(Git& g, const std::string& s, git_oid& out) {
    return git_blob_create_from_buffer(&out, g.repo, s.data(), s.size()) == 0;
}

// The combine functions: cur becomes the result (zero: the note goes).
using Combine = int (*)(Git&, git_oid&, const git_oid&);

int combine_overwrite(Git&, git_oid& cur, const git_oid& nw) {
    cur = nw;
    return 0;
}

int combine_ignore(Git&, git_oid&, const git_oid&) { return 0; }

int combine_concatenate(Git& g, git_oid& cur, const git_oid& nw) {
    bool nb = false, cb = false;
    std::string ns = null_oid(nw) ? "" : blob_text(g, nw, &nb);
    if (ns.empty() || !nb) return 0;
    std::string cs = null_oid(cur) ? "" : blob_text(g, cur, &cb);
    if (cs.empty() || !cb) {
        cur = nw;
        return 0;
    }
    if (cs.back() == '\n') cs.pop_back();
    return write_blob(g, cs + "\n\n" + ns, cur) ? 0 : -1;
}

int combine_cat_sort_uniq(Git& g, git_oid& cur, const git_oid& nw) {
    std::vector<std::string> lines;
    const git_oid* both[] = {&cur, &nw};
    for (const git_oid* id : both) {
        if (null_oid(*id)) continue;
        bool b = false;
        std::string s = blob_text(g, *id, &b);
        if (!b) return 1;
        for (auto& l : split(s, '\n'))
            if (!l.empty()) lines.push_back(l);
    }
    std::sort(lines.begin(), lines.end());
    lines.erase(std::unique(lines.begin(), lines.end()), lines.end());
    std::string out;
    for (auto& l : lines) out += l + "\n";
    return write_blob(g, out, cur) ? 0 : 1;
}

Combine combine_by_name(const std::string& v) {
    if (v == "overwrite") return combine_overwrite;
    if (v == "ignore") return combine_ignore;
    if (v == "concatenate") return combine_concatenate;
    if (v == "cat_sort_uniq") return combine_cat_sort_uniq;
    return nullptr;
}

int add_note(Git& g, Notes& n, const std::string& key, const git_oid& val, Combine combine) {
    n.dirty = true;
    auto it = n.notes.find(key);
    if (it == n.notes.end()) {
        if (!null_oid(val)) n.notes[key] = val;
        return 0;
    }
    if (git_oid_equal(&it->second, &val)) return 0;
    git_oid cur = it->second;
    int ret = combine(g, cur, val);
    if (!ret && null_oid(cur)) n.notes.erase(it);
    else if (!ret) it->second = cur;
    return ret;
}

int remove_note(Notes& n, const std::string& key) {
    auto it = n.notes.find(key);
    if (it == n.notes.end()) return 1;
    n.notes.erase(it);
    n.dirty = true;
    return 0;
}

const git_oid* get_note(const Notes& n, const std::string& key) {
    auto it = n.notes.find(key);
    return it == n.notes.end() ? nullptr : &it->second;
}

int copy_note(Git& g, Notes& n, const std::string& from, const std::string& to, bool force, Combine combine) {
    const git_oid* note = get_note(n, from);
    const git_oid* existing = get_note(n, to);
    if (!force && existing) return 1;
    if (note) {
        git_oid v = *note;
        return add_note(g, n, to, v, combine);
    }
    if (existing) return add_note(g, n, to, zero_oid(), combine);
    return 0;
}

// ── which refs ──

std::string env_of(Git& g, const char* name, bool* set = nullptr) {
    bool s = g.c.sh->isset(name);
    if (set) *set = s;
    return s ? g.c.sh->get(name) : std::string();
}

bool has_glob_specials(const std::string& s) { return s.find_first_of("*?[\\") != std::string::npos; }

void expand_notes_ref(std::string& r) {
    if (starts_with(r, "refs/notes/")) return;
    if (starts_with(r, "notes/")) r = "refs/" + r;
    else r = "refs/notes/" + r;
}

// git's string_list_add_refs_by_glob.
void add_refs_by_glob(Git& g, std::vector<std::string>& list, const std::string& glob) {
    auto add = [&](const std::string& r) {
        if (std::find(list.begin(), list.end(), r) == list.end()) list.push_back(r);
    };
    if (has_glob_specials(glob)) {
        std::string pat = starts_with(glob, "refs/") ? glob : "refs/" + glob;
        for (auto& r : refs_matching(g, pat)) add(r);
        return;
    }
    G<git_object> o(g.rev(glob));
    if (!o) g.warning("notes ref " + glob + " is invalid");
    add(glob);
}

void add_refs_colon(Git& g, std::vector<std::string>& list, const std::string& s) {
    for (auto& part : split(s, ':'))
        if (!part.empty()) add_refs_by_glob(g, list, part);
}

const char kUsage[] =
    "usage: git notes [--ref <notes-ref>] [list [<object>]]\n"
    "   or: git notes [--ref <notes-ref>] add [-f] [--allow-empty] [--[no-]separator|--separator=<paragraph-break>] "
    "[--[no-]stripspace] [-m <msg> | -F <file> | (-c | -C) <object>] [<object>]\n"
    "   or: git notes [--ref <notes-ref>] copy [-f] <from-object> <to-object>\n"
    "   or: git notes [--ref <notes-ref>] append [--allow-empty] [--[no-]separator|--separator=<paragraph-break>] "
    "[--[no-]stripspace] [-m <msg> | -F <file> | (-c | -C) <object>] [<object>]\n"
    "   or: git notes [--ref <notes-ref>] edit [--allow-empty] [<object>]\n"
    "   or: git notes [--ref <notes-ref>] show [<object>]\n"
    "   or: git notes [--ref <notes-ref>] merge [-v | -q] [-s <strategy>] <notes-ref>\n"
    "   or: git notes merge --commit [-v | -q]\n"
    "   or: git notes merge --abort [-v | -q]\n"
    "   or: git notes [--ref <notes-ref>] remove [<object>...]\n"
    "   or: git notes [--ref <notes-ref>] prune [-n] [-v]\n"
    "   or: git notes [--ref <notes-ref>] get-ref\n"
    "\n"
    "    --[no-]ref <notes-ref>\n"
    "                          use notes from <notes-ref>\n"
    "\n";

const char kMsgOpts[] =
    "    -m, --message <message>\n"
    "                          note contents as a string\n"
    "    -F, --file <file>     note contents in a file\n"
    "    -c, --reedit-message <object>\n"
    "                          reuse and edit specified note object\n"
    "    -C, --reuse-message <object>\n"
    "                          reuse specified note object\n"
    "    --[no-]allow-empty    allow storing empty note\n";
const char kSepOpts[] =
    "    --[no-]separator[=<paragraph-break>]\n"
    "                          insert <paragraph-break> between paragraphs\n"
    "    --[no-]stripspace     remove unnecessary whitespace\n"
    "\n";

std::string add_usage() {
    return std::string("usage: git notes add [<options>] [<object>]\n\n") + kMsgOpts +
           "    -f, --[no-]force      replace existing notes\n" + kSepOpts;
}
std::string append_usage() { return std::string("usage: git notes append [<options>] [<object>]\n\n") + kMsgOpts + kSepOpts; }
std::string edit_usage() { return std::string("usage: git notes edit [<object>]\n\n") + kMsgOpts + kSepOpts; }
const char kListUsage[] = "usage: git notes [list [<object>]]\n\n";
const char kShowUsage[] = "usage: git notes show [<object>]\n\n";
const char kGetRefUsage[] = "usage: git notes get-ref\n\n";
const char kCopyUsage[] =
    "usage: git notes copy [<options>] <from-object> <to-object>\n"
    "   or: git notes copy --stdin [<from-object> <to-object>]...\n"
    "\n"
    "    -f, --[no-]force      replace existing notes\n"
    "    --[no-]stdin          read objects from stdin\n"
    "    --[no-]for-rewrite <command>\n"
    "                          load rewriting config for <command> (implies --stdin)\n"
    "\n";
const char kRemoveUsage[] =
    "usage: git notes remove [<object>]\n"
    "\n"
    "    --[no-]ignore-missing attempt to remove non-existent note is not an error\n"
    "    --[no-]stdin          read object names from the standard input\n"
    "\n";
const char kPruneUsage[] =
    "usage: git notes prune [<options>]\n"
    "\n"
    "    -n, --[no-]dry-run    do not remove, show only\n"
    "    -v, --[no-]verbose    report pruned notes\n"
    "\n";
const char kMergeUsage[] =
    "usage: git notes merge [<options>] <notes-ref>\n"
    "   or: git notes merge --commit [<options>]\n"
    "   or: git notes merge --abort [<options>]\n"
    "\n"
    "General options\n"
    "    -v, --[no-]verbose    be more verbose\n"
    "    -q, --[no-]quiet      be more quiet\n"
    "\n"
    "Merge options\n"
    "    -s, --[no-]strategy <strategy>\n"
    "                          resolve notes conflicts using the given strategy "
    "(manual/ours/theirs/union/cat_sort_uniq)\n"
    "\n"
    "Committing unmerged notes\n"
    "    --commit              finalize notes merge by committing unmerged notes\n"
    "\n"
    "Aborting notes merge resolution\n"
    "    --abort               abort notes merge\n"
    "\n";

struct Die {
    int code;
};

// One option of a subcommand, as git's parse-options takes it.
struct Opt {
    char s;              // short name, or 0
    const char* l;       // long name, or nullptr
    int arg;             // 0 none, 1 required, 2 optional (only as --l=value)
    bool neg;            // --no-<l> allowed
    int id;
};

// What the subcommand's options came to: (id, value, negated) in order, and
// the other words. False when git would print its usage (done here).
struct Parsed {
    std::vector<std::tuple<int, std::string, bool>> opts;
    std::vector<std::string> args;
};

struct NotesCmd {
    Git& g;
    std::string ref_override;
    bool ref_set = false;

    explicit NotesCmd(Git& gi) : g(gi) {}

    [[noreturn]] void die(const std::string& m) {
        g.fatal(m);
        throw Die{128};
    }
    [[noreturn]] void usage(const std::string& u, const std::string& msg = "") {
        if (!msg.empty()) g.c.err += "error: " + msg + "\n";
        g.c.err += u;
        throw Die{129};
    }
    int error(const std::string& m) {
        g.c.err += "error: " + m + "\n";
        return 1;
    }

    Parsed parse(const std::vector<std::string>& a, const std::vector<Opt>& spec, const std::string& u) {
        Parsed p;
        bool dd = false;
        for (size_t i = 0; i < a.size(); i++) {
            const std::string& s = a[i];
            if (dd || s.size() < 2 || s[0] != '-') {
                p.args.push_back(s);
                continue;
            }
            if (s == "--") {
                dd = true;
                continue;
            }
            if (s == "-h" || s == "--help") {
                g.c.out += u;
                throw Die{129};
            }
            if (s[1] == '-') {
                std::string name = s.substr(2), val;
                bool has_val = false;
                size_t eq = name.find('=');
                if (eq != std::string::npos) {
                    val = name.substr(eq + 1);
                    name = name.substr(0, eq);
                    has_val = true;
                }
                bool neg = false;
                const Opt* o = nullptr;
                for (auto& x : spec)
                    if (x.l && name == x.l) o = &x;
                if (!o && starts_with(name, "no-"))
                    for (auto& x : spec)
                        if (x.l && x.neg && name.substr(3) == x.l) o = &x, neg = true;
                if (!o) usage(u, "unknown option `" + name + "'");
                if (neg || o->arg == 0) {
                    if (has_val) usage(u, "option `" + name + "' takes no value");
                    p.opts.emplace_back(o->id, "", neg);
                    continue;
                }
                if (o->arg == 1 && !has_val) {
                    if (i + 1 >= a.size()) usage(u, "option `" + name + "' requires a value");
                    val = a[++i];
                    has_val = true;
                }
                p.opts.emplace_back(o->id, has_val ? val : std::string("\x01"), false);
                continue;
            }
            for (size_t k = 1; k < s.size(); k++) {
                const Opt* o = nullptr;
                for (auto& x : spec)
                    if (x.s == s[k]) o = &x;
                if (!o) usage(u, std::string("unknown switch `") + s[k] + "'");
                if (o->arg == 0) {
                    p.opts.emplace_back(o->id, "", false);
                    continue;
                }
                std::string val = s.substr(k + 1);
                if (val.empty()) {
                    if (i + 1 >= a.size()) usage(u, std::string("switch `") + s[k] + "' requires a value");
                    val = a[++i];
                }
                p.opts.emplace_back(o->id, val, false);
                break;
            }
        }
        return p;
    }

    std::string default_ref() {
        if (ref_set) return ref_override;
        bool set = false;
        std::string e = env_of(g, "GIT_NOTES_REF", &set);
        if (set) return e;
        std::string c = g.cfg_str("core.notesRef");
        return c.empty() ? kDefaultRef : c;
    }

    Notes check(const std::string& sub, bool writable) {
        (void)writable;
        Notes n;
        n.ref = default_ref();
        if (!starts_with(n.ref, "refs/notes/")) die("refusing to " + sub + " notes in " + n.ref + " (outside of refs/notes/)");
        load_spec(g, n.ref, n);
        return n;
    }

    git_oid resolve(const std::string& spec) {
        git_oid id;
        if (spec.size() == GIT_OID_HEXSZ && is_hex(spec) && git_oid_fromstr(&id, spec.c_str()) == 0) return id;
        G<git_object> o(spec.empty() ? nullptr : g.rev(spec));
        if (!o) die("failed to resolve '" + spec + "' as a valid ref.");
        return *git_object_id(o.get());
    }
    bool try_resolve(const std::string& spec, git_oid& id) {
        if (spec.size() == GIT_OID_HEXSZ && is_hex(spec) && git_oid_fromstr(&id, spec.c_str()) == 0) return true;
        G<git_object> o(spec.empty() ? nullptr : g.rev(spec));
        if (!o) return false;
        id = *git_object_id(o.get());
        return true;
    }

    // ── the note's text: -m, -F, -c, -C, and the editor ──

    struct Data {
        std::vector<std::pair<std::string, bool>> msgs;   // text, stripspace
        int stripspace = -1;
        bool use_editor = false, given = false;
        std::string buf;
    };
    bool has_sep = true;
    std::string sep = "\n";

    void separate(std::string& buf) {
        if (!has_sep) return;
        if (!sep.empty() && sep.back() == '\n') buf += sep;
        else buf += sep + "\n";
    }

    void reuse(Data& d, const std::string& spec, bool edit) {
        git_oid id;
        if (!try_resolve(spec, id)) die("failed to resolve '" + spec + "' as a valid ref.");
        G<git_object> o;
        if (git_object_lookup(o.out(), g.repo, &id, GIT_OBJECT_ANY) < 0) die("failed to read object '" + spec + "'.");
        if (git_object_type(o.get()) != GIT_OBJECT_BLOB) die("cannot read note data from non-blob object '" + spec + "'.");
        git_blob* b = (git_blob*)o.get();
        d.msgs.emplace_back(std::string((const char*)git_blob_rawcontent(b), (size_t)git_blob_rawsize(b)), false);
        if (edit) d.use_editor = true;
    }

    void read_file(Data& d, const std::string& f) {
        std::string s;
        if (f == "-") {
            s = *g.c.in;
        } else {
            // git reads it from the top of the work tree, where it runs.
            std::string base = g.workdir.empty() ? g.cwd : g.workdir;
            std::string p = vfs::normalize(base, f);
            if (!vfs::is_file(p) || !g.c.read_input(p, s))
                die("could not open or read '" + f + "': No such file or directory");
        }
        d.msgs.emplace_back(s, true);
    }

    void concat(Data& d) {
        for (auto& m : d.msgs) {
            if (!d.buf.empty()) separate(d.buf);
            d.buf += m.first;
            if ((d.stripspace == -1 && m.second) || d.stripspace == 1) d.buf = clean_message(d.buf, false);
        }
        d.given = !d.buf.empty();
    }

    // What git show --stat --no-notes prints for the object, commented out.
    std::string commented_object(const git_oid& id) {
        std::string keep_out, keep_err;
        keep_out.swap(g.c.out);
        keep_err.swap(g.c.err);
        bool tty = g.c.tty, col = g.color;
        g.c.tty = false;
        g.color = false;
        g.cmd_log({"--stat", "--no-notes", g.hex(&id)}, true);
        g.c.tty = tty;
        g.color = col;
        std::string shown;
        shown.swap(g.c.out);
        g.c.out.swap(keep_out);
        g.c.err.swap(keep_err);
        std::string o;
        size_t at = 0;
        while (at < shown.size()) {
            size_t e = shown.find('\n', at);
            size_t end = e == std::string::npos ? shown.size() : e + 1;
            std::string l = shown.substr(at, end - at);
            o += (l[0] == '\n' || l[0] == '\t') ? "#" + l : "# " + l;
            at = end;
        }
        if (!o.empty() && o.back() != '\n') o += "\n";
        return o;
    }

    std::string edit_path;

    void prepare(const git_oid& object, Data& d, const git_oid* old_note) {
        if (!d.use_editor && d.given) return;
        std::string f;
        if (d.given) f = d.buf;
        else if (old_note) f = blob_text(g, *old_note);
        f += "\n#\n# Write/edit the notes for the following object:\n#\n";
        f += commented_object(object);
        edit_path = g.gitdir + "/NOTES_EDITMSG";
        g.c.before_write(edit_path);
        vfs::write_file(edit_path, f);
        d.buf.clear();
        if (launch_editor(g, edit_path) != 0) die("please supply the note contents using either -m or -F option");
        std::string s;
        if (!g.c.read_input(edit_path, s)) s.clear();
        d.buf = d.stripspace ? clean_message(s, true) : s;
    }
    void done_editing() {
        if (!edit_path.empty()) vfs::remove_file(edit_path);
        edit_path.clear();
    }

    enum { kM = 1, kF, kc, kC, kAllowEmpty, kForce, kSep, kStrip };

    std::vector<Opt> msg_spec(bool force) {
        std::vector<Opt> v = {{'m', "message", 1, false, kM},          {'F', "file", 1, false, kF},
                              {'c', "reedit-message", 1, false, kc},   {'C', "reuse-message", 1, false, kC},
                              {0, "allow-empty", 0, true, kAllowEmpty}, {0, "separator", 2, true, kSep},
                              {0, "stripspace", 0, true, kStrip}};
        if (force) v.push_back({'f', "force", 0, true, kForce});
        return v;
    }

    // Applies -m/-F/-c/-C and the rest in order; returns the words left.
    std::vector<std::string> msg_options(const std::vector<std::string>& a, Data& d, bool& allow_empty, bool* force,
                                         const std::string& u) {
        Parsed p = parse(a, msg_spec(force != nullptr), u);
        for (auto& o : p.opts) {
            int id = std::get<0>(o);
            const std::string& v = std::get<1>(o);
            bool neg = std::get<2>(o);
            if (id == kM) d.msgs.emplace_back(v, true);
            else if (id == kF) read_file(d, v);
            else if (id == kc) reuse(d, v, true);
            else if (id == kC) reuse(d, v, false);
            else if (id == kAllowEmpty) allow_empty = !neg;
            else if (id == kForce) *force = !neg;
            else if (id == kStrip) d.stripspace = neg ? 0 : 1;
            else if (id == kSep) {
                if (neg) has_sep = false;
                else has_sep = true, sep = v == "\x01" ? "\n" : v;
            }
        }
        return p.args;
    }

    // ── the subcommands ──

    int list(const std::vector<std::string>& a) {
        Parsed p = parse(a, {}, kListUsage);
        if (p.args.size() > 1) usage(kListUsage, "too many arguments");
        Notes n = check("list", false);
        if (!p.args.empty()) {
            git_oid id = resolve(p.args[0]);
            const git_oid* note = get_note(n, g.hex(&id));
            if (!note) return error("no note found for object " + g.hex(&id) + ".");
            g.c.out += g.hex(note) + "\n";
            return 0;
        }
        for (auto& e : n.notes) g.c.out += g.hex(&e.second) + " " + e.first + "\n";
        return 0;
    }

    int add(const std::vector<std::string>& a) {
        Data d;
        bool allow_empty = false, force = false;
        std::string u = add_usage();
        std::vector<std::string> args = msg_options(a, d, allow_empty, &force, u);
        if (args.size() > 1) usage(u, "too many arguments");
        concat(d);
        std::string object_ref = args.empty() ? "HEAD" : args[0];
        git_oid object = resolve(object_ref);
        Notes n = check("add", true);
        std::string key = g.hex(&object);
        const git_oid* note = get_note(n, key);
        git_oid old;
        if (note) {
            old = *note;
            if (!force) {
                if (d.given)
                    return error("Cannot add notes. Found existing notes for object " + key +
                                 ". Use '-f' to overwrite existing notes");
                // git's add turns into edit when no message is given.
                return append_edit("edit", args);
            }
            g.c.err += "Overwriting existing notes for object " + key + "\n";
        }
        prepare(object, d, note ? &old : nullptr);
        if (!d.buf.empty() || allow_empty) {
            git_oid nb;
            if (!write_blob(g, d.buf, nb)) return g.gfail();
            add_note(g, n, key, nb, combine_overwrite);
            if (!commit_notes(g, n, "Notes added by 'git notes add'")) return 128;
        } else {
            g.c.err += "Removing note for object " + key + "\n";
            remove_note(n, key);
            if (!commit_notes(g, n, "Notes removed by 'git notes add'")) return 128;
        }
        done_editing();
        return 0;
    }

    int append_edit(const std::string& what, const std::vector<std::string>& a) {
        Data d;
        bool allow_empty = false;
        bool edit = what == "edit";
        std::string u = edit ? edit_usage() : append_usage();
        std::vector<std::string> args = msg_options(a, d, allow_empty, nullptr, u);
        if (args.size() > 1) usage(u, "too many arguments");
        concat(d);
        if (d.given && edit)
            g.c.err += "The -m/-F/-c/-C options have been deprecated for the 'edit' subcommand.\n"
                       "Please use 'git notes add -f -m/-F/-c/-C' instead.\n";
        std::string object_ref = args.empty() ? "HEAD" : args[0];
        git_oid object = resolve(object_ref);
        Notes n = check(what, true);
        std::string key = g.hex(&object);
        const git_oid* note = get_note(n, key);
        git_oid old;
        if (note) old = *note;
        prepare(object, d, edit && note ? &old : nullptr);
        if (note && !edit) {
            std::string prev = blob_text(g, old);
            std::string buf = prev;
            if (!d.buf.empty() && !prev.empty()) separate(buf);
            d.buf = buf + d.buf;
        }
        std::string logmsg;
        if (!d.buf.empty() || allow_empty) {
            git_oid nb;
            if (!write_blob(g, d.buf, nb)) return g.gfail();
            add_note(g, n, key, nb, combine_overwrite);
            logmsg = "Notes added by 'git notes " + what + "'";
        } else {
            g.c.err += "Removing note for object " + key + "\n";
            remove_note(n, key);
            logmsg = "Notes removed by 'git notes " + what + "'";
        }
        if (!commit_notes(g, n, logmsg)) return 128;
        done_editing();
        return 0;
    }

    int show(const std::vector<std::string>& a) {
        Parsed p = parse(a, {}, kShowUsage);
        if (p.args.size() > 1) usage(kShowUsage, "too many arguments");
        std::string object_ref = p.args.empty() ? "HEAD" : p.args[0];
        git_oid object = resolve(object_ref);
        Notes n = check("show", false);
        const git_oid* note = get_note(n, g.hex(&object));
        if (!note) return error("no note found for object " + g.hex(&object) + ".");
        return g.cmd_log({g.hex(note)}, true);
    }

    // The rewrite settings for git commit --amend and rebase (and copy --for-rewrite).
    struct Rewrite {
        std::vector<Notes> trees;
        Combine combine = combine_concatenate;
    };
    bool init_rewrite(const std::string& cmd, Rewrite& rw) {
        bool mode_env = false, refs_env = false;
        std::string me = env_of(g, "GIT_NOTES_REWRITE_MODE", &mode_env);
        std::string re = env_of(g, "GIT_NOTES_REWRITE_REF", &refs_env);
        std::vector<std::string> refs;
        if (mode_env) {
            Combine c = combine_by_name(me);
            if (c) rw.combine = c;
            else error("Bad GIT_NOTES_REWRITE_MODE value: '" + me + "'");
        }
        if (refs_env) add_refs_colon(g, refs, re);
        bool enabled = g.cfg_bool("notes.rewrite." + cmd, true);
        if (!mode_env) {
            std::string m = g.cfg_str("notes.rewriteMode");
            if (!m.empty()) {
                Combine c = combine_by_name(m);
                if (c) rw.combine = c;
                else error("Bad notes.rewriteMode value: '" + m + "'");
            }
        }
        if (!refs_env)
            for (auto& v : g.cfg_multi("notes.rewriteRef")) {
                if (starts_with(v, "refs/notes/")) add_refs_by_glob(g, refs, v);
                else g.warning("Refusing to rewrite notes in " + v + " (outside of refs/notes/)");
            }
        if (!enabled || refs.empty()) return false;
        for (auto& r : refs) {
            Notes n;
            n.ref = r;
            load_spec(g, r, n);
            rw.trees.push_back(std::move(n));
        }
        return true;
    }

    int copy_stdin(bool force, const std::string* rewrite_cmd, const std::string& input,
                   const std::string& msg = "Notes added by 'git notes copy'") {
        Rewrite rw;
        Notes t;
        if (rewrite_cmd) {
            if (!init_rewrite(*rewrite_cmd, rw)) return 0;
        } else {
            t.ref = default_ref();
            load_spec(g, t.ref, t);
        }
        int ret = 0;
        for (auto& line : input_lines(input)) {
            size_t sp = line.find(' ');
            if (sp == std::string::npos) die("malformed input line: '" + line + "'.");
            std::string a = trim_right(line.substr(0, sp)), b = trim_right(line.substr(sp + 1));
            size_t sp2 = b.find(' ');
            if (sp2 != std::string::npos) b = trim_right(b.substr(0, sp2));
            git_oid from, to;
            if (!try_resolve(a, from)) die("failed to resolve '" + a + "' as a valid ref.");
            if (!try_resolve(b, to)) die("failed to resolve '" + b + "' as a valid ref.");
            int err = 0;
            if (rewrite_cmd) {
                for (auto& tr : rw.trees) err = copy_note(g, tr, g.hex(&from), g.hex(&to), true, rw.combine) || err;
            } else {
                err = copy_note(g, t, g.hex(&from), g.hex(&to), force, combine_overwrite);
            }
            if (err) {
                error("failed to copy notes from '" + a + "' to '" + b + "'");
                ret = 1;
            }
        }
        if (rewrite_cmd) {
            for (auto& tr : rw.trees)
                if (!commit_notes(g, tr, msg)) return 128;
        } else if (!commit_notes(g, t, msg)) {
            return 128;
        }
        return ret;
    }

    int copy(const std::vector<std::string>& a) {
        enum { kFo = 1, kStdin, kRewrite };
        Parsed p = parse(a, {{'f', "force", 0, true, kFo}, {0, "stdin", 0, true, kStdin}, {0, "for-rewrite", 1, true, kRewrite}},
                         kCopyUsage);
        bool force = false, from_stdin = false;
        std::string rewrite;
        bool has_rewrite = false;
        for (auto& o : p.opts) {
            int id = std::get<0>(o);
            bool neg = std::get<2>(o);
            if (id == kFo) force = !neg;
            else if (id == kStdin) from_stdin = !neg;
            else if (id == kRewrite) has_rewrite = !neg, rewrite = std::get<1>(o);
        }
        if (from_stdin || has_rewrite) {
            if (!p.args.empty()) usage(kCopyUsage, "too many arguments");
            return copy_stdin(force, has_rewrite ? &rewrite : nullptr, *g.c.in);
        }
        if (p.args.empty()) usage(kCopyUsage, "too few arguments");
        if (p.args.size() > 2) usage(kCopyUsage, "too many arguments");
        git_oid from = resolve(p.args[0]);
        git_oid object = resolve(p.args.size() > 1 ? p.args[1] : "HEAD");
        Notes n = check("copy", true);
        std::string key = g.hex(&object);
        if (get_note(n, key)) {
            if (!force)
                return error("Cannot copy notes. Found existing notes for object " + key +
                             ". Use '-f' to overwrite existing notes");
            g.c.err += "Overwriting existing notes for object " + key + "\n";
        }
        const git_oid* fn = get_note(n, g.hex(&from));
        if (!fn) return error("missing notes on source object " + g.hex(&from) + ". Cannot copy.");
        git_oid v = *fn;
        add_note(g, n, key, v, combine_overwrite);
        return commit_notes(g, n, "Notes added by 'git notes copy'") ? 0 : 128;
    }

    int remove(const std::vector<std::string>& a) {
        enum { kIgnore = 1, kStdin };
        Parsed p = parse(a, {{0, "ignore-missing", 0, true, kIgnore}, {0, "stdin", 0, true, kStdin}}, kRemoveUsage);
        bool ignore = false, from_stdin = false;
        for (auto& o : p.opts) {
            if (std::get<0>(o) == kIgnore) ignore = !std::get<2>(o);
            else from_stdin = !std::get<2>(o);
        }
        Notes n = check("remove", true);
        int retval = 0;
        auto one = [&](const std::string& name) -> int {
            git_oid id;
            if (!try_resolve(name, id)) return error("Failed to resolve '" + name + "' as a valid ref.");
            int st = remove_note(n, g.hex(&id));
            g.c.err += st ? "Object " + name + " has no note\n" : "Removing note for object " + name + "\n";
            return ignore ? 0 : st;
        };
        if (p.args.empty() && !from_stdin) {
            retval = one("HEAD");
        } else {
            for (auto& s : p.args) retval |= one(s);
        }
        if (from_stdin) {
            for (auto& l : input_lines(*g.c.in)) retval |= one(trim_right(l));
        }
        if (!retval && !commit_notes(g, n, "Notes removed by 'git notes remove'")) return 128;
        return retval ? 1 : 0;
    }

    int prune(const std::vector<std::string>& a) {
        enum { kDry = 1, kVerbose };
        Parsed p = parse(a, {{'n', "dry-run", 0, true, kDry}, {'v', "verbose", 0, true, kVerbose}}, kPruneUsage);
        bool dry = false, verbose = false;
        for (auto& o : p.opts) {
            if (std::get<0>(o) == kDry) dry = !std::get<2>(o);
            else verbose = !std::get<2>(o);
        }
        if (!p.args.empty()) usage(kPruneUsage, "too many arguments");
        Notes n = check("prune", true);
        G<git_odb> odb;
        git_repository_odb(odb.out(), g.repo);
        std::vector<std::string> gone;
        for (auto& e : n.notes) {
            git_oid id;
            git_oid_fromstr(&id, e.first.c_str());
            if (!git_odb_exists(odb.get(), &id)) gone.push_back(e.first);
        }
        // git collects them on a list it pushes onto: last first.
        for (auto it = gone.rbegin(); it != gone.rend(); ++it) {
            if (verbose || dry) g.c.out += *it + "\n";
            if (!dry) remove_note(n, *it);
        }
        if (!dry && !commit_notes(g, n, "Notes removed by 'git notes prune'")) return 128;
        return 0;
    }

    int get_ref(const std::vector<std::string>& a) {
        Parsed p = parse(a, {}, kGetRefUsage);
        if (!p.args.empty()) usage(kGetRefUsage, "too many arguments");
        g.c.out += default_ref() + "\n";
        return 0;
    }

    // ── merge ──

    int verbosity = 2;
    std::string local_ref, remote_ref;
    std::string commit_msg;
    bool has_worktree = false;

    std::string gpath(const std::string& name) {
        std::string w = g.workdir;
        while (w.size() > 1 && w.back() == '/') w.pop_back();
        std::string full = g.gitdir + "/" + name;
        if (!w.empty() && g.cwd == w && starts_with(full, w + "/")) return full.substr(w.size() + 1);
        return full;
    }
    std::string wt_dir() { return g.gitdir + "/NOTES_MERGE_WORKTREE"; }

    void check_worktree() {
        if (!has_worktree) {
            std::string d = wt_dir();
            if (vfs::exists(d) && !entries(d).empty())
                die("You have not concluded your previous notes merge (" + gpath("NOTES_MERGE_*") +
                    " exists).\nPlease, use 'git notes merge --commit' or 'git notes merge --abort' to commit/abort "
                    "the previous merge before you start a new notes merge.");
            g.c.before_write(d);
            vfs::mkdirs(d);
            has_worktree = true;
        } else if (!vfs::exists(wt_dir())) {
            die("missing '" + gpath("NOTES_MERGE_WORKTREE") + "'. This should not happen");
        }
    }

    void write_to_worktree(const std::string& key, const std::string& text) {
        std::string p = wt_dir() + "/" + key;
        g.c.before_write(p);
        vfs::write_file(p, text);
    }

    // A three-way merge of the note's text, with conflict markers.
    void merge_in_worktree(const std::string& key, const git_oid& base, const git_oid& local, const git_oid& remote) {
        std::string bs = null_oid(base) ? "" : blob_text(g, base);
        std::string ls = blob_text(g, local), rs = blob_text(g, remote);
        git_merge_file_input bi = GIT_MERGE_FILE_INPUT_INIT, li = GIT_MERGE_FILE_INPUT_INIT, ri = GIT_MERGE_FILE_INPUT_INIT;
        bi.ptr = bs.data();
        bi.size = bs.size();
        li.ptr = ls.data();
        li.size = ls.size();
        ri.ptr = rs.data();
        ri.size = rs.size();
        git_merge_file_options o = GIT_MERGE_FILE_OPTIONS_INIT;
        o.our_label = local_ref.c_str();
        o.their_label = remote_ref.c_str();
        git_merge_file_result r;
        memset(&r, 0, sizeof r);
        std::string out;
        if (git_merge_file(&r, &bi, &li, &ri, &o) == 0 && r.ptr) out.assign(r.ptr, r.len);
        git_merge_file_result_free(&r);
        write_to_worktree(key, out);
    }

    enum Strategy { kManual, kOurs, kTheirs, kUnion, kCatSortUniq };
    Strategy strategy = kManual;

    bool parse_strategy(const std::string& s, Strategy& out) {
        if (s == "manual") out = kManual;
        else if (s == "ours") out = kOurs;
        else if (s == "theirs") out = kTheirs;
        else if (s == "union") out = kUnion;
        else if (s == "cat_sort_uniq") out = kCatSortUniq;
        else return false;
        return true;
    }

    struct Change {
        std::string obj;
        git_oid base, local, remote;
        bool local_set = false;
    };

    int merge_one(Change& p, Notes& t) {
        std::string obj = p.obj;
        switch (strategy) {
        case kOurs:
            if (verbosity >= 2) g.c.out += "Using local notes for " + obj + "\n";
            return 0;
        case kTheirs:
            if (verbosity >= 2) g.c.out += "Using remote notes for " + obj + "\n";
            add_note(g, t, obj, p.remote, combine_overwrite);
            return 0;
        case kUnion:
            if (verbosity >= 2) g.c.out += "Concatenating local and remote notes for " + obj + "\n";
            if (add_note(g, t, obj, p.remote, combine_concatenate)) die("failed to concatenate notes (combine_notes_concatenate)");
            return 0;
        case kCatSortUniq:
            if (verbosity >= 2) g.c.out += "Concatenating unique lines in local and remote notes for " + obj + "\n";
            if (add_note(g, t, obj, p.remote, combine_cat_sort_uniq))
                die("failed to concatenate notes (combine_notes_cat_sort_uniq)");
            return 0;
        case kManual:
            break;
        }
        if (!has_worktree) commit_msg += "\n\nConflicts:\n";
        commit_msg += "\t" + obj + "\n";
        if (verbosity >= 2) g.c.out += "Auto-merging notes for " + obj + "\n";
        check_worktree();
        if (null_oid(p.local)) {
            if (verbosity >= 1)
                g.c.out += "CONFLICT (delete/modify): Notes for object " + obj + " deleted in " + local_ref + " and modified in " +
                           remote_ref + ". Version from " + remote_ref + " left in tree.\n";
            write_to_worktree(obj, blob_text(g, p.remote));
        } else if (null_oid(p.remote)) {
            if (verbosity >= 1)
                g.c.out += "CONFLICT (delete/modify): Notes for object " + obj + " deleted in " + remote_ref + " and modified in " +
                           local_ref + ". Version from " + local_ref + " left in tree.\n";
            write_to_worktree(obj, blob_text(g, p.local));
        } else {
            const char* reason = null_oid(p.base) ? "add/add" : "content";
            if (verbosity >= 1)
                g.c.out += std::string("CONFLICT (") + reason + "): Merge conflict in notes for object " + obj + "\n";
            merge_in_worktree(obj, p.base, p.local, p.remote);
        }
        remove_note(t, obj);
        return 1;
    }

    // git's merge_from_diffs: 1 when merged, -1 with conflicts.
    int merge_from_diffs(const git_oid& base_tree, const git_oid& local_tree, const git_oid& remote_tree, Notes& t) {
        Notes b, l, r;
        load_oid_tree(g, base_tree, b);
        load_oid_tree(g, local_tree, l);
        load_oid_tree(g, remote_tree, r);
        std::set<std::string> keys;
        for (auto& e : b.notes) keys.insert(e.first);
        for (auto& e : r.notes) keys.insert(e.first);
        std::vector<Change> changes;
        auto val = [](const Notes& n, const std::string& k) {
            const git_oid* v = get_note(n, k);
            return v ? *v : zero_oid();
        };
        for (auto& k : keys) {
            Change c;
            c.obj = k;
            c.base = val(b, k);
            c.remote = val(r, k);
            if (git_oid_equal(&c.base, &c.remote)) continue;
            git_oid lv = val(l, k);
            if (!git_oid_equal(&lv, &c.base)) {
                c.local = lv;
                c.local_set = true;
            }
            changes.push_back(c);
        }
        int conflicts = 0;
        for (auto& p : changes) {
            if (p.local_set && git_oid_equal(&p.local, &p.remote)) continue;
            if (!p.local_set) {
                add_note(g, t, p.obj, p.remote, combine_overwrite);
                continue;
            }
            conflicts += merge_one(p, t);
        }
        if (verbosity >= 4)
            g.c.out += "Merge result: " + std::to_string(conflicts) + " unmerged notes and a " +
                       (t.dirty ? "dirty" : "clean") + " notes tree\n";
        return conflicts ? -1 : 1;
    }

    std::string short_hex(const git_oid& id) { return g.hex(&id).substr(0, 7); }

    // git's notes_merge: 0 when the result is an existing commit, 1 when a
    // merge commit was made, -1 with conflicts (a partial commit made).
    int notes_merge(Notes& local_tree, git_oid& result) {
        result = zero_oid();
        git_oid local_oid, remote_oid;
        bool has_local = ref_oid(g, local_ref, local_oid);
        G<git_commit> local, remote;
        if (has_local && git_commit_lookup(local.out(), g.repo, &local_oid) < 0)
            die("Could not parse local commit " + g.hex(&local_oid) + " (" + local_ref + ")");
        bool has_remote = false;
        {
            G<git_object> o(g.rev(remote_ref));
            if (o) {
                has_remote = true;
                remote_oid = *git_object_id(o.get());
                G<git_object> c;
                if (git_object_peel(c.out(), o.get(), GIT_OBJECT_COMMIT) < 0)
                    die("Could not parse remote commit " + g.hex(&remote_oid) + " (" + remote_ref + ")");
                remote_oid = *git_object_id(c.get());
                git_commit_lookup(remote.out(), g.repo, &remote_oid);
            } else if (int valid = 0; git_reference_name_is_valid(&valid, remote_ref.c_str()) < 0 || !valid) {
                die("Failed to resolve remote notes ref '" + remote_ref + "'");
            }
        }
        if (!has_local && !has_remote)
            die("Cannot merge empty notes ref (" + remote_ref + ") into empty notes ref (" + local_ref + ")");
        if (!has_local) {
            result = remote_oid;
            return 0;
        }
        if (!has_remote) {
            result = local_oid;
            return 0;
        }
        git_oidarray bases = {nullptr, 0};
        git_oid base_oid = zero_oid(), base_tree;
        git_oid empty_tree;
        git_oid_fromstr(&empty_tree, "4b825dc642cb6eb9a060e54bf8d69288fbee4904");
        base_tree = empty_tree;
        if (git_merge_bases(&bases, g.repo, &local_oid, &remote_oid) < 0 || bases.count == 0) {
            if (verbosity >= 4) g.c.out += "No merge base found; doing history-less merge\n";
        } else {
            base_oid = bases.ids[0];
            G<git_commit> bc;
            if (git_commit_lookup(bc.out(), g.repo, &base_oid) == 0) base_tree = *git_commit_tree_id(bc.get());
            if (bases.count == 1) {
                if (verbosity >= 4) g.c.out += "One merge base found (" + short_hex(base_oid) + ")\n";
            } else if (verbosity >= 3) {
                g.c.out += "Multiple merge bases found. Using the first (" + short_hex(base_oid) + ")\n";
            }
        }
        git_oidarray_dispose(&bases);
        if (verbosity >= 4)
            g.c.out += "Merging remote commit " + short_hex(remote_oid) + " into local commit " + short_hex(local_oid) +
                       " with merge-base " + short_hex(base_oid) + "\n";
        if (git_oid_equal(&remote_oid, &base_oid)) {
            if (verbosity >= 2) g.c.out += "Already up to date.\n";
            result = local_oid;
            return 0;
        }
        if (git_oid_equal(&local_oid, &base_oid)) {
            if (verbosity >= 2) g.c.out += "Fast-forward\n";
            result = remote_oid;
            return 0;
        }
        int r = merge_from_diffs(base_tree, *git_commit_tree_id(local.get()), *git_commit_tree_id(remote.get()), local_tree);
        std::vector<git_oid> parents = {local_oid, remote_oid};
        if (!create_notes_commit(g, local_tree, &parents, commit_msg, result)) throw Die{128};
        return r;
    }

    bool merge_abort(int& ret) {
        ret = 0;
        for (const char* name : {"NOTES_MERGE_PARTIAL", "NOTES_MERGE_REF"}) {
            std::string p = g.gitdir + "/" + name;
            if (vfs::exists(p)) {
                g.c.before_write(p);
                vfs::remove_file(p);
            }
        }
        std::string d = wt_dir();
        if (verbosity >= 3) g.c.out += "Removing notes merge worktree at " + gpath("NOTES_MERGE_WORKTREE") + "/*\n";
        if (!vfs::is_dir(d)) {
            error("failed to remove 'git notes merge' worktree");
            ret = 1;
            return false;
        }
        std::function<void(const std::string&)> wipe = [&](const std::string& dir) {
            for (auto& e : entries(dir)) {
                std::string p = dir + "/" + e.name;
                if (e.is_dir) {
                    wipe(p);
                    vfs::remove_tree(p);
                } else {
                    g.c.before_write(p);
                    vfs::remove_file(p);
                }
            }
        };
        wipe(d);
        return true;
    }

    int merge_commit() {
        G<git_object> po(g.rev("NOTES_MERGE_PARTIAL"));
        if (!po) die("failed to read ref NOTES_MERGE_PARTIAL");
        G<git_object> pc;
        if (git_object_peel(pc.out(), po.get(), GIT_OBJECT_COMMIT) < 0) die("could not find commit from NOTES_MERGE_PARTIAL.");
        git_commit* partial = (git_commit*)pc.get();
        git_oid parent = zero_oid();
        if (git_commit_parentcount(partial) > 0) parent = *git_commit_parent_id(partial, 0);
        Notes t;
        load_oid_tree(g, *git_commit_tree_id(partial), t);
        G<git_reference> mr;
        if (git_reference_lookup(mr.out(), g.repo, "NOTES_MERGE_REF") < 0 ||
            git_reference_type(mr.get()) != GIT_REFERENCE_SYMBOLIC)
            die("failed to resolve NOTES_MERGE_REF");
        local_ref = git_reference_symbolic_target(mr.get());
        t.ref = local_ref;
        std::string d = wt_dir();
        if (verbosity >= 3) g.c.out += "Committing notes in notes merge worktree at " + gpath("NOTES_MERGE_WORKTREE") + "\n";
        const char* rawmsg = git_commit_message_raw(partial);
        std::string msg = rawmsg ? rawmsg : "";
        if (msg.empty()) die("partial notes commit has empty message");
        if (!vfs::is_dir(d)) die("could not open " + gpath("NOTES_MERGE_WORKTREE") + ": No such file or directory");
        std::vector<std::string> names;
        for (auto& e : entries(d)) names.push_back(e.name);
        std::sort(names.begin(), names.end());
        for (auto& name : names) {
            if (name.size() < GIT_OID_HEXSZ || !is_hex(name.substr(0, GIT_OID_HEXSZ))) {
                if (verbosity >= 3) g.c.out += "Skipping non-SHA1 entry '" + gpath("NOTES_MERGE_WORKTREE") + "/" + name + "'\n";
                continue;
            }
            std::string s;
            if (!g.c.read_input(d + "/" + name, s)) die("Failed to stat '" + d + "/" + name + "'");
            git_oid b;
            if (!write_blob(g, s, b)) die("Failed to write blob object from '" + d + "/" + name + "'");
            std::string key = to_lower(name.substr(0, GIT_OID_HEXSZ));
            add_note(g, t, key, b, combine_overwrite);
            if (verbosity >= 4) g.c.out += "Added resolved note for object " + key + ": " + g.hex(&b) + "\n";
        }
        std::vector<git_oid> parents;
        for (unsigned k = 0; k < git_commit_parentcount(partial); k++) parents.push_back(*git_commit_parent_id(partial, k));
        git_oid result;
        if (!create_notes_commit(g, t, &parents, msg, result)) return 128;
        if (verbosity >= 4) g.c.out += "Finalized notes merge commit: " + g.hex(&result) + "\n";
        std::string subject = trim(subject_of(git_commit_message(partial)));
        git_oid cur;
        bool has_cur = ref_oid(g, local_ref, cur);
        if (!null_oid(parent) && (!has_cur || !git_oid_equal(&cur, &parent)))
            die("update_ref failed for ref '" + local_ref + "': cannot lock ref '" + local_ref + "': is at " +
                (has_cur ? g.hex(&cur) : std::string(GIT_OID_HEXSZ, '0')) + " but expected " + g.hex(&parent));
        if (!set_ref(g, local_ref, result, "notes: " + subject)) return 128;
        int ret;
        merge_abort(ret);
        return ret;
    }

    int merge(const std::vector<std::string>& a) {
        enum { kV = 1, kQ, kS, kCommit, kAbort };
        Parsed p = parse(a,
                         {{'v', "verbose", 0, true, kV},
                          {'q', "quiet", 0, true, kQ},
                          {'s', "strategy", 1, true, kS},
                          {0, "commit", 0, false, kCommit},
                          {0, "abort", 0, false, kAbort}},
                         kMergeUsage);
        int verb = 0;
        bool do_commit = false, do_abort = false, has_strategy = false;
        std::string strat;
        for (auto& o : p.opts) {
            int id = std::get<0>(o);
            bool neg = std::get<2>(o);
            if (id == kV) verb = neg ? 0 : verb >= 0 ? verb + 1 : 1;
            else if (id == kQ) verb = neg ? 0 : verb <= 0 ? verb - 1 : -1;
            else if (id == kS) has_strategy = !neg, strat = std::get<1>(o);
            else if (id == kCommit) do_commit = true;
            else if (id == kAbort) do_abort = true;
        }
        bool do_merge = has_strategy || (!do_commit && !do_abort);
        if ((int)do_merge + (int)do_commit + (int)do_abort != 1) usage(kMergeUsage, "cannot mix --commit, --abort or -s/--strategy");
        if (do_merge && p.args.size() != 1) usage(kMergeUsage, "must specify a notes ref to merge");
        if (!do_merge && !p.args.empty()) usage(kMergeUsage, "too many arguments");
        verbosity = verb + 2;
        if (do_abort) {
            int ret;
            merge_abort(ret);
            return ret;
        }
        if (do_commit) return merge_commit();
        local_ref = default_ref();
        remote_ref = p.args[0];
        {
            G<git_object> o(g.rev(remote_ref));
            if (!o) expand_notes_ref(remote_ref);
        }
        Notes t = check("merge", true);
        if (has_strategy) {
            if (!parse_strategy(strat, strategy)) usage(kMergeUsage, "unknown -s/--strategy: " + strat);
        } else {
            std::string short_ref = local_ref.substr(strlen("refs/notes/"));
            std::string v = g.cfg_str("notes." + short_ref + ".mergeStrategy");
            if (v.empty()) v = g.cfg_str("notes.mergeStrategy");
            if (!v.empty() && !parse_strategy(v, strategy)) die("unknown notes merge strategy " + v);
        }
        std::string msg = "notes: Merged notes from " + remote_ref + " into " + local_ref;
        commit_msg = msg.substr(7);
        git_oid result;
        int r = notes_merge(t, result);
        if (r >= 0) {
            git_oid cur;
            if (!ref_oid(g, local_ref, cur) || !git_oid_equal(&cur, &result))
                if (!set_ref(g, local_ref, result, msg)) return 128;
            return 0;
        }
        if (!set_ref(g, "NOTES_MERGE_PARTIAL", result, "")) return 128;
        G<git_reference> sr;
        g.c.before_write(g.gitdir + "/NOTES_MERGE_REF");
        if (git_reference_symbolic_create(sr.out(), g.repo, "NOTES_MERGE_REF", local_ref.c_str(), 1, nullptr) < 0)
            die("failed to store link to current notes ref (" + local_ref + ")");
        g.c.err += "Automatic notes merge failed. Fix conflicts in " + gpath("NOTES_MERGE_WORKTREE") +
                   " and commit the result with 'git notes merge --commit', or abort the merge with 'git notes merge "
                   "--abort'.\n";
        return 1;
    }

    int run(const std::vector<std::string>& a) {
        size_t i = 0;
        for (; i < a.size(); i++) {
            const std::string& s = a[i];
            if (s == "-h" || s == "--help") {
                g.c.out += kUsage;
                return 129;
            }
            if (s == "--ref" || starts_with(s, "--ref=")) {
                std::string v;
                if (s == "--ref") {
                    if (i + 1 >= a.size()) usage(kUsage, "option `ref' requires a value");
                    v = a[++i];
                } else {
                    v = s.substr(6);
                }
                expand_notes_ref(v);
                ref_override = v;
                ref_set = true;
                continue;
            }
            if (s == "--no-ref") {
                ref_set = false;
                continue;
            }
            if (s == "--") {
                i++;
                break;
            }
            if (s.size() > 1 && s[0] == '-') {
                if (s[1] == '-') usage(kUsage, "unknown option `" + s.substr(2) + "'");
                usage(kUsage, std::string("unknown switch `") + s[1] + "'");
            }
            break;
        }
        std::vector<std::string> rest(a.begin() + std::min(i, a.size()), a.end());
        if (rest.empty()) return list(rest);
        std::string sub = rest[0];
        std::vector<std::string> args(rest.begin() + 1, rest.end());
        if (sub == "list") return list(args);
        if (sub == "add") return add(args);
        if (sub == "copy") return copy(args);
        if (sub == "append" || sub == "edit") return append_edit(sub, args);
        if (sub == "show") return show(args);
        if (sub == "merge") return merge(args);
        if (sub == "remove") return remove(args);
        if (sub == "prune") return prune(args);
        if (sub == "get-ref") return get_ref(args);
        usage(kUsage, "unknown subcommand: `" + sub + "'");
    }
};

}   // namespace

int Git::cmd_notes(std::vector<std::string> a) {
    if (!open(false)) return 128;
    NotesCmd n(*this);
    try {
        return n.run(a);
    } catch (const Die& d) {
        return d.code;
    }
}

int notes_copy_for_rewrite(Git& g, const std::string& cmd, const std::string& pairs, const std::string& msg) {
    NotesCmd n(g);
    try {
        return n.copy_stdin(true, &cmd, pairs, msg);
    } catch (const Die& d) {
        return d.code;
    }
}

// ── notes in git log, git show and git format-patch ──

void notes_display_setup(Git& g, LogOpts& lo, bool log_default) {
    if (log_default && !lo.show_notes_given) {
        bool wants_n = false;
        if (lo.pretty == "format") {
            const std::string& f = lo.format;
            for (size_t i = 0; i + 1 < f.size(); i++) {
                if (f[i] != '%') continue;
                if (f[i + 1] == '%') {
                    i++;
                    continue;
                }
                size_t j = i + 1;
                if (j < f.size() && (f[j] == '+' || f[j] == '-' || f[j] == ' ')) j++;
                if (j < f.size() && f[j] == 'N') wants_n = true;
            }
        }
        if (!lo.pretty_given || wants_n) lo.show_notes = true;
    }
    lo.notes_refs.clear();
    if (!lo.show_notes) return;
    std::vector<std::string> refs;
    if (lo.use_default_notes > 0 || (lo.use_default_notes == -1 && lo.extra_notes_refs.empty())) {
        bool set = false;
        std::string e = env_of(g, "GIT_NOTES_REF", &set);
        std::string def = set ? e : g.cfg_str("core.notesRef");
        if (!set && def.empty()) def = kDefaultRef;
        refs.push_back(def);
        bool dset = false;
        std::string de = env_of(g, "GIT_NOTES_DISPLAY_REF", &dset);
        if (dset) add_refs_colon(g, refs, de);
        else
            for (auto& v : g.cfg_multi("notes.displayRef")) add_refs_by_glob(g, refs, v);
    }
    for (auto& r : lo.extra_notes_refs) add_refs_by_glob(g, refs, r);
    lo.notes_refs = refs;
}

void notes_option(LogOpts& lo, const std::string& s) {
    if (s == "--notes" || s == "--show-notes") {
        lo.use_default_notes = 1;
        lo.show_notes = true;
        lo.show_notes_given = true;
    } else if (starts_with(s, "--notes=") || starts_with(s, "--show-notes=")) {
        bool show = starts_with(s, "--show-notes=");
        if (show && lo.use_default_notes < 0) lo.use_default_notes = 1;
        std::string r = s.substr(s.find('=') + 1);
        expand_notes_ref(r);
        lo.extra_notes_refs.push_back(r);
        lo.show_notes = true;
        lo.show_notes_given = true;
    } else if (s == "--no-notes") {
        lo.use_default_notes = -1;
        lo.extra_notes_refs.clear();
        lo.show_notes = false;
        lo.show_notes_given = true;
    } else if (s == "--standard-notes") {
        lo.show_notes_given = true;
        lo.use_default_notes = 1;
    } else if (s == "--no-standard-notes") {
        lo.use_default_notes = 0;
    }
}

std::string notes_display(Git& g, const git_oid* id, const LogOpts& lo, bool raw) {
    if (!lo.show_notes) return "";
    std::string out;
    std::string key = g.hex(id);
    for (auto& ref : lo.notes_refs) {
        auto it = g.notes_cache.find(ref);
        if (it == g.notes_cache.end()) {
            Notes n;
            load_spec(g, ref, n);
            it = g.notes_cache.emplace(ref, std::move(n.notes)).first;
        }
        auto nt = it->second.find(key);
        if (nt == it->second.end()) continue;
        bool is_blob = false;
        std::string msg = blob_text(g, nt->second, &is_blob);
        if (!is_blob || msg.empty()) continue;
        if (msg.back() == '\n') msg.pop_back();
        if (!raw) {
            if (ref == kDefaultRef) {
                out += "\nNotes:\n";
            } else {
                std::string r = ref;
                if (starts_with(r, "refs/")) r = r.substr(5);
                if (starts_with(r, "notes/")) r = r.substr(6);
                out += "\nNotes (" + r + "):\n";
            }
        }
        size_t at = 0;
        for (;;) {
            size_t e = msg.find('\n', at);
            std::string line = msg.substr(at, e == std::string::npos ? std::string::npos : e - at);
            if (!raw) out += "    ";
            out += line + "\n";
            if (e == std::string::npos) break;
            at = e + 1;
        }
    }
    return out;
}

}   // namespace oc::nxsh::git
