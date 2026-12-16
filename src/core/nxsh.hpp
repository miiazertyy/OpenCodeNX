// nxsh.hpp — a bash-compatible shell implemented in-process.
//
// The Switch has no shell and cannot start processes, so the `shell` tool runs
// scripts here: the bash language (pipelines, redirects, here-documents,
// functions, arrays, case, [[ ]], (( )), parameter expansion, subshells,
// traps, background jobs) and over a hundred built-in commands that work on the
// virtual SD card. Pipes are buffered (each stage runs to completion).
#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

namespace oc::nxsh {

class Tty;   // nxsh_tty.hpp

struct Options {
    std::string cwd = "/";
    std::map<std::string, std::string> env;
    const std::atomic<bool>* cancel = nullptr;
    int64_t timeout_ms = 120000;
    size_t max_output = 4u << 20;                              // terminal bytes kept
    // The stack the shell runs on. 0: run() starts a thread of its own with a
    // 1 MB stack and waits for it, so callers on small stacks are safe.
    // Scripts that nest deeper than the stack allows stop with an error
    // instead of crashing.
    size_t stack_size = 0;
    // Called before any file is created, changed or removed (snapshots for
    // /undo, runtime permission checks). Throw nxsh::Denied to stop the script.
    std::function<void(const std::string& vpath)> before_write;
    std::function<void(const std::string& chunk)> on_output;      // live output
    // Asks the person (the session's permission prompt) before a command
    // installs something it needs: `what` names it ("python"), `title` says
    // what happens. True: go ahead. Null where no one can be asked.
    std::function<bool(const std::string& what, const std::string& title)> confirm;
    // A person reads the output on a real terminal: ls prints columns and tty
    // answers. Off for the agent and the ! command, which (as in OpenCode)
    // read output as through a pipe.
    bool terminal = false;
    // Commands run before (for `history`), oldest first.
    std::vector<std::string> history;
    // The terminal a person types on (interactive(), nxsh_tty.hpp): ssh asks
    // for passwords there and gives it to the far side's shell. Null for
    // scripts and the agent.
    Tty* tty = nullptr;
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
// The type Python's mimetypes gives a file name ("application/octet-stream" if none).
std::string mime_type(const std::string& path);
bool is_builtin(const std::string& name);

// ─── Internals shared with the built-in commands ─────────────────────────────

class Shell;
struct Node;
struct JobState;

struct Cmd {
    Shell* sh;
    std::vector<std::string> args;   // args[0] is the command name
    const std::string* in;           // stdin (may be empty)
    bool has_in;
    std::string out;
    std::string err;
    bool tty = false;                // stdout is the terminal (not a pipe/file)
    std::string* sink = nullptr;     // where the output ends up: scripts (sh, source, eval) write there
                                     // directly so it stays in order with their stderr
    // Helpers.
    std::string path(const std::string& p) const;       // resolve against cwd
    bool alive() const;                                  // not cancelled / timed out
    int fail(const std::string& msg, int code = 1);     // "cmd: msg" to stderr
    void write_file(const std::string& vpath, const std::string& data, bool append);
    void before_write(const std::string& vpath);
    bool read_input(const std::string& file, std::string& data);   // "-" = stdin
    // Streams output now when stdout is the terminal (long-running commands).
    void flush();
};

using Builtin = int (*)(Cmd&);
const std::map<std::string, Builtin>& builtins();

// Daemons: what a command leaves running in the app after the script ends
// (ssh-agent). ps lists them and kill PID stops them, as with processes.
int add_daemon(const std::string& cmd, std::function<void()> stop);   // its pid
void remove_daemon(int pid);
bool stop_daemon(int pid);   // false: no such daemon
std::vector<std::pair<int, std::string>> daemons();

// Indexed (sparse) or associative array.
struct Array {
    bool assoc = false;
    std::map<long long, std::string> idx;
    std::map<std::string, std::string> keys;
    size_t size() const { return assoc ? keys.size() : idx.size(); }
    std::vector<std::string> values() const;
    std::vector<std::string> indices() const;
};

struct Flags {
    bool errexit = false, nounset = false, xtrace = false, pipefail = false, noglob = false;
    bool nullglob = false, dotglob = false, nocaseglob = false, nocasematch = false, globstar = false;
    bool noclobber = false, allexport = false, failglob = false, lastpipe = false, expand_aliases = true;
};

class Shell {
public:
    explicit Shell(const Options& o);
    ~Shell();
    Result run(const std::string& script);

