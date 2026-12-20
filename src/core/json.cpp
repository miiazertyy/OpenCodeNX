// json.cpp — see json.hpp.
#include "json.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace oc {

const Json& Json::null_ref() {
    static const Json k;
    return k;
}

const std::string& Json::string_ref() const {
    static const std::string kEmpty;
    return type_ == Type::String ? s_ : kEmpty;
}

Json& Json::operator[](const std::string& key) {
    if (type_ != Type::Object) {
        *this = Json::object();
    }
    for (auto& m : o_)
        if (m.first == key) return m.second;
    o_.emplace_back(key, Json());
    return o_.back().second;
}

const Json& Json::operator[](const std::string& key) const {
    const Json* j = find(key);
    return j ? *j : null_ref();
}

const Json* Json::find(const std::string& key) const {
    if (type_ != Type::Object) return nullptr;
    for (const auto& m : o_)
        if (m.first == key) return &m.second;
    return nullptr;
}

Json* Json::find(const std::string& key) {
    if (type_ != Type::Object) return nullptr;
    for (auto& m : o_)
        if (m.first == key) return &m.second;
    return nullptr;
}

bool Json::erase(const std::string& key) {
    if (type_ != Type::Object) return false;
    for (size_t i = 0; i < o_.size(); i++) {
        if (o_[i].first == key) {
            o_.erase(o_.begin() + (long)i);
            return true;
        }
    }
    return false;
}

Json& Json::operator[](size_t i) {
    if (type_ != Type::Array) *this = Json::array();
    if (i >= a_.size()) a_.resize(i + 1);
    return a_[i];
}

const Json& Json::operator[](size_t i) const {
    if (type_ != Type::Array || i >= a_.size()) return null_ref();
    return a_[i];
}

void Json::push_back(Json v) {
    if (type_ != Type::Array) *this = Json::array();
    a_.push_back(std::move(v));
}

size_t Json::size() const {
    if (type_ == Type::Array) return a_.size();
    if (type_ == Type::Object) return o_.size();
    return 0;
}

void Json::merge(const Json& other) {
    if (type_ == Type::Object && other.type_ == Type::Object) {
        for (const auto& m : other.o_) {
            Json* mine = find(m.first);
            if (mine && mine->is_object() && m.second.is_object())
                mine->merge(m.second);
            else
                (*this)[m.first] = m.second;
        }
        return;
    }
    *this = other;
}

bool Json::operator==(const Json& o) const {
    if (type_ != o.type_) return false;
    switch (type_) {
        case Type::Null: return true;
        case Type::Bool: return b_ == o.b_;
        case Type::Number: return n_ == o.n_;
        case Type::String: return s_ == o.s_;
        case Type::Array: return a_ == o.a_;
        case Type::Object:
            if (o_.size() != o.o_.size()) return false;
            for (const auto& m : o_) {
                const Json* other = o.find(m.first);
                if (!other || !(*other == m.second)) return false;
            }
            return true;
    }
    return false;
}

// ─── Serialisation ───────────────────────────────────────────────────────────

// The length of the well-formed UTF-8 sequence at s[i] (RFC 3629: no
// overlong forms, no surrogates, nothing past U+10FFFF), or 0.
static size_t utf8_seq(std::string_view s, size_t i) {
    unsigned char c = (unsigned char)s[i];
    size_t n;
    uint32_t cp;
    if (c >= 0xC2 && c <= 0xDF) { n = 2; cp = c & 0x1F; }
    else if (c >= 0xE0 && c <= 0xEF) { n = 3; cp = c & 0x0F; }
    else if (c >= 0xF0 && c <= 0xF4) { n = 4; cp = c & 0x07; }
    else return 0;
    if (i + n > s.size()) return 0;
    for (size_t k = 1; k < n; k++) {
        unsigned char cc = (unsigned char)s[i + k];
        if ((cc & 0xC0) != 0x80) return 0;
        cp = (cp << 6) | (cc & 0x3F);
    }
    if ((n == 3 && cp < 0x800) || (n == 4 && cp < 0x10000) || (cp >= 0xD800 && cp < 0xE000) || cp > 0x10FFFF) return 0;
    return n;
}

