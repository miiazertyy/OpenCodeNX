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
    if (archived) j["time"]["archived"] = archived;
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
        for (const auto& r : redo_left_out ? std::vector<RedoEntry>() : redo) {
            Json e = Json::object();
            Json rm = Json::array();
            for (const auto& m : r.messages) rm.push_back(m.to_json());
            e["messages"] = rm;
            Json rc = Json::array();
            for (const auto& c : r.changes) rc.push_back(c.to_json());
            e["changes"] = rc;
            redo_j.push_back(e);
        }
        if (!redo_left_out) j["redo"] = redo_j;   // a log line without it keeps the file's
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
    s.archived = j["time"]["archived"].integer();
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
// With a Sink, each message goes to it as it ends, and before it each of
// its parts, one at a time, instead of into the output. Lean, a message's
// long texts and lists are cut short on the way (SessionStore::Lean).
class Slim {
public:
    enum Mode { kMove, kSummary };
    struct Sink {
        virtual ~Sink() = default;
        virtual bool part(const std::string& json) = 0;
        // `cut`: something in it (or in its parts) was left out.
        virtual bool message(const std::string& json, bool cut) = 0;
    };
    static constexpr int kMaxItems = 64;   // lean: the items a list in a message keeps

    Slim(FILE* f, Mode m, const SessionStore* store, const std::string& sid)
        : f_(f), mode_(m), store_(store), sid_(sid), buf_(16384, '\0') {}

    // log_line: the values are lines of a session's log, whose message is
    // "m" (left as "m":0); otherwise a session, whose messages are left as
    // "messages":[].
    void set_sink(Sink* s, bool log_line) {
        sink_ = s;
        log_ = log_line;
    }
    void set_lean(size_t cut) { cut_ = cut; }
    bool cut_any() const { return cut_any_; }
    bool redo_left_out() const { return redo_left_out_; }

