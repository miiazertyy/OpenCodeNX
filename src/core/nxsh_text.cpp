// nxsh_text.cpp — the text commands of nxsh (Phase 6.1b): sort with keys,
// paste, comm, join, fold, column, tac, expr, yes, shuf, expand, unexpand,
// seq, od, hexdump, xxd, cmp, diff and split. They follow GNU coreutils and
// diffutils in the C locale, so scripts print what they print on Linux.
#include <algorithm>
#include <cerrno>
#include <cfloat>
#include <climits>
#include <cmath>
#include <cstring>
#include <ctime>
#include <map>
#include <string>
#include <string_view>

#include "diff.hpp"
#include "nxsh.hpp"
#include "nxsh_cmd.hpp"
#include "nxsh_regex.hpp"
#include "util.hpp"
#include "vfs.hpp"

namespace oc::nxsh {

// Records of a text: split at `sep`, without it; a last record without one counts.
void split_records(const std::string& d, char sep, std::vector<std::string>& out) {
    size_t s = 0;
    while (s < d.size()) {
        size_t e = d.find(sep, s);
        if (e == std::string::npos) { out.push_back(d.substr(s)); break; }
        out.push_back(d.substr(s, e - s));
        s = e + 1;
    }
}

namespace {

bool read_lines(Cmd& c, std::vector<std::string> files, std::vector<std::string>& lines, char sep = '\n') {
    if (files.empty()) files.push_back("-");
    for (auto& f : files) {
        std::string d;
        if (!c.read_input(f, d)) return false;
        split_records(d, sep, lines);
    }
    return true;
}

bool is_blank(char ch) { return ch == ' ' || ch == '\t'; }

// "-k 2", "-k2", "--key=2", "--key 2": the value of an option that may be given
// in any of these ways. Moves i past what it used. False when it isn't `opt`.
bool opt_value(const std::vector<std::string>& a, size_t& i, char short_name, const char* long_name, std::string& v) {
    const std::string& s = a[i];
    if (short_name && s.size() >= 2 && s[0] == '-' && s[1] == short_name) {
        if (s.size() > 2) { v = s.substr(2); return true; }
        if (i + 1 < a.size()) { v = a[++i]; return true; }
        v.clear();
        return true;
    }
    if (long_name) {
        std::string l = std::string("--") + long_name;
        if (s == l) { v = i + 1 < a.size() ? a[++i] : ""; return true; }
        if (starts_with(s, l + "=")) { v = s.substr(l.size() + 1); return true; }
    }
    return false;
}

// ─── cat ─────────────────────────────────────────────────────────────────────

int c_cat(Cmd& c) {
    bool number = false, nonblank = false, ends = false, tabs = false, nonprint = false, squeeze = false;
    std::vector<std::string> files;
    for (size_t i = 1; i < c.args.size(); i++) {
        const std::string& a = c.args[i];
        if (a == "-" || a.empty() || a[0] != '-') { files.push_back(a); continue; }
        static const std::map<std::string, std::string> longs = {
            {"--show-all", "A"}, {"--number-nonblank", "b"}, {"--show-ends", "E"}, {"--number", "n"},
            {"--squeeze-blank", "s"}, {"--show-tabs", "T"}, {"--show-nonprinting", "v"}};
        std::string flags = a.substr(1);
        if (a[1] == '-') {
            auto it = longs.find(a);
            if (it == longs.end()) return c.fail("unrecognized option '" + a + "'");
            flags = it->second;
        }
        for (char ch : flags) {
            switch (ch) {
                case 'A': nonprint = ends = tabs = true; break;
                case 'b': nonblank = number = true; break;
                case 'e': nonprint = ends = true; break;
                case 'E': ends = true; break;
                case 'n': number = true; break;
                case 's': squeeze = true; break;
                case 't': nonprint = tabs = true; break;
                case 'T': tabs = true; break;
                case 'v': nonprint = true; break;
                case 'u': break;
                default: return c.fail(std::string("invalid option -- '") + ch + "'");
            }
        }
    }
    if (files.empty()) files.push_back("-");
    bool plain = !number && !ends && !tabs && !nonprint && !squeeze;
    int status = 0;
    long long line_no = 0;
    bool at_start = true, prev_blank = false;
    for (auto& f : files) {
        std::string d;
        if (!c.read_input(f, d)) { status = 1; continue; }
        if (plain) { c.out += d; continue; }
        std::string o;
        o.reserve(d.size() + d.size() / 8);
        for (size_t i = 0; i < d.size(); i++) {
            unsigned char ch = (unsigned char)d[i];
            if (at_start) {
                bool blank = ch == '\n';
                if (squeeze && blank && prev_blank) continue;
                prev_blank = blank;
                if (number && !(nonblank && blank)) {
                    char buf[32];
                    snprintf(buf, sizeof buf, "%6lld\t", ++line_no);
                    o += buf;
                }
                at_start = false;
            }
            if (ch == '\n') {
                if (ends) o += '$';
                o += '\n';
                at_start = true;
                continue;
            }
            if (ch == '\t') { o += tabs ? "^I" : "\t"; continue; }
            if (nonprint) {
                if (ch >= 128) { o += "M-"; ch -= 128; }
                if (ch < 32) { o += '^'; o += (char)(ch + 64); continue; }
                if (ch == 127) { o += "^?"; continue; }
            }
            o += (char)ch;
        }
        c.out += o;
    }
    return status;
}

// ─── sort ────────────────────────────────────────────────────────────────────

struct SortKey {
    size_t sf = 0, sc = 0;            // start: fields and characters to skip
    size_t ef = SIZE_MAX, ec = 0;     // end field (0-based, SIZE_MAX: end of line); ec 0: end of field
    bool sb = false, eb = false;      // skip leading blanks
    bool num = false, gen = false, human = false, month = false, version = false, random = false;
    bool fold = false, dict = false, nonprint = false, rev = false;
    bool any_opt = false;
};

bool sort_opt(SortKey& k, char ch, bool start) {
    switch (ch) {
        case 'b': (start ? k.sb : k.eb) = true; break;
        case 'd': k.dict = true; break;
        case 'f': k.fold = true; break;
        case 'g': k.gen = true; break;
        case 'h': k.human = true; break;
        case 'i': k.nonprint = true; break;
        case 'M': k.month = true; break;
        case 'n': k.num = true; break;
        case 'R': k.random = true; break;
        case 'r': k.rev = true; break;
        case 'V': k.version = true; break;
        default: return false;
    }
    k.any_opt = true;
    return true;
}

bool parse_keydef(const std::string& s, SortKey& k, std::string& err) {
    size_t i = 0;
    auto num = [&](size_t& out) {
        size_t st = i;
        out = 0;
        while (i < s.size() && isdigit((unsigned char)s[i])) out = out * 10 + (size_t)(s[i++] - '0');
        return i > st;
    };
    size_t f = 0, ch = 0;
    if (!num(f) || f == 0) { err = "invalid number at field start: invalid count at start of '" + s + "'"; return false; }
    k.sf = f - 1;
    if (i < s.size() && s[i] == '.') {
        i++;
        if (!num(ch) || ch == 0) { err = "character offset is zero: invalid field specification '" + s + "'"; return false; }
        k.sc = ch - 1;
    }
    while (i < s.size() && s[i] != ',')
        if (!sort_opt(k, s[i++], true)) { err = "stray character in field spec: invalid field specification '" + s + "'"; return false; }
    if (i < s.size() && s[i] == ',') {
        i++;
        if (!num(f) || f == 0) { err = "invalid number after ',': invalid count at start of '" + s.substr(i) + "'"; return false; }
        k.ef = f - 1;
        k.ec = 0;
        if (i < s.size() && s[i] == '.') {
            i++;
            num(ch);
            k.ec = ch;
        }
        while (i < s.size())
            if (!sort_opt(k, s[i++], false)) { err = "stray character in field spec: invalid field specification '" + s + "'"; return false; }
    }
    return true;
}

struct Sorter {
    std::vector<SortKey> keys;
    SortKey global;
    int tab = -1;                 // -t
    bool stable = false, unique = false;
    uint64_t seed = 0;

    // GNU sort's begfield / limfield.
    std::string_view key_text(const SortKey& k, std::string_view line) const {
        const char* ptr = line.data();
        const char* lim = ptr + line.size();
        const char* beg = ptr;
        size_t sword = k.sf;
        if (tab >= 0) {
            while (beg < lim && sword--) {
                while (beg < lim && *beg != (char)tab) beg++;
                if (beg < lim) beg++;
            }
        } else {
            while (beg < lim && sword--) {
                while (beg < lim && is_blank(*beg)) beg++;
                while (beg < lim && !is_blank(*beg)) beg++;
            }
        }
        if (k.sb) while (beg < lim && is_blank(*beg)) beg++;
        beg = std::min(lim, beg + k.sc);
        const char* end = lim;
        if (k.ef != SIZE_MAX) {
            end = ptr;
            size_t eword = k.ef, echar = k.ec;
            if (echar == 0) eword++;
            if (tab >= 0) {
                while (end < lim && eword--) {
                    while (end < lim && *end != (char)tab) end++;
                    if (end < lim && (eword || echar)) end++;
                }
            } else {
                while (end < lim && eword--) {
                    while (end < lim && is_blank(*end)) end++;
                    while (end < lim && !is_blank(*end)) end++;
                }
            }
            if (echar != 0) {
                if (k.eb) while (end < lim && is_blank(*end)) end++;
                end = std::min(lim, end + echar);
            }
        }
        if (end < beg) end = beg;
        return std::string_view(beg, (size_t)(end - beg));
    }

    static long double plain_num(std::string_view s, bool* ok = nullptr) {
        size_t i = 0;
        while (i < s.size() && is_blank(s[i])) i++;
        bool neg = false;
        if (i < s.size() && s[i] == '-') { neg = true; i++; }
        long double v = 0;
        bool digits = false;
        while (i < s.size() && isdigit((unsigned char)s[i])) { v = v * 10 + (s[i++] - '0'); digits = true; }
        if (i < s.size() && s[i] == '.') {
            i++;
            long double scale = 0.1L;
            while (i < s.size() && isdigit((unsigned char)s[i])) { v += (s[i++] - '0') * scale; scale /= 10; digits = true; }
        }
        if (ok) *ok = digits;
        return neg ? -v : v;
    }

    static int month_of(std::string_view s) {
        static const char* names[] = {"JAN", "FEB", "MAR", "APR", "MAY", "JUN", "JUL", "AUG", "SEP", "OCT", "NOV", "DEC"};
        size_t i = 0;
        while (i < s.size() && is_blank(s[i])) i++;
        if (s.size() - i < 3) return 0;
        char m[4] = {(char)toupper((unsigned char)s[i]), (char)toupper((unsigned char)s[i + 1]), (char)toupper((unsigned char)s[i + 2]), 0};
        for (int k = 0; k < 12; k++) if (!strcmp(m, names[k])) return k + 1;
        return 0;
    }

    static int human_cmp(std::string_view a, std::string_view b) {
        auto parse = [](std::string_view s, long double& v) {
            bool ok;
            v = plain_num(s, &ok);
            size_t i = 0;
            while (i < s.size() && (is_blank(s[i]) || s[i] == '-' || s[i] == '.' || isdigit((unsigned char)s[i]))) i++;
            static const char* units = "KMGTPEZY";
            int u = 0;
            if (i < s.size()) {
                char ch = s[i] == 'k' ? 'K' : s[i];
                const char* p = strchr(units, ch);
                if (p && ch) u = (int)(p - units) + 1;
            }
            return v < 0 ? -u : u;
        };
        long double va, vb;
        int ua = parse(a, va), ub = parse(b, vb);
        if (ua != ub) return ua < ub ? -1 : 1;
        return va < vb ? -1 : va > vb ? 1 : 0;
    }

    static int ver_order(int ch) {
        if (isdigit(ch)) return 0;
        if (isalpha(ch)) return ch;
        if (ch == '~') return -1;
        return ch + 256;
    }
    static int verrevcmp(std::string_view a, std::string_view b) {
        size_t i = 0, j = 0;
        while (i < a.size() || j < b.size()) {
            int first_diff = 0;
            while ((i < a.size() && !isdigit((unsigned char)a[i])) || (j < b.size() && !isdigit((unsigned char)b[j]))) {
                int ac = i < a.size() ? ver_order((unsigned char)a[i]) : 0;
                int bc = j < b.size() ? ver_order((unsigned char)b[j]) : 0;
                if (ac != bc) return ac - bc;
                i++;
                j++;
            }
            while (i < a.size() && a[i] == '0') i++;
            while (j < b.size() && b[j] == '0') j++;
            while (i < a.size() && j < b.size() && isdigit((unsigned char)a[i]) && isdigit((unsigned char)b[j])) {
                if (!first_diff) first_diff = a[i] - b[j];
                i++;
                j++;
            }
            if (i < a.size() && isdigit((unsigned char)a[i])) return 1;
            if (j < b.size() && isdigit((unsigned char)b[j])) return -1;
            if (first_diff) return first_diff;
        }
        return 0;
    }

    uint64_t hash(std::string_view s) const {
        uint64_t h = 1469598103934665603ull ^ seed;
        for (char ch : s) { h ^= (unsigned char)ch; h *= 1099511628211ull; }
        h ^= h >> 29;
        h *= 0xbf58476d1ce4e5b9ull;
        return h ^ (h >> 32);
    }

    static std::string filtered(std::string_view s, const SortKey& k) {
        std::string o;
        o.reserve(s.size());
        for (char ch : s) {
            unsigned char u = (unsigned char)ch;
            if (k.dict && !(isalnum(u) || is_blank(ch))) continue;
            if (k.nonprint && !(u >= 32 && u < 127)) continue;
            o += k.fold ? (char)toupper(u) : ch;
        }
        return o;
    }