// Always valid JSON in valid UTF-8: bytes that are not UTF-8 (binary output,
// a character cut in half) become U+FFFD. Model providers refuse a request
// with one invalid byte, and every later turn of that session with it.
static void append_escaped(std::string& out, std::string_view s) {
    out += '"';
    for (size_t i = 0; i < s.size(); i++) {
        unsigned char c = (unsigned char)s[i];
        if (c >= 0x80) {
            size_t n = utf8_seq(s, i);
            if (n) {
                out.append(s.data() + i, n);
                i += n - 1;
            } else {
                out += "\xEF\xBF\xBD";
            }
            continue;
        }
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    snprintf(buf, sizeof buf, "\\u%04x", c);
                    out += buf;
                } else {
                    out += (char)c;
                }
        }
    }
    out += '"';
}

std::string json_quote(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 2);
    append_escaped(out, s);
    return out;
}

static void append_number(std::string& out, double n) {
    if (std::isnan(n) || std::isinf(n)) {
        out += "null";
        return;
    }
    char buf[40];
    if (n == std::floor(n) && std::fabs(n) < 9.007199254740992e15) {
        snprintf(buf, sizeof buf, "%lld", (long long)n);
    } else {
        snprintf(buf, sizeof buf, "%.15g", n);
        if (strtod(buf, nullptr) != n) snprintf(buf, sizeof buf, "%.17g", n);
    }
    out += buf;
}

static void newline(std::string& out, int indent, int level) {
    if (indent < 0) return;
    out += '\n';
    out.append((size_t)(indent * level), ' ');
}

void Json::dump_to(std::string& out, int indent, int level) const {
    switch (type_) {
        case Type::Null: out += "null"; break;
        case Type::Bool: out += b_ ? "true" : "false"; break;
        case Type::Number: append_number(out, n_); break;
        case Type::String: append_escaped(out, s_); break;
        case Type::Array:
            if (a_.empty()) { out += "[]"; break; }
            out += '[';
            for (size_t i = 0; i < a_.size(); i++) {
                if (i) out += ',';
                newline(out, indent, level + 1);
                a_[i].dump_to(out, indent, level + 1);
            }
            newline(out, indent, level);
            out += ']';
            break;
        case Type::Object:
            if (o_.empty()) { out += "{}"; break; }
            out += '{';
            for (size_t i = 0; i < o_.size(); i++) {
                if (i) out += ',';
                newline(out, indent, level + 1);
                append_escaped(out, o_[i].first);
                out += indent >= 0 ? ": " : ":";
                o_[i].second.dump_to(out, indent, level + 1);
            }
            newline(out, indent, level);
            out += '}';
            break;
    }
}

std::string Json::dump(int indent) const {
    std::string out;
    dump_to(out, indent, 0);
    return out;
}

// What append_escaped writes, counted.
static size_t escaped_size(std::string_view s) {
    size_t n = 2;
    for (size_t i = 0; i < s.size(); i++) {
        unsigned char c = (unsigned char)s[i];
        if (c >= 0x80) {
            size_t k = utf8_seq(s, i);
            if (k) {
                n += k;
                i += k - 1;
            } else {
                n += 3;
            }
            continue;
        }
        if (c == '"' || c == '\\' || c == '\n' || c == '\r' || c == '\t' || c == '\b' || c == '\f') n += 2;
        else n += c < 0x20 ? 6 : 1;
    }
    return n;
}

