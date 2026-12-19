// vfs.cpp — see vfs.hpp. Plain POSIX calls, which libnx's devoptab supports.
#include "vfs.hpp"

#include <dirent.h>
#include <errno.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/time.h>
#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <mutex>

#include "util.hpp"

namespace oc::vfs {

static std::string g_root;
#if defined(OC_HOST) && defined(OC_ROMFS_DIR)
// Host builds: the repository's romfs folder, or OC_ROMFS (to test the romfs
// as the NRO packs it).
static std::string g_romfs = getenv("OC_ROMFS") && *getenv("OC_ROMFS") ? getenv("OC_ROMFS") : OC_ROMFS_DIR;
#else
static std::string g_romfs = "romfs:";
#endif
static std::string g_home = "/switch/OpenCodeNX";

void set_root(const std::string& r) {
    g_root = r;
    while (!g_root.empty() && g_root.back() == '/') g_root.pop_back();
}
const std::string& root() { return g_root; }
void set_romfs(const std::string& r) {
    g_romfs = r;
    while (!g_romfs.empty() && g_romfs.back() == '/') g_romfs.pop_back();
}
const std::string& romfs() { return g_romfs; }
void set_home(const std::string& h) { g_home = h; }
const std::string& home() { return g_home; }

std::string errno_string() { return strerror(errno); }

bool is_romfs(const std::string& vpath) { return starts_with(vpath, "romfs:/"); }

std::string normalize(const std::string& cwd, const std::string& path_in) {
    std::string path = path_in;
    std::string prefix;
    if (starts_with(path, "sdmc:")) path = path.substr(5);
    if (starts_with(path, "romfs:")) { prefix = "romfs:"; path = path.substr(6); }
    if (path == "~" || starts_with(path, "~/")) path = g_home + path.substr(1);
    std::string full;
    if (!prefix.empty() || (!path.empty() && path[0] == '/')) full = path;
    else full = (cwd.empty() ? std::string("/") : cwd) + "/" + path;
    std::vector<std::string> parts;
    for (auto& seg : split(full, '/', false)) {
        if (seg == ".") continue;
        if (seg == "..") { if (!parts.empty()) parts.pop_back(); continue; }
        parts.push_back(seg);
    }
    std::string out = prefix + "/" + oc::join(parts, "/");
    return out;
}

static std::string real_sd(const std::string& vpath) {
    if (is_romfs(vpath)) return g_romfs + vpath.substr(6);
    if (vpath.empty() || vpath[0] != '/') return g_root + "/" + vpath;
    return g_root + vpath;
}

// ── Places ("/@...") ──
static std::mutex g_pmu;
static std::shared_ptr<Provider> g_provider;
static std::shared_ptr<Provider> provider() {
    std::lock_guard<std::mutex> lk(g_pmu);
    return g_provider;
}
void set_provider(std::shared_ptr<Provider> p) {
    std::lock_guard<std::mutex> lk(g_pmu);
    g_provider = std::move(p);
}
bool has_places() { return provider() != nullptr; }
static bool place_path(const std::string& v) { return v.size() >= 2 && v[0] == '/' && v[1] == '@'; }
bool is_place(const std::string& v) { return place_path(v) && has_places(); }

namespace {
// Where a virtual path really is.
struct Loc {
    std::string real;
    bool vdir = false, ro = false;
    std::string device, why;
};
}  // namespace

static bool locate(const std::string& vpath, Loc& out, std::string* err) {
    if (place_path(vpath))
        if (auto p = provider()) {
            Place pl;
            std::string e;
            if (!p->resolve(vpath, pl, &e)) {
                if (err) *err = e.empty() ? "no such place: " + vpath : e;
                return false;
            }
            out.real = pl.real;
            out.vdir = pl.virtual_dir;
            out.ro = pl.read_only || pl.virtual_dir;
            out.device = pl.device;
            out.why = !pl.why_read_only.empty() ? pl.why_read_only : pl.virtual_dir ? vpath + " only holds other places" : vpath;
            return true;
        }
    out.real = real_sd(vpath);
    return true;
}
static bool locate_w(const std::string& vpath, Loc& out, std::string* err) {
    if (!locate(vpath, out, err)) return false;
    if (out.ro) {
        if (err) *err = "read-only: " + out.why;
        return false;
    }
    return true;
}
static bool commit(const Loc& l, std::string* err) {
    if (l.device.empty()) return true;
    auto p = provider();
    std::string e;
    if (!p || p->commit(l.device, &e)) return true;
    if (err) *err = "couldn't save the changes: " + e;
    return false;
}
static std::string child_real(const std::string& r, const std::string& name) {
    return !r.empty() && r.back() == '/' ? r + name : r + "/" + name;
}

std::string real(const std::string& vpath) {
    Loc l;
    if (!locate(vpath, l, nullptr) || l.vdir) return "";
    return l.real;
}

bool writable(const std::string& vpath, std::string* why) {
    Loc l;
    return locate_w(vpath, l, why);
}

void written(const std::string& vpath) {
    Loc l;
    if (locate(vpath, l, nullptr)) commit(l, nullptr);
}

std::string display(const std::string& vpath) {
    if (is_romfs(vpath) || is_place(vpath)) return vpath;
    return "sdmc:" + vpath;
}

std::string dirname(const std::string& p) {
    size_t s = p.find_last_of('/');
    if (s == std::string::npos) return ".";
    if (s == 0) return "/";
    if (starts_with(p, "romfs:/") && s == 6) return "romfs:/";
    return p.substr(0, s);
}

std::string basename(const std::string& p) {
    size_t s = p.find_last_of('/');
    return s == std::string::npos ? p : p.substr(s + 1);
}

std::string extension(const std::string& p) {
    std::string b = basename(p);
    size_t d = b.find_last_of('.');
    if (d == std::string::npos || d == 0) return "";
    return to_lower(b.substr(d));
}

std::string join(const std::string& a, const std::string& b) {
    if (a.empty()) return b;
    if (!b.empty() && b[0] == '/') return b;
    if (a.back() == '/') return a + b;
    return a + "/" + b;
}

Stat stat(const std::string& vpath) {
    Stat out;
    struct stat st;
    Loc l;
    if (!locate(vpath, l, nullptr)) return out;
    if (l.vdir) { out.exists = out.is_dir = true; return out; }
    const std::string& r = l.real;
    if (::stat(r.c_str(), &st) != 0) {
        // The root of a device ("sdmc:/") can fail stat on some setups.
        if (vpath == "/" || (r.size() > 2 && r.compare(r.size() - 2, 2, ":/") == 0)) { out.exists = true; out.is_dir = true; }
        return out;
    }
    out.exists = true;
    out.is_dir = S_ISDIR(st.st_mode);
    out.size = out.is_dir ? 0 : (uint64_t)st.st_size;
    out.mtime = (int64_t)st.st_mtime;
    return out;
}

bool exists(const std::string& vpath) { return stat(vpath).exists; }
bool is_dir(const std::string& vpath) { auto s = stat(vpath); return s.exists && s.is_dir; }
bool is_file(const std::string& vpath) { auto s = stat(vpath); return s.exists && !s.is_dir; }

bool read_file(const std::string& vpath, std::string& out, size_t max_bytes, std::string* err) {
    out.clear();
    Loc l;
    if (!locate(vpath, l, err)) return false;
    if (l.vdir) { if (err) *err = "Is a directory"; return false; }
    FILE* f = fopen(l.real.c_str(), "rb");
    if (!f) { if (err) *err = errno_string(); return false; }
    char buf[64 * 1024];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) {
        if (out.size() + n > max_bytes) {
            out.append(buf, max_bytes - out.size());
            break;
        }
        out.append(buf, n);
    }
    bool ok = !ferror(f);
    fclose(f);
    if (!ok && err) *err = "read error";
    return ok;
}

