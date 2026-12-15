// nxsh_wasi.cpp — WASI preview 1 on wasm3 (see nxsh_wasi.hpp).
//
// Each fd is a file (stdio's FILE*, on the SD card's real path), a directory
// (its SD card path, listed when read), stdin, stdout or stderr (the
// command's), or a stream a device made (WasiStream). Paths are resolved
// against the directory fd they come with, the way wasi-libc asks: it keeps
// the guest's current directory itself and sends paths relative to a
// preopened directory. Times are nanoseconds; the SD card keeps seconds.
//
// Threads (wasi-threads): a module that imports a shared memory runs each
// thread it spawns as an instance of its own, in a wasm3 runtime of its own
// on a thread of its own, on the main instance's memory (allocated once, so
// that it never moves; see M3Memory in m3_env.h). Their waits and notifies
// meet here. What the threads share on this side (fds, stdin, the
// terminal) is behind one lock, which a call lets go of while it waits.
// proc_exit, a trap in any thread, ^C or the end of _start stop them all.

#include "nxsh_wasi.hpp"

#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <thread>

#include "../platform/platform.hpp"
#include "nxsh_cmd.hpp"
#include "nxsh_tty.hpp"
#include "util.hpp"
#include "vfs.hpp"

#include "m3_env.h"
#include "wasm3.h"

namespace oc::nxsh {

namespace {

// WASI's errno values (witx, errno).
enum : uint16_t {
    E_OK = 0, E_2BIG = 1, E_ACCES = 2, E_AGAIN = 6, E_BADF = 8, E_CONNREFUSED = 14, E_CONNRESET = 15,
    E_EXIST = 20, E_FAULT = 21, E_HOSTUNREACH = 23, E_INTR = 27, E_INVAL = 28, E_IO = 29, E_ISDIR = 31,
    E_MFILE = 33, E_NAMETOOLONG = 37, E_NETUNREACH = 40, E_NOENT = 44, E_NOSPC = 51, E_NOSYS = 52,
    E_ILSEQ = 25, E_NOTCONN = 53, E_NOTDIR = 54, E_NOTEMPTY = 55, E_NOTSOCK = 57, E_NOTSUP = 58, E_NOTTY = 59,
    E_NXIO = 60, E_PERM = 63, E_PIPE = 64, E_ROFS = 69, E_SPIPE = 70, E_TIMEDOUT = 73, E_XDEV = 75,
    E_NOTCAPABLE = 76,
};
// File types.
enum : uint8_t { FT_UNKNOWN = 0, FT_CHAR = 2, FT_DIR = 3, FT_FILE = 4, FT_STREAM = 6 };
// Rights: every one, and a terminal's (no seek or tell: what isatty() looks for).
constexpr uint64_t R_SEEK = 1ull << 2, R_TELL = 1ull << 5, R_READ = 1ull << 1, R_WRITE = 1ull << 6;
constexpr uint64_t R_ALL = (1ull << 29) - 1;
constexpr uint64_t R_TTY = R_ALL & ~(R_SEEK | R_TELL);
// fdflags, oflags, lookupflags.
constexpr uint16_t FDF_APPEND = 1, FDF_NONBLOCK = 4;
constexpr uint16_t OF_CREAT = 1, OF_DIRECTORY = 2, OF_EXCL = 4, OF_TRUNC = 8;

uint16_t wasi_errno(int e) {
    switch (e) {
        case 0: return E_OK;
        case ENOENT: return E_NOENT;
        case EACCES: return E_ACCES;
        case EEXIST: return E_EXIST;
        case ENOTDIR: return E_NOTDIR;
        case EISDIR: return E_ISDIR;
        case ENOTEMPTY: return E_NOTEMPTY;
        case ENOSPC: return E_NOSPC;
        case EROFS: return E_ROFS;
        case EINVAL: return E_INVAL;
        case EBADF: return E_BADF;
        case EAGAIN: return E_AGAIN;
        case EPIPE: return E_PIPE;
        case ECONNRESET: return E_CONNRESET;
        case ECONNREFUSED: return E_CONNREFUSED;
        case ENOTCONN: return E_NOTCONN;
        case EPERM: return E_PERM;
        case ENAMETOOLONG: return E_NAMETOOLONG;
        case EMFILE: return E_MFILE;
        case ENOSYS: return E_NOSYS;
        case ETIMEDOUT: return E_TIMEDOUT;
        case EHOSTUNREACH: return E_HOSTUNREACH;
        case ENETUNREACH: return E_NETUNREACH;
        case EINTR: return E_INTR;
        case ESPIPE: return E_SPIPE;
        case EXDEV: return E_XDEV;
        default: return (e == ENOTSUP || e == EOPNOTSUPP) ? E_NOTSUP : E_IO;
    }
}

// What proc_exit unwinds wasm3 with.
const char kExit[] = "[exit]";
const char kStopped[] = "[trap] interrupted";

struct Fd {
    enum Kind { Stdin, Stdout, Stderr, File, Dir, Stream } kind = File;
    std::string vpath;     // a file's or directory's SD card path
    std::string preopen;   // a preopened directory's name for the guest
    FILE* f = nullptr;
    bool can_read = false, can_write = false;
    // What the FILE last did: C wants a seek between a write and a read.
    enum { Neither, Read, Wrote } last = Neither;
    uint16_t flags = 0;
    uint64_t rights = R_ALL, inherit = R_ALL;
    std::shared_ptr<WasiStream> stream;
    ~Fd() {
        if (f) fclose(f);
    }
};

thread_local Cmd* t_cmd = nullptr;
thread_local Wasi* t_wasi = nullptr;

int64_t now_ns(bool mono) {
    using namespace std::chrono;
    if (mono) return duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count();
    return duration_cast<nanoseconds>(system_clock::now().time_since_epoch()).count();
}

uint64_t inode_of(const std::string& vpath) {
    uint64_t h = 1469598103934665603ull;
    for (unsigned char ch : vpath) h = (h ^ ch) * 1099511628211ull;
    return h ? h : 1;
}

}  // namespace

struct Wasi {
    Cmd& c;
    const WasiOptions& o;
    std::map<uint32_t, std::shared_ptr<Fd>> fds;
    int exit_code = 0;
    std::exception_ptr pending;
    size_t in_pos = 0;
    std::string typed;        // read from the terminal, not handed over yet
    bool in_eof = false;
    std::string term_tail;    // what went to the terminal since its last newline
    Tty* tty = nullptr;
    bool in_tty = false, out_tty = false, err_tty = false;
    // The module's thread and the shell's (wasi_on_shell).
    std::mutex m;
    std::condition_variable cv;
    bool done = false;
    std::mutex shell_m;                   // one wasi_on_shell at a time
    const std::function<void()>* task = nullptr;
    bool task_done = false;
    std::exception_ptr task_error;
    // Threads: `big` guards the state above, the module's threads' calls
    // each take it; `m` the counts below.
    std::mutex big;
    const std::string* wasm = nullptr;    // the module, which threads load again
    IM3Memory memory = nullptr;           // its shared memory, for threads to attach to
    std::atomic<bool> ending{false};      // every thread stops: proc_exit, a trap, _start ended
    std::atomic<bool> exited{false};      // proc_exit said exit_code
    std::atomic<int> next_tid{1};
    int threads = 0;                      // running besides the main one (under m)
    std::string thread_trap;              // the first trap of a thread (under m)

    Wasi(Cmd& cmd, const WasiOptions& opts) : c(cmd), o(opts) {}

    Fd* fd(uint32_t n) {
        auto it = fds.find(n);
        return it == fds.end() ? nullptr : it->second.get();
    }
    // The fd, kept alive while a call waits without the lock.
    std::shared_ptr<Fd> fd_ref(uint32_t n) {
        auto it = fds.find(n);
        return it == fds.end() ? nullptr : it->second;
    }
    bool stopping() { return ending || !c.alive(); }
    uint32_t add(std::shared_ptr<Fd> f) {
        uint32_t n = 3;
        while (fds.count(n)) n++;
        fds[n] = std::move(f);
        return n;
    }

    // The shell's check before a write; false (and EACCES) when it refused.
    uint16_t may_write(const std::string& vp) {
        try {
            c.before_write(vp);
        } catch (...) {
            if (!pending) pending = std::current_exception();
            return E_ACCES;
        }
        std::string why;
        if (!vfs::writable(vp, &why)) return E_ROFS;
        return E_OK;
    }

    // A path the guest gave with a directory fd, on the SD card.
    uint16_t resolve(uint32_t dirfd, const std::string& path, std::string& out) {
        Fd* d = fd(dirfd);
        if (!d) return E_BADF;
        if (d->kind != Fd::Dir) return E_NOTDIR;
        if (path.find('\0') != std::string::npos) return E_INVAL;
        if (!utf8_valid(path)) return E_ILSEQ;   // a WASI path is a string
        if (!path.empty() && path[0] == '/') return E_NOTCAPABLE;
        out = vfs::normalize(d->vpath, path.empty() ? "." : path);
        // A preopened directory is as far up as the guest goes.
        const std::string& base = d->vpath;
        if (base != "/" && out != base && out.compare(0, base.size() + 1, base + "/") != 0) return E_NOTCAPABLE;
        return E_OK;
    }

    void to_terminal(const std::string& s) {
        size_t nl = s.rfind('\n');
        if (nl == std::string::npos) term_tail += s;
        else term_tail = s.substr(nl + 1);
    }

    void write_out(const std::string& s) {
        if (out_tty) to_terminal(s);
        live_out(c) += s;
        if (c.tty) c.flush();
    }
    void write_err(const std::string& s) {
        if (err_tty) to_terminal(s);
        live_err(c, s);
    }

