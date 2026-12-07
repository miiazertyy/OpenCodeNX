// syntax.cpp — the scanners behind the editor's colours.
#include "syntax.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <initializer_list>

#include "vfs.hpp"

namespace oc::syntax {

namespace {

// States carried from line to line.
enum : uint8_t { kNone = 0, kBlock = 1, kLong1 = 2, kLong2 = 3, kFence = 4 };

bool in_list(std::string_view w, std::initializer_list<const char*> list) {
    for (const char* k : list)
        if (w == k) return true;
    return false;
}
bool in_list(std::string_view w, const std::vector<std::string_view>& list) {
    for (std::string_view k : list)
        if (w == k) return true;
    return false;
}

bool ident_start(char c, bool dollar) {
    return std::isalpha((unsigned char)c) || c == '_' || (unsigned char)c >= 0x80 || (dollar && c == '$');
}
bool ident_char(char c, bool dollar) { return ident_start(c, dollar) || std::isdigit((unsigned char)c); }

bool starts(std::string_view s, size_t i, const char* p) {
    size_t n = std::strlen(p);
    return n && i + n <= s.size() && s.compare(i, n, p) == 0;
}

struct Out {
    std::vector<Span>& v;
    void add(size_t a, size_t b, Tok t) {
        if (b <= a || t == Tok::Text) return;
        if (!v.empty() && v.back().tok == t && v.back().start + v.back().len == a) {
            v.back().len += (uint32_t)(b - a);
            return;
        }
        v.push_back({(uint32_t)a, (uint32_t)(b - a), t});
    }
};

// Where a quoted string that opens at i ends (after its closing quote, or the
// end of the line when it doesn't close).
size_t string_end(std::string_view s, size_t i, char q, bool escapes = true) {
    size_t j = i + 1;
    while (j < s.size()) {
        if (escapes && s[j] == '\\') { j += 2; continue; }
        if (s[j] == q) return j + 1;
        j++;
    }
    return s.size();
}

size_t number_end(std::string_view s, size_t i) {
    size_t j = i;
    if (starts(s, j, "0x") || starts(s, j, "0X") || starts(s, j, "0b") || starts(s, j, "0B")) j += 2;
    while (j < s.size()) {
        char c = s[j];
        if (std::isalnum((unsigned char)c) || c == '.' || c == '_' || c == '\'') {
            j++;
        } else if ((c == '+' || c == '-') && j > i && (s[j - 1] == 'e' || s[j - 1] == 'E') &&
                   !(starts(s, i, "0x") || starts(s, i, "0X"))) {
            j++;
        } else {
            break;
        }
    }
    return j;
}

// ── the C family, JavaScript, Lua, Python and shell ──

struct Spec {
    const char* line1 = nullptr;    // a line comment
    const char* line2 = nullptr;
    const char* open = nullptr;     // a block comment
    const char* close = nullptr;
    const char* quotes = "\"'";
    bool dollar = false;            // $ in names (JavaScript), variables (shell)
    bool hash_needs_space = false;  // shell: # starts a comment only after a space
    bool triple = false;            // Python's ''' and """
    bool lua_long = false;          // Lua's [[ ]] and --[[ ]]
    bool backtick = false;          // JavaScript's template strings
    bool preproc = false;           // C's #include and #define
    bool decorators = false;        // Python's @name
    bool shell_vars = false;        // $name, ${name}, $1
    std::vector<std::string_view> keywords, types, literals;
};

const Spec& spec_c() {
    static const Spec s = [] {
        Spec s;
        s.line1 = "//";
        s.open = "/*";
        s.close = "*/";
        s.preproc = true;
        s.keywords = {"auto", "break", "case", "catch", "class", "const", "constexpr", "consteval", "continue",
                      "co_await", "co_return", "decltype", "default", "delete", "do", "else", "enum", "explicit",
                      "export", "extern", "final", "for", "friend", "goto", "if", "inline", "mutable", "namespace",
                      "new", "noexcept", "operator", "override", "private", "protected", "public", "register",
                      "restrict", "return", "sizeof", "static", "static_assert", "static_cast", "dynamic_cast",
                      "reinterpret_cast", "const_cast", "struct", "switch", "template", "this", "throw", "try",
                      "typedef", "typename", "union", "using", "virtual", "volatile", "while", "alignas", "alignof"};
        s.types = {"bool", "char", "double", "float", "int", "long", "short", "signed", "unsigned", "void",
                   "size_t", "ssize_t", "int8_t", "int16_t", "int32_t", "int64_t", "uint8_t", "uint16_t",
                   "uint32_t", "uint64_t", "uintptr_t", "intptr_t", "u8", "u16", "u32", "u64", "s8", "s16",
                   "s32", "s64", "Result", "Handle", "std", "string", "vector", "map", "wchar_t", "char16_t",
                   "char32_t"};
        s.literals = {"true", "false", "nullptr", "NULL"};
        return s;
    }();
    return s;
}

const Spec& spec_js() {
    static const Spec s = [] {
        Spec s;
        s.line1 = "//";
        s.open = "/*";
        s.close = "*/";
        s.dollar = true;
        s.backtick = true;
        s.keywords = {"as", "async", "await", "break", "case", "catch", "class", "const", "continue", "debugger",
                      "default", "delete", "do", "else", "export", "extends", "finally", "for", "from", "function",
                      "get", "if", "implements", "import", "in", "instanceof", "interface", "let", "new", "of",
                      "private", "protected", "public", "readonly", "return", "set", "static", "super", "switch",
                      "this", "throw", "try", "type", "typeof", "var", "void", "while", "with", "yield", "enum"};
        s.types = {"string", "number", "boolean", "any", "unknown", "never", "object", "Array", "Object",
                   "Promise", "Map", "Set", "JSON", "Math", "console", "window", "document"};
        s.literals = {"true", "false", "null", "undefined", "NaN", "Infinity"};
        return s;
    }();
    return s;
}

const Spec& spec_lua() {
    static const Spec s = [] {
        Spec s;
        s.line1 = "--";
        s.open = "--[[";
        s.close = "]]";
        s.lua_long = true;
        s.keywords = {"and", "break", "do", "else", "elseif", "end", "for", "function", "goto", "if", "in",
                      "local", "not", "or", "repeat", "return", "then", "until", "while"};
        s.types = {"print", "pairs", "ipairs", "require", "string", "table", "math", "io", "os", "type",
                   "tostring", "tonumber", "pcall", "error", "setmetatable", "getmetatable", "self"};
        s.literals = {"true", "false", "nil"};
        return s;
    }();
    return s;
}

const Spec& spec_python() {
    static const Spec s = [] {
        Spec s;
        s.line1 = "#";
        s.triple = true;
        s.decorators = true;
        s.keywords = {"and", "as", "assert", "async", "await", "break", "class", "continue", "def", "del", "elif",
                      "else", "except", "finally", "for", "from", "global", "if", "import", "in", "is", "lambda",
                      "nonlocal", "not", "or", "pass", "raise", "return", "try", "while", "with", "yield", "match",
                      "case"};
        s.types = {"int", "float", "str", "bytes", "list", "dict", "set", "tuple", "bool", "object", "print",
                   "len", "range", "open", "self", "cls", "super", "isinstance", "enumerate", "zip", "map",
                   "filter", "sorted", "Exception"};
        s.literals = {"True", "False", "None"};
        return s;
    }();
    return s;
}

const Spec& spec_shell() {
    static const Spec s = [] {
        Spec s;
        s.line1 = "#";
        s.hash_needs_space = true;
        s.shell_vars = true;
        s.keywords = {"if", "then", "else", "elif", "fi", "for", "while", "until", "do", "done", "case", "esac",
                      "function", "in", "return", "break", "continue", "select", "time"};
        s.types = {"echo", "cd", "export", "local", "readonly", "declare", "unset", "shift", "set", "source",
                   "alias", "exit", "printf", "read", "test", "eval", "exec", "trap", "cat", "ls", "cp", "mv",
                   "rm", "mkdir", "grep", "sed", "find"};
        s.literals = {"true", "false"};
        return s;
    }();
    return s;
}

// Lua's long brackets: "[[", "[=[", "[==["... Returns the bracket's length
// and its level (the number of '='), or 0.
size_t lua_open(std::string_view s, size_t i, int& level) {
    if (i >= s.size() || s[i] != '[') return 0;
    size_t j = i + 1;
    level = 0;
    while (j < s.size() && s[j] == '=') { level++; j++; }
    if (j < s.size() && s[j] == '[') return j + 1 - i;
    return 0;
}
size_t lua_close(std::string_view s, size_t from, int level) {
    std::string close = "]" + std::string((size_t)level, '=') + "]";
    size_t p = s.find(close, from);
    return p == std::string_view::npos ? std::string_view::npos : p + close.size();
}

uint8_t code_line(const Spec& sp, std::string_view s, uint8_t state, std::vector<Span>& v) {
    Out out{v};
    size_t i = 0, n = s.size();
    // Lua keeps the long bracket's level in the high bits of the state.
    int level = state >> 3;
    uint8_t st = state & 7;
    if (st == kBlock || st == kLong1 || st == kLong2) {
        Tok t = st == kBlock ? Tok::Comment : Tok::String;
        size_t end = std::string_view::npos;
        if (sp.lua_long) end = lua_close(s, 0, level);
        else if (st == kBlock) {
            size_t p = s.find(sp.close);
            if (p != std::string_view::npos) end = p + std::strlen(sp.close);
        } else if (sp.triple) {
            size_t p = s.find(st == kLong1 ? "'''" : "\"\"\"");
            if (p != std::string_view::npos) end = p + 3;
        } else if (sp.backtick) {
            end = string_end(s, (size_t)-1, '`');   // from the start of the line
            if (end == n && (n == 0 || s[n - 1] != '`')) end = std::string_view::npos;
        }
        if (end == std::string_view::npos) {
            out.add(0, n, t);
            return state;
        }
        out.add(0, end, t);
        i = end;
    }
    bool line_start = true;
    while (i < n) {
        char c = s[i];
        if (c == ' ' || c == '\t') { i++; continue; }
        bool first = line_start;
        line_start = false;
        // C's preprocessor: "#include <x.h>" — the directive, then a header name.
        if (sp.preproc && first && c == '#') {
            size_t j = i + 1;
            while (j < n && (s[j] == ' ' || s[j] == '\t')) j++;
            while (j < n && std::isalpha((unsigned char)s[j])) j++;
            out.add(i, j, Tok::Meta);
            size_t k = j;
            while (k < n && s[k] == ' ') k++;
            if (k < n && s[k] == '<') {
                size_t e = s.find('>', k);
                e = e == std::string_view::npos ? n : e + 1;
                out.add(k, e, Tok::String);
                k = e;
            }
            i = std::max(j, k);
            continue;
        }
        // Block comments (before line comments: Lua's "--[[" starts with "--").
        if (sp.open && starts(s, i, sp.open)) {
            if (sp.lua_long) {
                int lv = 0;
                size_t ob = lua_open(s, i + 2, lv);
                if (ob) {
                    size_t e = lua_close(s, i + 2 + ob, lv);
                    if (e == std::string_view::npos) {
                        out.add(i, n, Tok::Comment);
                        return (uint8_t)(kBlock | (std::min(lv, 31) << 3));
                    }
                    out.add(i, e, Tok::Comment);
                    i = e;
                    continue;
                }
            } else {
                size_t p = s.find(sp.close, i + std::strlen(sp.open));
                if (p == std::string_view::npos) {
                    out.add(i, n, Tok::Comment);
                    return kBlock;
                }
                size_t e = p + std::strlen(sp.close);
                out.add(i, e, Tok::Comment);
                i = e;
                continue;
            }
        }
        if (sp.lua_long && starts(s, i, "--[")) {
            // "--[=[" handled above when it opens a long bracket; else a line comment.
        }
        bool comment = false;
        for (const char* lc : {sp.line1, sp.line2})
            if (lc && starts(s, i, lc)) {
                if (sp.hash_needs_space && i > 0 && s[i - 1] != ' ' && s[i - 1] != '\t' && s[i - 1] != ';') continue;
                comment = true;
            }
        if (comment) {
            out.add(i, n, Tok::Comment);
            return kNone;
        }
        if (sp.lua_long && c == '[') {
            int lv = 0;
            size_t ob = lua_open(s, i, lv);
            if (ob) {
                size_t e = lua_close(s, i + ob, lv);
                if (e == std::string_view::npos) {
                    out.add(i, n, Tok::String);
                    return (uint8_t)(kLong1 | (std::min(lv, 31) << 3));
                }
                out.add(i, e, Tok::String);
                i = e;
                continue;
            }
        }
        if (sp.triple && (starts(s, i, "'''") || starts(s, i, "\"\"\""))) {
            const char* q = s[i] == '\'' ? "'''" : "\"\"\"";
            size_t p = s.find(q, i + 3);
            if (p == std::string_view::npos) {
                out.add(i, n, Tok::String);
                return s[i] == '\'' ? kLong1 : kLong2;
            }
            out.add(i, p + 3, Tok::String);
            i = p + 3;
            continue;
        }
        if (sp.backtick && c == '`') {
            size_t e = string_end(s, i, '`');
            bool closed = e > i + 1 && s[e - 1] == '`' && e <= n;
            out.add(i, e, Tok::String);
            if (e >= n && !closed) return kLong1;
            i = e;
            continue;
        }
        if (std::strchr(sp.quotes, c)) {
            // Python's prefixes (f"", r"", b"") come out as part of the name before; fine.
            size_t e = string_end(s, i, c, !(sp.shell_vars && c == '\''));
            out.add(i, e, Tok::String);
            i = e;
            continue;
        }
        if (sp.shell_vars && c == '$' && i + 1 < n) {
            size_t e = i + 1;
            if (s[e] == '{') {
                size_t p = s.find('}', e);
                e = p == std::string_view::npos ? n : p + 1;
            } else if (std::isdigit((unsigned char)s[e]) || std::strchr("@*#?$!-", s[e])) {
                e++;
            } else {
                while (e < n && ident_char(s[e], false)) e++;
            }
            if (e > i + 1) {
                out.add(i, e, Tok::Key);
                i = e;
                continue;
            }
        }
        if (sp.decorators && c == '@' && i + 1 < n && ident_start(s[i + 1], false)) {
            size_t e = i + 1;
            while (e < n && (ident_char(s[e], false) || s[e] == '.')) e++;
            out.add(i, e, Tok::Meta);
            i = e;
            continue;
        }
        if (std::isdigit((unsigned char)c) || (c == '.' && i + 1 < n && std::isdigit((unsigned char)s[i + 1]))) {
            // Not the digits inside a name (handled below, names take them whole).
            size_t e = number_end(s, i);
            out.add(i, e, Tok::Number);
            i = e;
            continue;
        }
        if (ident_start(c, sp.dollar)) {
            size_t e = i;
            while (e < n && ident_char(s[e], sp.dollar)) e++;
            std::string_view w = s.substr(i, e - i);
            if (in_list(w, sp.keywords)) out.add(i, e, Tok::Keyword);
            else if (in_list(w, sp.literals)) out.add(i, e, Tok::Literal);
            else if (in_list(w, sp.types)) out.add(i, e, Tok::Type);
            // Shell: "name=" is an assignment.
            else if (sp.shell_vars && first && e < n && s[e] == '=') out.add(i, e, Tok::Key);
            i = e;
            continue;
        }
        i++;
    }
    return kNone;
}

// ── JSON ──

uint8_t json_line(std::string_view s, uint8_t state, std::vector<Span>& v) {
    Out out{v};
    size_t i = 0, n = s.size();
    if (state == kBlock) {   // JSON with comments (jsonc)
        size_t p = s.find("*/");
        if (p == std::string_view::npos) {
            out.add(0, n, Tok::Comment);
            return kBlock;
        }
        out.add(0, p + 2, Tok::Comment);
        i = p + 2;
    }
    while (i < n) {
        char c = s[i];
        if (c == '"') {
            size_t e = string_end(s, i, '"');
            size_t k = e;
            while (k < n && (s[k] == ' ' || s[k] == '\t')) k++;
            out.add(i, e, k < n && s[k] == ':' ? Tok::Key : Tok::String);
            i = e;
        } else if (starts(s, i, "//")) {
            out.add(i, n, Tok::Comment);
            return kNone;
        } else if (starts(s, i, "/*")) {
            size_t p = s.find("*/", i + 2);
            if (p == std::string_view::npos) {
                out.add(i, n, Tok::Comment);
                return kBlock;
            }
            out.add(i, p + 2, Tok::Comment);
            i = p + 2;
        } else if (c == '-' || std::isdigit((unsigned char)c)) {
            size_t e = number_end(s, c == '-' ? i + 1 : i);
            out.add(i, e, Tok::Number);
            i = std::max(e, i + 1);
        } else if (std::isalpha((unsigned char)c)) {
            size_t e = i;
            while (e < n && std::isalpha((unsigned char)s[e])) e++;
            std::string_view w = s.substr(i, e - i);
            if (w == "true" || w == "false" || w == "null") out.add(i, e, Tok::Literal);
            i = e;
        } else {
            i++;
        }
    }
    return kNone;
}

// ── INI, TOML and YAML ──

void value(Out& out, std::string_view s, size_t i, size_t n, bool yaml) {
    while (i < n && (s[i] == ' ' || s[i] == '\t')) i++;
    while (i < n) {
        char c = s[i];
        if ((c == '#' || (!yaml && c == ';')) && (i == 0 || s[i - 1] == ' ' || s[i - 1] == '\t')) {
            out.add(i, n, Tok::Comment);
            return;
        }
        if (c == '"' || c == '\'') {
            size_t e = string_end(s, i, c, c == '"');
            out.add(i, e, Tok::String);
            i = e;
            continue;
        }
        if (c == '-' || c == '+' || std::isdigit((unsigned char)c)) {
            size_t e = number_end(s, (c == '-' || c == '+') ? i + 1 : i);
            bool word_end = e >= n || s[e] == ' ' || s[e] == ',' || s[e] == ']' || s[e] == '}' || s[e] == '\t';
            if (e > i + ((c == '-' || c == '+') ? 1 : 0) && word_end) out.add(i, e, Tok::Number);
            i = std::max(e, i + 1);
            continue;
        }
        if (std::isalpha((unsigned char)c)) {
            size_t e = i;
            while (e < n && (std::isalnum((unsigned char)s[e]) || s[e] == '_')) e++;
            std::string_view w = s.substr(i, e - i);
            bool word_end = e >= n || s[e] == ' ' || s[e] == ',' || s[e] == '\t';
            if (word_end && in_list(w, {"true", "false", "yes", "no", "on", "off", "null", "True", "False", "TRUE",
                                        "FALSE", "~"}))
                out.add(i, e, Tok::Literal);
            i = e;
            continue;
        }
        i++;
    }
}

uint8_t ini_line(std::string_view s, bool yaml, std::vector<Span>& v) {
    Out out{v};
    size_t n = s.size(), i = 0;
    while (i < n && (s[i] == ' ' || s[i] == '\t')) i++;
    if (i >= n) return kNone;
    if (s[i] == '#' || (!yaml && s[i] == ';')) {
        out.add(i, n, Tok::Comment);
        return kNone;
    }
    if (!yaml && s[i] == '[') {
        size_t e = s.find(']', i);
        e = e == std::string_view::npos ? n : e + 1;
        out.add(i, e, Tok::Section);
        value(out, s, e, n, yaml);
        return kNone;
    }
    if (yaml && (starts(s, i, "---") || starts(s, i, "..."))) {
        out.add(i, n, Tok::Meta);
        return kNone;
    }
    if (yaml && s[i] == '-' && (i + 1 >= n || s[i + 1] == ' ')) i += 1;   // a list item
    while (i < n && s[i] == ' ') i++;
    // key = value, key: value
    size_t sep = std::string_view::npos;
    for (size_t k = i; k < n; k++) {
        char c = s[k];
        if (c == '"' || c == '\'' || c == '#') break;
        if (!yaml && c == '=') { sep = k; break; }
        if (yaml && c == ':' && (k + 1 >= n || s[k + 1] == ' ')) { sep = k; break; }
    }
    if (sep != std::string_view::npos) {
        size_t ke = sep;
        while (ke > i && (s[ke - 1] == ' ' || s[ke - 1] == '\t')) ke--;
        out.add(i, ke, Tok::Key);
        value(out, s, sep + 1, n, yaml);
    } else {
        value(out, s, i, n, yaml);
    }
    return kNone;
}

// ── Markdown ──

void md_inline(Out& out, std::string_view s, size_t i, size_t n) {
    while (i < n) {
        char c = s[i];
        if (c == '`') {
            size_t e = s.find('`', i + 1);
            e = e == std::string_view::npos ? n : e + 1;
            out.add(i, e, Tok::Code);
            i = e;
        } else if ((c == '*' || c == '_') && i + 1 < n && s[i + 1] != ' ') {
            bool strong = i + 1 < n && s[i + 1] == c;
            std::string mark = strong ? std::string(2, c) : std::string(1, c);
            size_t p = s.find(mark, i + mark.size());
            if (p == std::string_view::npos || p == i + mark.size() || (c == '_' && i > 0 && std::isalnum((unsigned char)s[i - 1]))) {
                i += mark.size();
                continue;
            }
            out.add(i, p + mark.size(), Tok::Emph);
            i = p + mark.size();
        } else if (c == '[') {
            size_t close = s.find(']', i + 1);
            if (close != std::string_view::npos && close + 1 < n && s[close + 1] == '(') {
                size_t e = s.find(')', close);
                e = e == std::string_view::npos ? n : e + 1;
                out.add(i, e, Tok::Link);
                i = e;
            } else {
                i++;
            }
        } else if (starts(s, i, "http://") || starts(s, i, "https://")) {
            size_t e = i;
            while (e < n && s[e] != ' ' && s[e] != ')' && s[e] != '>') e++;
            out.add(i, e, Tok::Link);
            i = e;
        } else {
            i++;
        }
    }
}

uint8_t md_line(std::string_view s, uint8_t state, std::vector<Span>& v) {
    Out out{v};
    size_t n = s.size(), i = 0;
    while (i < n && i < 3 && s[i] == ' ') i++;
    bool fence = starts(s, i, "```") || starts(s, i, "~~~");
    if (state == kFence) {
        out.add(0, n, Tok::Code);
        return fence ? kNone : kFence;
    }
    if (fence) {
        out.add(0, n, Tok::Code);
        return kFence;
    }
    if (i < n && s[i] == '#') {
        out.add(i, n, Tok::Section);
        return kNone;
    }
    if (i < n && s[i] == '>') {
        out.add(i, i + 1, Tok::Meta);
        md_inline(out, s, i + 1, n);
        return kNone;
    }
    // A list marker: "- ", "* ", "+ ", "1. "
    if (i + 1 < n && (s[i] == '-' || s[i] == '*' || s[i] == '+') && s[i + 1] == ' ') {
        out.add(i, i + 1, Tok::Meta);
        i += 2;
    } else {
        size_t k = i;
        while (k < n && std::isdigit((unsigned char)s[k])) k++;
        if (k > i && k + 1 < n && (s[k] == '.' || s[k] == ')') && s[k + 1] == ' ') {
            out.add(i, k + 1, Tok::Meta);
            i = k + 2;
        }
    }
    md_inline(out, s, i, n);
    return kNone;
}

// ── diff ──

uint8_t diff_line(std::string_view s, std::vector<Span>& v) {
    Out out{v};
    size_t n = s.size();
    if (starts(s, 0, "+++") || starts(s, 0, "---") || starts(s, 0, "diff ") || starts(s, 0, "index ") ||
        starts(s, 0, "Index:") || starts(s, 0, "====") || starts(s, 0, "\\ "))
        out.add(0, n, Tok::Meta);
    else if (starts(s, 0, "@@")) out.add(0, n, Tok::Hunk);
    else if (n && s[0] == '+') out.add(0, n, Tok::Added);
    else if (n && s[0] == '-') out.add(0, n, Tok::Removed);
    return kNone;
}

std::string lower(std::string s) {
    for (char& c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}

}  // namespace

std::string lang_for_path(const std::string& path, std::string_view first_line) {
    std::string base = lower(vfs::basename(path));
    std::string ext = vfs::extension(path);
    if (ext == ".json" || ext == ".jsonc" || ext == ".json5" || ext == ".har" || ext == ".ipynb") return "json";
    if (ext == ".ini" || ext == ".cfg" || ext == ".conf" || ext == ".toml" || ext == ".properties" ||
        ext == ".editorconfig" || base == ".gitconfig")
        return "ini";
    if (ext == ".yaml" || ext == ".yml") return "yaml";
    if (ext == ".lua") return "lua";
    if (ext == ".py" || ext == ".pyw" || ext == ".pyi") return "python";
    if (ext == ".js" || ext == ".mjs" || ext == ".cjs" || ext == ".ts" || ext == ".tsx" || ext == ".jsx" ||
        ext == ".mts")
        return "js";
    if (ext == ".c" || ext == ".h" || ext == ".cpp" || ext == ".hpp" || ext == ".cc" || ext == ".cxx" ||
        ext == ".hh" || ext == ".hxx" || ext == ".inl" || ext == ".m" || ext == ".mm" || ext == ".glsl" ||
        ext == ".java" || ext == ".cs" || ext == ".rs" || ext == ".go" || ext == ".swift" || ext == ".kt")
        return "c";
    if (ext == ".md" || ext == ".markdown" || ext == ".mdx") return "markdown";
    if (ext == ".sh" || ext == ".bash" || ext == ".zsh" || ext == ".nxsh" || base == ".bashrc" ||
        base == ".profile" || base == "makefile" || ext == ".mk")
        return "shell";
    if (ext == ".diff" || ext == ".patch") return "diff";
    if (first_line.substr(0, 2) == "#!") {
        if (first_line.find("python") != std::string_view::npos) return "python";
        if (first_line.find("node") != std::string_view::npos) return "js";
        if (first_line.find("lua") != std::string_view::npos) return "lua";
        if (first_line.find("sh") != std::string_view::npos) return "shell";
    }
    return "text";
}

std::string lang_name(const std::string& lang) {
    if (lang == "json") return "JSON";
    if (lang == "ini") return "INI";
    if (lang == "yaml") return "YAML";
    if (lang == "lua") return "Lua";
    if (lang == "python") return "Python";
    if (lang == "js") return "JavaScript";
    if (lang == "c") return "C/C++";
    if (lang == "markdown") return "Markdown";
    if (lang == "shell") return "Shell";
    if (lang == "diff") return "Diff";
    return "Plain text";
}

uint8_t line(const std::string& lang, std::string_view s, uint8_t state, std::vector<Span>& out) {
    if (lang == "c") return code_line(spec_c(), s, state, out);
    if (lang == "js") return code_line(spec_js(), s, state, out);
    if (lang == "lua") return code_line(spec_lua(), s, state, out);
    if (lang == "python") return code_line(spec_python(), s, state, out);
    if (lang == "shell") return code_line(spec_shell(), s, state, out);
    if (lang == "json") return json_line(s, state, out);
    if (lang == "ini") return ini_line(s, false, out);
    if (lang == "yaml") return ini_line(s, true, out);
    if (lang == "markdown") return md_line(s, state, out);
    if (lang == "diff") return diff_line(s, out);
    return kNone;
}

}  // namespace oc::syntax
