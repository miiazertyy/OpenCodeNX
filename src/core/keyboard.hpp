// keyboard.hpp — what the built-in keyboard types, apart from how it looks:
// layouts (built-in and JSON files), long-press accents, upper case, a text
// editor with a cursor and a selection, and composing Korean syllables and
// Japanese kana as letters are typed. The console UI draws it (ui/osk.cpp).
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "json.hpp"

namespace oc::kb {

enum class Action {
    Char,        // types `out` (or `shift` with shift on)
    Shift, Backspace, Enter, Space,
    Symbols,     // the symbol pages (123 / #+=)
    Letters,     // back to the letters (ABC)
    NextLayout,  // the next enabled layout
    Hide,        // hides the keyboard
    Tab, Esc, Ctrl, Left, Right, Up, Down,
    Kana,        // hiragana ↔ katakana (Japanese)
};

struct Key {
    std::string label;               // shown on the key; empty: `out`
    std::string out;                 // typed
    std::string shift;               // typed with shift; empty: upper(out)
    std::vector<std::string> more;   // long-press alternatives; empty: accents_for(out)
    Action action = Action::Char;
    float w = 1.0f;                  // width, in keys
    std::string shown(bool shifted) const;
    std::string typed(bool shifted) const;
};

struct Layout {
    std::string id, name;            // "fr-azerty", "Français (AZERTY)"
    std::vector<std::vector<Key>> rows;   // the letter rows; shift, backspace and the bottom row are added around them
    std::string currency = "$";      // first currency on the symbol page
    std::string compose;             // "" | "hangul" | "kana"
    std::string space = "space";     // the space bar's label
    bool custom = false;             // from /switch/OpenCodeNX/keyboards
};

const std::vector<Layout>& builtin_layouts();
// The layout that suits a console language ("fr", "en-GB", "ja"...).
std::string layout_for_language(const std::string& lang);
// The layout with that id among the built-in and custom ones (nullptr: none).
const Layout* find_layout(const std::string& id, const std::vector<Layout>& custom);

// The two symbol pages (as on a phone) for a layout's currency.
std::vector<std::vector<Key>> symbol_page(int page, const std::string& currency);
// Keys for code: Tab, Esc, Ctrl, arrows and the brackets and signs shells need.
const std::vector<Key>& code_row();

// A layout from JSON:
//   {"id": "my-qwerty", "name": "My QWERTY", "currency": "€",
//    "rows": [["q","w",...], ["a",...], [{"out":"z","more":["ž"]}, ...]]}
// A key is a string or {"out", "label", "shift", "more", "w"}.
bool parse_layout(const Json& j, Layout& out, std::string* err);
// Every *.json in dir; problems go to errors ("file: what is wrong").
std::vector<Layout> load_custom(const std::string& dir, std::vector<std::string>* errors);

// Long-press alternatives for a character: é è ê ë… for e. Empty: none.
std::vector<std::string> accents_for(const std::string& ch);
// Upper case for Latin, Greek and Cyrillic letters (others unchanged).
std::string upper(const std::string& s);

// ── Text with a cursor ──
// Offsets are bytes, always on character boundaries.
class Editor {
public:
    static constexpr size_t npos = (size_t)-1;
    std::string text;
    size_t cur = 0;
    size_t anchor = npos;            // the other end of the selection, npos: none
    uint64_t rev = 0;                // goes up with every change to the text
    size_t changed_from = npos;      // the first byte changed since a reader reset it

    void set(const std::string& t);  // the cursor goes to the end; history cleared
    void clear() { set(""); }
    bool empty() const { return text.empty(); }
    bool has_selection() const { return anchor != npos && anchor != cur; }
    std::pair<size_t, size_t> selection() const;   // [start, end)
    std::string selected() const;
    void select_all();
    void collapse() { anchor = npos; }

    void insert(const std::string& s);   // replaces the selection
    void backspace();                    // the selection, or the character before
    void del();                          // the selection, or the character after
    void left(bool select = false);
    void right(bool select = false);
    void word_left(bool select = false);
    void word_right(bool select = false);
    void home(bool select = false);      // start of the line
    void end(bool select = false);       // end of the line
    void up(bool select = false);        // the line above, same column
    void down(bool select = false);
    void move_to(size_t pos, bool select = false);

    bool undo();
    bool redo();

    // The word the cursor ends ("hel" in "say hel|"): letters, digits and the
    // characters in `extra` (for "@path/to" or "/command").
    std::string word_before(const std::string& extra = "") const;
    // Replaces word_before(extra) with w (a suggestion).
    void replace_word(const std::string& w, const std::string& extra = "");

    // Composition: typing a letter in a layout that composes (Korean jamo
    // into syllables, romaji into kana) instead of insert().
    void compose(const std::string& s, const std::string& mode, bool katakana);
    // Backspace that takes a Korean syllable apart one letter at a time.
    void compose_backspace(const std::string& mode);

private:
    void snapshot();
    std::vector<std::pair<std::string, size_t>> undo_, redo_;
    int64_t last_snap_ = 0;
};

// ── Korean (2-set) ──
// The text that replaces `prev` (one character, or "") when `jamo` is typed
// after it: "가" + "ㄴ" → "간", "간" + "ㅏ" → "가나".
std::string hangul_add(const std::string& prev, const std::string& jamo);
// prev with its last letter taken off ("간" → "가", "가" → "ㄱ", "ㄱ" → "").
std::string hangul_remove(const std::string& prev);

// ── Japanese romaji ──
// Converts the romaji at the end of `tail` (lowercase ASCII letters) as far
// as it can: "ka" → "か", "kk" → "っk", "n" + "t" → "んt". Returns the kana
// and leaves in `rest` the letters still waiting for a vowel.
std::string romaji_to_kana(const std::string& tail, std::string& rest, bool katakana);

// ── Word suggestions ──
// Words seen in your prompts and the chat, most used first.
class WordBank {
public:
    void add_text(const std::string& text);
    std::vector<std::string> complete(const std::string& prefix, size_t max = 3) const;
    size_t size() const { return words_.size(); }
private:
    std::unordered_map<std::string, int> words_;   // word, times seen
};

}  // namespace oc::kb