    // stdin: what was piped in, or what is typed at the terminal (a line at
    // a time, edited as at the shell's prompt).
    long read_in(char* buf, size_t n, bool nonblock) {
        if (c.has_in && c.in) {
            size_t left = c.in->size() > in_pos ? c.in->size() - in_pos : 0;
            size_t k = std::min(n, left);
            memcpy(buf, c.in->data() + in_pos, k);
            in_pos += k;
            return (long)k;
        }
        if (!in_tty) return 0;
        // A raw terminal (an MCP server's line to OpenCodeNX) gives its bytes
        // as they come, with no editing and no echo.
        while (typed.empty() && !in_eof && tty->raw()) {
            std::string got;
            bool ok;
            {
                Unlocked u(*this);
                ok = tty->read(got, nonblock ? 0 : 200);
            }
            if (ok) { typed = got; break; }
            if (tty->hung_up()) { in_eof = true; break; }
            if (nonblock) return -EAGAIN;
            if (!c.alive()) return -EINTR;
        }
        while (typed.empty() && !in_eof) {
            if (nonblock) return -EAGAIN;
            if (!c.alive()) return -EINTR;
            // The prompt the guest wrote is redrawn by the line editor.
            std::string prompt = term_tail;
            live_out(c);
            c.flush();
            if (!prompt.empty()) tty->write("\r\033[K");
            Tty::LineOpts lo;
            std::string line;
            bool intr = false;
            bool got;
            {
                Unlocked u(*this);
                got = tty->read_line(prompt, line, lo, &intr);
            }
            if (!got) {
                in_eof = true;
                break;
            }
            term_tail.clear();
            if (intr) {
                // Python's REPL would raise KeyboardInterrupt: say so and
                // give it an empty line, which brings its prompt back.
                tty->write("KeyboardInterrupt\n");
                typed = "\n";
                break;
            }
            typed = line + "\n";
        }
        size_t k = std::min(n, typed.size());
        memcpy(buf, typed.data(), k);
        typed.erase(0, k);
        return (long)k;
    }
    bool in_ready() {
        if (c.has_in && c.in) return true;
        if (!in_tty) return true;
        return !typed.empty() || in_eof;
    }

