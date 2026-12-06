// html.cpp — a small, forgiving HTML to Markdown / text converter (for
// webfetch). It is not a full HTML parser: it walks tags in order, drops
// scripts/styles/svg, and keeps the structure a model needs to read a page.
#include <cctype>
#include <string>
#include <vector>

#include "../util.hpp"
#include "tools_internal.hpp"

namespace oc {

namespace {

struct Tag {
    std::string name;   // lower case, without '/'
    bool closing = false;
    bool self_closing = false;
    std::string raw;    // attributes text
};

std::string attr(const std::string& raw, const char* name) {
    std::string low = to_lower(raw);
    std::string key = name;
    size_t pos = 0;
    while ((pos = low.find(key, pos)) != std::string::npos) {
        bool word_start = pos == 0 || isspace((unsigned char)low[pos - 1]);
        size_t p = pos + key.size();
        while (p < low.size() && isspace((unsigned char)low[p])) p++;
        if (!word_start || p >= low.size() || low[p] != '=') { pos += key.size(); continue; }
        p++;
        while (p < low.size() && isspace((unsigned char)low[p])) p++;
        if (p >= raw.size()) return "";
        char q = raw[p];
        if (q == '"' || q == '\'') {
            size_t e = raw.find(q, p + 1);
            if (e == std::string::npos) e = raw.size();
            return html_unescape(raw.substr(p + 1, e - p - 1));
        }
        size_t e = p;
        while (e < raw.size() && !isspace((unsigned char)raw[e]) && raw[e] != '>') e++;
        return html_unescape(raw.substr(p, e - p));
    }
    return "";
}

std::string resolve_url(const std::string& base, const std::string& href) {
    if (href.empty()) return href;
    if (starts_with(href, "http://") || starts_with(href, "https://") || starts_with(href, "mailto:") || starts_with(href, "data:")) return href;
    if (base.empty()) return href;
    size_t scheme_end = base.find("://");
    if (scheme_end == std::string::npos) return href;
    std::string scheme = base.substr(0, scheme_end);
    if (starts_with(href, "//")) return scheme + ":" + href;
    size_t host_end = base.find('/', scheme_end + 3);
    std::string origin = host_end == std::string::npos ? base : base.substr(0, host_end);
    if (href[0] == '/') return origin + href;
    if (href[0] == '#' || href[0] == '?') {
        size_t cut = base.find_first_of(href[0] == '#' ? "#" : "?#");
        return (cut == std::string::npos ? base : base.substr(0, cut)) + href;
    }
    std::string dir = host_end == std::string::npos ? origin + "/" : base.substr(0, base.rfind('/') + 1);
    size_t q = dir.find_first_of("?#");
    if (q != std::string::npos) dir = dir.substr(0, dir.rfind('/', q) + 1);
    std::string url = dir + href;
    // Collapse "/./" and "/../".
    std::string path = url.substr(origin.size());
    std::vector<std::string> out;
    for (const auto& seg : split(path, '/')) {
        if (seg == ".") continue;
        if (seg == "..") { if (out.size() > 1) out.pop_back(); continue; }
        out.push_back(seg);
    }
    return origin + join(out, "/");
}

class Converter {
public:
    Converter(const std::string& html, const std::string& base, bool markdown) : html_(html), base_(base), md_(markdown) {}

    std::string run() {
        size_t i = 0;
        const size_t n = html_.size();
        while (i < n) {
            char c = html_[i];
            if (c == '<') {
                if (html_.compare(i, 4, "<!--") == 0) {
                    size_t e = html_.find("-->", i + 4);
                    i = e == std::string::npos ? n : e + 3;
                    continue;
                }
                if (i + 1 < n && (html_[i + 1] == '!' || html_[i + 1] == '?')) {
                    size_t e = html_.find('>', i);
                    i = e == std::string::npos ? n : e + 1;
                    continue;
                }
                Tag t;
                size_t e = parse_tag(i, t);
                if (e == std::string::npos) { text("<"); i++; continue; }
                i = e;
                if (!t.closing && (t.name == "script" || t.name == "style" || t.name == "noscript" || t.name == "svg" ||
                                   t.name == "template" || t.name == "iframe" || t.name == "head" || t.name == "select")) {
                    if (!t.self_closing) {
                        std::string close = "</" + t.name;
                        size_t c2 = find_ci(close, i);
                        if (c2 == std::string::npos) { i = n; continue; }
                        size_t g = html_.find('>', c2);
                        i = g == std::string::npos ? n : g + 1;
                    }
                    continue;
                }
                tag(t);
                continue;
            }
            size_t e = html_.find('<', i);
            if (e == std::string::npos) e = n;
            text(html_unescape(std::string_view(html_).substr(i, e - i)));
            i = e;
        }
        if (link_open_) emit_raw("](" + href_ + ")");
        // Tidy: trim trailing spaces, collapse 3+ newlines.
        std::string out;
        int nl = 0;
        for (const auto& line : split(out_, '\n')) {
            std::string l = trim_right(line);
            if (l.empty()) {
                if (++nl > 1) continue;
            } else nl = 0;
            out += l + "\n";
        }
        return trim(out) + "\n";
    }

private:
    size_t find_ci(const std::string& needle, size_t from) {
        std::string low_needle = to_lower(needle);
        for (size_t p = from; p + needle.size() <= html_.size(); p++) {
            bool ok = true;
            for (size_t k = 0; k < needle.size() && ok; k++) ok = tolower((unsigned char)html_[p + k]) == low_needle[k];
            if (ok) return p;
        }
        return std::string::npos;
    }