    int compare_key(const SortKey& k, std::string_view a, std::string_view b) const {
        int d = 0;
        if (k.num) {
            long double x = plain_num(a), y = plain_num(b);
            d = x < y ? -1 : x > y ? 1 : 0;
        } else if (k.gen) {
            std::string sa(a), sb(b);
            char *ea, *eb;
            long double x = strtold(sa.c_str(), &ea), y = strtold(sb.c_str(), &eb);
            bool oka = ea != sa.c_str() && !std::isnan(x), okb = eb != sb.c_str() && !std::isnan(y);
            if (!oka || !okb) d = oka == okb ? 0 : oka ? 1 : -1;
            else d = x < y ? -1 : x > y ? 1 : 0;
        } else if (k.human) {
            d = human_cmp(a, b);
        } else if (k.month) {
            d = month_of(a) - month_of(b);
        } else if (k.version) {
            d = verrevcmp(a, b);
        } else if (k.random) {
            uint64_t x = hash(a), y = hash(b);
            d = x < y ? -1 : x > y ? 1 : 0;
            if (!d) d = a.compare(b);
        } else if (k.fold || k.dict || k.nonprint) {
            std::string x = filtered(a, k), y = filtered(b, k);
            d = x.compare(y);
        } else {
            size_t n = std::min(a.size(), b.size());
            d = n ? memcmp(a.data(), b.data(), n) : 0;
            if (!d) d = a.size() < b.size() ? -1 : a.size() > b.size() ? 1 : 0;
        }
        if (d) d = d < 0 ? -1 : 1;
        return k.rev ? -d : d;
    }

    // Keys only (what -u and -c compare); full() adds the last-resort comparison.
    int keys_cmp(std::string_view a, std::string_view b) const {
        if (keys.empty()) {
            SortKey whole = global;
            whole.sb = whole.eb = false;
            std::string_view x = a, y = b;
            if (global.sb) {
                while (!x.empty() && is_blank(x.front())) x.remove_prefix(1);
                while (!y.empty() && is_blank(y.front())) y.remove_prefix(1);
            }
            return compare_key(whole, x, y);
        }
        for (auto& k : keys) {
            int d = compare_key(k, key_text(k, a), key_text(k, b));
            if (d) return d;
        }
        return 0;
    }
    int full(std::string_view a, std::string_view b) const {
        int d = keys_cmp(a, b);
        if (d || stable || unique) return d;
        bool plain = keys.empty() && !global.num && !global.gen && !global.human && !global.month && !global.version &&
                     !global.random && !global.fold && !global.dict && !global.nonprint && !global.sb;
        if (plain) return 0;   // already compared byte by byte
        size_t n = std::min(a.size(), b.size());
        d = n ? memcmp(a.data(), b.data(), n) : 0;
        if (!d) d = a.size() < b.size() ? -1 : a.size() > b.size() ? 1 : 0;
        if (d) d = d < 0 ? -1 : 1;
        return global.rev ? -d : d;
    }
};

int c_sort(Cmd& c) {
    Sorter s;
    std::vector<std::string> files, keydefs;
    std::string outfile;
    bool check = false, quiet_check = false, zero = false, has_out = false;
    const auto& a = c.args;
    bool end = false;
    for (size_t i = 1; i < a.size(); i++) {
        std::string v;
        if (end || a[i] == "-" || a[i].empty() || a[i][0] != '-') { files.push_back(a[i]); continue; }
        if (a[i] == "--") { end = true; continue; }
        if (opt_value(a, i, 'k', "key", v)) { keydefs.push_back(v); continue; }
        if (opt_value(a, i, 't', "field-separator", v)) {
            if (v == "\\0") s.tab = 0;
            else if (v.size() != 1) return c.fail(v.empty() ? "empty tab" : "multi-character tab '" + v + "'", 2);
            else s.tab = (unsigned char)v[0];
            continue;
        }
        if (opt_value(a, i, 'o', "output", v)) { outfile = v; has_out = true; continue; }
        if (opt_value(a, i, 'S', "buffer-size", v) || opt_value(a, i, 'T', "temporary-directory", v) ||
            opt_value(a, i, 0, "parallel", v) || opt_value(a, i, 0, "random-source", v) || opt_value(a, i, 0, "batch-size", v))
            continue;
        if (a[i][1] == '-') {
            std::string l = a[i].substr(2);
            static const std::map<std::string, char> longs = {
                {"ignore-leading-blanks", 'b'}, {"dictionary-order", 'd'}, {"ignore-case", 'f'}, {"general-numeric-sort", 'g'},
                {"human-numeric-sort", 'h'}, {"ignore-nonprinting", 'i'}, {"month-sort", 'M'}, {"numeric-sort", 'n'},
                {"random-sort", 'R'}, {"reverse", 'r'}, {"version-sort", 'V'}, {"stable", 's'}, {"unique", 'u'},
                {"zero-terminated", 'z'}, {"merge", 'm'}};
            if (l == "check" || l == "check=diagnose-first") check = true;
            else if (l == "check=quiet" || l == "check=silent") check = quiet_check = true;
            else if (starts_with(l, "sort=")) {
                std::string w = l.substr(5);
                char ch = w == "general-numeric" ? 'g' : w == "human-numeric" ? 'h' : w == "month" ? 'M' : w == "numeric" ? 'n' :
                          w == "random" ? 'R' : w == "version" ? 'V' : 0;
                if (!ch) return c.fail("invalid argument '" + w + "' for '--sort'", 2);
                sort_opt(s.global, ch, true);
            } else if (longs.count(l)) {
                char ch = longs.at(l);
                if (ch == 's') s.stable = true;
                else if (ch == 'u') s.unique = true;
                else if (ch == 'z') zero = true;
                else if (ch != 'm') { sort_opt(s.global, ch, true); if (ch == 'b') s.global.eb = true; }
            } else {
                return c.fail("unrecognized option '" + a[i] + "'", 2);
            }
            continue;
        }
        for (size_t k = 1; k < a[i].size(); k++) {
            char ch = a[i][k];
            if (strchr("ktoST", ch)) {
                v = k + 1 < a[i].size() ? a[i].substr(k + 1) : (i + 1 < a.size() ? a[++i] : "");
                if (ch == 'k') keydefs.push_back(v);
                else if (ch == 'o') { outfile = v; has_out = true; }
                else if (ch == 't') {
                    if (v == "\\0") s.tab = 0;
                    else if (v.size() != 1) return c.fail(v.empty() ? "empty tab" : "multi-character tab '" + v + "'", 2);
                    else s.tab = (unsigned char)v[0];
                }
                break;
            }
            if (ch == 's') s.stable = true;
            else if (ch == 'u') s.unique = true;
            else if (ch == 'z') zero = true;
            else if (ch == 'c') check = true;
            else if (ch == 'C') check = quiet_check = true;
            else if (ch == 'm') {}
            else if (sort_opt(s.global, ch, true)) { if (ch == 'b') s.global.eb = true; }
            else return c.fail(std::string("invalid option -- '") + ch + "'", 2);
        }
    }
    for (auto& kd : keydefs) {
        SortKey k;
        std::string err;
        if (!parse_keydef(kd, k, err)) return c.fail(err, 2);
        if (!k.any_opt) {
            bool sb = s.global.sb;
            SortKey g = s.global;
            g.sf = k.sf; g.sc = k.sc; g.ef = k.ef; g.ec = k.ec;
            g.sb = sb;
            g.eb = sb;
            k = g;
        }
        s.keys.push_back(k);
    }
    if (s.global.random || std::any_of(s.keys.begin(), s.keys.end(), [](const SortKey& k) { return k.random; })) s.seed = random_u64();
    char sep = zero ? '\0' : '\n';
    if (files.empty()) files.push_back("-");
    if (check) {
        if (files.size() > 1) return c.fail("extra operand '" + files[1] + "' not allowed with -c", 2);
        std::vector<std::string> lines;
        if (!read_lines(c, files, lines, sep)) return 2;
        for (size_t i = 1; i < lines.size(); i++) {
            int d = s.full(lines[i - 1], lines[i]);
            if (d > 0 || (s.unique && s.keys_cmp(lines[i - 1], lines[i]) == 0)) {
                if (!quiet_check) c.err += "sort: " + files[0] + ":" + std::to_string(i + 1) + ": disorder: " + lines[i] + "\n";
                return 1;
            }
        }
        return 0;
    }
    std::vector<std::string> lines;
    if (!read_lines(c, files, lines, sep)) return 2;
    std::stable_sort(lines.begin(), lines.end(), [&](const std::string& x, const std::string& y) { return s.full(x, y) < 0; });
    std::string result;
    for (size_t i = 0; i < lines.size(); i++) {
        if (s.unique && i > 0 && s.keys_cmp(lines[i - 1], lines[i]) == 0) continue;
        result += lines[i];
        result += sep;
    }
    if (has_out) c.write_file(c.path(outfile), result, false);
    else c.out += result;
    return c.err.empty() ? 0 : 2;
}

// ─── paste, comm, join ───────────────────────────────────────────────────────

// paste's delimiter list: \n \t \\ and \0 (no delimiter).
std::vector<std::string> paste_delims(const std::string& s) {
    std::vector<std::string> d;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '\\' && i + 1 < s.size()) {
            char n = s[++i];
            d.push_back(n == 'n' ? "\n" : n == 't' ? "\t" : n == '0' ? "" : n == '\\' ? "\\" : std::string(1, n));
        } else {
            d.push_back(std::string(1, s[i]));
        }
    }
    if (d.empty()) d.push_back("");
    return d;
}

int c_paste(Cmd& c) {
    bool serial = false, zero = false;
    std::string dl = "\t";
    std::vector<std::string> files;
    for (size_t i = 1; i < c.args.size(); i++) {
        const std::string& a = c.args[i];
        std::string v;
        if (a == "-" || a.empty() || a[0] != '-') { files.push_back(a); continue; }
        if (opt_value(c.args, i, 0, "delimiters", v)) { dl = v; continue; }
        if (a == "--serial") { serial = true; continue; }
        if (a == "--zero-terminated") { zero = true; continue; }
        for (size_t k = 1; k < a.size(); k++) {
            if (a[k] == 's') serial = true;
            else if (a[k] == 'z') zero = true;
            else if (a[k] == 'd') { dl = k + 1 < a.size() ? a.substr(k + 1) : (i + 1 < c.args.size() ? c.args[++i] : ""); break; }
            else return c.fail(std::string("invalid option -- '") + a[k] + "'");
        }
    }
    if (files.empty()) files.push_back("-");
    char sep = zero ? '\0' : '\n';
    auto delims = paste_delims(dl);
    std::vector<std::vector<std::string>> data(files.size());
    std::vector<std::string> stdin_lines;
    bool stdin_read = false;
    for (size_t i = 0; i < files.size(); i++) {
        if (files[i] == "-") {
            if (!stdin_read) { split_records(*c.in, sep, stdin_lines); stdin_read = true; }
            continue;
        }
        std::string d;
        if (!c.read_input(files[i], d)) return 1;
        split_records(d, sep, data[i]);
    }
    if (serial) {
        for (size_t i = 0; i < files.size(); i++) {
            const auto& ls = files[i] == "-" ? stdin_lines : data[i];
            for (size_t k = 0; k < ls.size(); k++) {
                if (k) c.out += delims[(k - 1) % delims.size()];
                c.out += ls[k];
            }
            c.out += sep;
            if (files[i] == "-") stdin_lines.clear();
        }
        return 0;
    }
    std::vector<size_t> pos(files.size(), 0);
    size_t stdin_pos = 0;
    for (;;) {
        std::string line;
        bool any = false;
        for (size_t i = 0; i < files.size(); i++) {
            std::string cell;
            if (files[i] == "-") {
                if (stdin_pos < stdin_lines.size()) { cell = stdin_lines[stdin_pos++]; any = true; }
            } else if (pos[i] < data[i].size()) {
                cell = data[i][pos[i]++];
                any = true;
            }
            line += cell;
            if (i + 1 < files.size()) line += delims[i % delims.size()];
        }
        if (!any) break;
        c.out += line;
        c.out += sep;
        if (c.out.size() > (256u << 20)) break;
    }
    return 0;
}

int c_comm(Cmd& c) {
    bool s1 = false, s2 = false, s3 = false, zero = false, total = false;
    std::string delim = "\t";
    std::vector<std::string> files;
    for (size_t i = 1; i < c.args.size(); i++) {
        const std::string& a = c.args[i];
        std::string v;
        if (a == "-" || a.empty() || a[0] != '-') { files.push_back(a); continue; }
        if (opt_value(c.args, i, 0, "output-delimiter", v)) { delim = v; continue; }
        if (a == "--total") { total = true; continue; }
        if (a == "--zero-terminated") { zero = true; continue; }
        if (a == "--check-order" || a == "--nocheck-order") continue;
        for (size_t k = 1; k < a.size(); k++) {
            if (a[k] == '1') s1 = true;
            else if (a[k] == '2') s2 = true;
            else if (a[k] == '3') s3 = true;
            else if (a[k] == 'z') zero = true;
            else return c.fail(std::string("invalid option -- '") + a[k] + "'");
        }
    }
    if (files.size() != 2) return c.fail(files.size() < 2 ? "missing operand" : "extra operand '" + files[2] + "'");
    char sep = zero ? '\0' : '\n';
    std::vector<std::string> A, B;
    if (!read_lines(c, {files[0]}, A, sep) || !read_lines(c, {files[1]}, B, sep)) return 1;
    std::string p2 = s1 ? "" : delim, p3 = (s1 ? "" : delim) + (s2 ? "" : delim);
    size_t i = 0, j = 0, n1 = 0, n2 = 0, n3 = 0;
    while (i < A.size() || j < B.size()) {
        int d = i >= A.size() ? 1 : j >= B.size() ? -1 : A[i].compare(B[j]);
        if (d < 0) { n1++; if (!s1) { c.out += A[i]; c.out += sep; } i++; }
        else if (d > 0) { n2++; if (!s2) { c.out += p2 + B[j]; c.out += sep; } j++; }
        else { n3++; if (!s3) { c.out += p3 + A[i]; c.out += sep; } i++; j++; }
    }
    if (total) c.out += std::to_string(n1) + delim + std::to_string(n2) + delim + std::to_string(n3) + delim + "total" + sep;
    return 0;
}

