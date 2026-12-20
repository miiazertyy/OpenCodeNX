// ovl_disk.cpp: OpenCodeNX's sessions from the SD card (see ovl_disk.hpp).
#include "ovl_disk.hpp"

#include <sys/stat.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <vector>

namespace ovl {
namespace {

using oc::Json;

// How much of a string is kept, by its key: a text part's text is what the
// overlay shows (its last 1500 bytes), an error a line or two, and anything
// else (ids, roles, titles, statuses) is short; the rest of a long one, a
// tool's output or an image, isn't needed.
size_t keep_for(const std::string& key) {
    if (key == "text") return 2000;
    if (key == "error") return 400;
    return 160;
}

// UTF-8 for a code point.
void put_utf8(std::string& s, uint32_t c) {
    if (c < 0x80) {
        s += (char)c;
    } else if (c < 0x800) {
        s += (char)(0xC0 | (c >> 6));
        s += (char)(0x80 | (c & 0x3F));
    } else if (c < 0x10000) {
        s += (char)(0xE0 | (c >> 12));
        s += (char)(0x80 | ((c >> 6) & 0x3F));
        s += (char)(0x80 | (c & 0x3F));
    } else {
        s += (char)(0xF0 | (c >> 18));
        s += (char)(0x80 | ((c >> 12) & 0x3F));
        s += (char)(0x80 | ((c >> 6) & 0x3F));
        s += (char)(0x80 | (c & 0x3F));
    }
}

// JSON a piece at a time, as events: containers opening and closing, keys,
// strings (decoded, and cut to the end the key allows) and other values
// (numbers, true, false, null, as written). It keeps nothing of its own
// but the string it's in.
class Scanner {
public:
    struct Sink {
        virtual void open(char c) = 0;    // '{' or '['
        virtual void close(char c) = 0;   // '}' or ']'
        virtual void key(const std::string& k) = 0;
        virtual void string(const std::string& s, bool cut) = 0;
        virtual void literal(const std::string& v) = 0;
        virtual ~Sink() = default;
    };
    explicit Scanner(Sink& sink) : sink_(sink) {}

    void feed(const char* p, size_t n) {
        for (size_t i = 0; i < n; i++) step(p[i]);
    }
    void end() {
        if (state_ == Literal) finish_literal();
    }

private:
    enum State { Normal, String, Escape, Hex, Literal };

    void step(char c) {
        switch (state_) {
            case String:
                if (c == '"') finish_string();
                else if (c == '\\') state_ = Escape;
                else add((unsigned char)c);
                return;
            case Escape:
                state_ = String;
                switch (c) {
                    case 'n': add('\n'); break;
                    case 't': add('\t'); break;
                    case 'r': add('\r'); break;
                    case 'b': add('\b'); break;
                    case 'f': add('\f'); break;
                    case 'u': state_ = Hex; hex_ = 0; hex_n_ = 0; break;
                    default: add((unsigned char)c);   // " \ /
                }
                return;
            case Hex: {
                int v = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : 0;
                hex_ = hex_ * 16 + (uint32_t)v;
                if (++hex_n_ < 4) return;
                state_ = String;
                if (hex_ >= 0xD800 && hex_ < 0xDC00) {
                    high_ = hex_;   // the first half of a pair: the second comes as \uDC00..
                } else if (hex_ >= 0xDC00 && hex_ < 0xE000 && high_) {
                    put(0x10000 + ((high_ - 0xD800) << 10) + (hex_ - 0xDC00));
                    high_ = 0;
                } else {
                    put(hex_);
                    high_ = 0;
                }
                return;
            }
            case Literal:
                if (c == ',' || c == '}' || c == ']' || c == ' ' || c == '\n' || c == '\r' || c == '\t' || c == ':') {
                    finish_literal();
                    step(c);
                } else if (lit_.size() < 64) {
                    lit_ += c;
                }
                return;
            case Normal:
                break;
        }
        switch (c) {
            case '{':
            case '[':
                stack_.push_back(c);
                expect_key_ = c == '{';
                sink_.open(c);
                break;
            case '}':
            case ']':
                if (!stack_.empty()) stack_.pop_back();
                expect_key_ = false;
                sink_.close(c);
                break;
            case ',':
                expect_key_ = !stack_.empty() && stack_.back() == '{';
                break;
            case ':':
                break;
            case '"':
                state_ = String;
                str_.clear();
                cut_ = false;
                is_key_ = expect_key_;
                keep_ = is_key_ ? 256 : keep_for(last_key_);
                break;
            case ' ': case '\n': case '\r': case '\t':
                break;
            default:
                state_ = Literal;
                lit_.assign(1, c);
        }
    }
    void put(uint32_t cp) {
        std::string u;
        put_utf8(u, cp);
        for (char ch : u) add((unsigned char)ch);
    }
    // A byte of the string: the end of a long one is kept, cut at the start
    // of a character.
    void add(unsigned char c) {
        str_ += (char)c;
        if (str_.size() > 2 * keep_ + 8) {
            size_t from = str_.size() - keep_;
            while (from < str_.size() && ((unsigned char)str_[from] & 0xC0) == 0x80) from++;
            str_.erase(0, from);
            cut_ = true;
        }
    }
    void finish_string() {
        state_ = Normal;
        if (str_.size() > keep_) {
            size_t from = str_.size() - keep_;
            while (from < str_.size() && ((unsigned char)str_[from] & 0xC0) == 0x80) from++;
            str_.erase(0, from);
            cut_ = true;
        }
        if (is_key_) {
            last_key_ = str_;
            expect_key_ = false;
            sink_.key(str_);
        } else {
            sink_.string(str_, cut_);
        }
    }
    void finish_literal() {
        state_ = Normal;
        sink_.literal(lit_);
    }

