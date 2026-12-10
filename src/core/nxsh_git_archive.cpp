// nxsh_git_archive.cpp — git archive: a tree as tar, tar.gz or zip, the
// bytes git 2.43 writes (a pax header naming the commit, ustar entries as
// root with tar.umask, records of 10240 bytes; zip entries with git's
// extra time field, deflated when that is smaller). Attributes from the
// archived tree: export-ignore and export-subst. The layout follows git's
// output; none of git's code is used.
#include <zlib.h>

#include <algorithm>
#include <cstring>
#include <ctime>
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

const char kArchiveUsage[] =
    "usage: git archive [<options>] <tree-ish> [<path>...]\n"
    "   or: git archive --list\n"
    "   or: git archive --remote <repo> [--exec <cmd>] [<options>] <tree-ish> [<path>...]\n"
    "   or: git archive --remote <repo> [--exec <cmd>] --list\n"
    "\n"
    "    --[no-]format <fmt>   archive format\n"
    "    --[no-]prefix <prefix>\n"
    "                          prepend prefix to each pathname in the archive\n"
    "    --[no-]add-file <file>\n"
    "                          add untracked file to archive\n"
    "    --[no-]add-virtual-file <path:content>\n"
    "                          add untracked file to archive\n"
    "    -o, --[no-]output <file>\n"
    "                          write the archive to this file\n"
    "    --[no-]worktree-attributes\n"
    "                          read .gitattributes in working directory\n"
    "    -v, --[no-]verbose    report archived files on stderr\n"
    "    --mtime <time>        set modification time of archive entries\n"
    "    -NUM                  set compression level\n"
    "\n"
    "    -l, --[no-]list       list supported archive formats\n"
    "\n"
    "    --[no-]remote <repo>  retrieve the archive from remote repository <repo>\n"
    "    --[no-]exec <command> path to the remote git-upload-archive command\n"
    "\n";

// One thing to put in the archive, in the order git writes them.
struct Entry {
    std::string path;     // with the prefix; directories end in "/"
    unsigned mode = 0;    // git's: 040000, 0100644, 0100755, 0120000, 0160000
    git_oid id{};
    std::string data;
};

// ── tar ──

struct Tar {
    std::string out;
    unsigned umask_ = 002;
    long long mtime = 0;