int c_join(Cmd& c) {
    size_t f1 = 1, f2 = 1;
    int tab = -1;
    bool unp1 = false, unp2 = false, only = false, icase = false, header = false, zero = false, has_o = false;
    std::string empty, ofmt;
    std::vector<std::string> files;
    for (size_t i = 1; i < c.args.size(); i++) {
        const std::string& a = c.args[i];
        std::string v;
        if (a == "-" || a.empty() || a[0] != '-') { files.push_back(a); continue; }
        if (opt_value(c.args, i, '1', nullptr, v)) { f1 = (size_t)atoi(v.c_str()); continue; }
        if (opt_value(c.args, i, '2', nullptr, v)) { f2 = (size_t)atoi(v.c_str()); continue; }
        if (opt_value(c.args, i, 'j', nullptr, v)) { f1 = f2 = (size_t)atoi(v.c_str()); continue; }
        if (opt_value(c.args, i, 't', nullptr, v)) { tab = v.empty() ? '\n' : (unsigned char)v[0]; continue; }
        if (opt_value(c.args, i, 'e', nullptr, v)) { empty = v; continue; }
        if (opt_value(c.args, i, 'o', nullptr, v)) { ofmt += (ofmt.empty() ? "" : ",") + v; has_o = true; continue; }
        if (opt_value(c.args, i, 'a', nullptr, v)) { (v == "2" ? unp2 : unp1) = true; continue; }
        if (opt_value(c.args, i, 'v', nullptr, v)) { (v == "2" ? unp2 : unp1) = true; only = true; continue; }
        if (a == "-i" || a == "--ignore-case") icase = true;
        else if (a == "--header") header = true;
        else if (a == "-z" || a == "--zero-terminated") zero = true;
        else if (a == "--check-order" || a == "--nocheck-order") {}
        else return c.fail("invalid option -- '" + a.substr(1) + "'");
    }
    if (files.size() != 2) return c.fail(files.size() < 2 ? "missing operand" : "extra operand '" + files[2] + "'");
    if (f1 == 0 || f2 == 0) return c.fail("invalid field number");
    char sep = zero ? '\0' : '\n';
    std::vector<std::string> A, B;
    if (!read_lines(c, {files[0]}, A, sep) || !read_lines(c, {files[1]}, B, sep)) return 1;
    auto fields = [&](const std::string& l) {
        std::vector<std::string> f;
        if (tab >= 0) {
            if (tab == '\n') { f.push_back(l); return f; }
            f = split(l, (char)tab, true);
            if (l.empty()) f.clear();
        } else {
            size_t i = 0;
            while (i < l.size()) {
                while (i < l.size() && is_blank(l[i])) i++;
                if (i >= l.size()) break;
                size_t st = i;
                while (i < l.size() && !is_blank(l[i])) i++;
                f.push_back(l.substr(st, i - st));
            }
        }
        return f;
    };
    std::vector<std::vector<std::string>> FA, FB;
    for (auto& l : A) FA.push_back(fields(l));
    for (auto& l : B) FB.push_back(fields(l));
    auto key = [&](const std::vector<std::string>& f, size_t n) { return n <= f.size() ? f[n - 1] : std::string(); };
    auto cmp = [&](const std::string& x, const std::string& y) { return icase ? to_lower(x).compare(to_lower(y)) : x.compare(y); };
    std::string osep = tab >= 0 && tab != '\n' ? std::string(1, (char)tab) : " ";
    // -o: a list of 0 (the join field) and FILE.FIELD.
    std::vector<std::pair<int, size_t>> spec;
    bool autofmt = false;
    if (has_o) {
        if (ofmt == "auto") autofmt = true;
        else {
            for (auto& part : split(replace_all(ofmt, " ", ","), ',', false)) {
                if (part == "0") { spec.push_back({0, 0}); continue; }
                size_t dot = part.find('.');
                if (dot == std::string::npos || (part[0] != '1' && part[0] != '2')) return c.fail("invalid field specifier: '" + part + "'");
                spec.push_back({part[0] - '0', (size_t)atoi(part.c_str() + dot + 1)});
            }
        }
    }
    size_t auto1 = FA.empty() ? 0 : FA[0].size(), auto2 = FB.empty() ? 0 : FB[0].size();
    auto emit = [&](const std::vector<std::string>* a, const std::vector<std::string>* b) {
        std::vector<std::string> out;
        std::string k = a ? key(*a, f1) : key(*b, f2);
        auto get = [&](const std::vector<std::string>* f, size_t n) {
            return f && n >= 1 && n <= f->size() ? (*f)[n - 1] : empty;
        };
        if (!spec.empty()) {
            for (auto& s : spec) out.push_back(s.first == 0 ? k : get(s.first == 1 ? a : b, s.second));
        } else if (autofmt) {
            out.push_back(k);
            for (size_t n = 1; n <= auto1; n++) if (n != f1) out.push_back(get(a, n));
            for (size_t n = 1; n <= auto2; n++) if (n != f2) out.push_back(get(b, n));
        } else {
            out.push_back(k.empty() && !(a ? a->size() >= f1 : b->size() >= f2) ? empty : k);
            if (a) for (size_t n = 1; n <= a->size(); n++) if (n != f1) out.push_back((*a)[n - 1]);
            if (b) for (size_t n = 1; n <= b->size(); n++) if (n != f2) out.push_back((*b)[n - 1]);
        }
        c.out += join(out, osep);
        c.out += sep;
    };
    size_t i = 0, j = 0;
    if (header && !FA.empty() && !FB.empty()) { emit(&FA[0], &FB[0]); i = j = 1; }
    while (i < FA.size() && j < FB.size()) {
        int d = cmp(key(FA[i], f1), key(FB[j], f2));
        if (d < 0) { if (unp1) emit(&FA[i], nullptr); i++; }
        else if (d > 0) { if (unp2) emit(nullptr, &FB[j]); j++; }
        else {
            size_t i2 = i, j2 = j;
            while (i2 < FA.size() && cmp(key(FA[i2], f1), key(FA[i], f1)) == 0) i2++;
            while (j2 < FB.size() && cmp(key(FB[j2], f2), key(FB[j], f2)) == 0) j2++;
            if (!only)
                for (size_t x = i; x < i2; x++)
                    for (size_t y = j; y < j2; y++) emit(&FA[x], &FB[y]);
            i = i2;
            j = j2;
        }
    }
    for (; unp1 && i < FA.size(); i++) emit(&FA[i], nullptr);
    for (; unp2 && j < FB.size(); j++) emit(nullptr, &FB[j]);
    return 0;
}

// ─── fold, column, tac, expand, unexpand ─────────────────────────────────────

int c_fold(Cmd& c) {
    size_t width = 80;
    bool spaces = false, bytes = false;
    std::vector<std::string> files;
    for (size_t i = 1; i < c.args.size(); i++) {
        const std::string& a = c.args[i];
        std::string v;
        if (a == "-" || a.empty() || a[0] != '-') { files.push_back(a); continue; }
        if (opt_value(c.args, i, 'w', "width", v)) { width = (size_t)atol(v.c_str()); continue; }
        if (isdigit((unsigned char)a[1])) { width = (size_t)atol(a.c_str() + 1); continue; }
        for (size_t k = 1; k < a.size(); k++) {
            if (a[k] == 's') spaces = true;
            else if (a[k] == 'b') bytes = true;
            else if (a[k] == 'w') { width = (size_t)atol(a.c_str() + k + 1); break; }
            else if (a == "--spaces") { spaces = true; break; }
            else if (a == "--bytes") { bytes = true; break; }
            else return c.fail("invalid option -- '" + a.substr(k, 1) + "'");
        }
    }
    if (width == 0) return c.fail("invalid number of columns: '0'");
    if (files.empty()) files.push_back("-");
    auto adjust = [&](size_t col, char ch) -> size_t {
        if (bytes) return col + 1;
        if (ch == '\b') return col > 0 ? col - 1 : 0;
        if (ch == '\r') return 0;
        if (ch == '\t') return col + 8 - col % 8;
        return col + 1;
    };
    for (auto& f : files) {
        std::string d;
        if (!c.read_input(f, d)) return 1;
        std::string buf;
        size_t col = 0;
        for (size_t i = 0; i < d.size(); i++) {
            char ch = d[i];
            if (ch == '\n') { c.out += buf; c.out += '\n'; buf.clear(); col = 0; continue; }
            for (;;) {
                size_t ncol = adjust(col, ch);
                if (ncol > width) {
                    if (spaces) {
                        size_t k = buf.size();
                        bool found = false;
                        while (k > 0) { k--; if (is_blank(buf[k])) { found = true; break; } }
                        if (found) {
                            c.out += buf.substr(0, k + 1);
                            c.out += '\n';
                            buf.erase(0, k + 1);
                            col = 0;
                            for (char b : buf) col = adjust(col, b);
                            continue;
                        }
                    }
                    if (buf.empty()) { buf += ch; col = ncol; break; }
                    c.out += buf;
                    c.out += '\n';
                    buf.clear();
                    col = 0;
                    continue;
                }
                buf += ch;
                col = ncol;
                break;
            }
        }
        c.out += buf;
    }
    return 0;
}

int c_column(Cmd& c) {
    bool table = false, rows_first = false, keep_empty = false;
    std::string seps = " \t", osep = "  ";
    size_t width = 80;
    std::string cols = c.sh->get("COLUMNS");
    if (!cols.empty() && atoi(cols.c_str()) > 0) width = (size_t)atoi(cols.c_str());
    std::vector<std::string> files;
    for (size_t i = 1; i < c.args.size(); i++) {
        const std::string& a = c.args[i];
        std::string v;
        if (a == "-" || a.empty() || a[0] != '-') { files.push_back(a); continue; }
        if (opt_value(c.args, i, 's', "separator", v)) { seps = unescape(v); continue; }
        if (opt_value(c.args, i, 'o', "output-separator", v)) { osep = unescape(v); continue; }
        if (opt_value(c.args, i, 'c', "output-width", v)) { width = (size_t)atol(v.c_str()); continue; }
        if (a == "--table") { table = true; continue; }
        if (a == "--fillrows") { rows_first = true; continue; }
        if (a == "--keep-empty-lines") { keep_empty = true; continue; }
        for (size_t k = 1; k < a.size(); k++) {
            if (a[k] == 't') table = true;
            else if (a[k] == 'x') rows_first = true;
            else if (a[k] == 'L') keep_empty = true;
            else if (a[k] == 'e' || a[k] == 'n') {}
            else return c.fail("invalid option -- '" + a.substr(k, 1) + "'");
        }
    }
    std::vector<std::string> lines, kept;
    if (!read_lines(c, files, lines)) return 1;
    for (auto& l : lines)
        if (keep_empty || !trim(l).empty()) kept.push_back(l);
    if (table) {
        std::vector<std::vector<std::string>> rows;
        std::vector<int> w;
        for (auto& l : kept) {
            std::vector<std::string> cells;
            size_t i = 0;
            while (i < l.size()) {
                while (i < l.size() && seps.find(l[i]) != std::string::npos) i++;
                if (i >= l.size()) break;
                size_t st = i;
                while (i < l.size() && seps.find(l[i]) == std::string::npos) i++;
                cells.push_back(l.substr(st, i - st));
            }
            for (size_t k = 0; k < cells.size(); k++) {
                if (w.size() <= k) w.push_back(0);
                w[k] = std::max(w[k], utf8_width(cells[k]));
            }
            rows.push_back(std::move(cells));
        }
        for (auto& r : rows) {
            std::string line;
            for (size_t k = 0; k < r.size(); k++) {
                line += r[k];
                if (k + 1 < r.size()) line += std::string((size_t)(w[k] - utf8_width(r[k])), ' ') + osep;
            }
            c.out += line + "\n";
        }
        return 0;
    }
    if (kept.empty()) return 0;
    int maxw = 0;
    for (auto& l : kept) maxw = std::max(maxw, utf8_width(l));
    size_t colw = ((size_t)maxw + 8) & ~(size_t)7;
    size_t ncols = std::max<size_t>(1, width / colw);
    size_t nrows = (kept.size() + ncols - 1) / ncols;
    if (rows_first) nrows = (kept.size() + ncols - 1) / ncols;
    for (size_t r = 0; r < nrows; r++) {
        std::string line;
        size_t chcnt = 0;
        for (size_t col = 0; col < ncols; col++) {
            size_t idx = rows_first ? r * ncols + col : col * nrows + r;
            if (idx >= kept.size()) break;
            size_t endcol = col * colw;
            while (chcnt < endcol) {
                size_t next = (chcnt + 8) & ~(size_t)7;
                line += '\t';
                chcnt = next;
            }
            line += kept[idx];
            chcnt += (size_t)utf8_width(kept[idx]);
        }
        c.out += line + "\n";
    }
    return 0;
}

int c_tac(Cmd& c) {
    std::string sep = "\n";
    bool before = false;
    std::vector<std::string> files;
    for (size_t i = 1; i < c.args.size(); i++) {
        const std::string& a = c.args[i];
        std::string v;
        if (a == "-" || a.empty() || a[0] != '-') { files.push_back(a); continue; }
        if (opt_value(c.args, i, 's', "separator", v)) { sep = v.empty() ? std::string(1, '\0') : v; continue; }
        if (a == "-b" || a == "--before") before = true;
        else if (a == "-r" || a == "--regex") {}
        else return c.fail("invalid option -- '" + a.substr(1) + "'");
    }
    if (files.empty()) files.push_back("-");
    for (auto& f : files) {
        std::string d;
        if (!c.read_input(f, d)) return 1;
        // Record boundaries: after each separator, or before it with -b.
        std::vector<size_t> cuts = {0};
        for (size_t p = d.find(sep); p != std::string::npos; p = d.find(sep, p + sep.size()))
            cuts.push_back(before ? p : p + sep.size());
        cuts.push_back(d.size());
        std::vector<std::string> recs;
        for (size_t k = 0; k + 1 < cuts.size(); k++)
            if (cuts[k + 1] > cuts[k]) recs.push_back(d.substr(cuts[k], cuts[k + 1] - cuts[k]));
        for (size_t i = recs.size(); i-- > 0;) c.out += recs[i];
    }
    return 0;
}

