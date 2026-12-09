// nxsh_js.cpp — `node` and `qjs`: JavaScript on QuickJS (src/third_party/quickjs),
// run inside the app. The Node-like library (process, console, fs, path,
// require, timers, fetch, child_process...) is JavaScript in romfs/js/node/,
// built on the few native functions here:
//
//  - stdout and stderr are the command's (in order with each other, as
//    Node's synchronous writes are), stdin is the command's input;
//  - files go through the SD card's paths and the shell's write checks;
//  - child_process runs commands in nxsh, fetch uses the app's HTTP client;
//  - a run's memory is tracked and capped, a script that never ends stops
//    at the shell's time limit (uncatchable), and process.exit returns to
//    the shell.
//
// The state is per thread: two sessions can run JavaScript at the same time,
// and a script can run node again through child_process.
#include <climits>   // LLONG_MAX (devkitA64's <limits.h> hides it from C++)
extern "C" {
#include "../third_party/quickjs/quickjs.h"
}

#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstring>
#include <exception>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "../platform/platform.hpp"
#include "http.hpp"
#include "nxsh.hpp"
#include "nxsh_cmd.hpp"
#include "util.hpp"
#include "vfs.hpp"
#include "zip.hpp"

#include <curl/curl.h>
#include <zlib.h>
#ifdef OC_HAVE_OPENSSL
#include <openssl/err.h>
#include <openssl/pem.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>
#endif
#ifdef OC_HAVE_ZSTD
#include <zstd.h>
#include <zstd_errors.h>
#endif

using namespace oc;
using namespace oc::nxsh;

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

