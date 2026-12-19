// session.cpp — see session.hpp.
#include "session.hpp"

#include <atomic>
#include <cctype>
#include <cstdio>

#include <set>

#include <algorithm>

#include "util.hpp"
#include "vfs.hpp"

namespace oc {

static Json usage_json(const llm::Usage& u) {
    Json j = Json::object();
    j["input"] = u.input;
    j["output"] = u.output;
    j["reasoning"] = u.reasoning;
    j["cache_read"] = u.cache_read;
    j["cache_write"] = u.cache_write;
    return j;
}

static llm::Usage usage_from(const Json& j) {
    llm::Usage u;
    u.input = j["input"].integer();
    u.output = j["output"].integer();
    u.reasoning = j["reasoning"].integer();
    u.cache_read = j["cache_read"].integer();
    u.cache_write = j["cache_write"].integer();
    return u;
}

Json Part::to_json() const {
    Json j = Json::object();
    j["id"] = id;
    j["type"] = type;
    if (!text.empty()) j["text"] = text;
    if (!signature.empty()) j["signature"] = signature;
    if (type == "tool") {
        j["callID"] = call_id;
        j["tool"] = tool;
        Json s = Json::object();
        s["status"] = state.status;
        s["input"] = state.input.is_null() ? Json::object() : state.input;
        if (!state.raw_input.empty() && state.input.is_null()) s["raw"] = state.raw_input;
        if (!state.output.empty()) s["output"] = state.output;
        if (!state.title.empty()) s["title"] = state.title;
        if (!state.metadata.is_null()) s["metadata"] = state.metadata;
        if (!state.error.empty()) s["error"] = state.error;
        s["time"]["start"] = state.start;
        s["time"]["end"] = state.end;
        j["state"] = s;
    }
    if (!path.empty()) j["path"] = path;
    if (!mime.empty()) j["mime"] = mime;
    if (!data.empty()) j["data"] = data;
    if (synthetic) j["synthetic"] = true;
    if (time_start) j["time"]["start"] = time_start;
    if (time_end) j["time"]["end"] = time_end;
    return j;
}

Part Part::from_json(const Json& j) {
    Part p;
    p.id = j["id"].str();
    p.type = j["type"].str();
    p.text = j["text"].str();
    p.signature = j["signature"].str();
    p.call_id = j["callID"].str();
    p.tool = j["tool"].str();
    const Json& s = j["state"];
    p.state.status = s["status"].str("completed");
    p.state.input = s["input"];
    p.state.raw_input = s["raw"].str();
    p.state.output = s["output"].str();
    p.state.title = s["title"].str();
    p.state.metadata = s["metadata"];
    p.state.error = s["error"].str();
    p.state.start = s["time"]["start"].integer();
    p.state.end = s["time"]["end"].integer();
    p.path = j["path"].str();
    p.mime = j["mime"].str();
    p.data = j["data"].str();
    p.synthetic = j["synthetic"].boolean();
    p.time_start = j["time"]["start"].integer();
    p.time_end = j["time"]["end"].integer();
    p.version = 1;
    return p;
}

Json MessageInfo::to_json() const {
    Json j = Json::object();
    j["id"] = id;
    j["role"] = role;
    if (!agent.empty()) j["agent"] = agent;
    if (!model.empty()) j["model"] = model;
    if (!variant.empty()) j["variant"] = variant;
    j["time"]["created"] = created;
    if (completed) j["time"]["completed"] = completed;
    Json parts_j = Json::array();
    for (const auto& p : parts) parts_j.push_back(p.to_json());
    j["parts"] = parts_j;
    if (role == "assistant") {
        j["tokens"] = usage_json(tokens);
        j["cost"] = cost;
    }
    if (!finish.empty()) j["finish"] = finish;
    if (!error.empty()) j["error"] = error;
    if (summary) j["summary"] = true;
    if (synthetic) j["synthetic"] = true;
    return j;
}

MessageInfo MessageInfo::from_json(const Json& j) {
    MessageInfo m;
    m.id = j["id"].str();
    m.role = j["role"].str();
    m.agent = j["agent"].str();
    m.model = j["model"].str();
    m.variant = j["variant"].str();
    m.created = j["time"]["created"].integer();
    m.completed = j["time"]["completed"].integer();
    for (const auto& p : j["parts"].elements()) m.parts.push_back(Part::from_json(p));
    m.tokens = usage_from(j["tokens"]);
    m.cost = j["cost"].number();
    m.finish = j["finish"].str();
    m.error = j["error"].str();
    m.summary = j["summary"].boolean();
    m.synthetic = j["synthetic"].boolean();
    return m;
}

std::string MessageInfo::plain_text() const {
    std::string out;
    for (const auto& p : parts) {
        if (p.type != "text" || p.synthetic) continue;
        if (!out.empty()) out += "\n";
        out += p.text;
    }
    return out;
}

Json Todo::to_json() const {
    Json j = Json::object();
    j["id"] = id;
    j["content"] = content;
    j["status"] = status;
    j["priority"] = priority;
    return j;
}

Todo Todo::from_json(const Json& j) {
    Todo t;
    t.id = j["id"].str();
    t.content = j["content"].str();
    t.status = j["status"].str("pending");
    t.priority = j["priority"].str("medium");
    return t;
}

Json FileChange::to_json() const {
    Json j = Json::object();
    j["message"] = message_id;
    j["path"] = path;
    j["existed"] = existed;
    if (!backup.empty()) j["backup"] = backup;
    if (post_existed) j["post_existed"] = true;
    if (!post_backup.empty()) j["post_backup"] = post_backup;
    return j;
}

FileChange FileChange::from_json(const Json& j) {
    FileChange c;
    c.message_id = j["message"].str();
    c.path = j["path"].str();
    c.existed = j["existed"].boolean();
    c.backup = j["backup"].str();
    c.post_existed = j["post_existed"].boolean();
    c.post_backup = j["post_backup"].str();
    return c;
}

Json SessionInfo::to_json(bool with_messages) const { return to_json(with_messages, with_messages); }

Json SessionInfo::to_json(bool with_messages, bool with_state) const {
    Json j = Json::object();
    j["id"] = id;
    j["title"] = title;
    if (!parent_id.empty()) j["parentID"] = parent_id;
    j["agent"] = agent;
    j["model"] = model;
    j["cwd"] = cwd;
    j["time"]["created"] = created;
    j["time"]["updated"] = updated;
    j["cost"] = cost;
    j["tokens"] = usage_json(tokens);
    j["title_generated"] = title_generated;
    Json todos_j = Json::array();
    for (const auto& t : todos) todos_j.push_back(t.to_json());
    j["todos"] = todos_j;
    if (log_gen && with_state) j["logGen"] = (double)log_gen;
    if (with_messages) {
        Json msgs = Json::array();
        for (const auto& m : messages) msgs.push_back(m.to_json());
        j["messages"] = msgs;
    }
    if (with_state) {
        Json ap = Json::array();
        for (const auto& r : approvals) ap.push_back(r.to_json());
        j["approvals"] = ap;
        Json ch = Json::array();
        for (const auto& c : changes) ch.push_back(c.to_json());
        j["changes"] = ch;
        Json redo_j = Json::array();
        for (const auto& r : redo) {
            Json e = Json::object();
            Json rm = Json::array();
            for (const auto& m : r.messages) rm.push_back(m.to_json());
            e["messages"] = rm;
            Json rc = Json::array();
            for (const auto& c : r.changes) rc.push_back(c.to_json());
            e["changes"] = rc;
            redo_j.push_back(e);
        }
        j["redo"] = redo_j;
    }
    if (!with_messages && !with_state) j["message_count"] = (int64_t)messages.size();
    return j;
}

SessionInfo SessionInfo::from_json(const Json& j) {
    SessionInfo s;
    s.id = j["id"].str();
    s.title = j["title"].str();
    s.parent_id = j["parentID"].str();
    s.agent = j["agent"].str("build");
    s.model = j["model"].str();
    s.cwd = j["cwd"].str("/");
    s.created = j["time"]["created"].integer();
    s.updated = j["time"]["updated"].integer();
    s.cost = j["cost"].number();
    s.tokens = usage_from(j["tokens"]);
    s.title_generated = j["title_generated"].boolean();
    s.log_gen = (uint64_t)std::max<int64_t>(0, j["logGen"].integer());
    for (const auto& t : j["todos"].elements()) s.todos.push_back(Todo::from_json(t));
    for (const auto& m : j["messages"].elements()) s.messages.push_back(MessageInfo::from_json(m));
    for (const auto& r : j["approvals"].elements()) {
        PermissionRule rule;
        if (PermissionRule::from_json(r, rule)) s.approvals.push_back(rule);
    }
    for (const auto& c : j["changes"].elements()) s.changes.push_back(FileChange::from_json(c));
    for (const auto& r : j["redo"].elements()) {
        RedoEntry e;
        for (const auto& m : r["messages"].elements()) e.messages.push_back(MessageInfo::from_json(m));
        for (const auto& c : r["changes"].elements()) e.changes.push_back(FileChange::from_json(c));
        s.redo.push_back(std::move(e));
    }
    return s;
}

MessageInfo* SessionInfo::message(const std::string& mid) {
    for (auto& m : messages)
        if (m.id == mid) return &m;
    return nullptr;
}

Part* SessionInfo::part(const std::string& mid, const std::string& pid) {
    MessageInfo* m = message(mid);
    if (!m) return nullptr;
    for (auto& p : m->parts)
        if (p.id == pid) return &p;
    return nullptr;
}

const MessageInfo* SessionInfo::last_assistant() const {
    for (size_t i = messages.size(); i > 0; i--)
        if (messages[i - 1].role == "assistant") return &messages[i - 1];
    return nullptr;
}

// ─── Store ───────────────────────────────────────────────────────────────────

namespace {

uint64_t fnv1a_step(uint64_t h, char c) { return (h ^ (unsigned char)c) * 1099511628211ull; }

bool safe_id(const std::string& id) {
    if (id.empty() || id.size() > 64) return false;
    for (char c : id)
        if (!isalnum((unsigned char)c) && c != '_' && c != '-') return false;
    return true;
}

// Reads a session file a piece at a time, so its images never sit in
// memory whole: kMove writes each tool image (a "data" string in
// metadata.attachments) to a blob file and leaves "blob": its name;
// kSummary drops the messages and keeps their number ("__count"), for the
// list. What comes out is JSON for Json::parse, which checks the rest.
class Slim {
public:
    enum Mode { kMove, kSummary };
    Slim(FILE* f, Mode m, const SessionStore* store, const std::string& sid)
        : f_(f), mode_(m), store_(store), sid_(sid), buf_(16384, '\0') {}