// Tab stops: "8" (every 8) or "4,10,20".
bool parse_tabs(const std::string& s, std::vector<size_t>& stops) {
    stops.clear();
    for (auto& p : split(replace_all(s, " ", ","), ',', false)) {
        if (p.empty() || !isdigit((unsigned char)p[0])) return false;
        stops.push_back((size_t)atol(p.c_str()));
    }
    return !stops.empty() && stops[0] > 0;
}
size_t next_stop(const std::vector<size_t>& stops, size_t col) {
    if (stops.size() == 1) return col + stops[0] - col % stops[0];
    for (size_t s : stops) if (s > col) return s;
    return col + 1;
}

int c_expand(Cmd& c, bool un) {
    std::vector<size_t> stops = {8};
    bool initial = false, all = false;
    std::vector<std::string> files;
    for (size_t i = 1; i < c.args.size(); i++) {
        const std::string& a = c.args[i];
        std::string v;
        if (a == "-" || a.empty() || a[0] != '-') { files.push_back(a); continue; }
        if (opt_value(c.args, i, 't', "tabs", v)) { if (!parse_tabs(v, stops)) return c.fail("tab size contains invalid character(s): '" + v + "'"); all = true; continue; }
        if (isdigit((unsigned char)a[1])) { parse_tabs(a.substr(1), stops); all = true; continue; }
        if (a == "-i" || a == "--initial") initial = true;
        else if (a == "-a" || a == "--all") all = true;
        else if (a == "--first-only") all = false;
        else return c.fail("invalid option -- '" + a.substr(1) + "'");
    }
    if (files.empty()) files.push_back("-");
    auto advance = [](size_t col, char ch) {
        if (ch == '\b') return col ? col - 1 : 0;
        return ((unsigned char)ch & 0xC0) != 0x80 ? col + 1 : col;   // UTF-8: one column per character
    };
    for (auto& f : files) {
        std::string d;
        if (!c.read_input(f, d)) return 1;
        size_t col = 0;
        bool leading = true;
        if (!un) {
            for (char ch : d) {
                if (ch == '\t' && (!initial || leading)) {
                    size_t n = next_stop(stops, col);
                    c.out.append(n - col, ' ');
                    col = n;
                    continue;
                }
                c.out += ch;
                if (ch == '\n') { col = 0; leading = true; continue; }
                if (ch == '\t') col = next_stop(stops, col);
                else col = advance(col, ch);
                if (ch != ' ') leading = false;
            }
            continue;
        }
        // unexpand: a run of blanks becomes tabs at each tab stop it reaches,
        // and spaces after the last one.
        size_t i = 0;
        while (i < d.size()) {
            char ch = d[i];
            if ((ch == ' ' || ch == '\t') && (all || leading)) {
                size_t start = col;
                bool tab_in = false;
                std::vector<size_t> tabs_at;   // columns where a tab was typed
                while (i < d.size() && (d[i] == ' ' || d[i] == '\t')) {
                    if (d[i] == '\t') { col = next_stop(stops, col); tab_in = true; tabs_at.push_back(col); }
                    else col++;
                    i++;
                }
                size_t cur = start;
                std::string outb;
                for (size_t t = next_stop(stops, cur); t <= col; t = next_stop(stops, cur)) {
                    bool typed = std::find(tabs_at.begin(), tabs_at.end(), t) != tabs_at.end();
                    outb += (t - cur > 1 || typed) ? "\t" : " ";
                    cur = t;
                }
                outb.append(col - cur, ' ');
                (void)tab_in;
                c.out += outb;
                continue;
            }
            c.out += ch;
            i++;
            if (ch == '\n') { col = 0; leading = true; continue; }
            col = advance(col, ch);
            leading = false;
        }
    }
    return 0;
}
int c_expand_cmd(Cmd& c) { return c_expand(c, false); }
int c_unexpand(Cmd& c) { return c_expand(c, true); }

// ─── expr ────────────────────────────────────────────────────────────────────

struct ExprError {
    std::string msg;
    int code;
};

struct Expr {
    const std::vector<std::string>& a;
    size_t i = 1;
    bool utf8 = false;   // the locale's characters are UTF-8: ':' counts characters
    explicit Expr(const std::vector<std::string>& args) : a(args) {}

    static bool is_int(const std::string& s) {
        size_t k = 0;
        if (k < s.size() && s[k] == '-') k++;
        if (k >= s.size()) return false;
        for (; k < s.size(); k++) if (!isdigit((unsigned char)s[k])) return false;
        return true;
    }
    static bool null(const std::string& s) {
        if (s.empty()) return true;
        size_t k = s[0] == '-' ? 1 : 0;
        if (k >= s.size()) return false;
        for (; k < s.size(); k++) if (s[k] != '0') return false;
        return true;
    }
    static long long to_int(const std::string& s) {
        if (!is_int(s)) throw ExprError{"non-integer argument", 2};
        errno = 0;
        long long v = strtoll(s.c_str(), nullptr, 10);
        if (errno == ERANGE) throw ExprError{"integer overflow", 2};
        return v;
    }
    bool at(const char* op) const { return i < a.size() && a[i] == op; }
    std::string next() {
        if (i >= a.size()) throw ExprError{"syntax error: missing argument after '" + a[i - 1] + "'", 2};
        return a[i++];
    }

    std::string parse() {
        std::string v = or_();
        if (i < a.size()) throw ExprError{"syntax error: unexpected argument '" + a[i] + "'", 2};
        return v;
    }
    std::string or_() {
        std::string l = and_();
        while (at("|")) {
            i++;
            std::string r = and_();
            l = !null(l) ? l : !null(r) ? r : "0";
        }
        return l;
    }
    std::string and_() {
        std::string l = cmp();
        while (at("&")) {
            i++;
            std::string r = cmp();
            l = !null(l) && !null(r) ? l : "0";
        }
        return l;
    }
    std::string cmp() {
        std::string l = add();
        for (;;) {
            const char* ops[] = {"=", "==", "!=", "<", "<=", ">", ">="};
            int which = -1;
            for (int k = 0; k < 7; k++) if (at(ops[k])) which = k;
            if (which < 0) return l;
            i++;
            std::string r = add();
            int d;
            if (is_int(l) && is_int(r)) { long long x = to_int(l), y = to_int(r); d = x < y ? -1 : x > y ? 1 : 0; }
            else d = l.compare(r);
            bool t = which <= 1 ? d == 0 : which == 2 ? d != 0 : which == 3 ? d < 0 : which == 4 ? d <= 0 : which == 5 ? d > 0 : d >= 0;
            l = t ? "1" : "0";
        }
    }
    std::string add() {
        std::string l = mul();
        while (at("+") || at("-")) {
            bool plus = a[i++] == "+";
            std::string r = mul();
            long long x = to_int(l), y = to_int(r), z;
            if (plus ? __builtin_add_overflow(x, y, &z) : __builtin_sub_overflow(x, y, &z)) throw ExprError{"integer overflow", 2};
            l = std::to_string(z);
        }
        return l;
    }
    std::string mul() {
        std::string l = match();
        while (at("*") || at("/") || at("%")) {
            char op = a[i++][0];
            std::string r = match();
            long long x = to_int(l), y = to_int(r), z;
            if (op == '*') { if (__builtin_mul_overflow(x, y, &z)) throw ExprError{"integer overflow", 2}; }
            else {
                if (y == 0) throw ExprError{"division by zero", 2};
                if (x == LLONG_MIN && y == -1) throw ExprError{"integer overflow", 2};
                z = op == '/' ? x / y : x % y;
            }
            l = std::to_string(z);
        }
        return l;
    }
    // coreutils: re_compile_pattern with RE_SYNTAX_POSIX_BASIC & ~RE_CONTEXT_INVALID_DUP
    // (a** and a leading \{ are fine), then re_match anchored at the start.
    std::string do_match(const std::string& s, const std::string& pat) const {
        Regex re;
        std::string err;
        if (!re.compile(pat, Regex::kGrep | (utf8 ? Regex::kUtf8 : 0), err)) throw ExprError{err, 2};
        if (re.groups() > 0) {
            std::vector<long> m;
            // A match at 0 is the longest one there: search() is leftmost-longest.
            if (!re.search(s.data(), s.size(), 0, &m) || m[0] != 0 || m[2] < 0) return "";
            return s.substr(m[2], m[3] - m[2]);
        }
        long n = re.match_at(s.data(), s.size(), 0);
        if (n < 0) return "0";
        if (!utf8) return std::to_string(n);
        size_t chars = 0;
        std::string t = s.substr(0, n);
        for (size_t k = 0; k < t.size();) { utf8_next(t, k); chars++; }
        return std::to_string(chars);
    }
    std::string match() {
        std::string l = unary();
        while (at(":")) {
            i++;
            std::string r = unary();
            l = do_match(l, r);
        }
        return l;
    }
    std::string unary() {
        if (i >= a.size()) throw ExprError{i > 1 ? "syntax error: missing argument after '" + a[i - 1] + "'" : "missing operand", 2};
        const std::string& t = a[i];
        if (t == "+") { i++; return next(); }
        if (t == "(") {
            i++;
            std::string v = or_();
            if (!at(")")) throw ExprError{i < a.size() ? "syntax error: expecting ')' instead of '" + a[i] + "'" : "syntax error: expecting ')' after '" + a[i - 1] + "'", 2};
            i++;
            return v;
        }
        if (t == "length") { i++; std::string s = unary(); size_t n = 0; for (size_t k = 0; k < s.size();) { utf8_next(s, k); n++; } return std::to_string(n); }
        if (t == "match") { i++; std::string s = unary(); std::string p = unary(); return do_match(s, p); }
        if (t == "index") {
            i++;
            std::string s = unary(), set = unary();
            size_t p = s.find_first_of(set);
            return std::to_string(p == std::string::npos ? 0 : p + 1);
        }
        if (t == "substr") {
            i++;
            std::string s = unary();
            std::string ps = unary(), ls = unary();
            if (!is_int(ps) || !is_int(ls)) return "";
            long long p = to_int(ps), l = to_int(ls);
            if (p <= 0 || l <= 0 || (size_t)p > s.size()) return "";
            return s.substr((size_t)p - 1, (size_t)l);
        }
        if (t == ")" && i > 1) throw ExprError{"syntax error: unexpected ')'", 2};
        i++;
        return t;
    }
};

int c_expr(Cmd& c) {
    if (c.args.size() < 2) return c.fail("missing operand", 2);
    if (c.args.size() == 2 && (c.args[1] == "--help" || c.args[1] == "--version")) { c.out += "expr EXPRESSION\n"; return 0; }
    try {
        Expr e(c.args);
        e.utf8 = locale_is_utf8(c.sh->get("LC_ALL"), c.sh->get("LC_CTYPE"), c.sh->get("LANG"));
        if (c.args[1] == "--") e.i = 2;
        std::string v = e.parse();
        c.out += v + "\n";
        return Expr::null(v) ? 1 : 0;
    } catch (const ExprError& e) {
        return c.fail(e.msg, e.code);
    }
}

// ─── yes, shuf, seq ──────────────────────────────────────────────────────────

int c_yes(Cmd& c) {
    std::string line;
    for (size_t i = 1; i < c.args.size(); i++) line += (i > 1 ? " " : "") + c.args[i];
    if (c.args.size() < 2) line = "y";
    line += "\n";
    // Pipes here hand over all of a command's output when it ends, so `yes`
    // stops after 1 MB (half a million "y" lines) instead of running forever.
    size_t cap = 1u << 20;
    std::string chunk;
    while (chunk.size() < 8192) chunk += line;
    size_t written = 0;
    while (written < cap && c.alive()) {
        c.out += chunk;
        written += chunk.size();
        c.flush();
    }
    return 0;
}

int c_shuf(Cmd& c) {
    bool echo = false, repeat = false, zero = false, has_n = false, has_o = false, has_i = false;
    size_t count = 0;
    long long lo = 0, hi = -1;
    std::string outfile;
    std::vector<std::string> ops;
    for (size_t i = 1; i < c.args.size(); i++) {
        const std::string& a = c.args[i];
        std::string v;
        if (echo && (a.empty() || a[0] != '-' || a == "-")) { ops.push_back(a); continue; }
        if (a == "-" || a.empty() || a[0] != '-') { ops.push_back(a); continue; }
        if (opt_value(c.args, i, 'n', "head-count", v)) { count = (size_t)atoll(v.c_str()); has_n = true; continue; }
        if (opt_value(c.args, i, 'o', "output", v)) { outfile = v; has_o = true; continue; }
        if (opt_value(c.args, i, 'i', "input-range", v)) {
            size_t d = v.find('-');
            if (d == std::string::npos) return c.fail("invalid input range: '" + v + "'");
            lo = atoll(v.substr(0, d).c_str());
            hi = atoll(v.substr(d + 1).c_str());
            if (hi < lo - 1) return c.fail("invalid input range: '" + v + "'");
            has_i = true;
            continue;
        }
        if (opt_value(c.args, i, 0, "random-source", v)) continue;
        if (a == "-e" || a == "--echo") echo = true;
        else if (a == "-r" || a == "--repeat") repeat = true;
        else if (a == "-z" || a == "--zero-terminated") zero = true;
        else if (a == "-er" || a == "-re") echo = repeat = true;
        else return c.fail("invalid option -- '" + a.substr(1) + "'");
    }
    char sep = zero ? '\0' : '\n';
    std::vector<std::string> items;
    if (has_i) {
        if (hi - lo + 1 > 10000000) return c.fail("input range too large");
        for (long long v = lo; v <= hi; v++) items.push_back(std::to_string(v));
    } else if (echo) {
        items = ops;
    } else {
        if (ops.size() > 1) return c.fail("extra operand '" + ops[1] + "'");
        if (!read_lines(c, ops, items, sep)) return 1;
    }
    std::string result;
    if (repeat) {
        if (items.empty()) { if (has_n && count) return c.fail("no lines to repeat"); return 0; }
        size_t n = has_n ? count : 100000;
        for (size_t k = 0; k < n; k++) { result += items[random_u64() % items.size()]; result += sep; }
    } else {
        for (size_t k = items.size(); k > 1; k--) std::swap(items[k - 1], items[random_u64() % k]);
        size_t n = has_n ? std::min(count, items.size()) : items.size();
        for (size_t k = 0; k < n; k++) { result += items[k]; result += sep; }
    }
    if (has_o) c.write_file(c.path(outfile), result, false);
    else c.out += result;
    return 0;
}

