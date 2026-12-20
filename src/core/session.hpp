// session.hpp — sessions, messages and parts (OpenCode's data model), stored
// as one JSON file per session on the SD card.
#pragma once
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "json.hpp"
#include "llm.hpp"
#include "permission.hpp"

namespace oc {

struct ToolState {
    std::string status = "pending";   // pending | running | completed | error
    Json input;                       // parsed arguments
    std::string raw_input;            // arguments as they stream in
    std::string output;
    std::string title;                // short summary for the UI ("Read /switch/x.ini")
    Json metadata;                    // diff, exit code, counts...
    std::string error;
    int64_t start = 0, end = 0;
};

struct Part {
    std::string id;
    std::string type;                 // text | reasoning | tool | file | compaction | shell
    std::string text;
    std::string signature;            // reasoning signature (Anthropic)
    std::string call_id, tool;        // tool parts
    ToolState state;
    std::string path, mime, data;     // file parts (data = base64 for images)
    bool synthetic = false;           // sent to the model but hidden in the UI
    uint64_t version = 0;             // bumped on every change (UI caches)
    int64_t time_start = 0, time_end = 0;

    Json to_json() const;
    static Part from_json(const Json& j);
};

struct MessageInfo {
    std::string id;
    std::string role;                 // user | assistant
    std::string agent;
    std::string model;                // provider/model
    std::string variant;              // the model variant it used (/effort), "" = default
    int64_t created = 0, completed = 0;
    std::vector<Part> parts;
    llm::Usage tokens;
    double cost = 0;
    std::string finish;
    std::string error;
    bool summary = false;             // a compaction summary
    bool synthetic = false;           // injected by OpenCodeNX (e.g. "continue")
    bool cut = false;                 // read lean (SessionStore::Lean): some of it was left out, so it is never written back

    Json to_json() const;
    static MessageInfo from_json(const Json& j);
    std::string plain_text() const;   // concatenated text parts
};

struct Todo {
    std::string id, content, status = "pending", priority = "medium";
    Json to_json() const;
    static Todo from_json(const Json& j);
};

// One file a turn changed, with what it was before (for /undo) and after (for /redo).
struct FileChange {
    std::string message_id;
    std::string path;
    bool existed = false;
    std::string backup;               // vpath of the saved previous content
    bool post_existed = false;
    std::string post_backup;          // saved after-content (filled when undone)
    Json to_json() const;
    static FileChange from_json(const Json& j);
};

struct RedoEntry {
    std::vector<MessageInfo> messages;
    std::vector<FileChange> changes;
};

struct SessionInfo {
    std::string id;
    std::string title;
    std::string parent_id;
    std::string agent = "build";
    std::string model;
    std::string cwd = "/";
    int64_t created = 0, updated = 0;
    std::vector<MessageInfo> messages;
    std::vector<Todo> todos;
    Ruleset approvals;                // "Always" answers for this session
    std::vector<FileChange> changes;  // snapshots of the current history
    std::vector<RedoEntry> redo;
    double cost = 0;
    llm::Usage tokens;
    bool title_generated = false;
    uint64_t log_gen = 0;             // which <id>.log lines belong to this file (SessionStore)
    bool blobs_moved = false;         // load() moved images out of the file: write it again in full
    // Read lean (SessionStore::Lean): some messages are cut short in memory
    // (MessageInfo::cut), so the files are only added to, never rewritten.
    bool lean = false;
    bool redo_left_out = false;       // lean: the redo list stayed in the file, and to_json leaves it out
    size_t dropped = 0;               // lean: the oldest messages that stayed in the file

