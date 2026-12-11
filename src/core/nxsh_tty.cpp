// nxsh_tty.cpp — the terminal, and the interactive shell that runs on it.
//
// The console has no kernel to keep a tty, so this file is one: keys come in
// through Tty::input(), output goes out through the function the Tty was
// made with, and the line discipline is here. Cooked, as a tty starts: ^C
// stops the command running (it is the shell's Options::cancel) and \n goes
// out as \r\n. Raw, for a command that takes the keyboard over (ssh with a
// terminal on the far side): every byte goes to it as typed.
//
// The prompt edits lines as readline does in its emacs mode: the arrows,
// Home, End and Delete, ^A ^B ^D ^E ^F ^H ^K ^L ^T ^U ^W ^Y, Alt-b, Alt-f,
// Alt-d and Alt-Backspace, ^P, ^N and the arrows through the history, ^R to
// search it, and Tab to complete commands, variables and file names.
#include "nxsh_tty.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <ctime>

#include "nxsh_ast.hpp"
#include "nxsh_cmd.hpp"
#include "util.hpp"
#include "vfs.hpp"

namespace oc::nxsh {

// ─── The device ──────────────────────────────────────────────────────────────

Tty::Tty(Writer w, int rows, int cols) : w_(std::move(w)), rows_(rows > 0 ? rows : 24), cols_(cols > 0 ? cols : 80) {}

void Tty::input(const std::string& bytes) {
    bool intr = false;
    {
        std::lock_guard<std::mutex> lk(m_);
        if (raw_ || reading_ > 0) {
            in_ += bytes;
        } else {
            for (char ch : bytes) {
                if (ch == 3 || ch == 0x1c) {   // ^C, ^\: the command stops and typeahead goes
                    interrupted = true;
                    in_.clear();
                    intr = true;
                } else {
                    in_ += ch;
                }
            }
        }
    }
    cv_.notify_all();
    if (intr) write("^C");
}

void Tty::resize(int rows, int cols) {
    {
        std::lock_guard<std::mutex> lk(m_);
        if (rows > 0) rows_ = rows;
        if (cols > 0) cols_ = cols;
        resizes_++;
    }
    cv_.notify_all();
}

void Tty::hangup() {
    {
        std::lock_guard<std::mutex> lk(m_);
        hung_ = true;
    }
    interrupted = true;
    cv_.notify_all();
}

void Tty::write(const std::string& s) {
    if (s.empty()) return;
    std::lock_guard<std::mutex> lk(wm_);
    if (raw()) {
        last_cr_ = s.back() == '\r';
        w_(s);
        return;
    }
    std::string out;
    out.reserve(s.size() + 16);
    bool cr = last_cr_;
    for (char ch : s) {
        if (ch == '\n' && !cr) out += '\r';
        out += ch;
        cr = ch == '\r';
    }
    last_cr_ = cr;
    w_(out);
}

bool Tty::read(std::string& out, int timeout_ms) {
    std::unique_lock<std::mutex> lk(m_);
    auto ready = [&] { return !in_.empty() || hung_; };
    if (timeout_ms < 0) cv_.wait(lk, ready);
    else if (timeout_ms > 0) cv_.wait_for(lk, std::chrono::milliseconds(timeout_ms), ready);
    if (in_.empty()) return false;
    out += in_;
    in_.clear();
    return true;
}

void Tty::unread(const std::string& bytes) {
    if (bytes.empty()) return;
    {
        std::lock_guard<std::mutex> lk(m_);
        in_ = bytes + in_;
    }
    cv_.notify_all();
}

bool Tty::hung_up() const {
    std::lock_guard<std::mutex> lk(m_);
    return hung_;
}
int Tty::rows() const {
    std::lock_guard<std::mutex> lk(m_);
    return rows_;
}
int Tty::cols() const {
    std::lock_guard<std::mutex> lk(m_);
    return cols_;
}
unsigned Tty::resizes() const {
    std::lock_guard<std::mutex> lk(m_);
    return resizes_;
}
void Tty::set_raw(bool raw) {
    std::lock_guard<std::mutex> lk(m_);
    raw_ = raw;
}
bool Tty::raw() const {
    std::lock_guard<std::mutex> lk(m_);
    return raw_;
}

// While a program reads the keys itself, ^C is a key like the others.
struct ReadingKeys {
    Tty& t;
    explicit ReadingKeys(Tty& tt) : t(tt) {
        std::lock_guard<std::mutex> lk(t.m_);
        t.reading_++;
    }
    ~ReadingKeys() {
        std::lock_guard<std::mutex> lk(t.m_);
        t.reading_--;
    }
};

// ─── Line editing ────────────────────────────────────────────────────────────

namespace {

size_t u8len(unsigned char c) { return c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 1; }

uint32_t u8dec(const std::string& s, size_t i, size_t& n) {
    unsigned char c = s[i];
    n = u8len(c);
    if (n == 1 || i + n > s.size()) {
        n = 1;
        return c;
    }
    uint32_t cp = c & (0x7f >> n);
    for (size_t k = 1; k < n; k++) cp = (cp << 6) | ((unsigned char)s[i + k] & 0x3f);
    return cp;
}

// Columns a character takes (wcwidth, for the common ranges).
int cp_width(uint32_t c) {
    if ((c >= 0x300 && c <= 0x36f) || (c >= 0x200b && c <= 0x200f) || (c >= 0xfe00 && c <= 0xfe0f)) return 0;
    if ((c >= 0x1100 && c <= 0x115f) || (c >= 0x2e80 && c <= 0xa4cf && c != 0x303f) || (c >= 0xac00 && c <= 0xd7a3) ||
        (c >= 0xf900 && c <= 0xfaff) || (c >= 0xfe30 && c <= 0xfe4f) || (c >= 0xff00 && c <= 0xff60) ||
        (c >= 0xffe0 && c <= 0xffe6) || (c >= 0x1f300 && c <= 0x1f64f) || (c >= 0x1f900 && c <= 0x1f9ff) ||
        (c >= 0x20000 && c <= 0x3fffd))
        return 2;
    return 1;
}

// Columns a text takes on the screen: escape sequences, and what PS1's \[ \]
// enclose (\001 ... \002), take none.
int text_width(const std::string& s) {
    int w = 0;
    bool hidden = false;
    for (size_t i = 0; i < s.size();) {
        unsigned char c = s[i];
        if (c == 1 || c == 2) {
            hidden = c == 1;
            i++;
            continue;
        }
        if (c == 0x1b) {
            i++;
            if (i < s.size() && s[i] == '[') {
                i++;
                while (i < s.size() && !((unsigned char)s[i] >= 0x40 && (unsigned char)s[i] <= 0x7e)) i++;
            } else if (i < s.size() && s[i] == ']') {
                while (i < s.size() && s[i] != 7 && s[i] != 0x1b) i++;
                if (i < s.size() && s[i] == 0x1b) i++;
            }
            i++;
            continue;
        }
        size_t n;
        uint32_t cp = u8dec(s, i, n);
        if (!hidden && c >= 0x20) w += cp_width(cp);
        i += n;
    }
    return w;
}

std::string visible(const std::string& prompt) {
    std::string out;
    for (char c : prompt)
        if (c != 1 && c != 2) out += c;
    return out;
}

// One key from the bytes typed: its name ("enter", "left", "^A", "M-b",
// "text"...) and, for "text", the characters. Returns how many bytes it
// took; 0 when they are the start of a key and more must come.
size_t next_key(const std::string& p, std::string& key, std::string& text) {
    unsigned char b = p[0];
    if (b == 0x1b) {
        if (p.size() < 2) return 0;
        if (p[1] == '[') {
            size_t i = 2;
            while (i < p.size() && (unsigned char)p[i] >= 0x30 && (unsigned char)p[i] <= 0x3f) i++;
            while (i < p.size() && (unsigned char)p[i] >= 0x20 && (unsigned char)p[i] <= 0x2f) i++;
            if (i >= p.size()) return 0;
            std::string par = p.substr(2, i - 2);
            bool mod = par.size() > 2 && par[par.size() - 2] == ';' && (par.back() == '5' || par.back() == '3');
            switch (p[i]) {
                case 'A': key = "up"; break;
                case 'B': key = "down"; break;
                case 'C': key = mod ? "M-f" : "right"; break;
                case 'D': key = mod ? "M-b" : "left"; break;
                case 'H': key = "home"; break;
                case 'F': key = "end"; break;
                case '~': {
                    int n = atoi(par.c_str());
                    key = n == 1 || n == 7 ? "home" : n == 4 || n == 8 ? "end" : n == 3 ? "del" : "none";
                    break;
                }
                default: key = "none";
            }
            return i + 1;
        }
        if (p[1] == 'O') {
            if (p.size() < 3) return 0;
            char f = p[2];
            key = f == 'A' ? "up" : f == 'B' ? "down" : f == 'C' ? "right" : f == 'D' ? "left" : f == 'H' ? "home"
                : f == 'F' ? "end" : "none";
            return 3;
        }
        key = p[1] == 0x7f || p[1] == 8 ? "M-bs" : "M-" + std::string(1, (char)tolower((unsigned char)p[1]));
        return 2;
    }
    if (b == '\r') {
        key = "enter";
        return p.size() > 1 && p[1] == '\n' ? 2 : 1;
    }
    if (b == '\n') {
        key = "enter";
        return 1;
    }
    if (b == 0x7f || b == 8) {
        key = "bs";
        return 1;
    }
    if (b == '\t') {
        key = "tab";
        return 1;
    }
    if (b < 0x20) {
        key = std::string("^") + (char)('@' + b);
        return 1;
    }
    size_t i = 0;
    while (i < p.size()) {
        unsigned char c = p[i];
        if (c < 0x20 || c == 0x7f) break;
        size_t n = u8len(c);
        if (i + n > p.size()) {
            if (i == 0) return 0;
            break;
        }
        i += n;
    }
    key = "text";
    text = p.substr(0, i);
    return i;
}

bool word_char(char c) { return isalnum((unsigned char)c) || (unsigned char)c >= 0x80; }

std::string g_yank;   // what ^K ^U ^W took, for ^Y

struct Editor {
    Tty& t;
    const Tty::LineOpts& o;
    std::string pre, last;   // the prompt: the lines before its last one, and that one
    std::string buf;
    size_t pos = 0;
    int row = 0;             // the cursor's row, from the prompt's last line
    size_t hidx = 0;
    std::string saved;       // the line being written, while in the history
    bool tabbed = false;     // Tab pressed once without a change
    bool searching = false;  // ^R
    std::string query, before_search, prompt_last;
    size_t found = 0;