// Digits after the decimal point of a number as written ("1.50" → 2, "3" → 0).
int decimals(const std::string& s) {
    size_t e = s.find_first_of("eE");
    if (e != std::string::npos) return -1;
    size_t d = s.find('.');
    return d == std::string::npos ? 0 : (int)(s.size() - d - 1);
}

int c_seq(Cmd& c) {
    std::string sep = "\n", fmt;
    bool equal = false;
    std::vector<std::string> ops;
    for (size_t i = 1; i < c.args.size(); i++) {
        const std::string& a = c.args[i];
        std::string v;
        bool numeric = a.size() > 1 && a[0] == '-' && (isdigit((unsigned char)a[1]) || a[1] == '.');
        if (a.empty() || a[0] != '-' || numeric || a == "-") { ops.push_back(a); continue; }
        if (opt_value(c.args, i, 's', "separator", v)) { sep = v; continue; }
        if (opt_value(c.args, i, 'f', "format", v)) { fmt = v; continue; }
        if (a == "-w" || a == "--equal-width") equal = true;
        else if (a == "--") {}
        else return c.fail("invalid option -- '" + a.substr(1) + "'");
    }
    if (ops.empty()) return c.fail("missing operand");
    if (ops.size() > 3) return c.fail("extra operand '" + ops[3] + "'");
    for (auto& o : ops) {
        char* end;
        strtold(o.c_str(), &end);
        if (o.empty() || *end) return c.fail("invalid floating point argument: '" + o + "'");
    }
    std::string sf = "1", si = "1", sl = ops.back();
    if (ops.size() >= 2) sf = ops[0];
    if (ops.size() == 3) si = ops[1];
    long double first = strtold(sf.c_str(), nullptr), incr = strtold(si.c_str(), nullptr), last = strtold(sl.c_str(), nullptr);
    if (incr == 0) return c.fail("invalid Zero increment value: '" + si + "'");
    if (!fmt.empty() && equal) return c.fail("format string may not be specified when printing equal width strings");
    // The printf format, with an L for long double.
    std::string pf;
    if (!fmt.empty()) {
        int convs = 0;
        for (size_t i = 0; i < fmt.size(); i++) {
            if (fmt[i] != '%') { pf += fmt[i]; continue; }
            if (i + 1 < fmt.size() && fmt[i + 1] == '%') { pf += "%%"; i++; continue; }
            size_t j = i + 1;
            while (j < fmt.size() && strchr("-+ #0'", fmt[j])) j++;
            while (j < fmt.size() && (isdigit((unsigned char)fmt[j]) || fmt[j] == '.')) j++;
            if (j >= fmt.size() || !strchr("aAeEfFgG", fmt[j])) return c.fail("format '" + fmt + "' has unknown %" + fmt.substr(j, 1) + " directive");
            pf += fmt.substr(i, j - i) + "L" + fmt[j];
            i = j;
            convs++;
        }
        if (convs != 1) return c.fail(convs ? "format '" + fmt + "' has too many % directives" : "format '" + fmt + "' has no % directive");
    } else {
        int df = decimals(sf), di = decimals(si), dl = decimals(sl);
        if (df < 0 || di < 0 || (equal && dl < 0)) pf = "%Lg";
        else {
            int prec = std::max(df, di);
            if (equal) {
                // Width of the widest of first and last at this precision.
                char b1[128], b2[128];
                snprintf(b1, sizeof b1, "%.*Lf", prec, first);
                snprintf(b2, sizeof b2, "%.*Lf", prec, last);
                size_t w = std::max(strlen(b1), strlen(b2));
                pf = "%0" + std::to_string(w) + "." + std::to_string(prec) + "Lf";
            } else {
                pf = "%." + std::to_string(prec) + "Lf";
            }
        }
    }
    auto fmtv = [&](long double v) {
        char buf[512];
        snprintf(buf, sizeof buf, pf.c_str(), v);
        return std::string(buf);
    };
    std::string result;
    long long n = 0;
    for (long long i = 0;; i++) {
        long double x = first + (long double)i * incr;
        bool out = incr > 0 ? x > last : x < last;
        if (out) {
            // GNU seq: a value that prints as LAST still counts.
            std::string s = fmtv(x);
            if (i == 0 || strtold(s.c_str(), nullptr) != last) break;
            if (n++) result += sep;
            result += s;
            break;
        }
        if (n++) result += sep;
        result += fmtv(x);
        if (result.size() > (64u << 20) || ((n & 4095) == 0 && !c.alive())) break;
    }
    if (n) result += "\n";
    c.out += result;
    return 0;
}

// ─── od, hexdump, xxd ────────────────────────────────────────────────────────

uint64_t parse_bytes(const std::string& s, bool* ok = nullptr) {
    char* end;
    errno = 0;
    uint64_t v = strtoull(s.c_str(), &end, 0);
    std::string suf = end;
    uint64_t mul = 1;
    if (suf == "b") mul = 512;
    else if (suf == "k" || suf == "K" || suf == "KiB") mul = 1024;
    else if (suf == "kB" || suf == "KB") mul = 1000;
    else if (suf == "m" || suf == "M" || suf == "MiB") mul = 1 << 20;
    else if (suf == "MB") mul = 1000000;
    else if (suf == "G" || suf == "g" || suf == "GiB") mul = 1 << 30;
    else if (suf == "GB") mul = 1000000000;
    else if (!suf.empty()) { if (ok) *ok = false; return 0; }
    if (ok) *ok = end != s.c_str() && errno == 0;
    return v * mul;
}

struct OdSpec {
    char kind;     // a c d o u x f
    int size;      // bytes per value
    bool z = false;
    int fw = 0;    // field width, without the separating space
    int pad = 0;
};

bool od_spec(const std::string& t, std::vector<OdSpec>& out) {
    size_t i = 0;
    while (i < t.size()) {
        OdSpec s{t[i], 1};
        i++;
        if (!strchr("acdoufx", s.kind)) return false;
        if (s.kind == 'd' || s.kind == 'o' || s.kind == 'u' || s.kind == 'x') {
            s.size = 4;
            if (i < t.size() && isdigit((unsigned char)t[i])) { s.size = atoi(t.c_str() + i); while (i < t.size() && isdigit((unsigned char)t[i])) i++; }
            else if (i < t.size() && strchr("CSIL", t[i])) { s.size = t[i] == 'C' ? 1 : t[i] == 'S' ? 2 : t[i] == 'I' ? 4 : 8; i++; }
            if (s.size != 1 && s.size != 2 && s.size != 4 && s.size != 8) return false;
        } else if (s.kind == 'f') {
            s.size = 8;
            if (i < t.size() && isdigit((unsigned char)t[i])) { s.size = atoi(t.c_str() + i); while (i < t.size() && isdigit((unsigned char)t[i])) i++; }
            else if (i < t.size() && strchr("FDL", t[i])) { s.size = t[i] == 'F' ? 4 : 8; i++; }
            if (s.size != 4 && s.size != 8 && s.size != 16) return false;
            if (s.size == 16) s.size = 8;
        }
        if (i < t.size() && t[i] == 'z') { s.z = true; i++; }
        static const int dw[] = {0, 4, 6, 0, 11, 0, 0, 0, 20}, uw[] = {0, 3, 5, 0, 10, 0, 0, 0, 20}, ow[] = {0, 3, 6, 0, 11, 0, 0, 0, 22},
                         xw[] = {0, 2, 4, 0, 8, 0, 0, 0, 16};
        switch (s.kind) {
            case 'a': case 'c': s.fw = 3; break;
            case 'd': s.fw = dw[s.size]; break;
            case 'u': s.fw = uw[s.size]; break;
            case 'o': s.fw = ow[s.size]; break;
            case 'x': s.fw = xw[s.size]; break;
            case 'f': s.fw = s.size == 4 ? 15 : 24; break;
        }
        out.push_back(s);
    }
    return true;
}

std::string od_field(const OdSpec& s, const unsigned char* p) {
    char buf[64];
    uint64_t u = 0;
    for (int k = s.size - 1; k >= 0; k--) u = (u << 8) | p[k];   // little-endian, as the console and PCs
    switch (s.kind) {
        case 'c': {
            unsigned char ch = p[0];
            static const char* esc[] = {"\\0", 0, 0, 0, 0, 0, 0, "\\a", "\\b", "\\t", "\\n", "\\v", "\\f", "\\r"};
            if (ch < 14 && esc[ch]) return esc[ch];
            if (ch >= 32 && ch < 127) return std::string(1, (char)ch);
            snprintf(buf, sizeof buf, "%03o", ch);
            return buf;
        }
        case 'a': {
            static const char* names[] = {"nul", "soh", "stx", "etx", "eot", "enq", "ack", "bel", "bs", "ht", "nl", "vt", "ff", "cr", "so", "si",
                                          "dle", "dc1", "dc2", "dc3", "dc4", "nak", "syn", "etb", "can", "em", "sub", "esc", "fs", "gs", "rs", "us", "sp"};
            unsigned char ch = p[0] & 0x7f;
            if (ch <= 32) return names[ch];
            if (ch == 127) return "del";
            return std::string(1, (char)ch);
        }
        case 'x': snprintf(buf, sizeof buf, "%0*llx", s.fw, (unsigned long long)u); return buf;
        case 'o': snprintf(buf, sizeof buf, "%0*llo", s.fw, (unsigned long long)u); return buf;
        case 'u': snprintf(buf, sizeof buf, "%llu", (unsigned long long)u); return buf;
        case 'd': {
            long long v = s.size == 1 ? (long long)(int8_t)u : s.size == 2 ? (long long)(int16_t)u : s.size == 4 ? (long long)(int32_t)u : (long long)u;
            snprintf(buf, sizeof buf, "%lld", v);
            return buf;
        }
        case 'f': {
            if (s.size == 4) {
                float f;
                uint32_t w = (uint32_t)u;
                memcpy(&f, &w, 4);
                for (int prec = 1; prec <= 9; prec++) {
                    snprintf(buf, sizeof buf, "%.*g", prec, (double)f);
                    if (strtof(buf, nullptr) == f || std::isnan(f)) break;
                }
            } else {
                double d;
                memcpy(&d, &u, 8);
                for (int prec = 1; prec <= 17; prec++) {
                    snprintf(buf, sizeof buf, "%.*g", prec, d);
                    if (strtod(buf, nullptr) == d || std::isnan(d)) break;
                }
            }
            return buf;
        }
    }
    return "";
}