namespace {

// What one run may allocate.
constexpr size_t kMemoryCap = (size_t)256 << 20;
constexpr const char* kQuickJsVersion = "2026-06-04";

struct alignas(16) Block {
    Block* prev;
    Block* next;
    size_t size;
};

struct Rejection {
    JSValue promise;
    JSValue reason;
};

// A stream behind node:zlib: zlib's deflate and inflate in Node's seven
// modes, and zstd. The steps are Node's (src/node_zlib.cc).
enum ZMode { Z_NONE_, Z_DEFLATE_, Z_INFLATE_, Z_GZIP_, Z_GUNZIP_, Z_DEFLATERAW_, Z_INFLATERAW_, Z_UNZIP_,
             Z_BROTLI_DECODE_, Z_BROTLI_ENCODE_, Z_ZSTD_COMPRESS_, Z_ZSTD_DECOMPRESS_ };
struct ZBox {
    int mode = Z_NONE_;
    bool ready = false;                    // deflateInit2 / inflateInit2 done (on the first use, as Node)
    int level = 0, window_bits = 0, mem_level = 0, strategy = 0;
    std::string dict;
    z_stream strm{};
    int err = Z_OK;
    int flush = Z_NO_FLUSH;
    int gzip_id_bytes = 0;                 // UNZIP: how much of the gzip magic was seen
#ifdef OC_HAVE_ZSTD
    ZSTD_CCtx* cctx = nullptr;
    ZSTD_DCtx* dctx = nullptr;
#endif
    bool deflating() const { return mode == Z_DEFLATE_ || mode == Z_GZIP_ || mode == Z_DEFLATERAW_; }
    void end() {
        if (ready) {
            if (deflating()) deflateEnd(&strm);
            else inflateEnd(&strm);
            ready = false;
        }
#ifdef OC_HAVE_ZSTD
        if (cctx) ZSTD_freeCCtx(cctx);
        if (dctx) ZSTD_freeDCtx(dctx);
        cctx = nullptr;
        dctx = nullptr;
#endif
    }
    ~ZBox() { end(); }
};

struct NetSock;

struct JsRun {
    Cmd* c = nullptr;
    JSRuntime* rt = nullptr;
    JSContext* ctx = nullptr;
    Block blocks{&blocks, &blocks, 0};
    size_t bytes = 0;
    std::string cwd;                       // process.cwd()
    bool exiting = false;                  // process.exit() was called
    int exit_code = 0;
    bool interrupted = false;              // cancelled, out of time, or a write refused
    std::exception_ptr pending;            // Denied and the like, thrown again at the end
    std::map<int, FILE*> fds;              // fs.openSync
    int next_fd = 3;
    std::set<std::string> written;
    std::vector<Rejection> rejections;     // promises rejected with no handler yet
    std::map<int, std::unique_ptr<ZBox>> zs;   // node:zlib streams
    bool vm_deadline_on = false;           // a vm run with a timeout is under way
    std::chrono::steady_clock::time_point vm_deadline;
    bool vm_timed_out = false;
    int next_z = 1;
    std::map<int, std::unique_ptr<NetSock>> socks;   // node:net sockets
    int next_sock = 1;
};

thread_local JsRun* g_run = nullptr;

// ── Memory: every block on a list, so all of it goes at the end ──

void link_block(JsRun* r, Block* b) {
    b->next = r->blocks.next;
    b->prev = &r->blocks;
    r->blocks.next->prev = b;
    r->blocks.next = b;
}
void unlink_block(Block* b) {
    b->prev->next = b->next;
    b->next->prev = b->prev;
}

void* m_malloc(JSMallocState* s, size_t n) {
    JsRun* r = (JsRun*)s->opaque;
    if (n == 0) n = 1;
    if (r->bytes + n > kMemoryCap || s->malloc_size + n > s->malloc_limit) return nullptr;
    Block* b = (Block*)::malloc(sizeof(Block) + n);
    if (!b) return nullptr;
    b->size = n;
    link_block(r, b);
    r->bytes += n;
    s->malloc_count++;
    s->malloc_size += n + sizeof(Block);
    return b + 1;
}

void m_free(JSMallocState* s, void* p) {
    if (!p) return;
    JsRun* r = (JsRun*)s->opaque;
    Block* b = (Block*)p - 1;
    unlink_block(b);
    r->bytes -= b->size;
    s->malloc_count--;
    s->malloc_size -= b->size + sizeof(Block);
    ::free(b);
}

void* m_realloc(JSMallocState* s, void* p, size_t n) {
    if (!p) return n ? m_malloc(s, n) : nullptr;
    if (n == 0) {
        m_free(s, p);
        return nullptr;
    }
    JsRun* r = (JsRun*)s->opaque;
    Block* b = (Block*)p - 1;
    size_t old = b->size;
    if (n > old && (r->bytes + (n - old) > kMemoryCap || s->malloc_size + (n - old) > s->malloc_limit)) return nullptr;
    unlink_block(b);
    Block* nb = (Block*)::realloc(b, sizeof(Block) + n);
    if (!nb) {
        link_block(r, b);
        return nullptr;
    }
    nb->size = n;
    link_block(r, nb);
    r->bytes = r->bytes - old + n;
    s->malloc_size = s->malloc_size - old + n;
    return nb + 1;
}

size_t m_usable(const void* p) { return p ? ((const Block*)p - 1)->size : 0; }

const JSMallocFunctions kMallocFuncs = {m_malloc, m_free, m_realloc, m_usable};

void free_all_blocks(JsRun* r) {
    Block* b = r->blocks.next;
    while (b != &r->blocks) {
        Block* n = b->next;
        ::free(b);
        b = n;
    }
    r->blocks.next = r->blocks.prev = &r->blocks;
    r->bytes = 0;
}

// ── Values ──

std::string to_str(JSContext* ctx, JSValueConst v) {
    size_t n = 0;
    const char* s = JS_ToCStringLen(ctx, &n, v);
    if (!s) return {};
    std::string r(s, n);
    JS_FreeCString(ctx, s);
    return r;
}

// Bytes of a string (UTF-8), an ArrayBuffer or a typed array / DataView.
bool to_bytes(JSContext* ctx, JSValueConst v, std::string& out) {
    if (JS_IsString(v)) {
        out = to_str(ctx, v);
        return true;
    }
    size_t n = 0;
    uint8_t* p = JS_GetArrayBuffer(ctx, &n, v);
    if (p) {
        out.assign((const char*)p, n);
        return true;
    }
    JS_FreeValue(ctx, JS_GetException(ctx));   // not an ArrayBuffer: try a view
    size_t off = 0, len = 0, el = 0;
    JSValue buf = JS_GetTypedArrayBuffer(ctx, v, &off, &len, &el);
    if (JS_IsException(buf)) {
        JS_FreeValue(ctx, JS_GetException(ctx));
        JSValue b2 = JS_GetPropertyStr(ctx, v, "buffer");   // DataView
        if (JS_IsObject(b2)) {
            JSValue o = JS_GetPropertyStr(ctx, v, "byteOffset"), l = JS_GetPropertyStr(ctx, v, "byteLength");
            int64_t oo = 0, ll = 0;
            JS_ToInt64(ctx, &oo, o);
            JS_ToInt64(ctx, &ll, l);
            JS_FreeValue(ctx, o);
            JS_FreeValue(ctx, l);
            p = JS_GetArrayBuffer(ctx, &n, b2);
            JS_FreeValue(ctx, b2);
            if (p && oo >= 0 && ll >= 0 && (size_t)(oo + ll) <= n) {
                out.assign((const char*)p + oo, (size_t)ll);
                return true;
            }
            JS_FreeValue(ctx, JS_GetException(ctx));
            return false;
        }
        JS_FreeValue(ctx, b2);
        return false;
    }
    p = JS_GetArrayBuffer(ctx, &n, buf);
    JS_FreeValue(ctx, buf);
    if (!p || off + len > n) return false;
    out.assign((const char*)p + off, len);
    return true;
}

JSValue new_ab(JSContext* ctx, const std::string& s) {
    return JS_NewArrayBufferCopy(ctx, (const uint8_t*)s.data(), s.size());
}

int64_t arg_int(JSContext* ctx, int argc, JSValueConst* argv, int i, int64_t def) {
    if (i >= argc || JS_IsUndefined(argv[i]) || JS_IsNull(argv[i])) return def;
    int64_t v = def;
    if (JS_ToInt64(ctx, &v, argv[i]) < 0) {
        JS_FreeValue(ctx, JS_GetException(ctx));
        return def;
    }
    return v;
}

bool arg_bool(JSContext* ctx, int argc, JSValueConst* argv, int i) {
    return i < argc && JS_ToBool(ctx, argv[i]) > 0;
}

std::string arg_str(JSContext* ctx, int argc, JSValueConst* argv, int i) {
    return i < argc ? to_str(ctx, argv[i]) : std::string();
}

void set_str(JSContext* ctx, JSValueConst o, const char* k, const std::string& v) {
    JS_SetPropertyStr(ctx, o, k, JS_NewStringLen(ctx, v.data(), v.size()));
}
void set_num(JSContext* ctx, JSValueConst o, const char* k, double v) { JS_SetPropertyStr(ctx, o, k, JS_NewFloat64(ctx, v)); }
void set_bool(JSContext* ctx, JSValueConst o, const char* k, bool v) { JS_SetPropertyStr(ctx, o, k, JS_NewBool(ctx, v)); }

// ── System errors, as libuv names them (the library turns them into Errors) ──

struct UvErr {
    int sys;
    const char* code;
    int uv;   // Linux's number, as Node reports it
    const char* desc;
};
const UvErr kUvErrs[] = {
    {ENOENT, "ENOENT", -2, "no such file or directory"},
    {EEXIST, "EEXIST", -17, "file already exists"},
    {ENOTDIR, "ENOTDIR", -20, "not a directory"},
    {EISDIR, "EISDIR", -21, "illegal operation on a directory"},
    {ENOTEMPTY, "ENOTEMPTY", -39, "directory not empty"},
    {EACCES, "EACCES", -13, "permission denied"},
    {EPERM, "EPERM", -1, "operation not permitted"},
    {EINVAL, "EINVAL", -22, "invalid argument"},
    {EBADF, "EBADF", -9, "bad file descriptor"},
    {EXDEV, "EXDEV", -18, "cross-device link not permitted"},
    {ENOSPC, "ENOSPC", -28, "no space left on device"},
    {EROFS, "EROFS", -30, "read-only file system"},
    {EMFILE, "EMFILE", -24, "too many open files"},
    {ENOSYS, "ENOSYS", -38, "function not implemented"},
    {EBUSY, "EBUSY", -16, "resource busy or locked"},
    {EIO, "EIO", -5, "i/o error"},
    {EPIPE, "EPIPE", -32, "broken pipe"},
    {EAGAIN, "EAGAIN", -11, "resource temporarily unavailable"},
    {EADDRINUSE, "EADDRINUSE", -98, "address already in use"},
    {EADDRNOTAVAIL, "EADDRNOTAVAIL", -99, "address not available"},
    {EAFNOSUPPORT, "EAFNOSUPPORT", -97, "address family not supported"},
    {EALREADY, "EALREADY", -114, "connection already in progress"},
    {ECONNABORTED, "ECONNABORTED", -103, "software caused connection abort"},
    {ECONNREFUSED, "ECONNREFUSED", -111, "connection refused"},
    {ECONNRESET, "ECONNRESET", -104, "connection reset by peer"},
    {EHOSTUNREACH, "EHOSTUNREACH", -113, "host is unreachable"},
    {EISCONN, "EISCONN", -106, "socket is already connected"},
    {EMSGSIZE, "EMSGSIZE", -90, "message too long"},
    {ENETDOWN, "ENETDOWN", -100, "network is down"},
    {ENETUNREACH, "ENETUNREACH", -101, "network is unreachable"},
    {ENOBUFS, "ENOBUFS", -105, "no buffer space available"},
    {ENOTCONN, "ENOTCONN", -107, "socket is not connected"},
    {ENOTSOCK, "ENOTSOCK", -88, "socket operation on non-socket"},
    {ETIMEDOUT, "ETIMEDOUT", -110, "connection timed out"},
    {ENOMEM, "ENOMEM", -12, "not enough memory"},
};

// Throws {code, errno, syscall, path, dest, message} for the library to wrap.
JSValue throw_sys(JSContext* ctx, int err, const char* syscall, const std::string& path, const std::string& dest = "") {
    const UvErr* e = nullptr;
    for (auto& x : kUvErrs)
        if (x.sys == err) e = &x;
    UvErr unknown{err, "EIO", -5, "i/o error"};
    if (!e) e = &unknown;
    JSValue o = JS_NewObject(ctx);
    set_str(ctx, o, "code", e->code);
    set_num(ctx, o, "errno", e->uv);
    set_str(ctx, o, "syscall", syscall);
    std::string msg = std::string(e->code) + ": " + e->desc + ", " + syscall;
    if (!path.empty()) {
        set_str(ctx, o, "path", path);
        msg += " '" + path + "'";
    }
    if (!dest.empty()) {
        set_str(ctx, o, "dest", dest);
        msg += " -> '" + dest + "'";
    }
    set_str(ctx, o, "message", msg);
    set_bool(ctx, o, "__nxSysError", true);
    return JS_Throw(ctx, o);
}

// ── Paths and writes ──

std::string vpath(JsRun* r, const std::string& p) { return vfs::normalize(r->cwd, p); }

// The shell's write check. A refusal stops the script (the interrupt
// handler sees `pending`) after this call fails with EACCES.
bool may_write(JsRun* r, const std::string& vp) {
    try {
        r->c->before_write(vp);
    } catch (...) {
        r->pending = std::current_exception();
        errno = EACCES;
        return false;
    }
    std::string why;
    if (!vfs::writable(vp, &why)) {
        errno = EROFS;
        return false;
    }
    return true;
}

// ── Natives ──

#define NATIVE(name) JSValue name(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv)

NATIVE(n_write) {
    JsRun* r = g_run;
    int fd = (int)arg_int(ctx, argc, argv, 0, 1);
    std::string data;
    if (argc < 2 || !to_bytes(ctx, argv[1], data)) return JS_ThrowTypeError(ctx, "write: bad data");
    if (fd == 1) {
        live_out(*r->c).append(data);
        r->c->flush();
    } else if (fd == 2) {
        live_err(*r->c, data);
    } else {
        auto it = r->fds.find(fd);
        if (it == r->fds.end()) return throw_sys(ctx, EBADF, "write", "");
        fwrite(data.data(), 1, data.size(), it->second);
    }
    return JS_UNDEFINED;
}

NATIVE(n_stdin) {
    Cmd* c = g_run->c;
    if (!c->in || !c->has_in) return JS_NULL;
    return new_ab(ctx, *c->in);
}

NATIVE(n_isatty) {
    Cmd* c = g_run->c;
    int fd = (int)arg_int(ctx, argc, argv, 0, 1);
    bool t = fd == 0 ? (c->tty && !c->has_in) : (fd == 1 || fd == 2) ? c->tty : false;
    return JS_NewBool(ctx, t);
}

NATIVE(n_cwd) {
    return JS_NewString(ctx, g_run->cwd.c_str());
}

NATIVE(n_chdir) {
    JsRun* r = g_run;
    std::string p = arg_str(ctx, argc, argv, 0);
    std::string vp = vpath(r, p);
    vfs::Stat st = vfs::stat(vp);
    if (!st.exists) return throw_sys(ctx, ENOENT, "chdir", p);
    if (!st.is_dir) return throw_sys(ctx, ENOTDIR, "chdir", p);
    r->cwd = vp;
    return JS_UNDEFINED;
}

NATIVE(n_env) {
    Shell* sh = g_run->c->sh;
    JSValue o = JS_NewObject(ctx);
    for (auto& name : sh->exported)
        if (sh->isset(name)) set_str(ctx, o, name.c_str(), sh->get(name));
    return o;
}

NATIVE(n_read_file) {
    JsRun* r = g_run;
    std::string p = arg_str(ctx, argc, argv, 0);
    if (p == "/dev/stdin") return n_stdin(ctx, JS_UNDEFINED, 0, nullptr);
    std::string vp = vpath(r, p);
    vfs::Stat st = vfs::stat(vp);
    if (!st.exists) return throw_sys(ctx, ENOENT, "open", p);
    if (st.is_dir) return throw_sys(ctx, EISDIR, "read", "");
    std::string data, err;
    if (!vfs::read_file(vp, data, (size_t)-1, &err)) return throw_sys(ctx, EACCES, "open", p);
    return new_ab(ctx, data);
}

// writeFile(path, data, flag): flag "w", "a", "wx" or "ax".
NATIVE(n_write_file) {
    JsRun* r = g_run;
    std::string p = arg_str(ctx, argc, argv, 0);
    std::string data;
    if (argc < 2 || !to_bytes(ctx, argv[1], data)) return JS_ThrowTypeError(ctx, "writeFile: bad data");
    std::string flag = argc > 2 ? arg_str(ctx, argc, argv, 2) : "w";
    if (p == "/dev/stdout" || p == "/dev/stderr") {
        JSValueConst a[2] = {JS_NewInt32(ctx, p == "/dev/stdout" ? 1 : 2), argv[1]};
        return n_write(ctx, JS_UNDEFINED, 2, a);
    }
    if (p == "/dev/null") return JS_UNDEFINED;
    std::string vp = vpath(r, p);
    vfs::Stat st = vfs::stat(vp);
    if (st.is_dir) return throw_sys(ctx, EISDIR, "open", p);
    if (flag.find('x') != std::string::npos && st.exists) return throw_sys(ctx, EEXIST, "open", p);
    if (!vfs::is_dir(vfs::dirname(vp))) return throw_sys(ctx, ENOENT, "open", p);
    if (!may_write(r, vp)) return throw_sys(ctx, errno, "open", p);
    std::string err;
    if (!vfs::write_file(vp, data, flag[0] == 'a', &err)) return throw_sys(ctx, EACCES, "open", p);
    r->written.insert(vp);
    return JS_UNDEFINED;
}

JSValue stat_object(JSContext* ctx, const std::string& real, const vfs::Stat& st) {
    JSValue o = JS_NewObject(ctx);
    struct stat sb{};
    bool have = ::stat(real.c_str(), &sb) == 0;
    double mtime = (double)st.mtime * 1000.0;
    set_num(ctx, o, "dev", have ? (double)sb.st_dev : 0);
    set_num(ctx, o, "ino", have ? (double)sb.st_ino : 0);
    set_num(ctx, o, "mode", have ? (double)sb.st_mode : (st.is_dir ? 040755 : 0100644));
    set_num(ctx, o, "nlink", have ? (double)sb.st_nlink : 1);
    set_num(ctx, o, "uid", have ? (double)sb.st_uid : 0);
    set_num(ctx, o, "gid", have ? (double)sb.st_gid : 0);
    set_num(ctx, o, "size", (double)st.size);
    set_num(ctx, o, "blksize", 4096);
    set_num(ctx, o, "blocks", std::ceil((double)st.size / 512.0));
    set_num(ctx, o, "atimeMs", have ? (double)sb.st_atime * 1000.0 : mtime);
    set_num(ctx, o, "mtimeMs", mtime);
    set_num(ctx, o, "ctimeMs", have ? (double)sb.st_ctime * 1000.0 : mtime);
    set_num(ctx, o, "birthtimeMs", have ? (double)sb.st_ctime * 1000.0 : mtime);
    set_bool(ctx, o, "isDir", st.is_dir);
    set_bool(ctx, o, "isFile", !st.is_dir);
    return o;
}

NATIVE(n_stat) {
    JsRun* r = g_run;
    std::string p = arg_str(ctx, argc, argv, 0);
    std::string vp = vpath(r, p);
    vfs::Stat st = vfs::stat(vp);
    if (!st.exists) {
        if (arg_bool(ctx, argc, argv, 1)) return JS_UNDEFINED;   // throwIfNoEntry: false
        return throw_sys(ctx, ENOENT, "stat", p);
    }
    return stat_object(ctx, vfs::real(vp), st);
}

NATIVE(n_readdir) {
    JsRun* r = g_run;
    std::string p = arg_str(ctx, argc, argv, 0);
    std::string vp = vpath(r, p);
    vfs::Stat st = vfs::stat(vp);
    if (!st.exists) return throw_sys(ctx, ENOENT, "scandir", p);
    if (!st.is_dir) return throw_sys(ctx, ENOTDIR, "scandir", p);
    std::vector<vfs::Entry> ents;
    std::string err;
    if (!vfs::list_dir(vp, ents, &err)) return throw_sys(ctx, EACCES, "scandir", p);
    JSValue a = JS_NewArray(ctx);
    uint32_t i = 0;
    for (auto& e : ents) {
        JSValue pair = JS_NewArray(ctx);
        JS_SetPropertyUint32(ctx, pair, 0, JS_NewString(ctx, e.name.c_str()));
        JS_SetPropertyUint32(ctx, pair, 1, JS_NewBool(ctx, e.is_dir));
        JS_SetPropertyUint32(ctx, a, i++, pair);
    }
    return a;
}

// mkdir(path, recursive): the first directory made (recursive), or undefined.
NATIVE(n_mkdir) {
    JsRun* r = g_run;
    std::string p = arg_str(ctx, argc, argv, 0);
    bool recursive = arg_bool(ctx, argc, argv, 1);
    std::string vp = vpath(r, p);
    vfs::Stat st = vfs::stat(vp);
    if (st.exists) {
        if (recursive && st.is_dir) return JS_UNDEFINED;
        return throw_sys(ctx, EEXIST, "mkdir", p);
    }
    std::string first;
    if (recursive) {
        std::string cur = vp;
        while (!vfs::exists(cur) && cur != "/") {
            first = cur;
            std::string parent = vfs::dirname(cur);
            if (parent == cur) break;
            cur = parent;
        }
        if (!vfs::is_dir(cur)) return throw_sys(ctx, ENOTDIR, "mkdir", p);
    } else if (!vfs::is_dir(vfs::dirname(vp))) {
        return throw_sys(ctx, ENOENT, "mkdir", p);
    }
    if (!may_write(r, vp)) return throw_sys(ctx, errno, "mkdir", p);
    std::string err;
    if (!vfs::mkdirs(vp, &err)) return throw_sys(ctx, EACCES, "mkdir", p);
    r->written.insert(vp);
    if (!recursive) return JS_UNDEFINED;
    return JS_NewString(ctx, first.c_str());
}

// rm(path, recursive, force, dirOnly): rmSync, rmdirSync and unlinkSync.
NATIVE(n_rm) {
    JsRun* r = g_run;
    std::string p = arg_str(ctx, argc, argv, 0);
    bool recursive = arg_bool(ctx, argc, argv, 1), force = arg_bool(ctx, argc, argv, 2);
    std::string mode = arg_str(ctx, argc, argv, 3);   // "rm", "rmdir", "unlink"
    std::string vp = vpath(r, p);
    vfs::Stat st = vfs::stat(vp);
    const char* sc = mode == "rmdir" ? "rmdir" : mode == "unlink" ? "unlink" : "rm";
    if (!st.exists) {
        if (force) return JS_UNDEFINED;
        return throw_sys(ctx, ENOENT, mode == "rm" ? "lstat" : sc, p);
    }
    if (mode == "unlink" && st.is_dir) return throw_sys(ctx, EISDIR, "unlink", p);
    if (mode == "rmdir" && !st.is_dir) return throw_sys(ctx, ENOTDIR, "rmdir", p);
    if (mode == "rm" && st.is_dir && !recursive) {
        JSValue o = JS_NewObject(ctx);
        set_str(ctx, o, "code", "ERR_FS_EISDIR");
        set_str(ctx, o, "message", "Path is a directory: rm returned EISDIR (is a directory) " + p);
        set_bool(ctx, o, "__nxSysError", true);
        set_str(ctx, o, "name", "SystemError");
        return JS_Throw(ctx, o);
    }
    if (!may_write(r, vp)) return throw_sys(ctx, errno, sc, p);
    std::string err;
    bool ok;
    if (st.is_dir) {
        if (recursive) {
            ok = vfs::remove_tree(vp, &err);
        } else {
            std::vector<vfs::Entry> ents;
            vfs::list_dir(vp, ents, nullptr);
            if (!ents.empty()) return throw_sys(ctx, ENOTEMPTY, sc, p);
            ok = ::rmdir(vfs::real(vp).c_str()) == 0;
        }
    } else {
        ok = vfs::remove_file(vp, &err);
    }
    if (!ok) return throw_sys(ctx, errno ? errno : EACCES, sc, p);
    r->written.insert(vp);
    return JS_UNDEFINED;
}

NATIVE(n_rename) {
    JsRun* r = g_run;
    std::string a = arg_str(ctx, argc, argv, 0), b = arg_str(ctx, argc, argv, 1);
    std::string va = vpath(r, a), vb = vpath(r, b);
    if (!vfs::exists(va)) return throw_sys(ctx, ENOENT, "rename", a, b);
    if (!may_write(r, va) || !may_write(r, vb)) return throw_sys(ctx, errno, "rename", a, b);
    if (vfs::is_file(vb) && vfs::is_file(va)) vfs::remove_file(vb);
    std::string err;
    if (!vfs::rename(va, vb, &err)) return throw_sys(ctx, errno ? errno : EACCES, "rename", a, b);
    r->written.insert(va);
    r->written.insert(vb);
    return JS_UNDEFINED;
}

NATIVE(n_copy_file) {
    JsRun* r = g_run;
    std::string a = arg_str(ctx, argc, argv, 0), b = arg_str(ctx, argc, argv, 1);
    bool excl = arg_bool(ctx, argc, argv, 2);
    std::string va = vpath(r, a), vb = vpath(r, b);
    vfs::Stat st = vfs::stat(va);
    if (!st.exists) return throw_sys(ctx, ENOENT, "copyfile", a, b);
    if (st.is_dir) return throw_sys(ctx, EISDIR, "copyfile", a, b);
    if (excl && vfs::exists(vb)) return throw_sys(ctx, EEXIST, "copyfile", a, b);
    if (!may_write(r, vb)) return throw_sys(ctx, errno, "copyfile", a, b);
    std::string err;
    if (!vfs::copy_file(va, vb, &err)) return throw_sys(ctx, ENOENT, "copyfile", a, b);
    r->written.insert(vb);
    return JS_UNDEFINED;
}

NATIVE(n_cp_tree) {
    JsRun* r = g_run;
    std::string a = arg_str(ctx, argc, argv, 0), b = arg_str(ctx, argc, argv, 1);
    std::string va = vpath(r, a), vb = vpath(r, b);
    if (!vfs::exists(va)) return throw_sys(ctx, ENOENT, "cp", a, b);
    if (!may_write(r, vb)) return throw_sys(ctx, errno, "cp", a, b);
    std::string err;
    if (!vfs::copy_tree(va, vb, &err)) return throw_sys(ctx, EACCES, "cp", a, b);
    r->written.insert(vb);
    return JS_UNDEFINED;
}

NATIVE(n_realpath) {
    JsRun* r = g_run;
    std::string p = arg_str(ctx, argc, argv, 0);
    std::string vp = vpath(r, p);
    if (!vfs::exists(vp)) return throw_sys(ctx, ENOENT, "realpath", p);
    return JS_NewString(ctx, vp.c_str());
}

NATIVE(n_utimes) {
    JsRun* r = g_run;
    std::string p = arg_str(ctx, argc, argv, 0);
    double mtime = 0;
    if (argc > 2) JS_ToFloat64(ctx, &mtime, argv[2]);
    std::string vp = vpath(r, p);
    if (!vfs::exists(vp)) return throw_sys(ctx, ENOENT, "utime", p);
    if (!may_write(r, vp)) return throw_sys(ctx, errno, "utime", p);
    std::string err;
    vfs::set_mtime(vp, (int64_t)mtime, &err);
    return JS_UNDEFINED;
}

// open(path, flags): flags as fopen's ("r", "w", "a", "r+", "w+", "a+", with x).
NATIVE(n_open) {
    JsRun* r = g_run;
    std::string p = arg_str(ctx, argc, argv, 0);
    std::string flags = argc > 1 ? arg_str(ctx, argc, argv, 1) : "r";
    std::string vp = vpath(r, p);
    vfs::Stat st = vfs::stat(vp);
    bool writing = flags[0] != 'r' || flags.find('+') != std::string::npos;
    bool excl = flags.find('x') != std::string::npos;
    if (!st.exists && flags[0] == 'r') return throw_sys(ctx, ENOENT, "open", p);
    if (st.is_dir && writing) return throw_sys(ctx, EISDIR, "open", p);
    if (excl && st.exists) return throw_sys(ctx, EEXIST, "open", p);
    if (writing) {
        if (!vfs::is_dir(vfs::dirname(vp))) return throw_sys(ctx, ENOENT, "open", p);
        if (!may_write(r, vp)) return throw_sys(ctx, errno, "open", p);
    }
    std::string mode;
    for (char ch : flags)
        if (ch != 'x' && ch != 's') mode += ch;
    mode += 'b';
    FILE* f = ::fopen(vfs::real(vp).c_str(), mode.c_str());
    if (!f) return throw_sys(ctx, errno, "open", p);
    int fd = r->next_fd++;
    r->fds[fd] = f;
    if (writing) r->written.insert(vp);
    return JS_NewInt32(ctx, fd);
}

// read(fd, buffer, offset, length, position): bytes read.
NATIVE(n_read) {
    JsRun* r = g_run;
    int fd = (int)arg_int(ctx, argc, argv, 0, -1);
    int64_t off = arg_int(ctx, argc, argv, 2, 0), len = arg_int(ctx, argc, argv, 3, 0), pos = arg_int(ctx, argc, argv, 4, -1);
    size_t boff = 0, blen = 0, el = 0;
    JSValue ab = argc > 1 ? JS_GetTypedArrayBuffer(ctx, argv[1], &boff, &blen, &el) : JS_EXCEPTION;
    if (JS_IsException(ab)) return JS_ThrowTypeError(ctx, "read: the buffer must be a typed array");
    size_t n = 0;
    uint8_t* p = JS_GetArrayBuffer(ctx, &n, ab);
    JS_FreeValue(ctx, ab);
    if (!p || off < 0 || len < 0 || (size_t)(off + len) > blen) return JS_ThrowRangeError(ctx, "read: out of range");
    uint8_t* dst = p + boff + off;
    if (fd == 0) {
        Cmd* c = r->c;
        static thread_local size_t stdin_pos = 0;
        if (!c->in || !c->has_in) return JS_NewInt32(ctx, 0);
        size_t start = pos >= 0 ? (size_t)pos : stdin_pos;
        if (start >= c->in->size()) return JS_NewInt32(ctx, 0);
        size_t k = std::min((size_t)len, c->in->size() - start);
        memcpy(dst, c->in->data() + start, k);
        if (pos < 0) stdin_pos = start + k;
        return JS_NewInt64(ctx, (int64_t)k);
    }
    auto it = r->fds.find(fd);
    if (it == r->fds.end()) return throw_sys(ctx, EBADF, "read", "");
    if (pos >= 0) fseek(it->second, (long)pos, SEEK_SET);
    size_t k = fread(dst, 1, (size_t)len, it->second);
    return JS_NewInt64(ctx, (int64_t)k);
}

// writefd(fd, data, position): bytes written.
NATIVE(n_writefd) {
    JsRun* r = g_run;
    int fd = (int)arg_int(ctx, argc, argv, 0, -1);
    std::string data;
    if (argc < 2 || !to_bytes(ctx, argv[1], data)) return JS_ThrowTypeError(ctx, "write: bad data");
    int64_t pos = arg_int(ctx, argc, argv, 2, -1);
    if (fd == 1 || fd == 2) {
        JSValueConst a[2] = {argv[0], argv[1]};
        JSValue rv = n_write(ctx, JS_UNDEFINED, 2, a);
        if (JS_IsException(rv)) return rv;
        return JS_NewInt64(ctx, (int64_t)data.size());
    }
    auto it = r->fds.find(fd);
    if (it == r->fds.end()) return throw_sys(ctx, EBADF, "write", "");
    if (pos >= 0) fseek(it->second, (long)pos, SEEK_SET);
    size_t k = fwrite(data.data(), 1, data.size(), it->second);
    return JS_NewInt64(ctx, (int64_t)k);
}

NATIVE(n_close) {
    JsRun* r = g_run;
    int fd = (int)arg_int(ctx, argc, argv, 0, -1);
    if (fd >= 0 && fd <= 2) return JS_UNDEFINED;
    auto it = r->fds.find(fd);
    if (it == r->fds.end()) return throw_sys(ctx, EBADF, "close", "");
    ::fclose(it->second);
    r->fds.erase(it);
    return JS_UNDEFINED;
}

NATIVE(n_fsize) {
    JsRun* r = g_run;
    int fd = (int)arg_int(ctx, argc, argv, 0, -1);
    if (fd == 0) return JS_NewInt64(ctx, r->c->in && r->c->has_in ? (int64_t)r->c->in->size() : 0);
    auto it = r->fds.find(fd);
    if (it == r->fds.end()) return throw_sys(ctx, EBADF, "fstat", "");
    fflush(it->second);
    long cur = ftell(it->second);
    fseek(it->second, 0, SEEK_END);
    long end = ftell(it->second);
    fseek(it->second, cur, SEEK_SET);
    return JS_NewInt64(ctx, end);
}

// exec(cmd, input|null): {status, stdout, stderr} (ArrayBuffers). The command
// runs in nxsh, in a subshell, from process.cwd().
NATIVE(n_exec) {
    JsRun* r = g_run;
    std::string cmd = arg_str(ctx, argc, argv, 0);
    std::string input;
    bool has_in = argc > 1 && !JS_IsNull(argv[1]) && !JS_IsUndefined(argv[1]) && to_bytes(ctx, argv[1], input);
    Shell* sh = r->c->sh;
    std::string out, err;
    int status = 0;
    std::string script = cmd;
    if (r->cwd != sh->cwd) script = "cd " + shell_quote(r->cwd) + " && { " + cmd + "\n}";
    std::string* saved_err = sh->err_sink;
    sh->err_sink = &err;
    try {
        status = sh->subshell(script, has_in ? &input : nullptr, has_in, out);
    } catch (...) {
        sh->err_sink = saved_err;
        r->pending = std::current_exception();
        return JS_ThrowInternalError(ctx, "interrupted");
    }
    sh->err_sink = saved_err;
    JSValue o = JS_NewObject(ctx);
    set_num(ctx, o, "status", status);
    JS_SetPropertyStr(ctx, o, "stdout", new_ab(ctx, out));
    JS_SetPropertyStr(ctx, o, "stderr", new_ab(ctx, err));
    return o;
}

// fetch(method, url, headers [[k, v]...], body|null, follow): {status, headers, body}
// or {error}.
NATIVE(n_fetch) {
    JsRun* r = g_run;
    http::Request req;
    req.method = arg_str(ctx, argc, argv, 0);
    req.url = arg_str(ctx, argc, argv, 1);
    if (argc > 2 && JS_IsArray(ctx, argv[2])) {
        JSValue lenv = JS_GetPropertyStr(ctx, argv[2], "length");
        int64_t n = 0;
        JS_ToInt64(ctx, &n, lenv);
        JS_FreeValue(ctx, lenv);
        for (int64_t i = 0; i < n; i++) {
            JSValue pair = JS_GetPropertyUint32(ctx, argv[2], (uint32_t)i);
            JSValue k = JS_GetPropertyUint32(ctx, pair, 0), v = JS_GetPropertyUint32(ctx, pair, 1);
            req.headers.emplace_back(to_str(ctx, k), to_str(ctx, v));
            JS_FreeValue(ctx, k);
            JS_FreeValue(ctx, v);
            JS_FreeValue(ctx, pair);
        }
    }
    if (argc > 3 && !JS_IsNull(argv[3]) && !JS_IsUndefined(argv[3])) to_bytes(ctx, argv[3], req.body);
    req.follow_redirects = argc <= 4 || arg_bool(ctx, argc, argv, 4);
    req.low_speed_time_sec = 60;
    req.max_body = (size_t)128 << 20;
    req.cancel = r->c->sh->opt.cancel;
    http::Response res = http::perform(req);
    JSValue o = JS_NewObject(ctx);
    if (!res.error.empty()) {
        set_str(ctx, o, "error", res.error);
        return o;
    }
    set_num(ctx, o, "status", (double)res.status);
    JSValue hs = JS_NewArray(ctx);
    uint32_t i = 0;
    for (auto& h : res.headers) {
        JSValue pair = JS_NewArray(ctx);
        JS_SetPropertyUint32(ctx, pair, 0, JS_NewStringLen(ctx, h.first.data(), h.first.size()));
        JS_SetPropertyUint32(ctx, pair, 1, JS_NewStringLen(ctx, h.second.data(), h.second.size()));
        JS_SetPropertyUint32(ctx, hs, i++, pair);
    }
    JS_SetPropertyStr(ctx, o, "headers", hs);
    JS_SetPropertyStr(ctx, o, "body", new_ab(ctx, res.body));
    return o;
}

std::string hex_to_bytes(const std::string& h) {
    std::string out;
    for (size_t i = 0; i + 1 < h.size(); i += 2) out += (char)std::stoi(h.substr(i, 2), nullptr, 16);
    return out;
}

// hash(alg, data): the raw digest.
NATIVE(n_hash) {
    std::string alg = to_lower(arg_str(ctx, argc, argv, 0));
    std::string data;
    if (argc < 2 || !to_bytes(ctx, argv[1], data)) return JS_ThrowTypeError(ctx, "hash: bad data");
    std::string hex;
    if (alg == "md5") hex = md5_hex(data);
    else if (alg == "sha1") hex = sha1_hex(data);
    else if (alg == "sha224") hex = sha224_hex(data);
    else if (alg == "sha256") hex = sha256_hex(data);
    else if (alg == "sha384") hex = sha384_hex(data);
    else if (alg == "sha512") hex = sha512_hex(data);
    else return JS_ThrowTypeError(ctx, "Digest method not supported");
    return new_ab(ctx, hex_to_bytes(hex));
}

// scryptMix(B, N, r): scrypt's ROMix (RFC 7914) on each 128*r-byte block of
// B, the part that takes the time; the PBKDF2 around it stays in crypto.js.
static void salsa20_8(uint32_t b[16]) {
    uint32_t x[16];
    memcpy(x, b, sizeof x);
#define R(a, n) (((a) << (n)) | ((a) >> (32 - (n))))
    for (int i = 0; i < 8; i += 2) {
        x[4] ^= R(x[0] + x[12], 7);   x[8] ^= R(x[4] + x[0], 9);    x[12] ^= R(x[8] + x[4], 13);  x[0] ^= R(x[12] + x[8], 18);
        x[9] ^= R(x[5] + x[1], 7);    x[13] ^= R(x[9] + x[5], 9);   x[1] ^= R(x[13] + x[9], 13);  x[5] ^= R(x[1] + x[13], 18);
        x[14] ^= R(x[10] + x[6], 7);  x[2] ^= R(x[14] + x[10], 9);  x[6] ^= R(x[2] + x[14], 13);  x[10] ^= R(x[6] + x[2], 18);
        x[3] ^= R(x[15] + x[11], 7);  x[7] ^= R(x[3] + x[15], 9);   x[11] ^= R(x[7] + x[3], 13);  x[15] ^= R(x[11] + x[7], 18);
        x[1] ^= R(x[0] + x[3], 7);    x[2] ^= R(x[1] + x[0], 9);    x[3] ^= R(x[2] + x[1], 13);   x[0] ^= R(x[3] + x[2], 18);
        x[6] ^= R(x[5] + x[4], 7);    x[7] ^= R(x[6] + x[5], 9);    x[4] ^= R(x[7] + x[6], 13);   x[5] ^= R(x[4] + x[7], 18);
        x[11] ^= R(x[10] + x[9], 7);  x[8] ^= R(x[11] + x[10], 9);  x[9] ^= R(x[8] + x[11], 13);  x[10] ^= R(x[9] + x[8], 18);
        x[12] ^= R(x[15] + x[14], 7); x[13] ^= R(x[12] + x[15], 9); x[14] ^= R(x[13] + x[12], 13); x[15] ^= R(x[14] + x[13], 18);
    }
#undef R
    for (int i = 0; i < 16; i++) b[i] += x[i];
}

static void scrypt_block_mix(uint32_t* B, uint32_t* Y, size_t r) {
    uint32_t t[16];
    memcpy(t, B + (2 * r - 1) * 16, sizeof t);
    for (size_t i = 0; i < 2 * r; i++) {
        for (int j = 0; j < 16; j++) t[j] ^= B[i * 16 + j];
        salsa20_8(t);
        memcpy(Y + ((i & 1) ? (r + i / 2) : (i / 2)) * 16, t, sizeof t);
    }
    memcpy(B, Y, 128 * r);
}

NATIVE(n_scrypt_mix) {
    std::string b;
    if (argc < 3 || !to_bytes(ctx, argv[0], b)) return JS_ThrowTypeError(ctx, "scryptMix: bad data");
    int64_t N = arg_int(ctx, argc, argv, 1, 0), r = arg_int(ctx, argc, argv, 2, 0);
    if (N < 2 || r < 1 || b.size() % (128 * (size_t)r) != 0) return JS_ThrowRangeError(ctx, "scryptMix: bad parameters");
    size_t words = 32 * (size_t)r;
    std::vector<uint32_t> V;
    try {
        V.resize(words * (size_t)N);
    } catch (...) {
        return JS_ThrowRangeError(ctx, "Invalid scrypt params: memory limit exceeded");
    }
    std::vector<uint32_t> X(words), Y(words);
    auto le = [](const unsigned char* p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; };
    for (size_t off = 0; off < b.size(); off += words * 4) {
        unsigned char* p = (unsigned char*)&b[off];
        for (size_t i = 0; i < words; i++) X[i] = le(p + i * 4);
        for (int64_t i = 0; i < N; i++) {
            memcpy(&V[(size_t)i * words], X.data(), words * 4);
            scrypt_block_mix(X.data(), Y.data(), (size_t)r);
        }
        for (int64_t i = 0; i < N; i++) {
            size_t j = X[words - 16] % (uint64_t)N;
            for (size_t w = 0; w < words; w++) X[w] ^= V[j * words + w];
            scrypt_block_mix(X.data(), Y.data(), (size_t)r);
        }
        for (size_t i = 0; i < words; i++) {
            p[i * 4] = (unsigned char)X[i]; p[i * 4 + 1] = (unsigned char)(X[i] >> 8);
            p[i * 4 + 2] = (unsigned char)(X[i] >> 16); p[i * 4 + 3] = (unsigned char)(X[i] >> 24);
        }
    }
    return new_ab(ctx, b);
}

NATIVE(n_random_bytes) {
    int64_t n = arg_int(ctx, argc, argv, 0, 0);
    if (n < 0 || n > (1 << 30)) return JS_ThrowRangeError(ctx, "randomBytes: size out of range");
    std::string b((size_t)n, '\0');
    if (n) platform::random_bytes(&b[0], b.size());
    return new_ab(ctx, b);
}

NATIVE(n_utf8_encode) {
    std::string s = arg_str(ctx, argc, argv, 0);
    return new_ab(ctx, s);
}

// utf8Decode(bytes): invalid sequences become U+FFFD, as TextDecoder does.
NATIVE(n_utf8_decode) {
    std::string b;
    if (argc < 1 || !to_bytes(ctx, argv[0], b)) return JS_ThrowTypeError(ctx, "decode: bad data");
    std::string out;
    out.reserve(b.size());
    size_t i = 0;
    const unsigned char* s = (const unsigned char*)b.data();
    while (i < b.size()) {
        unsigned char c0 = s[i];
        if (c0 < 0x80) {
            out += (char)c0;
            i++;
            continue;
        }
        int len = c0 >= 0xF0 && c0 <= 0xF4 ? 4 : c0 >= 0xE0 ? 3 : c0 >= 0xC2 && c0 <= 0xDF ? 2 : 0;
        bool ok = len > 0 && i + (size_t)len <= b.size();
        uint32_t cp = 0;
        if (ok) {
            cp = len == 2 ? c0 & 0x1F : len == 3 ? c0 & 0x0F : c0 & 0x07;
            for (int k = 1; k < len; k++) {
                if ((s[i + k] & 0xC0) != 0x80) {
                    ok = false;
                    break;
                }
                cp = (cp << 6) | (s[i + k] & 0x3F);
            }
            if (ok && ((len == 3 && (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF))) || (len == 4 && (cp < 0x10000 || cp > 0x10FFFF))))
                ok = false;
        }
        if (ok) {
            out.append(b, i, (size_t)len);
            i += (size_t)len;
        } else {
            out += "\xEF\xBF\xBD";
            // Skip what could be the rest of a valid prefix, as the WHATWG decoder does.
            size_t k = i + 1;
            if (len > 0) {
                unsigned char lo = 0x80, hi = 0xBF;
                if (c0 == 0xE0) lo = 0xA0;
                if (c0 == 0xED) hi = 0x9F;
                if (c0 == 0xF0) lo = 0x90;
                if (c0 == 0xF4) hi = 0x8F;
                int need = len - 1;
                while (need > 0 && k < b.size() && s[k] >= lo && s[k] <= hi) {
                    k++;
                    need--;
                    lo = 0x80;
                    hi = 0xBF;
                }
            }
            i = k;
        }
    }
    return JS_NewStringLen(ctx, out.data(), out.size());
}