bool mkdirs(const std::string& vpath, std::string* err) {
    if (vpath.empty() || vpath == "/") return true;
    if (is_dir(vpath)) return true;
    std::string parent = dirname(vpath);
    if (parent != vpath && !mkdirs(parent, err)) return false;
    Loc l;
    if (!locate_w(vpath, l, err)) return false;
    if (::mkdir(l.real.c_str(), 0777) != 0 && errno != EEXIST) {
        if (err) *err = errno_string();
        return false;
    }
    return commit(l, err);
}

bool write_file(const std::string& vpath, std::string_view data, bool append, std::string* err) {
    if (!mkdirs(dirname(vpath), err)) return false;
    Loc l;
    if (!locate_w(vpath, l, err)) return false;
    FILE* f = fopen(l.real.c_str(), append ? "ab" : "wb");
    if (!f) { if (err) *err = errno_string(); return false; }
    bool ok = data.empty() || fwrite(data.data(), 1, data.size(), f) == data.size();
    if (fclose(f) != 0) ok = false;
    if (!ok && err) *err = l.device.empty() ? "write error (SD card full?)" : "write error (the save data is full?)";
    return ok && commit(l, err);
}

bool write_file_atomic(const std::string& vpath, std::string_view data, std::string* err) {
    Loc l;
    if (!locate_w(vpath, l, err)) return false;
    // Save data keeps a journal: the commit is what makes it stick, all or nothing.
    if (!l.device.empty()) return write_file(vpath, data, false, err);
    std::string tmp = vpath + ".tmp";
    if (!write_file(tmp, data, false, err)) return false;
    // The rename replaces the file in one step where it can; on exFAT/FAT it
    // fails while the target exists, and the old file goes first (readers
    // then look for the .tmp, see SessionStore::list).
    std::string rt = real(tmp);
    if (::rename(rt.c_str(), l.real.c_str()) == 0) return true;
    ::remove(l.real.c_str());
    if (::rename(rt.c_str(), l.real.c_str()) != 0) {
        if (err) *err = errno_string();
        return false;
    }
    return true;
}

