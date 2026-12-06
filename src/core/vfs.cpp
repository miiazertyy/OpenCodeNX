// vfs.cpp — see vfs.hpp. Plain POSIX calls, which libnx's devoptab supports.
#include "vfs.hpp"

#include <dirent.h>
#include <errno.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "util.hpp"

namespace oc::vfs {

static std::string g_root;
#if defined(OC_HOST) && defined(OC_ROMFS_DIR)
static std::string g_romfs = OC_ROMFS_DIR;   // host builds: the repository's romfs folder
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

std::string real(const std::string& vpath) {
    if (is_romfs(vpath)) return g_romfs + vpath.substr(6);
    if (vpath.empty() || vpath[0] != '/') return g_root + "/" + vpath;
    return g_root + vpath;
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
    std::string r = real(vpath);
    if (::stat(r.c_str(), &st) != 0) {
        // The root of a device ("sdmc:/") can fail stat on some setups.
        if (vpath == "/") { out.exists = true; out.is_dir = true; }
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
    FILE* f = fopen(real(vpath).c_str(), "rb");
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
    if (::mkdir(real(vpath).c_str(), 0777) != 0 && errno != EEXIST) {
        if (err) *err = errno_string();
        return false;
    }
    return true;
}

bool write_file(const std::string& vpath, std::string_view data, bool append, std::string* err) {
    if (!mkdirs(dirname(vpath), err)) return false;
    FILE* f = fopen(real(vpath).c_str(), append ? "ab" : "wb");
    if (!f) { if (err) *err = errno_string(); return false; }
    bool ok = data.empty() || fwrite(data.data(), 1, data.size(), f) == data.size();
    if (fclose(f) != 0) ok = false;
    if (!ok && err) *err = "write error (SD card full?)";
    return ok;
}

bool write_file_atomic(const std::string& vpath, std::string_view data, std::string* err) {
    std::string tmp = vpath + ".tmp";
    if (!write_file(tmp, data, false, err)) return false;
    // exFAT/FAT: rename fails if the target exists.
    ::remove(real(vpath).c_str());
    if (::rename(real(tmp).c_str(), real(vpath).c_str()) != 0) {
        if (err) *err = errno_string();
        return false;
    }
    return true;
}

bool remove_file(const std::string& vpath, std::string* err) {
    if (::unlink(real(vpath).c_str()) != 0) { if (err) *err = errno_string(); return false; }
    return true;
}

bool list_dir(const std::string& vpath, std::vector<Entry>& out, std::string* err) {
    out.clear();
    DIR* d = opendir(real(vpath).c_str());
    if (!d) { if (err) *err = errno_string(); return false; }
    struct dirent* de;
    while ((de = readdir(d)) != nullptr) {
        std::string name = de->d_name;
        if (name == "." || name == "..") continue;
        Entry e;
        e.name = name;
        Stat st = stat(join(vpath, name));
        e.is_dir = st.is_dir;
        e.size = st.size;
        e.mtime = st.mtime;
        out.push_back(std::move(e));
    }
    closedir(d);
    std::sort(out.begin(), out.end(), [](const Entry& a, const Entry& b) {
        if (a.is_dir != b.is_dir) return a.is_dir;
        return to_lower(a.name) < to_lower(b.name);
    });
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
    if (::rmdir(real(vpath).c_str()) != 0) { if (err) *err = errno_string(); return false; }
    return true;
}

bool copy_file(const std::string& from, const std::string& to, std::string* err) {
    FILE* in = fopen(real(from).c_str(), "rb");
    if (!in) { if (err) *err = errno_string(); return false; }
    if (!mkdirs(dirname(to), err)) { fclose(in); return false; }
    FILE* out = fopen(real(to).c_str(), "wb");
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
    return ok;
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

bool rename(const std::string& from, const std::string& to, std::string* err) {
    if (!mkdirs(dirname(to), err)) return false;
    if (::rename(real(from).c_str(), real(to).c_str()) == 0) return true;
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
    if (statvfs(real(vpath).c_str(), &sv) != 0) return false;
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