NATIVE(n_now) {
    auto t = std::chrono::system_clock::now().time_since_epoch();
    return JS_NewFloat64(ctx, (double)std::chrono::duration_cast<std::chrono::microseconds>(t).count() / 1000.0);
}

NATIVE(n_mono_ns) {
    auto t = std::chrono::steady_clock::now().time_since_epoch();
    return JS_NewFloat64(ctx, (double)std::chrono::duration_cast<std::chrono::nanoseconds>(t).count());
}

NATIVE(n_exit) {
    JsRun* r = g_run;
    r->exiting = true;
    r->exit_code = (int)arg_int(ctx, argc, argv, 0, 0);
    JS_ThrowInternalError(ctx, "process.exit");
    JS_SetUncatchableException(ctx, true);
    return JS_EXCEPTION;
}

// evalScript(source, filename[, mode]): runs it as a classic script; its
// value. Mode 1 only compiles it as a script and 2 as a module, throwing
// its SyntaxError or giving undefined (node -e tries the code as JavaScript
// before it strips TypeScript's types from it). Mode 3 runs it as a module
// and gives its evaluation's promise, settled already unless the graph has
// a top-level await: require() of an ES module.
NATIVE(n_eval_script) {
    std::string src = arg_str(ctx, argc, argv, 0), name = arg_str(ctx, argc, argv, 1);
    int64_t check = arg_int(ctx, argc, argv, 2, 0);
    if (check == 3) return JS_Eval(ctx, src.c_str(), src.size(), name.c_str(), JS_EVAL_TYPE_MODULE);
    if (check) {
        int type = check == 2 ? JS_EVAL_TYPE_MODULE : JS_EVAL_TYPE_GLOBAL;
        JSValue fn = JS_Eval(ctx, src.c_str(), src.size(), name.c_str(), type | JS_EVAL_FLAG_COMPILE_ONLY);
        if (JS_IsException(fn)) return fn;
        JS_FreeValue(ctx, fn);
        return JS_UNDEFINED;
    }
    return JS_Eval(ctx, src.c_str(), src.size(), name.c_str(), JS_EVAL_TYPE_GLOBAL);
}

// runMicrotasks(): the promise jobs pending, now (Node's microtask
// checkpoint at the end of a callback scope). A job that throws stops it,
// its error thrown here.
NATIVE(n_run_microtasks) {
    JSRuntime* rt = JS_GetRuntime(ctx);
    while (JS_IsJobPending(rt)) {
        JSContext* c2 = nullptr;
        if (JS_ExecutePendingJob(rt, &c2) < 0) {
            JSValue e = JS_GetException(c2 ? c2 : ctx);
            return JS_Throw(ctx, e);
        }
    }
    return JS_UNDEFINED;
}

// ── vm: contexts of their own ──

// A context is a realm of its own (its own Object, Array, globalThis), in
// the same runtime: values pass between them as they are.
JSClassID g_vm_class_id = 0;
std::once_flag g_vm_class_once;

void vm_finalizer(JSRuntime*, JSValue v) {
    JSContext* c = (JSContext*)JS_GetOpaque(v, g_vm_class_id);
    if (c) JS_FreeContext(c);
}

// The handle's reference to its context, shown to the cycle collector
// (JSContext starts with its GC header), so a context no one can reach goes.
void vm_mark(JSRuntime* rt, JSValueConst v, JS_MarkFunc* mark) {
    JSContext* c = (JSContext*)JS_GetOpaque(v, g_vm_class_id);
    if (c) mark(rt, (JSGCObjectHeader*)c);
}

bool vm_class_ready(JSContext* ctx) {
    std::call_once(g_vm_class_once, [] { JS_NewClassID(&g_vm_class_id); });
    JSRuntime* rt = JS_GetRuntime(ctx);
    if (JS_IsRegisteredClass(rt, g_vm_class_id)) return true;
    JSClassDef def = {"VmContext", vm_finalizer, vm_mark, nullptr, nullptr};
    return JS_NewClass(rt, g_vm_class_id, &def) == 0;
}

// vmContext(): [handle, the new context's global object].
NATIVE(n_vm_context) {
    if (!vm_class_ready(ctx)) return JS_ThrowOutOfMemory(ctx);
    JSContext* c = JS_NewContext(JS_GetRuntime(ctx));
    if (!c) return JS_ThrowOutOfMemory(ctx);
    JSValue h = JS_NewObjectClass(ctx, (int)g_vm_class_id);
    if (JS_IsException(h)) {
        JS_FreeContext(c);
        return h;
    }
    JS_SetOpaque(h, c);
    JSValue out = JS_NewArray(ctx);
    JS_SetPropertyUint32(ctx, out, 0, h);
    JS_SetPropertyUint32(ctx, out, 1, JS_GetGlobalObject(c));
    return out;
}

// vmEval(handle | null, code, filename, lineOffset, columnOffset, timeoutMs,
// compileOnly): the script run as global code of that context (null: this
// one), numbered from those offsets as V8 numbers a script origin's. A run
// past its timeout throws {timedOut: true} for vm.js to name.
NATIVE(n_vm_eval) {
    JSContext* t = ctx;
    if (argc > 0 && JS_IsObject(argv[0])) {
        t = g_vm_class_id ? (JSContext*)JS_GetOpaque(argv[0], g_vm_class_id) : nullptr;
        if (!t) return JS_ThrowTypeError(ctx, "not a vm context");
    }
    std::string code = arg_str(ctx, argc, argv, 1), filename = arg_str(ctx, argc, argv, 2);
    int64_t line_off = arg_int(ctx, argc, argv, 3, 0), col_off = arg_int(ctx, argc, argv, 4, 0);
    int64_t timeout = arg_int(ctx, argc, argv, 5, -1);
    bool compile_only = arg_bool(ctx, argc, argv, 6);
    JsRun* r = g_run;
    bool saved_on = r->vm_deadline_on;
    auto saved = r->vm_deadline;
    if (timeout >= 0) {
        auto d = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout);
        if (!saved_on || d < saved) r->vm_deadline = d;
        r->vm_deadline_on = true;
    }
    int flags = JS_EVAL_TYPE_GLOBAL | (compile_only ? JS_EVAL_FLAG_COMPILE_ONLY : 0);
    JS_SetNextEvalPosition(t, (int)std::clamp<int64_t>(line_off, INT32_MIN / 2, INT32_MAX / 2),
                           (int)std::clamp<int64_t>(col_off, INT32_MIN / 2, INT32_MAX / 2));
    JSValue v = JS_Eval(t, code.c_str(), code.size(), filename.empty() ? "<anonymous>" : filename.c_str(), flags);
    bool timed_out = r->vm_timed_out && timeout >= 0 && (!saved_on || r->vm_deadline != saved);
    r->vm_deadline_on = saved_on;
    r->vm_deadline = saved;
    if (JS_IsException(v)) {
        JSValue ex = JS_GetException(t);
        if (timed_out) {
            r->vm_timed_out = false;
            JS_FreeValue(t, ex);
            JSValue o = JS_NewObject(ctx);
            JS_SetPropertyStr(ctx, o, "timedOut", JS_TRUE);
            return JS_Throw(ctx, o);
        }
        JS_Throw(ctx, ex);
        // An outer run's timeout, or the run's end: still not to be caught.
        if (r->vm_timed_out || r->interrupted) JS_SetUncatchableException(ctx, true);
        return JS_EXCEPTION;
    }
    if (compile_only) {
        JS_FreeValue(t, v);
        return JS_UNDEFINED;
    }
    return v;
}

// asyncContext() / setAsyncContext(v): node's async context frame, which
// QuickJS keeps for each promise reaction from its then() to its job.
NATIVE(n_async_context) {
    return JS_GetAsyncContext(ctx);
}

NATIVE(n_set_async_context) {
    JS_SetAsyncContext(ctx, JS_DupValue(ctx, argc ? argv[0] : JS_UNDEFINED));
    return JS_UNDEFINED;
}

// A file of Node's library: romfs/js/node/<name>.js, or the NRO's gzipped
// copy of it (<name>.js.gz, see the Makefile).
bool read_node_lib(const std::string& name, std::string& out) {
    if (vfs::read_file("romfs:/js/node/" + name + ".js", out)) return true;
    std::string gz;
    if (!vfs::read_file("romfs:/js/node/" + name + ".js.gz", gz)) return false;
    return zip::gunzip(gz, out);
}

// loadBuiltin(name): the source of romfs/js/node/<name>.js, or undefined.
NATIVE(n_load_builtin) {
    std::string name = arg_str(ctx, argc, argv, 0);
    for (char ch : name)
        if (!isalnum((unsigned char)ch) && ch != '_') return JS_UNDEFINED;
    std::string src;
    if (!read_node_lib(name, src)) return JS_UNDEFINED;
    return JS_NewStringLen(ctx, src.data(), src.size());
}

NATIVE(n_sysinfo) {
    JSValue o = JS_NewObject(ctx);
#if defined(__aarch64__)
    set_str(ctx, o, "arch", "arm64");
#elif defined(__x86_64__)
    set_str(ctx, o, "arch", "x64");
#else
    set_str(ctx, o, "arch", "unknown");
#endif
#ifdef OC_SWITCH
    set_str(ctx, o, "hostname", "nintendo-switch");
    set_num(ctx, o, "cpus", 4);
#else
    char host[256] = {0};
    gethostname(host, sizeof host - 1);
    set_str(ctx, o, "hostname", host);
    set_num(ctx, o, "cpus", (double)std::max(1u, std::thread::hardware_concurrency()));
#endif
    set_str(ctx, o, "quickjs", kQuickJsVersion);
    set_num(ctx, o, "pid", 1000 + (double)(std::hash<std::thread::id>{}(std::this_thread::get_id()) % 30000));
    set_num(ctx, o, "rss", (double)g_run->bytes);
    return o;
}