size_t Json::dump_size() const {
    switch (type_) {
        case Type::Null: return 4;
        case Type::Bool: return b_ ? 4 : 5;
        case Type::Number: {
            std::string t;
            append_number(t, n_);
            return t.size();
        }
        case Type::String: return escaped_size(s_);
        case Type::Array: {
            if (a_.empty()) return 2;
            size_t n = 1 + a_.size();   // [ , ... ]
            for (const auto& v : a_) n += v.dump_size();
            return n;
        }
        case Type::Object: {
            if (o_.empty()) return 2;
            size_t n = 1 + o_.size();   // { , ... }
            for (const auto& m : o_) n += escaped_size(m.first) + 1 + m.second.dump_size();
            return n;
        }
    }
    return 0;
}

std::string Json::dump_sized() const {
    std::string out;
    out.reserve(dump_size());
    dump_to(out, -1, 0);
    return out;
}

// ─── Parsing ─────────────────────────────────────────────────────────────────

namespace {

struct Parser {
    const char* p;
    const char* e;
    const char* begin;
    bool jsonc;
    int depth = 0;
    std::string err;

    bool fail(const char* what) {
        if (err.empty()) {
            int line = 1, col = 1;
            for (const char* q = begin; q < p && q < e; q++) {
                if (*q == '\n') { line++; col = 1; } else col++;
            }
            char buf[160];
            snprintf(buf, sizeof buf, "%s at line %d, column %d", what, line, col);
            err = buf;
        }
        return false;
    }