    Sink& sink_;
    State state_ = Normal;
    std::vector<char> stack_;
    bool expect_key_ = false, is_key_ = false, cut_ = false;
    std::string str_, lit_, last_key_;
    size_t keep_ = 160;
    uint32_t hex_ = 0, high_ = 0;
    int hex_n_ = 0;
};

// A sink that knows how deep it is and the last key at each depth: k[d]
// is the key of what's being read at depth d (1: the top object's keys).
struct Tracked : Scanner::Sink {
    int depth = 0;
    std::vector<std::string> k = std::vector<std::string>(2);
    void down() {
        depth++;
        if ((int)k.size() <= depth) k.resize(depth + 1);
        k[depth].clear();
    }
    void key(const std::string& key) override { k[depth] = key; }
    const std::string& at(int d) const {
        static const std::string none;
        return d >= 0 && d < (int)k.size() ? k[d] : none;
    }
};

// What the overlay shows of a message, and nothing more: its text (the
// end of it), its last few tools' titles and how they went, its error.
// A tool's input, output and metadata are never kept.
struct Msg {
    std::string id, role, text, error;
    std::string thinking;          // its reasoning parts, the end of them
    int64_t thought_ms = 0;        // how long they took (the ones that ended)
    bool thinking_open = false;    // its last part is reasoning that hasn't ended
    bool synthetic = false, done = false;
    std::deque<std::pair<std::string, std::string>> tools;   // title, status
};
constexpr size_t kMsgText = 3000;   // the end of a message's text kept
constexpr size_t kMsgThinking = 1200;   // the end of its thinking kept
constexpr size_t kMsgTools = 12;    // its last tools kept

// The end of s, at most n bytes, at the start of a character.
void keep_end(std::string& s, size_t n) {
    if (s.size() <= n) return;
    size_t from = s.size() - n;
    while (from < s.size() && ((unsigned char)s[from] & 0xC0) == 0x80) from++;
    s.erase(0, from);
}

// A message read from its events: b is the depth of its object. Its keys
// are at b, its time's at b + 1, each part's at b + 2 and a tool part's
// state's at b + 3.
struct MsgReader {
    int b = 0;
    Msg m;
    bool in_part = false, p_syn = false;
    std::string p_type, p_text, p_tool, p_title, p_status;
    int64_t p_start = 0, p_end = 0;
    void start(int base) {
        m = Msg();
        b = base;
        in_part = false;
    }
    void open(const Tracked& t, char c) {
        if (t.depth == b + 2 && c == '{' && t.at(b) == "parts") {
            in_part = true;
            p_syn = false;
            p_type.clear(), p_text.clear(), p_tool.clear(), p_title.clear(), p_status.clear();
            p_start = p_end = 0;
        }
    }
    void close(const Tracked& t) {
        if (t.depth != b + 2 || !in_part) return;
        in_part = false;
        if (p_syn) return;
        m.thinking_open = false;
        if (p_type == "reasoning" && !p_text.empty()) {
            if (!m.thinking.empty()) m.thinking += "\n\n";
            m.thinking += p_text;
            keep_end(m.thinking, kMsgThinking);
            if (p_start && p_end > p_start) m.thought_ms += p_end - p_start;
            m.thinking_open = !p_end;
        } else if (p_type == "text" && !p_text.empty()) {
            if (!m.text.empty()) m.text += "\n\n";
            m.text += p_text;
            keep_end(m.text, kMsgText);
        } else if (p_type == "tool") {
            m.tools.emplace_back(p_title.empty() ? p_tool : p_title, p_status);
            if (m.tools.size() > kMsgTools) m.tools.pop_front();
        }
    }
    void str(const Tracked& t, const std::string& s) {
        int d = t.depth;
        const std::string& key = t.at(d);
        if (d == b) {
            if (key == "id") m.id = s;
            else if (key == "role") m.role = s;
            else if (key == "error") m.error = s;
        } else if (t.at(b) == "error" && key == "message") {
            m.error = s;   // {name, data: {message}}
        } else if (in_part && d == b + 2) {
            if (key == "type") p_type = s;
            else if (key == "text") p_text = s;
            else if (key == "tool") p_tool = s;
        } else if (in_part && d == b + 3 && t.at(b + 2) == "state") {
            if (key == "status") p_status = s;
            else if (key == "title") p_title = s;
        }
    }
    void lit(const Tracked& t, const std::string& v) {
        int d = t.depth;
        if (d == b && t.at(b) == "synthetic") m.synthetic = v == "true";
        else if (d == b + 1 && t.at(b) == "time" && t.at(d) == "completed") m.done = !v.empty() && v != "null" && v != "0";
        else if (in_part && d == b + 2 && t.at(d) == "synthetic") p_syn = v == "true";
        else if (in_part && d == b + 3 && t.at(b + 2) == "time") {   // a part's own time (a tool's is in its state)
            if (t.at(d) == "start") p_start = atoll(v.c_str());
            else if (t.at(d) == "end") p_end = atoll(v.c_str());
        }
    }
};

uint64_t hash_id(const std::string& s) {
    uint64_t h = 1469598103934665603ull;
    for (unsigned char c : s) h = (h ^ c) * 1099511628211ull;
    return h;
}

// The messages of a session, the last few kept: in order, and every id
// seen (8 bytes each), so a change from the log to an older message is
// told from a new one.
struct Messages {
    size_t keep;
    std::deque<Msg> last;
    std::vector<uint64_t> seen;
    bool sorted = false;
    void add(Msg&& m) {
        if (m.id.empty()) return;
        for (auto& x : last)
            if (x.id == m.id) { x = std::move(m); return; }
        uint64_t h = hash_id(m.id);
        if (sorted) {
            auto it = std::lower_bound(seen.begin(), seen.end(), h);
            if (it != seen.end() && *it == h) return;   // an older message than these
            seen.insert(it, h);
        } else {
            seen.push_back(h);   // <id>.json: each once
        }
        last.push_back(std::move(m));
        while (last.size() > keep) last.pop_front();
    }
    void file_read() {
        std::sort(seen.begin(), seen.end());
        sorted = true;
    }
};

// <id>.json: its title and logGen, and each message (at depth 3).
struct SessionSink : Tracked {
    Messages& msgs;
    std::string title, log_gen;
    bool reading = false;
    MsgReader r;
    explicit SessionSink(Messages& m) : msgs(m) {}
    void open(char c) override {
        down();
        if (reading) r.open(*this, c);
        else if (depth == 3 && c == '{' && at(1) == "messages") {
            reading = true;
            r.start(3);
        }
    }
    void close(char) override {
        if (reading) {
            if (depth == 3) {
                reading = false;
                msgs.add(std::move(r.m));
            } else {
                r.close(*this);
            }
        }
        depth--;
    }
    void string(const std::string& s, bool) override {
        if (reading) r.str(*this, s);
        else if (depth == 1 && at(1) == "title") title = s;
    }
    void literal(const std::string& v) override {
        if (reading) r.lit(*this, v);
        else if (depth == 1 && at(1) == "logGen") log_gen = v;
    }
};

// <id>.log: lines of {"g": gen, "m": message} or {"g": gen, "s": session},
// each applied when it's done and of the file's generation.
struct LogSink : Tracked {
    Messages& msgs;
    std::string want_gen, gen, title, line_title;
    bool have_title = false, have_m = false, reading = false;
    MsgReader r;
    LogSink(Messages& m, std::string g) : msgs(m), want_gen(std::move(g)) {}
    void open(char c) override {
        down();
        if (depth == 1) {
            gen.clear();
            have_m = have_title = reading = false;
        } else if (reading) {
            r.open(*this, c);
        } else if (depth == 2 && c == '{' && at(1) == "m") {
            reading = true;
            r.start(2);
        }
    }
    void close(char) override {
        if (reading) {
            if (depth == 2) {
                reading = false;
                have_m = true;
            } else {
                r.close(*this);
            }
        } else if (depth == 1 && !gen.empty() && strtod(gen.c_str(), nullptr) == strtod(want_gen.c_str(), nullptr)) {
            if (have_m) msgs.add(std::move(r.m));
            if (have_title) title = line_title;
        }
        depth--;
    }
    void string(const std::string& s, bool) override {
        if (reading) r.str(*this, s);
        else if (depth == 2 && at(1) == "s" && at(2) == "title") {
            line_title = s;
            have_title = true;
        }
    }
    void literal(const std::string& v) override {
        if (reading) r.lit(*this, v);
        else if (depth == 1 && at(1) == "g") gen = v;
    }
};

// sessions.index: {"v": 1, "sessions": {id: {id, title, parentID, updated,
// messages, ...}}}, the newest few kept.
struct IndexSink : Tracked {
    struct E {
        std::string id, title;
        int64_t updated = 0, messages = 0;
        bool child = false;
    };
    size_t limit;
    std::vector<E> list;
    E cur;
    bool any = false;
    explicit IndexSink(size_t n) : limit(n) {}
    void trim(size_t n) {
        if (list.size() <= n) return;
        std::partial_sort(list.begin(), list.begin() + n, list.end(), [](const E& a, const E& b) { return a.updated > b.updated; });
        list.resize(n);
    }
    void open(char c) override {
        down();
        if (depth == 2 && at(1) == "sessions") any = true;
        if (depth == 3 && c == '{' && at(1) == "sessions") cur = E();
    }
    void close(char) override {
        if (depth == 3 && at(1) == "sessions" && !cur.child && !cur.id.empty()) {
            list.push_back(std::move(cur));
            if (list.size() > 2 * limit + 16) trim(limit);
        }
        depth--;
    }
    void string(const std::string& s, bool) override {
        if (depth != 3 || at(1) != "sessions") return;
        const std::string& key = at(3);
        if (key == "id") cur.id = s;
        else if (key == "title") cur.title = s;
        else if (key == "parentID") cur.child = !s.empty();
    }
    void literal(const std::string& v) override {
        if (depth != 3 || at(1) != "sessions") return;
        if (at(3) == "updated") cur.updated = (int64_t)strtod(v.c_str(), nullptr);
        else if (at(3) == "messages") cur.messages = (int64_t)strtod(v.c_str(), nullptr);
    }
};

// A file through the scanner, 16 KB at a time.
bool scan_file(const std::string& path, Scanner& sc) {
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) return false;
    static char buf[16 * 1024];   // one reader at a time (the disk thread)
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) sc.feed(buf, n);
    sc.end();
    fclose(f);
    return true;
}