// classId(value): QuickJS's class of an object (0 for primitives); the
// library learns which number is which from sample values.
NATIVE(n_class_id) {
    return JS_NewInt32(ctx, argc ? (int)JS_GetClassID(argv[0]) : 0);
}

// errorFrames(err): the "    at ..." lines QuickJS kept for an Error.
NATIVE(n_error_frames) {
    return argc ? JS_GetErrorBacktrace(ctx, argv[0]) : JS_UNDEFINED;
}

// proxyDetails(value): [target, handler], null once revoked, undefined if
// not a proxy. No trap runs.
NATIVE(n_proxy_details) {
    if (!argc) return JS_UNDEFINED;
    JSValue t = JS_GetProxyDetails(ctx, argv[0], 0);
    if (JS_IsUndefined(t) || JS_IsNull(t)) return t;
    JSValue a = JS_NewArray(ctx);
    JS_SetPropertyUint32(ctx, a, 0, t);
    JS_SetPropertyUint32(ctx, a, 1, JS_GetProxyDetails(ctx, argv[0], 1));
    return a;
}

// promiseState(p): [state, result] (0 pending, 1 fulfilled, 2 rejected).
NATIVE(n_promise_state) {
    if (!argc) return JS_UNDEFINED;
    int st = (int)JS_PromiseState(ctx, argv[0]);
    if (st < 0) return JS_UNDEFINED;
    JSValue a = JS_NewArray(ctx);
    JS_SetPropertyUint32(ctx, a, 0, JS_NewInt32(ctx, st));
    JS_SetPropertyUint32(ctx, a, 1, st == JS_PROMISE_PENDING ? JS_UNDEFINED : JS_PromiseResult(ctx, argv[0]));
    return a;
}


// ── node:zlib ──

// The bytes of a typed array or ArrayBuffer, in place.
uint8_t* view_ptr(JSContext* ctx, JSValueConst v, size_t* len) {
    size_t off = 0, l = 0, el = 0, n = 0;
    JSValue buf = JS_GetTypedArrayBuffer(ctx, v, &off, &l, &el);
    if (JS_IsException(buf)) {
        JS_FreeValue(ctx, JS_GetException(ctx));
        uint8_t* p = JS_GetArrayBuffer(ctx, &n, v);
        if (!p) {
            JS_FreeValue(ctx, JS_GetException(ctx));
            return nullptr;
        }
        *len = n;
        return p;
    }
    uint8_t* p = JS_GetArrayBuffer(ctx, &n, buf);
    JS_FreeValue(ctx, buf);
    if (!p || off + l > n) return nullptr;
    *len = l;
    return p + off;
}

const char* zlib_code(int err) {
    switch (err) {
    case Z_OK: return "Z_OK";
    case Z_STREAM_END: return "Z_STREAM_END";
    case Z_NEED_DICT: return "Z_NEED_DICT";
    case Z_ERRNO: return "Z_ERRNO";
    case Z_STREAM_ERROR: return "Z_STREAM_ERROR";
    case Z_DATA_ERROR: return "Z_DATA_ERROR";
    case Z_MEM_ERROR: return "Z_MEM_ERROR";
    case Z_BUF_ERROR: return "Z_BUF_ERROR";
    case Z_VERSION_ERROR: return "Z_VERSION_ERROR";
    }
    return "Z_UNKNOWN_ERROR";
}

// [availOut, availIn], with [message, code, errno] after them on an error
JSValue z_result(JSContext* ctx, uint32_t avail_out, uint32_t avail_in, const char* msg = nullptr,
                 const char* code = nullptr, int err = 0) {
    JSValue a = JS_NewArray(ctx);
    JS_SetPropertyUint32(ctx, a, 0, JS_NewUint32(ctx, avail_out));
    JS_SetPropertyUint32(ctx, a, 1, JS_NewUint32(ctx, avail_in));
    if (msg) {
        JS_SetPropertyUint32(ctx, a, 2, JS_NewString(ctx, msg));
        JS_SetPropertyUint32(ctx, a, 3, JS_NewString(ctx, code));
        JS_SetPropertyUint32(ctx, a, 4, JS_NewInt32(ctx, err));
    }
    return a;
}

JSValue z_error(JSContext* ctx, ZBox* z, const char* msg) {
    if (z->strm.msg) msg = z->strm.msg;
    return z_result(ctx, z->strm.avail_out, z->strm.avail_in, msg, zlib_code(z->err), z->err);
}

ZBox* z_box(JSContext* ctx, JSValueConst v) {
    int64_t id = 0;
    JS_ToInt64(ctx, &id, v);
    auto it = g_run->zs.find((int)id);
    return it == g_run->zs.end() ? nullptr : it->second.get();
}

// Node's SetDictionary: deflate and raw inflate take it at the start
bool z_set_dict(ZBox* z) {
    if (z->dict.empty()) return true;
    z->err = Z_OK;
    if (z->mode == Z_DEFLATE_ || z->mode == Z_DEFLATERAW_)
        z->err = deflateSetDictionary(&z->strm, (const Bytef*)z->dict.data(), (uInt)z->dict.size());
    else if (z->mode == Z_INFLATERAW_)
        z->err = inflateSetDictionary(&z->strm, (const Bytef*)z->dict.data(), (uInt)z->dict.size());
    return z->err == Z_OK;
}

// Node's InitZlib; false (with the message) if zlib refused
bool z_init(ZBox* z, const char** msg) {
    if (z->ready) return true;
    int wb = z->window_bits;
    if (z->mode == Z_GZIP_ || z->mode == Z_GUNZIP_) wb += 16;
    if (z->mode == Z_UNZIP_) wb += 32;
    if (z->mode == Z_DEFLATERAW_ || z->mode == Z_INFLATERAW_) wb = -wb;
    z->strm = z_stream{};
    if (z->deflating())
        z->err = deflateInit2(&z->strm, z->level, Z_DEFLATED, wb, z->mem_level, z->strategy);
    else
        z->err = inflateInit2(&z->strm, wb);
    if (z->err != Z_OK) {
        z->dict.clear();
        z->mode = Z_NONE_;
        *msg = "Init error";
        return false;
    }
    z->ready = true;
    if (!z_set_dict(z)) {
        *msg = "Failed to set dictionary";
        return false;
    }
    return true;
}

bool z_reset_stream(ZBox* z) {
    z->err = Z_OK;
    if (z->deflating()) z->err = deflateReset(&z->strm);
    else if (z->mode == Z_INFLATE_ || z->mode == Z_INFLATERAW_ || z->mode == Z_GUNZIP_) z->err = inflateReset(&z->strm);
    return z->err == Z_OK && z_set_dict(z);
}

#ifdef OC_HAVE_ZSTD
const char* zstd_code(ZSTD_ErrorCode e) {
    switch (e) {
    case ZSTD_error_GENERIC: return "ZSTD_error_GENERIC";
    case ZSTD_error_prefix_unknown: return "ZSTD_error_prefix_unknown";
    case ZSTD_error_version_unsupported: return "ZSTD_error_version_unsupported";
    case ZSTD_error_frameParameter_unsupported: return "ZSTD_error_frameParameter_unsupported";
    case ZSTD_error_frameParameter_windowTooLarge: return "ZSTD_error_frameParameter_windowTooLarge";
    case ZSTD_error_corruption_detected: return "ZSTD_error_corruption_detected";
    case ZSTD_error_checksum_wrong: return "ZSTD_error_checksum_wrong";
    case ZSTD_error_literals_headerWrong: return "ZSTD_error_literals_headerWrong";
    case ZSTD_error_dictionary_corrupted: return "ZSTD_error_dictionary_corrupted";
    case ZSTD_error_dictionary_wrong: return "ZSTD_error_dictionary_wrong";
    case ZSTD_error_parameter_unsupported: return "ZSTD_error_parameter_unsupported";
    case ZSTD_error_parameter_outOfBound: return "ZSTD_error_parameter_outOfBound";
    case ZSTD_error_memory_allocation: return "ZSTD_error_memory_allocation";
    case ZSTD_error_dstSize_tooSmall: return "ZSTD_error_dstSize_tooSmall";
    case ZSTD_error_srcSize_wrong: return "ZSTD_error_srcSize_wrong";
    default: return "ZSTD_error_GENERIC";
    }
}
#endif

// zNew(mode, a, b, c, d, dictionary): zlib modes take windowBits, level,
// memLevel, strategy; zstd takes [key, value, …] and the pledged size (-1:
// none). Returns the stream's id, or [message, code, errno].
NATIVE(n_z_new) {
    JsRun* r = g_run;
    auto z = std::make_unique<ZBox>();
    z->mode = (int)arg_int(ctx, argc, argv, 0, 0);
    if (argc > 5 && !JS_IsUndefined(argv[5]) && !to_bytes(ctx, argv[5], z->dict))
        return JS_ThrowTypeError(ctx, "zlib: bad dictionary");
    auto fail = [&](const char* msg, const char* code, int err) {
        JSValue a = JS_NewArray(ctx);
        JS_SetPropertyUint32(ctx, a, 0, JS_NewString(ctx, msg));
        JS_SetPropertyUint32(ctx, a, 1, JS_NewString(ctx, code));
        JS_SetPropertyUint32(ctx, a, 2, JS_NewInt32(ctx, err));
        return a;
    };
    if (z->mode >= Z_DEFLATE_ && z->mode <= Z_UNZIP_) {
        z->window_bits = (int)arg_int(ctx, argc, argv, 1, 15);
        z->level = (int)arg_int(ctx, argc, argv, 2, Z_DEFAULT_COMPRESSION);
        z->mem_level = (int)arg_int(ctx, argc, argv, 3, 8);
        z->strategy = (int)arg_int(ctx, argc, argv, 4, Z_DEFAULT_STRATEGY);
    } else if (z->mode == Z_ZSTD_COMPRESS_ || z->mode == Z_ZSTD_DECOMPRESS_) {
#ifdef OC_HAVE_ZSTD
        bool comp = z->mode == Z_ZSTD_COMPRESS_;
        if (comp) z->cctx = ZSTD_createCCtx();
        else z->dctx = ZSTD_createDCtx();
        if (!z->cctx && !z->dctx) return fail("Could not initialize zstd instance", "ERR_ZLIB_INITIALIZATION_FAILED", -1);
        int64_t n = 0;
        JSValue lv = argc > 1 ? JS_GetPropertyStr(ctx, argv[1], "length") : JS_UNDEFINED;
        JS_ToInt64(ctx, &n, lv);
        JS_FreeValue(ctx, lv);
        for (int64_t i = 0; i + 1 < n; i += 2) {
            JSValue kv = JS_GetPropertyUint32(ctx, argv[1], (uint32_t)i), vv = JS_GetPropertyUint32(ctx, argv[1], (uint32_t)i + 1);
            int32_t k = 0, v = 0;
            JS_ToInt32(ctx, &k, kv);
            JS_ToInt32(ctx, &v, vv);
            JS_FreeValue(ctx, kv);
            JS_FreeValue(ctx, vv);
            size_t e = comp ? ZSTD_CCtx_setParameter(z->cctx, (ZSTD_cParameter)k, v)
                            : ZSTD_DCtx_setParameter(z->dctx, (ZSTD_dParameter)k, v);
            if (ZSTD_isError(e)) return fail("Setting parameter failed", "ERR_ZSTD_PARAM_SET_FAILED", -1);
        }
        int64_t pledged = arg_int(ctx, argc, argv, 2, -1);
        if (comp && pledged >= 0 && ZSTD_isError(ZSTD_CCtx_setPledgedSrcSize(z->cctx, (unsigned long long)pledged)))
            return fail("Could not set pledged src size", "ERR_ZLIB_INITIALIZATION_FAILED", -1);
        if (!z->dict.empty()) {
            size_t e = comp ? ZSTD_CCtx_loadDictionary(z->cctx, z->dict.data(), z->dict.size())
                            : ZSTD_DCtx_loadDictionary(z->dctx, z->dict.data(), z->dict.size());
            if (ZSTD_isError(e)) return fail("Could not load zstd dictionary", "ERR_ZLIB_DICTIONARY_LOAD_FAILED", -1);
        }
#else
        return fail("zstd is not built into this node", "ERR_FEATURE_UNAVAILABLE_ON_PLATFORM", -1);
#endif
    } else {
        return fail("Brotli is not built into this node", "ERR_FEATURE_UNAVAILABLE_ON_PLATFORM", -1);
    }
    int id = r->next_z++;
    r->zs[id] = std::move(z);
    return JS_NewInt32(ctx, id);
}

// zWrite(id, flush, in, inOff, inLen, out, outOff, outLen): Node's
// DoThreadPoolWork and GetErrorInfo
NATIVE(n_z_write) {
    ZBox* z = argc >= 8 ? z_box(ctx, argv[0]) : nullptr;
    if (!z) return JS_ThrowTypeError(ctx, "zlib binding closed");
    int flush = (int)arg_int(ctx, argc, argv, 1, 0);
    size_t in_len = 0, out_len = 0;
    uint8_t* in = JS_IsUndefined(argv[2]) || JS_IsNull(argv[2]) ? nullptr : view_ptr(ctx, argv[2], &in_len);
    uint8_t* out = view_ptr(ctx, argv[5], &out_len);
    int64_t in_off = arg_int(ctx, argc, argv, 3, 0), in_n = arg_int(ctx, argc, argv, 4, 0);
    int64_t out_off = arg_int(ctx, argc, argv, 6, 0), out_n = arg_int(ctx, argc, argv, 7, 0);
    if (!out || out_off < 0 || out_n < 0 || (uint64_t)(out_off + out_n) > out_len ||
        in_off < 0 || in_n < 0 || (in ? (uint64_t)(in_off + in_n) > in_len : in_n != 0))
        return JS_ThrowRangeError(ctx, "zlib: buffer out of range");
#ifdef OC_HAVE_ZSTD
    if (z->cctx || z->dctx) {
        ZSTD_inBuffer ib = {in ? in + in_off : nullptr, (size_t)in_n, 0};
        ZSTD_outBuffer ob = {out + out_off, (size_t)out_n, 0};
        size_t e = z->cctx ? ZSTD_compressStream2(z->cctx, &ob, &ib, (ZSTD_EndDirective)flush)
                           : ZSTD_decompressStream(z->dctx, &ob, &ib);
        uint32_t ao = (uint32_t)(ob.size - ob.pos), ai = (uint32_t)(ib.size - ib.pos);
        if (ZSTD_isError(e)) {
            ZSTD_ErrorCode c = ZSTD_getErrorCode(e);
            return z_result(ctx, ao, ai, ZSTD_getErrorString(c), zstd_code(c), (int)c);
        }
        return z_result(ctx, ao, ai);
    }
#endif
    const char* msg = nullptr;
    if (!z_init(z, &msg)) return z_error(ctx, z, msg);
    z->strm.next_in = in ? in + in_off : nullptr;
    z->strm.avail_in = (uInt)in_n;
    z->strm.next_out = out + out_off;
    z->strm.avail_out = (uInt)out_n;
    z->flush = flush;
    if (z->deflating()) {
        z->err = deflate(&z->strm, flush);
    } else {
        if (z->mode == Z_UNZIP_) {
            const Bytef* nb = z->strm.avail_in > 0 ? z->strm.next_in : nullptr;
            if (z->gzip_id_bytes == 0 && nb) {
                if (*nb == 0x1f) {
                    z->gzip_id_bytes = 1;
                    nb = z->strm.avail_in == 1 ? nullptr : nb + 1;
                } else {
                    z->mode = Z_INFLATE_;
                    nb = nullptr;
                }
            }
            if (z->gzip_id_bytes == 1 && nb) {
                if (*nb == 0x8b) {
                    z->gzip_id_bytes = 2;
                    z->mode = Z_GUNZIP_;
                } else {
                    z->mode = Z_INFLATE_;
                }
            }
        }
        z->err = inflate(&z->strm, flush);
        if (z->mode != Z_INFLATERAW_ && z->err == Z_NEED_DICT && !z->dict.empty()) {
            z->err = inflateSetDictionary(&z->strm, (const Bytef*)z->dict.data(), (uInt)z->dict.size());
            if (z->err == Z_OK) z->err = inflate(&z->strm, flush);
            else if (z->err == Z_DATA_ERROR) z->err = Z_NEED_DICT;
        }
        // more members of a gzip file; trailing zeros are padding
        while (z->strm.avail_in > 0 && z->mode == Z_GUNZIP_ && z->err == Z_STREAM_END && z->strm.next_in[0] != 0) {
            z_reset_stream(z);
            z->err = inflate(&z->strm, flush);
        }
    }
    switch (z->err) {
    case Z_OK:
    case Z_BUF_ERROR:
        if (z->strm.avail_out != 0 && flush == Z_FINISH) return z_error(ctx, z, "unexpected end of file");
        break;
    case Z_STREAM_END:
        break;
    case Z_NEED_DICT:
        return z_error(ctx, z, z->dict.empty() ? "Missing dictionary" : "Bad dictionary");
    default:
        return z_error(ctx, z, "Zlib error");
    }
    return z_result(ctx, z->strm.avail_out, z->strm.avail_in);
}

// zParams(id, level, strategy) / zReset(id): undefined, or [.., .., message, code, errno]
NATIVE(n_z_params) {
    ZBox* z = z_box(ctx, argc > 0 ? argv[0] : JS_UNDEFINED);
    if (!z) return JS_ThrowTypeError(ctx, "zlib binding closed");
    const char* msg = nullptr;
    if (!z_init(z, &msg)) return z_error(ctx, z, "Failed to init stream before set parameters");
    z->err = Z_OK;
    if (z->mode == Z_DEFLATE_ || z->mode == Z_DEFLATERAW_)
        z->err = deflateParams(&z->strm, (int)arg_int(ctx, argc, argv, 1, 0), (int)arg_int(ctx, argc, argv, 2, 0));
    if (z->err != Z_OK && z->err != Z_BUF_ERROR) return z_error(ctx, z, "Failed to set parameters");
    return JS_UNDEFINED;
}

NATIVE(n_z_reset) {
    ZBox* z = z_box(ctx, argc > 0 ? argv[0] : JS_UNDEFINED);
    if (!z) return JS_ThrowTypeError(ctx, "zlib binding closed");
#ifdef OC_HAVE_ZSTD
    if (z->cctx) {
        ZSTD_CCtx_reset(z->cctx, ZSTD_reset_session_only);
        return JS_UNDEFINED;
    }
    if (z->dctx) {
        ZSTD_DCtx_reset(z->dctx, ZSTD_reset_session_only);
        return JS_UNDEFINED;
    }
#endif
    const char* msg = nullptr;
    if (!z_init(z, &msg)) return z_error(ctx, z, "Failed to init stream before reset");
    if (!z_reset_stream(z)) return z_error(ctx, z, "Failed to reset stream");
    return JS_UNDEFINED;
}

NATIVE(n_z_close) {
    int64_t id = arg_int(ctx, argc, argv, 0, 0);
    g_run->zs.erase((int)id);
    return JS_UNDEFINED;
}

