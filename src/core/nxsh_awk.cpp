// nxsh_awk.cpp — the `awk` command: the One True AWK (src/third_party/awk),
// run inside the app. See nxawk.h for what is sent where.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE   // fopencookie() in newlib
#endif
#define NXAWK_GLUE
#include "../third_party/awk/nxawk.h"

#include <algorithm>
#include <cerrno>
#include <csetjmp>
#include <map>
#include <cstring>
#include <exception>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "nxsh.hpp"
#include "util.hpp"
#include "vfs.hpp"

using namespace oc;
using namespace oc::nxsh;

extern "C" {
FILE* nxawk_stdin = nullptr;
FILE* nxawk_stdout = nullptr;
FILE* nxawk_stderr = nullptr;
char** nxawk_environ = nullptr;
unsigned nxawk_generation = 0;
}

namespace {

// ── Allocations: a list, so a run's memory is all freed at its end ──

struct alignas(16) Block {
    Block* prev;
    Block* next;
    size_t size;
};
Block g_blocks{&g_blocks, &g_blocks, 0};

void link_block(Block* b) {
    b->next = g_blocks.next;
    b->prev = &g_blocks;
    g_blocks.next->prev = b;
    g_blocks.next = b;
}
void unlink_block(Block* b) {
    b->prev->next = b->next;
    b->next->prev = b->prev;
}
void free_all_blocks() {
    Block* b = g_blocks.next;
    while (b != &g_blocks) {
        Block* n = b->next;
        ::free(b);
        b = n;
    }
    g_blocks.next = g_blocks.prev = &g_blocks;
}

// ── The run ──

struct Stream {
    enum Kind { In, Out, Err, Str, Buf, Null } kind;
    std::string data;   // Str: what is read. Buf: what is written (print | "cmd")
    size_t pos = 0;
    std::string cmd;    // Buf: the command it goes to
};

struct Run {
    Cmd* c = nullptr;
    std::jmp_buf jb;
    int exit_code = 0;
    std::exception_ptr pending;          // Denied, thrown again once awk is out
    std::set<FILE*> files;               // opened by awk, closed at the end
    std::set<std::string> written;       // real files written, for vfs::written
    std::vector<Stream*> streams;
    std::vector<std::string> env;
    std::vector<char*> envp;
    std::vector<std::vector<char>> argbuf;
    std::vector<char*> argv;
};

std::mutex g_mu;            // awk's globals: one run at a time
Run* g_run = nullptr;
std::thread::id g_owner;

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
            c->out.append(buf, n);
            c->flush();
            break;
        case Stream::Err: c->err.append(buf, n); break;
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
    FILE* f = fopencookie(s, mode, io);
    return f;
}

std::map<FILE*, Stream*>& pipes() {
    static std::map<FILE*, Stream*> m;
    return m;
}

// The shell runs `cmd`; its output goes to `out`. Exceptions (a write the
// user refused) are kept for later: awk is C and can't pass them on.
bool shell(const std::string& cmd, const std::string* in, std::string& out, int& status) {
    try {
        status = g_run->c->sh->subshell(cmd, in, in != nullptr, out);
        return true;
    } catch (...) {
        g_run->pending = std::current_exception();
        return false;
    }
}

int run_main(int argc, char** argv) {
    // No C++ objects live in this frame: awk's errors longjmp back here.
    if (setjmp(g_run->jb) != 0) return g_run->exit_code;
    return nxawk_main(argc, argv);
}

}  // namespace