    void octal(char* field, size_t width, unsigned long long v) {
        char buf[32];   // width - 1 digits and a NUL
        int n = snprintf(buf, sizeof buf, "%0*llo", (int)width - 1, v);
        memcpy(field, buf, std::min<size_t>((size_t)n + 1, width));
    }
    void header(char* h, unsigned mode, unsigned long long size, char type) {
        octal(h + 100, 8, mode & 07777);
        octal(h + 108, 8, 0);
        octal(h + 116, 8, 0);
        octal(h + 124, 12, (mode & 0170000) == 0100000 ? size : 0);
        octal(h + 136, 12, (unsigned long long)mtime);
        h[156] = type;
        memcpy(h + 257, "ustar", 6);
        memcpy(h + 263, "00", 2);
        strcpy(h + 265, "root");
        strcpy(h + 297, "root");
        octal(h + 329, 8, 0);
        octal(h + 337, 8, 0);
        memset(h + 148, ' ', 8);
        unsigned sum = 0;
        for (int i = 0; i < 512; i++) sum += (unsigned char)h[i];
        octal(h + 148, 8, sum);
    }
    void blocked(const std::string& d) {
        out += d;
        if (d.size() % 512) out.append(512 - d.size() % 512, '\0');
    }
    static std::string pax_record(const std::string& key, const std::string& val) {
        // "<len> key=value\n", the length counting itself.
        size_t n = key.size() + val.size() + 3, len = n + 1;
        while (std::to_string(len).size() + n != len) len++;
        return std::to_string(len) + " " + key + "=" + val + "\n";
    }
    void ext_header(const std::string& name, const std::string& body, char type) {
        char h[512] = {0};
        memcpy(h, name.data(), std::min<size_t>(name.size(), 100));
        header(h, 0100666, body.size(), type);
        out.append(h, 512);
        blocked(body);
    }
    void global(const std::string& commit_hex) {
        std::string body;
        if (!commit_hex.empty()) body += pax_record("comment", commit_hex);
        if (mtime > 077777777777LL) {
            body += pax_record("mtime", std::to_string(mtime));
            mtime = 077777777777LL;
        }
        if (!body.empty()) ext_header("pax_global_header", body, 'g');
    }
    static size_t path_prefix(const std::string& p, size_t maxlen) {
        size_t i = p.size();
        if (i > 1 && p[i - 1] == '/') i--;
        if (i > maxlen) i = maxlen;
        do {
            i--;
        } while (i > 0 && p[i] != '/');
        return i;
    }
    void entry(Git& g, const Entry& e) {
        char h[512] = {0};
        unsigned mode = e.mode;
        char type;
        if ((mode & 0170000) == 040000 || (mode & 0170000) == 0160000) {
            type = '5';
            mode = (mode | 0777) & ~umask_;
        } else if ((mode & 0170000) == 0120000) {
            type = '2';
            mode |= 0777;
        } else {
            type = '0';
            mode = (mode | ((mode & 0100) ? 0777 : 0666)) & ~umask_;
        }
        std::string ext, hexid = g.hex(&e.id);
        const std::string& p = e.path;
        if (p.size() > 100) {
            size_t plen = path_prefix(p, 155);
            size_t rest = p.size() - plen - 1;
            if (plen > 0 && rest <= 100) {
                memcpy(h + 345, p.data(), plen);
                memcpy(h, p.data() + plen + 1, rest);
            } else {
                snprintf(h, 100, "%s.data", hexid.c_str());
                ext += pax_record("path", p);
            }
        } else {
            memcpy(h, p.data(), p.size());
        }
        if (type == '2') {
            if (e.data.size() > 100) {
                snprintf(h + 157, 100, "see %s.paxheader", hexid.c_str());
                ext += pax_record("linkpath", e.data);
            } else {
                memcpy(h + 157, e.data.data(), e.data.size());
            }
        }
        unsigned long long size = e.data.size();
        if (type == '0' && size > 077777777777ULL) {
            ext += pax_record("size", std::to_string(size));
            size = 0;
        }
        header(h, (type == '0' ? 0100000 : type == '2' ? 0120000 : 040000) | (mode & 07777), size, type);
        if (!ext.empty()) ext_header(hexid + ".paxheader", ext, 'x');
        out.append(h, 512);
        if (type == '0' && !e.data.empty()) blocked(e.data);
    }
    void finish() {
        // Two empty records at least, up to a whole block of 20.
        size_t total = out.size() + 1024;
        total = (total + 10239) / 10240 * 10240;
        out.append(total - out.size(), '\0');
    }
};

// ── zip ──

void le16(std::string& s, unsigned v) {
    s += (char)(v & 0xff);
    s += (char)((v >> 8) & 0xff);
}
void le32(std::string& s, unsigned long v) {
    for (int i = 0; i < 4; i++) s += (char)((v >> (8 * i)) & 0xff);
}

bool deflate_raw(const std::string& in, int level, std::string& out) {
    z_stream z{};
    if (deflateInit2(&z, level, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY) != Z_OK) return false;
    out.resize(deflateBound(&z, in.size()));
    z.next_in = (Bytef*)in.data();
    z.avail_in = (uInt)in.size();
    z.next_out = (Bytef*)&out[0];
    z.avail_out = (uInt)out.size();
    int r;
    do r = deflate(&z, Z_FINISH);
    while (r == Z_OK);
    out.resize(z.total_out);
    deflateEnd(&z);
    return r == Z_STREAM_END;
}