    // ── State ──
    std::string cwd;
    std::map<std::string, std::string> vars;
    std::map<std::string, Array> arrays;
    std::map<std::string, std::shared_ptr<Node>> funcs;
    std::map<std::string, std::string> aliases;
    std::map<std::string, std::string> traps;
    std::set<std::string> exported, readonly, integer;
    std::set<std::string> namerefs;   // declare -n: the value is another variable's name
    // The variable a name stands for, following declare -n references.
    std::string ref(const std::string& name) const;
    std::vector<std::string> pos;   // $1 $2 …
    std::string arg0 = "nxsh";
    Flags flags;
    std::vector<std::string> dirs;  // pushd / popd
    struct Saved {
        bool had_var = false;
        std::string var;
        bool had_arr = false;
        Array arr;
        bool was_exported = false;
        bool was_ref = false;
    };
    std::vector<std::map<std::string, Saved>> frames;   // locals of the running functions
    std::vector<std::string> funcnames;

    int last_status = 0;
    bool exit_requested = false;
    int exit_code = 0;
    int break_depth = 0;     // break N
    int continue_depth = 0;  // continue N
    bool return_flag = false;
    int return_code = 0;
    int source_depth = 0;    // `return` also ends a sourced file
    int cond_depth = 0;      // set -e does not apply inside conditions
    int subst_status = -1;   // status of the last $( ) in the current command
    bool expand_error = false;
    int lineno = 0;
    int line_base = 0;                     // $( ) and eval count lines from the command they are in
    // BASH_SOURCE: the file each level runs from (a script, a sourced file,
    // the file a function was defined in); "" for bash -c and stdin.
    std::vector<std::string> sources;
    std::map<std::string, std::string> func_src;
    int script_level = 0;                  // inside bash FILE, bash -c, or source
    // Where an error comes from, as bash says it: "t.sh: line 3: " in a
    // script, "nxsh: " at the prompt.
    std::string where() const;
    // A bash builtin's errors get where() in front, but its usage lines.
    void locate_errors(const std::string& name, std::string& err) const;
    int getopts_sub = 0;     // position inside a bundle of short options
    int getopts_ind = 0;     // OPTIND when getopts_sub was set
    int loop_depth = 0;      // for/while/until loops running (break, continue)
    const Options& opt;
    int64_t deadline_ms = 0;
    int64_t start_ms = 0;
    bool timed_out = false;
    bool cancelled = false;
    int depth = 0;           // nesting of command substitutions and functions
    const char* stack_base = nullptr;   // the stack where the shell started
    size_t stack_limit = 0;             // bytes of it the shell may use
    void set_stack_base(const char* base);
    // True when the shell is close to the end of its stack (reports it once).
    bool stack_low();
    bool stack_exhausted = false;
    std::atomic<bool> killed{false};   // `kill` of a background job

    bool alive();
    // A person types the commands (interactive()): run_line() runs each one,
    // and a background job says its number and pid when it starts.
    bool interactive = false;
    int run_line(const std::string& script);

    // ── Variables ──
    std::string get(const std::string& name);
    bool isset(const std::string& name);
    // Assigns a scalar; false (and a message) for readonly variables.
    bool setvar(const std::string& name, const std::string& value, std::string* err = nullptr);
    void unsetvar(const std::string& name);
    // `local NAME`: saves NAME so it comes back when the function returns.
    bool make_local(const std::string& name);
    std::string ifs();

    // ── Running ──
    // A script in this shell (eval, source, trap).
    int eval(const std::string& script, const std::string* in, bool has_in, std::string& out);
    // A script in a subshell: changes to variables and cwd do not stay ($( ), sh -c).
    int subshell(const std::string& script, const std::string* in, bool has_in, std::string& out);
    // Older name of subshell() with stdin (xargs, find -exec helpers).
    int run_capture(const std::string& script, const std::string* in, std::string& out);
    // One command: a function (when `functions`), a built-in or ./script.
    int run_argv(const std::vector<std::string>& argv, const std::string* in, bool has_in, std::string& out, bool functions = true);
    // sh FILE / bash -c / source: $0 is args[0], $1… the rest.
    int run_script(const std::string& script, const std::vector<std::string>& args, const std::string* in, bool has_in,
                   std::string& out, bool sub, const std::string& source = std::string());
    int call_function(const std::string& name, const std::vector<std::string>& argv, const std::string* in, bool has_in,
                      std::string& out);
    bool has_function(const std::string& name) const { return funcs.count(name) > 0; }