int c_od(Cmd& c) {
    char radix = 'o';
    uint64_t skip = 0, limit = UINT64_MAX;
    bool verbose = false;
    size_t width = 16;
    std::vector<OdSpec> specs;
    std::vector<std::string> files;
    for (size_t i = 1; i < c.args.size(); i++) {
        const std::string& a = c.args[i];
        std::string v;
        if (a == "-" || a.empty() || a[0] != '-') { files.push_back(a); continue; }
        if (opt_value(c.args, i, 'A', "address-radix", v)) {
            if (v.size() != 1 || !strchr("doxn", v[0])) return c.fail("invalid output address radix '" + v + "'; it must be one character from [doxn]");
            radix = v[0];
            continue;
        }
        if (opt_value(c.args, i, 'j', "skip-bytes", v)) { bool ok; skip = parse_bytes(v, &ok); if (!ok) return c.fail("invalid -j argument '" + v + "'"); continue; }
        if (opt_value(c.args, i, 'N', "read-bytes", v)) { bool ok; limit = parse_bytes(v, &ok); if (!ok) return c.fail("invalid -N argument '" + v + "'"); continue; }
        if (opt_value(c.args, i, 't', "format", v)) { if (!od_spec(v, specs)) return c.fail("invalid type string '" + v + "'"); continue; }
        if (a == "-v" || a == "--output-duplicates") { verbose = true; continue; }
        if (starts_with(a, "-w") || starts_with(a, "--width")) {
            std::string n = a[1] == 'w' ? a.substr(2) : (a.size() > 8 ? a.substr(8) : "");
            width = n.empty() ? 32 : (size_t)atol(n.c_str());
            if (width == 0) width = 16;
            continue;
        }
        if (a == "--traditional" || a == "--endian=little") continue;
        for (size_t k = 1; k < a.size(); k++) {
            const char* t = nullptr;
            switch (a[k]) {
                case 'a': t = "a"; break; case 'b': t = "o1"; break; case 'c': t = "c"; break; case 'd': t = "u2"; break;
                case 'f': t = "f4"; break; case 'i': t = "d4"; break; case 'l': t = "d8"; break; case 'o': t = "o2"; break;
                case 's': t = "d2"; break; case 'x': t = "x2"; break; case 'B': t = "o2"; break; case 'D': t = "u4"; break;
                case 'h': t = "x2"; break; case 'H': t = "x4"; break; case 'I': case 'L': t = "d8"; break; case 'O': t = "o4"; break;
                case 'X': t = "x4"; break; case 'v': verbose = true; break;
                default: return c.fail(std::string("invalid option -- '") + a[k] + "'");
            }
            if (t) od_spec(t, specs);
        }
    }
    if (specs.empty()) od_spec("o2", specs);
    std::string data;
    if (files.empty()) files.push_back("-");
    for (auto& f : files) {
        std::string d;
        if (!c.read_input(f, d)) return 1;
        data += d;
    }
    if (skip > data.size()) return c.fail("cannot skip past end of combined input");
    data = data.substr((size_t)skip, limit == UINT64_MAX ? std::string::npos : (size_t)limit);
    // Every format gets the same width per byte so the lines line up (GNU od).
    int per_block = 0;
    for (auto& s : specs) per_block = std::max(per_block, (s.fw + 1) * (int)(width / (size_t)s.size));
    for (auto& s : specs) s.pad = per_block - s.fw * (int)(width / (size_t)s.size);
    auto addr = [&](uint64_t off) -> std::string {
        char buf[32];
        if (radix == 'n') return "";
        if (radix == 'o') snprintf(buf, sizeof buf, "%07llo", (unsigned long long)off);
        else if (radix == 'd') snprintf(buf, sizeof buf, "%07llu", (unsigned long long)off);
        else snprintf(buf, sizeof buf, "%06llx", (unsigned long long)off);
        return buf;
    };
    std::string prev;
    bool starred = false;
    for (size_t off = 0; off < data.size(); off += width) {
        std::string blk = data.substr(off, width);
        if (!verbose && blk.size() == width && blk == prev) {
            if (!starred) c.out += "*\n";
            starred = true;
            continue;
        }
        starred = false;
        prev = blk;
        std::string a = addr(skip + off);
        for (size_t si = 0; si < specs.size(); si++) {
            const OdSpec& s = specs[si];
            std::string line = si == 0 ? a : std::string(a.size(), ' ');
            size_t fields = width / (size_t)s.size;
            std::string padded = blk;
            padded.resize(((blk.size() + (size_t)s.size - 1) / (size_t)s.size) * (size_t)s.size, '\0');
            size_t nf = padded.size() / (size_t)s.size;
            for (size_t k = 0; k < nf; k++) {
                int w = s.fw + (int)((size_t)s.pad * (fields - k) / fields - (size_t)s.pad * (fields - k - 1) / fields);
                std::string f = od_field(s, (const unsigned char*)padded.data() + k * (size_t)s.size);
                line += std::string(w > (int)f.size() ? (size_t)w - f.size() : 1, ' ') + f;
            }
            if (s.z) {
                size_t used = 0;
                for (size_t k = 0; k < nf; k++) used += (size_t)s.fw + ((size_t)s.pad * (fields - k) / fields - (size_t)s.pad * (fields - k - 1) / fields);
                line += std::string((size_t)per_block - used, ' ') + "  >";
                for (char ch : blk) line += (ch >= 32 && ch < 127) ? ch : '.';
                line += "<";
            }
            c.out += line + "\n";
        }
        if (c.out.size() > (64u << 20)) break;
    }
    if (radix != 'n') c.out += addr(skip + data.size()) + "\n";
    return 0;
}

int c_hexdump(Cmd& c) {
    bool canonical = false, verbose = false;
    char mode = 'x';
    uint64_t skip = 0, limit = UINT64_MAX;
    std::vector<std::string> files;
    for (size_t i = 1; i < c.args.size(); i++) {
        const std::string& a = c.args[i];
        std::string v;
        if (a == "-" || a.empty() || a[0] != '-') { files.push_back(a); continue; }
        if (opt_value(c.args, i, 'n', "length", v)) { limit = parse_bytes(v); continue; }
        if (opt_value(c.args, i, 's', "skip", v)) { skip = parse_bytes(v); continue; }
        if (opt_value(c.args, i, 'e', "format", v)) continue;
        if (a == "--canonical") { canonical = true; continue; }
        for (size_t k = 1; k < a.size(); k++) {
            switch (a[k]) {
                case 'C': canonical = true; break;
                case 'v': verbose = true; break;
                case 'x': case 'b': case 'c': case 'd': case 'o': mode = a[k]; canonical = false; break;
                default: return c.fail(std::string("invalid option -- '") + a[k] + "'");
            }
        }
    }
    std::string data;
    if (files.empty()) files.push_back("-");
    for (auto& f : files) {
        std::string d;
        if (!c.read_input(f, d)) return 1;
        data += d;
    }
    if (skip > data.size()) skip = data.size();
    data = data.substr((size_t)skip, limit == UINT64_MAX ? std::string::npos : (size_t)limit);
    std::string prev;
    bool starred = false;
    char buf[64];
    for (size_t off = 0; off < data.size(); off += 16) {
        std::string blk = data.substr(off, 16);
        if (!verbose && blk.size() == 16 && blk == prev) {
            if (!starred) c.out += "*\n";
            starred = true;
            continue;
        }
        starred = false;
        prev = blk;
        std::string line;
        if (canonical) {
            snprintf(buf, sizeof buf, "%08llx  ", (unsigned long long)(skip + off));
            line = buf;
            for (size_t k = 0; k < 16; k++) {
                if (k < blk.size()) { snprintf(buf, sizeof buf, "%02x ", (unsigned char)blk[k]); line += buf; }
                else line += "   ";
                if (k == 7) line += " ";
            }
            line += " |";
            for (char ch : blk) line += (ch >= 32 && ch < 127) ? ch : '.';
            line += "|";
        } else {
            snprintf(buf, sizeof buf, "%07llx", (unsigned long long)(skip + off));
            line = buf;
            if (mode == 'b' || mode == 'c') {
                for (size_t k = 0; k < blk.size(); k++) {
                    unsigned char ch = (unsigned char)blk[k];
                    if (mode == 'b') snprintf(buf, sizeof buf, " %03o", ch);
                    else {
                        OdSpec s{'c', 1};
                        std::string f = od_field(s, &ch);
                        snprintf(buf, sizeof buf, " %3s", f.c_str());
                    }
                    line += buf;
                }
            } else {
                for (size_t k = 0; k < blk.size(); k += 2) {
                    unsigned v = (unsigned char)blk[k] | (k + 1 < blk.size() ? (unsigned)(unsigned char)blk[k + 1] << 8 : 0u);
                    if (mode == 'x') snprintf(buf, sizeof buf, " %04x", v);
                    else if (mode == 'd') snprintf(buf, sizeof buf, "   %05u", v);
                    else snprintf(buf, sizeof buf, "  %06o", v);
                    line += buf;
                }
            }
        }
        c.out += line + "\n";
        if (c.out.size() > (64u << 20)) break;
    }
    snprintf(buf, sizeof buf, canonical ? "%08llx" : "%07llx", (unsigned long long)(skip + data.size()));
    if (!data.empty()) c.out += std::string(buf) + "\n";
    return 0;
}

int c_xxd(Cmd& c) {
    bool plain = false, revert = false, include = false, upper = false, bits = false, has_c = false, has_g = false;
    size_t cols = 16, group = 2;
    uint64_t seek = 0, limit = UINT64_MAX;
    std::string name;
    std::vector<std::string> files;
    for (size_t i = 1; i < c.args.size(); i++) {
        const std::string& a = c.args[i];
        std::string v;
        if (a == "-" || a.empty() || a[0] != '-') { files.push_back(a); continue; }
        if (a == "-ps" || a == "-postscript" || a == "-plain" || a == "-p") { plain = true; continue; }
        if (a == "-r" || a == "-revert") { revert = true; continue; }
        if (a == "-i" || a == "-include") { include = true; continue; }
        if (a == "-u") { upper = true; continue; }
        if (a == "-b" || a == "-bits") { bits = true; continue; }
        if (a == "-rp" || a == "-pr") { plain = revert = true; continue; }
        if (opt_value(c.args, i, 'c', nullptr, v)) { cols = (size_t)atol(v.c_str()); has_c = true; continue; }
        if (opt_value(c.args, i, 'g', nullptr, v)) { group = (size_t)atol(v.c_str()); has_g = true; continue; }
        if (opt_value(c.args, i, 'l', nullptr, v)) { limit = parse_bytes(v); continue; }
        if (opt_value(c.args, i, 's', nullptr, v)) { seek = parse_bytes(v.size() && v[0] == '+' ? v.substr(1) : v); continue; }
        if (opt_value(c.args, i, 'n', nullptr, v)) { name = v; continue; }
        return c.fail("invalid option '" + a + "'");
    }
    if (files.size() > 2) return c.fail("too many arguments");
    std::string data;
    if (!c.read_input(files.empty() ? "-" : files[0], data)) return 1;
    std::string result;
    const char* hx = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    if (revert) {
        auto hexval = [](char ch) { return isdigit((unsigned char)ch) ? ch - '0' : isxdigit((unsigned char)ch) ? (tolower(ch) - 'a' + 10) : -1; };
        if (plain) {
            int hi = -1;
            for (char ch : data) {
                int v = hexval(ch);
                if (v < 0) continue;
                if (hi < 0) hi = v;
                else { result += (char)(hi << 4 | v); hi = -1; }
            }
        } else {
            for (auto& line : split_lines(data)) {
                size_t colon = line.find(':');
                if (colon == std::string::npos) continue;
                uint64_t off = strtoull(line.substr(0, colon).c_str(), nullptr, 16);
                if (result.size() < off) result.resize((size_t)off, '\0');
                std::string bytes;
                int hi = -1;
                size_t spaces = 0;
                for (size_t k = colon + 1; k < line.size(); k++) {
                    char ch = line[k];
                    if (ch == ' ') { if (++spaces >= 2 && hi < 0 && !bytes.empty()) break; continue; }
                    spaces = 0;
                    int v = hexval(ch);
                    if (v < 0) break;
                    if (hi < 0) hi = v;
                    else { bytes += (char)(hi << 4 | v); hi = -1; }
                }
                result.replace((size_t)off, std::min(bytes.size(), result.size() - (size_t)off), bytes);
            }
        }
    } else {
        if (seek > data.size()) seek = data.size();
        std::string d = data.substr((size_t)seek, limit == UINT64_MAX ? std::string::npos : (size_t)limit);
        if (include) {
            std::string var = name;
            if (var.empty() && !files.empty() && files[0] != "-") {
                for (char ch : files[0]) var += isalnum((unsigned char)ch) ? ch : '_';
                if (!var.empty() && isdigit((unsigned char)var[0])) var = "__" + var;
            }
            if (!var.empty()) result += "unsigned char " + var + "[] = {\n";
            size_t per = has_c ? cols : 12;
            for (size_t k = 0; k < d.size(); k++) {
                if (k % per == 0) result += "  ";
                unsigned char ch = (unsigned char)d[k];
                result += std::string(upper ? "0X" : "0x") + hx[ch >> 4] + hx[ch & 15];
                if (k + 1 < d.size()) result += (k % per == per - 1) ? ",\n" : ", ";
            }
            if (!d.empty()) result += "\n";
            if (!var.empty()) result += "};\nunsigned int " + var + "_len = " + std::to_string(d.size()) + ";\n";
        } else if (plain) {
            size_t per = has_c ? cols : 30;
            for (size_t k = 0; k < d.size(); k++) {
                unsigned char ch = (unsigned char)d[k];
                result += hx[ch >> 4];
                result += hx[ch & 15];
                if (k % per == per - 1 || k + 1 == d.size()) result += "\n";
            }
        } else {
            if (bits) { if (!has_c) cols = 6; if (!has_g) group = 1; }
            if (group == 0) group = cols;
            size_t per_byte = bits ? 8 : 2;
            size_t hexw = cols * per_byte + (cols + group - 1) / group;
            char buf[32];
            for (size_t off = 0; off < d.size(); off += cols) {
                snprintf(buf, sizeof buf, "%08llx: ", (unsigned long long)(seek + off));
                std::string line = buf, hexs;
                size_t n = std::min(cols, d.size() - off);
                for (size_t k = 0; k < n; k++) {
                    unsigned char ch = (unsigned char)d[off + k];
                    if (bits) for (int b = 7; b >= 0; b--) hexs += (ch >> b & 1) ? '1' : '0';
                    else { hexs += hx[ch >> 4]; hexs += hx[ch & 15]; }
                    if (k % group == group - 1) hexs += ' ';
                }
                if (hexs.size() < hexw) hexs.append(hexw - hexs.size(), ' ');
                line += hexs + " ";
                for (size_t k = 0; k < n; k++) { char ch = d[off + k]; line += (ch >= 32 && ch < 127) ? ch : '.'; }
                result += line + "\n";
                if (result.size() > (64u << 20)) break;
            }
        }
    }
    if (files.size() == 2) c.write_file(c.path(files[1]), result, false);
    else c.out += result;
    return 0;
}

// ─── cmp, diff ───────────────────────────────────────────────────────────────