bool remove_file(const std::string& vpath, std::string* err) {
    Loc l;
    if (!locate_w(vpath, l, err)) return false;
    if (::unlink(l.real.c_str()) != 0) { if (err) *err = errno_string(); return false; }
    return commit(l, err);
}

bool set_mtime(const std::string& vpath, int64_t mtime, std::string* err) {
    Loc l;
    if (!locate_w(vpath, l, err)) return false;
    struct timeval tv[2];
    tv[0].tv_sec = tv[1].tv_sec = (time_t)mtime;
    tv[0].tv_usec = tv[1].tv_usec = 0;
    if (::utimes(l.real.c_str(), tv) != 0) {
        if (err) *err = errno == ENOSYS || errno == ENOTSUP ? "this file system can't set file times" : errno_string();
        return false;
    }
    return commit(l, err);
}

bool list_dir(const std::string& vpath, std::vector<Entry>& out, std::string* err) {
    out.clear();
    Loc l;
    if (!locate(vpath, l, err)) return false;
    if (l.vdir) {
        auto p = provider();
        if (!p || !p->list(vpath, out, err)) return false;
    } else {
        DIR* d = opendir(l.real.c_str());
        if (!d) { if (err) *err = errno_string(); return false; }
        struct dirent* de;
        while ((de = readdir(d)) != nullptr) {
            std::string name = de->d_name;
            if (name == "." || name == "..") continue;
            Entry e;
            e.name = name;
            struct stat st;
            if (::stat(child_real(l.real, name).c_str(), &st) == 0) {
                e.is_dir = S_ISDIR(st.st_mode);
                e.size = e.is_dir ? 0 : (uint64_t)st.st_size;
                e.mtime = (int64_t)st.st_mtime;
            }
            out.push_back(std::move(e));
        }
        closedir(d);
    }
    std::sort(out.begin(), out.end(), [](const Entry& a, const Entry& b) {
        if (a.is_dir != b.is_dir) return a.is_dir;
        return to_lower(a.name) < to_lower(b.name);
    });
    return true;
}