    // Everything a subshell must give back.
    struct State;
    std::unique_ptr<State> save() const;
    void restore(std::unique_ptr<State> st);

    // <(cmd) and >(cmd): a file that holds a command's output, or one whose
    // contents are given to a command once the current command is done.
    struct ProcSub {
        std::string path;
        char dir;
        std::string cmd;
    };
    std::vector<ProcSub> procsubs;
    int procsub_seq = 0;
    std::string procsub(const std::string& cmd, char dir);
    void finish_procsubs(size_t mark, std::string& out);

    // `exec 3>file`, `exec >log`, `exec 2>/dev/null`: where a file descriptor
    // points for the rest of the script. kind: 0 the terminal, 1 stderr,
    // 2 a file (appended to), 3 nowhere.
    struct FdTarget {
        int kind = 0;
        std::string path;
    };
    FdTarget out_fd{0, ""}, err_fd{1, ""};
    std::map<int, FdTarget> fds;            // 3 and up
    void stdout_write(const std::string& s);   // the script's own stdout (follows exec >)

    void terminal(const std::string& s);   // append to the visible output
    void errout_msg(const std::string& s); // stderr of the running command (follows 2> redirects)
    void check_write(const std::string& vpath);   // Options::before_write, one at a time
    std::string* err_sink = nullptr;       // where stderr goes now (null: the terminal)
    std::string* top_out = nullptr;        // the script's own stdout (streamed)
    bool in_trap = false;
    std::string term;
    bool truncated = false;
    // `read` consumes stdin line by line; the cursor is kept per input buffer
    // so `while read line; do ...; done < file` works.
    std::map<const void*, size_t> read_pos;
    // $(( ... )) arithmetic.
    long long arith(const std::string& expr, bool* ok = nullptr, std::string* err = nullptr);
    void run_trap(const std::string& name);

    // ── Background jobs (cmd &) ──
    // The table works as bash's does (jobs.c): a finished job stays until it
    // has been reported (by jobs or wait) and the table is cleaned up, which
    // happens when jobs lists or a new job starts; + and - mark bash's current
    // and previous jobs; the statuses of jobs that left are kept by pid for
    // `wait PID` until a plain `wait`.
    struct Job {
        int id = 0;
        int pid = 0;
        std::string cmd;
        std::shared_ptr<JobState> st;
        bool notified = false;            // reported since it finished
    };
    std::vector<Job> jobs;
    std::vector<Job> orphans;             // started in a subshell that ended; stopped at the end
    int cur_job = 0, prev_job = 0;        // ids of the current (+) and previous (-) jobs, 0: none
    std::map<int, int> bgp;               // pid → status of background jobs that left the table
    int next_pid = 1000;
    int last_bg_pid = 0;
    int wait_job(Job& j);
    bool job_done(const Job& j) const;
    int job_status(const Job& j) const;   // once done
    void kill_job(Job& j);
    Job* job_by_id(int id);
    void add_job(Job j);                  // numbers it and makes it current
    // Runs fn on a thread of its own with a copy of this shell, as a
    // background process of a command (ssh -f): listed by ps, stopped by
    // kill PID and at the end, but not in the job table unless listed.
    // Returns its pid.
    int start_job(const std::string& desc, std::function<int(Shell&)> fn, bool listed);
    void delete_job(int id);
    void cleanup_jobs();                  // finished and reported jobs leave
    void reset_current();
    void set_current_job(int id);
    // A subshell works on a copy of the table (a new bash process on an empty
    // one); what it starts is stopped at the end, and the copy is dropped.
    struct JobsSave {
        std::vector<Job> jobs;
        int cur = 0, prev = 0, last_bg_pid = 0;
        std::map<int, int> bgp;
    };
    // On the heap: the runner's frame stays small for deep recursion.
    std::unique_ptr<JobsSave> enter_sub(bool new_process = false);
    void leave_sub(std::unique_ptr<JobsSave>& s);
    int sub_level = 0;                    // inside ( ), $( ), a pipeline stage or a script run as bash
    int comsub_level = 0;                 // inside $( )
    void stop_jobs();
    std::shared_ptr<std::mutex> out_mu;      // terminal() is shared with background jobs
    std::shared_ptr<std::mutex> write_mu;    // before_write() is not re-entrant
    Shell* parent_term = nullptr;            // background jobs print through their parent
};

}  // namespace oc::nxsh