int c_cmp(Cmd& c) {
    bool silent = false, list = false, print_bytes = false;
    uint64_t limit = UINT64_MAX, skip1 = 0, skip2 = 0;
    std::vector<std::string> ops;
    for (size_t i = 1; i < c.args.size(); i++) {
        const std::string& a = c.args[i];
        std::string v;
        if (a == "-" || a.empty() || a[0] != '-') { ops.push_back(a); continue; }
        if (opt_value(c.args, i, 'n', "bytes", v)) { limit = parse_bytes(v); continue; }
        if (opt_value(c.args, i, 'i', "ignore-initial", v)) {
            size_t col = v.find(':');
            skip1 = parse_bytes(v.substr(0, col));
            skip2 = col == std::string::npos ? skip1 : parse_bytes(v.substr(col + 1));
            continue;
        }
        if (a == "--silent" || a == "--quiet") { silent = true; continue; }
        if (a == "--verbose") { list = true; continue; }
        if (a == "--print-bytes") { print_bytes = true; continue; }
        for (size_t k = 1; k < a.size(); k++) {
            if (a[k] == 's') silent = true;
            else if (a[k] == 'l') list = true;
            else if (a[k] == 'b') print_bytes = true;
            else return c.fail(std::string("invalid option -- '") + a[k] + "'", 2);
        }
    }
    if (ops.empty()) return c.fail("missing operand after 'cmp'", 2);
    if (ops.size() == 1) ops.push_back("-");
    if (ops.size() >= 3) skip1 = parse_bytes(ops[2]);
    if (ops.size() >= 4) skip2 = parse_bytes(ops[3]);
    if (ops.size() > 4) return c.fail("invalid --ignore-initial value '" + ops[4] + "'", 2);
    std::string A, B;
    auto load = [&](const std::string& f, std::string& d) {
        std::string saved = c.err;
        bool ok = c.read_input(f, d);
        if (!ok && silent) c.err = saved;
        return ok;
    };
    if (!load(ops[0], A) || !load(ops[1], B)) return 2;
    A = A.substr(std::min((size_t)skip1, A.size()));
    B = B.substr(std::min((size_t)skip2, B.size()));
    size_t n = std::min(A.size(), B.size());
    if (limit != UINT64_MAX) { n = std::min(n, (size_t)limit); A = A.substr(0, std::min(A.size(), (size_t)limit)); B = B.substr(0, std::min(B.size(), (size_t)limit)); }
    size_t line = 1;
    int status = 0;
    auto byte_desc = [](unsigned char ch) {
        char buf[16];
        if (ch >= 32 && ch < 127) snprintf(buf, sizeof buf, "%c", ch);
        else if (ch < 32) snprintf(buf, sizeof buf, "^%c", ch + 64);
        else if (ch == 127) snprintf(buf, sizeof buf, "^?");
        else snprintf(buf, sizeof buf, "M-%c", ch - 128 >= 32 ? ch - 128 : '?');
        return std::string(buf);
    };
    int w = (int)std::to_string(std::max<size_t>(1, std::max(A.size(), B.size()))).size();
    for (size_t i = 0; i < n; i++) {
        if (A[i] != B[i]) {
            status = 1;
            if (silent) return 1;
            unsigned char x = (unsigned char)A[i], y = (unsigned char)B[i];
            char buf[160];
            if (list) {
                if (print_bytes) snprintf(buf, sizeof buf, "%*zu %3o %-4s %3o %s\n", w, i + 1, x, byte_desc(x).c_str(), y, byte_desc(y).c_str());
                else snprintf(buf, sizeof buf, "%*zu %3o %3o\n", w, i + 1, x, y);
                c.out += buf;
                continue;
            }
            if (print_bytes)
                snprintf(buf, sizeof buf, " differ: byte %zu, line %zu is %3o %s %3o %s\n", i + 1, line, x, byte_desc(x).c_str(), y, byte_desc(y).c_str());
            else
                snprintf(buf, sizeof buf, " differ: char %zu, line %zu\n", i + 1, line);
            c.out += ops[0] + " " + ops[1] + buf;
            return 1;
        }
        if (A[i] == '\n') line++;
    }
    if (A.size() != B.size()) {
        const std::string& shorter = A.size() < B.size() ? ops[0] : ops[1];
        const std::string& sd = A.size() < B.size() ? A : B;
        if (!silent) {
            if (sd.empty()) c.err += "cmp: EOF on '" + shorter + "' which is empty\n";
            else if (list) c.err += "cmp: EOF on '" + shorter + "' after byte " + std::to_string(n) + "\n";
            else {
                size_t lines = (size_t)std::count(sd.begin(), sd.end(), '\n');
                bool complete = sd.back() == '\n';
                c.err += "cmp: EOF on '" + shorter + "' after byte " + std::to_string(n) + ", " +
                         (complete ? "line " + std::to_string(lines) : "in line " + std::to_string(lines + 1)) + "\n";
            }
        }
        return 1;
    }
    return status;
}

struct DiffOpts {
    bool unified = false, context_fmt = false, brief = false, report_same = false, recursive = false, new_file = false;
    bool icase = false, ign_all_space = false, ign_space_change = false, ign_blank = false, text = false, strip_cr = false;
    int context = 3;
    std::vector<std::string> labels;
    std::string argline;   // "diff -r" for the headers of a recursive diff
};

std::string diff_key(std::string l, const DiffOpts& o) {
    if (o.strip_cr && !l.empty() && l.back() == '\r') l.pop_back();
    if (o.ign_all_space) {
        std::string t;
        for (char ch : l) if (!isspace((unsigned char)ch)) t += ch;
        l = t;
    } else if (o.ign_space_change) {
        std::string t;
        bool sp = false;
        for (char ch : l) {
            if (isspace((unsigned char)ch)) { sp = true; continue; }
            if (sp && !t.empty()) t += ' ';
            sp = false;
            t += ch;
        }
        l = t;
    }
    if (o.icase) l = to_lower(l);
    return l;
}

std::string diff_stamp(Cmd& c, const std::string& file) {
    int64_t t = file == "-" ? now_ms() / 1000 : vfs::stat(c.path(file)).mtime;
    time_t tt = (time_t)t;
    struct tm tmv;
    localtime_r(&tt, &tmv);
    char buf[64];
    strftime(buf, sizeof buf, "%Y-%m-%d %H:%M:%S.000000000 %z", &tmv);
    return buf;
}

// Diff of two texts in the chosen format. Returns 0 same, 1 different.
int diff_texts(Cmd& c, const std::string& a, const std::string& b, const std::string& na, const std::string& nb, const DiffOpts& o) {
    if (a == b) {
        if (o.report_same) c.out += "Files " + na + " and " + nb + " are identical\n";
        return 0;
    }
    std::vector<std::string> A, B;
    split_records(a, '\n', A);
    split_records(b, '\n', B);
    bool a_nl = a.empty() || a.back() == '\n', b_nl = b.empty() || b.back() == '\n';
    std::vector<std::string> KA, KB;
    for (auto& l : A) KA.push_back(diff_key(l, o));
    for (auto& l : B) KB.push_back(diff_key(l, o));
    // Lines without newline differ from the same line with one.
    if (!a_nl && !A.empty()) KA.back() += '\x01';
    if (!b_nl && !B.empty()) KB.back() += '\x01';
    std::vector<LineEdit> ed = diff_lines(KA, KB);
    if (o.ign_blank) {
        // Runs of changes made only of blank lines are left out ('x').
        for (size_t i = 0; i < ed.size();) {
            if (ed[i].op == '=') { i++; continue; }
            size_t j = i;
            bool blank = true;
            for (; j < ed.size() && ed[j].op != '='; j++)
                if (!trim(ed[j].op == '-' ? A[(size_t)ed[j].a] : B[(size_t)ed[j].b]).empty()) blank = false;
            if (blank) for (size_t k = i; k < j; k++) ed[k].op = 'x';
            i = j;
        }
    }
    bool changed = std::any_of(ed.begin(), ed.end(), [](const LineEdit& e) { return e.op == '-' || e.op == '+'; });
    if (!changed) {
        if (o.report_same) c.out += "Files " + na + " and " + nb + " are identical\n";
        return 0;
    }
    if (o.brief) { c.out += "Files " + na + " and " + nb + " differ\n"; return 1; }
    const char* nonl = "\\ No newline at end of file\n";
    auto aline = [&](const char* pfx, int i) {
        std::string s = pfx + A[(size_t)i] + "\n";
        if (!a_nl && (size_t)i + 1 == A.size()) s += nonl;
        return s;
    };
    auto bline = [&](const char* pfx, int j) {
        std::string s = pfx + B[(size_t)j] + "\n";
        if (!b_nl && (size_t)j + 1 == B.size()) s += nonl;
        return s;
    };
    auto range = [](int start, int len) {   // 1-based first line and count
        if (len <= 1) return std::to_string(len == 0 ? start - 1 : start);
        return std::to_string(start) + "," + std::to_string(start + len - 1);
    };
    if (!o.unified && !o.context_fmt) {
        size_t i = 0;
        while (i < ed.size()) {
            if (ed[i].op == '=' || ed[i].op == 'x') { i++; continue; }
            size_t j = i;
            std::vector<int> dels, ins;
            while (j < ed.size() && ed[j].op != '=' && ed[j].op != 'x') {
                if (ed[j].op == '-') dels.push_back(ed[j].a);
                else ins.push_back(ed[j].b);
                j++;
            }
            int a0 = dels.empty() ? ed[i].a : dels[0], b0 = ins.empty() ? ed[i].b : ins[0];
            std::string hdr;
            if (ins.empty()) hdr = range(a0 + 1, (int)dels.size()) + "d" + std::to_string(b0);
            else if (dels.empty()) hdr = std::to_string(a0) + "a" + range(b0 + 1, (int)ins.size());
            else hdr = range(a0 + 1, (int)dels.size()) + "c" + range(b0 + 1, (int)ins.size());
            c.out += hdr + "\n";
            for (int d : dels) c.out += aline("< ", d);
            if (!dels.empty() && !ins.empty()) c.out += "---\n";
            for (int n : ins) c.out += bline("> ", n);
            i = j;
        }
        return 1;
    }
    std::string la = o.labels.size() > 0 ? o.labels[0] : na + "\t" + diff_stamp(c, na);
    std::string lb = o.labels.size() > 1 ? o.labels[1] : nb + "\t" + diff_stamp(c, nb);
    c.out += (o.unified ? "--- " : "*** ") + la + "\n" + (o.unified ? "+++ " : "--- ") + lb + "\n";
    size_t ctx = (size_t)std::max(0, o.context);
    size_t i = 0;
    while (i < ed.size()) {
        while (i < ed.size() && (ed[i].op == '=' || ed[i].op == 'x')) i++;
        if (i >= ed.size()) break;
        size_t start = i >= ctx ? i - ctx : 0;
        size_t last = i, k = i;
        while (k < ed.size()) {
            if (ed[k].op == '-' || ed[k].op == '+') last = k;
            else if (k - last > 2 * ctx) break;
            k++;
        }
        size_t stop = std::min(ed.size(), last + 1 + ctx);
        int as = -1, bs = -1, al = 0, bl = 0;
        for (size_t x = start; x < stop; x++) {
            if (as < 0) { as = ed[x].a; bs = ed[x].b; }
            if (ed[x].op == 'x') continue;
            if (ed[x].op != '+') al++;
            if (ed[x].op != '-') bl++;
        }
        if (o.unified) {
            auto urange = [](int s, int l) { return l == 1 ? std::to_string(s + 1) : std::to_string(l == 0 ? s : s + 1) + "," + std::to_string(l); };
            c.out += "@@ -" + urange(as, al) + " +" + urange(bs, bl) + " @@\n";
            for (size_t x = start; x < stop; x++) {
                if (ed[x].op == 'x') continue;
                if (ed[x].op == '=') c.out += aline(" ", ed[x].a);
                else if (ed[x].op == '-') c.out += aline("-", ed[x].a);
                else c.out += bline("+", ed[x].b);
            }
        } else {
            c.out += "***************\n*** " + range(as + 1, al) + " ****\n";
            bool any_del = false, any_ins = false;
            for (size_t x = start; x < stop; x++) { if (ed[x].op == '-') any_del = true; if (ed[x].op == '+') any_ins = true; }
            auto mark = [&](size_t x, char side) {
                // "! " for lines in a change (deletions next to insertions), "- " / "+ " otherwise.
                size_t g0 = x, g1 = x;
                while (g0 > start && ed[g0 - 1].op != '=' && ed[g0 - 1].op != 'x') g0--;
                while (g1 + 1 < stop && ed[g1 + 1].op != '=' && ed[g1 + 1].op != 'x') g1++;
                bool has_del = false, has_ins = false;
                for (size_t y = g0; y <= g1; y++) { if (ed[y].op == '-') has_del = true; if (ed[y].op == '+') has_ins = true; }
                if (has_del && has_ins) return "! ";
                return side == '-' ? "- " : "+ ";
            };
            if (any_del)
                for (size_t x = start; x < stop; x++) {
                    if (ed[x].op == 'x') continue;
                    if (ed[x].op == '=') c.out += aline("  ", ed[x].a);
                    else if (ed[x].op == '-') c.out += aline(mark(x, '-'), ed[x].a);
                }
            c.out += "--- " + range(bs + 1, bl) + " ----\n";
            if (any_ins)
                for (size_t x = start; x < stop; x++) {
                    if (ed[x].op == 'x') continue;
                    if (ed[x].op == '=') c.out += bline("  ", ed[x].b);
                    else if (ed[x].op == '+') c.out += bline(mark(x, '+'), ed[x].b);
                }
        }
        i = stop;
    }
    return 1;
}

bool looks_bin(const std::string& d) { return memchr(d.data(), 0, std::min<size_t>(d.size(), 8192)) != nullptr; }

int diff_paths(Cmd& c, const std::string& pa, const std::string& pb, const DiffOpts& o);

int diff_files(Cmd& c, const std::string& pa, const std::string& pb, const DiffOpts& o, bool header) {
    std::string a, b;
    bool ea = pa == "-" || vfs::exists(c.path(pa)), eb = pb == "-" || vfs::exists(c.path(pb));
    if (!ea && !o.new_file) { c.fail(pa + ": No such file or directory"); return 2; }
    if (!eb && !o.new_file) { c.fail(pb + ": No such file or directory"); return 2; }
    if (ea && !c.read_input(pa, a)) return 2;
    if (eb && !c.read_input(pb, b)) return 2;
    if (!o.text && (looks_bin(a) || looks_bin(b))) {
        if (a == b) return 0;
        if (header && !o.brief) c.out += o.argline + " " + pa + " " + pb + "\n";
        c.out += "Binary files " + pa + " and " + pb + " differ\n";
        return 1;
    }
    if (header && a != b && !o.brief) {
        size_t mark = c.out.size();
        int st = diff_texts(c, a, b, pa, pb, o);
        if (st == 1) c.out.insert(mark, o.argline + " " + pa + " " + pb + "\n");
        return st;
    }
    return diff_texts(c, a, b, pa, pb, o);
}