bool list_names(const std::string& vpath, std::vector<std::string>& out) {
    out.clear();
    Loc l;
    if (!locate(vpath, l, nullptr) || l.vdir) return false;
    DIR* d = opendir(l.real.c_str());
    if (!d) return false;
    while (struct dirent* de = readdir(d)) {
        std::string name = de->d_name;
        if (name != "." && name != "..") out.push_back(std::move(name));
    }
    closedir(d);
    return true;
}

bool remove_tree(const std::string& vpath, std::string* err) {
    Stat st = stat(vpath);
    if (!st.exists) { if (err) *err = "No such file or directory"; return false; }
    if (!st.is_dir) return remove_file(vpath, err);
    std::vector<Entry> entries;
    if (!list_dir(vpath, entries, err)) return false;
    for (auto& e : entries)
        if (!remove_tree(join(vpath, e.name), err)) return false;
    Loc l;
    if (!locate_w(vpath, l, err)) return false;
    if (::rmdir(l.real.c_str()) != 0) { if (err) *err = errno_string(); return false; }
    return commit(l, err);
}

bool copy_file(const std::string& from, const std::string& to, std::string* err) {
    Loc lf, lt;
    if (!locate(from, lf, err)) return false;
    FILE* in = fopen(lf.real.c_str(), "rb");
    if (!in) { if (err) *err = errno_string(); return false; }
    if (!mkdirs(dirname(to), err) || !locate_w(to, lt, err)) { fclose(in); return false; }
    FILE* out = fopen(lt.real.c_str(), "wb");
    if (!out) { if (err) *err = errno_string(); fclose(in); return false; }
    std::vector<char> buf(256 * 1024);
    size_t n;
    bool ok = true;
    while ((n = fread(buf.data(), 1, buf.size(), in)) > 0) {
        if (fwrite(buf.data(), 1, n, out) != n) { ok = false; break; }
    }
    if (ferror(in)) ok = false;
    fclose(in);
    if (fclose(out) != 0) ok = false;
    if (!ok && err) *err = "copy failed (SD card full?)";
    return ok && commit(lt, err);
}

bool copy_tree(const std::string& from, const std::string& to, std::string* err) {
    Stat st = stat(from);
    if (!st.exists) { if (err) *err = "No such file or directory"; return false; }
    if (!st.is_dir) return copy_file(from, to, err);
    if (!mkdirs(to, err)) return false;
    std::vector<Entry> entries;
    if (!list_dir(from, entries, err)) return false;
    for (auto& e : entries)
        if (!copy_tree(join(from, e.name), join(to, e.name), err)) return false;
    return true;
}

int rename_real(const std::string& from, const std::string& to) {
    if (::rename(from.c_str(), to.c_str()) == 0) return 0;
    int e = errno;
    struct stat sf, st;
    if (from != to && ::stat(from.c_str(), &sf) == 0 && ::stat(to.c_str(), &st) == 0 && !S_ISDIR(sf.st_mode) &&
        !S_ISDIR(st.st_mode) && ::unlink(to.c_str()) == 0)
        return ::rename(from.c_str(), to.c_str());
    errno = e;
    return -1;
}

bool rename(const std::string& from, const std::string& to, std::string* err) {
    if (!mkdirs(dirname(to), err)) return false;
    Loc lf, lt;
    if (!locate_w(from, lf, err) || !locate_w(to, lt, err)) return false;
    if (::rename(lf.real.c_str(), lt.real.c_str()) == 0) return commit(lf, err) && (lt.device == lf.device || commit(lt, err));
    // Different devices or an existing target: copy then delete.
    if (!copy_tree(from, to, err)) return false;
    return remove_tree(from, err);
}