    Editor(Tty& tt, const Tty::LineOpts& oo, const std::string& prompt) : t(tt), o(oo) {
        size_t nl = prompt.rfind('\n');
        if (nl != std::string::npos) {
            pre = prompt.substr(0, nl + 1);
            last = prompt.substr(nl + 1);
        } else {
            last = prompt;
        }
        if (o.history) hidx = o.history->size();
    }

    void refresh() {
        int cols = std::max(t.cols(), 2);
        std::string shown = o.echo ? buf : std::string();
        size_t spos = o.echo ? pos : 0;
        int plen = text_width(last);
        int total = plen + text_width(shown), cur = plen + text_width(shown.substr(0, spos));
        std::string out;
        if (row > 0) out += "\x1b[" + std::to_string(row) + "A";
        out += "\r" + visible(last) + shown + "\x1b[J";
        if (total > 0 && total % cols == 0) out += "\r\n";
        int end_row = total / cols, trow = cur / cols, tcol = cur % cols;
        if (end_row > trow) out += "\x1b[" + std::to_string(end_row - trow) + "A";
        out += "\r";
        if (tcol) out += "\x1b[" + std::to_string(tcol) + "C";
        row = trow;
        t.write(out);
    }

    void start() {
        t.write(visible(pre));
        row = 0;
        refresh();
    }