// crc32(data, value)
NATIVE(n_crc32) {
    std::string b;
    if (argc < 1 || !to_bytes(ctx, argv[0], b)) return JS_ThrowTypeError(ctx, "crc32: bad data");
    uint32_t v = (uint32_t)arg_int(ctx, argc, argv, 1, 0);
    return JS_NewUint32(ctx, (uint32_t)crc32(v, (const Bytef*)b.data(), (uInt)b.size()));
}

// ── Sockets: node:net, node:tls and node:dns ──
//
// Every socket is non-blocking. netPoll (from the loop's turn) does the work
// that is ready and answers with events; wait_ms wakes early when a socket
// has something. TLS runs on curl, with the connected socket handed to it
// (CONNECT_ONLY), so certificates are checked against the bundle the rest of
// the app uses.

int uv_errno(int e) {
    for (auto& x : kUvErrs)
        if (x.sys == e) return x.uv;
#ifdef __linux__
    return -e;
#else
    return -5;
#endif
}

enum { SK_STREAM, SK_SERVER, SK_UDP };
enum { TLS_NONE, TLS_HANDSHAKE, TLS_ON, TLS_FAILED };
enum { EV_CONN = 1, EV_CONNECT, EV_DRAIN, EV_SHUTDOWN, EV_READ, EV_SECURE, EV_MESSAGE };
constexpr int kNotYet = 1;   // connect_status while the connect is under way

struct NetSock {
    int kind = SK_STREAM;
    int fd = -1;
    int family = 0;
    bool v6only = false;
    int delayed_error = 0;       // a bind's EADDRINUSE, given by listen or connect (as libuv does)
    bool listening = false;
    bool connecting = false;
    int connect_status = kNotYet;
    bool reading = false;
    bool ended = false;          // EOF or a read error was reported
    bool shut_pending = false;
    std::string wq;              // bytes the socket has not taken yet
    size_t woff = 0;
    int tls = TLS_NONE;
    CURL* easy = nullptr;
    CURLM* multi = nullptr;
    int tls_what = 0;            // what curl waits for during the handshake
    char errbuf[CURL_ERROR_SIZE] = {0};
    std::string tls_log;         // curl's notes on the handshake (version, cipher)
    struct curl_slist* resolve = nullptr;
    bool node_verify = false;    // the check is the script's (Node's way): curl only reports it
    bool host_checked = false;   // curl checked the name in the handshake
    bool more = false;           // a read stopped short with bytes still waiting
    std::string ca_pem;          // the roots a node_verify handshake trusts ("" = the default ones)
    std::string ca_dir;          // the roots given, one file each, for a curl without blobs
    ~NetSock() {
        if (!ca_dir.empty()) vfs::remove_tree(ca_dir);
        if (multi) {
            if (easy) curl_multi_remove_handle(multi, easy);
            curl_multi_cleanup(multi);
        }
        if (easy) curl_easy_cleanup(easy);
        if (resolve) curl_slist_free_all(resolve);
        if (fd >= 0) ::close(fd);
    }
};

NetSock* find_sock(int64_t id) {
    auto it = g_run->socks.find((int)id);
    return it == g_run->socks.end() ? nullptr : it->second.get();
}

void sock_nonblock(int fd) {
    int fl = fcntl(fd, F_GETFL, 0);
    if (fl != -1) fcntl(fd, F_SETFL, fl | O_NONBLOCK);
#ifdef SO_NOSIGPIPE
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif
}

bool make_addr(const std::string& ip, int port, int family, sockaddr_storage& ss, socklen_t& len) {
    memset(&ss, 0, sizeof ss);
    if (family == 6) {
        auto* a = (sockaddr_in6*)&ss;
        a->sin6_family = AF_INET6;
        a->sin6_port = htons((uint16_t)port);
        std::string host = ip;
        size_t pct = host.find('%');
        if (pct != std::string::npos) {
            std::string scope = host.substr(pct + 1);
            host.resize(pct);
            a->sin6_scope_id = (uint32_t)atoi(scope.c_str());
        }
        if (inet_pton(AF_INET6, host.c_str(), &a->sin6_addr) != 1) return false;
        len = sizeof *a;
    } else {
        auto* a = (sockaddr_in*)&ss;
        a->sin_family = AF_INET;
        a->sin_port = htons((uint16_t)port);
        if (inet_pton(AF_INET, ip.c_str(), &a->sin_addr) != 1) return false;
        len = sizeof *a;
    }
    return true;
}

// [address, port, 'IPv4' | 'IPv6']
JSValue addr_value(JSContext* ctx, const sockaddr_storage& ss) {
    char buf[INET6_ADDRSTRLEN + 1] = {0};
    int port = 0;
    const char* fam = "IPv4";
    if (ss.ss_family == AF_INET6) {
        auto* a = (const sockaddr_in6*)&ss;
        inet_ntop(AF_INET6, &a->sin6_addr, buf, sizeof buf);
        port = ntohs(a->sin6_port);
        fam = "IPv6";
    } else {
        auto* a = (const sockaddr_in*)&ss;
        inet_ntop(AF_INET, &a->sin_addr, buf, sizeof buf);
        port = ntohs(a->sin_port);
    }
    JSValue o = JS_NewArray(ctx);
    JS_SetPropertyUint32(ctx, o, 0, JS_NewString(ctx, buf));
    JS_SetPropertyUint32(ctx, o, 1, JS_NewInt32(ctx, port));
    JS_SetPropertyUint32(ctx, o, 2, JS_NewString(ctx, fam));
    return o;
}

