// nxsh_lua.cpp — the `lua` command: Lua 5.4 (src/third_party/lua), run inside
// the app. See nxlua.h for what is sent where.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE   // fopencookie() in newlib
#endif
#define NXLUA_GLUE
#include <algorithm>
#include <climits>   // LLONG_MAX for luaconf.h (devkitA64's <limits.h> hides it from C++)
extern "C" {
#include "../third_party/lua/lua.h"
#include "../third_party/lua/lauxlib.h"
#include "../third_party/lua/nxlua.h"
}

#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <csetjmp>
#include <cstring>
#include <exception>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "../platform/platform.hpp"
#include "nxsh.hpp"
#include "nxsh_cmd.hpp"
#include "util.hpp"
#include "vfs.hpp"

using namespace oc;
using namespace oc::nxsh;

extern "C" {
__thread FILE* nxlua_stdin = nullptr;
__thread FILE* nxlua_stdout = nullptr;
__thread FILE* nxlua_stderr = nullptr;
}

namespace {

// What one run may allocate: past this, Lua reports "not enough memory".
constexpr size_t kMemoryCap = (size_t)256 << 20;
// Instructions between two looks at whether the command was stopped.
constexpr int kHookCount = 10000;

struct alignas(16) Block {
    Block* prev;
    Block* next;
    size_t size;
};

struct Stream {
    enum Kind { In, Out, Err, Str, Buf, Null } kind;
    std::string data;   // Str: what is read. Buf: what is written (io.popen(cmd, "w"))
    size_t pos = 0;
    std::string cmd;    // Buf: the command it goes to
    int exit_status = 0;   // Str from io.popen(cmd): how cmd ended
};

struct Run {
    Cmd* c = nullptr;
    lua_State* L = nullptr;              // the main thread
    std::jmp_buf jb;
    int exit_code = 0;
    Block blocks{&blocks, &blocks, 0};
    size_t bytes = 0;
    std::exception_ptr pending;          // Denied, thrown again once Lua is out
    std::string stop_message;            // the error the hook raises
    std::set<FILE*> files;               // opened by Lua, closed at the end
    std::map<FILE*, Stream*> pipes;      // io.popen's streams
    std::map<FILE*, std::string> temps;  // io.tmpfile's files, removed when closed
    std::set<std::string> written;       // files written, for vfs::written
    std::vector<Stream*> streams;
    std::map<std::string, std::string> env_cache;   // what os.getenv returned
};

thread_local Run* g_run = nullptr;

// ── Allocations ──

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
void free_all_blocks(Run* r) {
    Block* b = r->blocks.next;
    while (b != &r->blocks) {
        Block* n = b->next;
        ::free(b);
        b = n;
    }
    r->blocks.next = r->blocks.prev = &r->blocks;
    r->bytes = 0;
}

// ── Streams: the command's stdin, stdout and stderr, and pipes ──

ssize_t s_read(void* ck, char* buf, size_t n) {
    Stream* s = (Stream*)ck;
    const std::string* src = &s->data;
    if (s->kind == Stream::In) {
        Cmd* c = g_run->c;
        if (!c->in || !c->has_in) return 0;
        src = c->in;
    } else if (s->kind != Stream::Str) {
        return 0;
    }
    if (s->pos >= src->size()) return 0;
    size_t k = std::min(n, src->size() - s->pos);
    memcpy(buf, src->data() + s->pos, k);
    s->pos += k;
    return (ssize_t)k;
}

ssize_t s_write(void* ck, const char* buf, size_t n) {
    Stream* s = (Stream*)ck;
    Cmd* c = g_run->c;
    switch (s->kind) {
        case Stream::Out:
            // Like a real process: what reaches the stream now lands after
            // whatever went to stderr before it.
            live_out(*c).append(buf, n);
            c->flush();
            break;
        case Stream::Err: live_err(*c, std::string(buf, n)); break;
        case Stream::Buf: s->data.append(buf, n); break;
        default: break;
    }
    return (ssize_t)n;
}

int s_close(void*) { return 0; }

FILE* open_stream(Stream::Kind kind, const char* mode, std::string data = "", std::string cmd = "") {
    Stream* s = new Stream{kind, std::move(data), 0, std::move(cmd)};
    g_run->streams.push_back(s);
    cookie_io_functions_t io{};
    io.read = s_read;
    io.write = s_write;
    io.seek = nullptr;
    io.close = s_close;
    return fopencookie(s, mode, io);
}

void hook(lua_State* L, lua_Debug*);

// Something refused or stopped: the script stops at its next instruction
// (in a coroutine, at the latest when the count hook fires there).
void stop_soon(Run* r, const std::string& why) {
    r->pending = std::current_exception();
    r->stop_message = why;
    if (r->L) lua_sethook(r->L, hook, LUA_MASKCOUNT, 1);
}

// The shell runs `cmd`. Exceptions (a write the user refused) are kept for
// later: Lua is C and can't pass them on.
bool shell(const std::string& cmd, const std::string* in, std::string& out, int& status) {
    try {
        status = g_run->c->sh->subshell(cmd, in, in != nullptr, out);
        return true;
    } catch (const Denied& d) {
        stop_soon(g_run, d.message);
        return false;
    } catch (...) {
        stop_soon(g_run, "interrupted!");
        return false;
    }
}

// before_write, with a refusal kept for later (the hook stops the script).
bool may_write(const std::string& vp) {
    try {
        g_run->c->before_write(vp);
    } catch (const Denied& d) {
        stop_soon(g_run, d.message);
        errno = EACCES;
        return false;
    } catch (...) {
        stop_soon(g_run, "interrupted!");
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

// Stops the script once it was cancelled, ran out of time, or a write was
// refused. It keeps firing, so a pcall can't carry on for long.
void hook(lua_State* L, lua_Debug*) {
    Run* r = g_run;
    if (!r) return;
    bool stop = r->pending || !r->c->alive();
    if (!stop) return;
    if (r->stop_message.empty()) r->stop_message = "interrupted!";
    lua_sethook(L, hook, LUA_MASKCOUNT, 1);
    luaL_error(L, "%s", r->stop_message.c_str());
}

int panic(lua_State* L) {
    const char* msg = lua_tostring(L, -1);
    std::string m = std::string("PANIC: unprotected error in call to Lua API (") + (msg ? msg : "error object is not a string") + ")\n";
    if (nxlua_stderr) {
        fputs(m.c_str(), nxlua_stderr);
        fflush(nxlua_stderr);
    }
    nxlua_abort();
}

int run_main(int argc, char** argv) {
    // No C++ objects live in this frame: os.exit and panics longjmp back here.
    if (setjmp(g_run->jb) != 0) return g_run->exit_code;
    return nxlua_main(argc, argv);
}

}  // namespace

extern "C" {

void* nxlua_malloc(size_t n) { return nxlua_realloc(nullptr, n); }

void* nxlua_realloc(void* p, size_t n) {
    Run* r = g_run;
    if (!r) return ::realloc(p, n);
    Block* b = p ? (Block*)p - 1 : nullptr;
    size_t old = b ? b->size : 0;
    if (n > old && (n - old > kMemoryCap || r->bytes + (n - old) > kMemoryCap)) return nullptr;
    if (b) unlink_block(b);
    Block* nb = (Block*)::realloc(b, sizeof(Block) + (n ? n : 1));
    if (!nb) {
        if (b) link_block(r, b);
        return nullptr;
    }
    r->bytes = r->bytes - old + n;
    nb->size = n;
    link_block(r, nb);
    return nb + 1;
}

void nxlua_free(void* p) {
    if (!p) return;
    Run* r = g_run;
    if (!r) {
        ::free(p);
        return;
    }
    Block* b = (Block*)p - 1;
    unlink_block(b);
    r->bytes -= b->size;
    ::free(b);
}

void nxlua_abort(void) {
    g_run->exit_code = 134;   // as a shell reports SIGABRT
    std::longjmp(g_run->jb, 1);
}

FILE* nxlua_fopen(const char* name, const char* mode) {
    Run* r = g_run;
    std::string n = name;
    bool writing = mode[0] == 'w' || mode[0] == 'a' || strchr(mode, '+');
    if (n == "/dev/null") return open_stream(Stream::Null, writing ? "w" : "r");
    if (n == "/dev/stdin") return nxlua_stdin;
    if (n == "/dev/stdout") return nxlua_stdout;
    if (n == "/dev/stderr") return nxlua_stderr;
    std::string vp = r->c->path(n);
    if (writing) {
        if (!may_write(vp)) return nullptr;
        if (!vfs::is_dir(vfs::dirname(vp))) {
            errno = ENOENT;
            return nullptr;
        }
    }
    if (vfs::is_dir(vp)) {
        // fopen opens a directory for reading on Linux; reads then fail.
        if (writing) {
            errno = EISDIR;
            return nullptr;
        }
    }
    std::string real = vfs::real(vp);
    FILE* f = ::fopen(real.c_str(), mode);
    if (f) {
        r->files.insert(f);
        if (writing) r->written.insert(vp);
    }
    return f;
}

FILE* nxlua_freopen(const char* name, const char* mode, FILE* f) {
    nxlua_fclose(f);
    return nxlua_fopen(name, mode);
}

int nxlua_fclose(FILE* f) {
    Run* r = g_run;
    if (!f) return EOF;
    if (f == nxlua_stdin || f == nxlua_stdout || f == nxlua_stderr) return fflush(f);
    if (r->pipes.count(f)) return nxlua_pclose(f);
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

FILE* nxlua_popen(const char* cmd, const char* mode) {
    Run* r = g_run;
    if (mode[0] == 'r') {
        std::string out;
        int status = 0;
        if (!shell(cmd, nullptr, out, status)) return nullptr;
        FILE* f = open_stream(Stream::Str, "r", std::move(out));
        if (f) {
            r->streams.back()->exit_status = status;
            r->pipes[f] = r->streams.back();
            r->files.insert(f);
        }
        return f;
    }
    FILE* f = open_stream(Stream::Buf, "w", "", cmd);
    if (f) {
        r->pipes[f] = r->streams.back();
        r->files.insert(f);
    }
    return f;
}

int nxlua_pclose(FILE* f) {
    Run* r = g_run;
    auto it = r->pipes.find(f);
    if (it == r->pipes.end()) return -1;
    Stream* s = it->second;
    r->pipes.erase(it);
    r->files.erase(f);
    fflush(f);
    ::fclose(f);
    int status = 0;
    if (s->kind == Stream::Buf) {
        // io.popen(cmd, "w"): the command runs now, with what was written.
        // (What Lua buffered for stdout since io.popen stays buffered, as
        // with a real child process.)
        std::string out;
        bool ok = shell(s->cmd, &s->data, out, status);
        live_out(*r->c) += out;
        r->c->flush();
        if (!ok) {
            errno = EACCES;
            return -1;
        }
    } else {
        status = s->exit_status;
    }
    errno = 0;
    return (status & 0xff) << 8;
}

FILE* nxlua_tmpfile(void) {
    Run* r = g_run;
    std::string dir = r->c->sh->get("TMPDIR");
    if (dir.empty()) dir = "/tmp";
    dir = r->c->path(dir);
    if (!vfs::is_dir(dir)) vfs::mkdirs(dir);
    for (int i = 0; i < 100; i++) {
        unsigned char rnd[6];
        platform::random_bytes(rnd, sizeof rnd);
        std::string name = "lua_";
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

int nxlua_tmpnam(char* buf, size_t size) {
    Run* r = g_run;
    std::string dir = r->c->sh->get("TMPDIR");
    if (dir.empty()) dir = "/tmp";
    std::string vdir = r->c->path(dir);
    if (!vfs::is_dir(vdir)) vfs::mkdirs(vdir);
    for (int i = 0; i < 100; i++) {
        unsigned char rnd[6];
        platform::random_bytes(rnd, sizeof rnd);
        std::string name = "lua_";
        for (unsigned char b : rnd) name += "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789"[b % 62];
        std::string vp = vfs::join(vdir, name);
        if (vfs::exists(vp)) continue;
        // As mkstemp: the file is made, empty.
        if (!may_write(vp)) return 1;
        std::string e;
        if (!vfs::write_file(vp, "", false, &e)) return 1;
        r->written.insert(vp);
        if (vp.size() + 1 > size) return 1;
        memcpy(buf, vp.c_str(), vp.size() + 1);
        return 0;
    }
    return 1;
}

int nxlua_system(const char* cmd) {
    Run* r = g_run;
    if (!cmd) return 1;   // a shell is there
    // No flush first: as with system(), the command's output can overtake
    // what Lua still holds in stdout's buffer.
    int status = 0;
    std::string out;
    bool ok = shell(cmd, nullptr, out, status);
    live_out(*r->c) += out;
    r->c->flush();
    // luaL_execresult reads a set errno as a failure to run at all.
    errno = ok ? 0 : EACCES;
    if (!ok) return -1;
    return (status & 0xff) << 8;
}

int nxlua_remove(const char* name) {
    Run* r = g_run;
    std::string vp = r->c->path(name);
    vfs::Stat st = vfs::stat(vp);
    if (!st.exists) {
        errno = ENOENT;
        return -1;
    }
    if (!may_write(vp)) return -1;
    std::string real = vfs::real(vp);
    int rc = st.is_dir ? ::rmdir(real.c_str()) : ::unlink(real.c_str());
    if (rc == 0) r->written.insert(vp);
    return rc;
}

int nxlua_rename(const char* from, const char* to) {
    Run* r = g_run;
    std::string a = r->c->path(from), b = r->c->path(to);
    if (!vfs::exists(a)) {
        errno = ENOENT;
        return -1;
    }
    if (!may_write(a) || !may_write(b)) return -1;
    int rc = ::rename(vfs::real(a).c_str(), vfs::real(b).c_str());
    if (rc == 0) {
        r->written.insert(a);
        r->written.insert(b);
    }
    return rc;
}

char* nxlua_getenv(const char* name) {
    Run* r = g_run;
    Shell* sh = r->c->sh;
    std::string n = name;
    if (!sh->exported.count(n) || !sh->isset(n)) return nullptr;
    std::string& v = r->env_cache[n];
    v = sh->get(n);
    return v.data();
}

char* nxlua_setlocale(int, const char* locale) {
    // The app's locale is shared by every thread: Lua sees "C" and keeps it.
    static char c_locale[] = "C";
    if (!locale || !*locale || !strcmp(locale, "C") || !strcmp(locale, "POSIX")) return c_locale;
    return nullptr;
}

void nxlua_exit(int code) {
    g_run->exit_code = code;
    std::longjmp(g_run->jb, 1);
}

int nxlua_stdin_is_tty(void) {
    Cmd* c = g_run->c;
    return c->tty && !c->has_in;
}

lua_State* nxlua_newstate(void) {
    lua_State* L = luaL_newstate();
    if (L) {
        g_run->L = L;
        lua_atpanic(L, panic);
        lua_sethook(L, hook, LUA_MASKCOUNT, kHookCount);
    }
    return L;
}

}  // extern "C"

namespace oc::nxsh {

int c_lua(Cmd& c) {
    // The run before this one on this thread (a script that runs lua through
    // the shell) is put back at the end.
    Run* outer = g_run;
    FILE* outer_in = nxlua_stdin;
    FILE* outer_out = nxlua_stdout;
    FILE* outer_err = nxlua_stderr;

    Run run;
    run.c = &c;
    std::vector<std::vector<char>> argbuf;
    std::vector<char*> argv;
    for (auto& a : c.args) {
        argbuf.emplace_back(a.begin(), a.end());
        argbuf.back().push_back('\0');
    }
    for (auto& b : argbuf) argv.push_back(b.data());
    argv.push_back(nullptr);

    g_run = &run;
    nxlua_stdin = open_stream(Stream::In, "r");
    nxlua_stdout = open_stream(Stream::Out, "w");
    nxlua_stderr = open_stream(Stream::Err, "w");
    int st = 1;
    if (nxlua_stdin && nxlua_stdout && nxlua_stderr) {
        // As a real process: line by line on the terminal, in blocks into a pipe.
        setvbuf(nxlua_stdout, nullptr, c.tty ? _IOLBF : _IOFBF, 4096);
        setvbuf(nxlua_stderr, nullptr, _IONBF, 0);
        st = run_main((int)argv.size() - 1, argv.data());
    } else {
        c.fail("can't open its streams", 1);
    }

    // Whatever Lua left open (after os.exit, an error, or a file never closed).
    if (nxlua_stdout) fflush(nxlua_stdout);
    for (FILE* f : run.files) ::fclose(f);
    for (auto& t : run.temps) ::remove(t.second.c_str());
    for (FILE* f : {nxlua_stdin, nxlua_stdout, nxlua_stderr})
        if (f) ::fclose(f);
    for (auto* s : run.streams) delete s;
    free_all_blocks(&run);   // after os.exit, the state was never closed

    g_run = outer;
    nxlua_stdin = outer_in;
    nxlua_stdout = outer_out;
    nxlua_stderr = outer_err;
    for (auto& vp : run.written) vfs::written(vp);
    if (run.pending) std::rethrow_exception(run.pending);
    return st & 0xff;
}

}  // namespace oc::nxsh
