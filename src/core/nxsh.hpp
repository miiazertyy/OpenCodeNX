// nxsh.hpp — a small POSIX-like shell implemented in-process.
//
// The Switch has no shell and cannot start processes, so the `shell` tool runs
// scripts here: pipelines, redirects (<, >, >>, 2>, 2>&1, &>), && || ; and
// newlines, quoting, $VAR/${VAR:-x}/$?/$(cmd)/`cmd`, globs, ~, for/while/until/
// if/elif/else, { } and ( ) groups, and ~70 built-in commands that work on the
// virtual SD card. Pipes are buffered (each stage runs to completion).
#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace oc::nxsh {

struct Options {
    std::string cwd = "/";
    std::map<std::string, std::string> env;
    const std::atomic<bool>* cancel = nullptr;
    int64_t timeout_ms = 120000;
    size_t max_output = 4u << 20;                              // terminal bytes kept
    // Called before any file is created, changed or removed (snapshots for
    // /undo, runtime permission checks). Throw nxsh::Denied to stop the script.
    std::function<void(const std::string& vpath)> before_write;
    std::function<void(const std::string& chunk)> on_output;      // live output
};

struct Denied {
    std::string message;
};

struct Result {
    int exit_code = 0;
    std::string output;           // stdout and stderr, in order
    bool timed_out = false;
    bool cancelled = false;
    bool truncated = false;
    std::string cwd;              // after `cd`
};

Result run(const std::string& script, const Options& opt);

// Static analysis for permission checks: every simple command (as text, after
// variable-free expansion) and every path the script may write.
struct Analysis {
    bool ok = true;
    std::string error;
    std::vector<std::string> commands;
    std::vector<std::string> write_paths;   // virtual paths
    bool network = false;                   // uses curl/wget
};
Analysis analyze(const std::string& script, const std::string& cwd);

std::vector<std::string> builtin_names();
bool is_builtin(const std::string& name);

// ─── Internals shared with nxsh_builtins.cpp ─────────────────────────────────

class Shell;

struct Cmd {
    Shell* sh;
    std::vector<std::string> args;   // args[0] is the command name
    const std::string* in;           // stdin (may be empty)
    bool has_in;
    std::string out;
    std::string err;
    // Helpers.
    std::string path(const std::string& p) const;       // resolve against cwd
    bool alive() const;                                  // not cancelled / timed out
    int fail(const std::string& msg, int code = 1);     // "cmd: msg" to stderr
    void write_file(const std::string& vpath, const std::string& data, bool append);
    void before_write(const std::string& vpath);
    bool read_input(const std::string& file, std::string& data);   // "-" = stdin
};

using Builtin = int (*)(Cmd&);
const std::map<std::string, Builtin>& builtins();

class Shell {
public:
    explicit Shell(const Options& o);
    Result run(const std::string& script);

    std::string cwd;
    std::map<std::string, std::string> vars;
    int last_status = 0;
    bool exit_requested = false;
    int exit_code = 0;
    int break_depth = 0;     // break N
    int continue_flag = 0;
    const Options& opt;
    int64_t deadline_ms = 0;
    bool timed_out = false;
    bool cancelled = false;
    int depth = 0;           // command substitution nesting

    bool alive();
    // Runs a nested script (command substitution, xargs) and returns stdout.
    int run_capture(const std::string& script, const std::string* in, std::string& out);
    int run_argv(const std::vector<std::string>& argv, const std::string* in, bool has_in, std::string& out);
    void terminal(const std::string& s);   // append to the visible output
    std::string term;
    bool truncated = false;
    // `read` consumes stdin line by line; the cursor is kept per input buffer
    // so `while read line; do ...; done < file` works.
    std::map<const void*, size_t> read_pos;
    // $(( ... )) arithmetic.
    long long arith(const std::string& expr, bool* ok = nullptr);
};

}  // namespace oc::nxsh