// The socket for an address family, made when bind or connect first needs it.
int sock_ensure(NetSock* s, int family) {
    if (s->fd >= 0) return 0;
    int fd = ::socket(family == 6 ? AF_INET6 : AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return uv_errno(errno);
    sock_nonblock(fd);
    s->fd = fd;
    s->family = family;
    return 0;
}

// tcpNew(): a handle, its socket made later.
NATIVE(n_tcp_new) {
    JsRun* r = g_run;
    int id = r->next_sock++;
    r->socks[id] = std::make_unique<NetSock>();
    return JS_NewInt32(ctx, id);
}

// tcpBind(id, ip, port, family, flags): 0 or a libuv error.
NATIVE(n_tcp_bind) {
    NetSock* s = find_sock(arg_int(ctx, argc, argv, 0, 0));
    if (!s) return JS_NewInt32(ctx, -9);
    std::string ip = arg_str(ctx, argc, argv, 1);
    int port = (int)arg_int(ctx, argc, argv, 2, 0);
    int family = (int)arg_int(ctx, argc, argv, 3, 4);
    int flags = (int)arg_int(ctx, argc, argv, 4, 0);
    sockaddr_storage ss;
    socklen_t len;
    if (!make_addr(ip, port, family, ss, len)) return JS_NewInt32(ctx, -22);
    if (s->fd >= 0 && s->family != family) return JS_NewInt32(ctx, -22);
    int st = sock_ensure(s, family);
    if (st) return JS_NewInt32(ctx, st);
    int one = 1;
    setsockopt(s->fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
#ifdef IPV6_V6ONLY
    if (family == 6) {
        int v6 = (flags & 1) ? 1 : 0;
        setsockopt(s->fd, IPPROTO_IPV6, IPV6_V6ONLY, &v6, sizeof v6);
    }
#endif
    if (::bind(s->fd, (sockaddr*)&ss, len) != 0) {
        if (errno == EADDRINUSE) s->delayed_error = uv_errno(errno);
        else return JS_NewInt32(ctx, uv_errno(errno));
    }
    return JS_NewInt32(ctx, 0);
}

// tcpConnect(id, ip, port, family): 0, then a connect event; or an error now.
NATIVE(n_tcp_connect) {
    NetSock* s = find_sock(arg_int(ctx, argc, argv, 0, 0));
    if (!s) return JS_NewInt32(ctx, -9);
    std::string ip = arg_str(ctx, argc, argv, 1);
    int port = (int)arg_int(ctx, argc, argv, 2, 0);
    int family = (int)arg_int(ctx, argc, argv, 3, 4);
    sockaddr_storage ss;
    socklen_t len;
    if (!make_addr(ip, port, family, ss, len)) return JS_NewInt32(ctx, -22);
    if (s->connecting) return JS_NewInt32(ctx, -114);
    int st = sock_ensure(s, family);
    if (st) return JS_NewInt32(ctx, st);
    s->connecting = true;
    s->connect_status = kNotYet;
    if (s->delayed_error) s->connect_status = s->delayed_error;
    else if (::connect(s->fd, (sockaddr*)&ss, len) == 0) s->connect_status = 0;
    else if (errno != EINPROGRESS && errno != EAGAIN && errno != EWOULDBLOCK) s->connect_status = uv_errno(errno);
    return JS_NewInt32(ctx, 0);
}

// tcpListen(id, backlog): 0 or a libuv error. Connections come as events.
NATIVE(n_tcp_listen) {
    NetSock* s = find_sock(arg_int(ctx, argc, argv, 0, 0));
    if (!s) return JS_NewInt32(ctx, -9);
    int backlog = (int)arg_int(ctx, argc, argv, 1, 511);
    if (s->delayed_error) return JS_NewInt32(ctx, s->delayed_error);
    if (s->fd < 0) {
        // Never bound: any port, as libuv does.
        int st = sock_ensure(s, 4);
        if (st) return JS_NewInt32(ctx, st);
    }
    if (::listen(s->fd, backlog) != 0) return JS_NewInt32(ctx, uv_errno(errno));
    s->kind = SK_SERVER;
    s->listening = true;
    return JS_NewInt32(ctx, 0);
}

// sockRead(id, on)
NATIVE(n_sock_read) {
    NetSock* s = find_sock(arg_int(ctx, argc, argv, 0, 0));
    if (!s) return JS_NewInt32(ctx, -9);
    s->reading = arg_bool(ctx, argc, argv, 1);
    return JS_NewInt32(ctx, 0);
}

// Sends what is queued. 0, or a libuv error.
int sock_flush(NetSock* s) {
    while (s->woff < s->wq.size()) {
        const char* p = s->wq.data() + s->woff;
        size_t n = s->wq.size() - s->woff;
        if (s->tls == TLS_ON) {
            size_t sent = 0;
            CURLcode rc = curl_easy_send(s->easy, p, n, &sent);
            if (rc == CURLE_AGAIN) break;
            if (rc != CURLE_OK) return -32;
            s->woff += sent;
        } else {
            ssize_t w = ::send(s->fd, p, n, MSG_NOSIGNAL);
            if (w < 0) {
                if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) break;
                return uv_errno(errno);
            }
            s->woff += (size_t)w;
        }
    }
    if (s->woff >= s->wq.size()) {
        s->wq.clear();
        s->woff = 0;
    }
    return 0;
}

// sockWrite(id, data): the bytes left queued (a drain event when they go), or
// a libuv error.
NATIVE(n_sock_write) {
    NetSock* s = find_sock(arg_int(ctx, argc, argv, 0, 0));
    if (!s || s->fd < 0) return JS_NewInt32(ctx, -9);
    std::string data;
    if (argc < 2 || !to_bytes(ctx, argv[1], data)) return JS_ThrowTypeError(ctx, "sockWrite: bad data");
    if (s->tls == TLS_FAILED) return JS_NewInt32(ctx, -32);
    s->wq.append(data);
    if (!s->connecting && s->tls != TLS_HANDSHAKE) {
        int st = sock_flush(s);
        if (st < 0) {
            s->wq.clear();
            s->woff = 0;
            return JS_NewInt32(ctx, st);
        }
    }
    return JS_NewInt64(ctx, (int64_t)(s->wq.size() - s->woff));
}

// sockShutdown(id): 0, then a shutdown event once the queue is sent.
NATIVE(n_sock_shutdown) {
    NetSock* s = find_sock(arg_int(ctx, argc, argv, 0, 0));
    if (!s || s->fd < 0) return JS_NewInt32(ctx, -107);
    s->shut_pending = true;
    return JS_NewInt32(ctx, 0);
}

// sockClose(id, reset)
NATIVE(n_sock_close) {
    JsRun* r = g_run;
    int id = (int)arg_int(ctx, argc, argv, 0, 0);
    auto it = r->socks.find(id);
    if (it == r->socks.end()) return JS_UNDEFINED;
    if (arg_bool(ctx, argc, argv, 1) && it->second->fd >= 0) {
        struct linger lg = {1, 0};
        setsockopt(it->second->fd, SOL_SOCKET, SO_LINGER, &lg, sizeof lg);
    }
    r->socks.erase(it);
    return JS_UNDEFINED;
}

// sockName(id, peer): [address, port, family] or a libuv error.
NATIVE(n_sock_name) {
    NetSock* s = find_sock(arg_int(ctx, argc, argv, 0, 0));
    if (!s) return JS_NewInt32(ctx, -9);
    if (s->fd < 0) return JS_NewInt32(ctx, -22);
    sockaddr_storage ss;
    socklen_t len = sizeof ss;
    memset(&ss, 0, sizeof ss);
    int rc = arg_bool(ctx, argc, argv, 1) ? getpeername(s->fd, (sockaddr*)&ss, &len) : getsockname(s->fd, (sockaddr*)&ss, &len);
    if (rc != 0) return JS_NewInt32(ctx, uv_errno(errno));
    return addr_value(ctx, ss);
}

// sockOpt(id, which, on, delaySeconds): which 0 is TCP_NODELAY, 1 keep-alive.
NATIVE(n_sock_opt) {
    NetSock* s = find_sock(arg_int(ctx, argc, argv, 0, 0));
    if (!s || s->fd < 0) return JS_NewInt32(ctx, 0);
    int which = (int)arg_int(ctx, argc, argv, 1, 0);
    int on = arg_bool(ctx, argc, argv, 2) ? 1 : 0;
    int rc = 0;
    if (which == 0) {
        rc = setsockopt(s->fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof on);
    } else {
        rc = setsockopt(s->fd, SOL_SOCKET, SO_KEEPALIVE, &on, sizeof on);
#ifdef TCP_KEEPIDLE
        int delay = (int)arg_int(ctx, argc, argv, 3, 0);
        if (on && delay > 0) setsockopt(s->fd, IPPROTO_TCP, TCP_KEEPIDLE, &delay, sizeof delay);
#endif
    }
    return JS_NewInt32(ctx, rc == 0 ? 0 : uv_errno(errno));
}

// ── UDP (node:dgram, libuv's uv_udp_*) ──

// The datagram socket for a family, made when bind, connect or send first
// needs it (libuv's deferred bind).
int udp_ensure(NetSock* s, int family) {
    if (s->fd >= 0) return 0;
    int fd = ::socket(family == 6 ? AF_INET6 : AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) return uv_errno(errno);
    sock_nonblock(fd);
    s->fd = fd;
    s->family = family;
    return 0;
}

// udpNew(): a handle, its socket made later.
NATIVE(n_udp_new) {
    JsRun* r = g_run;
    int id = r->next_sock++;
    auto s = std::make_unique<NetSock>();
    s->kind = SK_UDP;
    r->socks[id] = std::move(s);
    return JS_NewInt32(ctx, id);
}

// udpBind(id, ip, port, family, flags): 0 or a libuv error. flags are
// libuv's: UV_UDP_IPV6ONLY 1, UV_UDP_REUSEADDR 4, UV_UDP_REUSEPORT 64.
NATIVE(n_udp_bind) {
    NetSock* s = find_sock(arg_int(ctx, argc, argv, 0, 0));
    if (!s) return JS_NewInt32(ctx, -9);
    std::string ip = arg_str(ctx, argc, argv, 1);
    int port = (int)arg_int(ctx, argc, argv, 2, 0);
    int family = (int)arg_int(ctx, argc, argv, 3, 4);
    int flags = (int)arg_int(ctx, argc, argv, 4, 0);
    sockaddr_storage ss;
    socklen_t len;
    if (!make_addr(ip, port, family, ss, len)) return JS_NewInt32(ctx, -22);
    if (s->fd >= 0 && s->family != family) return JS_NewInt32(ctx, -22);
    int st = udp_ensure(s, family);
    if (st) return JS_NewInt32(ctx, st);
    int one = 1;
    if (flags & 4) {
        setsockopt(s->fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
#if defined(SO_REUSEPORT) && !defined(__linux__)
        setsockopt(s->fd, SOL_SOCKET, SO_REUSEPORT, &one, sizeof one);
#endif
    }
#ifdef SO_REUSEPORT
    if (flags & 64) {
        if (setsockopt(s->fd, SOL_SOCKET, SO_REUSEPORT, &one, sizeof one) != 0) return JS_NewInt32(ctx, uv_errno(errno));
    }
#else
    if (flags & 64) return JS_NewInt32(ctx, -95);   // ENOTSUP
#endif
#ifdef IPV6_V6ONLY
    if (family == 6 && (flags & 1)) setsockopt(s->fd, IPPROTO_IPV6, IPV6_V6ONLY, &one, sizeof one);
#endif
    if (::bind(s->fd, (sockaddr*)&ss, len) != 0) return JS_NewInt32(ctx, uv_errno(errno));
    s->listening = true;   // bound
    return JS_NewInt32(ctx, 0);
}

// Binds to any address and port when nothing did yet (libuv does so before
// a send or a connect).
int udp_autobind(NetSock* s, int family) {
    int st = udp_ensure(s, family);
    if (st) return st;
    if (s->listening) return 0;
    sockaddr_storage ss;
    socklen_t len;
    make_addr(family == 6 ? "::" : "0.0.0.0", 0, family, ss, len);
    if (::bind(s->fd, (sockaddr*)&ss, len) != 0) return uv_errno(errno);
    s->listening = true;
    return 0;
}

// udpConnect(id, ip, port, family): 0 or a libuv error (a datagram socket
// connects at once). udpConnect(id) disconnects it.
NATIVE(n_udp_connect) {
    NetSock* s = find_sock(arg_int(ctx, argc, argv, 0, 0));
    if (!s) return JS_NewInt32(ctx, -9);
    if (argc < 2) {
        if (s->fd < 0) return JS_NewInt32(ctx, -107);
        sockaddr_storage ss;
        memset(&ss, 0, sizeof ss);
        ss.ss_family = AF_UNSPEC;
        if (::connect(s->fd, (sockaddr*)&ss, sizeof ss) != 0 && errno != EAFNOSUPPORT) return JS_NewInt32(ctx, uv_errno(errno));
        return JS_NewInt32(ctx, 0);
    }
    std::string ip = arg_str(ctx, argc, argv, 1);
    int port = (int)arg_int(ctx, argc, argv, 2, 0);
    int family = (int)arg_int(ctx, argc, argv, 3, 4);
    sockaddr_storage ss;
    socklen_t len;
    if (!make_addr(ip, port, family, ss, len)) return JS_NewInt32(ctx, -22);
    if (s->fd >= 0 && s->family != family) return JS_NewInt32(ctx, -22);
    int st = udp_autobind(s, family);
    if (st) return JS_NewInt32(ctx, st);
    if (::connect(s->fd, (sockaddr*)&ss, len) != 0) return JS_NewInt32(ctx, uv_errno(errno));
    return JS_NewInt32(ctx, 0);
}

// udpSend(id, data, ip, port, family): the bytes sent + 1, or a libuv error.
// No ip: to the address the socket is connected to.
NATIVE(n_udp_send) {
    NetSock* s = find_sock(arg_int(ctx, argc, argv, 0, 0));
    if (!s) return JS_NewInt32(ctx, -9);
    std::string data;
    if (argc < 2 || !to_bytes(ctx, argv[1], data)) return JS_ThrowTypeError(ctx, "udpSend: bad data");
    std::string ip = arg_str(ctx, argc, argv, 2);
    int port = (int)arg_int(ctx, argc, argv, 3, 0);
    int family = (int)arg_int(ctx, argc, argv, 4, 4);
    sockaddr_storage ss;
    socklen_t len = 0;
    if (!ip.empty() && !make_addr(ip, port, family, ss, len)) return JS_NewInt32(ctx, -22);
    int st = udp_autobind(s, s->fd >= 0 ? s->family : family);
    if (st) return JS_NewInt32(ctx, st);
    for (int tries = 0;; tries++) {
        ssize_t w = ip.empty() ? ::send(s->fd, data.data(), data.size(), MSG_NOSIGNAL)
                               : ::sendto(s->fd, data.data(), data.size(), MSG_NOSIGNAL, (sockaddr*)&ss, len);
        if (w >= 0) return JS_NewInt64(ctx, (int64_t)w + 1);
        if ((errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) && tries < 100) {
            // the send buffer is full: wait for room, as libuv's queue would
            pollfd p = {s->fd, POLLOUT, 0};
            ::poll(&p, 1, 10);
            continue;
        }
        return JS_NewInt32(ctx, uv_errno(errno));
    }
}

// The interface an address names, for a multicast option ("" is any).
bool udp_iface4(const std::string& iface, in_addr& a) {
    if (iface.empty()) {
        a.s_addr = htonl(INADDR_ANY);
        return true;
    }
    return inet_pton(AF_INET, iface.c_str(), &a) == 1;
}

int udp_setopt(int fd, int level, int name, int v, bool as_char) {
    int rc;
    if (as_char) {
        unsigned char c = (unsigned char)v;
        rc = setsockopt(fd, level, name, &c, sizeof c);
    } else {
        rc = setsockopt(fd, level, name, &v, sizeof v);
    }
    return rc == 0 ? 0 : uv_errno(errno);
}

// udpOpt(id, which, value, a, b, c): 0 (or the size asked for) or a libuv
// error. which: 1 broadcast, 2 TTL, 3 multicast TTL, 4 multicast loopback,
// 5 multicast interface (a), 6/7 join/leave group a on interface b, 8/9
// join/leave group b from source a on interface c, 10/11 the receive/send
// buffer size (value 0 reads it).
NATIVE(n_udp_opt) {
    NetSock* s = find_sock(arg_int(ctx, argc, argv, 0, 0));
    if (!s) return JS_NewInt32(ctx, -9);
    int which = (int)arg_int(ctx, argc, argv, 1, 0);
    int v = (int)arg_int(ctx, argc, argv, 2, 0);
    std::string a = arg_str(ctx, argc, argv, 3), b = arg_str(ctx, argc, argv, 4), c = arg_str(ctx, argc, argv, 5);
    if (s->fd < 0) {
        if (which >= 10) return JS_NewInt32(ctx, -9);
        int st = udp_autobind(s, a.find(':') != std::string::npos ? 6 : 4);
        if (st) return JS_NewInt32(ctx, st);
    }
    bool v6 = s->family == 6;
#ifdef __SWITCH__
    const bool small = true;    // the console's BSD stack takes a byte for these
#else
    const bool small = false;
#endif
    switch (which) {
        case 1: return JS_NewInt32(ctx, udp_setopt(s->fd, SOL_SOCKET, SO_BROADCAST, v ? 1 : 0, false));
        case 2:
            if (v < 1 || v > 255) return JS_NewInt32(ctx, -22);
            return JS_NewInt32(ctx, v6 ? udp_setopt(s->fd, IPPROTO_IPV6, IPV6_UNICAST_HOPS, v, false)
                                       : udp_setopt(s->fd, IPPROTO_IP, IP_TTL, v, false));
        case 3:
            if (v < 0 || v > 255) return JS_NewInt32(ctx, -22);
            return JS_NewInt32(ctx, v6 ? udp_setopt(s->fd, IPPROTO_IPV6, IPV6_MULTICAST_HOPS, v, false)
                                       : udp_setopt(s->fd, IPPROTO_IP, IP_MULTICAST_TTL, v, small));
        case 4:
            return JS_NewInt32(ctx, v6 ? udp_setopt(s->fd, IPPROTO_IPV6, IPV6_MULTICAST_LOOP, v ? 1 : 0, false)
                                       : udp_setopt(s->fd, IPPROTO_IP, IP_MULTICAST_LOOP, v ? 1 : 0, small));
        case 5: {
            if (v6) {
                unsigned scope = 0;
                size_t pct = a.find('%');
                if (pct != std::string::npos) scope = (unsigned)atoi(a.c_str() + pct + 1);
                else {
                    in6_addr x;
                    if (inet_pton(AF_INET6, a.c_str(), &x) != 1) return JS_NewInt32(ctx, -22);
                }
                return JS_NewInt32(ctx, setsockopt(s->fd, IPPROTO_IPV6, IPV6_MULTICAST_IF, &scope, sizeof scope) == 0 ? 0 : uv_errno(errno));
            }
            in_addr x;
            if (!udp_iface4(a, x)) return JS_NewInt32(ctx, -22);
            return JS_NewInt32(ctx, setsockopt(s->fd, IPPROTO_IP, IP_MULTICAST_IF, &x, sizeof x) == 0 ? 0 : uv_errno(errno));
        }
        case 6:
        case 7: {
            bool join = which == 6;
            if (a.find(':') != std::string::npos) {
#if (defined(IPV6_JOIN_GROUP) || defined(IPV6_ADD_MEMBERSHIP)) && !defined(__SWITCH__)   // the console has no ipv6_mreq
                ipv6_mreq m;
                memset(&m, 0, sizeof m);
                if (inet_pton(AF_INET6, a.c_str(), &m.ipv6mr_multiaddr) != 1) return JS_NewInt32(ctx, -22);
                size_t pct = b.find('%');
                if (pct != std::string::npos) m.ipv6mr_interface = (unsigned)atoi(b.c_str() + pct + 1);
#ifdef IPV6_JOIN_GROUP
                int opt = join ? IPV6_JOIN_GROUP : IPV6_LEAVE_GROUP;
#else
                int opt = join ? IPV6_ADD_MEMBERSHIP : IPV6_DROP_MEMBERSHIP;
#endif
                return JS_NewInt32(ctx, setsockopt(s->fd, IPPROTO_IPV6, opt, &m, sizeof m) == 0 ? 0 : uv_errno(errno));
#else
                return JS_NewInt32(ctx, -95);
#endif
            }
            ip_mreq m;
            memset(&m, 0, sizeof m);
            if (inet_pton(AF_INET, a.c_str(), &m.imr_multiaddr) != 1 || !udp_iface4(b, m.imr_interface)) return JS_NewInt32(ctx, -22);
            return JS_NewInt32(ctx, setsockopt(s->fd, IPPROTO_IP, join ? IP_ADD_MEMBERSHIP : IP_DROP_MEMBERSHIP, &m, sizeof m) == 0 ? 0 : uv_errno(errno));
        }
        case 8:
        case 9: {
#ifdef IP_ADD_SOURCE_MEMBERSHIP
            if (b.find(':') != std::string::npos) return JS_NewInt32(ctx, -95);
            ip_mreq_source m;
            memset(&m, 0, sizeof m);
            if (inet_pton(AF_INET, a.c_str(), &m.imr_sourceaddr) != 1 || inet_pton(AF_INET, b.c_str(), &m.imr_multiaddr) != 1 ||
                !udp_iface4(c, m.imr_interface))
                return JS_NewInt32(ctx, -22);
            int opt = which == 8 ? IP_ADD_SOURCE_MEMBERSHIP : IP_DROP_SOURCE_MEMBERSHIP;
            return JS_NewInt32(ctx, setsockopt(s->fd, IPPROTO_IP, opt, &m, sizeof m) == 0 ? 0 : uv_errno(errno));
#else
            return JS_NewInt32(ctx, -95);
#endif
        }
        case 10:
        case 11: {
            int name = which == 10 ? SO_RCVBUF : SO_SNDBUF;
            if (v == 0) {
                int got = 0;
                socklen_t l = sizeof got;
                if (getsockopt(s->fd, SOL_SOCKET, name, &got, &l) != 0) return JS_NewInt32(ctx, uv_errno(errno));
                return JS_NewInt32(ctx, got);
            }
            if (setsockopt(s->fd, SOL_SOCKET, name, &v, sizeof v) != 0) return JS_NewInt32(ctx, uv_errno(errno));
            return JS_NewInt32(ctx, v);
        }
    }
    return JS_NewInt32(ctx, -22);
}

// ── TLS ──

curl_socket_t tls_open_socket(void* fd, curlsocktype, struct curl_sockaddr*) { return (curl_socket_t) * (int*)fd; }
int tls_sockopt(void*, curl_socket_t, curlsocktype) { return CURL_SOCKOPT_ALREADY_CONNECTED; }
int tls_close_socket(void*, curl_socket_t) { return 0; }   // the handle closes it
int tls_socket_cb(CURL*, curl_socket_t, int what, void* sock, void*) {
    ((NetSock*)sock)->tls_what = what == CURL_POLL_REMOVE ? 0 : what;
    return 0;
}
int tls_debug(CURL*, curl_infotype type, char* data, size_t size, void* sock) {
    NetSock* s = (NetSock*)sock;
    if (type == CURLINFO_TEXT && s->tls_log.size() < 8192) s->tls_log.append(data, size);
    return 0;
}

bool ssl_is_openssl() {
    curl_version_info_data* v = curl_version_info(CURLVERSION_NOW);
    return v && v->ssl_version && strncmp(v->ssl_version, "OpenSSL", 7) == 0;
}

// A verify result as Node names it: [code, message], or empty.
struct VerifyErr {
    const char* code;
    const char* message;
};
VerifyErr verify_error(long vr) {
    if (vr == 0) return {"", ""};
    if (ssl_is_openssl()) {
        switch (vr) {
            case 2: return {"UNABLE_TO_GET_ISSUER_CERT", "unable to get issuer certificate"};
            case 7: return {"CERT_SIGNATURE_FAILURE", "certificate signature failure"};
            case 9: return {"CERT_NOT_YET_VALID", "certificate is not yet valid"};
            case 10: return {"CERT_HAS_EXPIRED", "certificate has expired"};
            case 18: return {"DEPTH_ZERO_SELF_SIGNED_CERT", "self-signed certificate"};
            case 19: return {"SELF_SIGNED_CERT_IN_CHAIN", "self-signed certificate in certificate chain"};
            case 20: return {"UNABLE_TO_GET_ISSUER_CERT_LOCALLY", "unable to get local issuer certificate"};
            case 21: return {"UNABLE_TO_VERIFY_LEAF_SIGNATURE", "unable to verify the first certificate"};
            case 23: return {"CERT_REVOKED", "certificate revoked"};
            case 24: return {"INVALID_CA", "invalid CA certificate"};
            case 26: return {"INVALID_PURPOSE", "unsupported certificate purpose"};
            case 62: return {"ERR_TLS_CERT_ALTNAME_INVALID", ""};
            default: return {"UNSPECIFIED", "unspecified certificate verification error"};
        }
    }
    // Another library (the console's ssl service): its own numbers, which
    // name no reason Node has a code for.
    return {"UNABLE_TO_VERIFY_LEAF_SIGNATURE", "unable to verify the first certificate"};
}

// The console's result as its error screens write it: 2123-0207.
std::string result_text(long vr) {
    char b[32];
    snprintf(b, sizeof b, "%04ld-%04ld", 2000 + (vr & 0x1ff), (vr >> 9) & 0x1fff);
    return b;
}

// Where the default roots are: the app's bundle, else curl's.
std::string default_ca_path() {
    std::string path = http::ca_file();
#if LIBCURL_VERSION_NUM >= 0x074600
    if (path.empty()) {
        curl_version_info_data* v = curl_version_info(CURLVERSION_NOW);
        if (v && v->cainfo) path = v->cainfo;
    }
#endif
    return path;
}

#ifdef OC_HAVE_OPENSSL
// Node's trust, in a store of this connection's own: the roots it was given,
// or the default ones. curl verifies nothing itself (verifypeer off) but
// reports what OpenSSL found, and the script turns the certificate down, or
// not, as Node does.
CURLcode tls_ossl_ctx(CURL*, void* sslctx, void* sock) {
    NetSock* s = (NetSock*)sock;
    X509_STORE* st = X509_STORE_new();
    if (!st) return CURLE_OUT_OF_MEMORY;
    if (!s->ca_pem.empty()) {
        BIO* b = BIO_new_mem_buf(s->ca_pem.data(), (int)s->ca_pem.size());
        X509* x;
        while (b && (x = PEM_read_bio_X509(b, nullptr, nullptr, nullptr)) != nullptr) {
            X509_STORE_add_cert(st, x);
            X509_free(x);
        }
        if (b) BIO_free(b);
    } else {
        std::string path = default_ca_path();
        if (path.empty() || X509_STORE_load_locations(st, path.c_str(), nullptr) != 1) X509_STORE_set_default_paths(st);
    }
    ERR_clear_error();
    SSL_CTX_set_cert_store((SSL_CTX*)sslctx, st);
    return CURLE_OK;
}
#endif

// tlsStart(id, servername, verifyPeer, verifyHost, ca, cert, key): 0, then a
// secure event; or a libuv error. Bytes written meanwhile wait for the
// handshake. verifyHost off leaves the name check to the script (a
// checkServerIdentity of its own).
NATIVE(n_tls_start) {
    NetSock* s = find_sock(arg_int(ctx, argc, argv, 0, 0));
    if (!s || s->fd < 0 || s->kind != SK_STREAM) return JS_NewInt32(ctx, -9);
    if (s->tls != TLS_NONE) return JS_NewInt32(ctx, -22);
    std::string servername = arg_str(ctx, argc, argv, 1);
    bool verify = arg_bool(ctx, argc, argv, 2);
    bool verify_host = arg_bool(ctx, argc, argv, 3);
    std::string ca, cert, key;
    bool has_ca = argc > 4 && JS_IsString(argv[4]);
    if (has_ca) ca = to_str(ctx, argv[4]);
    if (argc > 5 && JS_IsString(argv[5])) cert = to_str(ctx, argv[5]);
    if (argc > 6 && JS_IsString(argv[6])) key = to_str(ctx, argv[6]);

    sockaddr_storage ss;
    socklen_t len = sizeof ss;
    if (getpeername(s->fd, (sockaddr*)&ss, &len) != 0) return JS_NewInt32(ctx, uv_errno(errno));
    char ip[INET6_ADDRSTRLEN + 1] = {0};
    int port;
    if (ss.ss_family == AF_INET6) {
        inet_ntop(AF_INET6, &((sockaddr_in6*)&ss)->sin6_addr, ip, sizeof ip);
        port = ntohs(((sockaddr_in6*)&ss)->sin6_port);
    } else {
        inet_ntop(AF_INET, &((sockaddr_in*)&ss)->sin_addr, ip, sizeof ip);
        port = ntohs(((sockaddr_in*)&ss)->sin_port);
    }
    std::string ipurl = ss.ss_family == AF_INET6 ? "[" + std::string(ip) + "]" : std::string(ip);
    std::string host = servername.empty() ? ipurl : servername;
    std::string url = "https://" + host + ":" + std::to_string(port) + "/";

    CURL* e = curl_easy_init();
    if (!e) return JS_NewInt32(ctx, -12);
    s->easy = e;
    if (!servername.empty()) {
        // The name is for SNI and the certificate; the address is this socket's.
        s->resolve = curl_slist_append(nullptr, (servername + ":" + std::to_string(port) + ":" + ipurl).c_str());
        curl_easy_setopt(e, CURLOPT_RESOLVE, s->resolve);
    }
    curl_easy_setopt(e, CURLOPT_URL, url.c_str());
    curl_easy_setopt(e, CURLOPT_CONNECT_ONLY, 1L);
    curl_easy_setopt(e, CURLOPT_PROXY, "");
    curl_easy_setopt(e, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(e, CURLOPT_OPENSOCKETFUNCTION, tls_open_socket);
    curl_easy_setopt(e, CURLOPT_OPENSOCKETDATA, &s->fd);
    curl_easy_setopt(e, CURLOPT_SOCKOPTFUNCTION, tls_sockopt);
    curl_easy_setopt(e, CURLOPT_CLOSESOCKETFUNCTION, tls_close_socket);
    curl_easy_setopt(e, CURLOPT_ERRORBUFFER, s->errbuf);
    curl_easy_setopt(e, CURLOPT_SSL_ENABLE_ALPN, 0L);
    curl_easy_setopt(e, CURLOPT_CERTINFO, 1L);
    curl_easy_setopt(e, CURLOPT_VERBOSE, 1L);
    curl_easy_setopt(e, CURLOPT_DEBUGFUNCTION, tls_debug);
    curl_easy_setopt(e, CURLOPT_DEBUGDATA, s);
#ifdef OC_HAVE_OPENSSL
    s->node_verify = ssl_is_openssl();
#endif
    if (s->node_verify) {
        // Node's way: the handshake goes on whatever the certificate, and the
        // script decides (rejectUnauthorized, checkServerIdentity).
        s->ca_pem = has_ca ? ca : "";
        curl_easy_setopt(e, CURLOPT_SSL_VERIFYPEER, 0L);
        curl_easy_setopt(e, CURLOPT_SSL_VERIFYHOST, 0L);
#ifdef OC_HAVE_OPENSSL
        curl_easy_setopt(e, CURLOPT_SSL_CTX_FUNCTION, tls_ossl_ctx);
        curl_easy_setopt(e, CURLOPT_SSL_CTX_DATA, s);
#endif
    } else {
        // curl checks, and a certificate it turns down ends the handshake.
        curl_easy_setopt(e, CURLOPT_SSL_VERIFYPEER, verify ? 1L : 0L);
        curl_easy_setopt(e, CURLOPT_SSL_VERIFYHOST, verify && verify_host ? 2L : 0L);
        s->host_checked = verify && verify_host;
        if (has_ca) {
#if LIBCURL_VERSION_NUM >= 0x074d00
            struct curl_blob blob = {(void*)ca.data(), ca.size(), CURL_BLOB_COPY};
            curl_easy_setopt(e, CURLOPT_CAINFO, nullptr);
            curl_easy_setopt(e, CURLOPT_CAPATH, nullptr);
            curl_easy_setopt(e, CURLOPT_CAINFO_BLOB, &blob);
#else
            // One file per certificate in a folder of their own (the
            // console's TLS takes a file's first certificate).
            s->ca_dir = vfs::join(vfs::home(), "tmp/tls-ca-" + platform::random_hex(6));
            vfs::mkdirs(s->ca_dir);
            size_t at = 0, k = 0;
            const std::string kEnd = "-----END CERTIFICATE-----";
            while ((at = ca.find("-----BEGIN CERTIFICATE-----", at)) != std::string::npos) {
                size_t end = ca.find(kEnd, at);
                if (end == std::string::npos) break;
                end += kEnd.size();
                vfs::write_file(vfs::join(s->ca_dir, std::to_string(k++) + ".pem"), ca.substr(at, end - at) + "\n");
                at = end;
            }
            std::string real = vfs::real(s->ca_dir);
            curl_easy_setopt(e, CURLOPT_CAINFO, nullptr);
            curl_easy_setopt(e, CURLOPT_CAPATH, real.c_str());
#endif
        } else {
            std::string bundle = http::ca_file();
            if (!bundle.empty()) curl_easy_setopt(e, CURLOPT_CAINFO, bundle.c_str());
        }
    }
#if LIBCURL_VERSION_NUM >= 0x074700
    if (!cert.empty()) {
        struct curl_blob blob = {(void*)cert.data(), cert.size(), CURL_BLOB_COPY};
        curl_easy_setopt(e, CURLOPT_SSLCERT_BLOB, &blob);
        curl_easy_setopt(e, CURLOPT_SSLCERTTYPE, "PEM");
    }
    if (!key.empty()) {
        struct curl_blob blob = {(void*)key.data(), key.size(), CURL_BLOB_COPY};
        curl_easy_setopt(e, CURLOPT_SSLKEY_BLOB, &blob);
        curl_easy_setopt(e, CURLOPT_SSLKEYTYPE, "PEM");
    }
#else
    if (!cert.empty() || !key.empty()) return JS_NewInt32(ctx, -95);   // ENOTSUP: no PEM client certificates
#endif
    s->multi = curl_multi_init();
    if (!s->multi) return JS_NewInt32(ctx, -12);
    curl_multi_setopt(s->multi, CURLMOPT_SOCKETFUNCTION, tls_socket_cb);
    curl_multi_setopt(s->multi, CURLMOPT_SOCKETDATA, s);
    curl_multi_add_handle(s->multi, e);
    s->tls = TLS_HANDSHAKE;
    int running = 0;
    curl_multi_perform(s->multi, &running);
    return JS_NewInt32(ctx, 0);
}

// tlsInfo(id): {log, certs: [["Subject:...", ...], ...]} after the handshake:
// curl's notes (the version and cipher) and the peer's chain, leaf first.
NATIVE(n_tls_info) {
    NetSock* s = find_sock(arg_int(ctx, argc, argv, 0, 0));
    if (!s || !s->easy) return JS_UNDEFINED;
    JSValue o = JS_NewObject(ctx);
    set_str(ctx, o, "log", s->tls_log);
    JSValue certs = JS_NewArray(ctx);
    struct curl_certinfo* ci = nullptr;
    if (curl_easy_getinfo(s->easy, CURLINFO_CERTINFO, &ci) == CURLE_OK && ci) {
        for (int i = 0; i < ci->num_of_certs; i++) {
            JSValue one = JS_NewArray(ctx);
            uint32_t k = 0;
            for (struct curl_slist* l = ci->certinfo[i]; l; l = l->next) JS_SetPropertyUint32(ctx, one, k++, JS_NewString(ctx, l->data));
            JS_SetPropertyUint32(ctx, certs, (uint32_t)i, one);
        }
    }
    JS_SetPropertyStr(ctx, o, "certs", certs);
    return o;
}

// caBundle(): the PEM text of the certificates TLS trusts by default.
NATIVE(n_ca_bundle) {
    std::string path = default_ca_path();
    if (path.empty()) return JS_UNDEFINED;
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) return JS_UNDEFINED;
    std::string text;
    char buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) text.append(buf, n);
    fclose(f);
    return JS_NewStringLen(ctx, text.data(), text.size());
}

// A handshake that ended: the event.
JSValue tls_done_event(JSContext* ctx, int id, NetSock* s, CURLcode rc) {
    JSValue ev = JS_NewArray(ctx);
    JS_SetPropertyUint32(ctx, ev, 0, JS_NewInt32(ctx, id));
    JS_SetPropertyUint32(ctx, ev, 1, JS_NewInt32(ctx, EV_SECURE));
    long vr = 0;
    curl_easy_getinfo(s->easy, CURLINFO_SSL_VERIFYRESULT, &vr);
    VerifyErr ve = verify_error(vr);
    if (rc == CURLE_OK) {
        // A check curl did not enforce (node_verify, or rejectUnauthorized
        // false): what it found, for authorized and authorizationError.
        bool report = s->node_verify || ssl_is_openssl();
        JS_SetPropertyUint32(ctx, ev, 2, JS_NewInt32(ctx, 0));
        JS_SetPropertyUint32(ctx, ev, 3, JS_NewString(ctx, report ? ve.code : ""));
        JS_SetPropertyUint32(ctx, ev, 4, JS_NewString(ctx, report ? ve.message : ""));
        JS_SetPropertyUint32(ctx, ev, 5, JS_NewBool(ctx, s->host_checked));
        s->tls = TLS_ON;
        return ev;
    }
    s->tls = TLS_FAILED;
    std::string code, msg = s->errbuf[0] ? s->errbuf : curl_easy_strerror(rc);
    if (rc == CURLE_PEER_FAILED_VERIFICATION) {
        if (vr == 0 && (msg.find("subject name") != std::string::npos || msg.find("alternative") != std::string::npos ||
                        msg.find("CN") != std::string::npos))
            ve = {"ERR_TLS_CERT_ALTNAME_INVALID", ""};
        code = ve.code[0] ? ve.code : "UNABLE_TO_VERIFY_LEAF_SIGNATURE";
        std::string why = msg;
        msg = ve.message[0] ? ve.message : "";
        if (!ssl_is_openssl() && code != "ERR_TLS_CERT_ALTNAME_INVALID") {
            msg = "unable to verify the first certificate";
            if (vr) msg += " (the console's TLS: " + result_text(vr) + ")";
            else if (!why.empty()) msg += " (" + why + ")";
        }
    } else if (rc == CURLE_SEND_ERROR || rc == CURLE_RECV_ERROR || msg.find("SSL_ERROR_SYSCALL") != std::string::npos ||
               msg.find("reset") != std::string::npos || msg.find("closed") != std::string::npos) {
        code = "ECONNRESET";
        msg = "Client network socket disconnected before secure TLS connection was established";
    } else {
        // OpenSSL: "...routines::wrong version number" is ERR_SSL_WRONG_VERSION_NUMBER.
        size_t at = msg.find("routines:");
        if (at != std::string::npos) {
            size_t b = msg.find_first_not_of(':', at + 9);
            size_t e = msg.find(':', b);
            std::string reason = b == std::string::npos ? "" : msg.substr(b, e == std::string::npos ? std::string::npos : e - b);
            code = "ERR_SSL_";
            for (char ch : reason) code += ch == ' ' ? '_' : (char)toupper((unsigned char)ch);
        } else {
            code = "ERR_SSL_HANDSHAKE_FAILURE";
        }
    }
    JS_SetPropertyUint32(ctx, ev, 2, JS_NewInt32(ctx, -1));
    JS_SetPropertyUint32(ctx, ev, 3, JS_NewString(ctx, code.c_str()));
    JS_SetPropertyUint32(ctx, ev, 4, JS_NewString(ctx, msg.c_str()));
    JS_SetPropertyUint32(ctx, ev, 5, JS_FALSE);
    return ev;
}

// The sockets to watch and for what. `now` is set when one has work that
// needs no waiting (a connect that already ended, a shutdown to send).
// `soon` is set when a socket is to be looked at again shortly whatever poll
// says: one the console's ssl service holds (its bytes are not on our fd).
void sock_pollfds(JsRun* r, std::vector<pollfd>& pf, std::vector<int>& ids, bool& now, bool& soon) {
    now = false;
    soon = false;
    for (auto& kv : r->socks) {
        NetSock* s = kv.second.get();
        if (s->fd < 0) continue;
        if (s->more) now = true;
#ifdef __SWITCH__
        if (s->tls == TLS_HANDSHAKE || s->tls == TLS_ON) {
            soon = true;
            continue;
        }
#endif
        short ev = 0;
        if (s->kind == SK_UDP) {
            if (s->reading) ev = POLLIN;
        } else if (s->kind == SK_SERVER) {
            if (s->listening) ev = POLLIN;
        } else if (s->connecting) {
            if (s->connect_status != kNotYet) now = true;
            ev = POLLOUT;
        } else if (s->tls == TLS_HANDSHAKE) {
            if (s->tls_what & CURL_POLL_IN) ev |= POLLIN;
            if (s->tls_what & CURL_POLL_OUT) ev |= POLLOUT;
            if (!ev) ev = POLLIN;
        } else if (s->tls != TLS_FAILED) {
            if (s->reading && !s->ended) ev |= POLLIN;
            if (s->woff < s->wq.size()) ev |= POLLOUT;
            if (s->shut_pending && s->wq.empty()) now = true;
        }
        if (!ev) continue;
        pf.push_back({s->fd, ev, 0});
        ids.push_back(kv.first);
    }
}

// netPoll(): the events of the sockets: [id, type, ...].
NATIVE(n_net_poll) {
    JsRun* r = g_run;
    std::vector<pollfd> pf;
    std::vector<int> ids;
    bool now, soon;
    sock_pollfds(r, pf, ids, now, soon);
    if (!pf.empty()) ::poll(pf.data(), (nfds_t)pf.size(), 0);
    std::map<int, short> ready;
    for (size_t i = 0; i < pf.size(); i++) ready[ids[i]] |= pf[i].revents;

    JSValue evs = JS_NewArray(ctx);
    uint32_t n = 0;
    auto push = [&](int id, int type, std::initializer_list<JSValue> rest) {
        JSValue ev = JS_NewArray(ctx);
        JS_SetPropertyUint32(ctx, ev, 0, JS_NewInt32(ctx, id));
        JS_SetPropertyUint32(ctx, ev, 1, JS_NewInt32(ctx, type));
        uint32_t k = 2;
        for (JSValue v : rest) JS_SetPropertyUint32(ctx, ev, k++, v);
        JS_SetPropertyUint32(ctx, evs, n++, ev);
    };
    std::vector<int> all;
    for (auto& kv : r->socks) all.push_back(kv.first);
    for (int id : all) {
        NetSock* s = find_sock(id);
        if (!s || s->fd < 0) continue;
        short rv = ready.count(id) ? ready[id] : 0;
        if (s->kind == SK_UDP) {
            // Datagrams: [id, EV_MESSAGE, size, bytes, [address, port, family]],
            // or [id, EV_MESSAGE, error].
            if (!s->reading || !(rv & (POLLIN | POLLERR | POLLHUP))) continue;
            static char buf[65536];
            for (int k = 0; k < 64 && s->reading; k++) {
                sockaddr_storage from;
                socklen_t fl = sizeof from;
                memset(&from, 0, sizeof from);
                ssize_t got = ::recvfrom(s->fd, buf, sizeof buf, 0, (sockaddr*)&from, &fl);
                if (got < 0) {
                    if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)
                        push(id, EV_MESSAGE, {JS_NewInt32(ctx, uv_errno(errno))});
                    break;
                }
                push(id, EV_MESSAGE, {JS_NewInt64(ctx, (int64_t)got), new_ab(ctx, std::string(buf, (size_t)got)), addr_value(ctx, from)});
            }
            continue;
        }
        if (s->kind == SK_SERVER) {
            if (!s->listening || !(rv & (POLLIN | POLLERR | POLLHUP))) continue;
            for (int k = 0; k < 64; k++) {
                int c = ::accept(s->fd, nullptr, nullptr);
                if (c < 0) {
                    if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR && errno != ECONNABORTED)
                        push(id, EV_CONN, {JS_NewInt32(ctx, uv_errno(errno)), JS_NewInt32(ctx, 0)});
                    break;
                }
                sock_nonblock(c);
                auto ns = std::make_unique<NetSock>();
                ns->fd = c;
                ns->family = s->family;
                int nid = r->next_sock++;
                r->socks[nid] = std::move(ns);
                push(id, EV_CONN, {JS_NewInt32(ctx, 0), JS_NewInt32(ctx, nid)});
            }
            continue;
        }
        if (s->connecting) {
            int st = s->connect_status;
            if (st == kNotYet && (rv & (POLLOUT | POLLERR | POLLHUP))) {
                int e = 0;
                socklen_t l = sizeof e;
                getsockopt(s->fd, SOL_SOCKET, SO_ERROR, &e, &l);
                st = e ? uv_errno(e) : 0;
            }
            if (st != kNotYet) {
                s->connecting = false;
                push(id, EV_CONNECT, {JS_NewInt32(ctx, st)});
            }
            continue;
        }
        if (s->tls == TLS_HANDSHAKE) {
            int running = 0;
            curl_multi_perform(s->multi, &running);
            CURLMsg* m;
            int left;
            while ((m = curl_multi_info_read(s->multi, &left)))
                if (m->msg == CURLMSG_DONE) {
                    JSValue ev = tls_done_event(ctx, id, s, m->data.result);
                    JS_SetPropertyUint32(ctx, evs, n++, ev);
                }
            if (s->tls != TLS_ON) continue;
            rv |= POLLIN | POLLOUT;
        }
        if (s->tls == TLS_FAILED) continue;
        if (s->woff < s->wq.size() && (s->tls == TLS_ON || (rv & (POLLOUT | POLLERR | POLLHUP)))) {
            int st = sock_flush(s);
            if (st < 0) {
                s->wq.clear();
                s->woff = 0;
                push(id, EV_DRAIN, {JS_NewInt32(ctx, st)});
            } else if (s->wq.empty()) {
                push(id, EV_DRAIN, {JS_NewInt32(ctx, 0)});
            }
        }
        if (s->shut_pending && s->wq.empty()) {
            s->shut_pending = false;
            int st = ::shutdown(s->fd, SHUT_WR) == 0 ? 0 : uv_errno(errno);
            push(id, EV_SHUTDOWN, {JS_NewInt32(ctx, st)});
        }
        if (s->reading && !s->ended && (s->tls == TLS_ON || (rv & (POLLIN | POLLERR | POLLHUP)))) {
            std::string got;
            int end = 0;
            char buf[65536];
            s->more = false;
            while (true) {
                if (got.size() >= ((size_t)1 << 20)) {
                    s->more = true;   // the rest next turn
                    break;
                }
                if (s->tls == TLS_ON) {
                    size_t k = 0;
                    CURLcode rc = curl_easy_recv(s->easy, buf, sizeof buf, &k);
                    if (rc == CURLE_AGAIN) break;
                    if (rc != CURLE_OK) {
                        end = -104;
                        break;
                    }
                    if (k == 0) {
                        end = -4095;
                        break;
                    }
                    got.append(buf, k);
                } else {
                    ssize_t k = ::recv(s->fd, buf, sizeof buf, 0);
                    if (k < 0) {
                        if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) break;
                        end = uv_errno(errno);
                        break;
                    }
                    if (k == 0) {
                        end = -4095;
                        break;
                    }
                    got.append(buf, (size_t)k);
                }
            }
            if (!got.empty()) push(id, EV_READ, {JS_NewInt64(ctx, (int64_t)got.size()), new_ab(ctx, got)});
            if (end) {
                s->ended = true;
                push(id, EV_READ, {JS_NewInt32(ctx, end)});
            }
        }
    }
    return evs;
}

