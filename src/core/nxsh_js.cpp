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

#include <zlib.h>
#ifdef OC_HAVE_ZSTD
#include <zstd.h>
#include <zstd_errors.h>
#endif

using namespace oc;
using namespace oc::nxsh;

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
    int next_z = 1;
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

// evalScript(source, filename): runs it as a classic script; its value.
NATIVE(n_eval_script) {
    std::string src = arg_str(ctx, argc, argv, 0), name = arg_str(ctx, argc, argv, 1);
    return JS_Eval(ctx, src.c_str(), src.size(), name.c_str(), JS_EVAL_TYPE_GLOBAL);
}

// loadBuiltin(name): the source of romfs/js/node/<name>.js, or undefined.
NATIVE(n_load_builtin) {
    std::string name = arg_str(ctx, argc, argv, 0);
    for (char ch : name)
        if (!isalnum((unsigned char)ch) && ch != '_') return JS_UNDEFINED;
    std::string src;
    if (!vfs::read_file("romfs:/js/node/" + name + ".js", src)) return JS_UNDEFINED;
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

struct Native {
    const char* name;
    JSCFunction* fn;
    int len;
};
const Native kNatives[] = {
    {"write", n_write, 2},          {"stdin", n_stdin, 0},          {"isatty", n_isatty, 1},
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
    {"evalScript", n_eval_script, 2}, {"loadBuiltin", n_load_builtin, 1}, {"sysinfo", n_sysinfo, 0},
    {"classId", n_class_id, 1},     {"errorFrames", n_error_frames, 1},
    {"proxyDetails", n_proxy_details, 1}, {"promiseState", n_promise_state, 1},
    {"zNew", n_z_new, 6},           {"zWrite", n_z_write, 8},       {"zParams", n_z_params, 3},
    {"zReset", n_z_reset, 1},       {"zClose", n_z_close, 1},       {"crc32", n_crc32, 2},
};

// ── The runtime ──

int interrupt_handler(JSRuntime*, void* op) {
    JsRun* r = (JsRun*)op;
    if (r->exiting) return 0;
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
    // import.meta: url, filename, dirname.
    JSValue meta = JS_GetImportMeta(ctx, m);
    if (!JS_IsException(meta)) {
        std::string n = name;
        bool file = !n.empty() && n[0] == '/';
        set_str(ctx, meta, "url", file ? "file://" + n : n);
        if (file) {
            set_str(ctx, meta, "filename", n);
            set_str(ctx, meta, "dirname", vfs::dirname(n));
        }
        JSValue mf = JS_GetPropertyStr(ctx, g_hooks->obj, "metaResolve");
        JSValue nm = JS_NewString(ctx, name);
        JSValue bound = JS_Call(ctx, mf, g_hooks->obj, 1, &nm);
        JS_FreeValue(ctx, mf);
        JS_FreeValue(ctx, nm);
        if (JS_IsException(bound)) JS_FreeValue(ctx, JS_GetException(ctx));
        else JS_SetPropertyStr(ctx, meta, "resolve", bound);
        JS_FreeValue(ctx, meta);
    }
    JS_FreeValue(ctx, func);
    return m;
}

// Calls hooks.<name>(args...). False when it threw (the exception is left).
bool call_hook(JSContext* ctx, const char* name, int argc, JSValueConst* argv, JSValue* result = nullptr) {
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

// Sleeps until the next timer, looking at the shell's stop every 20 ms.
bool wait_ms(JsRun* r, double ms) {
    auto until = std::chrono::steady_clock::now() + std::chrono::microseconds((int64_t)(ms * 1000));
    while (std::chrono::steady_clock::now() < until) {
        if (!r->c->alive()) {
            r->interrupted = true;
            return false;
        }
        auto left = until - std::chrono::steady_clock::now();
        std::this_thread::sleep_for(std::min<std::chrono::steady_clock::duration>(left, std::chrono::milliseconds(20)));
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
        if (!vfs::read_file("romfs:/js/node/bootstrap.js", boot)) {
            c.fail("its library (romfs:/js/node) is missing", 1);
            run.exit_code = 1;
        } else {
            JSValue fn = JS_Eval(ctx, boot.c_str(), boot.size(), "node:internal/bootstrap", JS_EVAL_TYPE_GLOBAL);
            JSValue nx = JS_NewObject(ctx);
            for (auto& n : kNatives) JS_SetPropertyStr(ctx, nx, n.name, JS_NewCFunction(ctx, n.fn, n.name, n.len));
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
