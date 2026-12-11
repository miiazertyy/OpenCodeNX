// session.cpp — see session.hpp.
#include "session.hpp"

#include <atomic>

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

void SessionStore::set_dir(const std::string& vdir) {
    std::lock_guard<std::mutex> lk(idx_mu_);
    dir_ = vdir;
    index_.clear();
    index_loaded_ = index_dirty_ = false;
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
        index_dirty_ = true;
    }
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
    std::string text;
    if (!vfs::read_file(dir_ + "/" + id + ".json", text, 256u << 20, err)) return false;
    Json j;
    if (!Json::parse(text, j, err, false)) return false;
    out = SessionInfo::from_json(j);
    std::string log;
    if (out.log_gen && vfs::read_file(dir_ + "/" + id + ".log", log, 256u << 20)) apply_log(log, out);
    return !out.id.empty();
}

bool SessionStore::remove(const std::string& id) const {
    vfs::remove_tree(snapshot_dir(id));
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
    std::vector<SessionSummary> out;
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
        // New or changed outside this store: read it once.
        std::string text;
        if (!vfs::read_file(dir_ + "/" + e.name, text, 256u << 20)) continue;
        Json j;
        if (!Json::parse(text, j, nullptr, false)) continue;
        SessionSummary s;
        s.id = j["id"].str();
        if (s.id.empty()) continue;
        s.title = j["title"].str();
        s.parent_id = j["parentID"].str();
        s.agent = j["agent"].str();
        s.model = j["model"].str();
        s.created = j["time"]["created"].integer();
        s.updated = j["time"]["updated"].integer();
        s.message_count = j["messages"].size();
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
    std::sort(out.begin(), out.end(), [](const SessionSummary& a, const SessionSummary& b) { return a.updated > b.updated; });
    return out;
}

}  // namespace oc