// ── DNS ──

int eai_uv(int rc) {
    switch (rc) {
#ifdef EAI_ADDRFAMILY
        case EAI_ADDRFAMILY: return -3000;
#endif
        case EAI_AGAIN: return -3001;
        case EAI_BADFLAGS: return -3002;
        case EAI_FAIL: return -3004;
        case EAI_FAMILY: return -3005;
        case EAI_MEMORY: return -3006;
#if defined(EAI_NODATA) && EAI_NODATA != EAI_NONAME
        case EAI_NODATA: return -3007;
#endif
        case EAI_NONAME: return -3008;
#ifdef EAI_OVERFLOW
        case EAI_OVERFLOW: return -3009;
#endif
        case EAI_SERVICE: return -3010;
        case EAI_SOCKTYPE: return -3011;
#ifdef EAI_SYSTEM
        case EAI_SYSTEM: return uv_errno(errno);
#endif
        default: return -3004;
    }
}

// dnsServers(): [[address...], per-try timeout in ms or 0, hosts file], what
// c-ares would start with. The console has no hosts file.
NATIVE(n_dns_servers) {
    int timeout = 0;
    std::vector<std::string> list = platform::dns_servers(&timeout);
    JSValue arr = JS_NewArray(ctx);
    for (size_t i = 0; i < list.size(); i++) JS_SetPropertyUint32(ctx, arr, (uint32_t)i, JS_NewString(ctx, list[i].c_str()));
    std::string hosts;
#ifndef __SWITCH__
    if (FILE* f = fopen("/etc/hosts", "r")) {
        char buf[4096];
        size_t got;
        while ((got = fread(buf, 1, sizeof buf, f)) > 0 && hosts.size() < (1 << 20)) hosts.append(buf, got);
        fclose(f);
    }
#endif
    JSValue out = JS_NewArray(ctx);
    JS_SetPropertyUint32(ctx, out, 0, arr);
    JS_SetPropertyUint32(ctx, out, 1, JS_NewInt32(ctx, timeout));
    JS_SetPropertyUint32(ctx, out, 2, JS_NewStringLen(ctx, hosts.data(), hosts.size()));
    return out;
}

// dnsLookup(host, family, hints): [[address, family]...] or a libuv error.
// hints are Node's: ADDRCONFIG 1024, V4MAPPED 2048, ALL 256.
NATIVE(n_dns_lookup) {
    std::string host = arg_str(ctx, argc, argv, 0);
    int family = (int)arg_int(ctx, argc, argv, 1, 0);
    int hints = (int)arg_int(ctx, argc, argv, 2, 0);
    struct addrinfo h;
    memset(&h, 0, sizeof h);
    h.ai_family = family == 4 ? AF_INET : family == 6 ? AF_INET6 : AF_UNSPEC;
    h.ai_socktype = SOCK_STREAM;
#ifdef AI_ADDRCONFIG
    if (hints & 1024) h.ai_flags |= AI_ADDRCONFIG;
#endif
#ifdef AI_V4MAPPED
    if (hints & 2048) h.ai_flags |= AI_V4MAPPED;
#endif
#ifdef AI_ALL
    if (hints & 256) h.ai_flags |= AI_ALL;
#endif
    struct addrinfo* res = nullptr;
    int rc = getaddrinfo(host.c_str(), nullptr, &h, &res);
    if (rc != 0) return JS_NewInt32(ctx, eai_uv(rc));
    JSValue out = JS_NewArray(ctx);
    uint32_t n = 0;
    for (struct addrinfo* a = res; a; a = a->ai_next) {
        char buf[INET6_ADDRSTRLEN + 1] = {0};
        int fam;
        if (a->ai_family == AF_INET) {
            inet_ntop(AF_INET, &((sockaddr_in*)a->ai_addr)->sin_addr, buf, sizeof buf);
            fam = 4;
        } else if (a->ai_family == AF_INET6) {
            inet_ntop(AF_INET6, &((sockaddr_in6*)a->ai_addr)->sin6_addr, buf, sizeof buf);
            fam = 6;
        } else {
            continue;
        }
        JSValue p = JS_NewArray(ctx);
        JS_SetPropertyUint32(ctx, p, 0, JS_NewString(ctx, buf));
        JS_SetPropertyUint32(ctx, p, 1, JS_NewInt32(ctx, fam));
        JS_SetPropertyUint32(ctx, out, n++, p);
    }
    freeaddrinfo(res);
    return out;
}