bool gzip_all(const std::string& in, int level, std::string& out) {
    z_stream z{};
    if (deflateInit2(&z, level, Z_DEFLATED, MAX_WBITS + 16, 8, Z_DEFAULT_STRATEGY) != Z_OK) return false;
    out.resize(deflateBound(&z, in.size()) + 64);
    z.next_in = (Bytef*)in.data();
    z.avail_in = (uInt)in.size();
    z.next_out = (Bytef*)&out[0];
    z.avail_out = (uInt)out.size();
    int r;
    do r = deflate(&z, Z_FINISH);
    while (r == Z_OK);
    out.resize(z.total_out);
    deflateEnd(&z);
    return r == Z_STREAM_END;
}

bool is_utf8(const std::string& s) {
    size_t i = 0;
    while (i < s.size()) {
        unsigned char ch = s[i];
        int n = ch < 0x80 ? 0 : (ch >> 5) == 6 ? 1 : (ch >> 4) == 14 ? 2 : (ch >> 3) == 30 ? 3 : -1;
        if (n < 0 || i + n >= s.size() + (n ? 0 : 1)) return false;
        for (int k = 1; k <= n; k++)
            if (i + k >= s.size() || ((unsigned char)s[i + k] >> 6) != 2) return false;
        i += n + 1;
    }
    return true;
}

struct Zip {
    std::string out, dir;
    unsigned entries = 0;
    unsigned dos_time = 0, dos_date = 0;
    long long mtime = 0;
    int level = Z_DEFAULT_COMPRESSION;

    void set_time(long long t) {
        mtime = t;
        time_t tt = (time_t)t;
        struct tm tm;
        localtime_r(&tt, &tm);
        dos_date = tm.tm_mday + (tm.tm_mon + 1) * 32 + (tm.tm_year + 1900 - 1980) * 512;
        dos_time = tm.tm_sec / 2 + tm.tm_min * 32 + tm.tm_hour * 2048;
    }
    void entry(const Entry& e, int binary) {
        unsigned flags = 0, method = 0, creator = 0;
        unsigned long attr2 = 0, crc = crc32(0, nullptr, 0);
        std::string stored;
        const std::string* body = &e.data;
        bool ascii = std::all_of(e.path.begin(), e.path.end(), [](char ch) { return (unsigned char)ch < 0x80; });
        if (!ascii && is_utf8(e.path)) flags |= 1u << 11;
        unsigned type = e.mode & 0170000;
        size_t size = 0;
        if (type == 040000 || type == 0160000) {
            attr2 = 16;
            body = &stored;
        } else {
            attr2 = type == 0120000 ? (unsigned long)(e.mode | 0777) << 16 : (e.mode & 0111) ? (unsigned long)e.mode << 16 : 0;
            if (type == 0120000 || (e.mode & 0111)) creator = 0x0317;
            size = e.data.size();
            crc = crc32(crc, (const Bytef*)e.data.data(), (uInt)e.data.size());
            if (type == 0100000 && level != 0 && size > 0) {
                std::string d;
                if (deflate_raw(e.data, level, d) && d.size() < size) {
                    stored.swap(d);
                    body = &stored;
                    method = 8;
                }
            }
        }
        size_t offset = out.size();
        std::string extra;
        le16(extra, 0x5455);
        le16(extra, 5);
        extra += (char)1;
        le32(extra, (unsigned long)mtime);
        std::string h;
        le32(h, 0x04034b50);
        le16(h, 10);
        le16(h, flags);
        le16(h, method);
        le16(h, dos_time);
        le16(h, dos_date);
        le32(h, crc);
        le32(h, body->size());
        le32(h, size);
        le16(h, e.path.size());
        le16(h, extra.size());
        out += h + e.path + extra + *body;
        le32(dir, 0x02014b50);
        le16(dir, creator);
        le16(dir, 10);
        le16(dir, flags);
        le16(dir, method);
        le16(dir, dos_time);
        le16(dir, dos_date);
        le32(dir, crc);
        le32(dir, body->size());
        le32(dir, size);
        le16(dir, e.path.size());
        le16(dir, extra.size());
        le16(dir, 0);
        le16(dir, 0);
        le16(dir, binary < 0 ? 0 : !binary);
        le32(dir, attr2);
        le32(dir, offset);
        dir += e.path + extra;
        entries++;
    }
    void finish(const std::string& commit_hex) {
        size_t start = out.size();
        out += dir;
        le32(out, 0x06054b50);
        le16(out, 0);
        le16(out, 0);
        le16(out, std::min(entries, 0xffffu));
        le16(out, std::min(entries, 0xffffu));
        le32(out, dir.size());
        le32(out, start);
        le16(out, commit_hex.size());
        out += commit_hex;
    }
};