bool safe_id(const std::string& id) {
    if (id.empty() || id.size() > 100) return false;
    for (char c : id)
        if (!(isalnum((unsigned char)c) || c == '_' || c == '-')) return false;
    return true;
}

// The last n bytes of s, at the start of a character, after "…".
std::string tail(const std::string& s, size_t n) {
    if (s.size() <= n) return s;
    std::string t = s;
    keep_end(t, n);
    return "\xE2\x80\xA6" + t;
}

}  // namespace

Json disk_sessions(const std::string& dir, size_t limit, std::string* err) {
    Json out = Json::array();
    IndexSink is(limit);
    Scanner sc(is);
    if (!scan_file(dir + "/sessions.index", sc)) {
        if (err) *err = "no sessions on the SD card yet";
        return out;
    }
    if (!is.any) {
        if (err) *err = "the list of sessions on the SD card can't be read";
        return out;
    }
    is.trim(limit);
    std::sort(is.list.begin(), is.list.end(), [](const IndexSink::E& a, const IndexSink::E& b) { return a.updated > b.updated; });
    for (const auto& e : is.list) {
        Json s = Json::object();
        s["id"] = e.id;
        s["title"] = e.title;
        s["messages"] = (double)e.messages;
        s["time"] = Json::object();
        s["time"]["updated"] = (double)e.updated;
        out.push_back(s);
    }
    if (err) err->clear();
    return out;
}

