// leaked_calls.cpp: tool calls a model wrote as text (see leaked_calls.hpp).
#include "leaked_calls.hpp"

#include <cctype>

#include "json.hpp"
#include "util.hpp"

namespace oc::llm {

namespace {

const std::string kBar = "\xEF\xBD\x9C";     // ｜ (U+FF5C), DeepSeek's special tokens
const std::string kLowLine = "\xE2\x96\x81"; // ▁ (U+2581), the space in them

// Skips spaces and bars (| or ｜) from i.
size_t skip_bars(const std::string& s, size_t i, bool* any = nullptr) {
    for (;;) {
        if (i < s.size() && (s[i] == '|' || s[i] == ' ')) {
            if (s[i] == '|' && any) *any = true;
            i++;
        } else if (s.compare(i, kBar.size(), kBar) == 0) {
            if (any) *any = true;
            i += kBar.size();
        } else {
            return i;
        }
    }
}

// Skips what may stand between '<' and "DSML" and between "DSML" and the tag's
// name: DeepSeek's ｜ (one or two, spaced or not) and whatever symbol a model
// writes in its place (|, │, ∣...). Letters, digits and the markup's own
// characters end it; any is set when a symbol was skipped (spaces alone
// don't count). At most 24 bytes.
size_t skip_seps(const std::string& s, size_t i, bool* any = nullptr) {
    size_t start = i;
    while (i < s.size() && i - start < 24) {
        unsigned char c = (unsigned char)s[i];
        if (c == ' ' || c == '\t') {
            i++;
        } else if (c >= 0x80) {
            // Any non-ASCII character (a cut one too, while it streams).
            if (any) *any = true;
            i++;
        } else if (std::isalnum(c) || c == '<' || c == '>' || c == '/' || c == '"' || c == '\'' || c == '=' || c == '\n' || c == '\r') {
            break;
        } else {
            if (any) *any = true;
            i++;
        }
    }
    return i;
}

bool word_at(const std::string& s, size_t i, const char* w) {
    for (size_t k = 0; w[k]; k++)
        if (i + k >= s.size() || std::tolower((unsigned char)s[i + k]) != w[k]) return false;
    return true;
}

// A DSML tag at s[i] == '<': <｜DSML｜name attr="v"...> or </｜DSML｜name>.
struct Tag {
    bool close = false;
    std::string name;
    std::vector<std::pair<std::string, std::string>> attrs;
    size_t end = 0;   // after '>'
    std::string attr(const std::string& k) const {
        for (auto& a : attrs)
            if (a.first == k) return a.second;
        return "";
    }
    bool has(const std::string& k) const {
        for (auto& a : attrs)
            if (a.first == k) return true;
        return false;
    }
};

// Just the start, "<｜DSML" (no '>' needed): where DSML markup begins.
bool dsml_start(const std::string& s, size_t i, size_t* after = nullptr) {
    if (i >= s.size() || s[i] != '<') return false;
    size_t j = i + 1;
    while (j < s.size() && (s[j] == ' ' || s[j] == '/')) j++;
    bool bars = false;
    j = skip_seps(s, j, &bars);
    if (!bars || !word_at(s, j, "dsml")) return false;
    // DSML followed by more letters is a word, not the markup.
    if (j + 4 < s.size() && std::isalnum((unsigned char)s[j + 4])) return false;
    if (after) *after = j + 4;
    return true;
}

bool dsml_tag(const std::string& s, size_t i, Tag& t) {
    t = Tag();
    if (i >= s.size() || s[i] != '<') return false;
    size_t j = i + 1;
    while (j < s.size() && s[j] == ' ') j++;
    if (j < s.size() && s[j] == '/') {
        t.close = true;
        j++;
    }
    while (j < s.size() && s[j] == ' ') j++;
    bool bars = false;
    j = skip_seps(s, j, &bars);
    if (!bars || !word_at(s, j, "dsml")) return false;
    j = skip_seps(s, j + 4);
    while (j < s.size() && (std::isalnum((unsigned char)s[j]) || s[j] == '_')) t.name += (char)std::tolower((unsigned char)s[j++]);
    if (t.name.empty()) return false;
    for (;;) {
        while (j < s.size() && (s[j] == ' ' || s[j] == '\n' || s[j] == '\t')) j++;
        if (j >= s.size()) return false;
        if (s[j] == '>') {
            t.end = j + 1;
            return true;
        }
        if (s[j] == '/' && j + 1 < s.size() && s[j + 1] == '>') {
            t.end = j + 2;
            return true;
        }
        std::string k;
        while (j < s.size() && (std::isalnum((unsigned char)s[j]) || s[j] == '_' || s[j] == '-')) k += s[j++];
        if (k.empty()) return false;
        while (j < s.size() && s[j] == ' ') j++;
        std::string v;
        if (j < s.size() && s[j] == '=') {
            j++;
            while (j < s.size() && s[j] == ' ') j++;
            if (j < s.size() && (s[j] == '"' || s[j] == '\'')) {
                char q = s[j++];
                size_t e = s.find(q, j);
                if (e == std::string::npos) return false;
                v = s.substr(j, e - j);
                j = e + 1;
            } else {
                while (j < s.size() && s[j] != ' ' && s[j] != '>') v += s[j++];
            }
        }
        t.attrs.push_back({k, v});
    }
}

// <｜tool▁calls▁begin｜> and its kin, read as "tool_calls_begin"; "" if s[i]
// starts no such token.
std::string special_token(const std::string& s, size_t i, size_t* end) {
    if (i >= s.size() || s[i] != '<') return "";
    bool bars = false;
    size_t j = skip_bars(s, i + 1, &bars);
    if (!bars) return "";
    std::string w;
    while (j < s.size() && w.size() < 40) {
        if (s.compare(j, kLowLine.size(), kLowLine) == 0) {
            w += '_';
            j += kLowLine.size();
        } else if (std::isalpha((unsigned char)s[j]) || s[j] == '_') {
            w += (char)std::tolower((unsigned char)s[j++]);
        } else {
            break;
        }
    }
    bool closing = false;
    j = skip_bars(s, j, &closing);
    if (!closing || j >= s.size() || s[j] != '>') return "";
    if (w.compare(0, 4, "tool") != 0) return "";
    if (end) *end = j + 1;
    return w;
}

// The value a parameter's text stands for.
Json param_value(const std::string& raw, const std::string& string_attr, bool has_attr, const std::string& schema_type) {
    if (has_attr && string_attr == "true") return Json(raw);
    if (schema_type == "string" && !(has_attr && string_attr == "false")) return Json(raw);
    std::string t = trim(raw);
    Json v;
    if (!t.empty() && Json::parse(t, v)) return v;
    return Json(raw);
}

const ToolSpec* find_tool(const std::vector<ToolSpec>& tools, const std::string& name) {
    for (auto& t : tools)
        if (t.name == name) return &t;
    return nullptr;
}

bool known(const std::vector<ToolSpec>& tools, const std::string& name) {
    return !name.empty() && (tools.empty() || find_tool(tools, name));
}

// Strips a ```json fence around args.
std::string unfence(std::string a) {
    a = trim(a);
    if (a.compare(0, 3, "```") == 0) {
        size_t nl = a.find('\n');
        a = nl == std::string::npos ? "" : a.substr(nl + 1);
        size_t e = a.rfind("```");
        if (e != std::string::npos) a = a.substr(0, e);
    }
    return trim(a);
}

// DSML from `start`: the calls, and where the markup ends.
bool parse_dsml(const std::string& s, size_t start, std::vector<ToolCall>& calls, size_t& end,
                const std::vector<ToolSpec>& tools) {
    end = s.size();
    bool any = false;
    ToolCall cur;
    Json args = Json::object();
    bool in_call = false;
    const ToolSpec* spec = nullptr;
    size_t i = start;
    while (i < s.size()) {
        size_t lt = s.find('<', i);
        if (lt == std::string::npos) break;
        Tag t;
        if (!dsml_tag(s, lt, t)) {
            i = lt + 1;
            continue;
        }
        i = t.end;
        if (t.name == "invoke" && !t.close) {
            in_call = true;
            cur = ToolCall();
            cur.name = t.attr("name");
            args = Json::object();
            spec = find_tool(tools, cur.name);
        } else if (t.name == "parameter" && !t.close && in_call) {
            // The value runs to its closing tag.
            size_t v = t.end, e = v;
            Tag c;
            bool closed = false;
            while ((e = s.find('<', e)) != std::string::npos) {
                if (dsml_tag(s, e, c) && c.close && c.name == "parameter") {
                    closed = true;
                    break;
                }
                e++;
            }
            if (!closed) return false;   // cut off
            std::string pname = t.attr("name");
            std::string type = spec ? spec->parameters["properties"][pname]["type"].str() : "";
            args[pname] = param_value(s.substr(v, e - v), t.attr("string"), t.has("string"), type);
            i = c.end;
        } else if (t.name == "invoke" && t.close && in_call) {
            in_call = false;
            if (known(tools, cur.name)) {
                cur.id = new_id("call");
                cur.arguments = args.dump();
                calls.push_back(cur);
                any = true;
            }
            end = t.end;
        } else if (t.close && t.name != "invoke" && t.name != "parameter") {   // function_calls, tool_calls, calls
            end = t.end;
            // Another block may follow.
            size_t next = leaked_markup_start(s.substr(end));
            if (next == std::string::npos) break;
            i = end + next;
        }
    }
    return any;
}

// <｜tool▁calls▁begin｜><｜tool▁call▁begin｜>NAME<｜tool▁sep｜>ARGS<｜tool▁call▁end｜>...
// (and the older function<｜tool▁sep｜>NAME\n```json ...``` inside).
bool parse_special(const std::string& s, size_t start, std::vector<ToolCall>& calls, size_t& end,
                   const std::vector<ToolSpec>& tools) {
    end = s.size();
    bool any = false;
    size_t i = start;
    std::string a, b;
    int state = 0;   // 0 between calls, 1 before the separator, 2 after it
    size_t seg = i;
    while (i < s.size()) {
        size_t lt = s.find('<', i);
        if (lt == std::string::npos) break;
        size_t te = 0;
        std::string w = special_token(s, lt, &te);
        if (w.empty()) {
            i = lt + 1;
            continue;
        }
        if (w == "tool_call_begin") {
            state = 1;
            seg = te;
        } else if (w == "tool_sep" && state == 1) {
            a = s.substr(seg, lt - seg);
            state = 2;
            seg = te;
        } else if (w == "tool_call_end" && state == 2) {
            b = s.substr(seg, lt - seg);
            state = 0;
            ToolCall tc;
            if (trim(a) == "function") {
                size_t nl = b.find('\n');
                tc.name = trim(b.substr(0, nl));
                tc.arguments = nl == std::string::npos ? "{}" : unfence(b.substr(nl + 1));
            } else {
                tc.name = trim(a);
                tc.arguments = unfence(b);
            }
            Json chk;
            if (tc.arguments.empty()) tc.arguments = "{}";
            if (known(tools, tc.name) && Json::parse(tc.arguments, chk) && chk.is_object()) {
                tc.id = new_id("call");
                calls.push_back(tc);
                any = true;
            }
            end = te;
        } else if (w == "tool_calls_end") {
            end = te;
            break;
        }
        i = te;
    }
    return any;
}

// <tool_call>{"name": ..., "arguments": {...}}</tool_call>, one or more.
bool parse_tagged(const std::string& s, size_t start, std::vector<ToolCall>& calls, size_t& end,
                  const std::vector<ToolSpec>& tools) {
    end = s.size();
    bool any = false;
    size_t i = start;
    for (;;) {
        size_t o = s.find("<tool_call>", i);
        if (o == std::string::npos || (any && trim(s.substr(end, o - end)) != "")) break;
        size_t c = s.find("</tool_call>", o);
        if (c == std::string::npos) return any;   // cut off
        Json j;
        if (!Json::parse(trim(s.substr(o + 11, c - o - 11)), j) || !j.is_object()) return any;
        ToolCall tc;
        tc.name = j["name"].str();
        const Json& args = j.has("arguments") ? j["arguments"] : j["parameters"];
        tc.arguments = args.is_string() ? args.str() : args.is_object() ? args.dump() : "{}";
        if (!known(tools, tc.name)) return any;
        tc.id = new_id("call");
        calls.push_back(tc);
        any = true;
        end = c + 12;
        i = end;
    }
    return any;
}

// Could the text after a '<' at the end become markup once more arrives?
bool may_become_markup(const std::string& tail) {
    if (tail.find('>') != std::string::npos || tail.find('\n') != std::string::npos || tail.size() > 40) return false;
    std::string t = "<tool_call>";
    if (t.compare(0, tail.size(), tail) == 0) return true;
    bool bars = false;
    size_t j = 1;
    while (j < tail.size() && (tail[j] == ' ' || tail[j] == '/')) j++;
    size_t k = skip_seps(tail, j, &bars);
    if (k >= tail.size()) return true;   // "<", "<｜", "</ ｜", a ｜ cut in its bytes
    if (bars) {
        std::string w;
        for (size_t x = k; x < tail.size(); x++) w += (char)std::tolower((unsigned char)tail[x]);
        if (std::string("dsml").compare(0, w.size(), w) == 0) return true;
    }
    j = skip_bars(tail, j, &bars);
    if (j >= tail.size()) return true;
    if (!bars) return false;
    std::string w;
    for (; j < tail.size(); j++) {
        if (tail.compare(j, kLowLine.size(), kLowLine) == 0) {
            w += '_';
            j += kLowLine.size() - 1;
        } else {
            w += (char)std::tolower((unsigned char)tail[j]);
        }
    }
    // A '▁' or '｜' cut in the middle of its bytes, or bars after the word.
    while (!w.empty() && (((unsigned char)w.back() & 0x80) || w.back() == '|')) w.pop_back();
    for (const char* m : {"dsml", "tool_calls_begin"})
        if (std::string(m).compare(0, w.size(), w) == 0) return true;
    return false;
}

}  // namespace

size_t leaked_markup_start(const std::string& s) {
    for (size_t i = s.find('<'); i != std::string::npos; i = s.find('<', i + 1)) {
        if (dsml_start(s, i)) return i;
        size_t te;
        if (special_token(s, i, &te) == "tool_calls_begin") return i;
        if (s.compare(i, 11, "<tool_call>") == 0) return i;
    }
    return std::string::npos;
}

std::string LeakFilter::feed(const std::string& delta) {
    all_ += delta;
    if (in_markup_) return "";
    // Markup may have started a little before this piece.
    size_t from = shown_;
    size_t m = leaked_markup_start(all_.substr(from));
    if (m != std::string::npos) {
        m += from;
        in_markup_ = true;
        std::string out = all_.substr(shown_, m - shown_);
        shown_ = m;
        return out;
    }
    size_t safe = all_.size();
    size_t lt = all_.rfind('<');
    if (lt != std::string::npos && lt >= shown_ && may_become_markup(all_.substr(lt))) safe = lt;
    std::string out = all_.substr(shown_, safe - shown_);
    shown_ = safe;
    return out;
}

std::string LeakFilter::flush() {
    std::string out = all_.substr(shown_);
    shown_ = all_.size();
    return out;
}

bool extract_leaked_calls(std::string& text, std::vector<ToolCall>& calls, const std::vector<ToolSpec>& tools) {
    size_t start = leaked_markup_start(text);
    if (start == std::string::npos) return false;
    std::vector<ToolCall> found;
    size_t end = text.size();
    bool ok;
    size_t te;
    if (dsml_start(text, start)) ok = parse_dsml(text, start, found, end, tools);
    else if (special_token(text, start, &te) == "tool_calls_begin") ok = parse_special(text, start, found, end, tools);
    else ok = parse_tagged(text, start, found, end, tools);
    if (!ok || found.empty()) return false;
    std::string before = text.substr(0, start), after = end < text.size() ? text.substr(end) : "";
    text = trim(before + (trim(after).empty() ? "" : "\n\n" + trim(after)));
    calls = std::move(found);
    return true;
}

}  // namespace oc::llm
