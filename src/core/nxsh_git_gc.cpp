// git gc, repack, prune, prune-packed, pack-refs, fsck, maintenance,
// commit-graph, count-objects and reflog expire/delete, like git 2.43's.
// Packs come from libgit2's pack builder, with git's .rev files and, for
// the unreachable objects gc keeps, a cruft pack and its .mtimes. What is
// reachable is what git counts: every ref, every work tree's HEAD and
// index (cache tree and resolve-undo too) and the reflogs.

#include <git2/sys/commit_graph.h>
#include <zlib.h>

#include <algorithm>
#include <cstring>
#include <ctime>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "nxsh.hpp"
#include "nxsh_cmd.hpp"
#include "nxsh_git.hpp"
#include "nxsh_git_internal.hpp"
#include "util.hpp"
#include "vfs.hpp"

// libgit2's own wildmatch (src/util/wildmatch.c), which matches git's.
extern "C" int wildmatch(const char* pattern, const char* text, unsigned int flags);

namespace oc::nxsh::git {

namespace {

bool starts(const std::string& s, const char* p) { return s.compare(0, strlen(p), p) == 0; }
bool ends(const std::string& s, const char* p) {
    size_t n = strlen(p);
    return s.size() >= n && s.compare(s.size() - n, n, p) == 0;
}

struct OidH {
    size_t operator()(const git_oid& o) const {
        size_t h;
        memcpy(&h, o.id, sizeof h);
        return h;
    }
};
struct OidE {
    bool operator()(const git_oid& a, const git_oid& b) const { return memcmp(a.id, b.id, GIT_OID_SHA1_SIZE) == 0; }
};
using OidSet = std::unordered_set<git_oid, OidH, OidE>;
template <class V>
using OidMap = std::unordered_map<git_oid, V, OidH, OidE>;
bool oid_less(const git_oid& a, const git_oid& b) { return memcmp(a.id, b.id, GIT_OID_SHA1_SIZE) < 0; }

std::string hexs(const git_oid& id) {
    char b[GIT_OID_SHA1_HEXSIZE + 1];
    git_oid_tostr(b, sizeof b, &id);
    return b;
}
bool is_hex(const std::string& s, size_t n) {
    if (s.size() < n) return false;
    for (size_t i = 0; i < n; i++)
        if (!isxdigit((unsigned char)s[i]) || isupper((unsigned char)s[i])) return false;
    return true;
}
bool from_hex(const std::string& s, git_oid& out) { return is_hex(s, 40) && git_oid_fromstrn(&out, s.c_str(), 40) == 0; }
bool null_oid(const git_oid& o) { return git_oid_is_zero(&o); }

uint32_t be32(const unsigned char* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
void put32(std::string& s, uint32_t v) {
    s += (char)(v >> 24);
    s += (char)(v >> 16);
    s += (char)(v >> 8);
    s += (char)v;
}
std::string sha1_raw(std::string_view d) {
    std::string h = sha1_hex(d), o;
    for (size_t i = 0; i + 1 < h.size(); i += 2) o += (char)strtol(h.substr(i, 2).c_str(), nullptr, 16);
    return o;
}

const char* type_name(git_object_t t) {
    switch (t) {
        case GIT_OBJECT_COMMIT: return "commit";
        case GIT_OBJECT_TREE: return "tree";
        case GIT_OBJECT_BLOB: return "blob";
        case GIT_OBJECT_TAG: return "tag";
        default: return "unknown";
    }
}

int64_t now_s() { return (int64_t)time(nullptr); }

std::string lower(std::string s) {
    for (char& ch : s) ch = (char)tolower((unsigned char)ch);
    return s;
}

// A date option: "now", "never", "2.weeks.ago"... INT64_MAX: everything
// (git's TIME_MAX); 0: nothing. False when git can't read it.
bool expiry(const std::string& s, int64_t& out) {
    if (s == "never" || s == "false") {
        out = 0;
        return true;
    }
    if (s == "all" || s == "now") {   // git: everything done in the past
        out = INT64_MAX;
        return true;
    }
    return approxidate(s, out);
}

// ── the object store ──

struct LooseObj {
    git_oid id;
    std::string path;   // virtual
    int64_t mtime = 0;
    uint64_t size = 0;
};

struct Pack {
    std::string base;   // virtual path without ".pack"
    std::string name;   // "pack-<hex>"
    std::vector<git_oid> ids;      // .idx order
    std::vector<uint64_t> offs;
    std::string sum;               // the pack's checksum (20 bytes)
    uint64_t pack_size = 0, idx_size = 0;
    int64_t mtime = 0;
    bool keep = false, cruft = false;
    std::vector<uint32_t> mtimes;  // a cruft pack's, .idx order
};

bool read_idx(const std::string& d, Pack& p) {
    const unsigned char* u = (const unsigned char*)d.data();
    if (d.size() >= 8 + 1024 + 40 && memcmp(u, "\377tOc", 4) == 0) {
        if (be32(u + 4) != 2) return false;
        uint32_t n = be32(u + 8 + 255 * 4);
        size_t ids = 8 + 1024, offs = ids + 24 * (size_t)n, large = offs + 4 * (size_t)n;
        if (d.size() < large + 40) return false;
        for (uint32_t i = 0; i < n; i++) {
            git_oid id;
            git_oid_fromraw(&id, u + ids + 20 * (size_t)i);
            p.ids.push_back(id);
            uint32_t o = be32(u + offs + 4 * (size_t)i);
            uint64_t off = o;
            if (o & 0x80000000u) {
                size_t k = large + 8 * (size_t)(o & 0x7fffffffu);
                if (k + 8 > d.size() - 40) return false;
                off = (uint64_t)be32(u + k) << 32 | be32(u + k + 4);
            }
            p.offs.push_back(off);
        }
        p.sum = d.substr(d.size() - 40, 20);
        return true;
    }
    if (d.size() < 1024 + 40) return false;
    uint32_t n = be32(u + 255 * 4);
    if (d.size() < 1024 + 24 * (size_t)n + 40) return false;
    for (uint32_t i = 0; i < n; i++) {
        const unsigned char* e = u + 1024 + 24 * (size_t)i;
        git_oid id;
        git_oid_fromraw(&id, e + 4);
        p.ids.push_back(id);
        p.offs.push_back(be32(e));
    }
    p.sum = d.substr(d.size() - 40, 20);
    return true;
}

struct Store {
    std::string objdir;
    std::vector<LooseObj> loose;             // by folder, then name
    std::vector<std::string> loose_tmp;      // tmp_* files in the object folders
    std::vector<Pack> packs;                 // git's order: newest first
    std::vector<std::pair<std::string, uint64_t>> garbage;
    OidMap<std::vector<int>> in_pack;        // object -> the packs that have it
    OidMap<size_t> loose_at;

    void scan(Git& g) {
        objdir = g.commondir + "/objects";
        std::vector<vfs::Entry> top;
        vfs::list_dir(objdir, top);
        std::sort(top.begin(), top.end(), [](const vfs::Entry& a, const vfs::Entry& b) { return a.name < b.name; });
        for (auto& e : top) {
            if (!e.is_dir || e.name.size() != 2 || !is_hex(e.name, 2)) continue;
            std::vector<vfs::Entry> objs;
            vfs::list_dir(objdir + "/" + e.name, objs);
            std::sort(objs.begin(), objs.end(), [](const vfs::Entry& a, const vfs::Entry& b) { return a.name < b.name; });
            for (auto& o : objs) {
                std::string path = objdir + "/" + e.name + "/" + o.name;
                if (o.name.size() == 38 && is_hex(o.name, 38)) {
                    LooseObj lo;
                    git_oid_fromstrn(&lo.id, (e.name + o.name).c_str(), 40);
                    lo.path = path;
                    lo.mtime = o.mtime;
                    lo.size = o.size;
                    loose_at[lo.id] = loose.size();
                    loose.push_back(lo);
                } else if (starts(o.name, "tmp_")) {
                    loose_tmp.push_back(path);
                } else {
                    garbage.push_back({path, o.size});
                }
            }
        }
        std::vector<vfs::Entry> pk;
        vfs::list_dir(objdir + "/pack", pk);
        std::map<std::string, std::map<std::string, vfs::Entry>> by_base;
        for (auto& e : pk) {
            if (e.is_dir) continue;
            size_t dot = e.name.rfind('.');
            if (dot == std::string::npos) {
                garbage.push_back({objdir + "/pack/" + e.name, e.size});
                continue;
            }
            by_base[e.name.substr(0, dot)][e.name.substr(dot + 1)] = e;
        }
        for (auto& [base, exts] : by_base) {
            bool has_pack = exts.count("pack"), has_idx = exts.count("idx");
            if (!has_pack || !has_idx) {
                // git counts an .idx or .pack without the other as garbage.
                for (auto& [ext, e] : exts)
                    if (ext == "pack" || ext == "idx" || ext == "rev" || ext == "mtimes" || ext == "bitmap" ||
                        ext == "keep" || ext == "promisor")
                        if (!(ext == "keep" || ext == "promisor") || (!has_pack && !has_idx))
                            garbage.push_back({objdir + "/pack/" + e.name, e.size});
                continue;
            }
            Pack p;
            p.base = objdir + "/pack/" + base;
            p.name = base;
            std::string d;
            if (!vfs::read_file(p.base + ".idx", d) || !read_idx(d, p)) {
                garbage.push_back({p.base + ".idx", exts["idx"].size});
                continue;
            }
            p.pack_size = exts["pack"].size;
            p.idx_size = exts["idx"].size;
            p.mtime = exts["pack"].mtime;
            p.keep = exts.count("keep");
            if (exts.count("mtimes")) {
                std::string m;
                if (vfs::read_file(p.base + ".mtimes", m) && m.size() >= 12 + 4 * p.ids.size() + 40 &&
                    memcmp(m.data(), "MTME", 4) == 0) {
                    p.cruft = true;
                    for (size_t i = 0; i < p.ids.size(); i++) p.mtimes.push_back(be32((const unsigned char*)m.data() + 12 + 4 * i));
                }
            }
            for (auto& [ext, e] : exts)
                if (ext != "pack" && ext != "idx" && ext != "rev" && ext != "mtimes" && ext != "bitmap" && ext != "keep" &&
                    ext != "promisor")
                    garbage.push_back({objdir + "/pack/" + e.name, e.size});
            packs.push_back(std::move(p));
        }
        // git looks at the newest packs first.
        std::stable_sort(packs.begin(), packs.end(), [](const Pack& a, const Pack& b) { return a.mtime > b.mtime; });
        for (size_t k = 0; k < packs.size(); k++)
            for (auto& id : packs[k].ids) in_pack[id].push_back((int)k);
    }
    bool packed(const git_oid& id) const { return in_pack.count(id) != 0; }
    // When an object was last written: its file, its cruft pack's record, or its pack.
    int64_t mtime_of(const git_oid& id) const {
        int64_t best = -1;
        auto l = loose_at.find(id);
        if (l != loose_at.end()) best = loose[l->second].mtime;
        auto it = in_pack.find(id);
        if (it != in_pack.end())
            for (int k : it->second) {
                const Pack& p = packs[k];
                int64_t t = p.mtime;
                if (p.cruft) {
                    auto pos = std::lower_bound(p.ids.begin(), p.ids.end(), id, oid_less);
                    if (pos != p.ids.end()) t = p.mtimes[pos - p.ids.begin()];
                }
                best = std::max(best, t);
            }
        return best;
    }
};

// How git names a path in its messages: relative to where it runs when it
// is below it, else in full.
std::string shown(Git& g, const std::string& vpath) {
    std::string base = g.cwd == "/" ? "/" : g.cwd + "/";
    if (starts(vpath, base.c_str())) {
        std::string r = vpath.substr(base.size());
        return g.gitdir == g.cwd ? "./" + r : r;
    }
    return vpath;
}

// ── objects and what they name ──

struct Kid {
    git_oid id;
    git_object_t type;
    std::string name;   // a tree entry's name
};

// What an object names: a commit's tree and parents, a tree's entries
// (submodules aside), a tag's object. False when it can't be read.
bool kids_of(git_odb* odb, const git_oid& id, git_object_t& type, std::vector<Kid>& out) {
    out.clear();
    size_t len = 0;
    git_object_t t = GIT_OBJECT_INVALID;
    if (git_odb_read_header(&len, &t, odb, &id) < 0) return false;
    type = t;
    if (t == GIT_OBJECT_BLOB) return true;
    git_odb_object* o = nullptr;
    if (git_odb_read(&o, odb, &id) < 0) return false;
    const char* d = (const char*)git_odb_object_data(o);
    size_t n = git_odb_object_size(o);
    if (t == GIT_OBJECT_TREE) {
        size_t i = 0;
        while (i < n) {
            const char* sp = (const char*)memchr(d + i, ' ', n - i);
            if (!sp) break;
            std::string mode(d + i, sp - (d + i));
            const char* nul = (const char*)memchr(sp, 0, n - (sp - d));
            if (!nul || (size_t)(nul - d) + 21 > n) break;
            Kid k;
            k.name.assign(sp + 1, nul - sp - 1);
            git_oid_fromraw(&k.id, (const unsigned char*)nul + 1);
            i = (nul - d) + 21;
            if (mode == "160000") continue;
            k.type = mode == "40000" || mode == "040000" ? GIT_OBJECT_TREE : GIT_OBJECT_BLOB;
            out.push_back(k);
        }
    } else if (t == GIT_OBJECT_COMMIT || t == GIT_OBJECT_TAG) {
        std::string s(d, n);
        size_t p = 0;
        git_object_t tagged = GIT_OBJECT_ANY;
        git_oid target{};
        bool has_target = false;
        while (p < s.size()) {
            size_t e = s.find('\n', p);
            if (e == std::string::npos) e = s.size();
            std::string l = s.substr(p, e - p);
            if (l.empty()) break;
            Kid k;
            if (t == GIT_OBJECT_COMMIT && starts(l, "tree ") && from_hex(l.substr(5), k.id)) {
                k.type = GIT_OBJECT_TREE;
                out.push_back(k);
            } else if (t == GIT_OBJECT_COMMIT && starts(l, "parent ") && from_hex(l.substr(7), k.id)) {
                k.type = GIT_OBJECT_COMMIT;
                out.push_back(k);
            } else if (t == GIT_OBJECT_TAG && starts(l, "object ") && from_hex(l.substr(7), target)) {
                has_target = true;
            } else if (t == GIT_OBJECT_TAG && starts(l, "type ")) {
                tagged = git_object_string2type(l.substr(5).c_str());
            }
            p = e + 1;
        }
        if (has_target) out.push_back({target, tagged == GIT_OBJECT_INVALID ? GIT_OBJECT_ANY : tagged, ""});
    }
    git_odb_object_free(o);
    return true;
}

// Marks what the roots reach. Objects that are missing are noted with the
// type their referrer gave them.
struct Marker {
    git_odb* odb;
    OidSet seen;
    OidMap<std::string> names;   // a blob's or tree's path, for the pack builder's deltas
    std::vector<std::pair<git_oid, git_object_t>> missing;
    std::vector<git_oid> order;   // what was found, in the order it was
    explicit Marker(git_odb* o) : odb(o) {}

    void walk(const std::vector<git_oid>& roots) {
        std::vector<Kid> stack;
        for (auto it = roots.rbegin(); it != roots.rend(); ++it) stack.push_back({*it, GIT_OBJECT_ANY, ""});
        std::vector<Kid> kids;
        while (!stack.empty()) {
            Kid k = stack.back();
            stack.pop_back();
            if (!seen.insert(k.id).second) continue;
            git_object_t t = k.type;
            if (t == GIT_OBJECT_BLOB) {
                if (!git_odb_exists(odb, &k.id)) {
                    missing.push_back({k.id, t});
                    continue;
                }
                order.push_back(k.id);
                continue;
            }
            if (!kids_of(odb, k.id, t, kids)) {
                missing.push_back({k.id, k.type});
                continue;
            }
            order.push_back(k.id);
            for (auto it = kids.rbegin(); it != kids.rend(); ++it) {
                if (!it->name.empty() && !names.count(it->id)) names[it->id] = it->name;
                if (!seen.count(it->id)) stack.push_back(*it);
            }
        }
    }
};

// ── where reachability starts ──

struct Root {
    git_oid id;
    std::string name;   // the ref, "HEAD", or for an index ":path"
    int kind = 0;       // 0 ref, 1 HEAD, 2 reflog, 3 index
    git_object_t type = GIT_OBJECT_ANY;
};

void walk_files(const std::string& dir, const std::string& rel, std::vector<std::pair<std::string, std::string>>& out) {
    std::vector<vfs::Entry> es;
    if (!vfs::list_dir(dir, es)) return;
    std::sort(es.begin(), es.end(), [](const vfs::Entry& a, const vfs::Entry& b) { return a.name < b.name; });
    for (auto& e : es) {
        std::string p = dir + "/" + e.name, r = rel.empty() ? e.name : rel + "/" + e.name;
        if (e.is_dir) walk_files(p, r, out);
        else out.push_back({p, r});
    }
}

// The objects an index names: its entries, cache tree and resolve-undo.
void index_objects(const std::string& d, std::vector<Root>& out) {
    const unsigned char* u = (const unsigned char*)d.data();
    if (d.size() < 12 + 20 || memcmp(u, "DIRC", 4) != 0) return;
    uint32_t ver = be32(u + 4), n = be32(u + 8);
    size_t p = 12, end = d.size() - 20;
    std::string prev;
    for (uint32_t i = 0; i < n; i++) {
        if (p + 62 > end) return;
        uint32_t mode = be32(u + p + 24);
        git_oid id;
        git_oid_fromraw(&id, u + p + 40);
        uint16_t flags = (uint16_t)(u[p + 60] << 8 | u[p + 61]);
        size_t hdr = 62;
        if ((flags & 0x4000) && ver >= 3) hdr += 2;
        std::string name;
        if (ver == 4) {
            size_t q = p + hdr;
            uint64_t strip = 0;
            unsigned char ch;
            // git's offset varint.
            if (q >= end) return;
            ch = u[q++];
            strip = ch & 0x7f;
            while (ch & 0x80) {
                if (q >= end) return;
                strip += 1;
                ch = u[q++];
                strip = (strip << 7) + (ch & 0x7f);
            }
            const char* nul = (const char*)memchr(u + q, 0, end - q);
            if (!nul || strip > prev.size()) return;
            name = prev.substr(0, prev.size() - strip) + std::string((const char*)u + q, nul - (const char*)(u + q));
            p = nul - d.data() + 1;
        } else {
            const char* nul = (const char*)memchr(u + p + hdr, 0, end - (p + hdr));
            if (!nul) return;
            name.assign((const char*)u + p + hdr, nul - (const char*)(u + p + hdr));
            size_t len = hdr + name.size();
            p += (len + 8) & ~(size_t)7;
        }
        prev = name;
        if ((mode & 0170000) == 0160000) continue;   // a submodule's commit
        out.push_back({id, ":" + name, 3, (mode & 0170000) == 0040000 ? GIT_OBJECT_TREE : GIT_OBJECT_BLOB});
    }
    // Extensions.
    while (p + 8 <= end) {
        std::string sig((const char*)u + p, 4);
        uint32_t sz = be32(u + p + 4);
        size_t q = p + 8, e = q + sz;
        if (e > end) break;
        if (sig == "TREE") {
            while (q < e) {
                const char* nul = (const char*)memchr(u + q, 0, e - q);
                if (!nul) break;
                std::string path((const char*)u + q, nul - (const char*)(u + q));
                q = nul - d.data() + 1;
                size_t nl = d.find('\n', q);
                if (nl == std::string::npos || nl >= e) break;
                long cnt = atol(d.c_str() + q);
                q = nl + 1;
                if (cnt >= 0) {
                    if (q + 20 > e) break;
                    git_oid id;
                    git_oid_fromraw(&id, u + q);
                    out.push_back({id, ":" + path, 3, GIT_OBJECT_TREE});
                    q += 20;
                }
            }
        } else if (sig == "REUC") {
            while (q < e) {
                const char* nul = (const char*)memchr(u + q, 0, e - q);
                if (!nul) break;
                q = nul - d.data() + 1;
                unsigned modes[3];
                bool bad = false;
                for (int k = 0; k < 3; k++) {
                    const char* z = (const char*)memchr(u + q, 0, e - q);
                    if (!z) {
                        bad = true;
                        break;
                    }
                    modes[k] = (unsigned)strtoul((const char*)u + q, nullptr, 8);
                    q = z - d.data() + 1;
                }
                if (bad) break;
                for (int k = 0; k < 3; k++)
                    if (modes[k]) {
                        if (q + 20 > e) return;
                        git_oid id;
                        git_oid_fromraw(&id, u + q);
                        out.push_back({id, "", 3, GIT_OBJECT_BLOB});
                        q += 20;
                    }
            }
        }
        p = e;
    }
}

struct RefVal {
    std::string name;
    git_oid id;
    bool symbolic = false, packed = false, loose = false;
};

// Every ref (refs/...), as libgit2 sees them; broken ones left out.
std::vector<RefVal> all_refs(Git& g) {
    std::vector<RefVal> out;
    std::set<std::string> packed;
    std::string pr;
    if (vfs::read_file(g.commondir + "/packed-refs", pr))
        for (auto& l : split(pr, '\n'))
            if (l.size() > 41 && l[0] != '#' && l[0] != '^') packed.insert(trim(l.substr(41)));
    G<git_reference_iterator> it;
    if (git_reference_iterator_new(it.out(), g.repo) < 0) return out;
    git_reference* r;
    int rc;
    while ((rc = git_reference_next(&r, it.get())) != GIT_ITEROVER) {
        if (rc < 0) break;
        G<git_reference> ref(r), res;
        RefVal v;
        v.name = git_reference_name(r);
        if (!starts(v.name, "refs/")) continue;
        if (git_reference_type(r) == GIT_REFERENCE_SYMBOLIC) {
            v.symbolic = true;
            if (git_reference_resolve(res.out(), r) < 0) continue;
            v.id = *git_reference_target(res.get());
        } else {
            if (!git_reference_target(r)) continue;
            v.id = *git_reference_target(r);
        }
        v.packed = packed.count(v.name) != 0;
        v.loose = vfs::is_file(g.commondir + "/" + v.name) || vfs::is_file(g.gitdir + "/" + v.name);
        out.push_back(v);
    }
    std::sort(out.begin(), out.end(), [](const RefVal& a, const RefVal& b) { return a.name < b.name; });
    return out;
}

bool per_worktree_ref(const std::string& n) {
    return starts(n, "refs/bisect/") || starts(n, "refs/worktree/") || starts(n, "refs/rewritten/");
}

// Where reachability starts. what: 1 refs and HEADs, 2 reflogs, 4 indexes.
void collect_roots(Git& g, int what, std::vector<Root>& out) {
    if (what & 1) {
        for (auto& r : all_refs(g)) out.push_back({r.id, r.name, 0});
        for (auto& w : list_worktrees(g, true)) {
            if (w.has_head) out.push_back({w.head, w.name.empty() ? "HEAD" : "worktrees/" + w.name + "/HEAD", 1});
            if (w.gitdir == g.commondir) continue;
            std::vector<std::pair<std::string, std::string>> files;
            walk_files(w.gitdir + "/refs", "refs", files);
            for (auto& [path, rel] : files) {
                std::string v;
                git_oid id;
                if (vfs::read_file(path, v) && from_hex(trim(v), id)) out.push_back({id, rel, 0});
            }
        }
    }
    if (what & 2) {
        std::vector<std::pair<std::string, std::string>> files;
        walk_files(g.commondir + "/logs", "", files);
        for (auto& w : list_worktrees(g, true))
            if (w.gitdir != g.commondir) walk_files(w.gitdir + "/logs", "worktrees/" + w.name, files);
        for (auto& [path, rel] : files) {
            std::string d;
            if (!vfs::read_file(path, d)) continue;
            for (auto& l : split(d, '\n')) {
                git_oid a, b;
                if (l.size() < 82 || !from_hex(l.substr(0, 40), a) || !from_hex(l.substr(41, 40), b)) continue;
                if (!null_oid(a)) out.push_back({a, rel, 2});
                if (!null_oid(b)) out.push_back({b, rel, 2});
            }
        }
    }
    if (what & 4) {
        for (auto& w : list_worktrees(g, true)) {
            if (w.bare) continue;
            std::string d;
            if (vfs::read_file(w.gitdir + "/index", d)) index_objects(d, out);
        }
    }
}

std::vector<git_oid> root_ids(const std::vector<Root>& rs) {
    std::vector<git_oid> v;
    v.reserve(rs.size());
    for (auto& r : rs) v.push_back(r.id);
    return v;
}

// Frees the repository (and the packs libgit2 holds open), so files can go.
void close_repo(Git& g) {
    if (g.repo) git_repository_free(g.repo);
    g.repo = nullptr;
}
bool reopen(Git& g) {
    close_repo(g);
    return g.open(false);
}

void remove_empty_dir(const std::string& d) {
    std::vector<vfs::Entry> es;
    if (vfs::list_dir(d, es) && es.empty()) vfs::remove_tree(d);
}

// ── writing packs ──

// A loose object, written as git writes one (libgit2 won't write an object a
// pack already has).
bool write_loose(Git& g, const std::string& objdir, const git_oid& id, git_object_t t, const void* data, size_t len) {
    std::string hx = hexs(id), dir = objdir + "/" + hx.substr(0, 2), path = dir + "/" + hx.substr(2);
    std::string raw = std::string(type_name(t)) + " " + std::to_string(len) + std::string(1, '\0');
    raw.append((const char*)data, len);
    uLongf cap = compressBound((uLong)raw.size());
    std::string z(cap, '\0');
    if (compress2((Bytef*)&z[0], &cap, (const Bytef*)raw.data(), (uLong)raw.size(), Z_DEFAULT_COMPRESSION) != Z_OK) return false;
    z.resize(cap);
    g.c.before_write(path);
    vfs::mkdirs(dir);
    return vfs::write_file(path, z);
}

std::string rev_file(const Pack& p) {
    std::vector<uint32_t> pos(p.ids.size());
    for (size_t i = 0; i < pos.size(); i++) pos[i] = (uint32_t)i;
    std::sort(pos.begin(), pos.end(), [&](uint32_t a, uint32_t b) { return p.offs[a] < p.offs[b]; });
    std::string s = "RIDX";
    put32(s, 1);
    put32(s, 1);
    for (uint32_t x : pos) put32(s, x);
    s += p.sum;
    return s + sha1_raw(s);
}

std::string mtimes_file(const Pack& p, const OidMap<int64_t>& mt) {
    std::string s = "MTME";
    put32(s, 1);
    put32(s, 1);
    for (auto& id : p.ids) {
        auto it = mt.find(id);
        put32(s, (uint32_t)(it == mt.end() ? now_s() : std::max<int64_t>(0, it->second)));
    }
    s += p.sum;
    return s + sha1_raw(s);
}

// A pack of `ids` in objects/pack: .pack, .idx and git's .rev (with mtimes,
// a cruft pack's .mtimes too). Its name ("pack-<hex>") goes in name.
bool write_pack(Git& g, const std::string& objdir, const std::vector<git_oid>& ids, const OidMap<std::string>& names,
                const OidMap<int64_t>* mtimes, std::string& name, const std::string& prefix = "pack") {
    G<git_packbuilder> pb;
    if (git_packbuilder_new(pb.out(), g.repo) < 0) return false;
    for (auto& id : ids) {
        auto it = names.find(id);
        if (git_packbuilder_insert(pb.get(), &id, it == names.end() ? nullptr : it->second.c_str()) < 0) return false;
    }
    static int seq = 0;
    std::string tmp = objdir + "/pack/tmp_oc_" + std::to_string(now_s()) + "_" + std::to_string(++seq);
    vfs::mkdirs(tmp);
    int rc = git_packbuilder_write(pb.get(), g.gp(tmp).c_str(), 0, nullptr, nullptr);
    if (rc < 0) {
        std::vector<std::pair<std::string, std::string>> left;
        walk_files(tmp, "", left);
        for (auto& f : left) vfs::remove_file(f.first);
        vfs::remove_tree(tmp);
        return false;
    }
    std::string hex = git_packbuilder_name(pb.get());
    name = prefix + "-" + hex;
    Pack p;
    std::string d;
    vfs::read_file(tmp + "/pack-" + hex + ".idx", d);
    read_idx(d, p);
    vfs::write_file(tmp + "/pack-" + hex + ".rev", rev_file(p));
    if (mtimes) vfs::write_file(tmp + "/pack-" + hex + ".mtimes", mtimes_file(p, *mtimes));
    std::vector<std::string> exts = {".pack", ".idx", ".rev"};
    if (mtimes) exts.push_back(".mtimes");
    for (auto& ext : exts) {
        std::string to = objdir + "/pack/" + name + ext;
        if (vfs::exists(to)) {
            vfs::remove_file(tmp + "/pack-" + hex + ext);
            continue;
        }
        g.c.before_write(to);
        vfs::rename(tmp + "/pack-" + hex + ext, to);
    }
    std::vector<std::pair<std::string, std::string>> left;
    walk_files(tmp, "", left);
    for (auto& f : left) vfs::remove_file(f.first);
    vfs::remove_tree(tmp);
    return true;
}

// git update-server-info: objects/info/packs and info/refs.
void update_server_info(Git& g) {
    Store s;
    s.scan(g);
    std::string old, packs;
    vfs::read_file(s.objdir + "/info/packs", old);
    std::vector<std::string> names, kept;
    for (auto& p : s.packs) names.push_back(p.name + ".pack");
    for (auto& l : split(old, '\n'))
        if (starts(l, "P ") && std::find(names.begin(), names.end(), l.substr(2)) != names.end()) kept.push_back(l.substr(2));
    for (auto& n : names)
        if (std::find(kept.begin(), kept.end(), n) == kept.end()) kept.push_back(n);
    for (auto& n : kept) packs += "P " + n + "\n";
    packs += "\n";
    if (packs != old) {
        g.c.before_write(s.objdir + "/info/packs");
        vfs::mkdirs(s.objdir + "/info");
        vfs::write_file(s.objdir + "/info/packs", packs);
    }
    std::string refs;
    for (auto& r : all_refs(g)) {
        refs += hexs(r.id) + "\t" + r.name + "\n";
        G<git_object> o, peeled;
        if (git_object_lookup(o.out(), g.repo, &r.id, GIT_OBJECT_ANY) == 0 && git_object_type(o.get()) == GIT_OBJECT_TAG &&
            git_object_peel(peeled.out(), o.get(), GIT_OBJECT_ANY) == 0)
            refs += hexs(*git_object_id(peeled.get())) + "\t" + r.name + "^{}\n";
    }
    std::string oldrefs;
    vfs::read_file(g.commondir + "/info/refs", oldrefs);
    if (refs != oldrefs || !vfs::exists(g.commondir + "/info/refs")) {
        g.c.before_write(g.commondir + "/info/refs");
        vfs::mkdirs(g.commondir + "/info");
        vfs::write_file(g.commondir + "/info/refs", refs);
    }
}

// ── pack-refs ──

int pack_refs(Git& g, bool all, bool prune, const std::vector<std::string>& includes, const std::vector<std::string>& excludes) {
    std::vector<std::string> inc = includes;
    if (all) inc.push_back("*");
    else if (inc.empty()) inc.push_back("refs/tags/*");
    // What packed-refs holds now.
    std::map<std::string, git_oid> packed;
    std::string pr;
    if (vfs::read_file(g.commondir + "/packed-refs", pr))
        for (auto& l : split(pr, '\n')) {
            git_oid id;
            if (l.size() > 41 && l[0] != '#' && l[0] != '^' && from_hex(l, id)) packed[trim(l.substr(41))] = id;
        }
    G<git_odb> odb;
    git_repository_odb(odb.out(), g.repo);
    std::vector<std::pair<std::string, git_oid>> moved;   // loose refs that go in
    std::vector<std::pair<std::string, std::string>> files;
    walk_files(g.commondir + "/refs", "refs", files);
    for (auto& [path, name] : files) {
        if (per_worktree_ref(name)) continue;
        std::string v;
        if (!vfs::read_file(path, v)) continue;
        v = trim(v);
        if (starts(v, "ref:")) continue;   // symbolic refs stay loose
        git_oid id;
        if (!from_hex(v, id)) continue;
        if (!odb || !git_odb_exists(odb.get(), &id)) continue;   // broken
        bool ex = false;
        for (auto& e : excludes)
            if (wildmatch(e.c_str(), name.c_str(), 0) == 0) ex = true;
        if (ex) continue;
        bool in = false;
        for (auto& p : inc)
            if (wildmatch(p.c_str(), name.c_str(), 0) == 0) in = true;
        if (!in) continue;
        moved.push_back({name, id});
        packed[name] = id;
    }
    std::string out = "# pack-refs with: peeled fully-peeled sorted \n";
    for (auto& [name, id] : packed) {
        out += hexs(id) + " " + name + "\n";
        G<git_object> o, peeled;
        if (git_object_lookup(o.out(), g.repo, &id, GIT_OBJECT_ANY) == 0 && git_object_type(o.get()) == GIT_OBJECT_TAG &&
            git_object_peel(peeled.out(), o.get(), GIT_OBJECT_ANY) == 0)
            out += "^" + hexs(*git_object_id(peeled.get())) + "\n";
    }
    if (out != pr) {
        g.c.before_write(g.commondir + "/packed-refs");
        if (!vfs::write_file(g.commondir + "/packed-refs", out)) return g.error("unable to write " + g.commondir + "/packed-refs", 1);
    }
    if (prune)
        for (auto& [name, id] : moved) {
            std::string path = g.commondir + "/" + name;
            g.c.before_write(path);
            vfs::remove_file(path);
            // Empty folders go, down to refs/<kind>.
            std::vector<std::string> parts = split(name, '/');
            for (size_t k = parts.size() - 1; k > 2; k--) {
                std::string d = g.commondir;
                for (size_t j = 0; j < k; j++) d += "/" + parts[j];
                remove_empty_dir(d);
            }
        }
    return 0;
}

// ── reflog expire and delete ──

struct LogLine {
    std::string text;   // with its newline
    git_oid old_id{}, new_id{};
    int64_t when = 0;
    std::string msg;
    bool ok = false;
};

std::vector<LogLine> read_log(const std::string& d) {
    std::vector<LogLine> v;
    size_t p = 0;
    while (p < d.size()) {
        size_t e = d.find('\n', p);
        size_t end = e == std::string::npos ? d.size() : e + 1;
        LogLine l;
        l.text = d.substr(p, end - p);
        if (l.text.size() > 82 && from_hex(l.text.substr(0, 40), l.old_id) && from_hex(l.text.substr(41, 40), l.new_id)) {
            size_t tab = l.text.find('\t');
            std::string head = l.text.substr(0, tab == std::string::npos ? l.text.size() : tab);
            size_t gt = head.rfind('>');
            if (gt != std::string::npos) {
                l.when = atoll(head.c_str() + gt + 1);
                l.ok = true;
            }
            l.msg = tab == std::string::npos ? "\n" : l.text.substr(tab + 1);
            if (l.msg.empty() || l.msg.back() != '\n') l.msg += "\n";
        }
        v.push_back(l);
        p = end;
    }
    return v;
}

struct ExpireOpts {
    bool expire_given = false, unreach_given = false;
    int64_t expire = 0, unreach = 0;
    bool rewrite = false, updateref = false, stale_fix = false, dry_run = false, verbose = false;
};

// The value git uses for a ref: gc.<pattern>.reflogExpire, then gc.reflogExpire.
int64_t reflog_cfg(Git& g, const std::string& ref, const char* key, const std::string& def) {
    G<git_config> cfg(g.config());
    std::string best;
    if (cfg) {
        G<git_config_iterator> it;
        if (git_config_iterator_glob_new(it.out(), cfg.get(), "^gc\\..*\\.") == 0) {
            git_config_entry* e;
            while (git_config_next(&e, it.get()) == 0) {
                std::string n = e->name;   // gc.<pattern>.reflogexpire
                std::string k = lower(std::string(key));
                if (!ends(n, ("." + k).c_str())) continue;
                std::string pat = n.substr(3, n.size() - 3 - k.size() - 1);
                if (wildmatch(pat.c_str(), ref.c_str(), 0) == 0) best = e->value;
            }
        }
    }
    if (best.empty()) best = g.cfg_str(std::string("gc.") + key, def);
    int64_t t = 0;
    if (!expiry(best, t)) t = 0;
    return t;
}

// The reflog files: (refname as git names it, virtual path).
std::vector<std::pair<std::string, std::string>> reflog_files(Git& g, bool single_worktree) {
    std::vector<std::pair<std::string, std::string>> out;
    if (vfs::is_file(g.gitdir + "/logs/HEAD")) out.push_back({"HEAD", g.gitdir + "/logs/HEAD"});
    std::vector<std::pair<std::string, std::string>> files;
    walk_files(g.commondir + "/logs/refs", "refs", files);
    for (auto& [path, rel] : files) out.push_back({rel, path});
    if (!single_worktree)
        for (auto& w : list_worktrees(g, true)) {
            if (w.gitdir == g.gitdir) continue;
            if (vfs::is_file(w.gitdir + "/logs/HEAD"))
                out.push_back({w.name.empty() ? "main-worktree/HEAD" : "worktrees/" + w.name + "/HEAD", w.gitdir + "/logs/HEAD"});
        }
    return out;
}

// Expires one reflog; 0 or an error.
int expire_one(Git& g, const std::string& ref, const std::string& path, const ExpireOpts& o, const std::vector<size_t>* only) {
    std::string d;
    if (!vfs::read_file(path, d)) return 0;
    std::vector<LogLine> lines = read_log(d);
    int64_t expire = o.expire_given ? o.expire : reflog_cfg(g, ref, "reflogExpire", "90.days.ago");
    int64_t unreach = o.unreach_given ? o.unreach : reflog_cfg(g, ref, "reflogExpireUnreachable", "30.days.ago");
    // What "reachable" means: from the ref's tip, or for HEAD from every ref.
    G<git_odb> odb;
    git_repository_odb(odb.out(), g.repo);
    Marker reach(odb.get());
    bool always = false, head = ref == "HEAD" || ends(ref, "/HEAD");
    if (!only) {
        if (!unreach || head) {
            std::vector<Root> rs;
            collect_roots(g, 1, rs);
            reach.walk(root_ids(rs));
        } else {
            git_oid tip;
            if (git_reference_name_to_id(&tip, g.repo, ref.c_str()) == 0) reach.walk({tip});
            else always = true;
        }
        if (unreach <= expire) always = true;
    }
    auto unreachable = [&](const git_oid& id) {
        if (null_oid(id)) return false;
        return !reach.seen.count(id) || std::find_if(reach.missing.begin(), reach.missing.end(),
                                                     [&](auto& m) { return git_oid_equal(&m.first, &id); }) != reach.missing.end();
    };
    auto missing = [&](const git_oid& id) { return !null_oid(id) && !git_odb_exists(odb.get(), &id); };
    std::string out;
    git_oid last{};
    bool have_last = false;
    size_t n = lines.size();
    for (size_t i = 0; i < n; i++) {
        LogLine& l = lines[i];
        if (!l.ok) {
            out += l.text;
            continue;
        }
        bool drop;
        if (only) {
            drop = std::find(only->begin(), only->end(), n - 1 - i) != only->end();
        } else {
            drop = false;
            if (o.stale_fix && (missing(l.old_id) || missing(l.new_id))) drop = true;
            else if (expire && l.when < expire) drop = true;
            else if (unreach && l.when < unreach && (always || unreachable(l.old_id) || unreachable(l.new_id))) drop = true;
        }
        if (drop) {
            if (o.verbose) g.c.out += "prune " + l.msg;
            continue;
        }
        if (o.verbose) g.c.out += "keep " + l.msg;
        std::string t = l.text;
        if (o.rewrite && have_last && !git_oid_equal(&last, &l.old_id)) t = hexs(last) + t.substr(40);
        out += t;
        last = l.new_id;
        have_last = true;
    }
    if (o.dry_run || out == d) return 0;
    g.c.before_write(path);
    vfs::write_file(path, out);
    if (o.updateref && have_last && ref != "HEAD") {
        git_oid cur;
        if (git_reference_name_to_id(&cur, g.repo, ref.c_str()) == 0 && !git_oid_equal(&cur, &last)) {
            G<git_reference> nr;
            git_reference_create(nr.out(), g.repo, ref.c_str(), &last, 1, nullptr);
        }
    }
    return 0;
}

std::string full_ref(Git& g, const std::string& r) {
    if (r == "HEAD" || starts(r, "refs/")) return r;
    G<git_reference> ref;
    if (git_reference_dwim(ref.out(), g.repo, r.c_str()) == 0) return git_reference_name(ref.get());
    return r;
}

// ── repack ──

struct RepackOpts {
    bool all = false, loosen = false, del = false, quiet = false, no_info = false, cruft = false, keep_unreachable = false;
    std::string cruft_expiration, unpack_unreachable;
    std::vector<std::string> keep_packs;
    bool no_bitmap = false;
    std::string prefix = "pack";
};

void prune_packed(Git& g, bool dry_run, bool quiet);

int repack(Git& g, const RepackOpts& o) {
    Store s;
    s.scan(g);
    G<git_odb> odb;
    if (git_repository_odb(odb.out(), g.repo) < 0) return g.gfail();
    std::vector<Root> roots;
    collect_roots(g, 7, roots);
    Marker m(odb.get());
    m.walk(root_ids(roots));
    auto kept_pack = [&](const Pack& p) {
        if (p.keep) return true;
        for (auto& k : o.keep_packs)
            if (k == p.name + ".pack" || k == p.name) return true;
        return false;
    };
    OidSet in_kept;
    for (auto& p : s.packs)
        if (kept_pack(p))
            for (auto& id : p.ids) in_kept.insert(id);
    std::vector<git_oid> want;
    bool everything = o.all || o.loosen || o.cruft;
    for (auto& id : m.order) {
        if (in_kept.count(id)) continue;
        if (!everything && s.packed(id)) continue;
        want.push_back(id);
    }
    std::vector<std::string> made;
    std::string name;
    if (!want.empty()) {
        if (!write_pack(g, s.objdir, want, m.names, nullptr, name, o.prefix)) return g.gfail();
        made.push_back(name);
    }
    // Unreachable objects: into a cruft pack (with when each was written),
    // loose again (-A), or gone (-a).
    OidSet reach(m.order.begin(), m.order.end());
    if (o.cruft) {
        int64_t limit = 0;
        bool limited = !o.cruft_expiration.empty() && expiry(o.cruft_expiration, limit) && limit;
        if (o.cruft_expiration == "never") limited = false;
        OidMap<int64_t> mt;
        std::vector<git_oid> tips;
        auto consider = [&](const git_oid& id) {
            if (reach.count(id) || in_kept.count(id) || mt.count(id)) return;
            int64_t t = s.mtime_of(id);
            if (limited && t <= limit) return;
            mt[id] = t;
            tips.push_back(id);
        };
        for (auto& l : s.loose) consider(l.id);
        for (auto& p : s.packs)
            if (!kept_pack(p))
                for (auto& id : p.ids) consider(id);
        // What the kept ones name stays too.
        Marker rescue(odb.get());
        for (auto& id : reach) rescue.seen.insert(id);
        rescue.walk(tips);
        std::vector<git_oid> cruft;
        for (auto& id : rescue.order) {
            if (in_kept.count(id)) continue;
            if (!mt.count(id)) mt[id] = s.mtime_of(id);
            cruft.push_back(id);
        }
        if (!cruft.empty()) {
            std::string cname;
            if (!write_pack(g, s.objdir, cruft, rescue.names, &mt, cname)) return g.gfail();
            made.push_back(cname);
        }
    }
    if (made.empty() && !o.quiet) g.c.out += "Nothing new to pack.\n";
    if (o.del) {
        if (everything) {
            // -A: what only the old packs had, and nothing reaches, comes back loose.
            if (o.loosen && !o.cruft) {
                int64_t limit = 0;
                bool limited = !o.unpack_unreachable.empty() && expiry(o.unpack_unreachable, limit) && limit;
                for (auto& p : s.packs) {
                    if (kept_pack(p) || std::find(made.begin(), made.end(), p.name) != made.end()) continue;
                    for (auto& id : p.ids) {
                        if (reach.count(id) || s.loose_at.count(id) || in_kept.count(id)) continue;
                        if (limited && p.mtime <= limit && !o.keep_unreachable) continue;
                        git_odb_object* ob = nullptr;
                        if (git_odb_read(&ob, odb.get(), &id) < 0) continue;
                        std::string hx = hexs(id);
                        write_loose(g, s.objdir, id, git_odb_object_type(ob), git_odb_object_data(ob), git_odb_object_size(ob));
                        git_odb_object_free(ob);
                        vfs::set_mtime(s.objdir + "/" + hx.substr(0, 2) + "/" + hx.substr(2), p.mtime);
                        s.loose_at[id] = 0;
                    }
                }
            }
            odb.reset();
            close_repo(g);
            for (auto& p : s.packs) {
                if (kept_pack(p) || std::find(made.begin(), made.end(), p.name) != made.end()) continue;
                for (const char* ext : {".pack", ".idx", ".rev", ".mtimes", ".bitmap", ".promisor"}) {
                    std::string f = p.base + ext;
                    if (vfs::exists(f)) {
                        g.c.before_write(f);
                        vfs::remove_file(f);
                    }
                }
            }
            if (!reopen(g)) return 128;
        }
        prune_packed(g, false, true);
    }
    if (!o.no_info) {
        if (!g.repo && !reopen(g)) return 128;
        update_server_info(g);
    }
    return 0;
}

// git prune-packed: loose objects a pack has too go.
void prune_packed(Git& g, bool dry_run, bool quiet) {
    Store s;
    s.scan(g);
    std::set<std::string> dirs;
    for (auto& l : s.loose) {
        if (!s.packed(l.id)) continue;
        if (dry_run) {
            g.c.out += "rm -f " + shown(g, l.path) + "\n";
            continue;
        }
        g.c.before_write(l.path);
        vfs::remove_file(l.path);
        dirs.insert(vfs::dirname(l.path));
    }
    for (auto& d : dirs) remove_empty_dir(d);
}

// ── prune ──

struct PruneOpts {
    bool dry_run = false, verbose = false;
    bool expire_set = false;
    int64_t expire = INT64_MAX;
    std::vector<git_oid> heads;
};

int prune(Git& g, const PruneOpts& o) {
    Store s;
    s.scan(g);
    G<git_odb> odb;
    if (git_repository_odb(odb.out(), g.repo) < 0) return g.gfail();
    std::vector<Root> roots;
    collect_roots(g, 7, roots);
    std::vector<git_oid> ids = root_ids(roots);
    ids.insert(ids.end(), o.heads.begin(), o.heads.end());
    Marker m(odb.get());
    m.walk(ids);
    // Recent objects are kept, and what they name.
    if (o.expire != INT64_MAX) {
        std::vector<git_oid> recent;
        for (auto& l : s.loose)
            if (!m.seen.count(l.id) && l.mtime > o.expire) recent.push_back(l.id);
        for (auto& p : s.packs)
            for (size_t i = 0; i < p.ids.size(); i++) {
                int64_t t = p.cruft ? p.mtimes[i] : p.mtime;
                if (!m.seen.count(p.ids[i]) && t > o.expire) recent.push_back(p.ids[i]);
            }
        m.walk(recent);
    }
    std::string cur_dir;
    bool dir_touched = false;
    auto finish_dir = [&]() {
        if (!cur_dir.empty() && dir_touched && !o.dry_run) remove_empty_dir(cur_dir);
    };
    for (auto& l : s.loose) {
        std::string d = vfs::dirname(l.path);
        if (d != cur_dir) {
            finish_dir();
            cur_dir = d;
            dir_touched = false;
        }
        if (m.seen.count(l.id)) continue;
        if (l.mtime > o.expire) continue;
        if (o.dry_run || o.verbose) {
            size_t len;
            git_object_t t = GIT_OBJECT_INVALID;
            if (git_odb_read_header(&len, &t, odb.get(), &l.id) < 0) t = GIT_OBJECT_INVALID;
            g.c.out += hexs(l.id) + " " + type_name(t) + "\n";
        }
        if (!o.dry_run) {
            g.c.before_write(l.path);
            vfs::remove_file(l.path);
            dir_touched = true;
        }
    }
    finish_dir();
    for (auto& t : s.loose_tmp) {
        std::vector<vfs::Entry> es;
        int64_t mt = 0;
        if (vfs::list_dir(vfs::dirname(t), es))
            for (auto& e : es)
                if (vfs::dirname(t) + "/" + e.name == t) mt = e.mtime;
        if (mt > o.expire) continue;
        if (o.dry_run || o.verbose) g.c.out += "Removing stale temporary file " + shown(g, t) + "\n";
        if (!o.dry_run) {
            g.c.before_write(t);
            vfs::remove_file(t);
        }
    }
    odb.reset();
    prune_packed(g, o.dry_run, !o.verbose);
    return 0;
}

// ── commit-graph ──

int write_commit_graph(Git& g, int source, const std::vector<git_oid>& commits) {
    // source: 0 the packs, 1 reachable from the refs, 2 the commits given.
    if (!g.cfg_bool("core.commitGraph", true)) return 0;
    std::string info = g.commondir + "/objects/info";
    vfs::mkdirs(info);
    git_commit_graph_writer_options opts = GIT_COMMIT_GRAPH_WRITER_OPTIONS_INIT;
    git_commit_graph_writer* w = nullptr;
    if (git_commit_graph_writer_new(&w, g.gp(info).c_str(), &opts) < 0) return g.gfail();
    int rc = 0;
    G<git_revwalk> walk;
    if (git_revwalk_new(walk.out(), g.repo) < 0) rc = -1;
    if (rc == 0) {
        if (source == 1) {
            for (auto& r : all_refs(g)) {
                G<git_object> o, c;
                if (git_object_lookup(o.out(), g.repo, &r.id, GIT_OBJECT_ANY) == 0 &&
                    git_object_peel(c.out(), o.get(), GIT_OBJECT_COMMIT) == 0)
                    git_revwalk_push(walk.get(), git_object_id(c.get()));
            }
            G<git_commit> h;
            if (g.head_commit(h)) git_revwalk_push(walk.get(), git_commit_id(h.get()));
        } else if (source == 2) {
            for (auto& id : commits) git_revwalk_push(walk.get(), &id);
        } else {
            Store s;
            s.scan(g);
            for (auto& p : s.packs) {
                G<git_odb> odb;
                git_repository_odb(odb.out(), g.repo);
                for (auto& id : p.ids) {
                    size_t len;
                    git_object_t t;
                    if (git_odb_read_header(&len, &t, odb.get(), &id) == 0 && t == GIT_OBJECT_COMMIT)
                        git_revwalk_push(walk.get(), &id);
                }
            }
        }
        rc = git_commit_graph_writer_add_revwalk(w, walk.get());
    }
    if (rc == 0) {
        g.c.before_write(info + "/commit-graph");
        rc = git_commit_graph_writer_commit(w);
    }
    git_commit_graph_writer_free(w);
    if (rc < 0) return g.gfail();
    return 0;
}

int verify_commit_graph(Git& g) {
    std::string f = g.commondir + "/objects/info/commit-graph", d;
    if (!vfs::read_file(f, d)) return 0;
    if (d.size() < 8 + 20 || memcmp(d.data(), "CGPH", 4) != 0) {
        g.c.err += "error: commit-graph signature " + std::string("does not match signature") + "\n";
        return 1;
    }
    if (sha1_raw(std::string_view(d).substr(0, d.size() - 20)) != d.substr(d.size() - 20)) {
        g.c.err += "error: the commit-graph file has incorrect checksum and is likely corrupt\n";
        return 1;
    }
    return 0;
}

// ── gc ──

int count_loose_17(Git& g) {
    std::vector<vfs::Entry> es;
    int n = 0;
    if (vfs::list_dir(g.commondir + "/objects/17", es))
        for (auto& e : es)
            if (e.name.size() == 38 && is_hex(e.name, 38)) n++;
    return n;
}
bool too_many_loose(Git& g) {
    int64_t limit = g.cfg_int("gc.auto", 6700);
    if (limit <= 0) return false;
    return count_loose_17(g) > (int)((limit + 255) / 256);
}
bool too_many_packs(Git& g) {
    int64_t limit = g.cfg_int("gc.autoPackLimit", 50);
    if (limit <= 0) return false;
    Store s;
    s.scan(g);
    int n = 0;
    for (auto& p : s.packs)
        if (!p.keep) n++;
    return limit < n;
}

struct GcOpts {
    bool aggressive = false, autogc = false, quiet = false, force = false, keep_largest = false;
    int cruft = -1;
    std::string prune_expire;   // "" none (--no-prune)
    bool no_prune = false;
};

int gc(Git& g, GcOpts o) {
    if (!g.cfg_str("gc.pruneExpire").empty() && o.prune_expire.empty() && !o.no_prune) o.prune_expire = g.cfg_str("gc.pruneExpire");
    if (o.prune_expire.empty() && !o.no_prune) o.prune_expire = "2.weeks.ago";
    if (!o.no_prune) {
        int64_t t;
        if (!expiry(o.prune_expire, t)) return g.fatal("invalid value for 'gc.pruneexpire': '" + o.prune_expire + "'");
    }
    bool cruft = o.cruft >= 0 ? o.cruft : g.cfg_bool("gc.cruftPacks", true);
    RepackOpts ro;
    ro.del = true;
    ro.quiet = o.quiet;
    auto add_all = [&]() {
        if (!o.no_prune && o.prune_expire == "now") {
            ro.all = true;
        } else if (cruft) {
            ro.cruft = true;
            if (!o.no_prune) ro.cruft_expiration = o.prune_expire;
        } else {
            ro.loosen = true;
            if (!o.no_prune) ro.unpack_unreachable = o.prune_expire;
        }
    };
    if (o.autogc) {
        if (g.cfg_int("gc.auto", 6700) <= 0) return 0;
        if (too_many_packs(g)) add_all();
        else if (too_many_loose(g)) ro.no_bitmap = true;
        else return 0;
        if (!o.quiet) {
            if (g.cfg_bool("gc.autoDetach", true))
                g.c.err += "Auto packing the repository in background for optimum performance.\n";
            else
                g.c.err += "Auto packing the repository for optimum performance.\n";
            g.c.err += "See \"git help gc\" for manual housekeeping.\n";
        }
    } else {
        add_all();
    }
    std::string pr = g.cfg_str("gc.packRefs", "true");
    bool bare = g.workdir.empty();
    if (pr == "true" || (pr == "notbare" && !bare)) {
        int rc = pack_refs(g, true, true, {}, {});
        if (rc) return rc;
        if (!reopen(g)) return 128;
    }
    if (g.cfg_str("gc.reflogExpire") != "never" || g.cfg_str("gc.reflogExpireUnreachable") != "never") {
        ExpireOpts eo;
        for (auto& [ref, path] : reflog_files(g, false)) expire_one(g, ref, path, eo, nullptr);
    }
    int rc = repack(g, ro);
    if (rc) return rc;
    if (!g.repo && !reopen(g)) return 128;
    if (!o.no_prune) {
        PruneOpts po;
        expiry(o.prune_expire, po.expire);
        if (!reopen(g)) return 128;
        rc = prune(g, po);
        if (rc) return rc;
    }
    std::string wte = g.cfg_str("gc.worktreePruneExpire", "3.months.ago");
    if (wte != "never" && vfs::is_dir(g.commondir + "/worktrees")) {
        std::string so = g.c.out;
        g.cmd_worktree({"prune", "--expire", wte});
        g.c.out = so;
    }
    if (g.cfg_bool("gc.writeCommitGraph", true)) {
        if (!reopen(g)) return 128;
        write_commit_graph(g, 1, {});
    }
    if (o.autogc && too_many_loose(g))
        g.warning("There are too many unreachable loose objects; run 'git prune' to remove them.");
    return 0;
}

// ── fsck ──

struct FsckOpts {
    bool unreachable = false, dangling = true, tags = false, root = false, cache = true, reflogs = true, full = true,
         connectivity_only = false, strict = false, lost_found = false, name_objects = false, verbose = false;
    std::vector<std::string> heads;
};

// git's object table: where each object lands, so the report comes out in
// git's order.
struct ObjTable {
    std::vector<int> slot;
    std::vector<git_oid> objs;
    OidMap<int> where;
    size_t nr = 0;
    void put(int k) {
        const unsigned char* p = objs[k].id;
        uint32_t h = (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
        size_t j = h & (slot.size() - 1);
        while (slot[j] >= 0)
            if (++j >= slot.size()) j = 0;
        slot[j] = k;
    }
    void add(const git_oid& id) {
        if (where.count(id)) return;
        if (slot.empty() || slot.size() - 1 <= nr * 2) {
            size_t n = slot.size() < 32 ? 32 : slot.size() * 2;
            std::vector<int> old = std::move(slot);
            slot.assign(n, -1);
            for (int k : old)
                if (k >= 0) put(k);
        }
        int k = (int)objs.size();
        objs.push_back(id);
        where[id] = k;
        put(k);
        nr++;
    }
};

struct FsckObj {
    git_object_t type = GIT_OBJECT_INVALID;
    bool has = false, used = false, reachable = false;
    std::vector<Kid> kids;
};

// A loose object read as git reads it: false (and git's errors) when it is corrupt.
bool check_loose(Git& g, const LooseObj& l, git_object_t& type, std::string& data, std::string& err) {
    std::string raw;
    std::string path = shown(g, l.path);
    if (!vfs::read_file(l.path, raw)) {
        err = "error: unable to open loose object " + hexs(l.id) + "\n";
        return false;
    }
    z_stream zs;
    memset(&zs, 0, sizeof zs);
    inflateInit(&zs);
    zs.next_in = (Bytef*)raw.data();
    zs.avail_in = (uInt)raw.size();
    std::string out;
    char buf[65536];
    int rc;
    do {
        zs.next_out = (Bytef*)buf;
        zs.avail_out = sizeof buf;
        rc = inflate(&zs, Z_NO_FLUSH);
        out.append(buf, sizeof buf - zs.avail_out);
        if (rc != Z_OK && rc != Z_STREAM_END) break;
    } while (rc != Z_STREAM_END && zs.avail_in);
    std::string zmsg = zs.msg ? zs.msg : "";
    inflateEnd(&zs);
    size_t nul = out.find('\0');
    if (rc != Z_STREAM_END && (nul == std::string::npos || out.empty())) {
        err = "error: inflate: data stream error (" + zmsg + ")\nerror: unable to unpack header of " + path +
              "\nerror: " + hexs(l.id) + ": object corrupt or missing: " + path + "\n";
        return false;
    }
    std::string hdr = nul == std::string::npos ? out : out.substr(0, nul);
    size_t sp = hdr.find(' ');
    git_object_t t = sp == std::string::npos ? GIT_OBJECT_INVALID : git_object_string2type(hdr.substr(0, sp).c_str());
    if (t == GIT_OBJECT_INVALID || nul == std::string::npos) {
        err = "error: unable to parse header of " + path + "\nerror: " + hexs(l.id) + ": object corrupt or missing: " + path + "\n";
        return false;
    }
    if (rc != Z_STREAM_END) {
        err = "error: inflate: data stream error (" + zmsg + ")\nerror: unable to unpack contents of " + path +
              "\nerror: " + hexs(l.id) + ": object corrupt or missing: " + path + "\n";
        return false;
    }
    if (sha1_hex(out) != hexs(l.id)) {
        err = "error: hash mismatch for " + path + " (expected " + hexs(l.id) + ")\nerror: " + hexs(l.id) +
              ": object corrupt or missing: " + path + "\n";
        return false;
    }
    type = t;
    data = out.substr(nul + 1);
    return true;
}

void kids_from_data(git_object_t t, const std::string& d, std::vector<Kid>& out) {
    out.clear();
    if (t == GIT_OBJECT_TREE) {
        size_t i = 0, n = d.size();
        while (i < n) {
            size_t sp = d.find(' ', i);
            if (sp == std::string::npos) break;
            size_t nul = d.find('\0', sp);
            if (nul == std::string::npos || nul + 21 > n) break;
            std::string mode = d.substr(i, sp - i);
            Kid k;
            k.name = d.substr(sp + 1, nul - sp - 1);
            git_oid_fromraw(&k.id, (const unsigned char*)d.data() + nul + 1);
            i = nul + 21;
            if (mode == "160000") continue;
            k.type = mode == "40000" || mode == "040000" ? GIT_OBJECT_TREE : GIT_OBJECT_BLOB;
            out.push_back(k);
        }
        return;
    }
    if (t != GIT_OBJECT_COMMIT && t != GIT_OBJECT_TAG) return;
    size_t p = 0;
    git_oid target{};
    bool has = false;
    git_object_t tagged = GIT_OBJECT_ANY;
    while (p < d.size()) {
        size_t e = d.find('\n', p);
        if (e == std::string::npos) e = d.size();
        std::string l = d.substr(p, e - p);
        if (l.empty()) break;
        Kid k;
        if (t == GIT_OBJECT_COMMIT && starts(l, "tree ") && from_hex(l.substr(5), k.id)) {
            k.type = GIT_OBJECT_TREE;
            out.push_back(k);
        } else if (t == GIT_OBJECT_COMMIT && starts(l, "parent ") && from_hex(l.substr(7), k.id)) {
            k.type = GIT_OBJECT_COMMIT;
            out.push_back(k);
        } else if (t == GIT_OBJECT_TAG && starts(l, "object ") && from_hex(l.substr(7), target)) {
            has = true;
        } else if (t == GIT_OBJECT_TAG && starts(l, "type ")) {
            tagged = git_object_string2type(l.substr(5).c_str());
        }
        p = e + 1;
    }
    if (has) out.push_back({target, tagged == GIT_OBJECT_INVALID ? GIT_OBJECT_ANY : tagged, ""});
}

std::string tag_name_of(const std::string& d) {
    size_t p = d.find("\ntag ");
    if (p == std::string::npos) return "";
    size_t e = d.find('\n', p + 5);
    return d.substr(p + 5, e == std::string::npos ? std::string::npos : e - p - 5);
}

int fsck(Git& g, const FsckOpts& o) {
    Store s;
    s.scan(g);
    G<git_odb> odb;
    if (git_repository_odb(odb.out(), g.repo) < 0) return g.gfail();
    int errors = 0;   // 1 object, 2 reachable, 4 pack, 8 refs
    ObjTable table;
    OidMap<FsckObj> objs;
    std::string out;
    auto note = [&](const git_oid& id, git_object_t want) {
        table.add(id);
        FsckObj& f = objs[id];
        if (!f.has && f.type == GIT_OBJECT_INVALID && want != GIT_OBJECT_ANY) f.type = want;
    };
    auto checked = [&](const git_oid& id, git_object_t t, const std::string& data) {
        table.add(id);
        FsckObj& f = objs[id];
        f.has = true;
        f.type = t;
        kids_from_data(t, data, f.kids);
        for (auto& k : f.kids) {
            note(k.id, k.type);
            objs[k.id].used = true;
        }
        if (o.root && t == GIT_OBJECT_COMMIT && data.find("\nparent ") == std::string::npos && !starts(data, "parent "))
            out += "root " + hexs(id) + "\n";
        if (o.tags && t == GIT_OBJECT_TAG && !f.kids.empty())
            out += std::string("tagged ") + type_name(f.kids[0].type == GIT_OBJECT_ANY ? GIT_OBJECT_INVALID : f.kids[0].type) + " " +
                   hexs(f.kids[0].id) + " (" + tag_name_of(data) + ") in " + hexs(id) + "\n";
    };
    // Every object there is: the loose ones, then the packs'.
    for (auto& l : s.loose) {
        if (o.connectivity_only) {
            size_t len;
            git_object_t t;
            git_odb_object* ob = nullptr;
            if (git_odb_read_header(&len, &t, odb.get(), &l.id) == 0 && (t == GIT_OBJECT_BLOB || git_odb_read(&ob, odb.get(), &l.id) == 0)) {
                std::string d = ob ? std::string((const char*)git_odb_object_data(ob), git_odb_object_size(ob)) : "";
                if (ob) git_odb_object_free(ob);
                checked(l.id, t, d);
            }
            continue;
        }
        git_object_t t;
        std::string d, err;
        if (!check_loose(g, l, t, d, err)) {
            g.c.err += err;
            errors |= 1;
            table.add(l.id);
            continue;
        }
        checked(l.id, t, d);
    }
    for (auto& p : s.packs) {
        std::vector<size_t> ord(p.ids.size());
        for (size_t i = 0; i < ord.size(); i++) ord[i] = i;
        std::sort(ord.begin(), ord.end(), [&](size_t a, size_t b) { return p.offs[a] < p.offs[b]; });
        for (size_t i : ord) {
            const git_oid& id = p.ids[i];
            if (objs.count(id) && objs[id].has) continue;
            git_odb_object* ob = nullptr;
            if (git_odb_read(&ob, odb.get(), &id) < 0) {
                g.c.err += "error: cannot unpack " + hexs(id) + " from " + shown(g, p.base + ".pack") + "\n";
                errors |= 4;
                continue;
            }
            std::string d((const char*)git_odb_object_data(ob), git_odb_object_size(ob));
            git_object_t t = git_odb_object_type(ob);
            git_odb_object_free(ob);
            checked(id, t, d);
        }
    }
    // Where reachability starts: each root is marked at once, then git walks
    // what it names, the last root first, and says when a link is broken.
    std::vector<git_oid> pending;
    auto mark = [&](const git_oid& id, git_object_t type, const git_oid* parent) {
        table.add(id);
        FsckObj& f = objs[id];
        if (!f.has && f.type == GIT_OBJECT_INVALID && type != GIT_OBJECT_ANY) f.type = type;
        if (f.reachable) return;
        f.reachable = true;
        if (!f.has) {
            if (parent && !git_odb_exists(odb.get(), &id)) {
                char buf[256];
                snprintf(buf, sizeof buf, "broken link from %7s %s\n              to %7s %s\n", type_name(objs[*parent].type),
                         hexs(*parent).c_str(), type_name(f.type), hexs(id).c_str());
                out += buf;
                errors |= 2;
            }
            return;
        }
        pending.push_back(id);
    };
    int default_refs = 0;
    auto has = [&](const git_oid& id) {
        auto it = objs.find(id);
        return it != objs.end() && it->second.has;
    };
    if (!o.heads.empty()) {
        for (auto& h : o.heads) {
            G<git_object> ob(g.rev(h));
            if (!ob) {
                g.c.err += "error: invalid parameter: expected sha1, got '" + h + "'\n";
                continue;
            }
            mark(*git_object_id(ob.get()), GIT_OBJECT_ANY, nullptr);
            default_refs++;
        }
    } else {
        std::vector<Root> rs;
        collect_roots(g, 1 | (o.reflogs ? 2 : 0) | (o.cache ? 4 : 0), rs);
        for (auto& w : list_worktrees(g, true)) {
            std::string hd;
            vfs::read_file(w.gitdir + "/HEAD", hd);
            hd = trim(hd);
            if (starts(hd, "ref:")) {
                std::string target = trim(hd.substr(4));
                git_oid id;
                if (git_reference_name_to_id(&id, g.repo, target.c_str()) < 0) {
                    std::string br = starts(target, "refs/heads/") ? target.substr(11) : target;
                    g.c.err += "notice: HEAD points to an unborn branch (" + br + ")\n";
                }
            }
        }
        for (auto& r : rs) {
            if (r.kind == 0 || r.kind == 1) {
                if (!has(r.id)) {
                    g.c.err += "error: " + r.name + ": invalid sha1 pointer " + hexs(r.id) + "\n";
                    errors |= 2;
                    continue;
                }
                default_refs++;
                objs[r.id].used = true;
            } else if (r.kind == 2) {
                if (!has(r.id)) {
                    g.c.err += "error: " + r.name + ": invalid reflog entry " + hexs(r.id) + "\n";
                    errors |= 2;
                    continue;
                }
                objs[r.id].used = true;
            } else {
                objs[r.id].used = true;
            }
            mark(r.id, r.type, nullptr);
        }
    }
    while (!pending.empty()) {
        git_oid id = pending.back();
        pending.pop_back();
        std::vector<Kid> kids = objs[id].kids;
        for (auto& k : kids) mark(k.id, k.type, &id);
    }
    bool show_unreachable = o.unreachable;
    if (!default_refs && o.heads.empty()) {
        g.c.err += "notice: No default references\n";
        show_unreachable = false;
    }
    for (int k : table.slot) {
        if (k < 0) continue;
        const git_oid& id = table.objs[k];
        FsckObj& f = objs[id];
        if (f.reachable) {
            if (!f.has) {
                out += std::string("missing ") + type_name(f.type) + " " + hexs(id) + "\n";
                errors |= 2;
            }
            continue;
        }
        if (!f.has) continue;
        if (show_unreachable) {
            out += std::string("unreachable ") + type_name(f.type) + " " + hexs(id) + "\n";
            continue;
        }
        if (f.used) continue;
        if (o.dangling) out += std::string("dangling ") + type_name(f.type) + " " + hexs(id) + "\n";
        if (o.lost_found) {
            std::string dir = g.gitdir + "/lost-found/" + (f.type == GIT_OBJECT_COMMIT ? "commit" : "other");
            std::string file = dir + "/" + hexs(id);
            vfs::mkdirs(dir);
            g.c.before_write(file);
            std::string content = hexs(id) + "\n";
            if (f.type == GIT_OBJECT_BLOB) {
                git_odb_object* ob = nullptr;
                if (git_odb_read(&ob, odb.get(), &id) == 0) {
                    content.assign((const char*)git_odb_object_data(ob), git_odb_object_size(ob));
                    git_odb_object_free(ob);
                }
            }
            vfs::write_file(file, content);
        }
    }
    g.c.out += out;
    if (o.full && !o.connectivity_only && verify_commit_graph(g)) errors |= 16;
    return errors;
}

int64_t blocks(uint64_t size) { return (int64_t)((size + 4095) / 4096 * 4096); }

}   // namespace

// ── the commands ──

int Git::cmd_count_objects(std::vector<std::string> a) {
    if (!open(false)) return 128;
    bool verbose = false, human = false;
    for (auto& s : a) {
        if (s == "-v" || s == "--verbose") verbose = true;
        else if (s == "-H" || s == "--human-readable") human = true;
        else {
            c.err += "error: unknown option `" + s.substr(s.find_first_not_of('-')) + "'\n";
            return 129;
        }
    }
    Store s;
    s.scan(*this);
    size_t count = s.loose.size(), in_pack = 0, prune_packable = 0;
    int64_t bytes = 0;
    uint64_t pack_bytes = 0, garbage = 0;
    for (auto& l : s.loose) {
        if (s.packed(l.id)) prune_packable++;
        bytes += blocks(l.size);
    }
    for (auto& p : s.packs) {
        in_pack += p.ids.size();
        pack_bytes += p.pack_size + p.idx_size;
    }
    for (auto& gb : s.garbage) {
        garbage += gb.second;
        if (verbose) c.err += "warning: garbage found: " + shown(*this, gb.first) + "\n";
    }
    // git's strbuf_humanise_bytes.
    auto size = [&](uint64_t b) {
        if (!human) return std::to_string(b / 1024);
        char buf[64];
        if (b > (1u << 30)) {
            snprintf(buf, sizeof buf, "%u.%2.2u GiB", (unsigned)(b >> 30), (unsigned)(b & ((1u << 30) - 1)) / 10737419);
        } else if (b > (1u << 20)) {
            unsigned x = (unsigned)b + 5243;
            snprintf(buf, sizeof buf, "%u.%2.2u MiB", x >> 20, ((x & ((1u << 20) - 1)) * 100) >> 20);
        } else if (b > (1u << 10)) {
            unsigned x = (unsigned)b + 5;
            snprintf(buf, sizeof buf, "%u.%2.2u KiB", x >> 10, ((x & ((1u << 10) - 1)) * 100) >> 10);
        } else {
            snprintf(buf, sizeof buf, b == 1 ? "%u byte" : "%u bytes", (unsigned)b);
        }
        return std::string(buf);
    };
    if (!verbose) {
        c.out += std::to_string(count) + " objects, " + (human ? size(bytes) : std::to_string(bytes / 1024) + " kilobytes") + "\n";
        return 0;
    }
    c.out += "count: " + std::to_string(count) + "\nsize: " + size(bytes) + "\nin-pack: " + std::to_string(in_pack) +
             "\npacks: " + std::to_string(s.packs.size()) + "\nsize-pack: " + size(pack_bytes) +
             "\nprune-packable: " + std::to_string(prune_packable) + "\ngarbage: " + std::to_string(s.garbage.size()) +
             "\nsize-garbage: " + size(garbage) + "\n";
    return 0;
}

int Git::cmd_pack_refs(std::vector<std::string> a) {
    if (!open(false)) return 128;
    bool all = false, prune = true;
    std::vector<std::string> inc, exc;
    for (size_t i = 0; i < a.size(); i++) {
        const std::string& s = a[i];
        std::string v;
        if (s == "--all") all = true;
        else if (s == "--no-all") all = false;
        else if (s == "--prune") prune = true;
        else if (s == "--no-prune") prune = false;
        else if (take_value(a, i, "", "--include", v)) inc.push_back(v);
        else if (take_value(a, i, "", "--exclude", v)) exc.push_back(v);
        else {
            c.err += "error: unknown option `" + s.substr(s.find_first_not_of('-')) + "'\n";
            return 129;
        }
    }
    return pack_refs(*this, all, prune, inc, exc);
}

int Git::cmd_repack(std::vector<std::string> a) {
    if (!open(false)) return 128;
    RepackOpts o;
    for (size_t i = 0; i < a.size(); i++) {
        const std::string& s = a[i];
        std::string v;
        if (s == "-a") o.all = true;
        else if (s == "-A") o.loosen = true;
        else if (s == "-d") o.del = true;
        else if (s == "-q" || s == "--quiet") o.quiet = true;
        else if (s == "-n") o.no_info = true;
        else if (s == "--cruft") o.cruft = true;
        else if (starts(s, "--cruft-expiration=")) o.cruft_expiration = s.substr(19);
        else if (starts(s, "--unpack-unreachable=")) o.unpack_unreachable = s.substr(21);
        else if (s == "--keep-unreachable") o.keep_unreachable = true;
        else if (take_value(a, i, "", "--keep-pack", v)) o.keep_packs.push_back(v);
        else if (s == "-l" || s == "--local" || s == "-f" || s == "-F" || s == "-b" || s == "--write-bitmap-index" ||
                 s == "--no-write-bitmap-index" || s == "-m" || s == "--write-midx" || s == "-i" || s == "--delta-islands" ||
                 s == "-k" || s == "--keep-unreachable" || s == "--pack-kept-objects" || starts(s, "--window") ||
                 starts(s, "--depth") || starts(s, "--threads") || starts(s, "--max-pack-size") || starts(s, "--combine-cruft-below-size") ||
                 starts(s, "--max-cruft-size") || starts(s, "--geometric") || starts(s, "-g"))
            ;
        else if (s == "--no-reuse-delta" || s == "--no-reuse-object")
            ;
        else {
            c.err += "error: unknown option `" + s.substr(s.find_first_not_of('-')) + "'\n";
            return 129;
        }
    }
    if (o.cruft && o.loosen) return fatal("options '--cruft' and '-A' cannot be used together");
    if (o.cruft && o.keep_unreachable) return fatal("options '--cruft' and '--keep-unreachable' cannot be used together");
    if (o.cruft) o.all = true;
    return repack(*this, o);
}

int Git::cmd_prune_packed(std::vector<std::string> a) {
    if (!open(false)) return 128;
    bool dry = false, quiet = false;
    for (auto& s : a) {
        if (s == "-n" || s == "--dry-run") dry = true;
        else if (s == "-q" || s == "--quiet") quiet = true;
        else {
            c.err += "error: unknown option `" + s.substr(s.find_first_not_of('-')) + "'\n";
            return 129;
        }
    }
    prune_packed(*this, dry, quiet);
    return 0;
}

int Git::cmd_prune(std::vector<std::string> a) {
    if (!open(false)) return 128;
    PruneOpts o;
    bool dashdash = false;
    for (size_t i = 0; i < a.size(); i++) {
        const std::string& s = a[i];
        std::string v;
        if (!dashdash && s == "--") {
            dashdash = true;
        } else if (!dashdash && (s == "-n" || s == "--dry-run")) {
            o.dry_run = true;
        } else if (!dashdash && (s == "-v" || s == "--verbose")) {
            o.verbose = true;
        } else if (!dashdash && (s == "--progress" || s == "--no-progress" || s == "--exclude-promisor-objects")) {
        } else if (!dashdash && take_value(a, i, "", "--expire", v)) {
            if (!expiry(v, o.expire)) return fatal("malformed expiration date '" + v + "'");
            if (v == "never") o.expire = 0;
            o.expire_set = true;
        } else if (!dashdash && !s.empty() && s[0] == '-') {
            c.err += "error: unknown option `" + s.substr(s.find_first_not_of('-')) + "'\n";
            return 129;
        } else {
            G<git_object> ob(rev(s));
            if (!ob) return fatal("unrecognized argument: " + s);
            o.heads.push_back(*git_object_id(ob.get()));
        }
    }
    return prune(*this, o);
}

int Git::cmd_gc(std::vector<std::string> a) {
    if (!open(false)) return 128;
    GcOpts o;
    for (size_t i = 0; i < a.size(); i++) {
        const std::string& s = a[i];
        if (s == "--aggressive") o.aggressive = true;
        else if (s == "--auto") o.autogc = true;
        else if (s == "-q" || s == "--quiet") o.quiet = true;
        else if (s == "--no-quiet") o.quiet = false;
        else if (s == "--force") o.force = true;
        else if (s == "--keep-largest-pack") o.keep_largest = true;
        else if (s == "--cruft") o.cruft = 1;
        else if (s == "--no-cruft") o.cruft = 0;
        else if (s == "--prune") o.prune_expire = "2.weeks.ago";
        else if (starts(s, "--prune=")) {
            o.prune_expire = s.substr(8);
            int64_t t;
            if (!expiry(o.prune_expire, t)) return fatal("failed to parse prune expiry value " + o.prune_expire);
            if (o.prune_expire == "never") o.no_prune = true;
        } else if (s == "--no-prune") o.no_prune = true;
        else if (starts(s, "--max-cruft-size") || s == "--detach" || s == "--no-detach")
            ;
        else {
            c.err += "error: unknown option `" + s.substr(s.find_first_not_of('-')) + "'\n";
            return 129;
        }
    }
    return gc(*this, o);
}

int Git::cmd_commit_graph(std::vector<std::string> a) {
    if (!open(false)) return 128;
    if (a.empty()) {
        c.err += "error: need a subcommand\nusage: git commit-graph verify [--object-dir <dir>] [--shallow] [--[no-]progress]\n"
                 "   or: git commit-graph write [--object-dir <dir>] [--append] [--split[=<strategy>]] [--reachable | --stdin-packs | --stdin-commits] [--changed-paths] [--[no-]max-new-filters <n>] [--[no-]progress] <split options>\n";
        return 129;
    }
    std::string sub = a[0];
    if (sub == "verify") return verify_commit_graph(*this);
    if (sub != "write") {
        c.err += "error: unknown subcommand: `" + sub + "'\n";
        return 129;
    }
    int source = 0;
    for (size_t i = 1; i < a.size(); i++) {
        if (a[i] == "--reachable") source = 1;
        else if (a[i] == "--stdin-commits") source = 2;
        else if (a[i] == "--stdin-packs") source = 0;
    }
    std::vector<git_oid> commits;
    if (source == 2)
        for (auto& l : split(*c.in, '\n')) {
            G<git_object> ob(rev(trim(l)));
            if (ob) commits.push_back(*git_object_id(ob.get()));
        }
    return write_commit_graph(*this, source, commits);
}

int Git::cmd_fsck(std::vector<std::string> a) {
    if (!open(false)) return 128;
    FsckOpts o;
    for (auto& s : a) {
        if (s == "--unreachable") o.unreachable = true;
        else if (s == "--no-unreachable") o.unreachable = false;
        else if (s == "--dangling") o.dangling = true;
        else if (s == "--no-dangling") o.dangling = false;
        else if (s == "--tags") o.tags = true;
        else if (s == "--root") o.root = true;
        else if (s == "--cache") o.cache = true;
        else if (s == "--no-cache") o.cache = false;
        else if (s == "--no-reflogs") o.reflogs = false;
        else if (s == "--reflogs") o.reflogs = true;
        else if (s == "--full") o.full = true;
        else if (s == "--no-full") o.full = false;
        else if (s == "--connectivity-only") o.connectivity_only = true;
        else if (s == "--strict") o.strict = true;
        else if (s == "--lost-found") o.lost_found = true;
        else if (s == "--name-objects") o.name_objects = true;
        else if (s == "--no-name-objects") o.name_objects = false;
        else if (s == "-v" || s == "--verbose") o.verbose = true;
        else if (s == "--progress" || s == "--no-progress") {
        } else if (!s.empty() && s[0] == '-') {
            c.err += "error: unknown option `" + s.substr(s.find_first_not_of('-')) + "'\n";
            return 129;
        } else
            o.heads.push_back(s);
    }
    if (o.lost_found) o.dangling = true;
    return fsck(*this, o);
}

int Git::cmd_maintenance(std::vector<std::string> a) {
    static const char* usage =
        "usage: git maintenance <subcommand> [<options>]\n\n";
    if (a.empty()) {
        c.err += "error: need a subcommand\n";
        c.err += usage;
        return 129;
    }
    std::string sub = a[0];
    a.erase(a.begin());
    if (sub == "register" || sub == "unregister") {
        if (!open(false)) return 128;
        bool force = false;
        std::string cfgfile;
        for (size_t i = 0; i < a.size(); i++) {
            std::string v;
            if (a[i] == "--force" && sub == "unregister") force = true;
            else if (take_value(a, i, "", "--config-file", v)) cfgfile = v;
            else {
                c.err += "error: unknown option `" + a[i].substr(a[i].find_first_not_of('-')) + "'\n";
                return 129;
            }
        }
        std::string path = commondir;
        if (ends(path, "/.git")) path = path.substr(0, path.size() - 5);
        std::vector<std::string> args0 = cfgfile.empty() ? std::vector<std::string>{"--global"} : std::vector<std::string>{"--file", cfgfile};
        std::string saved_out = c.out;
        std::vector<std::string> q = args0;
        q.insert(q.end(), {"--get-all", "maintenance.repo"});
        c.out.clear();
        std::string serr = c.err;
        cmd_config(q);
        c.err = serr;
        std::vector<std::string> have = split(c.out, '\n');
        c.out = saved_out;
        bool found = std::find(have.begin(), have.end(), path) != have.end();
        if (sub == "register") {
            if (!found) {
                std::vector<std::string> add = args0;
                add.insert(add.end(), {"--add", "maintenance.repo", path});
                int rc = cmd_config(add);
                if (rc) return rc;
            }
            cmd_config({"maintenance.auto", "false"});
            if (cfg_str("maintenance.strategy").empty()) cmd_config({"maintenance.strategy", "incremental"});
            return 0;
        }
        if (!found) {
            if (force) return 0;
            return fatal("repository '" + path + "' is not registered");
        }
        // The value, as a regex git matches exactly.
        std::string rx = "^";
        for (char ch : path) {
            if (strchr(".^$*+?()[]{}|\\", ch)) rx += '\\';
            rx += ch;
        }
        rx += "$";
        std::vector<std::string> un = args0;
        un.insert(un.end(), {"--unset-all", "maintenance.repo", rx});
        return cmd_config(un);
    }
    if (sub == "start") {
        return fatal("'git maintenance start' needs a scheduler (cron, launchd, systemd), which the console doesn't have: "
                     "run 'git maintenance run' yourself");
    }
    if (sub == "stop") return 0;
    if (sub != "run") {
        c.err += "error: unknown subcommand: `" + sub + "'\n";
        c.err += usage;
        return 129;
    }
    if (!open(false)) return 128;
    bool autorun = false, quiet = false;
    std::string schedule;
    std::vector<std::string> tasks;
    static const std::vector<std::string> known = {"prefetch", "loose-objects", "incremental-repack", "gc", "commit-graph", "pack-refs"};
    for (size_t i = 0; i < a.size(); i++) {
        const std::string& s = a[i];
        std::string v;
        if (s == "--auto") autorun = true;
        else if (s == "--quiet") quiet = true;
        else if (s == "--no-quiet") quiet = false;
        else if (take_value(a, i, "", "--schedule", v)) {
            if (v != "hourly" && v != "daily" && v != "weekly") return fatal("unrecognized --schedule argument '" + v + "'");
            schedule = v;
        } else if (take_value(a, i, "", "--task", v)) {
            if (std::find(known.begin(), known.end(), v) == known.end()) {
                c.err += "error: '" + v + "' is not a valid task\n";
                return 129;
            }
            if (std::find(tasks.begin(), tasks.end(), v) != tasks.end()) {
                c.err += "error: task '" + v + "' cannot be selected multiple times\n";
                return 129;
            }
            tasks.push_back(v);
        } else {
            c.err += "error: unknown option `" + s.substr(s.find_first_not_of('-')) + "'\n";
            return 129;
        }
    }
    if (autorun && !schedule.empty()) return fatal("use at most one of --auto and --schedule=<frequency>");
    if (!tasks.empty() && !schedule.empty()) return fatal("use at most one of --task and --schedule=<frequency>");
    if (tasks.empty()) {
        bool incremental = cfg_str("maintenance.strategy") == "incremental";
        for (auto& t : known) {
            bool on = t == "gc";
            if (incremental) on = t != "gc";
            on = cfg_bool("maintenance." + t + ".enabled", on);
            if (!schedule.empty()) {
                std::string def;
                if (incremental) {
                    if (t == "commit-graph" || t == "prefetch") def = "hourly";
                    else if (t == "loose-objects" || t == "incremental-repack") def = "daily";
                    else if (t == "pack-refs") def = "weekly";
                }
                std::string sch = cfg_str("maintenance." + t + ".schedule", def);
                int rank_s = schedule == "hourly" ? 1 : schedule == "daily" ? 2 : 3;
                int rank_t = sch == "hourly" ? 1 : sch == "daily" ? 2 : sch == "weekly" ? 3 : 0;
                on = on && rank_t && rank_t <= rank_s;
            }
            if (on) tasks.push_back(t);
        }
    }
    std::string lock = commondir + "/objects/maintenance.lock";
    if (vfs::exists(lock)) {
        c.err += "error: lock file '" + lock + "' exists, skipping maintenance\n";
        return 0;
    }
    vfs::write_file(lock, "");
    int result = 0;
    for (auto& t : tasks) {
        int rc = 0;
        if (t == "gc") {
            GcOpts go;
            go.autogc = autorun;
            go.quiet = quiet;
            rc = gc(*this, go);
        } else if (t == "commit-graph") {
            if (autorun) {
                // Only when 100 commits or more aren't in the graph yet.
                int64_t lim = cfg_int("maintenance.commit-graph.auto", 100);
                if (lim == 0) continue;
            }
            rc = write_commit_graph(*this, 1, {});
        } else if (t == "pack-refs") {
            rc = pack_refs(*this, true, true, {}, {});
        } else if (t == "loose-objects") {
            Store s;
            s.scan(*this);
            int64_t lim = cfg_int("maintenance.loose-objects.auto", 100);
            if (autorun && (lim == 0 || (int64_t)s.loose.size() < lim)) continue;
            prune_packed(*this, false, true);
            Store s2;
            s2.scan(*this);
            std::vector<git_oid> ids;
            for (auto& l : s2.loose)
                if (ids.size() < 50000) ids.push_back(l.id);
            if (!ids.empty()) {
                std::string name;
                if (!write_pack(*this, s2.objdir, ids, {}, nullptr, name, "loose")) rc = gfail();
                else c.out += name.substr(6) + "\n";   // what git's pack-objects prints
            }
        } else if (t == "prefetch") {
            StrArray remotes;
            git_remote_list(&remotes.a, repo);
            for (size_t k = 0; k < remotes.a.count; k++) {
                std::string r = remotes.a.strings[k];
                std::string so = c.out;
                int frc = cmd_fetch({r, "--prune", "--no-tags", "--no-write-fetch-head", "--recurse-submodules=no", "--quiet",
                                     "+refs/heads/*:refs/prefetch/remotes/" + r + "/*"});
                c.out = so;
                if (frc) {
                    c.err += "error: failed to prefetch remotes\n";
                    rc = 1;
                }
            }
        } else if (t == "incremental-repack") {
            c.err += "error: task 'incremental-repack' needs a multi-pack-index, which OpenCodeNX's git doesn't write\n";
            rc = 1;
        }
        if (rc) {
            c.err += "error: task '" + t + "' failed\n";
            result = 1;
        }
    }
    vfs::remove_file(lock);
    return result;
}

// git reflog expire and delete (from cmd_reflog).
int reflog_expire_cmd(Git& g, std::vector<std::string> a) {
    ExpireOpts o;
    bool all = false, single = false;
    std::vector<std::string> refs;
    for (size_t i = 0; i < a.size(); i++) {
        const std::string& s = a[i];
        if (starts(s, "--expire=")) {
            if (!expiry(s.substr(9), o.expire)) return g.error("invalid timestamp '" + s.substr(9) + "' given to '--expire'", 129);
            o.expire_given = true;
        } else if (starts(s, "--expire-unreachable=")) {
            if (!expiry(s.substr(21), o.unreach)) return g.error("invalid timestamp '" + s.substr(21) + "' given to '--expire-unreachable'", 129);
            o.unreach_given = true;
        } else if (s == "--rewrite") o.rewrite = true;
        else if (s == "--updateref") o.updateref = true;
        else if (s == "--stale-fix") o.stale_fix = true;
        else if (s == "-n" || s == "--dry-run") o.dry_run = true;
        else if (s == "--verbose") o.verbose = true;
        else if (s == "--all") all = true;
        else if (s == "--single-worktree") single = true;
        else if (!s.empty() && s[0] == '-') {
            g.c.err += "error: unknown option `" + s.substr(s.find_first_not_of('-')) + "'\n";
            return 129;
        } else
            refs.push_back(s);
    }
    int status = 0;
    if (all)
        for (auto& [ref, path] : reflog_files(g, single)) expire_one(g, ref, path, o, nullptr);
    for (auto& r : refs) {
        std::string full = full_ref(g, r);
        std::string path = (full == "HEAD" ? g.gitdir : g.commondir) + "/logs/" + full;
        git_oid id;
        if (git_reference_name_to_id(&id, g.repo, full.c_str()) < 0) {
            g.c.err += "error: " + r + " points nowhere!\n";
            status = 255;
            continue;
        }
        if (vfs::is_file(path)) expire_one(g, full, path, o, nullptr);
    }
    return status;
}

int reflog_delete_cmd(Git& g, std::vector<std::string> a) {
    ExpireOpts o;
    std::vector<std::string> specs;
    for (auto& s : a) {
        if (s == "--rewrite") o.rewrite = true;
        else if (s == "--updateref") o.updateref = true;
        else if (s == "-n" || s == "--dry-run") o.dry_run = true;
        else if (s == "--verbose") o.verbose = true;
        else if (!s.empty() && s[0] == '-') {
            g.c.err += "error: unknown option `" + s.substr(s.find_first_not_of('-')) + "'\n";
            return 129;
        } else
            specs.push_back(s);
    }
    if (specs.empty()) {
        g.c.err += "error: no reflog specified to delete\n";
        return 255;
    }
    int status = 0;
    std::map<std::string, std::vector<size_t>> todo;
    std::vector<std::string> order;
    for (auto& s : specs) {
        size_t at = s.find("@{");
        if (at == std::string::npos || s.back() != '}') {
            g.c.err += "error: not a reflog: " + s + "\n";
            status = 255;
            continue;
        }
        std::string ref = s.substr(0, at), n = s.substr(at + 2, s.size() - at - 3);
        if (ref.empty()) ref = "HEAD";
        std::string full = full_ref(g, ref);
        std::string path = (full == "HEAD" ? g.gitdir : g.commondir) + "/logs/" + full;
        if (!vfs::is_file(path)) {
            g.c.err += "error: no reflog for '" + s + "'\n";
            status = 255;
            continue;
        }
        bool digits = !n.empty() && std::all_of(n.begin(), n.end(), [](char ch) { return isdigit((unsigned char)ch); });
        if (!digits) {
            g.c.err += "error: invalid reflog entry " + s + "\n";
            status = 255;
            continue;
        }
        if (!todo.count(full)) order.push_back(full);
        todo[full].push_back((size_t)atol(n.c_str()));
    }
    for (auto& full : order) {
        std::string path = (full == "HEAD" ? g.gitdir : g.commondir) + "/logs/" + full;
        expire_one(g, full, path, o, &todo[full]);
    }
    return status;
}

}   // namespace oc::nxsh::git
