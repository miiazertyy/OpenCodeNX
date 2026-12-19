// vfs.hpp — the SD card as a Unix-like tree.
//
// Tools and the model only ever see virtual paths: absolute, '/'-separated,
// rooted at the SD card ("/switch/foo.nro", "/atmosphere/config"). The VFS maps
// them to real paths: on the Switch "/x" → "sdmc:/x"; on the host it maps into
// a sandbox directory so development never touches the real filesystem.
// "romfs:/..." (the app's read-only bundle) is mapped too.
#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace oc::vfs {

void set_root(const std::string& real_root);       // "sdmc:" on Switch, a folder on host
const std::string& root();
void set_romfs(const std::string& real_romfs);     // "romfs:" on Switch, a folder on host
const std::string& romfs();

// Joins cwd + path and collapses ".", ".." and repeated slashes. Accepts
// "sdmc:/x" (→ "/x"), "~" (→ the app's data folder) and "romfs:/x".
std::string normalize(const std::string& cwd, const std::string& path);
std::string real(const std::string& vpath);
bool is_romfs(const std::string& vpath);
// rename(2) on real paths as POSIX has it: an existing file at `to` is
// replaced (the SD card's FAT/exFAT refuses, so it goes first). 0 or -1
// with errno, like rename.
int rename_real(const std::string& from, const std::string& to);

std::string dirname(const std::string& p);
std::string basename(const std::string& p);
std::string extension(const std::string& p);       // ".txt" (lower case) or ""
std::string join(const std::string& a, const std::string& b);
// The app's own data folder, e.g. "/switch/OpenCodeNX".
void set_home(const std::string& vhome);
const std::string& home();

struct Stat {
    bool exists = false;
    bool is_dir = false;
    uint64_t size = 0;
    int64_t mtime = 0;   // seconds
};
Stat stat(const std::string& vpath);
bool exists(const std::string& vpath);
bool is_dir(const std::string& vpath);
bool is_file(const std::string& vpath);

bool read_file(const std::string& vpath, std::string& out, size_t max_bytes = (size_t)-1, std::string* err = nullptr);
bool write_file(const std::string& vpath, std::string_view data, bool append = false, std::string* err = nullptr);
// Writes to "<path>.tmp" then renames over the target (a crash leaves the old file).
bool write_file_atomic(const std::string& vpath, std::string_view data, std::string* err = nullptr);
bool mkdirs(const std::string& vpath, std::string* err = nullptr);
bool remove_file(const std::string& vpath, std::string* err = nullptr);
// Sets a file's modification time (seconds since 1970).
bool set_mtime(const std::string& vpath, int64_t mtime, std::string* err = nullptr);
bool remove_tree(const std::string& vpath, std::string* err = nullptr);
bool rename(const std::string& from, const std::string& to, std::string* err = nullptr);
bool copy_file(const std::string& from, const std::string& to, std::string* err = nullptr);
bool copy_tree(const std::string& from, const std::string& to, std::string* err = nullptr);

struct Entry {
    std::string name;
    bool is_dir = false;
    uint64_t size = 0;
    int64_t mtime = 0;
};
bool list_dir(const std::string& vpath, std::vector<Entry>& out, std::string* err = nullptr);
// Only the names in a folder (no stat of each: on the console's SD card
// that costs a request per file). Real folders only.
bool list_names(const std::string& vpath, std::vector<std::string>& out);

// Depth-first walk. The callback gets the virtual path and the entry; return
// false from it to skip descending into that directory. max_depth < 0: no limit.
// Stops early (and returns false) when `stop` returns true.
struct WalkOptions {
    int max_depth = -1;
    bool skip_hidden = false;
    std::vector<std::string> skip_dirs;   // names, e.g. "Nintendo"
    size_t max_entries = 200000;
};
bool walk(const std::string& vpath, const WalkOptions& opt,
          const std::function<bool(const std::string& vpath, const Entry& e)>& cb);

bool disk_space(const std::string& vpath, uint64_t& total, uint64_t& free_bytes);

// ── Places beyond the SD card ──
// On the Switch, the NAND partitions, game saves, system saves and installed
// games' romfs show up under "/@" ("/@nand/system", "/@saves/<user>/<game>",
// "/@system-saves/<id>", "/@romfs/<game>"). They are never listed in "/", so
// walks of the SD card stay out of them. A provider opens each one the first
// time it's used; without one (the host), "/@..." is a plain SD card path.
struct Place {
    std::string real;          // the real path, e.g. "ocbis1:/Contents"
    bool read_only = false;
    bool virtual_dir = false;  // a folder that only lists other places ("/@saves")
    std::string device;        // committed after a write (save data), or ""
    std::string why_read_only; // shown when a write is refused
};
class Provider {
public:
    virtual ~Provider() = default;
    // Where a path under "/@" is. False, with err, when there is no such place
    // or it can't be opened.
    virtual bool resolve(const std::string& vpath, Place& out, std::string* err) = 0;
    // The entries of a virtual folder.
    virtual bool list(const std::string& vpath, std::vector<Entry>& out, std::string* err) = 0;
    // Keeps what was written to save data.
    virtual bool commit(const std::string& device, std::string* err) { (void)device; (void)err; return true; }
};
void set_provider(std::shared_ptr<Provider> p);
bool has_places();
bool is_place(const std::string& vpath);
// False, with the reason, when the path can't be written (a read-only place).
bool writable(const std::string& vpath, std::string* why = nullptr);
// After writing to a place through real() (downloads, archives): commits it.
void written(const std::string& vpath);
// How a path is shown to people: "sdmc:/switch" or "/@nand/system".
std::string display(const std::string& vpath);

// Places kept in a folder of the host: "/@x/y" is "<dir>/x/y". For tests and
// the desktop preview.
class FolderPlaces : public Provider {
public:
    explicit FolderPlaces(std::string real_dir) : dir_(std::move(real_dir)) {}
    std::vector<std::string> read_only;   // place roots that can't be written, e.g. "/@nand/prodinfof"
    std::vector<std::string> journaled;   // roots committed after each write, like save data
    bool resolve(const std::string& vpath, Place& out, std::string* err) override;
    bool list(const std::string& vpath, std::vector<Entry>& out, std::string* err) override;
    bool commit(const std::string& device, std::string* err) override;
    int commits(const std::string& root);
    // For the desktop preview's --places: SAFE, PRODINFOF and romfs read-only, as on the console.
    static std::shared_ptr<FolderPlaces> preview(const std::string& real_dir);

private:
    std::string dir_;
    std::vector<std::pair<std::string, int>> commits_;
    std::mutex mu_;
};

// True when the data looks like a binary file (NUL bytes / invalid UTF-8).
bool looks_binary(std::string_view data);

std::string errno_string();

}  // namespace oc::vfs