int diff_paths(Cmd& c, const std::string& pa, const std::string& pb, const DiffOpts& o) {
    vfs::Stat sa = pa == "-" ? vfs::Stat{true, false, 0, 0} : vfs::stat(c.path(pa));
    vfs::Stat sb = pb == "-" ? vfs::Stat{true, false, 0, 0} : vfs::stat(c.path(pb));
    if (!sa.exists && !(o.new_file && sb.exists)) { c.fail(pa + ": No such file or directory"); return 2; }
    if (!sb.exists && !(o.new_file && sa.exists)) { c.fail(pb + ": No such file or directory"); return 2; }
    if (sa.is_dir && sb.is_dir) {
        std::vector<vfs::Entry> la, lb;
        vfs::list_dir(c.path(pa), la);
        vfs::list_dir(c.path(pb), lb);
        std::map<std::string, std::pair<const vfs::Entry*, const vfs::Entry*>> all;
        for (auto& e : la) all[e.name].first = &e;
        for (auto& e : lb) all[e.name].second = &e;
        int st = 0;
        for (auto& kv : all) {
            std::string ca = vfs::join(pa, kv.first), cb = vfs::join(pb, kv.first);
            const vfs::Entry *ea = kv.second.first, *eb = kv.second.second;
            if (!ea || !eb) {
                if (o.new_file && !(ea ? ea : eb)->is_dir) { st = std::max(st, diff_files(c, ca, cb, o, true)); continue; }
                c.out += "Only in " + (ea ? pa : pb) + ": " + kv.first + "\n";
                st = std::max(st, 1);
                continue;
            }
            if (ea->is_dir && eb->is_dir) {
                if (o.recursive) st = std::max(st, diff_paths(c, ca, cb, o));
                else c.out += "Common subdirectories: " + ca + " and " + cb + "\n";
            } else if (ea->is_dir != eb->is_dir) {
                c.out += "File " + (ea->is_dir ? ca : cb) + " is a directory while file " + (ea->is_dir ? cb : ca) + " is a regular file\n";
                st = std::max(st, 1);
            } else {
                st = std::max(st, diff_files(c, ca, cb, o, true));
            }
            if (!c.alive()) break;
        }
        return st;
    }
    if (sa.is_dir) return diff_files(c, vfs::join(pa, vfs::basename(pb)), pb, o, false);
    if (sb.is_dir) return diff_files(c, pa, vfs::join(pb, vfs::basename(pa)), o, false);
    return diff_files(c, pa, pb, o, false);
}

int c_diff(Cmd& c) {
    DiffOpts o;
    std::vector<std::string> ops;
    o.argline = "diff";
    for (size_t i = 1; i < c.args.size(); i++) {
        const std::string& a = c.args[i];
        std::string v;
        if (a == "-" || a.empty() || a[0] != '-') { ops.push_back(a); continue; }
        if (opt_value(c.args, i, 'U', "unified", v)) { o.unified = true; o.context = atoi(v.c_str()); o.argline += " -U " + v; continue; }
        if (opt_value(c.args, i, 'C', "context", v)) { o.context_fmt = true; o.context = atoi(v.c_str()); o.argline += " -C " + v; continue; }
        if (opt_value(c.args, i, 0, "label", v) || opt_value(c.args, i, 'L', nullptr, v)) { o.labels.push_back(v); continue; }
        if (starts_with(a, "--color") || a == "--normal" || starts_with(a, "--palette")) continue;
        static const std::map<std::string, char> longs = {
            {"brief", 'q'}, {"report-identical-files", 's'}, {"recursive", 'r'}, {"new-file", 'N'}, {"ignore-case", 'i'},
            {"ignore-all-space", 'w'}, {"ignore-space-change", 'b'}, {"ignore-blank-lines", 'B'}, {"text", 'a'},
            {"strip-trailing-cr", 'R'}, {"unidirectional-new-file", 'N'}};
        std::string flags;
        if (a[1] == '-') {
            auto it = longs.find(a.substr(2));
            if (it == longs.end()) return c.fail("unrecognized option '" + a + "'", 2);
            flags = std::string(1, it->second);
        } else {
            flags = a.substr(1);
        }
        o.argline += " " + a;
        for (size_t fk = 0; fk < flags.size(); fk++) {
            char ch = flags[fk];
            switch (ch) {
                case 'u': o.unified = true; break;
                case 'c': o.context_fmt = true; break;
                case 'q': o.brief = true; break;
                case 's': o.report_same = true; break;
                case 'r': o.recursive = true; break;
                case 'N': o.new_file = true; break;
                case 'i': o.icase = true; break;
                case 'w': o.ign_all_space = true; break;
                case 'b': o.ign_space_change = true; break;
                case 'B': o.ign_blank = true; break;
                case 'a': o.text = true; break;
                case 'R': o.strip_cr = true; break;
                case 'p': case 'd': case 'T': case 't': break;
                default:
                    if (isdigit((unsigned char)ch)) { o.context = atoi(flags.c_str() + fk); fk = flags.size(); break; }
                    return c.fail(std::string("invalid option -- '") + ch + "'", 2);
            }
        }
    }
    if (ops.size() < 2) return c.fail(ops.empty() ? "missing operand after 'diff'" : "missing operand after '" + ops[0] + "'", 2);
    if (ops.size() > 2) return c.fail("extra operand '" + ops[2] + "'", 2);
    return diff_paths(c, ops[0], ops[1], o);
}

// ─── split ───────────────────────────────────────────────────────────────────

int c_split(Cmd& c) {
    uint64_t lines = 1000, bytes = 0, chunks = 0, line_bytes = 0;
    size_t suffix_len = 2;
    bool numeric = false, hex = false, verbose = false, elide = false;
    uint64_t start_num = 0;
    std::string add_suffix;
    std::vector<std::string> ops;
    for (size_t i = 1; i < c.args.size(); i++) {
        const std::string& a = c.args[i];
        std::string v;
        if (a == "-" || a.empty() || a[0] != '-') { ops.push_back(a); continue; }
        if (opt_value(c.args, i, 'l', "lines", v)) { lines = strtoull(v.c_str(), nullptr, 10); bytes = chunks = 0; continue; }
        if (opt_value(c.args, i, 'b', "bytes", v)) { bool ok; bytes = parse_bytes(v, &ok); if (!ok || !bytes) return c.fail("invalid number of bytes: '" + v + "'"); continue; }
        if (opt_value(c.args, i, 'C', "line-bytes", v)) { line_bytes = parse_bytes(v); continue; }
        if (opt_value(c.args, i, 'n', "number", v)) { chunks = strtoull(v.c_str(), nullptr, 10); if (!chunks) return c.fail("invalid number of chunks: '" + v + "'"); continue; }
        if (opt_value(c.args, i, 'a', "suffix-length", v)) { suffix_len = (size_t)atoi(v.c_str()); continue; }
        if (opt_value(c.args, i, 0, "additional-suffix", v)) { add_suffix = v; continue; }
        if (starts_with(a, "--numeric-suffixes")) { numeric = true; if (a.size() > 19) start_num = strtoull(a.c_str() + 19, nullptr, 10); continue; }
        if (starts_with(a, "--hex-suffixes")) { hex = true; if (a.size() > 15) start_num = strtoull(a.c_str() + 15, nullptr, 16); continue; }
        if (a == "-d") { numeric = true; continue; }
        if (a == "-x") { hex = true; continue; }
        if (a == "--verbose") { verbose = true; continue; }
        if (a == "-e" || a == "--elide-empty-files") { elide = true; continue; }
        if (isdigit((unsigned char)a[1])) { lines = strtoull(a.c_str() + 1, nullptr, 10); continue; }
        return c.fail("invalid option -- '" + a.substr(1) + "'");
    }
    if (ops.size() > 2) return c.fail("extra operand '" + ops[2] + "'");
    std::string input = ops.empty() ? "-" : ops[0], prefix = ops.size() > 1 ? ops[1] : "x";
    std::string d;
    if (!c.read_input(input, d)) return 1;
    std::vector<std::string> parts;
    if (chunks) {
        uint64_t per = d.size() / chunks;
        for (uint64_t k = 0; k < chunks; k++) {
            size_t st = (size_t)(k * per), en = k + 1 == chunks ? d.size() : (size_t)((k + 1) * per);
            parts.push_back(d.substr(st, en - st));
        }
    } else if (bytes) {
        for (size_t s = 0; s < d.size(); s += (size_t)bytes) parts.push_back(d.substr(s, (size_t)bytes));
    } else if (line_bytes) {
        size_t s = 0;
        while (s < d.size()) {
            size_t lim = std::min(d.size(), s + (size_t)line_bytes), cut = lim;
            if (lim < d.size()) {
                size_t nl = d.rfind('\n', lim - 1);
                if (nl != std::string::npos && nl >= s) cut = nl + 1;
            }
            parts.push_back(d.substr(s, cut - s));
            s = cut;
        }
    } else {
        if (!lines) return c.fail("invalid number of lines: '0'");
        size_t s = 0;
        while (s < d.size()) {
            size_t e = s;
            for (uint64_t k = 0; k < lines && e < d.size(); k++) {
                size_t nl = d.find('\n', e);
                e = nl == std::string::npos ? d.size() : nl + 1;
            }
            parts.push_back(d.substr(s, e - s));
            s = e;
        }
    }
    for (size_t k = 0; k < parts.size(); k++) {
        if (elide && parts[k].empty()) continue;
        uint64_t n = start_num + k;
        std::string suf;
        uint64_t base = numeric ? 10 : hex ? 16 : 26;
        uint64_t v = n;
        for (size_t p = 0; p < suffix_len; p++) {
            int digit = (int)(v % base);
            suf.insert(suf.begin(), numeric || hex ? "0123456789abcdef"[digit] : (char)('a' + digit));
            v /= base;
        }
        if (v) return c.fail("output file suffixes exhausted");
        std::string name = prefix + suf + add_suffix;
        if (verbose) c.out += "creating file '" + name + "'\n";
        c.write_file(c.path(name), parts[k], false);
        if (!c.err.empty()) return 1;
    }
    return 0;
}

}  // namespace

void text_builtins(std::map<std::string, Builtin>& m) {
    m["cat"] = c_cat;
    m["sort"] = c_sort;
    m["paste"] = c_paste;
    m["comm"] = c_comm;
    m["join"] = c_join;
    m["fold"] = c_fold;
    m["column"] = c_column;
    m["tac"] = c_tac;
    m["expand"] = c_expand_cmd;
    m["unexpand"] = c_unexpand;
    m["expr"] = c_expr;
    m["yes"] = c_yes;
    m["shuf"] = c_shuf;
    m["seq"] = c_seq;
    m["od"] = c_od;
    m["hexdump"] = c_hexdump;
    m["hd"] = c_hexdump;
    m["xxd"] = c_xxd;
    m["cmp"] = c_cmp;
    m["diff"] = c_diff;
    m["split"] = c_split;
}

void text_help(std::map<std::string, std::string>& h) {
    h["cat"] = "cat [-AbeEnstTv] [FILE...]          print files (-n numbers, -A shows tabs, ends, control characters)";
    h["sort"] = "sort [-bdfghiMnRrVsuzc] [-k F[.C][,F[.C]][OPTS]]... [-t C] [-o F] [FILE...]   sort lines";
    h["paste"] = "paste [-s] [-d LIST] [FILE...]     merge lines of files side by side";
    h["comm"] = "comm [-123] A B                    lines only in A, only in B, in both (sorted input)";
    h["join"] = "join [-1 F] [-2 F] [-t C] [-a N] [-v N] [-e S] [-o LIST] A B   join lines on a field";
    h["fold"] = "fold [-bs] [-w N] [FILE...]        wrap long lines";
    h["column"] = "column [-t] [-s SEP] [-o SEP] [-x] [FILE...]   columns or a table";
    h["tac"] = "tac [-s SEP] [FILE...]             lines in reverse order";
    h["expand"] = "expand [-i] [-t N] [FILE...]       tabs to spaces";
    h["unexpand"] = "unexpand [-a] [-t N] [FILE...]     spaces to tabs";
    h["expr"] = "expr EXPRESSION                    arithmetic, comparison, match, substr, index, length";
    h["yes"] = "yes [STRING]                       repeat a line (stops after 1 MB: pipes here are not streams)";
    h["shuf"] = "shuf [-n N] [-r] [-e ARGS | -i LO-HI | FILE]   shuffle lines";
    h["seq"] = "seq [-w] [-s SEP] [-f FMT] [FIRST [INCR]] LAST   number sequences";
    h["od"] = "od [-A doxn] [-t TYPE] [-j N] [-N N] [-v] [-abcdfiloxs] [FILE...]   octal, hex and character dumps";
    h["hexdump"] = "hexdump [-C] [-n LEN] [-s OFF] [-v] [FILE...]   hex view (also hd)";
    h["xxd"] = "xxd [-p] [-r] [-i] [-c N] [-g N] [-l N] [-s N] [-u] [-b] [IN [OUT]]   hex dump and back";
    h["cmp"] = "cmp [-s] [-l] [-b] [-n N] A [B]    compare files byte by byte";
    h["diff"] = "diff [-u|-U N|-c|-q] [-r] [-N] [-i] [-w] [-b] [-B] [-s] A B   compare files or folders";
    h["split"] = "split [-l N | -b SIZE | -n N] [-d] [-a LEN] [FILE [PREFIX]]   split a file into pieces";
}

}  // namespace oc::nxsh
