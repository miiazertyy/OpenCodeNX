// nxsh_tcc.cpp — the `tcc` command: TinyCC (src/third_party/tinycc) compiles
// C into the app's memory and runs it there (tcc -run), with a C library of
// the app's own: its headers are romfs/tcc/include (copied to
// /switch/OpenCodeNX/tcc/include, where -vv shows them), the plain functions
// are nxsh_tcc_libc.c's, and here is what goes through the shell: stdout and
// stderr are the command's, stdin its input, files are on the SD card
// relative to the shell's folder and asked for before writing, exit() ends
// the program and not the app, and what a program allocates and leaves is
// freed when it ends. On the Switch the memory comes from its JIT system
// calls (code memory, or the process's own memory permissions).
#ifndef _GNU_SOURCE
#define _GNU_SOURCE   // fopencookie() in newlib, memfd_create() on Linux
#endif
extern "C" {
#include "../third_party/tinycc/libtcc.h"
#include "../third_party/tinycc/ocnx_driver.h"
}

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <csetjmp>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <exception>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#ifdef __SWITCH__
#include <switch.h>
#else
#include <sys/mman.h>
#endif

#include "../platform/platform.hpp"
#include "nxsh.hpp"
#include "nxsh_cmd.hpp"
#include "util.hpp"
#include "vfs.hpp"
#include "zip.hpp"

using namespace oc;
using namespace oc::nxsh;

namespace {
struct Run;
}

extern "C" {
struct OcnxTccSym {
    const char* name;
    void* addr;
};
extern const OcnxTccSym ocnx_tcc_libc[];   // nxsh_tcc_libc.c
}