    // Lets `big` go while the call waits, and takes it back.
    struct Unlocked {
        std::mutex& m;
        explicit Unlocked(Wasi& w) : m(w.big) { m.unlock(); }
        ~Unlocked() { m.lock(); }
        Unlocked(const Unlocked&) = delete;
        Unlocked& operator=(const Unlocked&) = delete;
    };
};

using Unlocked = Wasi::Unlocked;

namespace {

#define WASI_FN(name) m3ApiRawFunction(wasi_##name)
#define SELF Wasi& w = *(Wasi*)_ctx->userdata; std::unique_lock<std::mutex> big_lock_(w.big); (void)w
#define MEM uint8_t* mem = (uint8_t*)_mem; size_t msize = m3_GetMemorySizeAt(_mem); (void)mem; (void)msize
#define INRANGE(p, n) ((uint64_t)(p) + (uint64_t)(n) <= (uint64_t)msize)
#define CHECK_RANGE(p, n) do { if (!INRANGE(p, n)) m3ApiReturn(E_FAULT); } while (0)

void put16(uint8_t* p, uint16_t v) { memcpy(p, &v, 2); }
void put32(uint8_t* p, uint32_t v) { memcpy(p, &v, 4); }
void put64(uint8_t* p, uint64_t v) { memcpy(p, &v, 8); }
uint32_t get32(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return v; }
uint64_t get64(const uint8_t* p) { uint64_t v; memcpy(&v, p, 8); return v; }

// ── args, environ ──

uint16_t list_sizes(const std::vector<std::string>& v, uint8_t* mem, size_t msize, uint32_t count_p, uint32_t size_p) {
    if (!INRANGE(count_p, 4) || !INRANGE(size_p, 4)) return E_FAULT;
    size_t total = 0;
    for (auto& s : v) total += s.size() + 1;
    put32(mem + count_p, (uint32_t)v.size());
    put32(mem + size_p, (uint32_t)total);
    return E_OK;
}
uint16_t list_get(const std::vector<std::string>& v, uint8_t* mem, size_t msize, uint32_t ptrs, uint32_t buf) {
    size_t total = 0;
    for (auto& s : v) total += s.size() + 1;
    if (!INRANGE(ptrs, 4 * v.size()) || !INRANGE(buf, total)) return E_FAULT;
    for (size_t i = 0; i < v.size(); i++) {
        put32(mem + ptrs + 4 * i, buf);
        memcpy(mem + buf, v[i].c_str(), v[i].size() + 1);
        buf += (uint32_t)v[i].size() + 1;
    }
    return E_OK;
}

WASI_FN(args_sizes_get) {
    m3ApiReturnType(uint32_t);
    m3ApiGetArg(uint32_t, count_p);
    m3ApiGetArg(uint32_t, size_p);
    SELF; MEM;
    m3ApiReturn(list_sizes(w.o.args, mem, msize, count_p, size_p));
}
WASI_FN(args_get) {
    m3ApiReturnType(uint32_t);
    m3ApiGetArg(uint32_t, ptrs);
    m3ApiGetArg(uint32_t, buf);
    SELF; MEM;
    m3ApiReturn(list_get(w.o.args, mem, msize, ptrs, buf));
}
WASI_FN(environ_sizes_get) {
    m3ApiReturnType(uint32_t);
    m3ApiGetArg(uint32_t, count_p);
    m3ApiGetArg(uint32_t, size_p);
    SELF; MEM;
    m3ApiReturn(list_sizes(w.o.env, mem, msize, count_p, size_p));
}
WASI_FN(environ_get) {
    m3ApiReturnType(uint32_t);
    m3ApiGetArg(uint32_t, ptrs);
    m3ApiGetArg(uint32_t, buf);
    SELF; MEM;
    m3ApiReturn(list_get(w.o.env, mem, msize, ptrs, buf));
}

// ── clocks, random, scheduling ──

WASI_FN(clock_res_get) {
    m3ApiReturnType(uint32_t);
    m3ApiGetArg(uint32_t, id);
    m3ApiGetArg(uint32_t, out);
    MEM;
    if (id > 3) m3ApiReturn(E_INVAL);
    CHECK_RANGE(out, 8);
    put64(mem + out, 1000);
    m3ApiReturn(E_OK);
}
WASI_FN(clock_time_get) {
    m3ApiReturnType(uint32_t);
    m3ApiGetArg(uint32_t, id);
    m3ApiGetArg(uint64_t, precision);
    m3ApiGetArg(uint32_t, out);
    MEM;
    (void)precision;
    if (id > 3) m3ApiReturn(E_INVAL);
    CHECK_RANGE(out, 8);
    put64(mem + out, (uint64_t)now_ns(id != 0));
    m3ApiReturn(E_OK);
}
WASI_FN(random_get) {
    m3ApiReturnType(uint32_t);
    m3ApiGetArg(uint32_t, buf);
    m3ApiGetArg(uint32_t, len);
    MEM;
    CHECK_RANGE(buf, len);
    platform::random_bytes(mem + buf, len);
    m3ApiReturn(E_OK);
}
WASI_FN(sched_yield) {
    m3ApiReturnType(uint32_t);
    std::this_thread::yield();
    m3ApiReturn(E_OK);
}
WASI_FN(proc_exit) {
    m3ApiGetArg(uint32_t, code);
    SELF;
    if (!w.exited.exchange(true)) w.exit_code = (int)code;
    w.ending = true;
    m3ApiTrap(kExit);
}
WASI_FN(proc_raise) {
    m3ApiReturnType(uint32_t);
    m3ApiGetArg(uint32_t, sig);
    (void)sig;
    m3ApiReturn(E_NOSYS);
}

// ── fds ──

void fill_filestat(uint8_t* p, uint8_t type, uint64_t size, int64_t mtime_s, uint64_t ino) {
    memset(p, 0, 64);
    put64(p + 0, 1);              // dev
    put64(p + 8, ino);
    p[16] = type;
    put64(p + 24, 1);             // nlink
    put64(p + 32, size);
    uint64_t t = (uint64_t)mtime_s * 1000000000ull;
    put64(p + 40, t);
    put64(p + 48, t);
    put64(p + 56, t);
}

uint8_t filetype_of(Wasi& w, Fd& f) {
    switch (f.kind) {
        case Fd::Stdin: return w.in_tty ? FT_CHAR : FT_UNKNOWN;
        case Fd::Stdout: return w.out_tty ? FT_CHAR : FT_UNKNOWN;
        case Fd::Stderr: return w.err_tty ? FT_CHAR : FT_UNKNOWN;
        case Fd::Dir: return FT_DIR;
        case Fd::Stream: return f.stream ? f.stream->filetype() : (uint8_t)FT_STREAM;
        default: return FT_FILE;
    }
}

WASI_FN(fd_fdstat_get) {
    m3ApiReturnType(uint32_t);
    m3ApiGetArg(uint32_t, n);
    m3ApiGetArg(uint32_t, out);
    SELF; MEM;
    Fd* f = w.fd(n);
    if (!f) m3ApiReturn(E_BADF);
    CHECK_RANGE(out, 24);
    uint8_t* p = mem + out;
    memset(p, 0, 24);
    uint8_t type = filetype_of(w, *f);
    p[0] = type;
    put16(p + 2, f->flags);
    put64(p + 8, type == FT_CHAR ? R_TTY : f->rights);
    put64(p + 16, f->inherit);
    m3ApiReturn(E_OK);
}
WASI_FN(fd_fdstat_set_flags) {
    m3ApiReturnType(uint32_t);
    m3ApiGetArg(uint32_t, n);
    m3ApiGetArg(uint32_t, flags);
    SELF;
    Fd* f = w.fd(n);
    if (!f) m3ApiReturn(E_BADF);
    f->flags = (uint16_t)(flags & (FDF_APPEND | FDF_NONBLOCK));
    m3ApiReturn(E_OK);
}
WASI_FN(fd_fdstat_set_rights) {
    m3ApiReturnType(uint32_t);
    m3ApiGetArg(uint32_t, n);
    m3ApiGetArg(uint64_t, base);
    m3ApiGetArg(uint64_t, inherit);
    SELF;
    Fd* f = w.fd(n);
    if (!f) m3ApiReturn(E_BADF);
    if ((base & ~f->rights) || (inherit & ~f->inherit)) m3ApiReturn(E_NOTCAPABLE);
    f->rights = base;
    f->inherit = inherit;
    m3ApiReturn(E_OK);
}
WASI_FN(fd_filestat_get) {
    m3ApiReturnType(uint32_t);
    m3ApiGetArg(uint32_t, n);
    m3ApiGetArg(uint32_t, out);
    SELF; MEM;
    Fd* f = w.fd(n);
    if (!f) m3ApiReturn(E_BADF);
    CHECK_RANGE(out, 64);
    if (f->kind == Fd::File || f->kind == Fd::Dir) {
        if (f->f) fflush(f->f);
        vfs::Stat st = vfs::stat(f->vpath);
        uint64_t size = st.size;
        if (f->f) {
            struct stat hs;
            if (fstat(fileno(f->f), &hs) == 0) size = (uint64_t)hs.st_size;
        }
        fill_filestat(mem + out, f->kind == Fd::Dir ? FT_DIR : FT_FILE, size, st.mtime, inode_of(f->vpath));
    } else {
        fill_filestat(mem + out, filetype_of(w, *f), 0, 0, 1000 + n);
    }
    m3ApiReturn(E_OK);
}
WASI_FN(fd_filestat_set_size) {
    m3ApiReturnType(uint32_t);
    m3ApiGetArg(uint32_t, n);
    m3ApiGetArg(uint64_t, size);
    SELF;
    Fd* f = w.fd(n);
    if (!f) m3ApiReturn(E_BADF);
    if (f->kind != Fd::File || !f->f) m3ApiReturn(E_INVAL);
    if (!f->can_write) m3ApiReturn(E_BADF);
    fflush(f->f);
    if (ftruncate(fileno(f->f), (off_t)size) != 0) m3ApiReturn(wasi_errno(errno));
    m3ApiReturn(E_OK);
}
WASI_FN(fd_filestat_set_times) {
    m3ApiReturnType(uint32_t);
    m3ApiGetArg(uint32_t, n);
    m3ApiGetArg(uint64_t, atim);
    m3ApiGetArg(uint64_t, mtim);
    m3ApiGetArg(uint32_t, fst);
    SELF;
    (void)atim;
    Fd* f = w.fd(n);
    if (!f) m3ApiReturn(E_BADF);
    if (f->kind != Fd::File && f->kind != Fd::Dir) m3ApiReturn(E_OK);
    if (f->f) fflush(f->f);
    // fstflags: 4 mtim given, 8 mtim now.
    if (fst & 0xc) vfs::set_mtime(f->vpath, (fst & 8) ? now_ns(false) / 1000000000 : (int64_t)(mtim / 1000000000ull));
    m3ApiReturn(E_OK);
}
WASI_FN(fd_advise) {
    m3ApiReturnType(uint32_t);
    m3ApiGetArg(uint32_t, n);
    m3ApiGetArg(uint64_t, off);
    m3ApiGetArg(uint64_t, len);
    m3ApiGetArg(uint32_t, advice);
    SELF;
    (void)off; (void)len; (void)advice;
    m3ApiReturn(w.fd(n) ? E_OK : E_BADF);
}
WASI_FN(fd_allocate) {
    m3ApiReturnType(uint32_t);
    m3ApiGetArg(uint32_t, n);
    m3ApiGetArg(uint64_t, off);
    m3ApiGetArg(uint64_t, len);
    SELF;
    Fd* f = w.fd(n);
    if (!f) m3ApiReturn(E_BADF);
    if (f->kind != Fd::File || !f->f) m3ApiReturn(E_INVAL);
    fflush(f->f);
    struct stat hs;
    if (fstat(fileno(f->f), &hs) == 0 && (uint64_t)hs.st_size < off + len &&
        ftruncate(fileno(f->f), (off_t)(off + len)) != 0)
        m3ApiReturn(wasi_errno(errno));
    m3ApiReturn(E_OK);
}
WASI_FN(fd_close) {
    m3ApiReturnType(uint32_t);
    m3ApiGetArg(uint32_t, n);
    SELF;
    auto it = w.fds.find(n);
    if (it == w.fds.end()) m3ApiReturn(E_BADF);
    w.fds.erase(it);
    m3ApiReturn(E_OK);
}
WASI_FN(fd_sync) {
    m3ApiReturnType(uint32_t);
    m3ApiGetArg(uint32_t, n);
    SELF;
    Fd* f = w.fd(n);
    if (!f) m3ApiReturn(E_BADF);
    if (f->f) fflush(f->f);
    m3ApiReturn(E_OK);
}

WASI_FN(fd_prestat_get) {
    m3ApiReturnType(uint32_t);
    m3ApiGetArg(uint32_t, n);
    m3ApiGetArg(uint32_t, out);
    SELF; MEM;
    Fd* f = w.fd(n);
    if (!f || f->preopen.empty()) m3ApiReturn(E_BADF);
    CHECK_RANGE(out, 8);
    memset(mem + out, 0, 8);
    put32(mem + out + 4, (uint32_t)f->preopen.size());
    m3ApiReturn(E_OK);
}
WASI_FN(fd_prestat_dir_name) {
    m3ApiReturnType(uint32_t);
    m3ApiGetArg(uint32_t, n);
    m3ApiGetArg(uint32_t, buf);
    m3ApiGetArg(uint32_t, len);
    SELF; MEM;
    Fd* f = w.fd(n);
    if (!f || f->preopen.empty()) m3ApiReturn(E_BADF);
    if (len < f->preopen.size()) m3ApiReturn(E_NAMETOOLONG);
    CHECK_RANGE(buf, f->preopen.size());
    memcpy(mem + buf, f->preopen.data(), f->preopen.size());
    m3ApiReturn(E_OK);
}

// Reads into the guest's iovecs; for files at pos when pos >= 0.
uint16_t do_read(Wasi& w, Fd& f, uint8_t* mem, size_t msize, uint32_t iovs, uint32_t n, int64_t pos, uint32_t& total) {
    total = 0;
    if (!INRANGE(iovs, 8ull * n)) return E_FAULT;
    if (f.kind == Fd::Dir) return E_ISDIR;
    if (f.kind == Fd::Stdout || f.kind == Fd::Stderr) return E_BADF;
    if (f.kind == Fd::File && !f.can_read) return E_BADF;
    long saved = -1;
    if (pos >= 0) {
        if (f.kind != Fd::File) return E_SPIPE;
        saved = ftell(f.f);
        fflush(f.f);
        if (fseek(f.f, (long)pos, SEEK_SET) != 0) return wasi_errno(errno);
    }
    for (uint32_t i = 0; i < n; i++) {
        uint32_t buf = get32(mem + iovs + 8 * i), len = get32(mem + iovs + 8 * i + 4);
        if (!INRANGE(buf, len)) return E_FAULT;
        if (!len) continue;
        long k = 0;
        if (f.kind == Fd::File) {
            if (f.last == Fd::Wrote) fseek(f.f, 0, SEEK_CUR);
            f.last = Fd::Read;
            k = (long)fread(mem + buf, 1, len, f.f);
            if (k == 0 && ferror(f.f)) {
                clearerr(f.f);
                return E_IO;
            }
        } else if (f.kind == Fd::Stdin) {
            k = w.read_in((char*)mem + buf, len, (f.flags & FDF_NONBLOCK) || total > 0);
            if (k < 0) {
                if (total > 0) break;
                return wasi_errno((int)-k);
            }
        } else if (f.kind == Fd::Stream) {
            std::shared_ptr<WasiStream> st = f.stream;
            bool nb = (f.flags & FDF_NONBLOCK) || total > 0;
            Unlocked u(w);
            k = st->read((char*)mem + buf, len, nb);
            if (k < 0) {
                if (total > 0) break;
                return wasi_errno((int)-k);
            }
        }
        total += (uint32_t)k;
        if ((uint32_t)k < len) break;
    }
    if (saved >= 0) fseek(f.f, saved, SEEK_SET);
    return E_OK;
}

uint16_t do_write(Wasi& w, Fd& f, uint8_t* mem, size_t msize, uint32_t iovs, uint32_t n, int64_t pos, uint32_t& total) {
    total = 0;
    if (!INRANGE(iovs, 8ull * n)) return E_FAULT;
    std::string data;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t buf = get32(mem + iovs + 8 * i), len = get32(mem + iovs + 8 * i + 4);
        if (!INRANGE(buf, len)) return E_FAULT;
        data.append((const char*)mem + buf, len);
    }
    switch (f.kind) {
        case Fd::Stdout: w.write_out(data); break;
        case Fd::Stderr: w.write_err(data); break;
        case Fd::Stdin: return E_BADF;
        case Fd::Dir: return E_ISDIR;
        case Fd::Stream: {
            size_t done = 0;
            std::shared_ptr<WasiStream> st = f.stream;
            Unlocked u(w);
            while (done < data.size()) {
                long k = st->write(data.data() + done, data.size() - done);
                if (k < 0) {
                    if (done) break;
                    return wasi_errno((int)-k);
                }
                done += (size_t)k;
            }
            total = (uint32_t)done;
            return E_OK;
        }
        case Fd::File: {
            if (!f.can_write) return E_BADF;
            long saved = -1;
            if (pos >= 0) {
                saved = ftell(f.f);
                if (fseek(f.f, (long)pos, SEEK_SET) != 0) return wasi_errno(errno);
            } else if (f.flags & FDF_APPEND) {
                fseek(f.f, 0, SEEK_END);
            } else if (f.last == Fd::Read) {
                fseek(f.f, 0, SEEK_CUR);
            }
            f.last = Fd::Wrote;
            size_t k = fwrite(data.data(), 1, data.size(), f.f);
            if (saved >= 0) fseek(f.f, saved, SEEK_SET);
            if (k < data.size()) {
                if (!k) return wasi_errno(errno ? errno : EIO);
                total = (uint32_t)k;
                return E_OK;
            }
            break;
        }
    }
    total = (uint32_t)data.size();
    return E_OK;
}

WASI_FN(fd_read) {
    m3ApiReturnType(uint32_t);
    m3ApiGetArg(uint32_t, n);
    m3ApiGetArg(uint32_t, iovs);
    m3ApiGetArg(uint32_t, count);
    m3ApiGetArg(uint32_t, out);
    SELF; MEM;
    std::shared_ptr<Fd> keep = w.fd_ref(n);   // a stream waits without the lock
    Fd* f = keep.get();
    if (!f) m3ApiReturn(E_BADF);
    CHECK_RANGE(out, 4);
    uint32_t total = 0;
    uint16_t e = do_read(w, *f, mem, msize, iovs, count, -1, total);
    put32(mem + out, total);
    m3ApiReturn(e);
}
WASI_FN(fd_pread) {
    m3ApiReturnType(uint32_t);
    m3ApiGetArg(uint32_t, n);
    m3ApiGetArg(uint32_t, iovs);
    m3ApiGetArg(uint32_t, count);
    m3ApiGetArg(uint64_t, pos);
    m3ApiGetArg(uint32_t, out);
    SELF; MEM;
    std::shared_ptr<Fd> keep = w.fd_ref(n);   // a stream waits without the lock
    Fd* f = keep.get();
    if (!f) m3ApiReturn(E_BADF);
    CHECK_RANGE(out, 4);
    uint32_t total = 0;
    uint16_t e = do_read(w, *f, mem, msize, iovs, count, (int64_t)pos, total);
    put32(mem + out, total);
    m3ApiReturn(e);
}
WASI_FN(fd_write) {
    m3ApiReturnType(uint32_t);
    m3ApiGetArg(uint32_t, n);
    m3ApiGetArg(uint32_t, iovs);
    m3ApiGetArg(uint32_t, count);
    m3ApiGetArg(uint32_t, out);
    SELF; MEM;
    std::shared_ptr<Fd> keep = w.fd_ref(n);   // a stream waits without the lock
    Fd* f = keep.get();
    if (!f) m3ApiReturn(E_BADF);
    CHECK_RANGE(out, 4);
    uint32_t total = 0;
    uint16_t e = do_write(w, *f, mem, msize, iovs, count, -1, total);
    put32(mem + out, total);
    m3ApiReturn(e);
}
WASI_FN(fd_pwrite) {
    m3ApiReturnType(uint32_t);
    m3ApiGetArg(uint32_t, n);
    m3ApiGetArg(uint32_t, iovs);
    m3ApiGetArg(uint32_t, count);
    m3ApiGetArg(uint64_t, pos);
    m3ApiGetArg(uint32_t, out);
    SELF; MEM;
    std::shared_ptr<Fd> keep = w.fd_ref(n);   // a stream waits without the lock
    Fd* f = keep.get();
    if (!f) m3ApiReturn(E_BADF);
    if (f->kind != Fd::File) m3ApiReturn(E_SPIPE);
    CHECK_RANGE(out, 4);
    uint32_t total = 0;
    uint16_t e = do_write(w, *f, mem, msize, iovs, count, (int64_t)pos, total);
    put32(mem + out, total);
    m3ApiReturn(e);
}
WASI_FN(fd_seek) {
    m3ApiReturnType(uint32_t);
    m3ApiGetArg(uint32_t, n);
    m3ApiGetArg(int64_t, off);
    m3ApiGetArg(uint32_t, whence);
    m3ApiGetArg(uint32_t, out);
    SELF; MEM;
    Fd* f = w.fd(n);
    if (!f) m3ApiReturn(E_BADF);
    if (f->kind == Fd::Dir) m3ApiReturn(E_ISDIR);
    if (f->kind != Fd::File) m3ApiReturn(E_SPIPE);
    CHECK_RANGE(out, 8);
    if (whence > 2) m3ApiReturn(E_INVAL);
    int wh = whence == 0 ? SEEK_SET : whence == 1 ? SEEK_CUR : SEEK_END;
    if (fseek(f->f, (long)off, wh) != 0) m3ApiReturn(wasi_errno(errno));
    f->last = Fd::Neither;
    put64(mem + out, (uint64_t)ftell(f->f));
    m3ApiReturn(E_OK);
}
WASI_FN(fd_tell) {
    m3ApiReturnType(uint32_t);
    m3ApiGetArg(uint32_t, n);
    m3ApiGetArg(uint32_t, out);
    SELF; MEM;
    Fd* f = w.fd(n);
    if (!f) m3ApiReturn(E_BADF);
    if (f->kind != Fd::File) m3ApiReturn(E_SPIPE);
    CHECK_RANGE(out, 8);
    put64(mem + out, (uint64_t)ftell(f->f));
    m3ApiReturn(E_OK);
}
WASI_FN(fd_renumber) {
    m3ApiReturnType(uint32_t);
    m3ApiGetArg(uint32_t, from);
    m3ApiGetArg(uint32_t, to);
    SELF;
    auto a = w.fds.find(from), b = w.fds.find(to);
    if (a == w.fds.end() || b == w.fds.end()) m3ApiReturn(E_BADF);
    if (from == to) m3ApiReturn(E_OK);
    std::shared_ptr<Fd> moved = std::move(a->second);
    w.fds.erase(a);
    w.fds[to] = std::move(moved);
    m3ApiReturn(E_OK);
}

// A directory's entries: ".", "..", then what it holds. The cookie is the
// index of the next one.
WASI_FN(fd_readdir) {
    m3ApiReturnType(uint32_t);
    m3ApiGetArg(uint32_t, n);
    m3ApiGetArg(uint32_t, buf);
    m3ApiGetArg(uint32_t, len);
    m3ApiGetArg(uint64_t, cookie);
    m3ApiGetArg(uint32_t, out);
    SELF; MEM;
    Fd* f = w.fd(n);
    if (!f) m3ApiReturn(E_BADF);
    if (f->kind != Fd::Dir) m3ApiReturn(E_NOTDIR);
    CHECK_RANGE(buf, len);
    CHECK_RANGE(out, 4);
    std::vector<vfs::Entry> list;
    std::string err;
    vfs::list_dir(f->vpath, list, &err);
    std::sort(list.begin(), list.end(), [](const vfs::Entry& a, const vfs::Entry& b) { return a.name < b.name; });
    std::vector<std::pair<std::string, uint8_t>> ents = {{".", FT_DIR}, {"..", FT_DIR}};
    for (auto& e : list) ents.push_back({e.name, e.is_dir ? FT_DIR : FT_FILE});
    uint32_t used = 0;
    for (uint64_t i = cookie; i < ents.size() && used < len; i++) {
        const std::string& name = ents[i].first;
        uint8_t hdr[24];
        memset(hdr, 0, 24);
        put64(hdr, i + 1);
        put64(hdr + 8, inode_of(vfs::join(f->vpath, name)));
        put32(hdr + 16, (uint32_t)name.size());
        hdr[20] = ents[i].second;
        uint32_t k = std::min<uint32_t>(24, len - used);
        memcpy(mem + buf + used, hdr, k);
        used += k;
        if (used >= len) break;
        k = std::min<uint32_t>((uint32_t)name.size(), len - used);
        memcpy(mem + buf + used, name.data(), k);
        used += k;
    }
    put32(mem + out, used);
    m3ApiReturn(E_OK);
}

// ── paths ──

// What Linux says of a path that isn't there: ENOTDIR when a file stands
// where a folder on the way should be, else ENOENT.
uint16_t missing(const std::string& vp) {
    for (std::string d = vfs::dirname(vp); !d.empty() && d != "/"; d = vfs::dirname(d)) {
        vfs::Stat st = vfs::stat(d);
        if (st.exists) return st.is_dir ? E_NOENT : E_NOTDIR;
    }
    return E_NOENT;
}

std::string guest_str(uint8_t* mem, uint32_t p, uint32_t len) { return std::string((const char*)mem + p, len); }

WASI_FN(path_open) {
    m3ApiReturnType(uint32_t);
    m3ApiGetArg(uint32_t, dirfd);
    m3ApiGetArg(uint32_t, lookup);
    m3ApiGetArg(uint32_t, path_p);
    m3ApiGetArg(uint32_t, path_len);
    m3ApiGetArg(uint32_t, oflags);
    m3ApiGetArg(uint64_t, rights);
    m3ApiGetArg(uint64_t, inherit);
    m3ApiGetArg(uint32_t, fdflags);
    m3ApiGetArg(uint32_t, out);
    SELF; MEM;
    (void)lookup;
    CHECK_RANGE(path_p, path_len);
    CHECK_RANGE(out, 4);
    std::string vp, raw = guest_str(mem, path_p, path_len);
    uint16_t e = w.resolve(dirfd, raw, vp);
    if (e) m3ApiReturn(e);
    // The host's own devices.
    if (starts_with(vp, "/dev/nxsh/") && w.o.device) {
        int r;
        {
            Unlocked u(w);   // a device may wait (connect, accept, TLS); it takes the lock to add its fd
            r = w.o.device(w, vp.substr(10), (int)oflags);
        }
        if (r < 0) m3ApiReturn(wasi_errno(-r));
        put32(mem + out, (uint32_t)r);
        m3ApiReturn(E_OK);
    }
    if (vp == "/dev/null" || vp == "/dev/zero" || vp == "/dev/urandom" || vp == "/dev/random") m3ApiReturn(E_NOENT);
    vfs::Stat st = vfs::stat(vp);
    bool want_write = (rights & (R_WRITE | (1ull << 22))) != 0 && !(oflags & OF_DIRECTORY);
    bool want_read = (rights & R_READ) != 0;
    if (st.exists && (oflags & OF_CREAT) && (oflags & OF_EXCL)) m3ApiReturn(E_EXIST);
    if (st.exists && st.is_dir) {
        if (want_write && (rights & R_WRITE)) m3ApiReturn(E_ISDIR);
        auto f = std::make_unique<Fd>();
        f->kind = Fd::Dir;
        f->vpath = vp;
        f->rights = rights;
        f->inherit = inherit;
        put32(mem + out, w.add(std::move(f)));
        m3ApiReturn(E_OK);
    }
    // "name/" is a directory or nothing (as Linux has it: EISDIR to create).
    bool slash = raw.size() > 1 && raw.back() == '/';
    if ((oflags & OF_DIRECTORY) || slash) m3ApiReturn(st.exists ? (uint16_t)E_NOTDIR : slash && (oflags & OF_CREAT) ? (uint16_t)E_ISDIR : missing(vp));
    if (!st.exists && !(oflags & OF_CREAT)) m3ApiReturn(missing(vp));
    if (!st.exists && !vfs::is_dir(vfs::dirname(vp))) m3ApiReturn(missing(vp));
    bool creating = !st.exists, trunc = (oflags & OF_TRUNC) != 0;
    if (creating || trunc || want_write) {
        if (creating || trunc) want_write = true;
        e = w.may_write(vp);
        if (e) m3ApiReturn(e);
    }
    const char* mode = want_write ? ((creating || trunc) ? "w+b" : "r+b") : "rb";
    FILE* fp = fopen(vfs::real(vp).c_str(), mode);
    if (!fp) m3ApiReturn(wasi_errno(errno));
    // A write is the file's at once, as a write(2) is: another fd (or the
    // shell) reading the file sees it. The guest buffers for itself.
    setvbuf(fp, nullptr, _IONBF, 0);
    auto f = std::make_unique<Fd>();
    f->kind = Fd::File;
    f->vpath = vp;
    f->f = fp;
    f->can_read = want_read || !want_write;
    f->can_write = want_write;
    f->flags = (uint16_t)(fdflags & (FDF_APPEND | FDF_NONBLOCK));
    f->rights = rights;
    f->inherit = inherit;
    put32(mem + out, w.add(std::move(f)));
    m3ApiReturn(E_OK);
}

WASI_FN(path_filestat_get) {
    m3ApiReturnType(uint32_t);
    m3ApiGetArg(uint32_t, dirfd);
    m3ApiGetArg(uint32_t, lookup);
    m3ApiGetArg(uint32_t, path_p);
    m3ApiGetArg(uint32_t, path_len);
    m3ApiGetArg(uint32_t, out);
    SELF; MEM;
    (void)lookup;
    CHECK_RANGE(path_p, path_len);
    CHECK_RANGE(out, 64);
    std::string vp;
    uint16_t e = w.resolve(dirfd, guest_str(mem, path_p, path_len), vp);
    if (e) m3ApiReturn(e);
    if (starts_with(vp, "/dev/nxsh/") && w.o.device) {
        fill_filestat(mem + out, FT_CHAR, 0, 0, inode_of(vp));
        m3ApiReturn(E_OK);
    }
    vfs::Stat st = vfs::stat(vp);
    if (!st.exists) m3ApiReturn(missing(vp));
    if (!st.is_dir && path_len > 1 && mem[path_p + path_len - 1] == '/') m3ApiReturn(E_NOTDIR);
    fill_filestat(mem + out, st.is_dir ? FT_DIR : FT_FILE, st.is_dir ? 4096 : st.size, st.mtime, inode_of(vp));
    m3ApiReturn(E_OK);
}
WASI_FN(path_filestat_set_times) {
    m3ApiReturnType(uint32_t);
    m3ApiGetArg(uint32_t, dirfd);
    m3ApiGetArg(uint32_t, lookup);
    m3ApiGetArg(uint32_t, path_p);
    m3ApiGetArg(uint32_t, path_len);
    m3ApiGetArg(uint64_t, atim);
    m3ApiGetArg(uint64_t, mtim);
    m3ApiGetArg(uint32_t, fst);
    SELF; MEM;
    (void)lookup; (void)atim;
    CHECK_RANGE(path_p, path_len);
    std::string vp;
    uint16_t e = w.resolve(dirfd, guest_str(mem, path_p, path_len), vp);
    if (e) m3ApiReturn(e);
    if (!vfs::exists(vp)) m3ApiReturn(missing(vp));
    if (fst & 0xc) {
        e = w.may_write(vp);
        if (e) m3ApiReturn(e);
        vfs::set_mtime(vp, (fst & 8) ? now_ns(false) / 1000000000 : (int64_t)(mtim / 1000000000ull));
    }
    m3ApiReturn(E_OK);
}
WASI_FN(path_create_directory) {
    m3ApiReturnType(uint32_t);
    m3ApiGetArg(uint32_t, dirfd);
    m3ApiGetArg(uint32_t, path_p);
    m3ApiGetArg(uint32_t, path_len);
    SELF; MEM;
    CHECK_RANGE(path_p, path_len);
    std::string vp;
    uint16_t e = w.resolve(dirfd, guest_str(mem, path_p, path_len), vp);
    if (e) m3ApiReturn(e);
    if (vfs::exists(vp)) m3ApiReturn(E_EXIST);
    if (!vfs::is_dir(vfs::dirname(vp))) m3ApiReturn(missing(vp));
    e = w.may_write(vp);
    if (e) m3ApiReturn(e);
    if (::mkdir(vfs::real(vp).c_str(), 0777) != 0) m3ApiReturn(wasi_errno(errno));
    m3ApiReturn(E_OK);
}
WASI_FN(path_remove_directory) {
    m3ApiReturnType(uint32_t);
    m3ApiGetArg(uint32_t, dirfd);
    m3ApiGetArg(uint32_t, path_p);
    m3ApiGetArg(uint32_t, path_len);
    SELF; MEM;
    CHECK_RANGE(path_p, path_len);
    std::string vp;
    uint16_t e = w.resolve(dirfd, guest_str(mem, path_p, path_len), vp);
    if (e) m3ApiReturn(e);
    vfs::Stat st = vfs::stat(vp);
    if (!st.exists) m3ApiReturn(missing(vp));
    if (!st.is_dir) m3ApiReturn(E_NOTDIR);
    std::vector<vfs::Entry> list;
    vfs::list_dir(vp, list);
    if (!list.empty()) m3ApiReturn(E_NOTEMPTY);
    e = w.may_write(vp);
    if (e) m3ApiReturn(e);
    if (::rmdir(vfs::real(vp).c_str()) != 0) m3ApiReturn(wasi_errno(errno));
    m3ApiReturn(E_OK);
}
WASI_FN(path_unlink_file) {
    m3ApiReturnType(uint32_t);
    m3ApiGetArg(uint32_t, dirfd);
    m3ApiGetArg(uint32_t, path_p);
    m3ApiGetArg(uint32_t, path_len);
    SELF; MEM;
    CHECK_RANGE(path_p, path_len);
    std::string vp;
    uint16_t e = w.resolve(dirfd, guest_str(mem, path_p, path_len), vp);
    if (e) m3ApiReturn(e);
    vfs::Stat st = vfs::stat(vp);
    if (!st.exists) m3ApiReturn(missing(vp));
    if (st.is_dir) m3ApiReturn(E_ISDIR);
    e = w.may_write(vp);
    if (e) m3ApiReturn(e);
    if (::unlink(vfs::real(vp).c_str()) != 0) m3ApiReturn(wasi_errno(errno));
    m3ApiReturn(E_OK);
}
WASI_FN(path_rename) {
    m3ApiReturnType(uint32_t);
    m3ApiGetArg(uint32_t, fd1);
    m3ApiGetArg(uint32_t, p1);
    m3ApiGetArg(uint32_t, l1);
    m3ApiGetArg(uint32_t, fd2);
    m3ApiGetArg(uint32_t, p2);
    m3ApiGetArg(uint32_t, l2);
    SELF; MEM;
    CHECK_RANGE(p1, l1);
    CHECK_RANGE(p2, l2);
    std::string a, b;
    uint16_t e = w.resolve(fd1, guest_str(mem, p1, l1), a);
    if (!e) e = w.resolve(fd2, guest_str(mem, p2, l2), b);
    if (e) m3ApiReturn(e);
    vfs::Stat sa = vfs::stat(a), sb = vfs::stat(b);
    if (!sa.exists) m3ApiReturn(missing(a));
    if (!vfs::is_dir(vfs::dirname(b))) m3ApiReturn(missing(b));
    if (sb.exists && sb.is_dir && !sa.is_dir) m3ApiReturn(E_ISDIR);
    if (sb.exists && !sb.is_dir && sa.is_dir) m3ApiReturn(E_NOTDIR);
    if ((e = w.may_write(a)) || (e = w.may_write(b))) m3ApiReturn(e);
    // The SD card's rename won't replace a file: take the old one away first.
    if (sb.exists && !sb.is_dir && a != b) ::unlink(vfs::real(b).c_str());
    if (::rename(vfs::real(a).c_str(), vfs::real(b).c_str()) != 0) m3ApiReturn(wasi_errno(errno));
    m3ApiReturn(E_OK);
}
WASI_FN(path_link) {
    m3ApiReturnType(uint32_t);
    for (int i = 0; i < 7; i++) _sp++;
    m3ApiReturn(E_NOTSUP);
}
WASI_FN(path_symlink) {
    m3ApiReturnType(uint32_t);
    for (int i = 0; i < 5; i++) _sp++;
    m3ApiReturn(E_NOTSUP);
}
WASI_FN(path_readlink) {
    m3ApiReturnType(uint32_t);
    m3ApiGetArg(uint32_t, dirfd);
    m3ApiGetArg(uint32_t, path_p);
    m3ApiGetArg(uint32_t, path_len);
    m3ApiGetArg(uint32_t, buf);
    m3ApiGetArg(uint32_t, len);
    m3ApiGetArg(uint32_t, out);
    SELF; MEM;
    (void)buf; (void)len; (void)out;
    CHECK_RANGE(path_p, path_len);
    std::string vp;
    uint16_t e = w.resolve(dirfd, guest_str(mem, path_p, path_len), vp);
    if (e) m3ApiReturn(e);
    // The SD card has no links.
    m3ApiReturn(vfs::exists(vp) ? (uint16_t)E_INVAL : missing(vp));
}

// ── poll_oneoff: clocks to sleep on, and fds to wait for ──

WASI_FN(poll_oneoff) {
    m3ApiReturnType(uint32_t);
    m3ApiGetArg(uint32_t, in);
    m3ApiGetArg(uint32_t, outp);
    m3ApiGetArg(uint32_t, nsubs);
    m3ApiGetArg(uint32_t, nevents_p);
    SELF; MEM;
    if (nsubs == 0) m3ApiReturn(E_INVAL);
    CHECK_RANGE(in, 48ull * nsubs);
    CHECK_RANGE(outp, 32ull * nsubs);
    CHECK_RANGE(nevents_p, 4);
    struct Sub {
        uint64_t user;
        uint8_t type;
        uint32_t fd;
        int64_t deadline;   // monotonic ns, clocks only
    };
    std::vector<Sub> subs(nsubs);
    for (uint32_t i = 0; i < nsubs; i++) {
        const uint8_t* p = mem + in + 48 * i;
        Sub& s = subs[i];
        s.user = get64(p);
        s.type = p[8];
        s.fd = get32(p + 16);
        s.deadline = 0;
        if (s.type == 0) {
            uint32_t id = get32(p + 16);
            uint64_t timeout = get64(p + 24);
            uint16_t flags = 0;
            memcpy(&flags, p + 40, 2);
            int64_t now_mono = now_ns(true);
            if (flags & 1) {   // an absolute time on that clock
                int64_t now_c = now_ns(id != 0);
                s.deadline = now_mono + ((int64_t)timeout - now_c);
            } else {
                s.deadline = now_mono + (int64_t)timeout;
            }
        }
    }
    auto fd_ready = [&](const Sub& s, uint16_t& err, uint64_t& nbytes, int wait_ms) {
        err = 0;
        nbytes = 0;
        Fd* f = w.fd(s.fd);
        if (!f) { err = E_BADF; return true; }
        if (s.type == 2) return true;   // writes don't wait here
        switch (f->kind) {
            case Fd::Stdin: {
                if (w.in_ready()) {
                    nbytes = w.c.has_in && w.c.in ? w.c.in->size() - std::min(w.c.in->size(), w.in_pos) : w.typed.size();
                    return true;
                }
                // Typing at the terminal: a line is read when the guest reads.
                return true;
            }
            case Fd::Stream: return f->stream->wait_readable(wait_ms);
            case Fd::File: {
                long pos = ftell(f->f);
                struct stat hs;
                if (fstat(fileno(f->f), &hs) == 0 && hs.st_size > pos) nbytes = (uint64_t)(hs.st_size - pos);
                return true;
            }
            default: return true;
        }
    };
    uint32_t nev = 0;
    uint8_t* ev = mem + outp;
    auto emit = [&](const Sub& s, uint16_t err, uint64_t nbytes) {
        uint8_t* p = ev + 32 * nev++;
        memset(p, 0, 32);
        put64(p, s.user);
        put16(p + 8, err);
        p[10] = s.type;
        put64(p + 16, nbytes);
    };
    bool any_fd = false;
    int64_t first_deadline = INT64_MAX;
    for (auto& s : subs) {
        if (s.type == 0) first_deadline = std::min(first_deadline, s.deadline);
        else any_fd = true;
    }
    while (true) {
        // fds first: any that is ready ends the wait.
        for (auto& s : subs) {
            if (s.type == 0) continue;
            uint16_t err;
            uint64_t nbytes;
            if (fd_ready(s, err, nbytes, 0)) emit(s, err, nbytes);
        }
        int64_t now = now_ns(true);
        for (auto& s : subs)
            if (s.type == 0 && now >= s.deadline) emit(s, 0, 0);
        if (nev) break;
        if (w.stopping()) {
            put32(mem + nevents_p, 0);
            m3ApiTrap(kStopped);
        }
        int64_t left_ms = first_deadline == INT64_MAX ? 50 : std::max<int64_t>(0, (first_deadline - now + 999999) / 1000000);
        int slice = (int)std::min<int64_t>(left_ms, 50);
        std::shared_ptr<WasiStream> st;
        if (any_fd) {
            for (auto& s : subs) {
                if (s.type != 1) continue;
                Fd* f = w.fd(s.fd);
                if (f && f->kind == Fd::Stream) {
                    st = f->stream;
                    break;
                }
            }
        }
        Unlocked u(w);
        if (st) st->wait_readable(slice);
        else if (slice > 0) std::this_thread::sleep_for(std::chrono::milliseconds(slice));
    }
    put32(mem + nevents_p, nev);
    m3ApiReturn(E_OK);
}

// ── sockets: those a device made ──

WASI_FN(sock_recv) {
    m3ApiReturnType(uint32_t);
    m3ApiGetArg(uint32_t, n);
    m3ApiGetArg(uint32_t, iovs);
    m3ApiGetArg(uint32_t, count);
    m3ApiGetArg(uint32_t, riflags);
    m3ApiGetArg(uint32_t, out_len);
    m3ApiGetArg(uint32_t, out_flags);
    SELF; MEM;
    (void)riflags;
    std::shared_ptr<Fd> keep = w.fd_ref(n);   // a stream waits without the lock
    Fd* f = keep.get();
    if (!f) m3ApiReturn(E_BADF);
    if (f->kind != Fd::Stream) m3ApiReturn(E_NOTSOCK);
    CHECK_RANGE(out_len, 4);
    CHECK_RANGE(out_flags, 2);
    uint32_t total = 0;
    uint16_t e = do_read(w, *f, mem, msize, iovs, count, -1, total);
    put32(mem + out_len, total);
    put16(mem + out_flags, 0);
    m3ApiReturn(e);
}
WASI_FN(sock_send) {
    m3ApiReturnType(uint32_t);
    m3ApiGetArg(uint32_t, n);
    m3ApiGetArg(uint32_t, iovs);
    m3ApiGetArg(uint32_t, count);
    m3ApiGetArg(uint32_t, siflags);
    m3ApiGetArg(uint32_t, out_len);
    SELF; MEM;
    (void)siflags;
    std::shared_ptr<Fd> keep = w.fd_ref(n);   // a stream waits without the lock
    Fd* f = keep.get();
    if (!f) m3ApiReturn(E_BADF);
    if (f->kind != Fd::Stream) m3ApiReturn(E_NOTSOCK);
    CHECK_RANGE(out_len, 4);
    uint32_t total = 0;
    uint16_t e = do_write(w, *f, mem, msize, iovs, count, -1, total);
    put32(mem + out_len, total);
    m3ApiReturn(e);
}
WASI_FN(sock_shutdown) {
    m3ApiReturnType(uint32_t);
    m3ApiGetArg(uint32_t, n);
    m3ApiGetArg(uint32_t, how);
    SELF;
    Fd* f = w.fd(n);
    if (!f) m3ApiReturn(E_BADF);
    if (f->kind != Fd::Stream) m3ApiReturn(E_NOTSOCK);
    f->stream->shutdown((int)how);
    m3ApiReturn(E_OK);
}
WASI_FN(sock_accept) {
    m3ApiReturnType(uint32_t);
    m3ApiGetArg(uint32_t, n);
    m3ApiGetArg(uint32_t, flags);
    m3ApiGetArg(uint32_t, out);
    SELF;
    (void)flags; (void)out;
    Fd* f = w.fd(n);
    if (!f) m3ApiReturn(E_BADF);
    m3ApiReturn(f->kind == Fd::Stream ? E_NOTSUP : E_NOTSOCK);
}

// ── threads (wasi-threads) ──

void run_thread(Wasi& w, int tid, uint32_t arg);

// thread-spawn: a new thread runs wasi_thread_start(tid, arg) in an instance
// of its own. The new thread's id, or a negative errno.
m3ApiRawFunction(wasi_thread_spawn) {
    m3ApiReturnType(int32_t);
    m3ApiGetArg(uint32_t, arg);
    Wasi& w = *(Wasi*)_ctx->userdata;
    if (!w.memory || w.ending) m3ApiReturn(-(int32_t)E_AGAIN);
    int tid = w.next_tid.fetch_add(1);
    if (tid <= 0 || tid > 0x1FFFFFFF) m3ApiReturn(-(int32_t)E_AGAIN);
    {
        std::lock_guard<std::mutex> l(w.m);
        w.threads++;
    }
    Wasi* wp = &w;
    if (!platform::try_spawn_thread([wp, tid, arg] { run_thread(*wp, tid, arg); }, w.o.thread_native_stack)) {
        std::lock_guard<std::mutex> l(w.m);
        w.threads--;
        w.cv.notify_all();
        m3ApiReturn(-(int32_t)E_AGAIN);
    }
    m3ApiReturn(tid);
}

// Grows of shared memories and their slots (m3_SharedMemoryLock).
std::mutex g_shared_m;
void shared_lock(bool lock) {
    if (lock) g_shared_m.lock();
    else g_shared_m.unlock();
}

// memory.atomic.wait and notify: who waits on which cell, first come first
// woken (a multimap keeps equal keys in the order they went in).
struct Waiter {
    std::condition_variable cv;
    bool woken = false;
};
std::mutex g_wait_m;
std::multimap<uint8_t*, Waiter*> g_waiters;

M3Result atomic_wait(IM3Runtime, uint8_t* cell, uint32_t log2w, uint64_t expected, int64_t timeout_ns, uint32_t* out) {
    using namespace std::chrono;
    std::unique_lock<std::mutex> l(g_wait_m);
    uint64_t now = log2w == 3 ? __atomic_load_n((uint64_t*)cell, __ATOMIC_SEQ_CST)
                              : __atomic_load_n((uint32_t*)cell, __ATOMIC_SEQ_CST);
    if (now != expected) {
        *out = 1;
        return m3Err_none;
    }
    Waiter me;
    auto it = g_waiters.emplace(cell, &me);
    auto deadline = steady_clock::now() + nanoseconds(timeout_ns < 0 ? 0 : timeout_ns);
    M3Result r = m3Err_none;
    *out = 0;
    while (!me.woken) {
        // Woken now and then to see whether the threads must stop.
        if (wasi_should_stop()) {
            r = kStopped;
            break;
        }
        auto t = steady_clock::now();
        if (timeout_ns >= 0 && t >= deadline) {
            *out = 2;
            break;
        }
        auto until = t + milliseconds(50);
        if (timeout_ns >= 0) until = std::min(until, deadline);
        me.cv.wait_until(l, until);
    }
    if (!me.woken) g_waiters.erase(it);   // a notify takes out those it wakes
    return r;
}

uint32_t atomic_notify(IM3Runtime, uint8_t* cell, uint32_t count) {
    std::lock_guard<std::mutex> l(g_wait_m);
    uint32_t n = 0;
    auto range = g_waiters.equal_range(cell);
    for (auto it = range.first; it != range.second && n < count; n++) {
        it->second->woken = true;
        it->second->cv.notify_one();
        it = g_waiters.erase(it);
    }
    return n;
}

struct Import {
    const char* name;
    const char* sig;
    M3RawCall fn;
};

const Import kImports[] = {
    {"args_get", "i(ii)", wasi_args_get},
    {"args_sizes_get", "i(ii)", wasi_args_sizes_get},
    {"environ_get", "i(ii)", wasi_environ_get},
    {"environ_sizes_get", "i(ii)", wasi_environ_sizes_get},
    {"clock_res_get", "i(ii)", wasi_clock_res_get},
    {"clock_time_get", "i(iIi)", wasi_clock_time_get},
    {"fd_advise", "i(iIIi)", wasi_fd_advise},
    {"fd_allocate", "i(iII)", wasi_fd_allocate},
    {"fd_close", "i(i)", wasi_fd_close},
    {"fd_datasync", "i(i)", wasi_fd_sync},
    {"fd_fdstat_get", "i(ii)", wasi_fd_fdstat_get},
    {"fd_fdstat_set_flags", "i(ii)", wasi_fd_fdstat_set_flags},
    {"fd_fdstat_set_rights", "i(iII)", wasi_fd_fdstat_set_rights},
    {"fd_filestat_get", "i(ii)", wasi_fd_filestat_get},
    {"fd_filestat_set_size", "i(iI)", wasi_fd_filestat_set_size},
    {"fd_filestat_set_times", "i(iIIi)", wasi_fd_filestat_set_times},
    {"fd_pread", "i(iiiIi)", wasi_fd_pread},
    {"fd_prestat_get", "i(ii)", wasi_fd_prestat_get},
    {"fd_prestat_dir_name", "i(iii)", wasi_fd_prestat_dir_name},
    {"fd_pwrite", "i(iiiIi)", wasi_fd_pwrite},
    {"fd_read", "i(iiii)", wasi_fd_read},
    {"fd_readdir", "i(iiiIi)", wasi_fd_readdir},
    {"fd_renumber", "i(ii)", wasi_fd_renumber},
    {"fd_seek", "i(iIii)", wasi_fd_seek},
    {"fd_sync", "i(i)", wasi_fd_sync},
    {"fd_tell", "i(ii)", wasi_fd_tell},
    {"fd_write", "i(iiii)", wasi_fd_write},
    {"path_create_directory", "i(iii)", wasi_path_create_directory},
    {"path_filestat_get", "i(iiiii)", wasi_path_filestat_get},
    {"path_filestat_set_times", "i(iiiiIIi)", wasi_path_filestat_set_times},
    {"path_link", "i(iiiiiii)", wasi_path_link},
    {"path_open", "i(iiiiiIIii)", wasi_path_open},
    {"path_readlink", "i(iiiiii)", wasi_path_readlink},
    {"path_remove_directory", "i(iii)", wasi_path_remove_directory},
    {"path_rename", "i(iiiiii)", wasi_path_rename},
    {"path_symlink", "i(iiiii)", wasi_path_symlink},
    {"path_unlink_file", "i(iii)", wasi_path_unlink_file},
    {"poll_oneoff", "i(iiii)", wasi_poll_oneoff},
    {"proc_exit", "v(i)", wasi_proc_exit},
    {"proc_raise", "i(i)", wasi_proc_raise},
    {"random_get", "i(ii)", wasi_random_get},
    {"sched_yield", "i()", wasi_sched_yield},
    {"sock_accept", "i(iii)", wasi_sock_accept},
    {"sock_recv", "i(iiiiii)", wasi_sock_recv},
    {"sock_send", "i(iiiii)", wasi_sock_send},
    {"sock_shutdown", "i(ii)", wasi_sock_shutdown},
};

// What a module imports from the host: wasi_snapshot_preview1, and wasi's
// thread-spawn. An import nothing here has fails when it is called.
M3Result link_imports(IM3Module mod, Wasi& w) {
    for (const Import& im : kImports) {
        M3Result r = m3_LinkRawFunctionEx(mod, "wasi_snapshot_preview1", im.name, im.sig, im.fn, &w);
        if (r && r != m3Err_functionLookupFailed) return r;
    }
    M3Result r = m3_LinkRawFunctionEx(mod, "wasi", "thread-spawn", "i(i)", wasi_thread_spawn, &w);
    if (r && r != m3Err_functionLookupFailed) return r;
    return m3Err_none;
}

// The trap a run ended with, and wasm3's word on it.
std::string trap_text(IM3Runtime rt, M3Result r) {
    std::string trap = r;
    M3ErrorInfo info;
    m3_GetErrorInfo(rt, &info);
    if (info.message && *info.message && trap.find(info.message) == std::string::npos) trap += std::string(": ") + info.message;
    return trap;
}

bool is_stop(M3Result r) { return r && strncmp(r, kStopped, strlen(kStopped)) == 0; }

// A thread: the module again in a runtime of its own, its memory the main
// instance's, running wasi_thread_start(tid, arg).
void run_thread(Wasi& w, int tid, uint32_t arg) {
    t_cmd = &w.c;
    t_wasi = &w;
    std::string trap;
    {
        IM3Environment env = m3_NewEnvironment();
        IM3Runtime rt = env ? m3_NewRuntime(env, (uint32_t)w.o.thread_stack_bytes, &w) : nullptr;
        IM3Module mod = nullptr;
        M3Result r = rt ? m3_ParseModule(env, &mod, (const uint8_t*)w.wasm->data(), (uint32_t)w.wasm->size()) : "out of memory";
        if (!r && !(mod->numMemories > 0 && mod->memories[0]->imported && mod->memories[0]->isShared))
            r = "a thread's module has no shared memory to import";
        if (!r) {
            mod->memories[0]->shareSource = w.memory;
            r = m3_LoadModule(rt, mod);
        } else if (mod) {
            m3_FreeModule(mod);
        }
        if (!r) r = link_imports(mod, w);
        IM3Function start = nullptr;
        if (!r) r = m3_FindFunction(&start, rt, "wasi_thread_start");
        if (!r) {
            char probe = 0;
            size_t have = w.o.thread_native_stack;
            rt->stackLimit = &probe - (have - std::min<size_t>(have / 2, 256u << 10));
            r = m3_CallV(start, (int32_t)tid, (int32_t)arg);
        }
        if (r && r != kExit && !is_stop(r) && !w.ending) trap = trap_text(rt, r);
        if (rt) m3_FreeRuntime(rt);
        if (env) m3_FreeEnvironment(env);
    }
    t_cmd = nullptr;
    t_wasi = nullptr;
    std::lock_guard<std::mutex> l(w.m);
    if (!trap.empty()) {
        if (w.thread_trap.empty()) w.thread_trap = trap;
        w.ending = true;
    }
    w.threads--;
    w.cv.notify_all();
}

}  // namespace