    void insert(const std::string& s) {
        buf.insert(pos, s);
        pos += s.size();
    }

    size_t prev_char(size_t i) const {
        if (i == 0) return 0;
        i--;
        while (i > 0 && ((unsigned char)buf[i] & 0xc0) == 0x80) i--;
        return i;
    }
    size_t next_char(size_t i) const {
        if (i >= buf.size()) return buf.size();
        return std::min(buf.size(), i + u8len((unsigned char)buf[i]));
    }
    size_t word_left(size_t i) const {
        while (i > 0 && !word_char(buf[i - 1])) i--;
        while (i > 0 && word_char(buf[i - 1])) i--;
        return i;
    }
    size_t word_right(size_t i) const {
        while (i < buf.size() && !word_char(buf[i])) i++;
        while (i < buf.size() && word_char(buf[i])) i++;
        return i;
    }

    void history_to(size_t i) {
        if (!o.history || i > o.history->size() || i == hidx) return;
        if (hidx == o.history->size()) saved = buf;
        hidx = i;
        buf = hidx == o.history->size() ? saved : (*o.history)[hidx];
        pos = buf.size();
    }

    // ^R: the newest line at or before `from` holding the query.
    bool search_from(size_t from) {
        if (!o.history) return false;
        for (size_t i = std::min(from, o.history->size()); i-- > 0;) {
            const std::string& h = (*o.history)[i];
            size_t at = h.rfind(query);
            if (at != std::string::npos) {
                found = i;
                buf = h;
                pos = at;
                return true;
            }
        }
        return false;
    }
    void show_search(bool failed) {
        last = std::string(failed ? "(failed reverse-i-search)`" : "(reverse-i-search)`") + query + "': ";
        refresh();
    }
    void end_search() {
        searching = false;
        last = prompt_last;
        refresh();
    }