static bool walk_rec(const std::string& vpath, int depth, const WalkOptions& opt, size_t& count,
                     const std::function<bool(const std::string&, const Entry&)>& cb) {
    std::vector<Entry> entries;
    if (!list_dir(vpath, entries, nullptr)) return true;
    for (auto& e : entries) {
        if (count++ >= opt.max_entries) return false;
        if (opt.skip_hidden && !e.name.empty() && e.name[0] == '.') continue;
        std::string child = join(vpath, e.name);
        bool descend = cb(child, e);
        if (e.is_dir && descend) {
            if (std::find(opt.skip_dirs.begin(), opt.skip_dirs.end(), e.name) != opt.skip_dirs.end()) continue;
            if (opt.max_depth >= 0 && depth + 1 > opt.max_depth) continue;
            if (!walk_rec(child, depth + 1, opt, count, cb)) return false;
        }
    }
    return true;
}

bool walk(const std::string& vpath, const WalkOptions& opt,
          const std::function<bool(const std::string&, const Entry&)>& cb) {
    size_t count = 0;
    return walk_rec(vpath, 1, opt, count, cb);
}

bool disk_space(const std::string& vpath, uint64_t& total, uint64_t& free_bytes) {
    struct statvfs sv;
    Loc l;
    if (!locate(vpath, l, nullptr) || l.vdir || statvfs(l.real.c_str(), &sv) != 0) return false;
    total = (uint64_t)sv.f_blocks * sv.f_frsize;
    free_bytes = (uint64_t)sv.f_bavail * sv.f_frsize;
    return true;
}

bool looks_binary(std::string_view data) {
    size_t n = data.size() < 8192 ? data.size() : 8192;
    size_t ctrl = 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)data[i];
        if (c == 0) return true;
        if (c < 0x09 || (c > 0x0D && c < 0x20)) ctrl++;
    }
    if (n && ctrl * 10 > n) return true;
    return !utf8_valid(utf8_truncate(data, n));
}

}  // namespace oc::vfs

namespace oc::vfs {

static bool under(const std::string& p, const std::string& root) {
    return p == root || (p.size() > root.size() && p.compare(0, root.size(), root) == 0 && p[root.size()] == '/');
}

bool FolderPlaces::resolve(const std::string& vpath, Place& out, std::string* err) {
    (void)err;
    if (vpath == "/@") {
        out.virtual_dir = true;
        return true;
    }
    out.real = dir_ + "/" + vpath.substr(2);
    for (const auto& r : read_only)
        if (under(vpath, r)) {
            out.read_only = true;
            out.why_read_only = r + " is read-only";
        }
    for (const auto& r : journaled)
        if (under(vpath, r)) out.device = r;
    return true;
}

bool FolderPlaces::list(const std::string& vpath, std::vector<Entry>& out, std::string* err) {
    if (vpath != "/@") {
        if (err) *err = "Not a directory";
        return false;
    }
    out.clear();
    DIR* d = opendir(dir_.c_str());
    if (!d) {
        if (err) *err = errno_string();
        return false;
    }
    for (struct dirent* de; (de = readdir(d)) != nullptr;) {
        std::string name = de->d_name;
        struct stat st;
        if (name == "." || name == ".." || ::stat((dir_ + "/" + name).c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) continue;
        Entry e;
        e.name = name;
        e.is_dir = true;
        out.push_back(e);
    }
    closedir(d);
    return true;
}

bool FolderPlaces::commit(const std::string& device, std::string* err) {
    (void)err;
    std::lock_guard<std::mutex> lk(mu_);
    for (auto& c : commits_)
        if (c.first == device) {
            c.second++;
            return true;
        }
    commits_.push_back({device, 1});
    return true;
}

std::shared_ptr<FolderPlaces> FolderPlaces::preview(const std::string& real_dir) {
    auto p = std::make_shared<FolderPlaces>(real_dir);
    p->read_only = {"/@nand/safe", "/@nand/prodinfof", "/@romfs"};
    return p;
}

int FolderPlaces::commits(const std::string& root) {
    std::lock_guard<std::mutex> lk(mu_);
    for (const auto& c : commits_)
        if (c.first == root) return c.second;
    return 0;
}

}  // namespace oc::vfs