int wasi_add_stream(Wasi& w, std::shared_ptr<WasiStream> s) {
    std::lock_guard<std::mutex> l(w.big);
    auto f = std::make_unique<Fd>();
    f->kind = Fd::Stream;
    f->stream = std::move(s);
    f->can_read = f->can_write = true;
    return (int)w.add(std::move(f));
}

std::shared_ptr<WasiStream> wasi_stream(Wasi& w, int n) {
    std::lock_guard<std::mutex> l(w.big);
    Fd* f = w.fd((uint32_t)n);
    return f && f->kind == Fd::Stream ? f->stream : nullptr;
}

Cmd& wasi_cmd(Wasi& w) { return w.c; }

std::string& wasi_term_tail(Wasi& w) { return w.term_tail; }

void wasi_on_shell(Wasi& w, const std::function<void()>& fn) {
    std::lock_guard<std::mutex> one(w.shell_m);
    std::unique_lock<std::mutex> l(w.m);
    w.task = &fn;
    w.task_done = false;
    w.task_error = nullptr;
    w.cv.notify_all();
    w.cv.wait(l, [&] { return w.task_done; });
    w.task = nullptr;
    if (w.task_error) {
        std::exception_ptr e = w.task_error;
        w.task_error = nullptr;
        std::rethrow_exception(e);
    }
}

