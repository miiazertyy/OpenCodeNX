// nxsh_ast.hpp — words, tokens and the syntax tree of nxsh (internal).
#pragma once
#include <memory>
#include <string>
#include <vector>

namespace oc::nxsh {

// A word is a list of segments: unquoted text (expandable), double-quoted text
// (expandable, not split) and literal text (single quotes, escapes).
struct Seg {
    std::string text;
    char quote = 0;        // 0 unquoted, '\'' single, '"' double, '\\' escaped,
                           // '<' or '>' process substitution (text is the command)
    bool literal = false;  // no expansion at all
};

struct Word {
    std::vector<Seg> segs;
    // NAME=( ... ): the array literal's items.
    bool is_array = false;
    std::vector<Word> items;
    std::string raw() const {
        std::string s;
        for (auto& g : segs) s += g.text;
        return s;
    }
    bool unquoted_plain() const { return segs.size() == 1 && segs[0].quote == 0 && !segs[0].literal && !is_array; }
    bool any_quoted() const {
        for (auto& g : segs)
            if (g.quote || g.literal) return true;
        return false;
    }
};

struct Redir {
    int fd = 1;
    std::string op;      // > >> < >& &> &>> << <<<
    Word target;
    int dup = -1;        // N>&M
    bool close = false;  // N>&-
    bool clobber = false;   // >| (writes even with set -C)
    // Here-documents.
    std::string body;
    bool expand = true;
};

struct Assign {
    std::string name;
    std::string sub;          // a[sub]=v
    bool has_sub = false;
    bool append = false;      // +=
    Word value;               // value.is_array for a=( ... )
};

struct CondE {
    enum Kind { Word1, Unary, Binary, And, Or, Not } kind = Word1;
    std::string op;
    Word a, b;
    std::unique_ptr<CondE> l, r;
};

struct Node {
    enum Kind { Simple, Pipeline, AndOr, List, If, For, While, Group, Case, Func, Cond, Arith } kind;
    explicit Node(Kind k) : kind(k) {}
    int line = 0;
    // Simple
    std::vector<Word> words;
    std::vector<Assign> assigns;
    std::vector<Redir> redirs;
    // Pipeline / AndOr / List
    std::vector<std::unique_ptr<Node>> kids;
    std::vector<std::string> ops;   // AndOr: "&&" / "||"; Case: ";;" ";&" ";;&"
    std::vector<bool> bg;           // List: run in the background (&)
    bool negate = false;            // Pipeline: !   Group: subshell ( )
    bool timed = false;             // Pipeline: time
    // If: kids = cond0, body0, cond1, body1, ..., [else]
    bool has_else = false;
    // For: `for var in items`, or `for (( init; cond; step ))`
    std::string var;
    std::vector<Word> items;
    bool has_in = false;
    bool arith_for = false;
    std::string a_init, a_cond, a_step;
    // While
    bool until = false;
    // Case: words[0] is the subject, pats[i] the patterns of kids[i]
    std::vector<std::vector<Word>> pats;
    // Func: var is the name
    std::shared_ptr<Node> body;
    // Cond
    std::unique_ptr<CondE> cond;
    // Arith: the expression
    std::string text;
};

using NodeP = std::unique_ptr<Node>;

// The text inside ${x:-word} as one word (quotes and escapes processed).
Word lex_word(const std::string& text, bool dq);

// Parses a script. On error returns null and sets `err`.
std::shared_ptr<Node> parse_script(const std::string& script, std::string& err);

// The ')' matching the '(' at s[open]; quotes, nesting, comments and
// here-documents (when `cmd`) are respected. npos if there is none.
size_t match_paren(const std::string& s, size_t open, bool cmd = true);
// The '}' matching the '{' at s[open] (for ${...}).
size_t match_brace(const std::string& s, size_t open);

// Shell pattern matching (case, [[ == ]], ${v#pat}): * ? [..] [!..] [[:alpha:]]
// and \ escapes. `*` matches '/' too.
bool pattern_match(const std::string& pat, const std::string& s, bool icase = false);
bool pattern_has_magic(const std::string& pat);   // unescaped * ? [

bool valid_name(const std::string& s);

// Single-quotes a string for re-reading by the shell when needed.
std::string shell_quote(const std::string& s);

}  // namespace oc::nxsh