    Json to_json(bool with_messages = true) const;
    // with_state: approvals, changes and redo (what the session file keeps
    // besides the messages).
    Json to_json(bool with_messages, bool with_state) const;
    static SessionInfo from_json(const Json& j);
    MessageInfo* message(const std::string& id);
    Part* part(const std::string& message_id, const std::string& part_id);
    const MessageInfo* last_assistant() const;
};

// Lightweight listing entry.
struct SessionSummary {
    std::string id, title, parent_id, agent, model;
    int64_t created = 0, updated = 0;
    size_t message_count = 0;
    double cost = 0;
};

// One compact JSON file per session, and an index of their summaries
// (sessions.index) so the list opens without reading every file: a file whose
// size and time match its index entry is not read again. While the agent
// works, changes go to <id>.log instead (the messages that changed, appended),
// and the next full write folds them back in.
class SessionStore {
public:
    void set_dir(const std::string& vdir);
    const std::string& dir() const { return dir_; }
    bool save(const SessionInfo& s, std::string* err = nullptr) const;
    // Writes a session already turned into JSON (the engine serializes under
    // its lock and writes after it).
    bool write(const std::string& id, const std::string& json, const SessionSummary& sum, std::string* err = nullptr) const;
    // Appends lines to the session's log: {"g":gen,"s":{...}} for everything
    // but the messages, {"g":gen,"m":{...}} for one message, {"g":gen,"d":id}
    // for a message removed.
    bool append(const std::string& id, const std::string& lines, const SessionSummary& sum, std::string* err = nullptr) const;
    static SessionSummary summary(const SessionInfo& s);
    static uint64_t bytes_written();   // session files and logs, since start (the benchmark)
    // For a program with a few MB of memory (the chat agent): in a message,
    // a text longer than `cut` bytes keeps its start and its end around a
    // note saying how much was left out, and a list its first items; once
    // the messages pass `budget` bytes, the oldest are squeezed to their
    // gist. The files are left as they are.
    struct Lean {
        size_t cut = 0, budget = 0;
    };
    // The note where a lean read left text out: "[... 12 KB" kLeftOut "]".
    static constexpr const char* kLeftOut = " left out here to fit the chat agent's memory; OpenCodeNX has it all ...";
    // The messages are read one at a time (and each of their parts), so a
    // long chat never sits in memory as JSON whole.
    bool load(const std::string& id, SessionInfo& out, std::string* err = nullptr, const Lean* lean = nullptr) const;
    // Squeezes the oldest messages (up to the last of the user's, whose turn
    // is kept) to their gist until about `want` bytes went; says how many
    // were squeezed and returns the bytes that went. They are marked cut,
    // so they are never written back.
    static size_t squeeze_oldest(std::vector<MessageInfo>& msgs, size_t want, size_t* n = nullptr);
    bool remove(const std::string& id) const;
    std::vector<SessionSummary> list() const;
    void flush_index() const;   // writes the index if it changed
    std::string snapshot_dir(const std::string& session_id) const;
    // Images the tools return are kept in files of their own,
    // <data>/blobs/<session id>/<hash>.b64 (base64), and the session holds
    // their name ("blob" instead of "data" in metadata.attachments), so a
    // session file stays small enough to read in a few MB of memory.
    bool put_blob(const std::string& session_id, std::string_view base64, std::string& name) const;
    bool get_blob(const std::string& name, std::string& base64) const;
    std::string blob_dir() const;
private:
    struct IndexEntry {
        SessionSummary s;
        uint64_t size = 0;
        int64_t mtime = 0;
    };
    void load_index() const;    // idx_mu_ held
    void save_index() const;    // idx_mu_ held
    std::string dir_;
    mutable std::mutex idx_mu_;
    mutable std::map<std::string, IndexEntry> index_;
    mutable bool index_loaded_ = false, index_dirty_ = false;
    // When the folder was last read in full (0: not yet). Every session file
    // goes through this store, so until kRescanMs later the list comes from
    // the index alone: reading the folder costs a stat per file, which on the
    // console's SD card took longer than the overlay waits, and requests
    // that waited behind one another each read it again.
    mutable int64_t scanned_ms_ = 0;
    // One list() at a time reads the folder; the ones waiting behind it then
    // use what it found.
    mutable std::mutex scan_mu_;
public:
    static constexpr int64_t kRescanMs = 5 * 60 * 1000;
    // Tests: the folder is read again at the next list().
    void rescan() const;
};

}  // namespace oc