// git's attributes for a path in the archive (the archived tree's own
// .gitattributes, or the work tree's with --worktree-attributes).
struct Attrs {
    Git& g;
    git_attr_options o = GIT_ATTR_OPTIONS_INIT;
    git_oid commit{};
    explicit Attrs(Git& gi, const git_oid* cm, bool worktree) : g(gi) {
        if (worktree) {
            o.flags = GIT_ATTR_CHECK_FILE_THEN_INDEX;
        } else if (cm) {
            commit = *cm;
            o.flags = GIT_ATTR_CHECK_INDEX_ONLY | GIT_ATTR_CHECK_INCLUDE_COMMIT;
            o.attr_commit_id = commit;
        } else {
            o.flags = GIT_ATTR_CHECK_INDEX_ONLY;
        }
    }
    int state(const std::string& path, const char* name) {   // 1 set, 0 unset, -1 unspecified
        const char* v = nullptr;
        if (git_attr_get_ext(&v, g.repo, &o, path.c_str(), name) < 0) return -1;
        switch (git_attr_value(v)) {
        case GIT_ATTR_VALUE_TRUE: return 1;
        case GIT_ATTR_VALUE_FALSE: return 0;
        default: return -1;
        }
    }
};

// $Format:...$ in an export-subst file.
std::string format_subst(Git& g, git_commit* cm, const std::string& src) {
    std::string out;
    size_t at = 0;
    LogOpts lo;
    while (true) {
        size_t b = src.find("$Format:", at);
        if (b == std::string::npos) break;
        size_t e = src.find('$', b + 8);
        if (e == std::string::npos) break;
        out += src.substr(at, b - at);
        out += g.format_commit(cm, lo, src.substr(b + 8, e - b - 8));
        at = e + 1;
    }
    return out + src.substr(at);
}

}   // namespace

