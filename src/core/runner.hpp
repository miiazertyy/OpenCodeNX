// runner.hpp — a PC paired with the console (`opencodenx runner` on a PC, Mac,
// Linux box or Raspberry Pi). The agent runs commands there in the real shell,
// with the PC's own Python, git, compilers, Docker and devkitPro, and the
// session's folder is synced both ways around each command.
//
// The PC connects to the console's server and stays connected (the console
// needs no way in to the PC). Pairing uses the console's one-time code, the
// one in its QR code, without sending it: the PC sends an X25519 key with an
// HMAC of it keyed with the code, and the console answers with its own key and
// an HMAC under the key they now share. Each connection then gets a key of its
// own from two fresh nonces, and every frame is sealed with ChaCha20-Poly1305
// (a counter nonce for each direction), so nobody else on the network can read
// what goes by or send the PC a command.
#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "json.hpp"

namespace oc::runner {

// ── Crypto ──
std::string x25519_private();   // 32 random bytes
std::string x25519_public(const std::string& priv);
std::string x25519_shared(const std::string& priv, const std::string& peer_pub);   // "" when invalid
std::string hmac_sha256(const std::string& key, const std::string& data);
std::string hkdf_sha256(const std::string& ikm, const std::string& salt, const std::string& info);
bool same(const std::string& a, const std::string& b);   // in constant time
// The PC's proof that it saw the code, the key both work out, the console's
// proof that it has that key, and a connection's key.
std::string pair_proof(const std::string& code, const std::string& pc_pub);
std::string pair_key(const std::string& shared, const std::string& code, const std::string& pc_pub, const std::string& console_pub);
std::string console_proof(const std::string& key, const std::string& pc_pub, const std::string& console_pub);
std::string session_key(const std::string& key, const std::string& pc_nonce, const std::string& console_nonce);

// One connection's sealed frames: a JSON head and bytes (a file, output).
class Conn {
public:
    Conn(int fd, const std::string& key, bool console_side);
    bool send(const Json& head, std::string_view data = {});   // from any thread
    // 1: a message came; 0: none within timeout_ms; -1: closed, or a frame
    // that wasn't sealed with the key.
    int recv(Json& head, std::string& data, int timeout_ms);
    void close();   // wakes a recv() on another thread

private:
    int fd_;
    std::string key_;
    bool console_;
    uint64_t sent_ = 0, got_ = 0;
    std::string buf_;
    std::atomic<bool> closed_{false};
    std::mutex send_mu_;
};

// Where an .nro is installed: /switch/NAME/NAME.nro.
std::string nro_path(const std::string& file);

// "proj/a" is the PC's folder for the console's /proj/a, under its workspace;
// "" for the SD card's root.
std::string remote_dir(const std::string& vdir);
// Left out of a sync: node_modules, __pycache__, .venv and .DS_Store, and the
// patterns in the folder's .runnerignore (a name, or a path with a /; a
// trailing / for folders only; * and ? as in a glob).
std::vector<std::string> ignore_patterns(const std::string& runnerignore_text);
bool ignored(const std::string& rel, bool is_dir, const std::vector<std::string>& patterns);

// ── The console's side ──
struct Pc {
    std::string id, name;
    int64_t created = 0, last_seen = 0;
    bool connected = false;
    std::string os, host, workspace;   // while connected
    Json tools;                        // {"bash": "5.2.21", "docker": "", ...}: what the PC has
};

struct ExecResult {
    int code = -1;
    bool timed_out = false, cancelled = false;
    std::string output, error;   // error: it couldn't run (no PC, PC gone)
};

struct SyncResult {
    int sent = 0, fetched = 0, deleted_pc = 0, deleted_here = 0;
    std::vector<std::string> conflicts, skipped;
    std::string error;
    std::string summary() const;   // "3 files to the PC, 1 back" or ""
};

class Hub {
public:
    void init(const std::string& data_dir);   // <data>/runners.json
    std::string console_id();
    // Pairing: the reply for the PC, or {} with *err (code is the console's current one).
    Json pair(const Json& body, const std::string& code, std::string* err);
    std::vector<Pc> list();
    bool remove(const std::string& id);
    std::string key_of(const std::string& id);   // "" for a PC that isn't paired
    // A connection the server upgraded; returns when it ends.
    void serve(int fd, const std::string& id, const std::string& key);

    void drop();   // closes every connection (the server is stopping)
    bool connected();
    Pc current();   // the PC connected last
    // cancelled() is asked every tenth of a second; true stops the command.
    using Cancelled = std::function<bool()>;
    ExecResult exec(const std::string& rdir, const std::string& command, int64_t timeout_ms,
                    const Cancelled& cancelled, const std::function<void(const std::string&)>& on_output);
    // Brings the console's vdir and the PC's rdir to the same files: what
    // changed on one side since the last sync goes to the other; a file both
    // changed goes the way prefer_console says (and is listed as a conflict).
    // before_change(vpath) runs before a file on the console is overwritten
    // or deleted (/undo's snapshots).
    SyncResult sync(const std::string& vdir, const std::string& rdir, bool prefer_console,
                    const std::function<void(const std::string&)>& before_change, const Cancelled& cancelled);
    bool fetch(const std::string& rpath, std::string& data, std::string* err);

    // A terminal on the PC: cmd (a login bash when empty) runs there in rdir
    // with a terminal of its own, as over ssh -t. keys() waits a little for
    // what is typed and returns false once the terminal is gone; size() gives
    // the terminal's size, which the PC follows. Returns the exit status, or
    // -1 with *err.
    struct Term {
        std::function<bool(std::string& keys)> keys;
        std::function<void(int& rows, int& cols)> size;
        std::function<void(const std::string&)> output;
    };
    int terminal(const std::string& rdir, const std::string& cmd, const Term& t, std::string* err);

    // What the runner tool and nxsh's runner command do: sync the console's
    // folder to the PC (unless it is the SD card's root), run the command in
    // dir (a console path), and sync back what it changed.
    struct Run {
        std::string folder, dir, command;
        std::string install;   // an .nro the command builds (relative to dir), for /switch
        int64_t timeout_ms = 600000;
        bool sync = true;
        Cancelled cancelled;
        std::function<void(const std::string&)> on_output, before_change;
        const Term* term = nullptr;   // the command runs at this terminal instead
        ExecResult exec;
        SyncResult before, after;
        std::string installed;   // what happened to the .nro
        std::string notes() const;   // what was synced, conflicts, files left out, the .nro
    };
    void run(Run& r);

    // Called when a PC connects, leaves, is paired or removed (the engine's
    // runner.updated event). An owner clears only its own.
    void listen(const void* owner, std::function<void()> fn);
    void unlisten(const void* owner);

private:
    struct Impl;
    Impl* impl();
    void changed();
    Impl* impl_ = nullptr;
};
Hub& hub();

#ifndef __SWITCH__
// `opencodenx runner [URL | CODE] [--workspace DIR] [--name NAME] [--forget]`
// on the PC: pairs (with the URL in the console's QR code, or its code and a
// console found on the network), then serves the console until stopped.
int client_main(const std::vector<std::string>& args, const std::atomic<bool>* stop);
#endif

}  // namespace oc::runner