    void ws() {
        for (;;) {
            while (p < e && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')) p++;
            if (jsonc && p + 1 < e && p[0] == '/' && p[1] == '/') {
                while (p < e && *p != '\n') p++;
                continue;
            }
            if (jsonc && p + 1 < e && p[0] == '/' && p[1] == '*') {
                p += 2;
                while (p + 1 < e && !(p[0] == '*' && p[1] == '/')) p++;
                p = p + 1 < e ? p + 2 : e;
                continue;
            }
            break;
        }
    }

    static void put_utf8(std::string& out, uint32_t c) {
        if (c < 0x80) out += (char)c;
        else if (c < 0x800) { out += (char)(0xC0 | (c >> 6)); out += (char)(0x80 | (c & 0x3F)); }
        else if (c < 0x10000) { out += (char)(0xE0 | (c >> 12)); out += (char)(0x80 | ((c >> 6) & 0x3F)); out += (char)(0x80 | (c & 0x3F)); }
        else { out += (char)(0xF0 | (c >> 18)); out += (char)(0x80 | ((c >> 12) & 0x3F)); out += (char)(0x80 | ((c >> 6) & 0x3F)); out += (char)(0x80 | (c & 0x3F)); }
    }

    bool hex4(uint32_t& v) {
        if (e - p < 4) return fail("bad \\u escape");
        v = 0;
        for (int i = 0; i < 4; i++) {
            char c = *p++;
            v <<= 4;
            if (c >= '0' && c <= '9') v |= (uint32_t)(c - '0');
            else if (c >= 'a' && c <= 'f') v |= (uint32_t)(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') v |= (uint32_t)(c - 'A' + 10);
            else return fail("bad \\u escape");
        }
        return true;
    }

    bool string(std::string& out) {
        if (p >= e || *p != '"') return fail("expected string");
        p++;
        for (;;) {
            const char* run = p;
            while (p < e && *p != '"' && *p != '\\') p++;
            out.append(run, (size_t)(p - run));
            if (p >= e) return fail("unterminated string");
            if (*p == '"') { p++; return true; }
            p++;  // backslash
            if (p >= e) return fail("unterminated string");
            char c = *p++;
            switch (c) {
                case 'n': out += '\n'; break;
                case 't': out += '\t'; break;
                case 'r': out += '\r'; break;
                case 'b': out += '\b'; break;
                case 'f': out += '\f'; break;
                case '/': out += '/'; break;
                case '\\': out += '\\'; break;
                case '"': out += '"'; break;
                case 'u': {
                    uint32_t cp;
                    if (!hex4(cp)) return false;
                    if (cp >= 0xD800 && cp < 0xDC00 && e - p >= 6 && p[0] == '\\' && p[1] == 'u') {
                        p += 2;
                        uint32_t lo;
                        if (!hex4(lo)) return false;
                        if (lo >= 0xDC00 && lo < 0xE000) cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                        else cp = 0xFFFD;
                    } else if (cp >= 0xD800 && cp < 0xE000) {
                        cp = 0xFFFD;
                    }
                    put_utf8(out, cp);
                    break;
                }
                default: return fail("bad escape");
            }
        }
    }

    bool value(Json& v) {
        if (++depth > 256) return fail("nesting too deep");
        ws();
        if (p >= e) return fail("unexpected end");
        bool ok = true;
        char c = *p;
        if (c == '{') {
            v = Json::object();
            p++;
            ws();
            if (p < e && *p == '}') { p++; depth--; return true; }
            for (;;) {
                ws();
                if (jsonc && p < e && *p == '}') { p++; break; }  // trailing comma
                std::string key;
                if (!string(key)) { ok = false; break; }
                ws();
                if (p >= e || *p != ':') { ok = fail("expected ':'"); break; }
                p++;
                Json child;
                if (!value(child)) { ok = false; break; }
                v.items().emplace_back(std::move(key), std::move(child));
                ws();
                if (p < e && *p == ',') { p++; continue; }
                if (p < e && *p == '}') { p++; break; }
                ok = fail("expected ',' or '}'");
                break;
            }
        } else if (c == '[') {
            v = Json::array();
            p++;
            ws();
            if (p < e && *p == ']') { p++; depth--; return true; }
            for (;;) {
                ws();
                if (jsonc && p < e && *p == ']') { p++; break; }
                Json child;
                if (!value(child)) { ok = false; break; }
                v.elements().push_back(std::move(child));
                ws();
                if (p < e && *p == ',') { p++; continue; }
                if (p < e && *p == ']') { p++; break; }
                ok = fail("expected ',' or ']'");
                break;
            }
        } else if (c == '"') {
            std::string s;
            ok = string(s);
            if (ok) v = Json(std::move(s));
        } else if (e - p >= 4 && !strncmp(p, "true", 4)) {
            v = Json(true); p += 4;
        } else if (e - p >= 5 && !strncmp(p, "false", 5)) {
            v = Json(false); p += 5;
        } else if (e - p >= 4 && !strncmp(p, "null", 4)) {
            v = Json(); p += 4;
        } else if (c == '-' || (c >= '0' && c <= '9')) {
            // strtod needs a terminated buffer; copy the number's characters.
            const char* q = p;
            if (q < e && *q == '-') q++;
            while (q < e && ((*q >= '0' && *q <= '9') || *q == '.' || *q == 'e' || *q == 'E' || *q == '+' || *q == '-')) q++;
            std::string num(p, (size_t)(q - p));
            char* end = nullptr;
            double d = strtod(num.c_str(), &end);
            if (!end || end == num.c_str()) ok = fail("bad number");
            else { v = Json(d); p += (end - num.c_str()); }
        } else {
            ok = fail("unexpected character");
        }
        depth--;
        return ok;
    }
};

}  // namespace

bool Json::parse(std::string_view text, Json& out, std::string* err, bool jsonc) {
    Parser ps{text.data(), text.data() + text.size(), text.data(), jsonc, 0, std::string()};
    // Skip a UTF-8 BOM.
    if (text.size() >= 3 && (unsigned char)text[0] == 0xEF && (unsigned char)text[1] == 0xBB && (unsigned char)text[2] == 0xBF) ps.p += 3;
    Json v;
    if (!ps.value(v)) {
        if (err) *err = ps.err;
        return false;
    }
    ps.ws();
    if (ps.p != ps.e) {
        ps.fail("trailing characters");
        if (err) *err = ps.err;
        return false;
    }
    out = std::move(v);
    return true;
}

Json Json::parse_or(std::string_view text) { return parse_or(text, Json()); }

Json Json::parse_or(std::string_view text, Json def) {
    Json out;
    if (!parse(text, out, nullptr, true)) return def;
    return out;
}

}  // namespace oc