bool wasi_should_stop() { return (t_cmd && !t_cmd->alive()) || (t_wasi && t_wasi->ending); }

int run_wasi(Cmd& c, const std::string& wasm, const WasiOptions& o, std::string* err) {
    Wasi w(c, o);
    w.tty = c.sh->opt.tty;
    w.in_tty = w.tty && !c.has_in;
    w.out_tty = w.tty && c.tty;
    w.err_tty = w.tty != nullptr;
    for (int i = 0; i < 3; i++) {
        auto f = std::make_unique<Fd>();
        f->kind = i == 0 ? Fd::Stdin : i == 1 ? Fd::Stdout : Fd::Stderr;
        f->can_read = i == 0;
        f->can_write = i != 0;
        w.fds[(uint32_t)i] = std::move(f);
    }
    std::vector<std::pair<std::string, std::string>> pre = o.preopens;
    if (pre.empty()) pre.push_back({"/", "/"});
    for (auto& p : pre) {
        auto f = std::make_unique<Fd>();
        f->kind = Fd::Dir;
        f->preopen = p.first;
        f->vpath = p.second;
        w.add(std::move(f));
    }

    std::string trap;
    bool started = false;
    std::thread::id caller = std::this_thread::get_id();
    w.wasm = &wasm;
    m3_SharedMemoryLock = shared_lock;
    m3_AtomicWaitHook = atomic_wait;
    m3_AtomicNotifyHook = atomic_notify;
    auto body = [&] {
        t_cmd = &c;
        t_wasi = &w;
        IM3Environment env = m3_NewEnvironment();
        IM3Runtime rt = env ? m3_NewRuntime(env, (uint32_t)o.stack_bytes, &w) : nullptr;
        if (rt) rt->sharedMemoryCapacity = o.shared_memory;
        IM3Module mod = nullptr;
        M3Result r = rt ? m3_ParseModule(env, &mod, (const uint8_t*)wasm.data(), (uint32_t)wasm.size()) : "out of memory";
        if (!r) r = m3_LoadModule(rt, mod);
        else if (mod) m3_FreeModule(mod);
        if (!r) r = link_imports(mod, w);
        // A shared memory: threads may come (thread-spawn).
        if (!r && mod->numMemories > 0 && mod->memories[0]->isShared && mod->memories[0]->capacity)
            w.memory = mod->memories[0];
        if (!r && o.c_stack && mod->numGlobals > 0) {
            M3Global& sp = mod->globals[0];
            if (!sp.imported && sp.isMutable && sp.type == c_m3Type_i32 && (uint32_t)sp.i32Value > o.c_stack)
                sp.i32Value = (int32_t)(o.c_stack & ~15u);
        }
        IM3Function start = nullptr;
        if (!r) r = m3_FindFunction(&start, rt, "_start");
        if (!r) {
            // How deep the module may go on this thread's stack (a small
            // one when no thread could be made and this is the caller's).
            char probe = 0;
            size_t have = std::this_thread::get_id() == caller ? (256u << 10) : o.native_stack;
            rt->stackLimit = &probe - (have - std::min<size_t>(have / 2, 256u << 10));
            started = true;
            r = m3_CallV(start);
        }
        // The other threads stop with this one, and go before the memory.
        w.ending = true;
        {
            std::unique_lock<std::mutex> l(w.m);
            w.cv.wait(l, [&] { return w.threads == 0; });
        }
        if (r == kExit || (w.exited && (!r || is_stop(r)))) r = nullptr;
        else if (is_stop(r) && !w.thread_trap.empty()) trap = w.thread_trap;
        else if (r) trap = trap_text(rt, r);
        else if (!w.thread_trap.empty()) trap = w.thread_trap;
        if (rt) m3_FreeRuntime(rt);
        if (env) m3_FreeEnvironment(env);
        t_cmd = nullptr;
        t_wasi = nullptr;
        std::lock_guard<std::mutex> l(w.m);
        w.done = true;
        w.cv.notify_all();
    };
    platform::spawn_thread(body, o.native_stack);
    {
        // Wait, running what the module asks to run here.
        std::unique_lock<std::mutex> l(w.m);
        while (true) {
            w.cv.wait(l, [&] { return w.done || (w.task && !w.task_done); });
            if (w.task && !w.task_done) {
                const std::function<void()>* fn = w.task;
                l.unlock();
                std::exception_ptr e;
                try {
                    (*fn)();
                } catch (...) {
                    e = std::current_exception();
                }
                l.lock();
                w.task_error = e;
                w.task_done = true;
                w.cv.notify_all();
                continue;
            }
            if (w.done) break;
        }
    }
    w.fds.clear();
    if (w.pending) std::rethrow_exception(w.pending);
    if (!trap.empty()) {
        if (trap.compare(0, strlen(kStopped), kStopped) == 0) return 130;
        if (err) *err = trap;
        return started ? 134 : 1;
    }
    return w.exit_code;
}

