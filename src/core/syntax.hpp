// syntax.hpp — colours code for the console's editor, a line at a time.
//
// Small hand-written scanners, one per family of languages: they know
// comments, strings, numbers, keywords and a few things of their own (JSON
// keys, INI sections, Markdown headings, diff lines). Good enough to read
// code by, cheap enough to run on every visible line of every frame.
#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace oc::syntax {

enum class Tok : uint8_t {
    Text,
    Keyword,   // if, return, local, def
    Type,      // int, string, builtins
    Literal,   // true, false, null, nil, None
    String,
    Number,
    Comment,
    Key,       // a JSON key, an INI or YAML key, a shell variable
    Section,   // [section] in INI, a Markdown heading
    Code,      // Markdown `code` and fences
    Emph,      // Markdown **bold** and *emphasis*
    Link,      // Markdown [links](...)
    Added,     // diff
    Removed,
    Hunk,      // @@ -1,3 +1,4 @@
    Meta,      // #include, @decorator, diff headers
};

struct Span {
    uint32_t start = 0, len = 0;
    Tok tok = Tok::Text;
};

// "json", "ini", "yaml", "lua", "python", "js", "c", "markdown", "shell",
// "diff" or "text", from the file name; `first_line` helps files with no
// extension ("#!/bin/sh").
std::string lang_for_path(const std::string& path, std::string_view first_line = {});
// The name shown in the editor's status line: "JSON", "C/C++", "Plain text".
std::string lang_name(const std::string& lang);

// Colours one line (without its newline). `state` is what was still open at
// the end of the line before (a block comment, a long string, a code fence),
// 0 for nothing; the state at the end of this line is returned. The spans
// are in order and don't overlap; what they don't cover is plain text.
uint8_t line(const std::string& lang, std::string_view s, uint8_t state, std::vector<Span>& out);

}  // namespace oc::syntax