    size_t parse_tag(size_t i, Tag& t) {
        size_t p = i + 1;
        if (p < html_.size() && html_[p] == '/') { t.closing = true; p++; }
        size_t s = p;
        while (p < html_.size() && (isalnum((unsigned char)html_[p]) || html_[p] == '-' || html_[p] == ':')) p++;
        if (p == s) return std::string::npos;
        t.name = to_lower(html_.substr(s, p - s));
        // Find the end, skipping quoted attribute values.
        char q = 0;
        size_t a = p;
        for (; p < html_.size(); p++) {
            char c = html_[p];
            if (q) { if (c == q) q = 0; continue; }
            if (c == '"' || c == '\'') { q = c; continue; }
            if (c == '>') break;
        }
        if (p >= html_.size()) return std::string::npos;
        t.raw = html_.substr(a, p - a);
        if (!t.raw.empty() && t.raw.back() == '/') { t.self_closing = true; t.raw.pop_back(); }
        static const char* kVoid[] = {"br", "hr", "img", "input", "meta", "link", "area", "base", "col", "embed", "source", "wbr"};
        for (const char* v : kVoid)
            if (t.name == v) t.self_closing = true;
        return p + 1;
    }

    void ensure_newlines(int k) {
        if (out_.empty()) return;
        int have = 0;
        for (size_t i = out_.size(); i > 0 && out_[i - 1] == '\n'; i--) have++;
        while (have < k) { out_ += '\n'; have++; }
        space_ = false;
        line_start_ = true;
    }

    void emit_raw(const std::string& s) {
        if (s.empty()) return;
        if (line_start_) {
            out_ += prefix();
            line_start_ = false;
        }
        out_ += s;
    }

    std::string prefix() const {
        std::string p;
        for (int i = 0; i < quote_; i++) p += "> ";
        return p;
    }

    void text(std::string_view s) {
        if (pre_) {
            for (char c : s) {
                if (c == '\n') { out_ += '\n'; line_start_ = true; continue; }
                if (line_start_) { out_ += prefix(); line_start_ = false; }
                out_ += c;
            }
            return;
        }
        std::string word;
        for (char c : s) {
            if (c == ' ' || c == '\n' || c == '\t' || c == '\r') {
                if (!word.empty()) { put_word(word); word.clear(); }
                space_ = true;
            } else word += c;
        }
        if (!word.empty()) put_word(word);
    }

    void put_word(const std::string& w) {
        if (space_ && !line_start_ && !out_.empty() && out_.back() != ' ' && out_.back() != '\n' && out_.back() != '(' && out_.back() != '[')
            emit_raw(" ");
        space_ = false;
        emit_raw(w);
    }

    std::string list_indent() const { return std::string(lists_.empty() ? 0 : (lists_.size() - 1) * 2, ' '); }

