// pty.hpp — the terminals the WebUI opens (OpenCode's /pty API). Each runs
// nxsh's interactive shell (or one command) on a Tty of its own, keeps the
// last of what it printed so a page that reconnects sees it again, and sends
// what it prints to every connection. ps lists each one's shell, and kill
// PID hangs it up.
#pragma once
#include <condition_variable>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "json.hpp"

namespace oc::pty {

struct Info {
    std::string id, title, command, cwd;
    std::vector<std::string> args;
    bool running = true;
    int pid = 0;
    Json to_json() const;   // {id, title, command, args, cwd, status, pid}
};

struct Terminal;

class Manager {
public:
    // emit: pty.created {info}, pty.updated {info}, pty.exited {id, exitCode}
    // and pty.deleted {id}. cwd: where a terminal starts when none is asked.
    Manager(std::function<void(const std::string&, Json)> emit, std::string cwd);
    ~Manager();   // close(-1)
    // Hangs up every terminal and waits up to timeout_ms (-1: as long as it
    // takes) for their shells to end. False if one is still running: the
    // manager must then be left alone (not destroyed).
    bool close(int timeout_ms);

    // body: {command?, args?, cwd?, title?, env?}, as OpenCode's POST /pty.
    Info create(const Json& body);
    std::vector<Info> list();
    bool get(const std::string& id, Info& out);
    // body: {title?, size?: {rows, cols}}.
    bool update(const std::string& id, const Json& body, Info& out);
    bool remove(const std::string& id);

    // A connection to a terminal: *backlog gets what it printed so far, then
    // on_data each new piece (whole UTF-8 characters) and on_close once when
    // it ends. Returns 0 for an unknown terminal.
    int connect(const std::string& id, std::function<void(const std::string&)> on_data,
                std::function<void()> on_close, std::string* backlog);
    void disconnect(const std::string& id, int conn);
    void input(const std::string& id, const std::string& keys);

private:
    std::function<void(const std::string&, Json)> emit_;
    std::string cwd_;
    std::mutex m_;
    std::map<std::string, std::shared_ptr<Terminal>> terms_;
    bool closing_ = false;
    int live_ = 0;   // shells running, waited for when the manager goes
    std::condition_variable live_cv_;
    void finished(const std::string& id, int code);
};

}  // namespace oc::pty
