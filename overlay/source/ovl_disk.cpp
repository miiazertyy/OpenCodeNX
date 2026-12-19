// ovl_disk.cpp: OpenCodeNX's sessions from the SD card (see ovl_disk.hpp).
#include "ovl_disk.hpp"

#include <sys/stat.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>
#include <set>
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

// The events of one value written back as (small) JSON.
struct Writer {
    std::string out;
    std::vector<bool> first;   // per open container: nothing written in it yet
    bool after_key = false;
    void sep() {
        if (after_key) { after_key = false; return; }
        if (!first.empty()) {
            if (!first.back()) out += ',';
            first.back() = false;
        }
    }
    void open(char c) { sep(); out += c; first.push_back(true); }
    void close(char c) { out += c; if (!first.empty()) first.pop_back(); }
    void key(const std::string& k) { sep(); out += Json(k).dump(); out += ':'; after_key = true; }
    void string(const std::string& s, bool cut) { sep(); out += Json(cut ? "\xE2\x80\xA6" + s : s).dump(); }
    void literal(const std::string& v) { sep(); out += v.empty() ? "null" : v; }
};

// A file through the scanner, 32 KB at a time.
bool scan_file(const std::string& path, Scanner& sc) {
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) return false;
    std::vector<char> buf(32 * 1024);
    size_t n;
    while ((n = fread(buf.data(), 1, buf.size(), f)) > 0) sc.feed(buf.data(), n);
    sc.end();
    fclose(f);
    return true;
}

// The messages of a session, the last few kept: in order, with every id
// seen, so a change from the log to an older one is told from a new one.
struct Messages {
    size_t keep;
    std::deque<Json> last;
    std::set<std::string> ids;
    void add(Json m) {
        std::string id = m["id"].str();
        if (id.empty()) return;
        for (auto& x : last)
            if (x["id"].str() == id) { x = std::move(m); return; }
        if (ids.count(id)) return;   // an older message than these
        ids.insert(id);
        last.push_back(std::move(m));
        while (last.size() > keep) last.pop_front();
    }
};

// <id>.json: its title and logGen, and each message.
struct SessionSink : Scanner::Sink {
    Messages& msgs;
    std::string title, log_gen, k1;
    int depth = 0;
    bool in_messages = false;
    Writer* w = nullptr;
    Writer cur;
    int cap_depth = 0;
    explicit SessionSink(Messages& m) : msgs(m) {}
    void open(char c) override {
        depth++;
        if (w) { w->open(c); return; }
        if (depth == 2 && k1 == "messages" && c == '[') in_messages = true;
        else if (depth == 3 && in_messages && c == '{') {
            cur = Writer();
            w = &cur;
            cap_depth = 3;
            w->open(c);
        }
    }
    void close(char c) override {
        if (w) {
            w->close(c);
            if (depth == cap_depth) {
                Json m;
                if (Json::parse(cur.out, m, nullptr, false) && m.is_object()) msgs.add(std::move(m));
                w = nullptr;
                cur = Writer();
            }
        } else if (depth == 2 && in_messages) {
            in_messages = false;
        }
        depth--;
    }
    void key(const std::string& k) override {
        if (w) { w->key(k); return; }
        if (depth == 1) k1 = k;
    }
    void string(const std::string& s, bool cut) override {
        if (w) { w->string(s, cut); return; }
        if (depth == 1 && k1 == "title") title = s;
    }
    void literal(const std::string& v) override {
        if (w) { w->literal(v); return; }
        if (depth == 1 && k1 == "logGen") log_gen = v;
    }
};

// <id>.log: lines of {"g": gen, "m": message} or {"g": gen, "s": session}.
struct LogSink : Scanner::Sink {
    Messages& msgs;
    std::string want_gen, k1, k2, gen, title, line_title;
    bool have_title = false;
    int depth = 0;
    Writer* w = nullptr;
    Writer cur;
    bool have_m = false;
    LogSink(Messages& m, std::string g) : msgs(m), want_gen(std::move(g)) {}
    void open(char c) override {
        depth++;
        if (depth == 1) { gen.clear(); have_m = false; have_title = false; cur = Writer(); return; }
        if (w) { w->open(c); return; }
        if (depth == 2 && k1 == "m" && c == '{') {
            w = &cur;
            w->open(c);
        }
    }
    void close(char c) override {
        if (w) {
            w->close(c);
            if (depth == 2) { w = nullptr; have_m = true; }
        }
        if (depth == 1 && !gen.empty() && strtod(gen.c_str(), nullptr) == strtod(want_gen.c_str(), nullptr)) {
            Json m;
            if (have_m && Json::parse(cur.out, m, nullptr, false) && m.is_object()) msgs.add(std::move(m));
            if (have_title) title = line_title;
        }
        depth--;
    }
    void key(const std::string& k) override {
        if (w) { w->key(k); return; }
        if (depth == 1) k1 = k;
        else if (depth == 2) k2 = k;
    }
    void string(const std::string& s, bool cut) override {
        if (w) { w->string(s, cut); return; }
        if (depth == 2 && k1 == "s" && k2 == "title") { line_title = s; have_title = true; }
    }
    void literal(const std::string& v) override {
        if (w) { w->literal(v); return; }
        if (depth == 1 && k1 == "g") gen = v;
    }
};