    void tag(const Tag& t) {
        const std::string& n = t.name;
        bool open = !t.closing;
        if (n == "br") { if (md_) emit_raw(pre_ ? "" : "  "); out_ += '\n'; line_start_ = true; space_ = false; return; }
        if (n == "hr") { ensure_newlines(2); emit_raw(md_ ? "---" : "----------"); ensure_newlines(2); return; }
        if (n.size() == 2 && n[0] == 'h' && n[1] >= '1' && n[1] <= '6') {
            ensure_newlines(2);
            if (open && md_) emit_raw(std::string((size_t)(n[1] - '0'), '#') + " ");
            return;
        }
        if (n == "p" || n == "div" || n == "section" || n == "article" || n == "header" || n == "footer" || n == "main" || n == "aside" ||
            n == "nav" || n == "form" || n == "figure" || n == "figcaption" || n == "dl" || n == "address" || n == "details" ||
            n == "summary" || n == "fieldset" || n == "caption") {
            ensure_newlines(n == "p" ? 2 : 1);
            return;
        }
        if (n == "dt" || n == "dd") { ensure_newlines(1); if (open && n == "dd") emit_raw(": "); return; }
        if (n == "ul" || n == "ol") {
            if (open) { ensure_newlines(lists_.empty() ? 2 : 1); lists_.push_back(n == "ol" ? 1 : 0); }
            else { if (!lists_.empty()) lists_.pop_back(); ensure_newlines(lists_.empty() ? 2 : 1); }
            return;
        }
        if (n == "li") {
            if (!open) { ensure_newlines(1); return; }
            ensure_newlines(1);
            std::string bullet = "- ";
            if (!lists_.empty() && lists_.back() > 0) bullet = std::to_string(lists_.back()++) + ". ";
            emit_raw(list_indent() + bullet);
            return;
        }
        if (n == "blockquote") {
            ensure_newlines(2);
            if (md_) quote_ += open ? 1 : (quote_ > 0 ? -1 : 0);
            return;
        }
        if (n == "pre") {
            ensure_newlines(open ? 2 : 1);
            if (open) { if (md_) { emit_raw("```"); out_ += '\n'; line_start_ = true; } pre_++; }
            else { if (pre_ > 0) pre_--; if (md_) { if (!out_.empty() && out_.back() != '\n') out_ += '\n'; line_start_ = true; emit_raw("```"); } ensure_newlines(2); }
            return;
        }
        if (n == "code" || n == "kbd" || n == "samp" || n == "tt") {
            if (pre_ || !md_) return;
            if (open) { if (space_) put_space(); emit_raw("`"); }
            else emit_raw("`");
            return;
        }
        if (n == "strong" || n == "b") {
            if (!md_) return;
            if (open) { if (space_) put_space(); emit_raw("**"); }
            else emit_raw("**");
            return;
        }
        if (n == "em" || n == "i") {
            if (!md_) return;
            if (open) { if (space_) put_space(); emit_raw("_"); }
            else emit_raw("_");
            return;
        }
        if (n == "a") {
            if (open) {
                href_ = resolve_url(base_, attr(t.raw, "href"));
                if (starts_with(href_, "javascript:")) href_.clear();
                if (md_ && !href_.empty() && href_[0] != '#') {
                    if (space_) put_space();
                    emit_raw("[");
                    link_open_ = true;
                }
            } else if (link_open_) {
                emit_raw("](" + href_ + ")");
                link_open_ = false;
            }
            return;
        }
        if (n == "img") {
            std::string alt = attr(t.raw, "alt");
            if (!md_) { if (!alt.empty()) { if (space_) put_space(); emit_raw("[" + alt + "]"); } return; }
            std::string src = resolve_url(base_, attr(t.raw, "src"));
            if (src.empty() || starts_with(src, "data:")) { if (!alt.empty()) emit_raw(alt); return; }
            if (space_) put_space();
            emit_raw("![" + alt + "](" + src + ")");
            return;
        }
        if (n == "table") { ensure_newlines(2); table_row_ = 0; return; }
        if (n == "tr") {
            if (open) { ensure_newlines(1); cells_ = 0; }
            else {
                if (md_ && cells_ > 0) {
                    emit_raw(" |");
                    if (table_row_ == 0) {
                        out_ += '\n';
                        line_start_ = true;
                        std::string sep = "|";
                        for (int k = 0; k < cells_; k++) sep += " --- |";
                        emit_raw(sep);
                    }
                }
                table_row_++;
                ensure_newlines(1);
            }
            return;
        }
        if (n == "td" || n == "th") {
            if (open) { emit_raw(md_ ? (cells_ == 0 ? "| " : " | ") : (cells_ == 0 ? "" : "\t")); cells_++; space_ = false; }
            return;
        }
        if (n == "input" || n == "button" || n == "textarea" || n == "label") {
            if (open && n == "input") {
                std::string v = attr(t.raw, "value");
                if (v.empty()) v = attr(t.raw, "placeholder");
                if (!v.empty()) { if (space_) put_space(); emit_raw("[" + v + "]"); }
            }
            return;
        }
    }

    void put_space() {
        if (!line_start_ && !out_.empty() && out_.back() != ' ' && out_.back() != '\n') emit_raw(" ");
        space_ = false;
    }

    const std::string& html_;
    std::string base_;
    bool md_;
    std::string out_;
    bool space_ = false;
    bool line_start_ = true;
    int pre_ = 0;
    int quote_ = 0;
    std::vector<int> lists_;   // 0 = bullets, n = next number
    std::string href_;
    bool link_open_ = false;
    int cells_ = 0;
    int table_row_ = 0;
};

}  // namespace

std::string html_to_markdown(const std::string& html, const std::string& base_url) { return Converter(html, base_url, true).run(); }

std::string html_to_text(const std::string& html) { return Converter(html, "", false).run(); }

std::string html_title(const std::string& html) {
    std::string low = to_lower(html.substr(0, std::min<size_t>(html.size(), 200000)));
    size_t a = low.find("<title");
    if (a == std::string::npos) return "";
    a = low.find('>', a);
    if (a == std::string::npos) return "";
    size_t b = low.find("</title", a);
    if (b == std::string::npos) return "";
    return trim(html_unescape(html.substr(a + 1, b - a - 1)));
}

}  // namespace oc