    void complete() {
        if (!o.complete || !o.echo) return;
        size_t start = pos;
        std::vector<std::string> c = o.complete(buf, pos, start);
        std::string word = buf.substr(start, pos - start);
        if (c.empty()) {
            t.write("\a");
            return;
        }
        std::string common = c[0];
        for (auto& s : c) {
            size_t k = 0;
            while (k < common.size() && k < s.size() && common[k] == s[k]) k++;
            common.resize(k);
        }
        if (c.size() == 1) {
            std::string ins = c[0];
            if (ins.back() != '/') ins += ' ';
            buf.replace(start, pos - start, ins);
            pos = start + ins.size();
            tabbed = false;
            refresh();
            return;
        }
        if (common.size() > word.size()) {
            buf.replace(start, pos - start, common);
            pos = start + common.size();
            tabbed = false;
            refresh();
            return;
        }
        if (!tabbed) {
            tabbed = true;
            t.write("\a");
            return;
        }
        // The second Tab lists them, in columns as ls does.
        size_t keep = pos;
        pos = buf.size();
        refresh();
        pos = keep;
        t.write("\r\n");
        if (c.size() > 100) {
            t.write("Display all " + std::to_string(c.size()) + " possibilities? (y or n)");
            std::string k;
            for (;;) {
                if (!t.read(k, 200) && t.hung_up()) return;
                if (k.empty()) continue;
                char ch = (char)tolower((unsigned char)k[0]);
                k.erase(0, 1);
                if (ch == 'y' || ch == ' ') break;
                if (ch == 'n' || ch == 0x7f || ch == 3) {
                    t.write("\r\n");
                    start_again();
                    return;
                }
            }
            t.write("\r\n");
        }
        std::vector<std::string> names;
        size_t w = 0;
        for (auto& s : c) {
            std::string n = s;
            size_t slash = n.size() > 1 ? n.rfind('/', n.size() - 2) : std::string::npos;
            if (slash != std::string::npos) n = n.substr(slash + 1);
            std::string plain;
            for (size_t k = 0; k < n.size(); k++) {
                if (n[k] == '\\' && k + 1 < n.size()) k++;
                plain += n[k];
            }
            names.push_back(plain);
            w = std::max(w, (size_t)text_width(plain));
        }
        size_t cols = (size_t)std::max(t.cols(), 2), width = w + 2;
        size_t per = std::max<size_t>(1, cols / width), rows = (names.size() + per - 1) / per;
        std::string out;
        for (size_t r = 0; r < rows; r++) {
            for (size_t k = 0; k < per; k++) {
                size_t i = k * rows + r;
                if (i >= names.size()) break;
                out += names[i];
                if (k + 1 < per && (k + 1) * rows + r < names.size())
                    out += std::string(width - (size_t)text_width(names[i]), ' ');
            }
            out += "\r\n";
        }
        t.write(out);
        start_again();
    }

    void start_again() {
        tabbed = false;
        t.write(visible(pre));
        row = 0;
        refresh();
    }

    // 0: go on; 1: the line is done; 2: end of input (^D).
    int key(const std::string& k, const std::string& text, bool* intr) {
        if (k != "tab") tabbed = false;
        if (searching) {
            if (k == "text") {
                query += text;
                show_search(!search_from(found + 1));
                return 0;
            }
            if (k == "bs") {
                if (!query.empty()) query.erase(prev_char_of(query, query.size()));
                if (query.empty()) {
                    buf = before_search;
                    pos = buf.size();
                    show_search(false);
                } else {
                    show_search(!search_from(o.history ? o.history->size() : 0));
                }
                return 0;
            }
            if (k == "^R") {
                show_search(!search_from(found));
                return 0;
            }
            if (k == "^G" || k == "^C") {
                buf = before_search;
                pos = buf.size();
                end_search();
                return 0;
            }
            hidx = o.history && !query.empty() ? found : hidx;
            end_search();
            if (k == "none" || k == "M-" || k == "^J") return 0;
        }
        if (k == "text") {
            // Typed at the end of the line: only the new characters go out,
            // unless they reach the end of a row.
            if (o.echo && pos == buf.size()) {
                int cols = std::max(t.cols(), 2), before = text_width(last) + text_width(buf);
                int after = before + text_width(text);
                insert(text);
                if (before / cols == after / cols && after % cols != 0) {
                    t.write(text);
                    return 0;
                }
                refresh();
                return 0;
            }
            insert(text);
        } else if (k == "enter") {
            if (pos != buf.size()) {
                pos = buf.size();
                refresh();
            }
            t.write("\r\n");
            return 1;
        } else if (k == "^C") {
            pos = buf.size();
            refresh();
            t.write("^C\r\n");
            buf.clear();
            if (intr) *intr = true;
            return 1;
        } else if (k == "^D") {
            if (buf.empty()) {
                t.write("\r\n");
                return 2;
            }
            if (pos < buf.size()) buf.erase(pos, next_char(pos) - pos);
        } else if (k == "bs" || k == "^H") {
            if (pos > 0) {
                size_t p = prev_char(pos);
                buf.erase(p, pos - p);
                pos = p;
            }
        } else if (k == "del") {
            if (pos < buf.size()) buf.erase(pos, next_char(pos) - pos);
        } else if (k == "left" || k == "^B") {
            pos = prev_char(pos);
        } else if (k == "right" || k == "^F") {
            pos = next_char(pos);
        } else if (k == "home" || k == "^A") {
            pos = 0;
        } else if (k == "end" || k == "^E") {
            pos = buf.size();
        } else if (k == "M-b") {
            pos = word_left(pos);
        } else if (k == "M-f") {
            pos = word_right(pos);
        } else if (k == "M-d") {
            size_t e = word_right(pos);
            g_yank = buf.substr(pos, e - pos);
            buf.erase(pos, e - pos);
        } else if (k == "M-bs") {
            size_t b = word_left(pos);
            g_yank = buf.substr(b, pos - b);
            buf.erase(b, pos - b);
            pos = b;
        } else if (k == "^W") {
            size_t b = pos;
            while (b > 0 && isspace((unsigned char)buf[b - 1])) b--;
            while (b > 0 && !isspace((unsigned char)buf[b - 1])) b--;
            g_yank = buf.substr(b, pos - b);
            buf.erase(b, pos - b);
            pos = b;
        } else if (k == "^K") {
            g_yank = buf.substr(pos);
            buf.erase(pos);
        } else if (k == "^U") {
            g_yank = buf.substr(0, pos);
            buf.erase(0, pos);
            pos = 0;
        } else if (k == "^Y") {
            insert(g_yank);
        } else if (k == "^T") {
            if (pos > 0 && buf.size() > 1) {
                if (pos == buf.size()) pos = prev_char(pos);
                size_t a = prev_char(pos), e = next_char(pos);
                std::string x = buf.substr(a, pos - a), y = buf.substr(pos, e - pos);
                buf.replace(a, e - a, y + x);
                pos = e;
            }
        } else if (k == "up" || k == "^P") {
            if (hidx > 0) history_to(hidx - 1);
        } else if (k == "down" || k == "^N") {
            history_to(hidx + 1);
        } else if (k == "^L") {
            t.write("\x1b[H\x1b[2J");
            start_again();
            return 0;
        } else if (k == "^R") {
            if (!o.history || !o.echo) return 0;
            searching = true;
            query.clear();
            before_search = buf;
            prompt_last = last;
            found = o.history->size();
            show_search(false);
            return 0;
        } else if (k == "tab") {
            complete();
            return 0;
        } else {
            return 0;
        }
        if (o.echo) refresh();   // a password shows nothing that could change
        return 0;
    }