int c_wasi(Cmd& c) {
    WasiOptions o;
    std::vector<std::pair<std::string, std::string>> extra_env;
    size_t i = 1;
    for (; i < c.args.size(); i++) {
        const std::string& a = c.args[i];
        auto value = [&](const std::string& name, std::string& out) {
            if (a.compare(0, name.size() + 1, name + "=") == 0) {
                out = a.substr(name.size() + 1);
                return true;
            }
            if (a == name && i + 1 < c.args.size()) {
                out = c.args[++i];
                return true;
            }
            return false;
        };
        std::string v;
        if (a == "--") {
            i++;
            break;
        } else if (value("--dir", v)) {
            size_t sep = v.find("::");
            std::string host = sep == std::string::npos ? v : v.substr(0, sep);
            std::string guest = sep == std::string::npos ? v : v.substr(sep + 2);
            std::string vp = c.path(host);
            if (!vfs::is_dir(vp)) return c.fail(host + ": No such directory");
            o.preopens.push_back({guest, vp});
        } else if (value("--env", v)) {
            size_t eq = v.find('=');
            if (eq == std::string::npos || eq == 0) return c.fail("--env wants NAME=VALUE");
            extra_env.push_back({v.substr(0, eq), v.substr(eq + 1)});
        } else if (a == "-h" || a == "--help") {
            c.out += "usage: wasi [--dir DIR[::GUEST]]... [--env NAME=VALUE]... FILE.wasm [ARGS...]\n"
                     "Runs a WebAssembly program built for WASI (preview 1). It sees the SD card\n"
                     "as / unless --dir gives the directories it may open.\n";
            return 0;
        } else if (a.size() > 1 && a[0] == '-') {
            return c.fail("unknown option " + a + "\nusage: wasi [--dir DIR[::GUEST]]... [--env NAME=VALUE]... FILE.wasm [ARGS...]", 2);
        } else {
            break;
        }
    }
    if (i >= c.args.size()) return c.fail("usage: wasi [--dir DIR[::GUEST]]... [--env NAME=VALUE]... FILE.wasm [ARGS...]", 2);
    std::string file = c.args[i], wasm, why;
    if (!vfs::read_file(c.path(file), wasm, 256u << 20, &why)) return c.fail(file + ": " + why);
    if (wasm.size() < 8 || wasm.compare(0, 4, std::string("\0asm", 4)) != 0)
        return c.fail(file + ": not a WebAssembly module");
    o.args.assign(c.args.begin() + (long)i, c.args.end());
    std::map<std::string, std::string> env;
    for (auto& n : c.sh->exported)
        if (c.sh->vars.count(n)) env[n] = c.sh->vars[n];
    env["PWD"] = c.sh->cwd;
    for (auto& kv : extra_env) env[kv.first] = kv.second;
    for (auto& kv : env) o.env.push_back(kv.first + "=" + kv.second);
    std::string err;
    int st = run_wasi(c, wasm, o, &err);
    if (!err.empty()) live_err(c, "wasi: " + file + ": " + err + "\n");
    return st;
}

}  // namespace oc::nxsh