bool safe_id(const std::string& id) {
    if (id.empty() || id.size() > 100) return false;
    for (char c : id)
        if (!(isalnum((unsigned char)c) || c == '_' || c == '-')) return false;
    return true;
}

// The last n bytes of s, at the start of a character, after "…".
std::string tail(const std::string& s, size_t n) {
    if (s.size() <= n) return s;
    size_t cut = s.size() - n;
    while (cut < s.size() && ((unsigned char)s[cut] & 0xC0) == 0x80) cut++;
    return "\xE2\x80\xA6" + s.substr(cut);
}

}  // namespace

Json disk_sessions(const std::string& dir, size_t limit, std::string* err) {
    Json out = Json::array();
    FILE* f = fopen((dir + "/sessions.index").c_str(), "rb");
    if (!f) {
        if (err) *err = "no sessions on the SD card yet";
        return out;
    }
    std::string text;
    char buf[8192];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0 && text.size() < (4u << 20)) text.append(buf, n);
    fclose(f);
    Json j;
    if (!Json::parse(text, j, nullptr, false) || !j["sessions"].is_object()) {
        if (err) *err = "the list of sessions on the SD card can't be read";
        return out;
    }
    text = std::string();
    struct E { int64_t updated; const Json* j; };
    std::vector<E> list;
    for (const auto& kv : j["sessions"].items()) {
        const Json& e = kv.second;
        if (!e["parentID"].str().empty() || e["id"].str().empty()) continue;
        list.push_back({e["updated"].integer(), &e});
    }
    std::sort(list.begin(), list.end(), [](const E& a, const E& b) { return a.updated > b.updated; });
    for (size_t i = 0; i < list.size() && i < limit; i++) {
        const Json& e = *list[i].j;
        Json s = Json::object();
        s["id"] = e["id"].str();
        s["title"] = e["title"].str();
        s["messages"] = (double)e["messages"].integer();
        s["time"] = Json::object();
        s["time"]["updated"] = (double)list[i].updated;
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
    Messages msgs{limit + 8, {}, {}};
    SessionSink ss(msgs);
    Scanner sc(ss);
    if (!scan_file(dir + "/" + id + ".json", sc)) {
        if (err) *err = "that session isn't on the SD card";
        return Json();
    }
    std::string t = ss.title;
    if (strtod(ss.log_gen.c_str(), nullptr) != 0) {
        LogSink ls(msgs, ss.log_gen);
        Scanner lsc(ls);
        if (scan_file(dir + "/" + id + ".log", lsc) && !ls.title.empty()) t = ls.title;
    }
    if (title) *title = t;
    std::vector<const Json*> shown;
    for (const auto& m : msgs.last)
        if (!m["synthetic"].boolean(false)) shown.push_back(&m);
    size_t from = shown.size() > limit ? shown.size() - limit : 0;
    Json arr = Json::array();
    for (size_t i = from; i < shown.size(); i++) {
        const Json& m = *shown[i];
        std::string text;
        Json tools = Json::array();
        for (const auto& p : m["parts"].elements()) {
            if (p["synthetic"].boolean(false)) continue;
            std::string type = p["type"].str();
            if (type == "text" && !p["text"].str().empty()) text += (text.empty() ? "" : "\n\n") + p["text"].str();
            else if (type == "tool") {
                Json tj = Json::object();
                std::string tt = p["state"]["title"].str();
                tj["title"] = tt.empty() ? p["tool"].str() : tt;
                tj["status"] = p["state"]["status"].str();
                tools.push_back(tj);
            }
        }
        Json b = Json::object();
        b["id"] = m["id"].str();
        b["role"] = m["role"].str();
        b["text"] = tail(text, 1500);
        b["tools"] = tools;
        if (!m["error"].str().empty()) b["error"] = m["error"].str();
        b["done"] = m["role"].str() == "user" || m["time"]["completed"].integer() > 0;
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