extern "C" {

void* nxawk_malloc(size_t n) {
    Block* b = (Block*)::malloc(sizeof(Block) + (n ? n : 1));
    if (!b) return nullptr;
    b->size = n;
    link_block(b);
    return b + 1;
}

void* nxawk_calloc(size_t n, size_t size) {
    size_t total = n * size;
    if (size && total / size != n) return nullptr;
    void* p = nxawk_malloc(total);
    if (p) memset(p, 0, total);
    return p;
}

void* nxawk_realloc(void* p, size_t n) {
    if (!p) return nxawk_malloc(n);
    Block* b = (Block*)p - 1;
    unlink_block(b);
    Block* nb = (Block*)::realloc(b, sizeof(Block) + (n ? n : 1));
    if (!nb) {
        link_block(b);
        return nullptr;
    }
    nb->size = n;
    link_block(nb);
    return nb + 1;
}

void nxawk_free(void* p) {
    if (!p) return;
    Block* b = (Block*)p - 1;
    unlink_block(b);
    ::free(b);
}

char* nxawk_strdup(const char* s) {
    size_t n = strlen(s) + 1;
    char* p = (char*)nxawk_malloc(n);
    if (p) memcpy(p, s, n);
    return p;
}

FILE* nxawk_fopen(const char* name, const char* mode) {
    std::string n = name;
    if (n == "/dev/null") return open_stream(Stream::Null, mode);
    if (n == "/dev/stdout" || n == "-") return mode[0] == 'r' ? nxawk_stdin : nxawk_stdout;
    if (n == "/dev/stderr") return nxawk_stderr;
    if (n == "/dev/stdin") return nxawk_stdin;
    Cmd* c = g_run->c;
    std::string vp = c->path(n);
    bool writing = mode[0] == 'w' || mode[0] == 'a';
    if (writing) {
        try {
            c->before_write(vp);
        } catch (...) {
            g_run->pending = std::current_exception();
            return nullptr;
        }
        std::string why;
        if (!vfs::writable(vp, &why)) {
            errno = EACCES;
            return nullptr;
        }
        std::string dir = vfs::dirname(vp);
        if (!vfs::is_dir(dir)) {
            errno = ENOENT;
            return nullptr;
        }
    } else if (vfs::is_dir(vp)) {
        errno = EISDIR;
        return nullptr;
    }
    std::string real = vfs::real(vp);
    FILE* f = ::fopen(real.c_str(), writing ? (mode[0] == 'a' ? "ab" : "wb") : "rb");
    if (f) {
        g_run->files.insert(f);
        if (writing) g_run->written.insert(vp);
    }
    return f;
}

int nxawk_fclose(FILE* f) {
    if (!f) return EOF;
    if (f == nxawk_stdin || f == nxawk_stdout || f == nxawk_stderr) return fflush(f);
    auto& p = pipes();
    if (p.count(f)) return nxawk_pclose(f);
    g_run->files.erase(f);
    return ::fclose(f);
}

FILE* nxawk_popen(const char* cmd, const char* mode) {
    fflush(nxawk_stdout);
    if (mode[0] == 'r') {
        std::string out;
        int status = 0;
        if (!shell(cmd, nullptr, out, status)) return nullptr;
        FILE* f = open_stream(Stream::Str, "r", std::move(out));
        if (f) {
            pipes()[f] = g_run->streams.back();
            g_run->streams.back()->pos = 0;
            g_run->streams.back()->cmd.clear();
            g_run->files.insert(f);
        }
        return f;
    }
    FILE* f = open_stream(Stream::Buf, "w", "", cmd);
    if (f) {
        pipes()[f] = g_run->streams.back();
        g_run->files.insert(f);
    }
    return f;
}

int nxawk_pclose(FILE* f) {
    auto& p = pipes();
    auto it = p.find(f);
    if (it == p.end()) return -1;
    Stream* s = it->second;
    p.erase(it);
    g_run->files.erase(f);
    fflush(f);
    ::fclose(f);
    int status = 0;
    if (s->kind == Stream::Buf) {
        // print | "cmd": the command runs now, with what was printed.
        fflush(nxawk_stdout);
        bool ok;
        {
            std::string out;
            ok = shell(s->cmd, &s->data, out, status);
            g_run->c->out += out;
            g_run->c->flush();
        }
        if (!ok) nxawk_exit(2);
    }
    return status << 8;
}

int nxawk_system(const char* cmd) {
    fflush(nxawk_stdout);
    int status = 0;
    bool ok;
    {
        std::string out;
        ok = shell(cmd, nullptr, out, status);
        g_run->c->out += out;
        g_run->c->flush();
    }
    if (!ok) nxawk_exit(2);
    return status << 8;
}

void nxawk_exit(int code) {
    g_run->exit_code = code;
    std::longjmp(g_run->jb, 1);
}

int nxawk_stack_low(void) {
    Shell* sh = g_run->c->sh;
    if (!sh->stack_base) return 0;
    char probe = 0;
    const char* here = &probe;
    return here < sh->stack_base && (size_t)(sh->stack_base - here) > sh->stack_limit;
}

}  // extern "C"

namespace oc::nxsh {

int c_awk(Cmd& c) {
    if (g_run && g_owner == std::this_thread::get_id())
        return c.fail("awk can't be run from inside awk (system(), pipes); run it from the shell instead", 2);
    std::lock_guard<std::mutex> lk(g_mu);
    Run run;
    run.c = &c;
    for (auto& a : c.args) {
        run.argbuf.emplace_back(a.begin(), a.end());
        run.argbuf.back().push_back('\0');
    }
    for (auto& b : run.argbuf) run.argv.push_back(b.data());
    run.argv.push_back(nullptr);
    for (auto& name : c.sh->exported) {
        if (!c.sh->isset(name)) continue;
        run.env.push_back(name + "=" + c.sh->get(name));
    }
    for (auto& e : run.env) run.envp.push_back(const_cast<char*>(e.c_str()));
    run.envp.push_back(nullptr);

    g_run = &run;
    g_owner = std::this_thread::get_id();
    nxawk_generation++;
    nxawk_reset();
    nxawk_environ = run.envp.data();
    nxawk_stdin = open_stream(Stream::In, "r");
    nxawk_stdout = open_stream(Stream::Out, "w");
    nxawk_stderr = open_stream(Stream::Err, "w");
    int st = 2;
    if (nxawk_stdin && nxawk_stdout && nxawk_stderr) {
        setvbuf(nxawk_stdout, nullptr, _IOFBF, 16384);
        setvbuf(nxawk_stderr, nullptr, _IONBF, 0);
        st = run_main((int)run.argv.size() - 1, run.argv.data());
    } else {
        c.fail("can't open its streams", 2);
    }

    // Whatever awk left open (after an error, or a pipe it never closed).
    if (nxawk_stdout) fflush(nxawk_stdout);
    for (FILE* f : run.files) {
        pipes().erase(f);
        ::fclose(f);
    }
    for (FILE* f : {nxawk_stdin, nxawk_stdout, nxawk_stderr})
        if (f) ::fclose(f);
    nxawk_stdin = nxawk_stdout = nxawk_stderr = nullptr;
    for (auto* s : run.streams) delete s;
    pipes().clear();
    free_all_blocks();
    nxawk_reset();
    nxawk_environ = nullptr;
    g_run = nullptr;
    g_owner = std::thread::id();
    for (auto& vp : run.written) vfs::written(vp);
    if (run.pending) std::rethrow_exception(run.pending);
    return st;
}

}  // namespace oc::nxsh