// dnsLookupService(address, port): [hostname, service] or a libuv error.
NATIVE(n_dns_lookup_service) {
    std::string ip = arg_str(ctx, argc, argv, 0);
    int port = (int)arg_int(ctx, argc, argv, 1, 0);
    sockaddr_storage ss;
    socklen_t len;
    if (!make_addr(ip, port, ip.find(':') != std::string::npos ? 6 : 4, ss, len)) return JS_NewInt32(ctx, -22);
    char host[1025] = {0}, serv[64] = {0};
    int rc = getnameinfo((sockaddr*)&ss, len, host, sizeof host, serv, sizeof serv, NI_NAMEREQD);
    if (rc != 0) return JS_NewInt32(ctx, eai_uv(rc));
    JSValue o = JS_NewArray(ctx);
    JS_SetPropertyUint32(ctx, o, 0, JS_NewString(ctx, host));
    JS_SetPropertyUint32(ctx, o, 1, JS_NewString(ctx, serv));
    return o;
}

struct Native {
    const char* name;
    JSCFunction* fn;
    int len;
};
const Native kNatives[] = {
    {"runMicrotasks", n_run_microtasks, 0}, {"write", n_write, 2},          {"stdin", n_stdin, 0},          {"isatty", n_isatty, 1},
    {"cwd", n_cwd, 0},              {"chdir", n_chdir, 1},          {"env", n_env, 0},
    {"readFile", n_read_file, 1},   {"writeFile", n_write_file, 3}, {"stat", n_stat, 2},
    {"readdir", n_readdir, 1},      {"mkdir", n_mkdir, 2},          {"rm", n_rm, 4},
    {"rename", n_rename, 2},        {"copyFile", n_copy_file, 3},   {"cpTree", n_cp_tree, 2},
    {"realpath", n_realpath, 1},    {"utimes", n_utimes, 3},        {"open", n_open, 2},
    {"read", n_read, 5},            {"writefd", n_writefd, 3},      {"close", n_close, 1},
    {"fsize", n_fsize, 1},          {"exec", n_exec, 2},            {"fetch", n_fetch, 5},
    {"hash", n_hash, 2},            {"randomBytes", n_random_bytes, 1}, {"scryptMix", n_scrypt_mix, 3},
    {"utf8Encode", n_utf8_encode, 1}, {"utf8Decode", n_utf8_decode, 1},
    {"now", n_now, 0},              {"monoNs", n_mono_ns, 0},       {"exit", n_exit, 1},
    {"evalScript", n_eval_script, 3}, {"loadBuiltin", n_load_builtin, 1}, {"sysinfo", n_sysinfo, 0},
    {"classId", n_class_id, 1},     {"errorFrames", n_error_frames, 1},
    {"proxyDetails", n_proxy_details, 1}, {"promiseState", n_promise_state, 1},
    {"zNew", n_z_new, 6},           {"zWrite", n_z_write, 8},       {"zParams", n_z_params, 3},
    {"zReset", n_z_reset, 1},       {"zClose", n_z_close, 1},       {"crc32", n_crc32, 2},
    {"udpNew", n_udp_new, 0},       {"udpBind", n_udp_bind, 5},     {"udpConnect", n_udp_connect, 4},
    {"udpSend", n_udp_send, 5},     {"udpOpt", n_udp_opt, 6},
    {"tcpNew", n_tcp_new, 0},       {"tcpBind", n_tcp_bind, 5},     {"tcpConnect", n_tcp_connect, 4},
    {"tcpListen", n_tcp_listen, 2}, {"sockRead", n_sock_read, 2},   {"sockWrite", n_sock_write, 2},
    {"sockShutdown", n_sock_shutdown, 1}, {"sockClose", n_sock_close, 2}, {"sockName", n_sock_name, 2},
    {"sockOpt", n_sock_opt, 4},     {"tlsStart", n_tls_start, 7},   {"tlsInfo", n_tls_info, 1},
    {"caBundle", n_ca_bundle, 0},   {"vmContext", n_vm_context, 0}, {"vmEval", n_vm_eval, 7}, {"asyncContext", n_async_context, 0}, {"setAsyncContext", n_set_async_context, 1},   {"netPoll", n_net_poll, 0},     {"dnsLookup", n_dns_lookup, 3}, {"dnsServers", n_dns_servers, 0}, {"dnsLookupService", n_dns_lookup_service, 2},
};

// ── The runtime ──

int interrupt_handler(JSRuntime*, void* op) {
    JsRun* r = (JsRun*)op;
    if (r->exiting) return 0;
    if (r->vm_deadline_on && std::chrono::steady_clock::now() >= r->vm_deadline) {
        r->vm_timed_out = true;   // vm's timeout: the run stops, uncatchable, as V8 terminates it
        return 1;
    }
    if (r->pending || !r->c->alive()) {
        r->interrupted = true;
        return 1;
    }
    return 0;
}

void rejection_tracker(JSContext* ctx, JSValueConst promise, JSValueConst reason, JS_BOOL handled, void* op) {
    JsRun* r = (JsRun*)op;
    if (!handled) {
        r->rejections.push_back({JS_DupValue(ctx, promise), JS_DupValue(ctx, reason)});
        return;
    }
    for (size_t i = 0; i < r->rejections.size(); i++)
        if (JS_VALUE_GET_PTR(r->rejections[i].promise) == JS_VALUE_GET_PTR(promise)) {
            JS_FreeValue(ctx, r->rejections[i].promise);
            JS_FreeValue(ctx, r->rejections[i].reason);
            r->rejections.erase(r->rejections.begin() + (long)i);
            break;
        }
}

// ES modules: the library resolves and loads them (resolveModule and
// moduleSource in bootstrap.js); this side compiles them.
struct Hooks {
    JSValue obj = JS_UNDEFINED;
};
thread_local Hooks* g_hooks = nullptr;

char* module_normalize(JSContext* ctx, const char* base, const char* name, void*) {
    JSValue fn = JS_GetPropertyStr(ctx, g_hooks->obj, "resolveModule");
    JSValue args[2] = {JS_NewString(ctx, base), JS_NewString(ctx, name)};
    JSValue res = JS_Call(ctx, fn, g_hooks->obj, 2, args);
    JS_FreeValue(ctx, fn);
    JS_FreeValue(ctx, args[0]);
    JS_FreeValue(ctx, args[1]);
    if (JS_IsException(res)) return nullptr;
    std::string s = to_str(ctx, res);
    JS_FreeValue(ctx, res);
    char* out = (char*)js_malloc(ctx, s.size() + 1);
    if (!out) return nullptr;
    memcpy(out, s.c_str(), s.size() + 1);
    return out;
}

bool call_hook(JSContext* ctx, const char* name, int argc, JSValueConst* argv, JSValue* result = nullptr);

JSModuleDef* module_loader(JSContext* ctx, const char* name, void*) {
    JSValue fn = JS_GetPropertyStr(ctx, g_hooks->obj, "moduleSource");
    JSValue arg = JS_NewString(ctx, name);
    JSValue src = JS_Call(ctx, fn, g_hooks->obj, 1, &arg);
    JS_FreeValue(ctx, fn);
    JS_FreeValue(ctx, arg);
    if (JS_IsException(src)) return nullptr;
    std::string code = to_str(ctx, src);
    JS_FreeValue(ctx, src);
    JSValue func = JS_Eval(ctx, code.c_str(), code.size(), name, JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY);
    if (JS_IsException(func)) return nullptr;
    JSModuleDef* m = (JSModuleDef*)JS_VALUE_GET_PTR(func);
    // import.meta: hooks.moduleMeta(name, meta) fills it in.
    JSValue meta = JS_GetImportMeta(ctx, m);
    if (!JS_IsException(meta)) {
        JSValue args[2] = {JS_NewString(ctx, name), meta};
        if (!call_hook(ctx, "moduleMeta", 2, args)) JS_FreeValue(ctx, JS_GetException(ctx));
        JS_FreeValue(ctx, args[0]);
        JS_FreeValue(ctx, meta);
    }
    JS_FreeValue(ctx, func);
    return m;
}

// Calls hooks.<name>(args...). False when it threw (the exception is left).
bool call_hook(JSContext* ctx, const char* name, int argc, JSValueConst* argv, JSValue* result) {
    JSValue fn = JS_GetPropertyStr(ctx, g_hooks->obj, name);
    JSValue res = JS_Call(ctx, fn, g_hooks->obj, argc, argv);
    JS_FreeValue(ctx, fn);
    if (JS_IsException(res)) return false;
    if (result) *result = res;
    else JS_FreeValue(ctx, res);
    return true;
}

// After a hook or a job threw: process.exit and interrupts end the run;
// anything else is an uncaught exception for the library to report.
// False when the run must end.
bool handle_exception(JsRun* r) {
    JSContext* ctx = r->ctx;
    JSValue ex = JS_GetException(ctx);
    if (r->exiting || r->interrupted) {
        JS_FreeValue(ctx, ex);
        return false;
    }
    JSValue res = JS_UNDEFINED;
    bool ok = call_hook(ctx, "uncaught", 1, &ex, &res);
    JS_FreeValue(ctx, ex);
    if (!ok) {
        JS_FreeValue(ctx, JS_GetException(ctx));
        if (!r->exiting) {
            r->exiting = true;
            r->exit_code = 7;   // Node: an error in the uncaught exception handler
        }
        return false;
    }
    bool go_on = JS_ToBool(ctx, res) > 0;   // a process.on('uncaughtException') took it
    JS_FreeValue(ctx, res);
    return go_on;
}

bool run_jobs(JsRun* r) {
    while (JS_IsJobPending(r->rt)) {
        JSContext* c2 = nullptr;
        if (JS_ExecutePendingJob(r->rt, &c2) < 0 && !handle_exception(r)) return false;
    }
    return true;
}

// Promises rejected with no handler once the jobs ran: Node's default
// (--unhandled-rejections=throw) reports them as uncaught.
bool check_rejections(JsRun* r) {
    while (!r->rejections.empty()) {
        Rejection rj = r->rejections.front();
        r->rejections.erase(r->rejections.begin());
        JSValue args[2] = {rj.reason, rj.promise};
        JSValue res = JS_UNDEFINED;
        bool ok = call_hook(r->ctx, "rejection", 2, args, &res);
        JS_FreeValue(r->ctx, rj.promise);
        JS_FreeValue(r->ctx, rj.reason);
        if (!ok) {
            if (!handle_exception(r)) return false;
            continue;
        }
        bool go_on = JS_ToBool(r->ctx, res) > 0;
        JS_FreeValue(r->ctx, res);
        if (!go_on) return false;
        if (!run_jobs(r)) return false;
    }
    return true;
}

// Sleeps until the next timer or until a socket has something, looking at
// the shell's stop every 20 ms.
bool wait_ms(JsRun* r, double ms) {
    auto until = std::chrono::steady_clock::now() + std::chrono::microseconds((int64_t)(ms * 1000));
    std::vector<pollfd> pf;
    std::vector<int> ids;
    while (std::chrono::steady_clock::now() < until) {
        if (!r->c->alive()) {
            r->interrupted = true;
            return false;
        }
        auto left = std::min<std::chrono::steady_clock::duration>(until - std::chrono::steady_clock::now(), std::chrono::milliseconds(20));
        pf.clear();
        ids.clear();
        bool now = false, soon = false;
        if (!r->socks.empty()) sock_pollfds(r, pf, ids, now, soon);
        if (now) return true;
        if (soon) left = std::min<std::chrono::steady_clock::duration>(left, std::chrono::milliseconds(10));
        if (pf.empty()) {
            std::this_thread::sleep_for(left);
            if (soon) return true;
            continue;
        }
        int ms_left = (int)std::chrono::duration_cast<std::chrono::milliseconds>(left).count();
        if (::poll(pf.data(), (nfds_t)pf.size(), std::max(ms_left, 1)) > 0 || soon) return true;
    }
    return true;
}

void event_loop(JsRun* r) {
    JSContext* ctx = r->ctx;
    for (;;) {
        if (!run_jobs(r) || !check_rejections(r) || r->exiting || r->interrupted) return;
        JSValue nv = JS_UNDEFINED;
        if (!call_hook(ctx, "next", 0, nullptr, &nv)) {
            if (!handle_exception(r)) return;
            continue;
        }
        double delay = -1;
        JS_ToFloat64(ctx, &delay, nv);
        JS_FreeValue(ctx, nv);
        if (delay < 0) {
            // Nothing left: 'beforeExit' may schedule more.
            JSValue more = JS_UNDEFINED;
            if (!call_hook(ctx, "beforeExit", 0, nullptr, &more)) {
                if (!handle_exception(r)) return;
                continue;
            }
            bool again = JS_ToBool(ctx, more) > 0;
            JS_FreeValue(ctx, more);
            if (!again) return;
            continue;
        }
        if (delay > 0 && !wait_ms(r, delay)) return;
        if (!call_hook(ctx, "run", 0, nullptr) && !handle_exception(r)) return;
    }
}

}  // namespace

namespace oc::nxsh {

void register_http2(JSContext* ctx, JSValue nx);  // nxsh_http2.cpp

int c_js(Cmd& c) {
    JsRun* outer = g_run;
    Hooks* outer_hooks = g_hooks;

    JsRun run;
    run.c = &c;
    run.cwd = c.sh->cwd;
    Hooks hooks;
    g_run = &run;
    g_hooks = &hooks;

    int status = 1;
    JSRuntime* rt = JS_NewRuntime2(&kMallocFuncs, &run);
    JSContext* ctx = rt ? JS_NewContext(rt) : nullptr;
    if (!rt || !ctx) {
        c.fail("not enough memory to start", 1);
        run.exit_code = 1;
    } else {
        run.rt = rt;
        run.ctx = ctx;
        JS_SetMemoryLimit(rt, kMemoryCap);
        // The stack the shell has left, less a margin for the shell itself.
        size_t stack = 256 << 10;
        Shell* sh = c.sh;
        if (sh->stack_base) {
            char probe = 0;
            size_t used = (size_t)(sh->stack_base - &probe);
            if (sh->stack_limit > used + (96 << 10)) stack = sh->stack_limit - used - (96 << 10);
        }
        JS_SetMaxStackSize(rt, stack);
        JS_UpdateStackTop(rt);
        JS_SetInterruptHandler(rt, interrupt_handler, &run);
        JS_SetHostPromiseRejectionTracker(rt, rejection_tracker, &run);
        JS_SetModuleLoaderFunc(rt, module_normalize, module_loader, nullptr);
        JS_SetLazyErrorStack(ctx, true);   // `stack` is built as V8 does, in bootstrap.js

        // bootstrap.js evaluates to a function (nx, argv) => hooks.
        std::string boot;
        if (!read_node_lib("bootstrap", boot)) {
            c.fail("its library (romfs:/js/node) is missing", 1);
            run.exit_code = 1;
        } else {
            JSValue fn = JS_Eval(ctx, boot.c_str(), boot.size(), "node:internal/bootstrap", JS_EVAL_TYPE_GLOBAL);
            JSValue nx = JS_NewObject(ctx);
            for (auto& n : kNatives) JS_SetPropertyStr(ctx, nx, n.name, JS_NewCFunction(ctx, n.fn, n.name, n.len));
            register_http2(ctx, nx);
            JSValue argv = JS_NewArray(ctx);
            for (size_t i = 0; i < c.args.size(); i++)
                JS_SetPropertyUint32(ctx, argv, (uint32_t)i, JS_NewStringLen(ctx, c.args[i].data(), c.args[i].size()));
            if (JS_IsException(fn)) {
                JSValue ex = JS_GetException(ctx);
                c.fail("its library failed to load: " + to_str(ctx, ex), 1);
                run.exit_code = 1;
                JS_FreeValue(ctx, ex);
            } else {
                JSValue args[2] = {nx, argv};
                hooks.obj = JS_Call(ctx, fn, JS_UNDEFINED, 2, args);
                if (JS_IsException(hooks.obj)) {
                    JSValue ex = JS_GetException(ctx);
                    if (!run.exiting && !run.interrupted) {
                        JSValue st = JS_GetPropertyStr(ctx, ex, "stack");
                        c.fail("its library failed to start: " + to_str(ctx, ex) + "\n" + to_str(ctx, st), 1);
                        run.exit_code = 1;
                        JS_FreeValue(ctx, st);
                    }
                    JS_FreeValue(ctx, ex);
                    hooks.obj = JS_UNDEFINED;
                } else {
                    // The program: a script, -e/-p code, a module, or stdin.
                    if (!call_hook(ctx, "main", 0, nullptr)) {
                        if (handle_exception(&run)) event_loop(&run);
                    } else {
                        event_loop(&run);
                    }
                    if (!run.interrupted) {
                        // 'exit' handlers; the status they settle on.
                        JSValue code = JS_NewInt32(ctx, run.exiting ? run.exit_code : -1);
                        JSValue res = JS_UNDEFINED;
                        bool was_exiting = run.exiting;
                        run.exiting = false;
                        if (call_hook(ctx, "exit", 1, &code, &res)) {
                            int32_t v = 0;
                            JS_ToInt32(ctx, &v, res);
                            if (!run.exiting) run.exit_code = v;
                            JS_FreeValue(ctx, res);
                        } else {
                            JS_FreeValue(ctx, JS_GetException(ctx));
                            if (!run.exiting && !was_exiting) run.exit_code = 7;
                        }
                        run.exiting = true;
                    }
                }
            }
            JS_FreeValue(ctx, fn);
            JS_FreeValue(ctx, nx);
            JS_FreeValue(ctx, argv);
        }
        status = run.interrupted ? 130 : (run.exit_code & 0xff);

        for (auto& rj : run.rejections) {
            JS_FreeValue(ctx, rj.promise);
            JS_FreeValue(ctx, rj.reason);
        }
        run.rejections.clear();
        JS_FreeValue(ctx, hooks.obj);
        hooks.obj = JS_UNDEFINED;
        JS_FreeContext(ctx);
        JS_FreeRuntime(rt);
    }
    for (auto& f : run.fds) ::fclose(f.second);
    free_all_blocks(&run);   // anything QuickJS still held (a cycle, an exit mid-call)

    g_run = outer;
    g_hooks = outer_hooks;
    for (auto& vp : run.written) vfs::written(vp);
    if (run.pending) std::rethrow_exception(run.pending);
    return status;
}

}  // namespace oc::nxsh