    bool run(std::string& out, int& moved) {
        std::vector<char> st;            // '{' or '['
        std::vector<std::string> keys;   // the key each open container is the value of
        bool want_key = false;
        std::string pending;             // the key whose value comes next
        int c;
        while ((c = get()) >= 0) {
            if (c == '"') {
                if (!st.empty() && st.back() == '{' && want_key) {
                    std::string key;
                    if (!raw_string(&key, 4096)) {
                        // An odd key: copy it as it is.
                        out += '"';
                        out += key;
                        if (!copy_rest(out)) return false;
                        want_key = false;
                        pending.clear();
                        continue;
                    }
                    want_key = false;
                    std::string between;
                    while (is_ws(peek())) between += (char)get();
                    if (peek() != ':') return false;
                    between += (char)get();
                    while (is_ws(peek())) between += (char)get();
                    int v = peek();
                    bool in_attachment = st.size() >= 2 && st[st.size() - 2] == '[' && keys[keys.size() - 2] == "attachments";
                    if (key == "data" && v == '"' && (mode_ == kSummary || in_attachment)) {
                        get();
                        if (!data(out, between, moved)) return false;
                        continue;
                    }
                    if (mode_ == kSummary && st.size() == 1 && key == "messages" && v == '[') {
                        get();
                        long n = count_items();
                        if (n < 0) return false;
                        out += "\"__count\":" + std::to_string(n) + ",\"messages\":[]";
                        continue;
                    }
                    out += '"';
                    out += key;
                    out += '"';
                    out += between;
                    pending = key;
                    continue;
                }
                out += '"';
                if (!copy_rest(out)) return false;
                pending.clear();
                continue;
            }
            switch (c) {
            case '{':
            case '[':
                st.push_back((char)c);
                keys.push_back(pending);
                want_key = c == '{';
                break;
            case '}':
            case ']':
                if (st.empty() || st.back() != (c == '}' ? '{' : '[')) return false;
                st.pop_back();
                keys.pop_back();
                break;
            case ',':
                if (!st.empty() && st.back() == '{') want_key = true;
                break;
            default:
                break;
            }
            pending.clear();
            out += (char)c;
        }
        return st.empty() && !out.empty();
    }

private:
    static bool is_ws(int c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }
    int peek() {
        if (p_ == n_) {
            n_ = fread(&buf_[0], 1, buf_.size(), f_);
            p_ = 0;
            if (n_ == 0) return -1;
        }
        return (unsigned char)buf_[p_];
    }
    int get() {
        int c = peek();
        if (c >= 0) p_++;
        return c;
    }
    // The rest of a string (after its opening quote) into *out as written,
    // up to `limit` bytes: false when it is longer (what was read is in
    // *out) or cut short.
    bool raw_string(std::string* out, size_t limit) {
        int c;
        while ((c = get()) >= 0) {
            if (c == '"') return true;
            out->push_back((char)c);
            if (c == '\\') {
                int d = get();
                if (d < 0) return false;
                out->push_back((char)d);
            }
            if (out->size() >= limit) return false;
        }
        return false;
    }
    bool copy_rest(std::string& out) {
        int c;
        while ((c = get()) >= 0) {
            out.push_back((char)c);
            if (c == '"') return true;
            if (c == '\\') {
                int d = get();
                if (d < 0) return false;
                out.push_back((char)d);
            }
        }
        return false;
    }
    bool skip_rest(uint64_t* hash, FILE* to) {
        int c;
        while ((c = get()) >= 0) {
            if (c == '"') return true;
            char ch = (char)c;
            if (hash) *hash = fnv1a_step(*hash, ch);
            if (to && fputc(ch, to) == EOF) return false;
            if (c == '\\') {
                int d = get();
                if (d < 0) return false;
                if (hash) *hash = fnv1a_step(*hash, (char)d);
                if (to && fputc(d, to) == EOF) return false;
            }
        }
        return false;
    }
    // A "data" string, its opening quote read.
    bool data(std::string& out, const std::string& between, int& moved) {
        const size_t kSmall = 4096;
        std::string head;
        if (raw_string(&head, kSmall)) {
            out += "\"data\"" + between + "\"" + head + "\"";
            return true;
        }
        if (head.size() < kSmall) return false;   // cut short
        if (mode_ == kSummary) {
            out += "\"data\"" + between + "\"\"";
            return skip_rest(nullptr, nullptr);
        }
        // Into a blob file, named after what it holds.
        std::string dir = store_ ? store_->blob_dir() + "/" + sid_ : std::string();
        std::string tmp = dir + "/incoming.tmp";
        FILE* to = nullptr;
        if (store_ && safe_id(sid_) && vfs::mkdirs(dir)) to = fopen(vfs::real(tmp).c_str(), "wb");
        if (!to) {
            // Kept in the file as before.
            out += "\"data\"" + between + "\"" + head;
            return copy_rest(out);
        }
        uint64_t h = 1469598103934665603ull;
        for (char ch : head) h = fnv1a_step(h, ch);
        bool ok = fwrite(head.data(), 1, head.size(), to) == head.size();
        bool ended = skip_rest(&h, ok ? to : nullptr);
        ok = fclose(to) == 0 && ok && ended;
        if (!ended) {
            vfs::remove_file(tmp);
            return false;
        }
        char hex[17];
        snprintf(hex, sizeof hex, "%016llx", (unsigned long long)h);
        std::string name = sid_ + "/" + hex + ".b64";
        std::string final_path = store_->blob_dir() + "/" + name;
        if (ok) {
            if (vfs::exists(final_path)) vfs::remove_file(tmp);   // the same image, already there
            else ok = vfs::rename(tmp, final_path);
        }
        if (!ok) {
            // The card is full or read-only: the image is lost from this
            // copy, but the session still opens.
            vfs::remove_file(tmp);
            out += "\"data\"" + between + "\"\"";
            return true;
        }
        out += "\"blob\"" + between + "\"" + name + "\"";
        moved++;
        return true;
    }
    // The items of an array, its '[' read, up to and with its ']'.
    long count_items() {
        long commas = 0;
        int depth = 0;
        bool any = false;
        int c;
        while ((c = get()) >= 0) {
            if (c == '"') {
                if (!skip_rest(nullptr, nullptr)) return -1;
                any = true;
            } else if (c == '{' || c == '[') {
                depth++;
                any = true;
            } else if (c == '}' || c == ']') {
                if (depth == 0) return c == ']' ? (any ? commas + 1 : 0) : -1;
                depth--;
            } else if (c == ',' && depth == 0) {
                commas++;
            } else if (!is_ws(c)) {
                any = true;
            }
        }
        return -1;
    }