Json disk_brief(const std::string& dir, const std::string& id, size_t limit, std::string* title, std::string* err) {
    if (!safe_id(id)) {
        if (err) *err = "no such session";
        return Json();
    }
    // A few more than asked: the hidden ones (OpenCodeNX's own) are left out.
    Messages msgs{limit + 8, {}, {}, false};
    SessionSink ss(msgs);
    Scanner sc(ss);
    if (!scan_file(dir + "/" + id + ".json", sc)) {
        if (err) *err = "that session isn't on the SD card";
        return Json();
    }
    msgs.file_read();
    std::string t = ss.title;
    if (strtod(ss.log_gen.c_str(), nullptr) != 0) {
        LogSink ls(msgs, ss.log_gen);
        Scanner lsc(ls);
        if (scan_file(dir + "/" + id + ".log", lsc) && !ls.title.empty()) t = ls.title;
    }
    if (title) *title = t;
    std::vector<const Msg*> shown;
    for (const auto& m : msgs.last)
        if (!m.synthetic) shown.push_back(&m);
    size_t from = shown.size() > limit ? shown.size() - limit : 0;
    Json arr = Json::array();
    for (size_t i = from; i < shown.size(); i++) {
        const Msg& m = *shown[i];
        Json tools = Json::array();
        for (const auto& tl : m.tools) {
            Json tj = Json::object();
            tj["title"] = tl.first;
            tj["status"] = tl.second;
            tools.push_back(tj);
        }
        Json b = Json::object();
        b["id"] = m.id;
        b["role"] = m.role;
        b["text"] = tail(m.text, 1500);
        b["tools"] = tools;
        if (!m.thinking.empty()) {   // as the agent's brief has it
            b["thinking"] = m.thinking;
            if (m.thinking_open && !m.done) b["thinking_live"] = true;
            if (m.thought_ms > 0) b["thought_ms"] = (double)m.thought_ms;
        }
        if (!m.error.empty()) b["error"] = m.error;
        b["done"] = m.role == "user" || m.done;
        arr.push_back(b);
    }
    if (err) err->clear();
    return arr;
}

std::string disk_stamp(const std::string& dir, const std::string& id) {
    std::string s;
    for (const char* ext : {".json", ".log"}) {
        struct stat st;
        if (stat((dir + "/" + id + ext).c_str(), &st) == 0)
            s += std::to_string((long long)st.st_size) + ":" + std::to_string((long long)st.st_mtime) + ";";
        else
            s += "-;";
    }
    return s;
}

}  // namespace ovl