    static size_t prev_char_of(const std::string& s, size_t i) {
        if (i == 0) return 0;
        i--;
        while (i > 0 && ((unsigned char)s[i] & 0xc0) == 0x80) i--;
        return i;
    }
};

}  // namespace

bool Tty::read_line(const std::string& prompt, std::string& line, const LineOpts& o, bool* intr) {
    ReadingKeys rk(*this);
    Editor e(*this, o, prompt);
    if (intr) *intr = false;
    e.start();
    std::string pend;
    unsigned seen = resizes();
    for (;;) {
        while (!pend.empty()) {
            std::string k, text;
            size_t n = next_key(pend, k, text);
            if (n == 0) break;
            pend.erase(0, n);
            int r = e.key(k, text, intr);
            if (r) {
                unread(pend);
                line = r == 1 ? e.buf : std::string();
                return r == 1;
            }
        }
        std::string more;
        if (read(more, pend.empty() ? 200 : 50)) {
            pend += more;
            continue;
        }
        if (hung_up()) return false;
        if (!pend.empty()) pend.erase(0, 1);   // a lone Esc
        if (resizes() != seen) {
            seen = resizes();
            e.refresh();
        }
    }
}

bool Tty::read_chars(size_t n, char delim, bool echo, std::string& out, bool* intr) {
    ReadingKeys rk(*this);
    if (intr) *intr = false;
    size_t count = 0;
    std::string pend;
    while (count < n) {
        if (pend.empty() && !read(pend, 200)) {
            if (hung_up()) return count > 0;
            continue;
        }
        unsigned char c = pend[0];
        size_t len = u8len(c);
        if (len > pend.size()) {
            std::string more;
            if (read(more, 50)) pend += more;
            else pend.erase(0, 1);
            continue;
        }
        std::string ch = pend.substr(0, len);
        pend.erase(0, len);
        if (c == 3) {
            if (intr) *intr = true;
            write("^C\n");
            break;
        }
        if (c == 4 && count == 0) return false;
        if ((char)c == delim || (delim == '\n' && c == '\r')) {
            if (echo) write("\n");
            break;
        }
        out += ch;
        count++;
        if (echo) write(ch);
    }
    unread(pend);
    return true;
}

// ─── The interactive shell ───────────────────────────────────────────────────

namespace {

// PS1's backslash escapes (bash's decode_prompt_string), then its
// parameter expansions and command substitutions, as with promptvars.
std::string prompt_string(Shell& sh, const std::string& ps, size_t histno) {
    std::string out;
    time_t now = time(nullptr);
    struct tm tmv;
    localtime_r(&now, &tmv);
    auto tf = [&](const char* f) {
        char b[128];
        size_t n = strftime(b, sizeof b, f, &tmv);
        return std::string(b, n);
    };
    for (size_t i = 0; i < ps.size(); i++) {
        char ch = ps[i];
        if (ch != '\\' || i + 1 >= ps.size()) {
            out += ch;
            continue;
        }
        char e = ps[++i];
        switch (e) {
            case 'u': out += sh.get("USER"); break;
            case 'h': {
                std::string h = sh.get("HOSTNAME");
                out += h.substr(0, h.find('.'));
                break;
            }
            case 'H': out += sh.get("HOSTNAME"); break;
            case 'w':
            case 'W': {
                std::string home = sh.get("HOME"), d = sh.cwd;
                if (!home.empty() && home != "/" && (d == home || d.compare(0, home.size() + 1, home + "/") == 0))
                    d = "~" + d.substr(home.size());
                if (e == 'W' && d != "/" && d != "~") d = d.substr(d.rfind('/') + 1);
                out += d;
                break;
            }
            case '$': out += sh.get("EUID") == "0" ? '#' : '$'; break;
            case 'n': out += '\n'; break;
            case 'r': out += '\r'; break;
            case 'a': out += '\a'; break;
            case 'e': out += '\x1b'; break;
            case '[': out += '\x01'; break;
            case ']': out += '\x02'; break;
            case 's': out += "bash"; break;
            case 'v': out += "5.2"; break;
            case 'V': out += "5.2.0"; break;
            case 'j': out += std::to_string(sh.jobs.size()); break;
            case '!':
            case '#': out += std::to_string(histno); break;
            case 'l': out += "pts/0"; break;
            case 'd': out += tf("%a %b %d"); break;
            case 't': out += tf("%H:%M:%S"); break;
            case 'T': out += tf("%I:%M:%S"); break;
            case '@': out += tf("%I:%M %p"); break;
            case 'A': out += tf("%H:%M"); break;
            case 'D': {
                size_t close = i + 1 < ps.size() && ps[i + 1] == '{' ? ps.find('}', i + 2) : std::string::npos;
                if (close == std::string::npos) {
                    out += "\\D";
                    break;
                }
                std::string f = ps.substr(i + 2, close - i - 2);
                out += tf(f.empty() ? "%X" : f.c_str());
                i = close;
                break;
            }
            case '\\': out += '\\'; break;
            default:
                if (e >= '0' && e <= '7') {
                    int v = 0, n = 0;
                    while (n < 3 && i < ps.size() && ps[i] >= '0' && ps[i] <= '7') v = v * 8 + (ps[i++] - '0'), n++;
                    i--;
                    out += (char)v;
                } else {
                    out += '\\';
                    out += e;
                }
        }
    }
    bool expands = out.find('`') != std::string::npos;
    for (size_t i = 0; i + 1 < out.size() && !expands; i++)
        expands = out[i] == '$' && (isalnum((unsigned char)out[i + 1]) || strchr("_{(?!#@*-$", out[i + 1]));
    if (!expands) return out;
    std::string q;
    for (char c : out) {
        if (c == '"' || c == '\\') q += '\\';
        q += c;
    }
    std::string res;
    int st = sh.last_status;   // $? is the last command's, not the prompt's
    sh.subshell("printf '%s' \"" + q + "\"", nullptr, false, res);
    sh.last_status = st;
    return res;
}

// The word at the cursor, completed: command names first on a line, $NAMES,
// and file names (folders only after cd). Special characters come escaped.
std::vector<std::string> complete_word(Shell& sh, const std::string& line, size_t pos, size_t& start) {
    size_t s = pos;
    while (s > 0 && !strchr(" \t;|&(<>`\"'", line[s - 1])) {
        if (s > 1 && line[s - 2] == '\\') {
            s -= 2;
            continue;
        }
        s--;
    }
    start = s;
    std::string w = line.substr(s, pos - s), plain;
    for (size_t i = 0; i < w.size(); i++) {
        if (w[i] == '\\' && i + 1 < w.size()) i++;
        plain += w[i];
    }
    size_t b = s;
    while (b > 0 && (line[b - 1] == ' ' || line[b - 1] == '\t')) b--;
    bool command = b == 0 || strchr(";|&(`", line[b - 1]);
    std::string first;
    {
        size_t f = line.find_first_not_of(" \t");
        if (f != std::string::npos && f < b) first = line.substr(f, line.find_first_of(" \t", f) - f);
    }
    std::set<std::string> out;
    if (!plain.empty() && plain[0] == '$') {
        std::string pre = plain.substr(1);
        for (auto& kv : sh.vars)
            if (kv.first.compare(0, pre.size(), pre) == 0) out.insert("$" + kv.first);
        for (auto& kv : sh.arrays)
            if (kv.first.compare(0, pre.size(), pre) == 0) out.insert("$" + kv.first);
        return std::vector<std::string>(out.begin(), out.end());
    }
    if (command && plain.find('/') == std::string::npos) {
        for (auto& kv : builtins())
            if (kv.first.compare(0, plain.size(), plain) == 0) out.insert(kv.first);
        for (auto& kv : sh.funcs)
            if (kv.first.compare(0, plain.size(), plain) == 0) out.insert(kv.first);
        for (auto& kv : sh.aliases)
            if (kv.first.compare(0, plain.size(), plain) == 0) out.insert(kv.first);
        for (const char* kw : {"if", "then", "else", "elif", "fi", "for", "while", "until", "do", "done", "case",
                               "esac", "function", "select", "time", "in"})
            if (std::string(kw).compare(0, plain.size(), plain) == 0) out.insert(kw);
        return std::vector<std::string>(out.begin(), out.end());
    }
    // File names.
    std::string dir_part, base = plain;
    size_t slash = plain.rfind('/');
    if (slash != std::string::npos) {
        dir_part = plain.substr(0, slash + 1);
        base = plain.substr(slash + 1);
    }
    std::string dir = dir_part.empty() ? "." : dir_part;
    if (dir[0] == '~') dir = sh.get("HOME") + dir.substr(1);
    std::vector<vfs::Entry> ents;
    vfs::list_dir(vfs::normalize(sh.cwd, dir), ents);
    bool dirs_only = first == "cd" || first == "pushd" || first == "rmdir";
    for (auto& e : ents) {
        if (e.name.compare(0, base.size(), base) != 0) continue;
        if (e.name[0] == '.' && (base.empty() || base[0] != '.')) continue;
        if (dirs_only && !e.is_dir) continue;
        std::string esc;
        for (char c : e.name) {
            if (strchr(" \t\n\\'\"`$&|;()<>!*?[]{}#~", c)) esc += '\\';
            esc += c;
        }
        std::string dp;
        for (char c : dir_part) {
            if (strchr(" \t\n'\"`$&|;()<>!*?[]{}#", c)) dp += '\\';
            dp += c;
        }
        out.insert(dp + esc + (e.is_dir ? "/" : ""));
    }
    return std::vector<std::string>(out.begin(), out.end());
}

// Here-documents whose body hasn't been typed to its end yet.
bool heredoc_open(const std::string& s) {
    std::vector<std::pair<std::string, bool>> want;   // delimiter, <<- (tabs stripped)
    for (auto& line : split(s, '\n', false)) {
        if (!want.empty()) {
            std::string l = line;
            if (want.front().second) l.erase(0, std::min(l.size(), l.find_first_not_of('\t')));
            if (l == want.front().first) want.erase(want.begin());
            continue;
        }
        char q = 0;
        for (size_t i = 0; i < line.size(); i++) {
            char c = line[i];
            if (q) {
                if (c == q) q = 0;
                else if (c == '\\' && q == '"') i++;
                continue;
            }
            if (c == '\\') {
                i++;
                continue;
            }
            if (c == '\'' || c == '"') {
                q = c;
                continue;
            }
            if (c == '#' && (i == 0 || isspace((unsigned char)line[i - 1]))) break;
            if (c == '(' && i + 1 < line.size() && line[i + 1] == '(') break;   // (( a << 2 ))
            if (c != '<' || i + 1 >= line.size() || line[i + 1] != '<') continue;
            if (i + 2 < line.size() && line[i + 2] == '<') {
                i += 2;
                continue;
            }
            size_t j = i + 2;
            bool strip = j < line.size() && line[j] == '-';
            if (strip) j++;
            while (j < line.size() && (line[j] == ' ' || line[j] == '\t')) j++;
            std::string d;
            while (j < line.size() && !strchr(" \t;|&<>()", line[j])) {
                if (line[j] != '\'' && line[j] != '"' && line[j] != '\\') d += line[j];
                j++;
            }
            if (!d.empty()) want.push_back({d, strip});
            i = j - 1;
        }
    }
    return !want.empty();
}

// The command typed so far needs more lines (PS2): an open quote, a
// compound command or here-document without its end, a trailing | && ||.
bool incomplete(const std::string& s) {
    if (heredoc_open(s)) return true;
    std::string err;
    if (parse_script(s, err)) return false;
    return err.find("end of input") != std::string::npos || err.compare(0, 12, "unterminated") == 0 ||
           err == "syntax error: expected 'esac'" || err == "syntax error: expected ')'";
}

bool continued(const std::string& s) {
    size_t n = 0;
    for (size_t i = s.size(); i > 0 && s[i - 1] == '\\'; i--) n++;
    return n % 2 == 1;
}

// Background jobs that ended since the last prompt, as bash reports them.
void report_jobs(Shell& sh, Tty& tty) {
    std::string out;
    for (auto& j : sh.jobs) {
        if (j.notified || !sh.job_done(j)) continue;
        int st = sh.job_status(j);
        std::string state = st == 0 ? "Done" : st == 143 ? "Terminated" : "Exit " + std::to_string(st);
        char mark = j.id == sh.cur_job ? '+' : j.id == sh.prev_job ? '-' : ' ';
        char b[512];
        snprintf(b, sizeof b, "[%d]%c  %-27s%s\n", j.id, mark, state.c_str(), j.cmd.c_str());
        out += b;
        j.notified = true;
    }
    if (out.empty()) return;
    sh.cleanup_jobs();
    tty.write(out);
}

}  // namespace

int interactive(Tty& tty, const Options& base, const std::string& command) {
    Options opt = base;
    opt.terminal = true;
    opt.timeout_ms = 0;
    opt.cancel = &tty.interrupted;
    opt.tty = &tty;
    opt.on_output = [&tty](const std::string& s) { tty.write(s); };
    if (!opt.stack_size) opt.stack_size = 1024 * 1024;
    if (!opt.env.count("TERM")) opt.env["TERM"] = "xterm-256color";
    std::string home = opt.env.count("HOME") ? opt.env["HOME"] : vfs::home();
    const size_t kHist = 500;   // HISTSIZE and HISTFILESIZE
    std::string histfile = vfs::join(home, ".bash_history");
    {
        std::string data;
        if (vfs::read_file(histfile, data))
            for (auto& l : split(data, '\n', false))
                if (!l.empty()) opt.history.push_back(l);
        if (opt.history.size() > kHist) opt.history.erase(opt.history.begin(), opt.history.end() - kHist);
    }
    Shell sh(opt);
    char stack = 0;
    sh.set_stack_base(&stack);
    sh.interactive = true;
    auto def = [&](const char* k, const std::string& v) {
        if (!sh.vars.count(k)) sh.vars[k] = v;
    };
    def("PS1", "\\[\\e[01;32m\\]\\u@\\h\\[\\e[00m\\]:\\[\\e[01;34m\\]\\w\\[\\e[00m\\]\\$ ");
    def("PS2", "> ");
    def("HISTFILE", histfile);
    def("HISTSIZE", std::to_string(kHist));
    def("HISTFILESIZE", std::to_string(kHist));
    auto sizes = [&] {
        sh.vars["COLUMNS"] = std::to_string(tty.cols());
        sh.vars["LINES"] = std::to_string(tty.rows());
    };
    sizes();
    if (!command.empty()) {
        int st = sh.run_line(command);
        if (sh.exit_requested) st = sh.exit_code;
        sh.exit_requested = false;
        sh.run_trap("EXIT");
        sh.stop_jobs();
        return st;
    }
    std::string rc = vfs::join(home, ".bashrc");
    if (vfs::is_file(rc)) {
        std::string q = "'";
        for (char ch : rc) q += ch == '\'' ? std::string("'\\''") : std::string(1, ch);
        sh.run_line("source " + q + "'");
    }
    Tty::LineOpts lo;
    lo.history = &opt.history;
    lo.complete = [&](const std::string& l, size_t p, size_t& s) { return complete_word(sh, l, p, s); };
    size_t typed = 0;
    while (!sh.exit_requested && !tty.hung_up()) {
        report_jobs(sh, tty);
        sizes();
        std::string line;
        bool intr = false;
        std::string ps1 = prompt_string(sh, sh.get("PS1"), opt.history.size() + 1);
        if (!tty.read_line(ps1, line, lo, &intr)) {
            if (!tty.hung_up()) tty.write("exit\n");
            break;
        }
        if (intr) {
            sh.last_status = 130;
            continue;
        }
        std::string script = line;
        bool dropped = false;
        while (continued(script) || incomplete(script)) {
            std::string more;
            if (!tty.read_line(prompt_string(sh, sh.get("PS2"), opt.history.size() + 1), more, lo, &intr)) {
                if (!tty.hung_up()) tty.write("nxsh: syntax error: unexpected end of file\n");
                dropped = true;
                break;
            }
            if (intr) {
                dropped = true;
                break;
            }
            if (continued(script)) script.pop_back();
            else script += "\n";
            script += more;
        }
        if (dropped) {
            sh.last_status = intr ? 130 : 2;
            continue;
        }
        if (trim(script).empty()) continue;
        // HISTCONTROL=ignoreboth, as distributions set it.
        if (script[0] != ' ' && (opt.history.empty() || opt.history.back() != script)) {
            opt.history.push_back(script);
            typed++;
            if (opt.history.size() > kHist) opt.history.erase(opt.history.begin());
        }
        tty.interrupted = false;
        sh.cancelled = false;
        sizes();
        sh.run_line(script);
        if (sh.cancelled || tty.interrupted) {
            if (!tty.hung_up()) tty.write("\n");
            sh.last_status = 130;
            sh.cancelled = false;
            tty.interrupted = false;
            sh.exit_requested = false;
        }
        if (sh.exit_requested && !tty.hung_up()) tty.write("exit\n");
    }
    int code = sh.exit_requested ? sh.exit_code : sh.last_status;
    sh.exit_requested = false;
    sh.run_trap("EXIT");
    sh.stop_jobs();
    if (typed) {
        std::string data;
        for (auto& h : opt.history) data += h + "\n";
        vfs::write_file_atomic(histfile, data);
    }
    return code;
}

}  // namespace oc::nxsh