namespace {

// What one program may allocate: past this, malloc returns NULL.
constexpr size_t kMemoryCap = (size_t)256 << 20;

// ── The headers ──

const char* const kHeaders[] = {
    "assert.h", "ctype.h", "float.h", "inttypes.h", "iso646.h", "limits.h", "locale.h",
    "math.h", "setjmp.h", "stdalign.h", "stdarg.h", "stdbool.h", "stddef.h", "stdint.h",
    "stdio.h", "stdlib.h", "stdnoreturn.h", "string.h", "strings.h", "tccdefs.h", "time.h",
    "unistd.h", "sys/types.h",
};

std::string tcc_home() { return vfs::join(vfs::home(), "tcc"); }
std::string include_dir() { return vfs::join(tcc_home(), "include"); }

// errno.h, with this C library's own numbers.
std::string errno_header() {
    struct E {
        const char* n;
        int v;
    };
#define X(e) {#e, e},
    static const E list[] = {
        X(EPERM) X(ENOENT) X(ESRCH) X(EINTR) X(EIO) X(ENXIO) X(E2BIG) X(ENOEXEC)
        X(EBADF) X(ECHILD) X(EAGAIN) X(ENOMEM) X(EACCES) X(EFAULT) X(EBUSY) X(EEXIST)
        X(EXDEV) X(ENODEV) X(ENOTDIR) X(EISDIR) X(EINVAL) X(ENFILE) X(EMFILE) X(ENOTTY)
        X(ETXTBSY) X(EFBIG) X(ENOSPC) X(ESPIPE) X(EROFS) X(EMLINK) X(EPIPE) X(EDOM)
        X(ERANGE)
#ifdef EDEADLK
        X(EDEADLK)
#endif
#ifdef ENAMETOOLONG
        X(ENAMETOOLONG)
#endif
#ifdef ENOLCK
        X(ENOLCK)
#endif
#ifdef ENOSYS
        X(ENOSYS)
#endif
#ifdef ENOTEMPTY
        X(ENOTEMPTY)
#endif
#ifdef ELOOP
        X(ELOOP)
#endif
#ifdef EWOULDBLOCK
        X(EWOULDBLOCK)
#endif
#ifdef ENOMSG
        X(ENOMSG)
#endif
#ifdef EIDRM
        X(EIDRM)
#endif
#ifdef ENOSTR
        X(ENOSTR)
#endif
#ifdef ENODATA
        X(ENODATA)
#endif
#ifdef ETIME
        X(ETIME)
#endif
#ifdef ENOSR
        X(ENOSR)
#endif
#ifdef ENOLINK
        X(ENOLINK)
#endif
#ifdef EPROTO
        X(EPROTO)
#endif
#ifdef EMULTIHOP
        X(EMULTIHOP)
#endif
#ifdef EBADMSG
        X(EBADMSG)
#endif
#ifdef EOVERFLOW
        X(EOVERFLOW)
#endif
#ifdef EILSEQ
        X(EILSEQ)
#endif
#ifdef ENOTSOCK
        X(ENOTSOCK)
#endif
#ifdef EDESTADDRREQ
        X(EDESTADDRREQ)
#endif
#ifdef EMSGSIZE
        X(EMSGSIZE)
#endif
#ifdef EPROTOTYPE
        X(EPROTOTYPE)
#endif
#ifdef ENOPROTOOPT
        X(ENOPROTOOPT)
#endif
#ifdef EPROTONOSUPPORT
        X(EPROTONOSUPPORT)
#endif
#ifdef EOPNOTSUPP
        X(EOPNOTSUPP)
#endif
#ifdef ENOTSUP
        X(ENOTSUP)
#endif
#ifdef EAFNOSUPPORT
        X(EAFNOSUPPORT)
#endif
#ifdef EADDRINUSE
        X(EADDRINUSE)
#endif
#ifdef EADDRNOTAVAIL
        X(EADDRNOTAVAIL)
#endif
#ifdef ENETDOWN
        X(ENETDOWN)
#endif
#ifdef ENETUNREACH
        X(ENETUNREACH)
#endif
#ifdef ENETRESET
        X(ENETRESET)
#endif
#ifdef ECONNABORTED
        X(ECONNABORTED)
#endif
#ifdef ECONNRESET
        X(ECONNRESET)
#endif
#ifdef ENOBUFS
        X(ENOBUFS)
#endif
#ifdef EISCONN
        X(EISCONN)
#endif
#ifdef ENOTCONN
        X(ENOTCONN)
#endif
#ifdef ETIMEDOUT
        X(ETIMEDOUT)
#endif
#ifdef ECONNREFUSED
        X(ECONNREFUSED)
#endif
#ifdef EHOSTUNREACH
        X(EHOSTUNREACH)
#endif
#ifdef EALREADY
        X(EALREADY)
#endif
#ifdef EINPROGRESS
        X(EINPROGRESS)
#endif
#ifdef ECANCELED
        X(ECANCELED)
#endif
#ifdef EOWNERDEAD
        X(EOWNERDEAD)
#endif
#ifdef ENOTRECOVERABLE
        X(ENOTRECOVERABLE)
#endif
    };
#undef X
    std::string h =
        "/* errno.h: OpenCodeNX's C library for tcc (written by src/core/nxsh_tcc.cpp,\n"
        "   with the numbers of the app's own C library). */\n"
        "#ifndef _ERRNO_H\n#define _ERRNO_H\n"
        "int *__ocnx_errno(void);\n#define errno (*__ocnx_errno())\n";
    for (auto& e : list) h += std::string("#define ") + e.n + " " + std::to_string(e.v) + "\n";
    h += "#endif\n";
    return h;
}

// The headers in the data folder, rewritten when they changed (once a run of the app).
void sync_headers() {
    static std::mutex mu;
    static bool done = false;
    std::lock_guard<std::mutex> lock(mu);
    if (done) return;
    std::string dir = include_dir();
    vfs::mkdirs(vfs::join(dir, "sys"));
    auto put = [&](const std::string& name, const std::string& src) {
        std::string cur, dst = vfs::join(dir, name);
        if (vfs::read_file(dst, cur) && cur == src) return;
        vfs::write_file(dst, src);
    };
    for (const char* name : kHeaders) {
        std::string src;
        if (zip::read_bundled(std::string("romfs:/tcc/include/") + name, src)) put(name, src);
    }
    put("errno.h", errno_header());
    done = true;
}

// ── One run of the command ──

struct alignas(16) Block {
    Block* prev;
    Block* next;
    size_t size;
    void* raw;   // what malloc gave (an aligned block starts further on)
};

struct Stream {
    enum Kind { In, Out, Err, Null } kind;
    size_t pos = 0;
};

// A struct tm as the programs' time.h has it.
struct ProgTm {
    int tm_sec, tm_min, tm_hour, tm_mday, tm_mon, tm_year, tm_wday, tm_yday, tm_isdst;
    long gmtoff;
    const char* zone;
};

struct Run {
    Cmd* c = nullptr;
    // tcc itself: its exit() (out of memory) comes back here
    std::jmp_buf tcc_jb;
    bool in_tcc = false;
    // the program
    std::jmp_buf jb;
    bool running = false;
    int exit_code = 0;
    bool exiting = false;
    std::exception_ptr pending;          // a write the user refused, thrown again at the end
    std::string program;                 // argv[0], for assert()
    FILE* in = nullptr;
    FILE* out = nullptr;
    FILE* err = nullptr;
    std::vector<Stream*> streams;
    std::set<FILE*> files;
    std::map<FILE*, std::string> temps;  // tmpfile()'s files, removed when closed
    std::set<std::string> written;
    std::vector<std::string> remove_after;   // stdin as a file ("tcc -run -")
    Block blocks{&blocks, &blocks, 0, nullptr};
    size_t bytes = 0;
    std::vector<void (*)(void)> atexits;
    std::map<std::string, std::string> env;
    std::vector<std::string> env_strings;
    std::vector<char*> envp;
    std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
    std::unique_lock<std::mutex>* lock = nullptr;   // TinyCC's, let go while the program runs
    ProgTm tm_buf{};
    char time_text[32] = {0};
    std::string last_zone;
};

thread_local Run* g_run = nullptr;

// ── Streams: the command's stdin, stdout and stderr ──

ssize_t s_read(void* ck, char* buf, size_t n) {
    Stream* s = (Stream*)ck;
    if (s->kind != Stream::In) return 0;
    Cmd* c = g_run->c;
    if (!c->in || !c->has_in) return 0;
    const std::string& src = *c->in;
    if (s->pos >= src.size()) return 0;
    size_t k = std::min(n, src.size() - s->pos);
    memcpy(buf, src.data() + s->pos, k);
    s->pos += k;
    return (ssize_t)k;
}

ssize_t s_write(void* ck, const char* buf, size_t n) {
    Stream* s = (Stream*)ck;
    Cmd* c = g_run->c;
    if (s->kind == Stream::Out) {
        live_out(*c).append(buf, n);
        c->flush();
    } else if (s->kind == Stream::Err) {
        live_err(*c, std::string(buf, n));
    }
    return (ssize_t)n;
}

int s_close(void*) { return 0; }

FILE* open_stream(Stream::Kind kind, const char* mode) {
    Stream* s = new Stream{kind, 0};
    g_run->streams.push_back(s);
    cookie_io_functions_t io{};
    io.read = s_read;
    io.write = s_write;
    io.seek = nullptr;
    io.close = s_close;
    return fopencookie(s, mode, io);
}

// The program stops here: exit(), abort(), the command was stopped, or a
// write was refused. Only from this file's own functions, never from inside
// the C library's.
[[noreturn]] void stop(int code) {
    Run* r = g_run;
    r->exit_code = code;
    std::longjmp(r->jb, 1);
}

// Stopped (the user, a timeout): the program ends at its next call here.
inline void check() {
    Run* r = g_run;
    if (r->pending || !r->c->alive()) stop(130);
}

// before_write, with a refusal kept for later: the program stops.
bool may_write(const std::string& vp) {
    Run* r = g_run;
    try {
        r->c->before_write(vp);
    } catch (const Denied&) {
        r->pending = std::current_exception();
        errno = EACCES;
        return false;
    } catch (...) {
        r->pending = std::current_exception();
        errno = EACCES;
        return false;
    }
    std::string why;
    if (!vfs::writable(vp, &why)) {
        errno = EACCES;
        return false;
    }
    return true;
}

bool writing_mode(const char* mode) { return mode[0] == 'w' || mode[0] == 'a' || strchr(mode, '+'); }

// ── Memory ──

void link_block(Run* r, Block* b) {
    b->next = r->blocks.next;
    b->prev = &r->blocks;
    r->blocks.next->prev = b;
    r->blocks.next = b;
}
void unlink_block(Block* b) {
    b->prev->next = b->next;
    b->next->prev = b->prev;
}

void* p_malloc_aligned(size_t n, size_t align) {
    Run* r = g_run;
    if (n > kMemoryCap || r->bytes + n > kMemoryCap) {
        errno = ENOMEM;
        return nullptr;
    }
    if (align < alignof(Block)) align = alignof(Block);
    size_t extra = align > alignof(Block) ? align : 0;
    void* raw = ::malloc(sizeof(Block) + extra + (n ? n : 1));
    if (!raw) {
        errno = ENOMEM;
        return nullptr;
    }
    uintptr_t p = (uintptr_t)raw + sizeof(Block);
    p = (p + align - 1) & ~(uintptr_t)(align - 1);
    Block* b = (Block*)p - 1;
    b->raw = raw;
    b->size = n;
    link_block(r, b);
    r->bytes += n;
    return (void*)p;
}

void* p_malloc(size_t n) { return p_malloc_aligned(n, alignof(Block)); }

void p_free(void* p) {
    if (!p) return;
    Run* r = g_run;
    Block* b = (Block*)p - 1;
    unlink_block(b);
    r->bytes -= b->size;
    ::free(b->raw);
}

void* p_calloc(size_t n, size_t size) {
    if (size && n > (size_t)-1 / size) {
        errno = ENOMEM;
        return nullptr;
    }
    void* p = p_malloc(n * size);
    if (p) memset(p, 0, n * size);
    return p;
}

void* p_realloc(void* p, size_t n) {
    if (!p) return p_malloc(n);
    Run* r = g_run;
    Block* b = (Block*)p - 1;
    size_t old = b->size;
    if (n > old && (n - old > kMemoryCap || r->bytes + (n - old) > kMemoryCap)) {
        errno = ENOMEM;
        return nullptr;
    }
    if (b->raw != (void*)b) {   // an aligned block: a new one
        void* q = p_malloc(n);
        if (!q) return nullptr;
        memcpy(q, p, std::min(old, n));
        p_free(p);
        return q;
    }
    unlink_block(b);
    Block* nb = (Block*)::realloc(b, sizeof(Block) + (n ? n : 1));
    if (!nb) {
        link_block(r, b);
        errno = ENOMEM;
        return nullptr;
    }
    nb->raw = nb;
    nb->size = n;
    r->bytes = r->bytes - old + n;
    link_block(r, nb);
    return nb + 1;
}

void* p_reallocarray(void* p, size_t n, size_t size) {
    if (size && n > (size_t)-1 / size) {
        errno = ENOMEM;
        return nullptr;
    }
    return p_realloc(p, n * size);
}

void* p_aligned_alloc(size_t align, size_t n) {
    if (!align || (align & (align - 1)) || align > 4096) {
        errno = EINVAL;
        return nullptr;
    }
    return p_malloc_aligned(n, align);
}

int p_posix_memalign(void** out, size_t align, size_t n) {
    if (!align || (align & (align - 1)) || align % sizeof(void*) || align > 4096) return EINVAL;
    void* p = p_malloc_aligned(n, align);
    if (!p) return ENOMEM;
    *out = p;
    return 0;
}

void free_all_blocks(Run* r) {
    Block* b = r->blocks.next;
    while (b != &r->blocks) {
        Block* n = b->next;
        ::free(b->raw);
        b = n;
    }
    r->blocks.next = r->blocks.prev = &r->blocks;
    r->bytes = 0;
}

char* p_strdup(const char* s) {
    size_t n = strlen(s);
    char* d = (char*)p_malloc(n + 1);
    if (d) memcpy(d, s, n + 1);
    return d;
}

char* p_strndup(const char* s, size_t max) {
    size_t n = strnlen(s, max);
    char* d = (char*)p_malloc(n + 1);
    if (!d) return nullptr;
    memcpy(d, s, n);
    d[n] = 0;
    return d;
}

// ── stdio ──

FILE* p_fopen(const char* name, const char* mode) {
    check();
    Run* r = g_run;
    std::string n = name;
    bool writing = writing_mode(mode);
    if (n == "/dev/stdin") return r->in;
    if (n == "/dev/stdout") return r->out;
    if (n == "/dev/stderr") return r->err;
    if (n == "/dev/null") {
        FILE* f = open_stream(Stream::Null, writing ? "w" : "r");
        if (f) r->files.insert(f);
        return f;
    }
    std::string vp = r->c->path(n);
    if (writing) {
        if (!may_write(vp)) {
            if (r->pending) stop(1);
            return nullptr;
        }
        if (!vfs::is_dir(vfs::dirname(vp))) {
            errno = ENOENT;
            return nullptr;
        }
    }
    if (vfs::is_dir(vp)) {
        errno = EISDIR;
        return nullptr;
    }
    FILE* f = ::fopen(vfs::real(vp).c_str(), mode);
    if (f) {
        r->files.insert(f);
        if (writing) r->written.insert(vp);
    }
    return f;
}

int p_fclose(FILE* f) {
    Run* r = g_run;
    if (!f) return EOF;
    if (f == r->in || f == r->out || f == r->err) return fflush(f);
    std::string temp;
    auto t = r->temps.find(f);
    if (t != r->temps.end()) {
        temp = t->second;
        r->temps.erase(t);
    }
    r->files.erase(f);
    int rc = ::fclose(f);
    if (!temp.empty()) ::remove(temp.c_str());
    return rc;
}

FILE* p_freopen(const char* name, const char* mode, FILE* f) {
    Run* r = g_run;
    FILE* nf = p_fopen(name, mode);
    if (!nf) return nullptr;
    // The program keeps its pointer: stdout, reopened, is the new file.
    if (f == r->out) r->out = nf;
    else if (f == r->in) r->in = nf;
    else if (f == r->err) r->err = nf;
    else p_fclose(f);
    return nf;
}

FILE* p_tmpfile(void) {
    Run* r = g_run;
    std::string dir = r->c->sh->get("TMPDIR");
    if (dir.empty()) dir = "/tmp";
    dir = r->c->path(dir);
    if (!vfs::is_dir(dir)) vfs::mkdirs(dir);
    for (int i = 0; i < 100; i++) {
        unsigned char rnd[6];
        platform::random_bytes(rnd, sizeof rnd);
        std::string name = "tcc_";
        for (unsigned char b : rnd) name += "abcdefghijklmnopqrstuvwxyz0123456789"[b % 36];
        std::string vp = vfs::join(dir, name);
        if (vfs::exists(vp)) continue;
        std::string real = vfs::real(vp);
        FILE* f = ::fopen(real.c_str(), "w+b");
        if (!f) return nullptr;
        r->files.insert(f);
        r->temps[f] = real;
        return f;
    }
    errno = EEXIST;
    return nullptr;
}

int p_remove(const char* name) {
    check();
    Run* r = g_run;
    std::string vp = r->c->path(name);
    vfs::Stat st = vfs::stat(vp);
    if (!st.exists) {
        errno = ENOENT;
        return -1;
    }
    if (!may_write(vp)) {
        if (r->pending) stop(1);
        return -1;
    }
    std::string real = vfs::real(vp);
    int rc = st.is_dir ? ::rmdir(real.c_str()) : ::unlink(real.c_str());
    if (rc == 0) r->written.insert(vp);
    return rc;
}

int p_unlink(const char* name) {
    Run* r = g_run;
    if (vfs::is_dir(r->c->path(name))) {
        errno = EISDIR;
        return -1;
    }
    return p_remove(name);
}

int p_rmdir(const char* name) {
    Run* r = g_run;
    std::string vp = r->c->path(name);
    if (vfs::exists(vp) && !vfs::is_dir(vp)) {
        errno = ENOTDIR;
        return -1;
    }
    return p_remove(name);
}

int p_rename(const char* from, const char* to) {
    check();
    Run* r = g_run;
    std::string a = r->c->path(from), b = r->c->path(to);
    if (!vfs::exists(a)) {
        errno = ENOENT;
        return -1;
    }
    if (!may_write(a) || !may_write(b)) {
        if (r->pending) stop(1);
        return -1;
    }
    int rc = ::rename(vfs::real(a).c_str(), vfs::real(b).c_str());
    if (rc == 0) {
        r->written.insert(a);
        r->written.insert(b);
    }
    return rc;
}

void p_setbuf(FILE* f, char* buf) { setvbuf(f, buf, buf ? _IOFBF : _IONBF, 1024); }

int p_fflush(FILE* f) {
    Run* r = g_run;
    if (!f) {   // every stream the program writes to
        fflush(r->out);
        fflush(r->err);
        for (FILE* x : r->files) fflush(x);
        return 0;
    }
    return fflush(f);
}

int p_vfprintf(FILE* f, const char* fmt, va_list ap) {
    check();
    return vfprintf(f, fmt, ap);
}
int p_fprintf(FILE* f, const char* fmt, ...) {
    check();
    va_list ap;
    va_start(ap, fmt);
    int n = vfprintf(f, fmt, ap);
    va_end(ap);
    return n;
}
int p_vprintf(const char* fmt, va_list ap) {
    check();
    return vfprintf(g_run->out, fmt, ap);
}
int p_printf(const char* fmt, ...) {
    check();
    va_list ap;
    va_start(ap, fmt);
    int n = vfprintf(g_run->out, fmt, ap);
    va_end(ap);
    return n;
}
int p_vasprintf(char** out, const char* fmt, va_list ap) {
    va_list ap2;
    va_copy(ap2, ap);
    int n = vsnprintf(nullptr, 0, fmt, ap2);
    va_end(ap2);
    if (n < 0) return -1;
    char* s = (char*)p_malloc((size_t)n + 1);
    if (!s) return -1;
    vsnprintf(s, (size_t)n + 1, fmt, ap);
    *out = s;
    return n;
}
int p_asprintf(char** out, const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int n = p_vasprintf(out, fmt, ap);
    va_end(ap);
    return n;
}

ssize_t p_write(int fd, const void* buf, size_t n);

int p_dprintf(int fd, const char* fmt, ...) {
    check();
    va_list ap;
    va_start(ap, fmt);
    char* s = nullptr;
    int n = p_vasprintf(&s, fmt, ap);
    va_end(ap);
    if (n < 0) return -1;
    ssize_t w = p_write(fd, s, (size_t)n);
    p_free(s);
    return w < 0 ? -1 : n;
}

int p_vfscanf(FILE* f, const char* fmt, va_list ap) {
    check();
    return vfscanf(f, fmt, ap);
}
int p_fscanf(FILE* f, const char* fmt, ...) {
    check();
    va_list ap;
    va_start(ap, fmt);
    int n = vfscanf(f, fmt, ap);
    va_end(ap);
    return n;
}
int p_vscanf(const char* fmt, va_list ap) {
    check();
    return vfscanf(g_run->in, fmt, ap);
}
int p_scanf(const char* fmt, ...) {
    check();
    va_list ap;
    va_start(ap, fmt);
    int n = vfscanf(g_run->in, fmt, ap);
    va_end(ap);
    return n;
}

int p_fgetc(FILE* f) {
    check();
    return fgetc(f);
}
int p_getchar(void) {
    check();
    return fgetc(g_run->in);
}
char* p_fgets(char* s, int n, FILE* f) {
    check();
    return fgets(s, n, f);
}
int p_ungetc(int ch, FILE* f) { return ungetc(ch, f); }
int p_fputc(int ch, FILE* f) {
    check();
    return fputc(ch, f);
}
int p_putchar(int ch) {
    check();
    return fputc(ch, g_run->out);
}
int p_fputs(const char* s, FILE* f) {
    check();
    return fputs(s, f);
}
int p_puts(const char* s) {
    check();
    if (fputs(s, g_run->out) < 0) return EOF;
    return fputc('\n', g_run->out) == EOF ? EOF : 1;
}
size_t p_fread(void* p, size_t size, size_t n, FILE* f) {
    check();
    return fread(p, size, n, f);
}
size_t p_fwrite(const void* p, size_t size, size_t n, FILE* f) {
    check();
    return fwrite(p, size, n, f);
}

ssize_t p_getdelim(char** line, size_t* cap, int delim, FILE* f) {
    check();
    if (!line || !cap) {
        errno = EINVAL;
        return -1;
    }
    size_t len = 0;
    for (;;) {
        int ch = fgetc(f);
        if (ch == EOF) break;
        if (len + 2 > *cap || !*line) {
            size_t ncap = std::max<size_t>(*cap * 2, 128);
            while (ncap < len + 2) ncap *= 2;
            char* nl = (char*)p_realloc(*line, ncap);
            if (!nl) return -1;
            *line = nl;
            *cap = ncap;
        }
        (*line)[len++] = (char)ch;
        if (ch == delim) break;
    }
    if (len == 0) return -1;
    (*line)[len] = 0;
    return (ssize_t)len;
}
ssize_t p_getline(char** line, size_t* cap, FILE* f) { return p_getdelim(line, cap, '\n', f); }

int p_fgetpos(FILE* f, long* pos) {
    long p = ftell(f);
    if (p < 0) return -1;
    *pos = p;
    return 0;
}
int p_fsetpos(FILE* f, const long* pos) { return fseek(f, *pos, SEEK_SET); }

int p_fileno(FILE* f) {
    Run* r = g_run;
    if (f == r->in) return 0;
    if (f == r->out) return 1;
    if (f == r->err) return 2;
    if (r->files.count(f)) return fileno(f);
    errno = EBADF;
    return -1;
}

void p_perror(const char* s) {
    Run* r = g_run;
    int e = errno;
    fflush(r->out);
    if (s && *s) fprintf(r->err, "%s: %s\n", s, strerror(e));
    else fprintf(r->err, "%s\n", strerror(e));
}

// ── unistd.h ──

bool own_fd(int fd) {
    for (FILE* f : g_run->files)
        if (fileno(f) == fd) return true;
    return false;
}

ssize_t p_read(int fd, void* buf, size_t n) {
    check();
    Run* r = g_run;
    if (fd == 0) {
        // Past what stdin's FILE already holds, as read() below a FILE would be.
        return (ssize_t)fread(buf, 1, n, r->in);
    }
    if (fd > 2 && own_fd(fd)) return ::read(fd, buf, n);
    errno = EBADF;
    return -1;
}

ssize_t p_write(int fd, const void* buf, size_t n) {
    check();
    Run* r = g_run;
    if (fd == 1) {
        live_out(*r->c).append((const char*)buf, n);
        r->c->flush();
        return (ssize_t)n;
    }
    if (fd == 2) {
        live_err(*r->c, std::string((const char*)buf, n));
        return (ssize_t)n;
    }
    if (fd > 2 && own_fd(fd)) return ::write(fd, buf, n);
    errno = EBADF;
    return -1;
}

int p_isatty(int fd) {
    Run* r = g_run;
    if ((fd == 1 || fd == 2) && r->c->tty) return 1;
    errno = ENOTTY;
    return 0;
}

int p_access(const char* name, int mode) {
    Run* r = g_run;
    std::string vp = r->c->path(name);
    if (!vfs::exists(vp)) {
        errno = ENOENT;
        return -1;
    }
    if ((mode & 2) && !vfs::writable(vp)) {
        errno = EACCES;
        return -1;
    }
    return 0;
}

char* p_getcwd(char* buf, size_t size) {
    const std::string& cwd = g_run->c->sh->cwd;
    if (!buf) {
        if (size && size < cwd.size() + 1) {
            errno = ERANGE;
            return nullptr;
        }
        return p_strdup(cwd.c_str());
    }
    if (size < cwd.size() + 1) {
        errno = ERANGE;
        return nullptr;
    }
    memcpy(buf, cwd.c_str(), cwd.size() + 1);
    return buf;
}

// Sleeps in slices, so that stopping the command stops the program.
void sleep_for(std::chrono::nanoseconds d) {
    auto end = std::chrono::steady_clock::now() + d;
    for (;;) {
        check();
        auto now = std::chrono::steady_clock::now();
        if (now >= end) return;
        auto left = end - now;
        std::this_thread::sleep_for(std::min<std::chrono::nanoseconds>(left, std::chrono::milliseconds(50)));
    }
}
unsigned p_sleep(unsigned s) {
    sleep_for(std::chrono::seconds(s));
    return 0;
}
int p_usleep(long us) {
    sleep_for(std::chrono::microseconds(us));
    return 0;
}
struct ProgTimespec {
    long tv_sec;
    long tv_nsec;
};
int p_nanosleep(const ProgTimespec* req, ProgTimespec* rem) {
    if (!req || req->tv_nsec < 0 || req->tv_nsec > 999999999) {
        errno = EINVAL;
        return -1;
    }
    sleep_for(std::chrono::seconds(req->tv_sec) + std::chrono::nanoseconds(req->tv_nsec));
    if (rem) rem->tv_sec = rem->tv_nsec = 0;
    return 0;
}
int p_getpid(void) { return 1; }

// ── stdlib.h ──

void run_atexits(Run* r) {
    while (!r->atexits.empty()) {
        auto fn = r->atexits.back();
        r->atexits.pop_back();
        fn();
    }
}

[[noreturn]] void p_exit(int code) {
    Run* r = g_run;
    if (!r->exiting) {
        r->exiting = true;
        r->exit_code = code;
        run_atexits(r);
    }
    stop(code);
}
[[noreturn]] void p__Exit(int code) { stop(code); }
[[noreturn]] void p_abort(void) { stop(134); }   // as a shell reports SIGABRT

int p_atexit(void (*fn)(void)) {
    if (g_run->atexits.size() >= 1024) return -1;
    g_run->atexits.push_back(fn);
    return 0;
}

char* p_getenv(const char* name) {
    auto& env = g_run->env;
    auto it = env.find(name);
    return it == env.end() ? nullptr : it->second.data();
}
int p_setenv(const char* name, const char* value, int overwrite) {
    if (!name || !*name || strchr(name, '=')) {
        errno = EINVAL;
        return -1;
    }
    auto& env = g_run->env;
    if (!overwrite && env.count(name)) return 0;
    env[name] = value;
    return 0;
}
int p_unsetenv(const char* name) {
    if (!name || !*name || strchr(name, '=')) {
        errno = EINVAL;
        return -1;
    }
    g_run->env.erase(name);
    return 0;
}

int p_system(const char* cmd) {
    check();
    Run* r = g_run;
    if (!cmd) return 1;   // a shell is there
    // As with system(): what the program still holds in stdout's buffer can
    // come after the command's output.
    int status = 0;
    std::string out;
    try {
        status = r->c->sh->subshell(cmd, nullptr, false, out);
    } catch (...) {
        r->pending = std::current_exception();
        stop(1);
    }
    live_out(*r->c) += out;
    r->c->flush();
    return (status & 0xff) << 8;
}

void p_assert_fail(const char* expr, const char* file, int line, const char* func) {
    Run* r = g_run;
    fflush(r->out);
    fprintf(r->err, "%s: %s:%d: %s: Assertion `%s' failed.\n", r->program.c_str(), file, line, func, expr);
    fflush(r->err);
    stop(134);
}

int* p_errno(void) { return &errno; }

char* p_setlocale(int, const char* locale) {
    static char c_locale[] = "C";
    if (!locale || !*locale || !strcmp(locale, "C") || !strcmp(locale, "POSIX")) return c_locale;
    return nullptr;
}

int p_fpclassify(double x) {
    switch (std::fpclassify(x)) {
        case FP_NAN: return 0;
        case FP_INFINITE: return 1;
        case FP_ZERO: return 2;
        case FP_SUBNORMAL: return 3;
        default: return 4;
    }
}

// ── time.h, in the console's time zone ──

long p_time(long* t) {
    long now = (long)::time(nullptr);
    if (t) *t = now;
    return now;
}

long p_clock(void) {
    auto d = std::chrono::steady_clock::now() - g_run->start;
    return (long)std::chrono::duration_cast<std::chrono::microseconds>(d).count();
}

double p_difftime(long a, long b) { return (double)a - (double)b; }

ProgTm* fill_tm(long t, bool utc, ProgTm* out) {
    struct tm tm {};
    int offset = 0;
    broken_down(t, utc, tm, offset);
    out->tm_sec = tm.tm_sec;
    out->tm_min = tm.tm_min;
    out->tm_hour = tm.tm_hour;
    out->tm_mday = tm.tm_mday;
    out->tm_mon = tm.tm_mon;
    out->tm_year = tm.tm_year;
    out->tm_wday = tm.tm_wday;
    out->tm_yday = tm.tm_yday;
    out->tm_isdst = utc ? 0 : tm.tm_isdst;
    out->gmtoff = utc ? 0 : offset;
    out->zone = utc ? "UTC" : "";
    return out;
}

ProgTm* p_localtime_r(const long* t, ProgTm* out) { return fill_tm(*t, false, out); }
ProgTm* p_gmtime_r(const long* t, ProgTm* out) { return fill_tm(*t, true, out); }
ProgTm* p_localtime(const long* t) { return fill_tm(*t, false, &g_run->tm_buf); }
ProgTm* p_gmtime(const long* t) { return fill_tm(*t, true, &g_run->tm_buf); }

// Fields out of range carry over (Jan 32 is Feb 1), as mktime() does.
long tm_seconds(const ProgTm* tm) {
    long long mon = tm->tm_mon, year = tm->tm_year + 1900LL;
    year += mon / 12;
    mon %= 12;
    if (mon < 0) {
        mon += 12;
        year--;
    }
    return (long)utc_seconds(year, mon + 1, 1, 0, 0, 0) + (tm->tm_mday - 1) * 86400L +
           tm->tm_hour * 3600L + tm->tm_min * 60L + tm->tm_sec;
}

long p_timegm(ProgTm* tm) {
    long t = tm_seconds(tm);
    fill_tm(t, true, tm);
    return t;
}

long p_mktime(ProgTm* tm) {
    long wall = tm_seconds(tm);
    // The zone's offset at that moment (twice: near a change, the first guess may be off).
    struct tm b {};
    int off = 0;
    broken_down(wall, false, b, off);
    long t = wall - off;
    broken_down(t, false, b, off);
    t = wall - off;
    fill_tm(t, false, tm);
    return t;
}

size_t p_strftime(char* s, size_t n, const char* fmt, const ProgTm* tm) {
    ProgTm copy = *tm;
    long t = p_mktime(&copy);
    std::string out = format_date(fmt, t, 0, tm->zone && !strcmp(tm->zone, "UTC"));
    if (out.size() + 1 > n) return 0;
    memcpy(s, out.c_str(), out.size() + 1);
    return out.size();
}

char* p_asctime(const ProgTm* tm) {
    static const char* days[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
    static const char* months[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                   "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    char* buf = g_run->time_text;
    snprintf(buf, sizeof g_run->time_text, "%.3s %.3s%3d %.2d:%.2d:%.2d %d\n",
             days[((tm->tm_wday % 7) + 7) % 7], months[((tm->tm_mon % 12) + 12) % 12], tm->tm_mday,
             tm->tm_hour, tm->tm_min, tm->tm_sec, 1900 + tm->tm_year);
    return buf;
}
char* p_ctime(const long* t) {
    ProgTm tm;
    return p_asctime(fill_tm(*t, false, &tm));
}

int p_clock_gettime(int id, ProgTimespec* ts) {
    if (id == 1) {
        auto d = std::chrono::steady_clock::now().time_since_epoch();
        auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(d).count();
        ts->tv_sec = (long)(ns / 1000000000);
        ts->tv_nsec = (long)(ns % 1000000000);
        return 0;
    }
    if (id != 0) {
        errno = EINVAL;
        return -1;
    }
    auto d = std::chrono::system_clock::now().time_since_epoch();
    auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(d).count();
    ts->tv_sec = (long)(ns / 1000000000);
    ts->tv_nsec = (long)(ns % 1000000000);
    return 0;
}
int p_timespec_get(ProgTimespec* ts, int base) {
    if (base != 1) return 0;
    p_clock_gettime(0, ts);
    return base;
}

// ── The table ──

struct Sym {
    const char* name;
    void* addr;
};

#define P(name, fn) {name, (void*)(fn)},
const Sym kOwn[] = {
    // stdlib.h
    P("malloc", p_malloc) P("calloc", p_calloc) P("realloc", p_realloc) P("reallocarray", p_reallocarray)
    P("aligned_alloc", p_aligned_alloc) P("posix_memalign", p_posix_memalign) P("free", p_free)
    P("exit", p_exit) P("_Exit", p__Exit) P("_exit", p__Exit) P("abort", p_abort) P("atexit", p_atexit)
    P("getenv", p_getenv) P("setenv", p_setenv) P("unsetenv", p_unsetenv) P("system", p_system)
    // string.h
    P("strdup", p_strdup) P("strndup", p_strndup)
    // stdio.h
    P("fopen", p_fopen) P("freopen", p_freopen) P("fclose", p_fclose) P("fflush", p_fflush)
    P("tmpfile", p_tmpfile) P("remove", p_remove) P("rename", p_rename) P("setbuf", p_setbuf)
    P("printf", p_printf) P("fprintf", p_fprintf) P("vprintf", p_vprintf) P("vfprintf", p_vfprintf)
    P("asprintf", p_asprintf) P("vasprintf", p_vasprintf) P("dprintf", p_dprintf)
    P("scanf", p_scanf) P("fscanf", p_fscanf) P("vscanf", p_vscanf) P("vfscanf", p_vfscanf)
    P("fgetc", p_fgetc) P("getc", p_fgetc) P("getchar", p_getchar) P("fgets", p_fgets)
    P("ungetc", p_ungetc) P("fputc", p_fputc) P("putc", p_fputc) P("putchar", p_putchar)
    P("fputs", p_fputs) P("puts", p_puts) P("getline", p_getline) P("getdelim", p_getdelim)
    P("fread", p_fread) P("fwrite", p_fwrite) P("fgetpos", p_fgetpos) P("fsetpos", p_fsetpos)
    P("fileno", p_fileno) P("perror", p_perror)
    // unistd.h
    P("read", p_read) P("write", p_write) P("isatty", p_isatty) P("access", p_access)
    P("unlink", p_unlink) P("rmdir", p_rmdir) P("getcwd", p_getcwd) P("sleep", p_sleep)
    P("usleep", p_usleep) P("getpid", p_getpid)
    // time.h
    P("time", p_time) P("clock", p_clock) P("difftime", p_difftime) P("mktime", p_mktime)
    P("timegm", p_timegm) P("localtime", p_localtime) P("gmtime", p_gmtime)
    P("localtime_r", p_localtime_r) P("gmtime_r", p_gmtime_r) P("strftime", p_strftime)
    P("asctime", p_asctime) P("ctime", p_ctime) P("timespec_get", p_timespec_get)
    P("clock_gettime", p_clock_gettime) P("nanosleep", p_nanosleep)
    // the rest
    P("__ocnx_assert_fail", p_assert_fail) P("__ocnx_errno", p_errno) P("__ocnx_fpclassify", p_fpclassify)
    P("setlocale", p_setlocale)
};
#undef P

void add_symbols(void* opaque, TCCState* s) {
    Run* r = (Run*)opaque;
    for (const OcnxTccSym* p = ocnx_tcc_libc; p->name; p++) tcc_add_symbol(s, p->name, p->addr);
    for (const Sym& p : kOwn) tcc_add_symbol(s, p.name, p.addr);
    tcc_add_symbol(s, "stdin", &r->in);
    tcc_add_symbol(s, "stdout", &r->out);
    tcc_add_symbol(s, "stderr", &r->err);
#if defined(__GLIBC__)
    tcc_add_symbol(s, "setjmp", (void*)&_setjmp);
#else
    tcc_add_symbol(s, "setjmp", (void*)&setjmp);
#endif
    tcc_add_symbol(s, "longjmp", (void*)&longjmp);
}

// main() under a setjmp: exit() and the rest come back here. No C++ objects
// live in this frame.
int call_main(Run* r, int (*main_fn)(int, char**, char**), int argc, char** argv, char** envp) {
    if (setjmp(r->jb) != 0) return r->exit_code;
    int st = main_fn(argc, argv, envp);
    r->exiting = true;
    r->exit_code = st;
    run_atexits(r);
    return st;
}

int run_program(void* opaque, TCCState* s, int argc, char** argv) {
    Run* r = (Run*)opaque;
    if (tcc_relocate(s) < 0) return 1;
    void* main_sym = tcc_get_symbol(s, "main");
    if (!main_sym) {
        live_err(*r->c, "tcc: error: undefined symbol 'main'\n");
        return 1;
    }
    r->program = argc > 0 ? argv[0] : "a.out";
    for (auto& kv : r->env) r->env_strings.push_back(kv.first + "=" + kv.second);
    for (auto& e : r->env_strings) r->envp.push_back(e.data());
    r->envp.push_back(nullptr);
    r->running = true;
    if (r->lock) r->lock->unlock();   // other sessions can compile meanwhile
    int st = call_main(r, (int (*)(int, char**, char**))main_sym, argc, argv, r->envp.data());
    if (r->lock) r->lock->lock();
    r->running = false;
    fflush(r->out);
    fflush(r->err);
    return st;
}

void on_error(void* opaque, const char* msg) {
    Run* r = (Run*)opaque;
    live_err(*r->c, std::string(msg) + "\n");
}

int tcc_main_guarded(Run* r, int argc, char** argv, const OcnxTccHost* host) {
    // tcc's own exit() (memory full) comes back here; no C++ objects live in this frame.
    r->in_tcc = true;
    int st;
    if (setjmp(r->tcc_jb) != 0) st = r->exit_code;
    else st = ocnx_tcc_main(argc, argv, host);
    r->in_tcc = false;
    return st;
}

std::mutex g_tcc_mutex;   // TinyCC compiles one program at a time

}  // namespace

// ── What TinyCC calls (ocnx_tcc.h) ──

extern "C" {

void ocnx_tcc_exit(int code) {
    Run* r = g_run;
    if (!r || !r->in_tcc) std::abort();
    r->exit_code = code ? code : 1;
    std::longjmp(r->tcc_jb, 1);
}

int ocnx_tcc_printf(const char* fmt, ...) {
    Run* r = g_run;
    va_list ap;
    va_start(ap, fmt);
    int n = r ? vfprintf(r->out, fmt, ap) : 0;
    va_end(ap);
    return n;
}

int ocnx_tcc_open(const char* name, int flags, ...) {
    Run* r = g_run;
    int mode = 0;
    if (flags & O_CREAT) {
        va_list ap;
        va_start(ap, flags);
        mode = va_arg(ap, int);
        va_end(ap);
    }
    if (!strcmp(name, "-")) {
        // stdin, as a file tcc can read
        std::string dir = vfs::join(tcc_home(), "tmp");
        vfs::mkdirs(dir);
        unsigned char rnd[6];
        platform::random_bytes(rnd, sizeof rnd);
        std::string n = "stdin_";
        for (unsigned char b : rnd) n += "abcdefghijklmnopqrstuvwxyz0123456789"[b % 36];
        std::string vp = vfs::join(dir, n + ".c");
        std::string data = (r->c->in && r->c->has_in) ? *r->c->in : std::string();
        if (!vfs::write_file(vp, data)) return -1;
        r->remove_after.push_back(vp);
        return ::open(vfs::real(vp).c_str(), O_RDONLY);
    }
    std::string vp = r->c->path(name);
    if (flags & (O_WRONLY | O_RDWR)) {
        if (!may_write(vp)) return -1;
        r->written.insert(vp);
    }
    return ::open(vfs::real(vp).c_str(), flags, mode);
}

FILE* ocnx_tcc_fopen(const char* name, const char* mode) {
    Run* r = g_run;
    std::string vp = r->c->path(name);
    if (writing_mode(mode)) {
        if (!may_write(vp)) return nullptr;
        r->written.insert(vp);
    }
    return ::fopen(vfs::real(vp).c_str(), mode);
}

char* ocnx_tcc_realpath(const char* name) {
    Run* r = g_run;
    std::string vp = r->c->path(name);
    if (!vfs::exists(vp)) return nullptr;
    return ::strdup(vp.c_str());
}

int ocnx_tcc_unlink(const char* name) {
    Run* r = g_run;
    std::string vp = r->c->path(name);
    if (!vfs::exists(vp)) {
        errno = ENOENT;
        return -1;
    }
    if (!may_write(vp)) return -1;
    return ::unlink(vfs::real(vp).c_str());
}

// ── Run memory ──

namespace {
thread_local std::string g_mem_error;

struct RunMem {
    size_t size = 0;
    void* mem = nullptr;   // where the code runs
#ifdef __SWITCH__
    int type = 0;          // 1 code memory, 2 process memory permissions
    void* src = nullptr;
    Handle h = INVALID_HANDLE;
    VirtmemReservation* rv = nullptr;
    bool mapped = false;
    struct Prot {
        uintptr_t addr;
        size_t len;
        int mode;
    };
    std::vector<Prot> prots;
#endif
};
}  // namespace

const char* ocnx_runmem_error(void) { return g_mem_error.c_str(); }

#ifdef __SWITCH__

int ocnx_runmem_alloc(unsigned size, void** mem, long* write_diff, void** handle) {
    RunMem* m = new RunMem;
    m->size = ((size_t)size + 0xFFF) & ~(size_t)0xFFF;
    m->src = aligned_alloc(0x1000, m->size);
    if (!m->src) {
        delete m;
        g_mem_error = "could not allocate memory";
        return -1;
    }
    memset(m->src, 0, m->size);
    ::Result rc;
    if (envIsSyscallHinted(0x4B) && envIsSyscallHinted(0x4C)) {
        // Code memory: executable at mem, writable right after it (the data lives there).
        m->type = 1;
        rc = svcCreateCodeMemory(&m->h, m->src, m->size);
        if (R_SUCCEEDED(rc)) {
            virtmemLock();
            void* base = virtmemFindCodeMemory(m->size * 2, 0x1000);
            rc = svcControlCodeMemory(m->h, CodeMapOperation_MapOwner, (char*)base + m->size, m->size, Perm_Rw);
            if (R_SUCCEEDED(rc)) {
                rc = svcControlCodeMemory(m->h, CodeMapOperation_MapSlave, base, m->size, Perm_Rx);
                if (R_FAILED(rc))
                    svcControlCodeMemory(m->h, CodeMapOperation_UnmapOwner, (char*)base + m->size, m->size, 0);
            }
            virtmemUnlock();
            if (R_SUCCEEDED(rc)) m->mem = base;
            else svcCloseHandle(m->h);
        }
        if (R_FAILED(rc)) {
            free(m->src);
            delete m;
            g_mem_error = "could not map code memory (error " + std::to_string(R_DESCRIPTION(rc)) + ")";
            return -1;
        }
        *mem = m->mem;
        *write_diff = 0;
        *handle = m;
        return (int)m->size;
    }
    if (envIsSyscallHinted(0x73) && envIsSyscallHinted(0x77) && envIsSyscallHinted(0x78) &&
        envGetOwnProcessHandle() != INVALID_HANDLE) {
        // The process's own memory: written at src, mapped at mem once loaded.
        m->type = 2;
        virtmemLock();
        m->mem = virtmemFindCodeMemory(m->size, 0x1000);
        m->rv = virtmemAddReservation(m->mem, m->size);
        virtmemUnlock();
        if (!m->rv) {
            free(m->src);
            delete m;
            g_mem_error = "could not reserve code memory";
            return -1;
        }
        *mem = m->mem;
        *write_diff = (long)((uintptr_t)m->src - (uintptr_t)m->mem);
        *handle = m;
        return 0;
    }
    free(m->src);
    delete m;
    g_mem_error = "the console gives this app no JIT access, so programs can't run here (-c and -E still work)";
    return -1;
}

int ocnx_runmem_protect(void* handle, void* addr, unsigned long length, int mode) {
    RunMem* m = (RunMem*)handle;
    if (m && m->type == 2) m->prots.push_back({(uintptr_t)addr, (size_t)length, mode});
    return 0;
}

int ocnx_runmem_ready(void* handle) {
    RunMem* m = (RunMem*)handle;
    if (m->type == 1) {
        armDCacheFlush((char*)m->mem + m->size, m->size);
        armICacheInvalidate(m->mem, m->size);
        return 0;
    }
    armDCacheFlush(m->src, m->size);
    Handle self = envGetOwnProcessHandle();
    ::Result rc = svcMapProcessCodeMemory(self, (u64)m->mem, (u64)m->src, m->size);
    if (R_FAILED(rc)) {
        g_mem_error = "could not map the program (error " + std::to_string(R_DESCRIPTION(rc)) + ")";
        return -1;
    }
    m->mapped = true;
    // Code rx, read-only data r, then the data rw (TinyCC lays them out in that order).
    uintptr_t base = (uintptr_t)m->mem, rw_start = base;
    for (auto& p : m->prots) {
        Permission perm = p.mode == 0 ? Perm_Rx : Perm_R;
        rc = svcSetProcessMemoryPermission(self, p.addr, p.len, perm);
        if (R_FAILED(rc)) break;
        rw_start = std::max(rw_start, p.addr + p.len);
    }
    if (R_SUCCEEDED(rc) && rw_start < base + m->size)
        rc = svcSetProcessMemoryPermission(self, rw_start, base + m->size - rw_start, Perm_Rw);
    if (R_FAILED(rc)) {
        g_mem_error = "could not set the program's memory permissions (error " + std::to_string(R_DESCRIPTION(rc)) + ")";
        return -1;
    }
    armICacheInvalidate(m->mem, m->size);
    return 0;
}

void ocnx_runmem_free(void* handle) {
    RunMem* m = (RunMem*)handle;
    if (!m) return;
    if (m->type == 1) {
        svcControlCodeMemory(m->h, CodeMapOperation_UnmapOwner, (char*)m->mem + m->size, m->size, 0);
        svcControlCodeMemory(m->h, CodeMapOperation_UnmapSlave, m->mem, m->size, 0);
        svcCloseHandle(m->h);
    } else if (m->type == 2) {
        Handle self = envGetOwnProcessHandle();
        if (m->mapped) {
            // Code and read-only data, then the data: each part unmapped on its own.
            uintptr_t base = (uintptr_t)m->mem, rw_start = base;
            for (auto& p : m->prots) rw_start = std::max(rw_start, p.addr + p.len);
            uintptr_t src = (uintptr_t)m->src;
            if (rw_start < base + m->size)
                svcUnmapProcessCodeMemory(self, rw_start, src + (rw_start - base), base + m->size - rw_start);
            if (rw_start > base) svcUnmapProcessCodeMemory(self, base, src, rw_start - base);
        }
        virtmemLock();
        virtmemRemoveReservation(m->rv);
        virtmemUnlock();
    }
    free(m->src);
    delete m;
}

#else  // the host: the code's pages mapped twice, as on the Switch's code memory

int ocnx_runmem_alloc(unsigned size, void** mem, long* write_diff, void** handle) {
    RunMem* m = new RunMem;
    m->size = size;
    int fd = memfd_create("tcc", MFD_CLOEXEC);
    if (fd < 0 || ftruncate(fd, (off_t)size) != 0) {
        if (fd >= 0) close(fd);
        delete m;
        g_mem_error = std::string("could not map memory: ") + strerror(errno);
        return -1;
    }
    void* base = mmap(nullptr, (size_t)size * 2, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    void* rx = base == MAP_FAILED ? MAP_FAILED
                                  : mmap(base, size, PROT_READ | PROT_EXEC, MAP_SHARED | MAP_FIXED, fd, 0);
    void* rw = rx == MAP_FAILED ? MAP_FAILED
                                : mmap((char*)base + size, size, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, fd, 0);
    close(fd);
    if (rw == MAP_FAILED) {
        if (base != MAP_FAILED) munmap(base, (size_t)size * 2);
        delete m;
        g_mem_error = std::string("could not map memory: ") + strerror(errno);
        return -1;
    }
    m->mem = base;
    *mem = base;
    *write_diff = 0;
    *handle = m;
    return (int)size;
}

int ocnx_runmem_protect(void* handle, void* addr, unsigned long length, int mode) {
    // Read-only data in the writable view: made read-only there.
    if (mode == 1 && mprotect(addr, length, PROT_READ) != 0) {
        g_mem_error = std::string("mprotect: ") + strerror(errno);
        return -1;
    }
    return 0;
}

int ocnx_runmem_ready(void*) { return 0; }

void ocnx_runmem_free(void* handle) {
    RunMem* m = (RunMem*)handle;
    if (!m) return;
    munmap(m->mem, m->size * 2);
    delete m;
}

#endif

}  // extern "C"

// ── The command ──

namespace oc::nxsh {

int c_tcc(Cmd& c) {
    sync_headers();
    Run* outer = g_run;
    Run run;
    run.c = &c;
    g_run = &run;
    run.in = open_stream(Stream::In, "r");
    run.out = open_stream(Stream::Out, "w");
    run.err = open_stream(Stream::Err, "w");
    int st = 1;
    if (run.in && run.out && run.err) {
        // As a real process: line by line on the terminal, in blocks into a pipe.
        setvbuf(run.out, nullptr, c.tty ? _IOLBF : _IOFBF, 4096);
        setvbuf(run.err, nullptr, _IONBF, 0);
        for (auto& name : c.sh->exported)
            if (c.sh->isset(name)) run.env[name] = c.sh->get(name);

        std::vector<std::vector<char>> argbuf;
        std::vector<char*> argv;
        for (auto& a : c.args) {
            argbuf.emplace_back(a.begin(), a.end());
            argbuf.back().push_back('\0');
        }
        for (auto& b : argbuf) argv.push_back(b.data());
        argv.push_back(nullptr);

        std::string lib = tcc_home(), inc = include_dir();
        static const char* const defines[] = {
            "__OPENCODENX__", "1",
#ifdef __SWITCH__
            "__SWITCH__", "1",
#endif
            nullptr,
        };
        OcnxTccHost host{};
        host.opaque = &run;
        host.error = on_error;
        host.add_symbols = add_symbols;
        host.run = run_program;
        host.out = run.out;
        host.lib_dir = lib.c_str();
        host.include_dir = inc.c_str();
        host.defines = defines;
        std::unique_lock<std::mutex> lock(g_tcc_mutex);
        run.lock = &lock;
        st = tcc_main_guarded(&run, (int)argv.size() - 1, argv.data(), &host);
        run.lock = nullptr;
    } else {
        c.fail("can't open its streams", 1);
    }

    // What the program left: open files, its memory, stdin's copy.
    for (FILE* f : {run.out, run.err})
        if (f) fflush(f);
    for (FILE* f : run.files) ::fclose(f);
    for (auto& t : run.temps) ::remove(t.second.c_str());
    for (FILE* f : {run.in, run.out, run.err})
        if (f) ::fclose(f);
    for (auto* s : run.streams) delete s;
    free_all_blocks(&run);
    for (auto& vp : run.remove_after) vfs::remove_file(vp);
    g_run = outer;
    for (auto& vp : run.written) vfs::written(vp);
    if (run.pending) std::rethrow_exception(run.pending);
    return st & 0xff;
}

}  // namespace oc::nxsh