    // The whole file as one value.
    bool run(std::string& out, int& moved) { return scan(out, moved, false) > 0; }
    // The next value (a log line): 1, 0 when only blanks were left, -1 when it
    // is broken or cut short (at_end() tells which).
    int run_one(std::string& out, int& moved) { return scan(out, moved, true); }
    bool at_end() { return peek() < 0; }
    // After run_one: true when its line ends there (a line cut short by a
    // crash has no newline).
    bool line_ends() {
        int c;
        while ((c = peek()) == ' ' || c == '\t' || c == '\r') get();
        if (c != '\n') return false;
        get();
        return true;
    }
    void skip_line() {
        int c;
        while ((c = get()) >= 0 && c != '\n') {}
    }

private:
    int scan(std::string& out, int& moved, bool one) {
        std::vector<char> st;            // '{' or '['
        std::vector<std::string> keys;   // the key each open container is the value of
        std::vector<int> items;          // lean: the commas so far in each open container
        bool want_key = false, any = false;
        std::string pending;             // the key whose value comes next
        msg_ = parts_ = part_ = -1;
        int c;
        while ((c = get()) >= 0) {
            if (!any) {
                if (one && is_ws(c)) continue;
                any = true;
            }
            if (c == '"') {
                if (!st.empty() && st.back() == '{' && want_key) {
                    std::string key;
                    if (!raw_string(&key, 4096)) {
                        // An odd key: copy it as it is.
                        out += '"';
                        out += key;
                        if (!copy_rest(out)) return -1;
                        want_key = false;
                        pending.clear();
                        continue;
                    }
                    want_key = false;
                    std::string between;
                    while (is_ws(peek())) between += (char)get();
                    if (peek() != ':') return -1;
                    between += (char)get();
                    while (is_ws(peek())) between += (char)get();
                    int v = peek();
                    bool in_attachment = st.size() >= 2 && st[st.size() - 2] == '[' && keys[keys.size() - 2] == "attachments";
                    if (key == "data" && v == '"' && (mode_ == kSummary || in_attachment)) {
                        get();
                        if (!data(out, between, moved)) return -1;
                        continue;
                    }
                    if (mode_ == kSummary && st.size() == 1 && key == "messages" && v == '[') {
                        get();
                        long n = count_items();
                        if (n < 0) return -1;
                        out += "\"__count\":" + std::to_string(n) + ",\"messages\":[]";
                        continue;
                    }
                    // Lean: what was undone stays in the file (SessionInfo::redo_left_out).
                    if (cut_ && key == "redo" && v == '[' && (log_ ? st.size() == 2 && keys[1] == "s" : st.size() == 1)) {
                        get();
                        long n = count_items();
                        if (n < 0) return -1;
                        if (n > 0) redo_left_out_ = true;
                        out += "\"redo\"" + between + "[]";
                        continue;
                    }
                    out += '"';
                    out += key;
                    out += '"';
                    out += between;
                    pending = key;
                    continue;
                }
                if (cut_ && msg_ >= 0 && pending != "signature") {
                    // An image in a message's part is all or nothing.
                    if (!lean_string(out, pending == "data")) return -1;
                } else {
                    out += '"';
                    if (!copy_rest(out)) return -1;
                }
                pending.clear();
                continue;
            }
            switch (c) {
            case '{':
            case '[': {
                int top = (int)st.size() - 1;
                bool is_msg = sink_ && c == '{' && msg_ < 0 &&
                              (log_ ? st.size() == 1 && pending == "m" : st.size() == 2 && st[1] == '[' && keys[1] == "messages");
                bool is_parts = sink_ && c == '[' && msg_ >= 0 && parts_ < 0 && top == msg_ && pending == "parts";
                bool is_part = sink_ && c == '{' && parts_ >= 0 && part_ < 0 && top == parts_;
                st.push_back((char)c);
                keys.push_back(pending);
                items.push_back(0);
                want_key = c == '{';
                int level = (int)st.size() - 1;
                if (is_msg) {
                    msg_ = level;
                    msg_start_ = out.size();
                    msg_cut_ = false;
                }
                if (is_parts) parts_ = level;
                if (is_part) {
                    part_ = level;
                    part_start_ = out.size();
                }
                pending.clear();
                out += (char)c;
                continue;
            }
            case '}':
            case ']': {
                if (st.empty() || st.back() != (c == '}' ? '{' : '[')) return -1;
                int level = (int)st.size() - 1;
                st.pop_back();
                keys.pop_back();
                items.pop_back();
                pending.clear();
                out += (char)c;
                if (level == part_) {
                    std::string text = out.substr(part_start_);
                    out.resize(part_start_);
                    part_ = -1;
                    if (!sink_->part(text)) return -1;
                } else if (level == parts_) {
                    parts_ = -1;
                } else if (level == msg_) {
                    std::string text = out.substr(msg_start_);
                    out.resize(msg_start_);
                    msg_ = -1;
                    if (!sink_->message(text, msg_cut_)) return -1;
                    if (log_) out += '0';
                }
                if (one && st.empty()) return 1;
                continue;
            }
            case ',':
                if (!st.empty() && st.back() == '{') want_key = true;
                if (sink_ && ((parts_ >= 0 && (int)st.size() - 1 == parts_) ||
                              (!log_ && msg_ < 0 && st.size() == 2 && keys[1] == "messages")))
                    continue;   // between two items that went to the sink
                if (cut_ && msg_ >= 0 && !st.empty() && st.back() == '[' && (int)st.size() - 1 != parts_ && ++items.back() >= kMaxItems) {
                    // The rest of a long list in a message: left out, and
                    // the list closed as its ']' would.
                    if (!skip_list_rest()) return -1;
                    mark_cut();
                    st.pop_back();
                    keys.pop_back();
                    items.pop_back();
                    pending.clear();
                    out += ']';
                    continue;
                }
                break;
            default:
                break;
            }
            pending.clear();
            out += (char)c;
        }
        if (one) return any ? -1 : 0;
        return st.empty() && !out.empty() ? 1 : -1;
    }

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
    void mark_cut() {
        msg_cut_ = true;
        cut_any_ = true;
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
    // One character of a string as written into u: an escape whole (a
    // surrogate pair's two together), a UTF-8 sequence whole. 1, 0 at the
    // closing quote, -1 when the file ends first.
    int unit(std::string& u) {
        u.clear();
        int c = get();
        if (c < 0) return -1;
        if (c == '"') return 0;
        u += (char)c;
        if (c == '\\') {
            int d = get();
            if (d < 0) return -1;
            u += (char)d;
            if (d != 'u') return 1;
            unsigned v = 0;
            for (int i = 0; i < 4; i++) {
                int h = get();
                if (h < 0) return -1;
                u += (char)h;
                v = v * 16 + (unsigned)(isdigit(h) ? h - '0' : (tolower(h) - 'a' + 10) & 15);
            }
            if (v >= 0xD800 && v <= 0xDBFF && peek() == '\\') {
                u += (char)get();
                int e = get();
                if (e < 0) return -1;
                u += (char)e;
                for (int i = 0; e == 'u' && i < 4; i++) {
                    int h = get();
                    if (h < 0) return -1;
                    u += (char)h;
                }
            }
        } else if (c >= 0xC0) {
            for (int more = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : 1; more > 0 && (peek() & 0xC0) == 0x80; more--) u += (char)get();
        }
        return 1;
    }
    // Lean: the rest of a string in a message, its opening quote read. Up to
    // cut_ bytes it stays whole; longer, its start and its end stay around a
    // note saying how much was left out (`drop`: nothing stays, "").
    bool lean_string(std::string& out, bool drop) {
        const size_t start = cut_ * 3 / 4, end = cut_ / 8;
        std::string head, ta, tb, u;   // the end: ta then tb, each whole characters
        size_t total = 0, keep = 0;
        bool longer = false;
        int r;
        while ((r = unit(u)) > 0) {
            total += u.size();
            if (longer) {
                tb += u;
                if (tb.size() >= end) {
                    ta.swap(tb);
                    tb.clear();
                }
                continue;
            }
            if (head.size() + u.size() <= start) keep = head.size() + u.size();
            head += u;
            if (head.size() > cut_) {
                longer = true;
                ta.assign(head, keep, std::string::npos);
                head.resize(keep);
            }
        }
        if (r < 0) return false;
        size_t left = total - head.size() - ta.size() - tb.size();
        if (!longer || (!left && !drop)) {
            out += '"';
            out += head;
            out += ta;
            out += tb;
            out += '"';
            return true;
        }
        mark_cut();
        if (drop) {
            out += "\"\"";
            return true;
        }
        out += '"';
        out += head;
        out += "\\n\\n[... " + std::to_string((left + 1023) / 1024) + " KB" + SessionStore::kLeftOut + "]\\n\\n";
        out += ta;
        out += tb;
        out += '"';
        return true;
    }
    // The rest of a list, up to and with its ']'.
    bool skip_list_rest() {
        int depth = 0, c;
        while ((c = get()) >= 0) {
            if (c == '"') {
                if (!skip_rest(nullptr, nullptr)) return false;
            } else if (c == '{' || c == '[') {
                depth++;
            } else if (c == '}' || c == ']') {
                if (depth == 0) return c == ']';
                depth--;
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
    Sink* sink_ = nullptr;
    bool log_ = false;
    size_t cut_ = 0;
    bool cut_any_ = false, redo_left_out_ = false;
    // The levels (in the stack) of the message, its parts list and the part
    // being read, -1 outside them, and where they start in the output.
    int msg_ = -1, parts_ = -1, part_ = -1;
    size_t msg_start_ = 0, part_start_ = 0;
    bool msg_cut_ = false;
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
    o.cwd = s.cwd;
    o.created = s.created;
    o.updated = s.updated;
    o.archived = s.archived;
    o.message_count = s.messages.size() + s.dropped;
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
        ie.s.cwd = e["cwd"].str();
        ie.s.created = e["created"].integer();
        ie.s.updated = e["updated"].integer();
        ie.s.archived = e["archived"].integer();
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
        if (!ie.s.cwd.empty() && ie.s.cwd != "/") e["cwd"] = ie.s.cwd;
        e["created"] = (double)ie.s.created;
        e["updated"] = (double)ie.s.updated;
        if (ie.s.archived) e["archived"] = (double)ie.s.archived;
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

namespace {

size_t approx_size(const Json& j) {
    if (j.is_string()) return j.str().size() + 64;
    size_t n = 64;
    if (j.is_array())
        for (const auto& e : j.elements()) n += approx_size(e);
    else if (j.is_object())
        for (const auto& kv : j.items()) n += kv.first.size() + 48 + approx_size(kv.second);
    return n;
}

// About the memory a message takes (its texts, and what holds them).
size_t approx_size(const MessageInfo& m) {
    size_t n = 512 + m.id.size() + m.model.size() + m.error.size();
    for (const auto& p : m.parts)
        n += 800 + p.id.size() + p.text.size() + p.signature.size() + p.call_id.size() + p.tool.size() + p.state.output.size() +
             p.state.error.size() + p.state.title.size() + p.path.size() + p.data.size() + approx_size(p.state.input) +
             approx_size(p.state.metadata);
    return n;
}

// Cuts a text to about n bytes (on a whole UTF-8 character) and says how much
// went; false when it was short enough.
bool shorten(std::string& s, size_t n) {
    if (s.size() <= n + 128) return false;
    size_t k = n;
    while (k > 0 && ((unsigned char)s[k] & 0xC0) == 0x80) k--;
    s = s.substr(0, k) + "\n\n[... " + std::to_string((s.size() - k + 1023) / 1024) + " KB" + SessionStore::kLeftOut + "]";
    return true;
}

Json shortened(const Json& j, size_t n) {
    if (j.is_string()) {
        std::string t = j.str();
        return shorten(t, n) ? Json(t) : j;
    }
    if (j.is_array()) {
        Json a = Json::array();
        for (size_t i = 0; i < j.elements().size() && i < 8; i++) a.push_back(shortened(j.elements()[i], n));
        return a;
    }
    if (j.is_object()) {
        Json o = Json::object();
        for (const auto& kv : j.items()) o[kv.first] = shortened(kv.second, n);
        return o;
    }
    return j;
}

// A message squeezed to its gist (lean, once the messages pass the budget):
// its texts and the tools' output and input cut short, the tools' details
// left out but their pictures (blob names) kept.
void squeeze(MessageInfo& m) {
    for (auto& p : m.parts) {
        shorten(p.text, 400);
        if (p.type == "tool") {
            shorten(p.state.output, 400);
            shorten(p.state.error, 400);
            if (!p.state.input.is_null()) p.state.input = shortened(p.state.input, 200);
            const Json& md = p.state.metadata;
            Json att = md.is_object() && md["attachments"].is_array() ? md["attachments"] : Json();
            p.state.metadata = Json();
            if (!att.is_null()) p.state.metadata["attachments"] = att;
        }
        if (p.data.size() > 4096) p.data.clear();
    }
    shorten(m.error, 400);
    m.cut = true;
}

// Builds a session's messages from Slim, one part and one message at a
// time. Lean, it keeps them within the budget by squeezing the oldest.
struct MessageSink : Slim::Sink {
    const SessionStore::Lean* lean = nullptr;
    std::string* err = nullptr;
    std::vector<MessageInfo>* into = nullptr;   // the session's messages
    bool to_line = false;                       // a log line's message goes to `line`
    MessageInfo line;
    bool have_line = false;
    std::vector<Part> parts;
    size_t bytes = 0, squeezed = 0;   // messages before `squeezed` were squeezed
    bool any_squeezed = false;
    std::set<std::string> dropped;    // the ids of those left out
    const std::set<std::string>* only = nullptr;   // the messages wanted, when it isn't all of them
    std::vector<std::string>* order = nullptr;     // only the messages' ids are wanted

    bool part(const std::string& text) override {
        Json j;
        if (!Json::parse(text, j, err, false)) return false;
        parts.push_back(Part::from_json(j));
        return true;
    }
    bool message(const std::string& text, bool cut) override {
        Json j;
        if (!Json::parse(text, j, err, false)) return false;
        MessageInfo m = MessageInfo::from_json(j);
        j = Json();
        for (auto& p : parts) m.parts.push_back(std::move(p));
        parts.clear();
        // A thought cut short no longer matches its signature: it isn't sent back.
        if (cut) {
            m.cut = true;
            for (auto& p : m.parts) p.signature.clear();
        }
        if (to_line) {
            line = std::move(m);
            have_line = true;
            return true;
        }
        add(std::move(m));
        return true;
    }
    void add(MessageInfo m) {
        if (order) return order->push_back(m.id);
        if (only && !only->count(m.id)) return;
        bytes += approx_size(m);
        into->push_back(std::move(m));
        fit();
    }
    // A log line's message: in place of the one with its id, or at the end.
    void put(MessageInfo m) {
        if (dropped.count(m.id)) return;
        if (order && std::find(order->begin(), order->end(), m.id) != order->end()) return;
        for (size_t i = 0; i < into->size(); i++) {
            MessageInfo& old = (*into)[i];
            if (old.id != m.id) continue;
            bytes -= std::min(bytes, approx_size(old));
            if (lean && i < squeezed) {   // behind those already squeezed: squeezed too
                squeeze(m);
                any_squeezed = true;
            }
            bytes += approx_size(m);
            old = std::move(m);
            fit();
            return;
        }
        add(std::move(m));
    }
    void remove(const std::string& id) {
        if (dropped.erase(id)) return;
        if (order) order->erase(std::remove(order->begin(), order->end(), id), order->end());
        for (size_t i = 0; i < into->size(); i++) {
            if ((*into)[i].id != id) continue;
            bytes -= std::min(bytes, approx_size((*into)[i]));
            into->erase(into->begin() + (long)i);
            if (i < squeezed) squeezed--;
            return;
        }
    }
    void fit() {
        if (!lean || !lean->budget || bytes <= lean->budget) return;
        while (bytes > lean->budget / 4 * 3 && squeezed < into->size()) {
            MessageInfo& m = (*into)[squeezed++];
            size_t before = approx_size(m);
            squeeze(m);
            for (auto& p : m.parts) p.signature.clear();
            bytes -= std::min(bytes, before - std::min(before, approx_size(m)));
            any_squeezed = true;
        }
        if (bytes <= lean->budget) return;
        // Squeezed, still too many: the oldest are left out, up to one of
        // the user's (where the model's history may start), the last one's
        // turn kept.
        size_t n = 0, last_user = 0;
        for (size_t i = 0; i < into->size(); i++)
            if ((*into)[i].role == "user") last_user = i;
        size_t gone = 0;
        while (n < last_user && bytes - std::min(bytes, gone) > lean->budget / 4 * 3) gone += approx_size((*into)[n++]);
        while (n < last_user && (*into)[n].role != "user") gone += approx_size((*into)[n++]);
        leave_out(0, n, gone);
        if (bytes <= lean->budget) return;
        // The last turn alone is too long: its oldest messages after the
        // user's go, the newest few stay.
        last_user -= std::min(last_user, n);
        size_t first = last_user + 1;
        for (n = first, gone = 0; n + 4 < into->size() && bytes - std::min(bytes, gone) > lean->budget / 4 * 3; n++)
            gone += approx_size((*into)[n]);
        leave_out(first, n, gone);
    }
    void leave_out(size_t from, size_t to, size_t size) {
        if (to <= from) return;
        for (size_t i = from; i < to; i++) dropped.insert((*into)[i].id);
        into->erase(into->begin() + (long)from, into->begin() + (long)to);
        bytes -= std::min(bytes, size);
        if (squeezed > from) squeezed -= std::min(squeezed - from, to - from);
    }
    void drop_line() {
        parts.clear();
        have_line = false;
        line = MessageInfo();
    }
};

}  // namespace

size_t SessionStore::memory(const std::vector<MessageInfo>& msgs) {
    size_t n = 0;
    for (const auto& m : msgs) n += approx_size(m);
    return n;
}

size_t SessionStore::make_room(std::vector<MessageInfo>& msgs, size_t want, bool saved, size_t* squeezed, std::vector<std::string>* gone) {
    size_t last_user = 0, went = 0, end = msgs.size();
    for (size_t i = 0; i < msgs.size(); i++)
        if (msgs[i].role == "user") last_user = i;
    // The answer being written stays as it is.
    if (end && msgs[end - 1].role != "user" && !msgs[end - 1].completed) end--;
    auto shrink = [&](size_t from, size_t to) {
        for (size_t i = from; i < to && went < want; i++) {
            MessageInfo& m = msgs[i];
            size_t before = approx_size(m);
            squeeze(m);
            for (auto& p : m.parts) p.signature.clear();
            size_t after = approx_size(m);
            if (after >= before) continue;   // squeezed already
            went += before - after;
            if (squeezed) ++*squeezed;
        }
    };
    auto drop = [&](size_t from, size_t to) {   // [from, to) left out
        for (size_t i = from; i < to; i++) {
            went += approx_size(msgs[i]);
            if (gone) gone->push_back(msgs[i].id);
        }
        msgs.erase(msgs.begin() + (long)from, msgs.begin() + (long)to);
        end -= to - from;
    };
    shrink(0, last_user);
    if (went < want && last_user > 0) {
        size_t n = 0, room = 0;
        while (n < last_user && went + room < want) room += approx_size(msgs[n++]);
        while (n < last_user && msgs[n].role != "user") n++;
        drop(0, n);
        last_user -= n;
    }
    if (went >= want || !saved) return went;
    constexpr size_t kKeep = 4;   // the last turn's newest messages
    if (end > last_user + 1 + kKeep) {
        shrink(last_user + 1, end - kKeep);
        size_t n = last_user + 1, room = 0;
        while (n < end - kKeep && went + room < want) room += approx_size(msgs[n++]);
        if (n > last_user + 1) drop(last_user + 1, n);
    }
    if (went < want) shrink(last_user + 1, end);
    if (went < want && last_user < msgs.size()) {   // what the user sent: a long paste
        MessageInfo& u = msgs[last_user];
        size_t before = approx_size(u);
        bool cut = false;
        for (auto& p : u.parts) cut = shorten(p.text, 4096) || cut;
        if (cut) {
            u.cut = true;
            went += before - std::min(before, approx_size(u));
        }
    }
    return went;
}

// The messages are read one at a time (Slim with a MessageSink), then the
// log is replayed over the file a line at a time: "s" lines replace
// everything but the messages (and the redo list, when they leave it out),
// "m" lines replace a message by id or add it at the end, "d" lines remove
// one. Lines from another generation, and a last line cut short, are skipped.
bool SessionStore::mentions(const std::string& id, const std::vector<std::string>& words) const {
    std::vector<bool> seen(words.size());
    size_t left = words.size(), keep = 0;
    for (const auto& w : words) keep = std::max(keep, w.size());
    for (const char* ext : {".json", ".log"}) {
        FILE* f = left ? fopen(vfs::real(dir_ + "/" + id + ext).c_str(), "rb") : nullptr;
        if (!f) continue;
        std::string buf, piece(64 * 1024, '\0');
        for (size_t n; left && (n = fread(&piece[0], 1, piece.size(), f)) > 0;) {
            // The end of the piece before: a word may lie across two.
            if (buf.size() > keep) buf.erase(0, buf.size() - keep);
            for (size_t i = 0; i < n; i++) buf += (char)(piece[i] >= 'A' && piece[i] <= 'Z' ? piece[i] + 32 : piece[i]);
            for (size_t i = 0; i < words.size(); i++)
                if (!seen[i] && buf.find(words[i]) != std::string::npos) { seen[i] = true; left--; }
        }
        fclose(f);
    }
    return left == 0;
}

bool SessionStore::load(const std::string& id, SessionInfo& out, std::string* err, const Lean* lean) const {
    return read(id, out, err, lean, nullptr);
}

bool SessionStore::load_messages(const std::string& id, const std::set<std::string>& ids, std::vector<MessageInfo>& out, std::string* err) const {
    // Lean without cutting anything: only the redo list stays in the file.
    Lean whole{(size_t)1 << 40, 0};
    SessionInfo s;
    if (!read(id, s, err, &whole, &ids)) return false;
    out = std::move(s.messages);
    return true;
}

bool SessionStore::message_ids(const std::string& id, std::vector<std::string>& out, std::string* err) const {
    Lean little{256, 0};
    SessionInfo s;
    out.clear();
    return read(id, s, err, &little, nullptr, &out);
}

bool SessionStore::start_log(const std::string& id, uint64_t gen, std::string* err) const {
    std::string path = vfs::real(dir_ + "/" + id + ".json"), tmp = path + ".tmp";
    FILE* in = fopen(path.c_str(), "rb");
    FILE* to = in ? fopen(tmp.c_str(), "wb") : nullptr;
    bool ok = to != nullptr;
    if (ok) {
        int c = fgetc(in);
        while (c == ' ' || c == '\n' || c == '\r' || c == '\t') c = fgetc(in);
        ok = c == '{' && fprintf(to, "{\"logGen\":%llu,", (unsigned long long)gen) > 0;
        std::string buf(16384, '\0');
        for (size_t n; ok && (n = fread(&buf[0], 1, buf.size(), in)) > 0;) ok = fwrite(buf.data(), 1, n, to) == n;
        ok = ok && !ferror(in);
        ok = fclose(to) == 0 && ok;
    }
    if (in) fclose(in);
    std::string log = dir_ + "/" + id + ".log";
    if (ok && vfs::exists(log)) vfs::remove_file(log);   // of an older file: nothing reads it
    if (ok) ok = vfs::rename_real(tmp, path) == 0;
    if (!ok) {
        if (err) *err = "can't write " + id + ".json: " + vfs::errno_string();
        if (to && vfs::exists(dir_ + "/" + id + ".json")) remove(tmp.c_str());
        return false;
    }
    vfs::Stat st = vfs::stat(dir_ + "/" + id + ".json");
    std::lock_guard<std::mutex> lk(idx_mu_);
    load_index();
    auto it = index_.find(id);
    if (it != index_.end()) {
        it->second.size = st.size;
        it->second.mtime = st.mtime;
        index_dirty_ = true;
    }
    return true;
}

bool SessionStore::copy_files(const std::string& from, const std::string& to, std::string* err) const {
    std::string a = dir_ + "/" + from, b = dir_ + "/" + to;
    if (vfs::exists(a + ".log") && !vfs::copy_file(a + ".log", b + ".log", err)) return false;
    if (vfs::copy_file(a + ".json", b + ".json", err)) return true;
    vfs::remove_file(b + ".log");
    return false;
}

bool SessionStore::read(const std::string& id, SessionInfo& out, std::string* err, const Lean* lean, const std::set<std::string>* only,
                        std::vector<std::string>* order) const {
    FILE* f = fopen(vfs::real(dir_ + "/" + id + ".json").c_str(), "rb");
    if (!f) {
        if (err) *err = vfs::errno_string();
        return false;
    }
    std::vector<MessageInfo> msgs;
    MessageSink sink;
    sink.lean = lean && lean->cut ? lean : nullptr;
    sink.err = err;
    sink.into = &msgs;
    sink.only = only;
    sink.order = order;
    std::string text;
    int moved = 0;
    Slim slim(f, Slim::kMove, this, id);
    slim.set_sink(&sink, false);
    if (sink.lean) slim.set_lean(lean->cut);
    bool ok = slim.run(text, moved);
    fclose(f);
    Json j;
    if (!ok) {
        if (err && err->empty()) *err = "the file is cut short or isn't JSON";
        return false;
    }
    if (!Json::parse(text, j, err, false)) return false;
    text = std::string();
    out = SessionInfo::from_json(j);
    j = Json();
    out.messages = std::move(msgs);
    bool cut = slim.cut_any(), redo_left_out = slim.redo_left_out();
    sink.into = &out.messages;
    FILE* lf = out.log_gen ? fopen(vfs::real(dir_ + "/" + id + ".log").c_str(), "rb") : nullptr;
    if (lf) {
        Slim ls(lf, Slim::kMove, this, id);
        ls.set_sink(&sink, true);
        if (sink.lean) ls.set_lean(lean->cut);
        sink.to_line = true;
        for (;;) {
            std::string line;
            int r = ls.run_one(line, moved);
            if (r == 0) break;
            if (r < 0 || !ls.line_ends()) {   // a broken line, or the last one cut short by a crash
                sink.drop_line();
                if (ls.at_end()) break;
                ls.skip_line();
                continue;
            }
            Json lj;
            bool parsed = Json::parse(line, lj, nullptr, false);
            if (!parsed || (uint64_t)lj["g"].integer() != out.log_gen) {
                sink.drop_line();
                continue;
            }
            if (lj.has("s")) {
                std::vector<MessageInfo> keep = std::move(out.messages);
                std::vector<RedoEntry> redo = std::move(out.redo);
                uint64_t gen = out.log_gen;
                out = SessionInfo::from_json(lj["s"]);
                out.messages = std::move(keep);
                if (!lj["s"].has("redo")) out.redo = std::move(redo);
                out.log_gen = gen;
            } else if (lj.has("m") && sink.have_line) {
                if (!sink.line.id.empty()) sink.put(std::move(sink.line));
            } else if (lj["d"].is_string()) {
                sink.remove(lj["d"].str());
            }
            sink.drop_line();
        }
        fclose(lf);
        cut = cut || ls.cut_any();
        redo_left_out = redo_left_out || ls.redo_left_out();
    }
    out.blobs_moved = moved > 0;
    out.redo_left_out = redo_left_out;
    out.dropped = sink.dropped.size();
    out.lean = cut || redo_left_out || sink.any_squeezed;
    if (out.id.empty()) return false;
    out.id = id;   // a copy's files (copy_files) name the session they were copied from
    return true;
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
                std::lock_guard<std::mutex> sg(snap_mu_);
                snap_ = out;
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
        s.cwd = j["cwd"].str();
        s.created = j["time"]["created"].integer();
        s.updated = j["time"]["updated"].integer();
        s.archived = j["time"]["archived"].integer();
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
    std::lock_guard<std::mutex> sg(snap_mu_);
    snap_ = out;
    return out;
}

std::vector<SessionSummary> SessionStore::cached(bool* fresh) const {
    if (fresh) *fresh = false;
    std::vector<SessionSummary> out;
    // A list() reading the folder holds idx_mu_ the whole time: its last
    // answer does meanwhile.
    std::unique_lock<std::mutex> lk(idx_mu_, std::try_to_lock);
    if (!lk.owns_lock()) {
        std::lock_guard<std::mutex> sg(snap_mu_);
        return snap_;
    }
    load_index();   // one small file, read once
    if (fresh) *fresh = scanned_ms_ && now_ms() - scanned_ms_ < kRescanMs;
    out.reserve(index_.size());
    for (const auto& kv : index_) out.push_back(kv.second.s);
    std::sort(out.begin(), out.end(), [](const SessionSummary& a, const SessionSummary& b) { return a.updated > b.updated; });
    return out;
}

int SessionStore::local_day(int64_t ms) {
    time_t t = (time_t)(ms / 1000);
    struct tm l;
    localtime_r(&t, &l);
    // Days from the civil date, so a clock change adds or drops none.
    int y = l.tm_year + 1900 - (l.tm_mon < 2), m = (l.tm_mon + 10) % 12;
    int era = y / 400, yoe = y - era * 400, doy = (153 * m + 2) / 5 + l.tm_mday - 1;
    return era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
}

SessionStore::Stats SessionStore::stats(int64_t from) const {
    const std::string cache = dir_ + "/sessions.stats";
    Json old, now = Json::object();
    std::string text;
    if (vfs::read_file(cache, text, 16u << 20) && (!Json::parse(text, old, nullptr, false) || old["v"].integer() != 1)) old = Json();
    text.clear();
    bool changed = false;
    Stats out;
    const int first = local_day(from);
    for (const auto& sum : list()) {
        if (sum.updated < from) continue;
        vfs::Stat f = vfs::stat(dir_ + "/" + sum.id + ".json"), g = vfs::stat(dir_ + "/" + sum.id + ".log");
        std::string key = std::to_string(f.size) + "," + std::to_string(f.mtime) + "," + std::to_string(g.size) + "," + std::to_string(g.mtime);
        Json e = old["sessions"][sum.id];
        if (e["key"].str() != key) {
            // The messages' figures only: their texts are cut short.
            SessionInfo s;
            Lean little{256, 0};
            if (!load(sum.id, s, nullptr, &little)) continue;
            std::map<int, std::array<double, 3>> days;   // answers, tokens, cost
            for (const auto& m : s.messages) {
                // What a fork copied counts for the chat it came from.
                if (m.role != "assistant" || m.created < s.created) continue;
                auto& d = days[local_day(m.created)];
                d[0]++;
                d[1] += (double)(m.tokens.input + m.tokens.output);
                d[2] += m.cost;
            }
            e = Json::object();
            e["key"] = key;
            Json dj = Json::object();
            for (const auto& d : days) {
                Json a = Json::array();
                for (double v : d.second) a.push_back(v);
                dj[std::to_string(d.first)] = a;
            }
            e["days"] = dj;
            changed = true;
        }
        bool any = false;
        for (const auto& d : e["days"].items()) {
            int day = atoi(d.first.c_str());
            if (day < first || d.second.size() < 3) continue;
            out.days[day] += (int)d.second[(size_t)0].integer();
            out.tokens += d.second[(size_t)1].integer();
            out.cost += d.second[(size_t)2].number();
            any = true;
        }
        if (any && sum.parent_id.empty()) out.sessions++;
        now[sum.id] = e;
    }
    int run = 0, prev = 0;
    for (const auto& d : out.days) {
        run = run && d.first == prev + 1 ? run + 1 : 1;
        prev = d.first;
        out.streak = std::max(out.streak, run);
    }
    out.active_days = (int)out.days.size();
    if (changed) {
        Json j = Json::object();
        j["v"] = 1;
        j["sessions"] = now;
        vfs::write_file_atomic(cache, j.dump());
    }
    return out;
}

}  // namespace oc