    FILE* f_;
    Mode mode_;
    const SessionStore* store_;
    std::string sid_;
    std::string buf_;   // on the heap: some threads have small stacks
    size_t p_ = 0, n_ = 0;
};

// Reads <path> through Slim into JSON.
bool slim_read(const std::string& vpath, Slim::Mode mode, const SessionStore* store, const std::string& sid, Json& out,
               int& moved, std::string* err) {
    FILE* f = fopen(vfs::real(vpath).c_str(), "rb");
    if (!f) {
        if (err) *err = vfs::errno_string();
        return false;
    }
    std::string text;
    moved = 0;
    bool ok = Slim(f, mode, store, sid).run(text, moved);
    fclose(f);
    if (!ok) {
        if (err) *err = "the file is cut short or isn't JSON";
        return false;
    }
    return Json::parse(text, out, err, false);
}

}  // namespace

std::string SessionStore::blob_dir() const { return vfs::dirname(dir_) + "/blobs"; }

bool SessionStore::put_blob(const std::string& session_id, std::string_view base64, std::string& name) const {
    if (!safe_id(session_id)) return false;
    uint64_t h = 1469598103934665603ull;
    for (char c : base64) h = fnv1a_step(h, c);
    char hex[17];
    snprintf(hex, sizeof hex, "%016llx", (unsigned long long)h);
    name = session_id + "/" + hex + ".b64";
    std::string path = blob_dir() + "/" + name;
    if (vfs::exists(path)) return true;
    return vfs::mkdirs(blob_dir() + "/" + session_id) && vfs::write_file_atomic(path, base64);
}

bool SessionStore::get_blob(const std::string& name, std::string& base64) const {
    size_t slash = name.find('/');
    if (slash == std::string::npos || !safe_id(name.substr(0, slash))) return false;
    std::string file = name.substr(slash + 1);
    if (file.size() != 20 || file.compare(16, 4, ".b64") != 0 || file.find_first_not_of("0123456789abcdef") != 16) return false;
    if (!vfs::read_file(blob_dir() + "/" + name, base64, 64u << 20)) return false;
    if (base64.find('\\') != std::string::npos) {
        // Written as it was in the session file: undo JSON's escapes.
        Json j;
        if (!Json::parse("\"" + base64 + "\"", j, nullptr, false)) return false;
        base64 = j.str();
    }
    return true;
}


void SessionStore::set_dir(const std::string& vdir) {
    std::lock_guard<std::mutex> lk(idx_mu_);
    dir_ = vdir;
    index_.clear();
    index_loaded_ = index_dirty_ = false;
    scanned_ms_ = 0;
}

void SessionStore::rescan() const {
    std::lock_guard<std::mutex> lk(idx_mu_);
    scanned_ms_ = 0;
}

SessionSummary SessionStore::summary(const SessionInfo& s) {
    SessionSummary o;
    o.id = s.id;
    o.title = s.title;
    o.parent_id = s.parent_id;
    o.agent = s.agent;
    o.model = s.model;
    o.created = s.created;
    o.updated = s.updated;
    o.message_count = s.messages.size();
    o.cost = s.cost;
    return o;
}

bool SessionStore::save(const SessionInfo& s, std::string* err) const {
    return write(s.id, s.to_json(true).dump(), summary(s), err);
}

static std::atomic<uint64_t> g_bytes_written{0};
uint64_t SessionStore::bytes_written() { return g_bytes_written.load(); }

bool SessionStore::write(const std::string& id, const std::string& json, const SessionSummary& sum, std::string* err) const {
    std::string path = dir_ + "/" + id + ".json";
    if (!vfs::write_file_atomic(path, json, err)) return false;
    g_bytes_written += json.size();
    // The full file has everything the log had (a log left behind by a crash
    // here is skipped on load: its lines carry the previous generation).
    if (vfs::exists(dir_ + "/" + id + ".log")) vfs::remove_file(dir_ + "/" + id + ".log");
    vfs::Stat st = vfs::stat(path);
    std::lock_guard<std::mutex> lk(idx_mu_);
    load_index();
    IndexEntry& e = index_[id];
    e.s = sum;
    e.size = st.size;
    e.mtime = st.mtime;
    index_dirty_ = true;
    return true;
}

void SessionStore::load_index() const {
    if (index_loaded_) return;
    index_loaded_ = true;
    std::string text;
    if (!vfs::read_file(dir_ + "/sessions.index", text, 64u << 20)) return;
    Json j;
    if (!Json::parse(text, j, nullptr, false) || j["v"].integer() != 1) return;
    for (const auto& kv : j["sessions"].items()) {
        const Json& e = kv.second;
        IndexEntry ie;
        ie.s.id = e["id"].str();
        ie.s.title = e["title"].str();
        ie.s.parent_id = e["parentID"].str();
        ie.s.agent = e["agent"].str();
        ie.s.model = e["model"].str();
        ie.s.created = e["created"].integer();
        ie.s.updated = e["updated"].integer();
        ie.s.message_count = (size_t)std::max<int64_t>(0, e["messages"].integer());
        ie.s.cost = e["cost"].number();
        ie.size = (uint64_t)std::max<int64_t>(0, e["size"].integer());
        ie.mtime = e["mtime"].integer();
        if (!ie.s.id.empty()) index_[kv.first] = ie;
    }
}

void SessionStore::save_index() const {
    Json sessions = Json::object();
    for (const auto& kv : index_) {
        const IndexEntry& ie = kv.second;
        Json e = Json::object();
        e["id"] = ie.s.id;
        e["title"] = ie.s.title;
        if (!ie.s.parent_id.empty()) e["parentID"] = ie.s.parent_id;
        e["agent"] = ie.s.agent;
        e["model"] = ie.s.model;
        e["created"] = (double)ie.s.created;
        e["updated"] = (double)ie.s.updated;
        e["messages"] = (double)ie.s.message_count;
        e["cost"] = ie.s.cost;
        e["size"] = (double)ie.size;
        e["mtime"] = (double)ie.mtime;
        sessions[kv.first] = e;
    }
    Json j = Json::object();
    j["v"] = 1;
    j["sessions"] = sessions;
    if (vfs::write_file_atomic(dir_ + "/sessions.index", j.dump())) index_dirty_ = false;
}

void SessionStore::flush_index() const {
    std::lock_guard<std::mutex> lk(idx_mu_);
    if (index_dirty_) save_index();
}

bool SessionStore::append(const std::string& id, const std::string& lines, const SessionSummary& sum, std::string* err) const {
    std::string path = vfs::real(dir_ + "/" + id + ".log");
    FILE* f = fopen(path.c_str(), "ab");
    if (!f) {
        if (err) *err = "cannot write " + id + ".log: " + vfs::errno_string();
        return false;
    }
    bool ok = fwrite(lines.data(), 1, lines.size(), f) == lines.size();
    ok = fclose(f) == 0 && ok;
    g_bytes_written += lines.size();
    if (!ok) {
        if (err) *err = "cannot write " + id + ".log: " + vfs::errno_string();
        return false;
    }
    std::lock_guard<std::mutex> lk(idx_mu_);
    load_index();
    auto it = index_.find(id);
    if (it != index_.end()) {
        it->second.s = sum;   // the .json file itself is unchanged, so its size and time still match
    } else {
        index_[id].s = sum;   // listed now; its file is read at the next full listing
    }
    index_dirty_ = true;
    return true;
}

// Replays a session's log over its full file: "s" lines replace everything
// but the messages, "m" lines replace a message by id or add it at the end.
// Lines from another generation, and a last line cut short, are skipped.
static void apply_log(const std::string& text, SessionInfo& s) {
    size_t pos = 0;
    while (pos < text.size()) {
        size_t nl = text.find('\n', pos);
        if (nl == std::string::npos) break;   // cut short by a crash
        Json j;
        bool parsed = Json::parse(text.substr(pos, nl - pos), j, nullptr, false);
        pos = nl + 1;
        if (!parsed || (uint64_t)j["g"].integer() != s.log_gen) continue;
        if (j.has("s")) {
            std::vector<MessageInfo> msgs = std::move(s.messages);
            uint64_t gen = s.log_gen;
            s = SessionInfo::from_json(j["s"]);
            s.messages = std::move(msgs);
            s.log_gen = gen;
        } else if (j.has("m")) {
            MessageInfo m = MessageInfo::from_json(j["m"]);
            if (m.id.empty()) continue;
            if (MessageInfo* old = s.message(m.id)) *old = std::move(m);
            else s.messages.push_back(std::move(m));
        }
    }
}

bool SessionStore::load(const std::string& id, SessionInfo& out, std::string* err) const {
    Json j;
    int moved = 0;
    if (!slim_read(dir_ + "/" + id + ".json", Slim::kMove, this, id, j, moved, err)) return false;
    out = SessionInfo::from_json(j);
    j = Json();
    out.blobs_moved = moved > 0;
    std::string log;
    if (out.log_gen && vfs::read_file(dir_ + "/" + id + ".log", log, 256u << 20)) apply_log(log, out);
    return !out.id.empty();
}

bool SessionStore::remove(const std::string& id) const {
    vfs::remove_tree(snapshot_dir(id));
    if (safe_id(id) && vfs::exists(blob_dir() + "/" + id)) vfs::remove_tree(blob_dir() + "/" + id);
    bool ok = vfs::remove_file(dir_ + "/" + id + ".json");
    if (vfs::exists(dir_ + "/" + id + ".log")) vfs::remove_file(dir_ + "/" + id + ".log");
    std::lock_guard<std::mutex> lk(idx_mu_);
    load_index();
    if (index_.erase(id)) index_dirty_ = true;
    return ok;
}

std::string SessionStore::snapshot_dir(const std::string& id) const {
    return vfs::dirname(dir_) + "/snapshots/" + id;
}

std::vector<SessionSummary> SessionStore::list() const {
    std::lock_guard<std::mutex> one(scan_mu_);
    std::vector<SessionSummary> out;
    auto newest_first = [](const SessionSummary& a, const SessionSummary& b) { return a.updated > b.updated; };
    // Read in full a little while ago: the names alone say what was added
    // or removed since (a session deleted from a shell, a file copied in);
    // only something new needs the full read.
    {
        std::vector<std::string> names;
        bool listed = false;
        {
            std::lock_guard<std::mutex> lk(idx_mu_);
            listed = scanned_ms_ && now_ms() - scanned_ms_ < kRescanMs;
        }
        if (listed && vfs::list_names(dir_, names)) {
            std::set<std::string> have(names.begin(), names.end()), keys;
            for (const auto& n : names) {
                if (ends_with(n, ".json")) keys.insert(n.substr(0, n.size() - 5));
                else if (ends_with(n, ".json.tmp") && !have.count(n.substr(0, n.size() - 4))) keys.insert(n.substr(0, n.size() - 9));
            }
            std::lock_guard<std::mutex> lk(idx_mu_);
            bool unknown = false;
            for (const auto& k : keys)
                if (!index_.count(k)) { unknown = true; break; }
            if (!unknown && scanned_ms_) {
                for (auto it = index_.begin(); it != index_.end();) {
                    if (!keys.count(it->first)) {
                        it = index_.erase(it);
                        index_dirty_ = true;
                    } else {
                        out.push_back(it->second.s);
                        ++it;
                    }
                }
                if (index_dirty_) save_index();
                std::sort(out.begin(), out.end(), newest_first);
                return out;
            }
        }
    }
    std::vector<vfs::Entry> entries;
    if (!vfs::list_dir(dir_, entries)) return out;
    std::lock_guard<std::mutex> lk(idx_mu_);
    load_index();
    std::set<std::string> seen, names;
    for (const auto& e : entries) names.insert(e.name);
    for (const auto& e : entries) {
        // Caught being saved on a card where the old file goes before the
        // new one takes its name: the session is still there.
        if (!e.is_dir && ends_with(e.name, ".json.tmp") && !names.count(e.name.substr(0, e.name.size() - 4))) {
            std::string key = e.name.substr(0, e.name.size() - 9);
            auto it = index_.find(key);
            if (it != index_.end()) {
                seen.insert(key);
                out.push_back(it->second.s);
            }
            continue;
        }
        if (e.is_dir || !ends_with(e.name, ".json")) continue;
        std::string key = e.name.substr(0, e.name.size() - 5);
        seen.insert(key);
        auto it = index_.find(key);
        if (it != index_.end() && it->second.size == e.size && it->second.mtime == e.mtime) {
            out.push_back(it->second.s);
            continue;
        }
        // New or changed outside this store: read it once, without its
        // messages (a few MB of memory must do in the chat agent).
        Json j;
        int moved = 0;
        if (!slim_read(dir_ + "/" + e.name, Slim::kSummary, this, key, j, moved, nullptr)) continue;
        SessionSummary s;
        s.id = j["id"].str();
        if (s.id.empty()) continue;
        s.title = j["title"].str();
        s.parent_id = j["parentID"].str();
        s.agent = j["agent"].str();
        s.model = j["model"].str();
        s.created = j["time"]["created"].integer();
        s.updated = j["time"]["updated"].integer();
        s.message_count = (size_t)std::max<int64_t>(0, j["__count"].integer());
        s.cost = j["cost"].number();
        IndexEntry& ie = index_[key];
        ie.s = s;
        ie.size = e.size;
        ie.mtime = e.mtime;
        index_dirty_ = true;
        out.push_back(std::move(s));
    }
    for (auto it = index_.begin(); it != index_.end();) {
        if (!seen.count(it->first)) {
            it = index_.erase(it);
            index_dirty_ = true;
        } else {
            ++it;
        }
    }
    if (index_dirty_) save_index();
    scanned_ms_ = now_ms();
    std::sort(out.begin(), out.end(), newest_first);
    return out;
}

}  // namespace oc
