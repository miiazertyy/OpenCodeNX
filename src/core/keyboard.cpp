// keyboard.cpp — see keyboard.hpp.
#include "keyboard.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <map>
#include <unordered_map>

#include "util.hpp"
#include "vfs.hpp"

namespace oc::kb {

namespace {

std::vector<std::string> chars(const std::string& s) {
    std::vector<std::string> out;
    size_t i = 0;
    while (i < s.size()) {
        size_t st = i;
        utf8_next(s, i);
        out.push_back(s.substr(st, i - st));
    }
    return out;
}

// A row from a string of characters ("qwertyuiop").
std::vector<Key> row(const std::string& s) {
    std::vector<Key> r;
    for (const auto& c : chars(s)) {
        Key k;
        k.out = c;
        r.push_back(k);
    }
    return r;
}

// A row where some keys type something else with shift: "ı:I i:İ".
std::vector<Key> row_shift(const std::string& s, const std::map<std::string, std::string>& shift) {
    std::vector<Key> r = row(s);
    for (auto& k : r) {
        auto it = shift.find(k.out);
        if (it != shift.end()) k.shift = it->second;
    }
    return r;
}

Layout make(const std::string& id, const std::string& name, std::vector<std::vector<Key>> rows, const std::string& cur = "$") {
    Layout l;
    l.id = id;
    l.name = name;
    l.rows = std::move(rows);
    l.currency = cur;
    return l;
}

Key special(const std::string& label, Action a, float w = 1.0f, const std::string& out = "") {
    Key k;
    k.label = label;
    k.action = a;
    k.w = w;
    k.out = out;
    return k;
}

size_t prev_char(const std::string& s, size_t i) {
    if (i == 0) return 0;
    i--;
    while (i > 0 && ((unsigned char)s[i] & 0xC0) == 0x80) i--;
    return i;
}

size_t next_char(const std::string& s, size_t i) {
    if (i >= s.size()) return s.size();
    i++;
    while (i < s.size() && ((unsigned char)s[i] & 0xC0) == 0x80) i++;
    return i;
}

bool word_char(const std::string& s, size_t i, const std::string& extra) {
    unsigned char c = (unsigned char)s[i];
    if (c >= 0x80) return true;   // letters of other scripts
    if (std::isalnum(c) || c == '_') return true;
    return extra.find((char)c) != std::string::npos;
}

uint32_t upper_cp(uint32_t c) {
    if (c >= 'a' && c <= 'z') return c - 32;
    if (c >= 0xE0 && c <= 0xFE && c != 0xF7) return c - 32;              // à…þ
    if (c == 0xFF) return 0x178;                                            // ÿ
    if (c >= 0x100 && c <= 0x17F) {                                         // Latin Extended-A, in pairs
        if (c == 0x131) return 'I';
        if (c == 0x138 || c == 0x149 || c == 0x17F) return c;
        bool odd_pairs = (c >= 0x139 && c <= 0x148) || (c >= 0x179 && c <= 0x17E);
        if (odd_pairs) return (c % 2 == 0) ? c - 1 : c;
        return (c % 2 == 1) ? c - 1 : c;
    }
    if (c >= 0x3B1 && c <= 0x3C9 && c != 0x3C2) return c - 32;             // α…ω
    if (c == 0x3C2) return 0x3A3;                                           // ς → Σ
    switch (c) {                                                            // Greek with tonos
        case 0x3AC: return 0x386; case 0x3AD: return 0x388; case 0x3AE: return 0x389; case 0x3AF: return 0x38A;
        case 0x3CC: return 0x38C; case 0x3CD: return 0x38E; case 0x3CE: return 0x38F;
        case 0x3CA: return 0x3AA; case 0x3CB: return 0x3AB;
        default: break;
    }
    if (c >= 0x430 && c <= 0x44F) return c - 32;                            // а…я
    if (c >= 0x450 && c <= 0x45F) return c - 80;                            // ѐ…џ
    if (c == 0x491) return 0x490;                                           // ґ
    return c;
}

}  // namespace

std::string upper(const std::string& s) {
    std::string out;
    size_t i = 0;
    while (i < s.size()) utf8_append(out, upper_cp(utf8_next(s, i)));
    return out;
}

std::string Key::shown(bool shifted) const {
    if (!label.empty()) return label;
    return typed(shifted);
}

std::string Key::typed(bool shifted) const {
    if (!shifted) return out;
    return shift.empty() ? upper(out) : shift;
}

// ─────────────────────────────── layouts ───────────────────────────────

const std::vector<Layout>& builtin_layouts() {
    static const std::vector<Layout> all = [] {
        std::vector<Layout> v;
        v.push_back(make("en-us", "English (US)", {row("qwertyuiop"), row("asdfghjkl"), row("zxcvbnm")}));
        v.push_back(make("en-gb", "English (UK)", {row("qwertyuiop"), row("asdfghjkl"), row("zxcvbnm")}, "£"));
        v.push_back(make("fr-azerty", "Français (AZERTY)", {row("azertyuiop"), row("qsdfghjklm"), row("wxcvbn'")}, "€"));
        v.push_back(make("de-qwertz", "Deutsch (QWERTZ)", {row("qwertzuiopü"), row("asdfghjklöä"), row("yxcvbnm")}, "€"));
        v.push_back(make("ch-qwertz", "Schweiz (QWERTZ)", {row("qwertzuiopü"), row("asdfghjklöä"), row("yxcvbnm")}, "CHF"));
        v.push_back(make("es", "Español", {row("qwertyuiop"), row("asdfghjklñ"), row("zxcvbnm")}, "€"));
        v.push_back(make("it", "Italiano", {row("qwertyuiop"), row("asdfghjkl"), row("zxcvbnm")}, "€"));
        v.push_back(make("pt", "Português", {row("qwertyuiop"), row("asdfghjklç"), row("zxcvbnm")}, "€"));
        v.push_back(make("sv", "Svenska / Suomi", {row("qwertyuiopå"), row("asdfghjklöä"), row("zxcvbnm")}, "kr"));
        v.push_back(make("no", "Norsk / Dansk", {row("qwertyuiopå"), row("asdfghjkløæ"), row("zxcvbnm")}, "kr"));
        v.push_back(make("pl", "Polski", {row("qwertyuiop"), row("asdfghjkl"), row("zxcvbnm")}, "zł"));
        v.push_back(make("tr", "Türkçe (Q)", {row_shift("qwertyuıopğü", {{"ı", "I"}}), row_shift("asdfghjklşi", {{"i", "İ"}}), row("zxcvbnmöç")}, "₺"));
        v.push_back(make("dvorak", "Dvorak", {row("',.pyfgcrl"), row("aoeuidhtns"), row(";qjkxbmwvz")}));
        v.push_back(make("colemak", "Colemak", {row("qwfpgjluy;"), row("arstdhneio"), row("zxcvbkm")}));
        v.push_back(make("ru", "Русский", {row("йцукенгшщзх"), row("фывапролджэ"), row("ячсмитьбю")}, "₽"));
        v.push_back(make("uk", "Українська", {row("йцукенгшщзхї"), row("фівапролджє"), row("ячсмитьбю")}, "₴"));
        v.push_back(make("el", "Ελληνικά", {row("ςερτυθιοπ"), row("ασδφγηξκλ"), row("ζχψωβνμ")}, "€"));
        // The space bar's word, in each language.
        const std::pair<const char*, const char*> spaces[] = {
            {"fr-azerty", "espace"}, {"es", "espacio"}, {"it", "spazio"}, {"pt", "espaço"}, {"sv", "mellanslag"},
            {"no", "mellomrom"}, {"pl", "spacja"}, {"tr", "boşluk"}, {"ru", "пробел"}, {"uk", "пробіл"}, {"el", "κενό"},
            {"de-qwertz", "Leerzeichen"}, {"ch-qwertz", "Leerzeichen"}};
        for (auto& l : v)
            for (const auto& sp : spaces)
                if (l.id == sp.first) l.space = sp.second;
        // Korean 2-set: shift types the doubled consonants and ㅒ ㅖ.
        Layout ko = make("ko", "한국어 (2벌식)",
                         {row_shift("ㅂㅈㄷㄱㅅㅛㅕㅑㅐㅔ", {{"ㅂ", "ㅃ"}, {"ㅈ", "ㅉ"}, {"ㄷ", "ㄸ"}, {"ㄱ", "ㄲ"}, {"ㅅ", "ㅆ"}, {"ㅐ", "ㅒ"}, {"ㅔ", "ㅖ"}}),
                          row("ㅁㄴㅇㄹㅎㅗㅓㅏㅣ"), row("ㅋㅌㅊㅍㅠㅜㅡ")}, "₩");
        for (auto& r : ko.rows)
            for (auto& k : r)
                if (k.shift.empty()) k.shift = k.out;   // no upper case
        ko.compose = "hangul";
        ko.space = "스페이스";
        v.push_back(ko);
        Layout ja = make("ja", "日本語 (ローマ字)", {row("qwertyuiop"), row("asdfghjkl"), row("zxcvbnm-")}, "¥");
        ja.compose = "kana";
        ja.space = "空白";
        v.push_back(ja);
        return v;
    }();
    return all;
}

std::string layout_for_language(const std::string& lang) {
    std::string l = to_lower(lang);
    auto is = [&](const char* p) { return l == p || starts_with(l, std::string(p) + "-"); };
    if (l == "en-gb") return "en-gb";
    if (is("fr")) return l == "fr-ca" ? "en-us" : "fr-azerty";
    if (is("de")) return "de-qwertz";
    if (is("es")) return "es";
    if (is("it")) return "it";
    if (is("pt")) return "pt";
    if (is("ru")) return "ru";
    if (is("ko")) return "ko";
    if (is("ja")) return "ja";
    return "en-us";
}

const Layout* find_layout(const std::string& id, const std::vector<Layout>& custom) {
    for (const auto& l : custom)
        if (l.id == id) return &l;
    for (const auto& l : builtin_layouts())
        if (l.id == id) return &l;
    return nullptr;
}

std::vector<std::vector<Key>> symbol_page(int page, const std::string& currency) {
    if (page == 0) {
        std::vector<Key> mid = row("-/:;()");
        Key cur;
        cur.out = currency.empty() ? "$" : currency;
        mid.push_back(cur);
        for (const auto& k : row("&@\"")) mid.push_back(k);
        return {row("1234567890"), mid, row(".,?!'")};
    }
    return {row("[]{}#%^*+="), row("_\\|~<>€£¥•"), row(".,?!'")};
}

const std::vector<Key>& code_row() {
    static const std::vector<Key> r = [] {
        std::vector<Key> v;
        v.push_back(special("Tab", Action::Tab, 1.3f));
        v.push_back(special("Esc", Action::Esc, 1.3f));
        v.push_back(special("Ctrl", Action::Ctrl, 1.3f));
        v.push_back(special("←", Action::Left));
        v.push_back(special("→", Action::Right));
        v.push_back(special("↑", Action::Up));
        v.push_back(special("↓", Action::Down));
        for (const auto& k : row("{}[]()<>|~`$/\\")) v.push_back(k);
        return v;
    }();
    return r;
}

bool parse_layout(const Json& j, Layout& out, std::string* err) {
    auto fail = [&](const std::string& m) { if (err) *err = m; return false; };
    if (!j.is_object()) return fail("a layout is a JSON object");
    Layout l;
    l.id = trim(j["id"].str());
    l.name = trim(j["name"].str());
    if (l.id.empty() || l.id.size() > 40) return fail("\"id\" is missing or too long");
    for (char c : l.id)
        if (!std::isalnum((unsigned char)c) && c != '-' && c != '_') return fail("\"id\" uses letters, digits, - and _ only");
    if (l.name.empty()) l.name = l.id;
    l.currency = j["currency"].str("$");
    l.compose = j["compose"].str("");
    if (!l.compose.empty() && l.compose != "hangul" && l.compose != "kana") return fail("\"compose\" is \"hangul\" or \"kana\"");
    if (j.has("space")) l.space = j["space"].str("space");
    if (!j["rows"].is_array() || j["rows"].empty()) return fail("\"rows\" lists the letter rows");
    if (j["rows"].size() > 5) return fail("at most 5 rows");
    for (const auto& r : j["rows"].elements()) {
        std::vector<Key> keys;
        if (r.is_string()) keys = row(r.str());
        else if (r.is_array()) {
            for (const auto& k : r.elements()) {
                Key key;
                if (k.is_string()) key.out = k.str();
                else if (k.is_object()) {
                    key.out = k["out"].str();
                    key.label = k["label"].str();
                    key.shift = k["shift"].str();
                    key.w = (float)std::clamp(k["w"].number(1.0), 0.5, 4.0);
                    for (const auto& m : k["more"].elements())
                        if (m.is_string() && !m.str().empty()) key.more.push_back(m.str());
                } else return fail("a key is a string or an object");
                if (key.out.empty()) return fail("a key types nothing");
                if (key.out.size() > 32) return fail("a key types at most 32 bytes");
                keys.push_back(key);
            }
        } else return fail("a row is a string or a list of keys");
        if (keys.empty()) return fail("a row is empty");
        if (keys.size() > 14) return fail("at most 14 keys in a row");
        l.rows.push_back(std::move(keys));
    }
    l.custom = true;
    out = std::move(l);
    return true;
}

std::vector<Layout> load_custom(const std::string& dir, std::vector<std::string>* errors) {
    std::vector<Layout> out;
    std::vector<vfs::Entry> entries;
    if (!vfs::list_dir(dir, entries)) return out;
    std::sort(entries.begin(), entries.end(), [](const vfs::Entry& a, const vfs::Entry& b) { return a.name < b.name; });
    for (const auto& e : entries) {
        if (e.is_dir || !ends_with(to_lower(e.name), ".json")) continue;
        std::string text, err;
        Layout l;
        if (!vfs::read_file(dir + "/" + e.name, text, 256 * 1024)) {
            if (errors) errors->push_back(e.name + ": can't read it");
            continue;
        }
        Json j = Json::parse_or(text, Json());
        if (j.is_null()) { if (errors) errors->push_back(e.name + ": not valid JSON"); continue; }
        if (!parse_layout(j, l, &err)) { if (errors) errors->push_back(e.name + ": " + err); continue; }
        out.push_back(std::move(l));
    }
    return out;
}

std::vector<std::string> accents_for(const std::string& ch) {
    static const std::unordered_map<std::string, std::string> m = {
        {"a", "à á â ä æ ã å ā ą"}, {"c", "ç ć č"}, {"d", "ď ð"}, {"e", "è é ê ë ē ė ę ě"},
        {"g", "ğ"}, {"i", "î ï í ī į ì ı"}, {"l", "ł ľ"}, {"n", "ñ ń ň"}, {"o", "ô ö ò ó œ ø ō õ ő"},
        {"r", "ř"}, {"s", "ß ś š ş"}, {"t", "ť þ"}, {"u", "û ü ù ú ū ů ű"}, {"y", "ÿ ý"}, {"z", "ž ź ż"},
        {"е", "ё"}, {"ь", "ъ"}, {"г", "ґ"}, {"и", "і ї"}, {"у", "ў"},
        {"α", "ά"}, {"ε", "έ"}, {"η", "ή"}, {"ι", "ί ϊ ΐ"}, {"ο", "ό"}, {"υ", "ύ ϋ ΰ"}, {"ω", "ώ"},
        {".", "… · •"}, {"-", "– — _"}, {"'", "‘ ’ ` ´"}, {"\"", "“ ” „ « »"}, {"?", "¿"}, {"!", "¡"},
        {"$", "€ £ ¥ ¢ ₩ ₽"}, {"0", "° ∅"}, {"1", "¹ ½ ⅓ ¼"}, {"2", "² ⅔"}, {"3", "³ ¾"},
        {"/", "\\ ÷"}, {"*", "× ·"}, {"=", "≠ ≈ ≤ ≥"}, {"<", "≤ « ←"}, {">", "≥ » →"}, {"%", "‰"}, {"&", "§"},
    };
    auto it = m.find(ch);
    std::vector<std::string> out;
    bool up = false;
    if (it == m.end()) {
        // An upper-case letter: the upper-case accents.
        for (const auto& kv : m)
            if (upper(kv.first) == ch && kv.first != ch) { it = m.find(kv.first); up = true; break; }
        if (it == m.end()) return out;
    }
    for (const auto& a : split(it->second, ' ', false)) out.push_back(up ? upper(a) : a);
    return out;
}

// ─────────────────────────────── editor ───────────────────────────────

void Editor::set(const std::string& t) {
    text = t;
    rev++;
    changed_from = 0;
    cur = text.size();
    anchor = npos;
    undo_.clear();
    redo_.clear();
    last_snap_ = 0;
}

std::pair<size_t, size_t> Editor::selection() const {
    if (!has_selection()) return {cur, cur};
    return {std::min(cur, anchor), std::max(cur, anchor)};
}

std::string Editor::selected() const {
    auto s = selection();
    return text.substr(s.first, s.second - s.first);
}

void Editor::select_all() {
    anchor = 0;
    cur = text.size();
}

// Typing groups into one undo step until a pause of a second.
void Editor::snapshot() {
    int64_t now = now_ms();
    if (now - last_snap_ > 1000 || undo_.empty()) {
        undo_.emplace_back(text, cur);
        // At most 100 steps and 24 MB: a big file keeps fewer.
        size_t bytes = 0;
        for (const auto& u : undo_) bytes += u.first.size();
        while (undo_.size() > 1 && (undo_.size() > 100 || bytes > (24u << 20))) {
            bytes -= undo_.front().first.size();
            undo_.erase(undo_.begin());
        }
    }
    rev++;
    last_snap_ = now;
    redo_.clear();
}

void Editor::insert(const std::string& s) {
    snapshot();
    auto sel = selection();
    text.replace(sel.first, sel.second - sel.first, s);
    changed_from = std::min(changed_from, sel.first);
    cur = sel.first + s.size();
    anchor = npos;
}

void Editor::backspace() {
    if (has_selection()) { insert(""); return; }
    if (cur == 0) return;
    snapshot();
    size_t p = prev_char(text, cur);
    text.erase(p, cur - p);
    changed_from = std::min(changed_from, p);
    cur = p;
}

void Editor::del() {
    if (has_selection()) { insert(""); return; }
    if (cur >= text.size()) return;
    snapshot();
    text.erase(cur, next_char(text, cur) - cur);
    changed_from = std::min(changed_from, cur);
}

void Editor::move_to(size_t pos, bool select) {
    pos = std::min(pos, text.size());
    if (select) { if (anchor == npos) anchor = cur; }
    else anchor = npos;
    cur = pos;
    last_snap_ = 0;   // a new undo step after moving
}

void Editor::left(bool select) {
    if (!select && has_selection()) { move_to(selection().first); return; }
    move_to(prev_char(text, cur), select);
}

void Editor::right(bool select) {
    if (!select && has_selection()) { move_to(selection().second); return; }
    move_to(next_char(text, cur), select);
}

void Editor::word_left(bool select) {
    size_t p = cur;
    while (p > 0 && !word_char(text, prev_char(text, p), "")) p = prev_char(text, p);
    while (p > 0 && word_char(text, prev_char(text, p), "")) p = prev_char(text, p);
    move_to(p, select);
}

void Editor::word_right(bool select) {
    size_t p = cur;
    while (p < text.size() && !word_char(text, p, "")) p = next_char(text, p);
    while (p < text.size() && word_char(text, p, "")) p = next_char(text, p);
    move_to(p, select);
}

void Editor::home(bool select) {
    size_t p = cur;
    while (p > 0 && text[p - 1] != '\n') p--;
    move_to(p, select);
}

void Editor::end(bool select) {
    size_t p = cur;
    while (p < text.size() && text[p] != '\n') p++;
    move_to(p, select);
}

static size_t column_of(const std::string& t, size_t line_start, size_t pos) {
    size_t n = 0, i = line_start;
    while (i < pos) { utf8_next(t, i); n++; }
    return n;
}

static size_t advance_cols(const std::string& t, size_t i, size_t cols) {
    while (cols > 0 && i < t.size() && t[i] != '\n') { utf8_next(t, i); cols--; }
    return i;
}

void Editor::up(bool select) {
    size_t ls = cur;
    while (ls > 0 && text[ls - 1] != '\n') ls--;
    if (ls == 0) { move_to(0, select); return; }
    size_t col = column_of(text, ls, cur);
    size_t ps = ls - 1;
    while (ps > 0 && text[ps - 1] != '\n') ps--;
    move_to(advance_cols(text, ps, col), select);
}

void Editor::down(bool select) {
    size_t ls = cur;
    while (ls > 0 && text[ls - 1] != '\n') ls--;
    size_t col = column_of(text, ls, cur);
    size_t le = cur;
    while (le < text.size() && text[le] != '\n') le++;
    if (le >= text.size()) { move_to(text.size(), select); return; }
    move_to(advance_cols(text, le + 1, col), select);
}

bool Editor::undo() {
    if (undo_.empty()) return false;
    redo_.emplace_back(text, cur);
    text = undo_.back().first;
    rev++;
    changed_from = 0;
    cur = std::min(undo_.back().second, text.size());
    undo_.pop_back();
    anchor = npos;
    last_snap_ = 0;
    return true;
}

bool Editor::redo() {
    if (redo_.empty()) return false;
    undo_.emplace_back(text, cur);
    text = redo_.back().first;
    rev++;
    changed_from = 0;
    cur = std::min(redo_.back().second, text.size());
    redo_.pop_back();
    anchor = npos;
    last_snap_ = 0;
    return true;
}

std::string Editor::word_before(const std::string& extra) const {
    size_t p = cur;
    while (p > 0 && word_char(text, prev_char(text, p), extra)) p = prev_char(text, p);
    return text.substr(p, cur - p);
}

void Editor::replace_word(const std::string& w, const std::string& extra) {
    size_t n = word_before(extra).size();
    anchor = cur - n;
    insert(w);
}

void Editor::compose(const std::string& s, const std::string& mode, bool katakana) {
    if (has_selection() || mode.empty()) { insert(s); return; }
    if (mode == "hangul") {
        size_t p = prev_char(text, cur);
        std::string prev = cur > 0 ? text.substr(p, cur - p) : "";
        std::string rep = hangul_add(prev, s);
        if (rep == prev + s) { insert(s); return; }
        anchor = p;
        insert(rep);
        return;
    }
    if (mode == "kana") {
        // The romaji typed so far: the lowercase letters before the cursor.
        size_t p = cur;
        while (p > 0 && cur - p < 4 && text[p - 1] >= 'a' && text[p - 1] <= 'z') p--;
        std::string tail = text.substr(p, cur - p) + s;
        if (s == "-") {
            anchor = p;
            insert(text.substr(p, cur - p) + "ー");
            return;
        }
        std::string rest, kana = romaji_to_kana(tail, rest, katakana);
        anchor = p;
        insert(kana + rest);
        return;
    }
    insert(s);
}

void Editor::compose_backspace(const std::string& mode) {
    if (mode != "hangul" || has_selection() || cur == 0) { backspace(); return; }
    size_t p = prev_char(text, cur);
    std::string prev = text.substr(p, cur - p);
    std::string rep = hangul_remove(prev);
    anchor = p;
    insert(rep);
}

// ─────────────────────────────── Korean ───────────────────────────────

namespace {

const char* kCho[] = {"ㄱ", "ㄲ", "ㄴ", "ㄷ", "ㄸ", "ㄹ", "ㅁ", "ㅂ", "ㅃ", "ㅅ", "ㅆ", "ㅇ", "ㅈ", "ㅉ", "ㅊ", "ㅋ", "ㅌ", "ㅍ", "ㅎ"};
const char* kJung[] = {"ㅏ", "ㅐ", "ㅑ", "ㅒ", "ㅓ", "ㅔ", "ㅕ", "ㅖ", "ㅗ", "ㅘ", "ㅙ", "ㅚ", "ㅛ", "ㅜ", "ㅝ", "ㅞ", "ㅟ", "ㅠ", "ㅡ", "ㅢ", "ㅣ"};
const char* kJong[] = {"", "ㄱ", "ㄲ", "ㄳ", "ㄴ", "ㄵ", "ㄶ", "ㄷ", "ㄹ", "ㄺ", "ㄻ", "ㄼ", "ㄽ", "ㄾ", "ㄿ", "ㅀ", "ㅁ", "ㅂ", "ㅄ", "ㅅ", "ㅆ", "ㅇ", "ㅈ", "ㅊ", "ㅋ", "ㅌ", "ㅍ", "ㅎ"};

int index_of(const char* const* list, int n, const std::string& s) {
    for (int i = 0; i < n; i++)
        if (s == list[i]) return i;
    return -1;
}

struct Pair { const char* a; const char* b; const char* ab; };
const Pair kVowelPairs[] = {{"ㅗ", "ㅏ", "ㅘ"}, {"ㅗ", "ㅐ", "ㅙ"}, {"ㅗ", "ㅣ", "ㅚ"}, {"ㅜ", "ㅓ", "ㅝ"}, {"ㅜ", "ㅔ", "ㅞ"}, {"ㅜ", "ㅣ", "ㅟ"}, {"ㅡ", "ㅣ", "ㅢ"}};
const Pair kFinalPairs[] = {{"ㄱ", "ㅅ", "ㄳ"}, {"ㄴ", "ㅈ", "ㄵ"}, {"ㄴ", "ㅎ", "ㄶ"}, {"ㄹ", "ㄱ", "ㄺ"}, {"ㄹ", "ㅁ", "ㄻ"}, {"ㄹ", "ㅂ", "ㄼ"},
                            {"ㄹ", "ㅅ", "ㄽ"}, {"ㄹ", "ㅌ", "ㄾ"}, {"ㄹ", "ㅍ", "ㄿ"}, {"ㄹ", "ㅎ", "ㅀ"}, {"ㅂ", "ㅅ", "ㅄ"}};

std::string join_pair(const Pair* ps, size_t n, const std::string& a, const std::string& b) {
    for (size_t i = 0; i < n; i++)
        if (a == ps[i].a && b == ps[i].b) return ps[i].ab;
    return "";
}

bool split_pair(const Pair* ps, size_t n, const std::string& ab, std::string& a, std::string& b) {
    for (size_t i = 0; i < n; i++)
        if (ab == ps[i].ab) { a = ps[i].a; b = ps[i].b; return true; }
    return false;
}

std::string syllable(int l, int v, int t) {
    std::string out;
    utf8_append(out, 0xAC00 + (uint32_t)((l * 21 + v) * 28 + t));
    return out;
}

bool decompose(const std::string& s, int& l, int& v, int& t) {
    size_t i = 0;
    if (s.empty()) return false;
    uint32_t c = utf8_next(s, i);
    if (i != s.size() || c < 0xAC00 || c > 0xD7A3) return false;
    int x = (int)(c - 0xAC00);
    l = x / (21 * 28);
    v = (x / 28) % 21;
    t = x % 28;
    return true;
}

}  // namespace

std::string hangul_add(const std::string& prev, const std::string& j) {
    int jl = index_of(kCho, 19, j), jv = index_of(kJung, 21, j), jt = index_of(kJong, 28, j);
    if (jl < 0 && jv < 0) return prev + j;   // not a jamo
    int l, v, t;
    if (decompose(prev, l, v, t)) {
        if (jv >= 0) {
            if (t == 0) {
                std::string c = join_pair(kVowelPairs, 7, kJung[v], j);
                if (!c.empty()) return syllable(l, index_of(kJung, 21, c), 0);
                return prev + j;
            }
            // The final consonant moves to the new syllable.
            std::string a, b;
            if (split_pair(kFinalPairs, 11, kJong[t], a, b))
                return syllable(l, v, index_of(kJong, 28, a)) + syllable(index_of(kCho, 19, b), jv, 0);
            return syllable(l, v, 0) + syllable(index_of(kCho, 19, kJong[t]), jv, 0);
        }
        // A consonant.
        if (t == 0) return jt > 0 ? syllable(l, v, jt) : prev + j;
        std::string c = join_pair(kFinalPairs, 11, kJong[t], j);
        if (!c.empty()) return syllable(l, v, index_of(kJong, 28, c));
        return prev + j;
    }
    int pl = index_of(kCho, 19, prev), pv = index_of(kJung, 21, prev);
    if (pl >= 0 && jv >= 0) return syllable(pl, jv, 0);
    if (pv >= 0 && jv >= 0) {
        std::string c = join_pair(kVowelPairs, 7, prev, j);
        if (!c.empty()) return c;
    }
    return prev + j;
}

std::string hangul_remove(const std::string& prev) {
    int l, v, t;
    if (!decompose(prev, l, v, t)) {
        std::string a, b;
        if (split_pair(kVowelPairs, 7, prev, a, b)) return a;
        return "";
    }
    if (t > 0) {
        std::string a, b;
        if (split_pair(kFinalPairs, 11, kJong[t], a, b)) return syllable(l, v, index_of(kJong, 28, a));
        return syllable(l, v, 0);
    }
    std::string a, b;
    if (split_pair(kVowelPairs, 7, kJung[v], a, b)) return syllable(l, index_of(kJung, 21, a), 0);
    return kCho[l];
}

// ─────────────────────────────── Japanese ───────────────────────────────

namespace {

const std::unordered_map<std::string, std::string>& kana_table() {
    static const std::unordered_map<std::string, std::string> t = {
        {"a", "あ"}, {"i", "い"}, {"u", "う"}, {"e", "え"}, {"o", "お"},
        {"ka", "か"}, {"ki", "き"}, {"ku", "く"}, {"ke", "け"}, {"ko", "こ"},
        {"ga", "が"}, {"gi", "ぎ"}, {"gu", "ぐ"}, {"ge", "げ"}, {"go", "ご"},
        {"sa", "さ"}, {"si", "し"}, {"shi", "し"}, {"su", "す"}, {"se", "せ"}, {"so", "そ"},
        {"za", "ざ"}, {"zi", "じ"}, {"ji", "じ"}, {"zu", "ず"}, {"ze", "ぜ"}, {"zo", "ぞ"},
        {"ta", "た"}, {"ti", "ち"}, {"chi", "ち"}, {"tu", "つ"}, {"tsu", "つ"}, {"te", "て"}, {"to", "と"},
        {"da", "だ"}, {"di", "ぢ"}, {"du", "づ"}, {"de", "で"}, {"do", "ど"},
        {"na", "な"}, {"ni", "に"}, {"nu", "ぬ"}, {"ne", "ね"}, {"no", "の"},
        {"ha", "は"}, {"hi", "ひ"}, {"hu", "ふ"}, {"fu", "ふ"}, {"he", "へ"}, {"ho", "ほ"},
        {"ba", "ば"}, {"bi", "び"}, {"bu", "ぶ"}, {"be", "べ"}, {"bo", "ぼ"},
        {"pa", "ぱ"}, {"pi", "ぴ"}, {"pu", "ぷ"}, {"pe", "ぺ"}, {"po", "ぽ"},
        {"ma", "ま"}, {"mi", "み"}, {"mu", "む"}, {"me", "め"}, {"mo", "も"},
        {"ya", "や"}, {"yu", "ゆ"}, {"yo", "よ"},
        {"ra", "ら"}, {"ri", "り"}, {"ru", "る"}, {"re", "れ"}, {"ro", "ろ"},
        {"wa", "わ"}, {"wo", "を"}, {"nn", "ん"}, {"n'", "ん"},
        {"kya", "きゃ"}, {"kyu", "きゅ"}, {"kyo", "きょ"}, {"gya", "ぎゃ"}, {"gyu", "ぎゅ"}, {"gyo", "ぎょ"},
        {"sha", "しゃ"}, {"shu", "しゅ"}, {"sho", "しょ"}, {"sya", "しゃ"}, {"syu", "しゅ"}, {"syo", "しょ"},
        {"ja", "じゃ"}, {"ju", "じゅ"}, {"jo", "じょ"}, {"zya", "じゃ"}, {"zyu", "じゅ"}, {"zyo", "じょ"},
        {"cha", "ちゃ"}, {"chu", "ちゅ"}, {"cho", "ちょ"}, {"tya", "ちゃ"}, {"tyu", "ちゅ"}, {"tyo", "ちょ"},
        {"nya", "にゃ"}, {"nyu", "にゅ"}, {"nyo", "にょ"}, {"hya", "ひゃ"}, {"hyu", "ひゅ"}, {"hyo", "ひょ"},
        {"bya", "びゃ"}, {"byu", "びゅ"}, {"byo", "びょ"}, {"pya", "ぴゃ"}, {"pyu", "ぴゅ"}, {"pyo", "ぴょ"},
        {"mya", "みゃ"}, {"myu", "みゅ"}, {"myo", "みょ"}, {"rya", "りゃ"}, {"ryu", "りゅ"}, {"ryo", "りょ"},
        {"fa", "ふぁ"}, {"fi", "ふぃ"}, {"fe", "ふぇ"}, {"fo", "ふぉ"}, {"vu", "ゔ"}, {"wi", "うぃ"}, {"we", "うぇ"},
        {"xa", "ぁ"}, {"xi", "ぃ"}, {"xu", "ぅ"}, {"xe", "ぇ"}, {"xo", "ぉ"}, {"xtu", "っ"}, {"xya", "ゃ"}, {"xyu", "ゅ"}, {"xyo", "ょ"},
        {"la", "ぁ"}, {"li", "ぃ"}, {"lu", "ぅ"}, {"le", "ぇ"}, {"lo", "ぉ"}, {"ltu", "っ"},
    };
    return t;
}

// Hiragana → katakana: the same order, 0x60 further on.
std::string to_katakana(const std::string& s) {
    std::string out;
    size_t i = 0;
    while (i < s.size()) {
        uint32_t c = utf8_next(s, i);
        if (c >= 0x3041 && c <= 0x3096) c += 0x60;
        utf8_append(out, c);
    }
    return out;
}

bool is_vowel(char c) { return c == 'a' || c == 'i' || c == 'u' || c == 'e' || c == 'o'; }

}  // namespace

std::string romaji_to_kana(const std::string& tail, std::string& rest, bool katakana) {
    std::string out, s = tail;
    const auto& t = kana_table();
    while (!s.empty()) {
        bool done = false;
        for (size_t len = std::min<size_t>(3, s.size()); len >= 1 && !done; len--) {
            auto it = t.find(s.substr(0, len));
            if (it != t.end()) { out += it->second; s.erase(0, len); done = true; }
        }
        if (done) continue;
        if (s.size() >= 2 && s[0] == s[1] && s[0] != 'n' && !is_vowel(s[0])) { out += "っ"; s.erase(0, 1); continue; }
        if (s.size() >= 2 && s[0] == 'n' && !is_vowel(s[1]) && s[1] != 'y' && s[1] != 'n' && s[1] != '\'') { out += "ん"; s.erase(0, 1); continue; }
        // Waiting for more: a prefix of something in the table.
        bool prefix = false;
        for (const auto& kv : t)
            if (kv.first.size() > s.size() && kv.first.compare(0, s.size(), s) == 0) { prefix = true; break; }
        if (prefix) break;
        out += s.substr(0, 1);   // not romaji: kept as typed
        s.erase(0, 1);
    }
    rest = s;
    return katakana ? to_katakana(out) : out;
}

// ─────────────────────────────── words ───────────────────────────────

void WordBank::add_text(const std::string& text) {
    std::string w;
    auto flush = [&] {
        if (w.size() >= 4 && w.size() <= 40) {
            std::string lw = to_lower(w);
            auto it = words_.find(lw);
            if (it != words_.end()) it->second++;
            else if (words_.size() < 5000) words_.emplace(lw, 1);
        }
        w.clear();
    };
    for (size_t i = 0; i < text.size(); i++) {
        unsigned char c = (unsigned char)text[i];
        if (std::isalnum(c) || c >= 0x80 || c == '_' || c == '-') w += (char)c;
        else flush();
    }
    flush();
}

std::vector<std::string> WordBank::complete(const std::string& prefix, size_t max) const {
    std::vector<std::pair<std::string, int>> hits;
    if (prefix.empty()) return {};
    std::string lp = to_lower(prefix);
    for (const auto& p : words_)
        if (p.first.size() > lp.size() && p.first.compare(0, lp.size(), lp) == 0) hits.push_back(p);
    std::sort(hits.begin(), hits.end(), [](const auto& a, const auto& b) { return a.second != b.second ? a.second > b.second : a.first < b.first; });
    std::vector<std::string> out;
    bool cap = !prefix.empty() && std::isupper((unsigned char)prefix[0]);
    for (size_t i = 0; i < hits.size() && out.size() < max; i++) {
        std::string w = hits[i].first;
        if (cap) w[0] = (char)std::toupper((unsigned char)w[0]);
        out.push_back(w);
    }
    return out;
}

}  // namespace oc::kb