int Git::cmd_archive(std::vector<std::string> a) {
    std::string format, prefix, output, mtime_arg;
    bool list = false, verbose = false, worktree_attrs = false, have_mtime = false;
    int level = -1;
    struct Extra {
        std::string file, prefix, content;
        bool is_virtual = false;
    };
    std::vector<Extra> extras;
    std::vector<std::string> pos;
    bool dashdash = false;
    for (size_t i = 0; i < a.size(); i++) {
        const std::string& s = a[i];
        std::string v;
        if (dashdash || s.empty() || s[0] != '-') {
            pos.push_back(s);
            continue;
        }
        if (s == "--") dashdash = true;
        else if (s == "-h") {
            c.out += kArchiveUsage;
            return 129;
        } else if (take_value(a, i, "", "--format", v)) format = v;
        else if (s == "--no-format") format.clear();
        else if (take_value(a, i, "", "--prefix", v)) prefix = v;
        else if (s == "--no-prefix") prefix.clear();
        else if (take_value(a, i, "-o", "--output", v)) output = v;
        else if (s == "--no-output") output.clear();
        else if (take_value(a, i, "", "--add-file", v)) extras.push_back({v, prefix, "", false});
        else if (take_value(a, i, "", "--add-virtual-file", v)) {
            size_t colon = std::string::npos;
            if (!v.empty() && (v[0] == '"' || v[0] == '\'')) colon = v.find(v[0], 1), colon = colon == std::string::npos ? colon : v.find(':', colon);
            else colon = v.find(':');
            if (colon == std::string::npos) return fatal("missing colon: '" + v + "'");
            std::string path = v.substr(0, colon);
            if (path.size() >= 2 && (path[0] == '"' || path[0] == '\'') && path.back() == path[0])
                path = path.substr(1, path.size() - 2);
            if (path.empty()) return fatal("empty file name: '" + v + "'");
            extras.push_back({prefix + path, "", v.substr(colon + 1), true});
        } else if (take_value(a, i, "", "--mtime", v)) mtime_arg = v, have_mtime = true;
        else if (s == "--worktree-attributes") worktree_attrs = true;
        else if (s == "--no-worktree-attributes") worktree_attrs = false;
        else if (s == "-v" || s == "--verbose") verbose = true;
        else if (s == "--no-verbose") verbose = false;
        else if (s == "-l" || s == "--list") list = true;
        else if (s == "--no-list") list = false;
        else if (take_value(a, i, "", "--remote", v) || take_value(a, i, "", "--exec", v))
            return fatal("OpenCodeNX's git can't make an archive in another repository: clone it first");
        else if (s.size() >= 2 && isdigit((unsigned char)s[1]) && s.find_first_not_of("0123456789", 1) == std::string::npos)
            level = atoi(s.c_str() + 1);
        else {
            c.err += "error: unknown option `" + s.substr(s.find_first_not_of('-')) + "'\n";
            c.err += kArchiveUsage;
            return 129;
        }
    }
    if (list) {
        c.out += "tar\ntgz\ntar.gz\nzip\n";
        return 0;
    }
    if (pos.empty()) {
        c.err += kArchiveUsage;
        return 129;
    }
    if (format.empty() && !output.empty()) {
        auto ends_with = [&](const char* e) {
            size_t n = strlen(e);
            return output.size() > n && output.compare(output.size() - n, n, e) == 0;
        };
        if (ends_with(".tar.gz")) format = "tar.gz";
        else if (ends_with(".tgz")) format = "tgz";
        else if (ends_with(".zip")) format = "zip";
        else if (ends_with(".tar")) format = "tar";
    }
    if (format.empty()) format = "tar";
    if (format != "tar" && format != "tgz" && format != "tar.gz" && format != "zip")
        return fatal("Unknown archive format '" + format + "'");
    if (level >= 0 && (format == "tar" || level > 9))
        return fatal("Argument not supported for format '" + format + "': -" + std::to_string(level));
    if (!open()) return 128;
    // The tree, and the commit it came from (its date is every entry's).
    std::string name = pos[0];
    git_object* obj = rev(name);
    if (!obj) return fatal("not a valid object name: " + name);
    G<git_object> o(obj);
    G<git_commit> commit;
    G<git_object> peeled;
    if (git_object_peel(peeled.out(), o.get(), GIT_OBJECT_COMMIT) == 0)
        git_commit_lookup(commit.out(), repo, git_object_id(peeled.get()));
    G<git_tree> tree;
    {
        G<git_object> t;
        if (git_object_peel(t.out(), o.get(), GIT_OBJECT_TREE) < 0) return fatal("not a tree object: " + hex(git_object_id(o.get())));
        git_tree_lookup(tree.out(), repo, git_object_id(t.get()));
    }
    // "HEAD:dir" names a tree: no commit then (and the time is now).
    if (name.find(':') != std::string::npos && git_object_type(o.get()) != GIT_OBJECT_COMMIT &&
        git_object_type(o.get()) != GIT_OBJECT_TAG)
        commit.reset();
    long long mtime = commit ? (long long)git_commit_time(commit.get()) : (long long)time(nullptr);
    if (have_mtime) {
        G<git_signature> sig;
        if (!signature(true, sig, "", mtime_arg)) return 128;
        mtime = sig->when.time;
    }
    std::vector<std::string> specs(pos.begin() + 1, pos.end());
    Specs ps;
    ps.v = specs;
    G<git_pathspec> pspec;
    git_strarray psa = ps.arr();
    if (!specs.empty() && git_pathspec_new(pspec.out(), &psa) < 0) return gfail();
    Attrs attrs(*this, commit ? git_commit_id(commit.get()) : nullptr, worktree_attrs);
    // The tree in git's order: directories as their first file needs them.
    std::vector<Entry> entries;
    if (!prefix.empty() && prefix.back() == '/') {
        size_t len = prefix.size();
        while (len > 1 && prefix[len - 2] == '/') len--;
        Entry e;
        e.path = prefix.substr(0, len);
        e.mode = 040777;
        e.id = *git_tree_id(tree.get());
        entries.push_back(e);
    }
    struct Walk {
        Git* g;
        Attrs* attrs;
        git_pathspec* ps;
        const std::string* prefix;
        std::vector<Entry>* out;
        std::vector<Entry> pending;   // directories not written yet
        std::vector<bool> matched;
        const std::vector<std::string>* specs;
        git_commit* commit;
    } w{this, &attrs, pspec.get(), &prefix, &entries, {}, std::vector<bool>(specs.size()), &specs, commit.get()};
    auto cb = [](const char* root, const git_tree_entry* te, void* payload) -> int {
        Walk& w = *(Walk*)payload;
        std::string rel = std::string(root) + git_tree_entry_name(te);
        unsigned mode = git_tree_entry_filemode_raw(te);
        bool is_dir = (mode & 0170000) == 040000;
        // Directories queued above this one that are not its parents go.
        while (!w.pending.empty()) {
            const std::string& p = w.pending.back().path;
            std::string pr = p.substr(w.prefix->size());
            if (rel.compare(0, pr.size(), pr) == 0) break;
            w.pending.pop_back();
        }
        if (is_dir) {
            if (w.attrs->state(rel + "/", "export-ignore") == 1) return 1;
            Entry e;
            e.path = *w.prefix + rel + "/";
            e.mode = mode;
            e.id = *git_tree_entry_id(te);
            w.pending.push_back(e);
            return 0;
        }
        if (w.ps) {
            if (!git_pathspec_matches_path(w.ps, 0, rel.c_str())) return 0;
            for (size_t k = 0; k < w.specs->size(); k++) {
                G<git_pathspec> one;
                Specs s1;
                s1.v = {(*w.specs)[k]};
                git_strarray a1 = s1.arr();
                if (!w.matched[k] && git_pathspec_new(one.out(), &a1) == 0 &&
                    git_pathspec_matches_path(one.get(), 0, rel.c_str()))
                    w.matched[k] = true;
            }
        }
        if (w.attrs->state(rel, "export-ignore") == 1) return 0;
        for (auto& d : w.pending) w.out->push_back(d);
        w.pending.clear();
        Entry e;
        e.path = *w.prefix + rel + ((mode & 0170000) == 0160000 ? "/" : "");
        e.mode = mode;
        e.id = *git_tree_entry_id(te);
        if ((mode & 0170000) == 0100000 || (mode & 0170000) == 0120000) {
            G<git_blob> b;
            if (git_blob_lookup(b.out(), w.g->repo, &e.id) < 0) return -1;
            if ((mode & 0170000) == 0100000) {
                // git's convert_to_working_tree (eol, ident); a binary blob
                // goes as it is (libgit2's binary check would empty it).
                git_blob_filter_options fo = GIT_BLOB_FILTER_OPTIONS_INIT;
                fo.flags = 0;
                if (w.commit) {
                    fo.flags |= GIT_BLOB_FILTER_ATTRIBUTES_FROM_COMMIT;
                    fo.attr_commit_id = *git_commit_id(w.commit);
                }
                git_buf buf = GIT_BUF_INIT;
                if (git_blob_filter(&buf, b.get(), rel.c_str(), &fo) == 0) e.data.assign(buf.ptr, buf.size);
                else e.data.assign((const char*)git_blob_rawcontent(b.get()), (size_t)git_blob_rawsize(b.get()));
                git_buf_dispose(&buf);
                if (w.commit && w.attrs->state(rel, "export-subst") == 1) e.data = format_subst(*w.g, w.commit, e.data);
            } else {
                e.data.assign((const char*)git_blob_rawcontent(b.get()), (size_t)git_blob_rawsize(b.get()));
            }
        }
        w.out->push_back(e);
        return 0;
    };
    if (git_tree_walk(tree.get(), GIT_TREEWALK_PRE, cb, &w) < 0) return gfail();
    // A pathspec that matched nothing (a directory counts, even if empty).
    for (size_t k = 0; k < specs.size(); k++) {
        if (w.matched[k]) continue;
        G<git_tree_entry> te;
        std::string sp = specs[k];
        while (sp.size() > 1 && sp.back() == '/') sp.pop_back();
        if (git_tree_entry_bypath(te.out(), tree.get(), sp.c_str()) == 0) continue;
        return fatal("pathspec '" + specs[k] + "' did not match any files");
    }
    // --add-file and --add-virtual-file come last.
    unsigned long long fake = 0;
    for (auto& x : extras) {
        Entry e;
        fake++;
        memset(&e.id, 0, sizeof e.id);
        for (int k = 0; k < 8; k++) e.id.id[7 - k] = (unsigned char)(fake >> (8 * k));
        if (x.is_virtual) {
            e.path = x.file;
            e.mode = 0100644;
            e.data = x.content;
        } else {
            std::string vp = vfs::normalize(cwd, x.file);
            if (!vfs::read_file(vp, e.data)) return fatal("Could not access '" + x.file + "'");
            size_t sl = x.file.find_last_of('/');
            e.path = x.prefix + (sl == std::string::npos ? x.file : x.file.substr(sl + 1));
            e.mode = 0100644;   // the SD card keeps no executable bits
        }
        entries.push_back(e);
    }
    if (verbose)
        for (auto& e : entries) c.err += e.path + "\n";
    std::string bytes;
    std::string commit_hex = commit ? hex(git_commit_id(commit.get())) : "";
    if (format == "zip") {
        Zip z;
        z.level = level < 0 ? Z_DEFAULT_COMPRESSION : level;
        z.set_time(mtime);
        for (auto& e : entries) {
            int binary = -1;
            unsigned type = e.mode & 0170000;
            if (type == 0100000 || type == 0120000) {
                std::string rel = e.path.substr(std::min(prefix.size(), e.path.size()));
                int diff = attrs.state(rel, "diff");
                if (attrs.state(rel, "binary") == 1 || diff == 0) binary = 1;
                else binary = memchr(e.data.data(), 0, std::min<size_t>(e.data.size(), 8000)) ? 1 : 0;
            }
            z.entry(e, binary);
        }
        z.finish(commit_hex);
        bytes.swap(z.out);
    } else {
        Tar t;
        std::string um = cfg_str("tar.umask");
        if (um == "user") t.umask_ = 022;
        else if (!um.empty()) t.umask_ = (unsigned)strtoul(um.c_str(), nullptr, 8);
        t.mtime = mtime;
        t.global(commit_hex);
        for (auto& e : entries) t.entry(*this, e);
        t.finish();
        if (format == "tar") bytes.swap(t.out);
        else if (!gzip_all(t.out, level < 0 ? Z_DEFAULT_COMPRESSION : level, bytes)) return fatal("deflate error");
    }
    if (!output.empty()) {
        std::string vp = vfs::normalize(cwd, output);
        c.before_write(vp);
        if (!vfs::write_file(vp, bytes)) return fatal("could not create archive file '" + output + "'");
        return 0;
    }
    c.out += bytes;
    return 0;
}

}   // namespace oc::nxsh::git
