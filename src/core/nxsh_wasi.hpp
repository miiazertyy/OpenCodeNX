// nxsh_wasi.hpp — WASI (preview 1, wasi_snapshot_preview1) for programs built
// for WebAssembly, run on wasm3: what nxsh's python3 runs CPython with
// (nxsh_python.cpp). The guest sees the SD card as "/", the command's stdin,
// stdout and stderr, its arguments and environment, the clocks and random
// bytes; writes go through the shell's checks as any command's do. Written
// from the WASI preview 1 specification (WebAssembly/WASI, witx) and checked
// with CPython's own tests.
#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "nxsh.hpp"

namespace oc::nxsh {

struct Wasi;

// A stream the host hands the guest as an fd: a socket, a TLS connection, a
// command's output.
struct WasiStream {
    virtual ~WasiStream() = default;
    // Up to n bytes: how many, 0 at the end, or -errno (-EAGAIN when
    // nonblocking and nothing has come).
    virtual long read(char* buf, size_t n, bool nonblock) = 0;
    virtual long write(const char* buf, size_t n) = 0;   // bytes, or -errno
    // Whether a read would not wait, waiting up to timeout_ms for it.
    virtual bool wait_readable(int timeout_ms) = 0;
    virtual void shutdown(int how) { (void)how; }        // 1 read, 2 write, 3 both
    virtual uint8_t filetype() const { return 6; }       // WASI socket_stream
};

struct WasiOptions {
    std::vector<std::string> args;      // argv, argv[0] included
    std::vector<std::string> env;       // "NAME=value"
    // Directories the guest may open, as (its name, the SD card path): fd 3,
    // 4, ... in this order. The default is ("/", "/").
    std::vector<std::pair<std::string, std::string>> preopens;
    size_t stack_bytes = 1u << 20;      // wasm3's value stack
    size_t native_stack = 8u << 20;     // the thread the module runs on
    // Threads (wasi-threads): each one's value stack and native stack, and
    // how much of a shared memory's maximum is allocated (once: it never
    // moves); a grow past that fails.
    size_t thread_stack_bytes = 4u << 20;
    size_t thread_native_stack = 8u << 20;
    size_t shared_memory = 1u << 30;
    // > 0: how much of its own C stack the module gets. wasi-sdk keeps that
    // stack first in memory, its pointer in global 0 (a mutable i32 that
    // starts at the top): it starts this high instead. CPython measures its
    // C recursion there, and raises RecursionError in time only when that
    // stack is small beside wasm3's (stack_bytes, native_stack).
    uint32_t c_stack = 0;
    // Opens the guest asks for under "/dev/nxsh/" (the path after it) come
    // here: the host's own devices (nxsh_python.cpp's subprocess, sockets
    // and TLS). Returns a new fd's number (wasi_add_stream), or -errno.
    std::function<int(Wasi& w, const std::string& path, int oflags)> device;
};

// Runs the module's _start for the command c and returns its exit status
// (proc_exit's, 0 when _start returns). On a module that can't be loaded or
// a trap, *err says why and the status is 1 (134 for a trap, as an abort).
// Rethrows what the shell's write check threw (a refused write).
int run_wasi(Cmd& c, const std::string& wasm, const WasiOptions& o, std::string* err);

// For a device: a new fd for the stream; the stream behind an fd (nullptr
// when it isn't one); the command running.
int wasi_add_stream(Wasi& w, std::shared_ptr<WasiStream> s);
std::shared_ptr<WasiStream> wasi_stream(Wasi& w, int fd);
Cmd& wasi_cmd(Wasi& w);
// Runs fn on the thread run_wasi was called on (the shell's) and waits for
// it: shell commands run there, never on the module's thread. What fn throws
// is thrown here.
void wasi_on_shell(Wasi& w, const std::function<void()>& fn);
// Text the guest printed to the terminal since its last newline (a prompt),
// which the next line read at the terminal shows again; cleared by it.
std::string& wasi_term_tail(Wasi& w);

// `wasi [--dir DIR[::GUEST]]... [--env NAME=VALUE]... FILE.wasm [ARGS]`: a
// WASI program as a command.
int c_wasi(Cmd& c);

// Whether wasm3 must stop the module running on this thread (^C, the
// command's time limit): for m3_Yield (nxsh_wasm.cpp).
bool wasi_should_stop();

}  // namespace oc::nxsh
