// nxsh_patch.cpp — patch, as GNU patch 2.7 does it (Phase 6.1b). It reads
// unified, context and normal diffs, ed scripts and git's headers (new,
// deleted, renamed and copied files), finds where each hunk goes with the
// same offsets and fuzz, notices reversed patches, and writes rejects and
// .orig backups, with GNU's messages and exit codes (0; 1 when hunks failed;
// 2 for trouble). There is no terminal to ask questions on, so its questions
// get their default answers, as GNU patch does without one.
#include <algorithm>
#include <cctype>
#include <cerrno>
#include <climits>
#include <cstring>
#include <strings.h>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "nxsh.hpp"
#include "nxsh_cmd.hpp"
#include "util.hpp"
#include "vfs.hpp"

namespace oc::nxsh {
namespace {

enum Diff { NO_DIFF, CONTEXT_DIFF, NORMAL_DIFF, ED_DIFF, NEW_CONTEXT_DIFF, UNI_DIFF, GIT_BINARY_DIFF };
enum { OLD = 0, NEW = 1, INDEX = 2, NONE = 3 };
enum Verbosity { SILENT, NORMAL, VERBOSE };
enum Quoting { Q_LITERAL, Q_SHELL, Q_SHELL_ALWAYS, Q_C, Q_ESCAPE };
const int kReg = 0100000, kLnk = 0120000, kDir = 0040000, kFmt = 0170000;

struct Fatal {};

std::string num(long n) { return std::to_string(n); }

bool is_space(char ch) { return ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r' || ch == '\f' || ch == '\v'; }
bool is_digit(char ch) { return ch >= '0' && ch <= '9'; }

// "a\tb" and friends in a quoted file name. Moves `end` past the closing quote.
bool parse_c_string(const char* s, std::string& out, const char*& end) {
    if (*s != '"') return false;
    out.clear();
    s++;
    while (*s && *s != '"') {
        if (*s != '\\') { out.push_back(*s++); continue; }
        s++;
        switch (*s) {
            case 'a': out.push_back('\a'); s++; break;
            case 'b': out.push_back('\b'); s++; break;
            case 'f': out.push_back('\f'); s++; break;
            case 'n': out.push_back('\n'); s++; break;
            case 'r': out.push_back('\r'); s++; break;
            case 't': out.push_back('\t'); s++; break;
            case 'v': out.push_back('\v'); s++; break;
            case '\\': case '"': out.push_back(*s++); break;
            case '0': case '1': case '2': case '3': case '4': case '5': case '6': case '7': {
                int v = 0;
                for (int k = 0; k < 3 && *s >= '0' && *s <= '7'; k++) v = v * 8 + (*s++ - '0');
                out.push_back((char)v);
                break;
            }
            default: return false;
        }
    }
    if (*s != '"') return false;
    end = s + 1;
    return true;
}

// Removes leading directories: all of them when n < 0, else n of them.
// False when the name hasn't that many.
bool strip_leading_slashes(std::string& name, int strip_leading) {
    int s = strip_leading;
    size_t n = 0;
    for (size_t p = 0; p < name.size(); p++) {
        if (name[p] == '/') {
            while (p + 1 < name.size() && name[p + 1] == '/') p++;
            if (strip_leading < 0 || --s >= 0) n = p + 1;
        }
    }
    if ((strip_leading < 0 || s <= 0) && n < name.size()) {
        name = name.substr(n);
        return true;
    }
    return false;
}

size_t base_len(const std::string& name) {
    size_t e = name.size();
    while (e > 1 && name[e - 1] == '/') e--;
    size_t b = name.rfind('/', e - 1);
    return b == std::string::npos ? e : e - b - 1;
}

const char* month_names[] = {"jan", "feb", "mar", "apr", "may", "jun", "jul", "aug", "sep", "oct", "nov", "dec"};

// A time zone at s ("+0200", "-05:30", "UTC", "GMT", "Z"): seconds east of UTC.
bool parse_zone(const char*& s, long& off) {
    while (*s == ' ' || *s == '\t') s++;
    if (*s == '+' || *s == '-') {
        int sign = *s == '-' ? -1 : 1;
        const char* p = s + 1;
        int h = 0, m = 0, digits = 0;
        while (is_digit(*p) && digits < 2) { h = h * 10 + (*p++ - '0'); digits++; }
        if (digits != 2) return false;
        if (*p == ':') p++;
        digits = 0;
        while (is_digit(*p) && digits < 2) { m = m * 10 + (*p++ - '0'); digits++; }
        if (digits != 2) return false;
        off = sign * (h * 3600L + m * 60L);
        s = p;
        return true;
    }
    if (!strncasecmp(s, "UTC", 3) || !strncasecmp(s, "GMT", 3)) { s += 3; off = 0; return true; }
    if (*s == 'Z' || *s == 'z') { s++; off = 0; return true; }
    return false;
}

// The time of a diff header ("2024-05-01 10:00:00.000000000 +0200",
// "Wed May  1 10:00:00 2024"), in seconds since 1970. Without a zone it is
// UTC when utc, else the console's time.
bool patch_header_time(const std::string& text, bool utc, int64_t& out) {
    const char* s = text.c_str();
    while (is_space(*s)) s++;
    int y = 0, mo = 0, d = 0, h = 0, mi = 0, sec = 0;
    auto num_at = [&](int& v, int min_digits, int max_digits) {
        int k = 0;
        v = 0;
        while (is_digit(*s) && k < max_digits) { v = v * 10 + (*s++ - '0'); k++; }
        return k >= min_digits;
    };
    auto clock = [&]() {
        if (!num_at(h, 1, 2) || *s++ != ':' || !num_at(mi, 2, 2)) return false;
        if (*s == ':') { s++; if (!num_at(sec, 2, 2)) return false; }
        if (*s == '.' || *s == ',') { s++; while (is_digit(*s)) s++; }
        return true;
    };
    if (is_digit(*s)) {
        if (!num_at(y, 4, 4) || *s++ != '-' || !num_at(mo, 1, 2) || *s++ != '-' || !num_at(d, 1, 2)) return false;
        while (*s == ' ' || *s == 'T') s++;
        if (!clock()) return false;
    } else {
        // Www Mmm dd HH:MM:SS [ZONE] YYYY
        while (isalpha((unsigned char)*s)) s++;
        while (*s == ' ' || *s == ',') s++;
        std::string m(s, std::min<size_t>(3, strlen(s)));
        mo = 0;
        for (int k = 0; k < 12; k++) if (!strncasecmp(m.c_str(), month_names[k], 3)) mo = k + 1;
        if (!mo) return false;
        while (isalpha((unsigned char)*s)) s++;
        while (*s == ' ') s++;
        if (!num_at(d, 1, 2)) return false;
        while (*s == ' ') s++;
        if (!clock()) return false;
        long zoff;
        const char* save = s;
        bool zone_first = parse_zone(s, zoff);
        if (!zone_first) s = save;
        while (*s == ' ') s++;
        if (!num_at(y, 4, 4)) return false;
        int64_t t = utc_seconds(y, mo, d, h, mi, sec);
        if (zone_first) { out = t - zoff; return true; }
        long off2;
        if (parse_zone(s, off2)) { out = t - off2; return true; }
        if (utc) { out = t; return true; }
        struct tm tmv;
        int off = 0;
        broken_down(t, false, tmv, off);
        out = t - off;
        return true;
    }
    int64_t t = utc_seconds(y, mo, d, h, mi, sec);
    long zoff;
    if (parse_zone(s, zoff)) { out = t - zoff; return true; }
    if (utc) { out = t; return true; }
    struct tm tmv;
    int off = 0;
    broken_down(t, false, tmv, off);
    out = t - off;
    return true;
}

struct Patcher {
    explicit Patcher(Cmd& cmd) : c(cmd) {}
    Cmd& c;

    // ── Options ──
    int strippath = -1;
    bool reverse_flag_specified = false, noreverse = false, force = false, batch = false;
    bool dry_run = false, make_backups = false, backup_if_mismatch = true, posixly_correct = false;
    bool remove_empty_files = false, canonicalize_ws = false, set_time = false, set_utc = false;
    bool no_strip_trailing_cr = false, explicit_inname = false;
    Verbosity verbosity = NORMAL;
    Quoting quoting = Q_SHELL;
    long maxfuzz = 2;
    Diff reject_format = NO_DIFF;
    std::string outfile, rejname, do_defines, origprae, origbase, origsuff, patchname;
    bool has_origprae = false, has_origbase = false, has_origsuff = false;
    std::string simple_backup_suffix = ".orig";
    std::string version_control;   // "", simple, numbered, existing
    int read_only = 1;             // 0 ignore, 1 warn, 2 fail
    std::string base;              // where names are looked up (cwd, or -d)

    // ── Messages ──
    bool msgs_to_err = false;      // -o -: the patched text owns stdout
    bool pending_nl = false;       // the newline after an unanswered question
    void say(const std::string& s) {
        std::string t = pending_nl ? "\n" + s : s;
        pending_nl = false;
        if (msgs_to_err) live_err(c, t);
        else c.out += t;
    }
    void flush_pending() {
        if (pending_nl) say("");
    }
    [[noreturn]] void fatal(const std::string& m) {
        live_err(c, "patch: **** " + m + "\n");
        flush_pending();
        throw Fatal{};
    }
    [[noreturn]] void pfatal(const std::string& m, const std::string& why) {
        live_err(c, "patch: **** " + m + " : " + why + "\n");
        flush_pending();
        throw Fatal{};
    }
    // No terminal to read an answer from: GNU patch then prints the question
    // and a newline, and takes the default. The newline sits in stdout's
    // buffer until the next message, so an error can come before it.
    void ask(const std::string& q) {
        say(q);
        pending_nl = true;
    }

    std::string quote(const std::string& s) const {
        if (quoting == Q_LITERAL) return s;
        if (quoting == Q_C || quoting == Q_ESCAPE) {
            std::string o = quoting == Q_C ? "\"" : "";
            for (unsigned char ch : s) {
                switch (ch) {
                    case '\\': o += "\\\\"; break;
                    case '\n': o += "\\n"; break;
                    case '\t': o += "\\t"; break;
                    case '\r': o += "\\r"; break;
                    case '\a': o += "\\a"; break;
                    case '\b': o += "\\b"; break;
                    case '\f': o += "\\f"; break;
                    case '\v': o += "\\v"; break;
                    case '"': o += quoting == Q_C ? "\\\"" : "\""; break;
                    case ' ': o += quoting == Q_ESCAPE ? "\\ " : " "; break;
                    default:
                        if (ch < 32 || ch >= 127) {
                            char b[8];
                            snprintf(b, sizeof b, "\\%03o", ch);
                            o += b;
                        } else o.push_back((char)ch);
                }
            }
            return quoting == Q_C ? o + "\"" : o;
        }
        bool need = s.empty() || quoting == Q_SHELL_ALWAYS;
        for (size_t i = 0; i < s.size() && !need; i++) {
            unsigned char ch = s[i];
            if (ch < 32 || ch >= 127) need = true;
            else if (strchr(" !\"$&()*;<=>[^`|'\\?", ch)) need = true;
            else if ((ch == '#' || ch == '~') && i == 0) need = true;
            else if ((ch == '{' || ch == '}') && s.size() == 1) need = true;
        }
        if (!need) return s;
        // A name whose only troublesome character is ' goes in double quotes.
        if (s.find('\'') != std::string::npos) {
            bool compat = true;
            for (unsigned char ch : s)
                if (ch < 32 || ch >= 127 || strchr("!\"$&()*;<=>[^`|\\?{}#~", ch)) compat = false;
            if (compat) return "\"" + s + "\"";
        }
        std::string o = "'";
        for (char ch : s) {
            if (ch == '\'') o += "'\\''";
            else o.push_back(ch);
        }
        return o + "'";
    }

    // ── Files ──
    struct St {
        bool exists = false, dir = false;
        uint64_t size = 0;
        int64_t mtime = 0;
        int type() const { return dir ? kDir : kReg; }
    };
    std::string vpath(const std::string& name) const { return vfs::normalize(base, name); }
    St stat_file(const std::string& name) const {
        vfs::Stat s = vfs::stat(vpath(name));
        St r;
        r.exists = s.exists;
        r.dir = s.is_dir;
        r.size = s.size;
        r.mtime = s.mtime;
        return r;
    }
    enum { UNKNOWN, CREATED, DELETE_LATER };
    std::map<std::string, int> file_ids;
    int lookup_file_id(const std::string& name) const {
        auto it = file_ids.find(vpath(name));
        return it == file_ids.end() ? (int)UNKNOWN : it->second;
    }
    void insert_file_id(const std::string& name, int v) { file_ids[vpath(name)] = v; }

    void write_out(const std::string& name, const std::string& data, bool append = false) {
        std::string vp = vpath(name), e;
        c.before_write(vp);
        std::string parent = vfs::dirname(vp);
        if (!vfs::is_dir(parent) && !vfs::mkdirs(parent, &e)) pfatal("Can't create file " + quote(name), e);
        if (!vfs::write_file(vp, data, append, &e)) pfatal("Can't create file " + quote(name), e);
    }
    void remove_out(const std::string& name) {
        std::string vp = vpath(name), e;
        c.before_write(vp);
        if (vfs::exists(vp) && !vfs::remove_file(vp, &e)) pfatal("Can't remove file " + quote(name), e);
    }

    // ── The patch ──
    std::string pdata;
    size_t pfp = 0;                // read position
    long p_input_line = 0;
    size_t p_base = 0;             // where to look for the next patch
    long p_bline = 1;
    size_t p_start = 0;            // where the current patch starts
    long p_sline = 0;
    size_t p_indent = 0;
    int p_rfc934_nesting = 0;
    bool p_strip_trailing_cr = false, pass_comments = false;
    std::string buf;               // the last line read, with its newline
    Diff diff_type = NO_DIFF;
    std::string p_name[3], p_timestr[2], p_sha1[2];
    int64_t p_timestamp[2] = {-1, -1};
    int p_says_nonexistent[2] = {0, 0};   // 1: empty, 2: doesn't exist
    int p_mode[2] = {0, 0};
    bool p_copy[2] = {false, false}, p_rename[2] = {false, false};
    bool p_git_diff = false;
    std::string revision;
    std::vector<std::string> invalid_names;

    // The current hunk, as a context diff: [0] is "*** a,b", then the old
    // lines, the "--- c,d" line (char '=') and the new lines; '^' at the end.
    std::vector<std::string> p_line;
    std::vector<char> p_Char;
    long p_end = -1, p_max = 0, hunkmax = 125;
    long p_first = 0, p_newfirst = 0, p_ptrn_lines = 0, p_repl_lines = 0;
    long p_prefix_context = 0, p_suffix_context = 0, p_hunk_beg = 0;
    std::string p_c_function;
    bool has_c_function = false;

    void ensure(long i) {
        if ((long)p_line.size() <= i + 1) {
            p_line.resize(i + 2);
            p_Char.resize(i + 2, '^');
        }
    }
    char pch_char(long i) const { return i >= 0 && i < (long)p_Char.size() ? p_Char[i] : '^'; }
    bool pch_copy() const { return p_copy[OLD] && p_copy[NEW]; }
    bool pch_rename() const { return p_rename[OLD] && p_rename[NEW]; }

    void next_intuit_at(size_t pos, long line) { p_base = pos; p_bline = line; }

    size_t pget_line(size_t indent, int nesting, bool strip_cr) {
        const size_t n = pdata.size();
        for (;;) {
            size_t i = 0;
            int ch;
            for (;;) {
                if (pfp >= n) return 0;
                ch = (unsigned char)pdata[pfp++];
                if (indent <= i) break;
                if (ch == ' ' || ch == 'X') i++;
                else if (ch == '\t') i = (i + 8) & ~(size_t)7;
                else break;
            }
            buf.clear();
            bool cut = false;
            while (ch == '-' && 0 <= --nesting) {
                if (pfp >= n) { cut = true; break; }
                ch = (unsigned char)pdata[pfp++];
                if (ch != ' ') { buf = "-"; break; }
                if (pfp >= n) { cut = true; break; }
                ch = (unsigned char)pdata[pfp++];
            }
            if (!cut) {
                for (;;) {
                    buf.push_back((char)ch);
                    if (ch == '\n') break;
                    if (pfp >= n) { cut = true; break; }
                    ch = (unsigned char)pdata[pfp++];
                }
            }
            if (cut) {
                say("patch unexpectedly ends in middle of line\n");
                return 0;
            }
            p_input_line++;
            if (buf[0] != '#' || pass_comments) break;
        }
        if (strip_cr && buf.size() >= 2 && buf[buf.size() - 2] == '\r') buf.erase(buf.size() - 2, 1);
        return buf.size();
    }
    size_t get_line() { return pget_line(p_indent, p_rfc934_nesting, p_strip_trailing_cr); }

    // A "\ No newline at end of file" line comes next: skip it.
    bool incomplete_line() {
        if (pfp < pdata.size() && pdata[pfp] == '\\') {
            pfp++;
            while (pfp < pdata.size() && pdata[pfp++] != '\n') {}
            return true;
        }
        return false;
    }

    [[noreturn]] void malformed() { fatal("malformed patch at line " + num(p_input_line) + ": " + buf); }

    const char* scan_linenum(const char* s0, long& out) {
        const char* s = s0;
        long n = 0;
        bool overflow = false;
        for (; is_digit(*s); s++) {
            long nn = 10 * n + (*s - '0');
            overflow |= nn / 10 != n;
            n = nn;
        }
        if (s == s0) fatal("missing line number at line " + num(p_input_line) + ": " + buf);
        if (overflow) fatal("line number " + std::string(s0, s - s0) + " is too large at line " + num(p_input_line) + ": " + buf);
        out = n;
        return s;
    }

    // ── Names ──
    bool filename_is_safe(const std::string& name) const {
        if (!name.empty() && name[0] == '/') return false;
        const char* p = name.c_str();
        while (*p) {
            if (*p == '.' && *++p == '.' && (!*++p || *p == '/')) return false;
            while (*p && *p != '/') p++;
            while (*p == '/') p++;
        }
        return true;
    }
    bool name_is_valid(const std::string& name) {
        for (auto& n : invalid_names) if (n == name) return false;
        bool ok = filename_is_safe(name) || base == "/";
        if (!ok) {
            say("Ignoring potentially dangerous file name " + quote(name) + "\n");
            invalid_names.push_back(name);
        }
        return ok;
    }

    void fetchname(const char* at, int strip_leading, std::string& pname, std::string* ptimestr, int64_t* pstamp) {
        while (is_space(*at)) at++;
        std::string name;
        const char* t;
        if (*at == '"') {
            if (!parse_c_string(at, name, t)) return;
        } else {
            for (t = at; *t; t++) {
                if (is_space(*t)) {
                    // Spaces inside a name are allowed when a tab separates it from the date.
                    const char* u = t;
                    while (*u != '\t' && is_space(u[1])) u++;
                    if (*u != '\t' && strchr(u + 1, pstamp ? '\t' : '\n')) continue;
                    break;
                }
            }
            name.assign(at, t - at);
        }
        if (name == "/dev/null") {
            if (pstamp) *pstamp = 0;
            return;
        }
        if (!strip_leading_slashes(name, strip_leading)) return;
        std::string timestr;
        if (ptimestr) {
            const char* u = t + strlen(t);
            if (u != t && u[-1] == '\n') u--;
            if (u != t && u[-1] == '\r') u--;
            timestr.assign(t, u - t);
        }
        int64_t stamp = -1;
        if (*t != '\n') {
            if (!pstamp) return;
            int64_t tt;
            if (patch_header_time(t, set_utc, tt)) {
                // The epoch means "no such file"; the header's time is local, so
                // any time within a day of it counts.
                if (!(set_time || set_utc) && tt > -25L * 3600 && tt < 26L * 3600) stamp = 0;
                else stamp = tt;
            }
        }
        pname = name;
        if (ptimestr) *ptimestr = timestr;
        if (pstamp) *pstamp = stamp;
    }

    bool parse_name(const char*& s, int strip, std::string& out) {
        while (is_space(*s)) s++;
        if (*s == '"') {
            if (!parse_c_string(s, out, s)) return false;
        } else {
            const char* t = s;
            while (*t && !is_space(*t)) t++;
            out.assign(s, t - s);
            s = t;
        }
        return strip_leading_slashes(out, strip);
    }

    static int fetchmode(const char* str) {
        while (is_space(*str)) str++;
        const char* s = str;
        int mode = 0;
        for (; s < str + 6; s++) {
            if (*s >= '0' && *s <= '7') mode = (mode << 3) + (*s - '0');
            else { mode = 0; break; }
        }
        if (*s == '\r') s++;
        if (*s != '\n') mode = 0;
        return mode;
    }
    static const char* skip_hex_digits(const char* str) {
        const char* s = str;
        while ((*s >= '0' && *s <= '9') || (*s >= 'a' && *s <= 'f')) s++;
        return s == str ? nullptr : s;
    }
    static int sha1_says_nonexistent(const std::string& sha1) {
        if (sha1.find_first_not_of('0') == std::string::npos) return 2;
        const char* empty = "e69de29bb2d1d6434b8b29ae775ad8c2e48c5391";
        return strncmp(sha1.c_str(), empty, sha1.size()) == 0 && sha1.size() <= strlen(empty);
    }

    int prefix_components(const std::string& f, bool checkdirs) const {
        int count = 0;
        for (size_t k = 1; k < f.size(); k++) {
            if (f[k] == '/' && f[k - 1] != '/') {
                if (checkdirs && !vfs::is_dir(vpath(f.substr(0, k)))) break;
                count++;
            }
        }
        return count;
    }

    int best_name(const int* ignore) {
        int components[3] = {0, 0, 0}, components_min = INT_MAX;
        size_t basename_len[3] = {0, 0, 0}, basename_len_min = SIZE_MAX, len[3] = {0, 0, 0}, len_min = SIZE_MAX;
        for (int i = OLD; i <= INDEX; i++) {
            if (p_name[i].empty() || ignore[i]) continue;
            components[i] = prefix_components(p_name[i], false);
            if (components_min < components[i]) continue;
            components_min = components[i];
            basename_len[i] = base_len(p_name[i]);
            if (basename_len_min < basename_len[i]) continue;
            basename_len_min = basename_len[i];
            len[i] = p_name[i].size();
            if (len_min < len[i]) continue;
            len_min = len[i];
        }
        int i = OLD;
        for (; i <= INDEX; i++)
            if (!p_name[i].empty() && !ignore[i] && name_is_valid(p_name[i]) && components[i] == components_min &&
                basename_len[i] == basename_len_min && len[i] == len_min)
                break;
        return i;
    }

    // ── The file being patched ──
    std::string inname;
    int inerrno = -1;              // -1: not looked at yet
    St instat;
    std::vector<std::string> i_lines;   // [1..input_lines], with their newlines
    long input_lines = 0, last_frozen_line = 0, in_offset = 0, out_offset = 0;
    bool reverse = false, skip_rest_of_patch = false;
    const std::string empty_line;
    const std::string& ifetch(long line) const {
        return line >= 1 && line <= input_lines ? i_lines[line] : empty_line;
    }

    bool ok_to_reverse(const std::string& msg) {
        bool r = false;
        if (noreverse || !(force && verbosity == SILENT)) say(msg);
        if (noreverse) {
            say("  Skipping patch.\n");
            skip_rest_of_patch = true;
        } else if (force) {
            if (verbosity != SILENT) say("  Applying it anyway.\n");
        } else if (batch) {
            say(reverse ? "  Ignoring -R.\n" : "  Assuming -R.\n");
            r = true;
        } else {
            ask(reverse ? "  Ignore -R? [n] " : "  Assume -R? [n] ");
            ask("Apply anyway? [n] ");
            if (verbosity != SILENT) say("Skipping patch.\n");
            skip_rest_of_patch = true;
        }
        return r;
    }

    bool maybe_reverse(const std::string& name, bool nonexistent, bool is_empty) {
        bool looks_reversed = (int)(!is_empty) < p_says_nonexistent[reverse ^ is_empty];
        // Empty files may be created and deleted when git's index line says so.
        if (is_empty && p_says_nonexistent[reverse ^ nonexistent] == 1 && p_says_nonexistent[!reverse ^ nonexistent] == 2)
            return false;
        if (looks_reversed) {
            std::string m = std::string("The next patch") + (reverse ? ", when reversed," : "") + " would " +
                            (nonexistent ? "delete" : is_empty ? "empty out" : "create") + " the file " + quote(name) +
                            ",\nwhich " + (nonexistent ? "does not exist" : is_empty ? "is already empty" : "already exists") + "!";
            reverse ^= ok_to_reverse(m);
        }
        return looks_reversed;
    }

    static char get_ed_command_letter(const char* line) {
        const char* p = line;
        bool pair = false;
        if (is_digit(*p)) {
            while (is_digit(*++p)) {}
            if (*p == ',') {
                if (!is_digit(*++p)) return 0;
                while (is_digit(*++p)) {}
                pair = true;
            }
        }
        char letter = *p++;
        switch (letter) {
            case 'a': case 'i':
                if (pair) return 0;
                break;
            case 'c': case 'd':
                break;
            case 's':
                if (strncmp(p, "/.//", 4) != 0) return 0;
                p += 4;
                break;
            default:
                return 0;
        }
        while (*p == ' ' || *p == '\t') p++;
        return *p == '\n' ? letter : 0;
    }

    // What kind of diff comes next, its file names, and which file to patch.
    Diff intuit_diff_type(bool need_header, int& p_file_type) {
        size_t this_line = 0;
        bool have_fcl = false;
        size_t first_command_line = 0;
        char first_ed_command_letter = 0;
        long fcl_line = 0;
        bool this_is_a_command = false, stars_this_line = false, extended_headers = false;
        size_t indent = 0;
        Diff retval = NO_DIFF;

        for (auto& n : p_name) n.clear();
        invalid_names.clear();
        for (int i = OLD; i <= NEW; i++) {
            p_timestr[i].clear();
            p_sha1[i].clear();
            p_mode[i] = 0;
            p_copy[i] = p_rename[i] = false;
        }
        p_git_diff = false;
        if (diff_type == ED_DIFF || diff_type == NORMAL_DIFF) need_header = false;
        p_rfc934_nesting = 0;
        p_timestamp[OLD] = p_timestamp[NEW] = -1;
        p_says_nonexistent[OLD] = p_says_nonexistent[NEW] = 0;
        pfp = p_base;
        p_input_line = p_bline - 1;
        for (;;) {
            size_t previous_line = this_line;
            bool last_line_was_command = this_is_a_command;
            bool stars_last_line = stars_this_line;
            size_t indent_last_line = indent;
            indent = 0;
            this_line = pfp;
            size_t chars_read = pget_line(0, 0, false);
            if (!chars_read) {
                if (first_ed_command_letter) {   // nothing but deletes!?
                    p_start = first_command_line;
                    p_sline = fcl_line;
                    retval = ED_DIFF;
                    break;
                }
                p_start = this_line;
                p_sline = p_input_line;
                if (extended_headers) { retval = UNI_DIFF; break; }   // no hunks: any type will do
                return NO_DIFF;
            }
            bool strip_trailing_cr = chars_read >= 2 && buf[chars_read - 2] == '\r';
            const char* s = buf.c_str();
            for (; *s == ' ' || *s == '\t' || *s == 'X'; s++) indent = *s == '\t' ? (indent + 8) & ~(size_t)7 : indent + 1;
            if (is_digit(*s)) {
                const char* t = s + 1;
                while (is_digit(*t) || *t == ',') t++;
                if (*t == 'd' || *t == 'c' || *t == 'a') {
                    for (t++; is_digit(*t) || *t == ','; t++) {}
                    while (*t == ' ' || *t == '\t') t++;
                    if (*t == '\r') t++;
                    this_is_a_command = *t == '\n';
                }
            }
            char ed_command_letter = 0;
            if (!need_header && !have_fcl && ((ed_command_letter = get_ed_command_letter(s)) || this_is_a_command)) {
                have_fcl = true;
                first_command_line = this_line;
                first_ed_command_letter = ed_command_letter;
                fcl_line = p_input_line;
                p_indent = indent;
                p_strip_trailing_cr = strip_trailing_cr;
            }
            if (!stars_last_line && !strncmp(s, "*** ", 4)) {
                fetchname(s + 4, strippath, p_name[OLD], &p_timestr[OLD], &p_timestamp[OLD]);
                need_header = false;
            } else if (!strncmp(s, "+++ ", 4)) {
                fetchname(s + 4, strippath, p_name[OLD], &p_timestr[OLD], &p_timestamp[OLD]);   // swapped below
                need_header = false;
                p_strip_trailing_cr = strip_trailing_cr;
            } else if (!strncmp(s, "Index:", 6)) {
                fetchname(s + 6, strippath, p_name[INDEX], nullptr, nullptr);
                need_header = false;
                p_strip_trailing_cr = strip_trailing_cr;
            } else if (!strncmp(s, "Prereq:", 7)) {
                const char* t = s + 7;
                while (is_space(*t)) t++;
                const char* r = t;
                while (*t && !is_space(*t)) t++;
                if (*t) {
                    const char* u = t + 1;
                    while (is_space(*u)) u++;
                    if (*u) say("Prereq: with multiple words at line " + num((long)this_line) + " of patch\n");
                }
                revision.assign(r, t - r);
            } else if (!strncmp(s, "diff --git ", 11)) {
                if (extended_headers) {
                    p_start = this_line;
                    p_sline = p_input_line;
                    retval = UNI_DIFF;
                    break;
                }
                p_name[OLD].clear();
                p_name[NEW].clear();
                const char* u = s + 11;
                bool ok = parse_name(u, strippath, p_name[OLD]) && is_space(*u) && parse_name(u, strippath, p_name[NEW]);
                if (ok) {
                    while (is_space(*u)) u++;
                    ok = !*u;
                }
                if (!ok) p_name[OLD].clear(), p_name[NEW].clear();
                p_git_diff = true;
                need_header = false;
            } else if (p_git_diff && !strncmp(s, "index ", 6)) {
                const char* u = skip_hex_digits(s + 6);
                const char* v = nullptr;
                if (u && u[0] == '.' && u[1] == '.' && (v = skip_hex_digits(u + 2)) && (!*v || is_space(*v))) {
                    p_sha1[OLD].assign(s + 6, u - (s + 6));
                    p_sha1[NEW].assign(u + 2, v - (u + 2));
                    p_says_nonexistent[OLD] = sha1_says_nonexistent(p_sha1[OLD]);
                    p_says_nonexistent[NEW] = sha1_says_nonexistent(p_sha1[NEW]);
                    while (is_space(*v)) v++;
                    if (*v) p_mode[OLD] = p_mode[NEW] = fetchmode(v);
                    extended_headers = true;
                }
            } else if (p_git_diff && !strncmp(s, "old mode ", 9)) {
                p_mode[OLD] = fetchmode(s + 9);
                extended_headers = true;
            } else if (p_git_diff && !strncmp(s, "new mode ", 9)) {
                p_mode[NEW] = fetchmode(s + 9);
                extended_headers = true;
            } else if (p_git_diff && !strncmp(s, "deleted file mode ", 18)) {
                p_mode[OLD] = fetchmode(s + 18);
                p_says_nonexistent[NEW] = 2;
                extended_headers = true;
            } else if (p_git_diff && !strncmp(s, "new file mode ", 14)) {
                p_mode[NEW] = fetchmode(s + 14);
                p_says_nonexistent[OLD] = 2;
                extended_headers = true;
            } else if (p_git_diff && !strncmp(s, "rename from ", 12)) {
                p_rename[OLD] = true;   // git leaves out the prefix here: only the fact counts
                extended_headers = true;
            } else if (p_git_diff && !strncmp(s, "rename to ", 10)) {
                p_rename[NEW] = true;
                extended_headers = true;
            } else if (p_git_diff && !strncmp(s, "copy from ", 10)) {
                p_copy[OLD] = true;
                extended_headers = true;
            } else if (p_git_diff && !strncmp(s, "copy to ", 8)) {
                p_copy[NEW] = true;
                extended_headers = true;
            } else if (p_git_diff && !strncmp(s, "GIT binary patch", 16)) {
                p_start = this_line;
                p_sline = p_input_line;
                retval = GIT_BINARY_DIFF;
                break;
            } else {
                const char* t = s;
                while (t[0] == '-' && t[1] == ' ') t += 2;
                if (!strncmp(t, "--- ", 4)) {
                    int64_t timestamp = -1;
                    fetchname(t + 4, strippath, p_name[NEW], &p_timestr[NEW], &timestamp);
                    need_header = false;
                    if (timestamp != -1) {
                        p_timestamp[NEW] = timestamp;
                        p_rfc934_nesting = (int)((t - s) >> 1);
                    }
                    p_strip_trailing_cr = strip_trailing_cr;
                }
            }
            if (need_header) continue;
            if ((diff_type == NO_DIFF || diff_type == ED_DIFF) && have_fcl && !strcmp(s, ".\n")) {
                p_start = first_command_line;
                p_sline = fcl_line;
                retval = ED_DIFF;
                break;
            }
            if ((diff_type == NO_DIFF || diff_type == UNI_DIFF) && !strncmp(s, "@@ -", 4)) {
                // The names were read backwards: swap them.
                std::swap(p_timestamp[OLD], p_timestamp[NEW]);
                std::swap(p_name[OLD], p_name[NEW]);
                std::swap(p_timestr[OLD], p_timestr[NEW]);
                s += 4;
                if (s[0] == '0' && !is_digit(s[1])) p_says_nonexistent[OLD] = 1 + !p_timestamp[OLD];
                while (*s != ' ' && *s != '\n' && *s) s++;
                while (*s == ' ') s++;
                if (s[0] == '+' && s[1] == '0' && !is_digit(s[2])) p_says_nonexistent[NEW] = 1 + !p_timestamp[NEW];
                p_indent = indent;
                p_start = this_line;
                p_sline = p_input_line;
                retval = UNI_DIFF;
                break;
            }
            stars_this_line = !strncmp(s, "********", 8);
            if ((diff_type == NO_DIFF || diff_type == CONTEXT_DIFF || diff_type == NEW_CONTEXT_DIFF) && stars_last_line &&
                indent_last_line == indent && !strncmp(s, "*** ", 4)) {
                s += 4;
                if (s[0] == '0' && !is_digit(s[1])) p_says_nonexistent[OLD] = 1 + !p_timestamp[OLD];
                const char* e = strchr(s, '\n');
                if (!e) e = s + strlen(s);
                p_indent = indent;
                p_strip_trailing_cr = strip_trailing_cr;
                p_start = previous_line;
                p_sline = p_input_line - 1;
                retval = e > s && e[-1] == '*' ? NEW_CONTEXT_DIFF : CONTEXT_DIFF;
                // Scan the first hunk to see whether the file's contents go away.
                size_t saved_base = p_base;
                long saved_bline = p_bline;
                pfp = previous_line;
                p_input_line -= 2;
                if (another_hunk(retval, false) && !p_repl_lines && p_newfirst == 1)
                    p_says_nonexistent[NEW] = 1 + !p_timestamp[NEW];
                next_intuit_at(saved_base, saved_bline);
                break;
            }
            if ((diff_type == NO_DIFF || diff_type == NORMAL_DIFF) && last_line_was_command &&
                (!strncmp(s, "< ", 2) || !strncmp(s, "> ", 2))) {
                p_start = previous_line;
                p_sline = p_input_line - 1;
                p_indent = indent;
                retval = NORMAL_DIFF;
                break;
            }
        }

        // The file type, when the modes agree on one.
        int file_type = p_mode[OLD] & kFmt;
        if (file_type) {
            int nt = p_mode[NEW] & kFmt;
            if (nt && file_type != nt) file_type = 0;
        } else {
            file_type = p_mode[NEW] & kFmt;
            if (!file_type) file_type = kReg;
        }
        p_file_type = file_type;

        // Which file to patch: the best of the old, new and index names that
        // exist; or, for a patch that creates a file, the one that needs the
        // fewest new folders.
        int i = NONE;
        int stat_errno[3] = {0, 0, 0};
        St st[3];
        if (inname.empty()) {
            int i0 = NONE;
            if (!posixly_correct && (!p_name[OLD].empty() || !p_name[NEW].empty()) && !p_name[INDEX].empty())
                p_name[INDEX].clear();
            for (i = OLD; i <= INDEX; i++) {
                if (p_name[i].empty()) continue;
                if (i0 != NONE && p_name[i0] == p_name[i]) {
                    stat_errno[i] = stat_errno[i0];
                    st[i] = st[i0];
                } else {
                    st[i] = stat_file(p_name[i]);
                    stat_errno[i] = st[i].exists ? 0 : ENOENT;
                    if (!stat_errno[i]) {
                        if (lookup_file_id(p_name[i]) == DELETE_LATER) stat_errno[i] = ENOENT;
                        else if (posixly_correct && name_is_valid(p_name[i])) break;
                    }
                }
                i0 = i;
            }
            if (!posixly_correct) {
                i = best_name(stat_errno);
                if (i0 != NONE && (i == NONE || st[i].type() == file_type) &&
                    maybe_reverse(p_name[i == NONE ? i0 : i], i == NONE, i == NONE || st[i].size == 0) && i == NONE)
                    i = i0;
                if (i == NONE && p_says_nonexistent[reverse]) {
                    int newdirs[3] = {0, 0, 0}, newdirs_min = INT_MAX, distance[3] = {0, 0, 0};
                    for (int k = OLD; k <= INDEX; k++) {
                        if (p_name[k].empty()) continue;
                        newdirs[k] = prefix_components(p_name[k], false) - prefix_components(p_name[k], true);
                        newdirs_min = std::min(newdirs_min, newdirs[k]);
                    }
                    for (int k = OLD; k <= INDEX; k++)
                        if (!p_name[k].empty()) distance[k] = newdirs[k] - newdirs_min;
                    i = best_name(distance);
                }
            }
        }
        if ((pch_rename() || pch_copy()) && inname.empty() &&
            !((i == OLD || i == NEW) && !p_name[!reverse].empty() && name_is_valid(p_name[!reverse]))) {
            say(std::string("Cannot ") + (pch_rename() ? "rename" : "copy") + " file without two valid file names\n");
            skip_rest_of_patch = true;
        }
        if (i == NONE) {
            if (!inname.empty()) {
                instat = stat_file(inname);
                inerrno = instat.exists ? 0 : ENOENT;
                if (inerrno || instat.type() == file_type) maybe_reverse(inname, inerrno != 0, inerrno || instat.size == 0);
            } else inerrno = -1;
        } else {
            inname = p_name[i];
            inerrno = stat_errno[i];
            instat = st[i];
        }
        return retval;
    }

    void skip_to(size_t file_pos, long file_line) {
        if ((verbosity == VERBOSE || inname.empty()) && p_base < file_pos) {
            say("The text leading up to this was:\n--------------------------\n");
            std::string t;
            size_t k = p_base;
            while (k < file_pos) {
                size_t e = pdata.find('\n', k);
                if (e == std::string::npos) e = pdata.size() - 1;
                t += "|" + pdata.substr(k, e - k + 1);
                k = e + 1;
            }
            say(t);
            say("--------------------------\n");
        }
        pfp = file_pos;
        p_input_line = file_line - 1;
    }

    bool there_is_another_patch(bool need_header, int& file_type) {
        if (p_base != 0 && p_base >= pdata.size()) {
            if (verbosity == VERBOSE) say("done\n");
            return false;
        }
        if (verbosity == VERBOSE) say("Hmm...");
        diff_type = intuit_diff_type(need_header, file_type);
        if (diff_type == NO_DIFF) {
            if (verbosity == VERBOSE)
                say(p_base ? "  Ignoring the trailing garbage.\ndone\n" : "  I can't seem to find a patch in there anywhere.\n");
            if (!p_base && !pdata.empty()) fatal("Only garbage was found in the patch input.");
            return false;
        }
        if (skip_rest_of_patch) {
            pfp = p_start;
            p_input_line = p_sline - 1;
            return true;
        }
        if (verbosity == VERBOSE) {
            const char* what = diff_type == UNI_DIFF ? "a unified diff"
                             : diff_type == CONTEXT_DIFF ? "a context diff"
                             : diff_type == NEW_CONTEXT_DIFF ? "a new-style context diff"
                             : diff_type == NORMAL_DIFF ? "a normal diff"
                             : diff_type == GIT_BINARY_DIFF ? "a git binary diff" : "an ed script";
            say(std::string("  ") + (p_base == 0 ? "L" : "The next patch l") + "ooks like " + what + " to me...\n");
        }
        if (no_strip_trailing_cr) p_strip_trailing_cr = false;
        if (verbosity != SILENT) {
            if (p_indent) say("(Patch is indented " + num((long)p_indent) + " space" + (p_indent == 1 ? "" : "s") + ".)\n");
            if (p_strip_trailing_cr) say("(Stripping trailing CRs from patch; use --binary to disable.)\n");
            if (inname.empty()) {
                say("can't find file to patch at input line " + num(p_sline) + "\n");
                if (diff_type != ED_DIFF && diff_type != NORMAL_DIFF)
                    say(strippath == -1 ? "Perhaps you should have used the -p or --strip option?\n"
                                        : "Perhaps you used the wrong -p or --strip option?\n");
            }
        }
        skip_to(p_start, p_sline);
        if (inname.empty()) {
            if (force || batch) {
                say("No file to patch.  Skipping patch.\n");
                skip_rest_of_patch = true;
                return true;
            }
            ask("File to patch: ");
            ask("Skip this patch? [y] ");
            if (verbosity != SILENT) say("Skipping patch.\n");
            skip_rest_of_patch = true;
        }
        return true;
    }

    // Reads the next hunk into p_line/p_Char. 1: got one; 0: the patch for
    // this file is over.
    int another_hunk(Diff difftype, bool rev) {
        long context = 0;
        p_line.clear();
        p_Char.clear();
        p_end = -1;
        p_c_function.clear();
        has_c_function = false;
        p_max = hunkmax;
        if (difftype == CONTEXT_DIFF || difftype == NEW_CONTEXT_DIFF) {
            size_t line_beginning = pfp;
            long repl_beginning = 0, fillcnt = 0, fillsrc = 0, filldst = 0;
            bool ptrn_spaces_eaten = false, some_context = false, repl_could_be_missing = true;
            bool ptrn_missing = false, repl_missing = false;
            size_t repl_backtrack_position = 0;
            long repl_patch_line = 0, repl_context = 0;
            long ptrn_prefix_context = -1, ptrn_suffix_context = -1, repl_prefix_context = -1;
            long ptrn_copiable = 0, repl_copiable = 0;
            size_t chars_read = get_line();
            if (chars_read <= 8 || strncmp(buf.c_str(), "********", 8) != 0) {
                next_intuit_at(line_beginning, p_input_line);
                return 0;
            }
            {
                const char* s = buf.c_str();
                while (*s == '*') s++;
                if (*s == ' ') {
                    const char* e = strchr(s, '\n');
                    p_c_function.assign(s, e ? (size_t)(e - s) : strlen(s));
                    has_c_function = true;
                }
            }
            p_hunk_beg = p_input_line + 1;
            while (p_end < p_max) {
                chars_read = get_line();
                if (!chars_read) {
                    if (repl_beginning && repl_could_be_missing) { repl_missing = true; goto hunk_done; }
                    if (p_max - p_end < 4) {
                        buf = "  \n";   // assume blank lines got chopped
                        chars_read = 3;
                    } else fatal("unexpected end of file in patch");
                }
                p_end++;
                if (p_end == hunkmax)
                    fatal("unterminated hunk starting at line " + num(p_hunk_beg) + "; giving up at line " + num(p_input_line) + ": " + buf);
                ensure(p_end);
                p_Char[p_end] = buf[0];
                p_line[p_end].clear();
                switch (buf[0]) {
                    case '*': {
                        if (!strncmp(buf.c_str(), "********", 8)) {
                            if (repl_beginning && repl_could_be_missing) { repl_missing = true; goto hunk_done; }
                            fatal("unexpected end of hunk at line " + num(p_input_line));
                        }
                        if (p_end != 0) {
                            if (repl_beginning && repl_could_be_missing) { repl_missing = true; goto hunk_done; }
                            fatal("unexpected '***' at line " + num(p_input_line) + ": " + buf);
                        }
                        context = 0;
                        p_line[p_end] = buf;
                        const char* s = buf.c_str();
                        while (*s && !is_digit(*s)) s++;
                        if (!strncmp(s, "0,0", 3)) s += 2;
                        s = scan_linenum(s, p_first);
                        if (*s == ',') {
                            while (*s && !is_digit(*s)) s++;
                            scan_linenum(s, p_ptrn_lines);
                            p_ptrn_lines += 1 - p_first;
                            if (p_ptrn_lines < 0) malformed();
                        } else if (p_first) p_ptrn_lines = 1;
                        else {
                            p_ptrn_lines = 0;
                            p_first = 1;
                        }
                        p_max = p_ptrn_lines + 6;
                        while (p_max + 1 >= hunkmax) hunkmax *= 2;
                        p_max = hunkmax;
                        break;
                    }
                    case '-':
                        if (buf[1] != '-') goto change_line;
                        {
                            if (ptrn_prefix_context == -1) ptrn_prefix_context = context;
                            ptrn_suffix_context = context;
                            if (repl_beginning || p_end != p_ptrn_lines + 1 + (pch_char(p_end - 1) == '\n')) {
                                if (p_end == 1) {
                                    // The old lines were left out: fill them in from the new context lines.
                                    ptrn_missing = true;
                                    p_end = p_ptrn_lines + 1;
                                    ensure(p_end);
                                    ptrn_prefix_context = ptrn_suffix_context = -1;
                                    fillsrc = p_end + 1;
                                    filldst = 1;
                                    fillcnt = p_ptrn_lines;
                                } else if (!repl_beginning) {
                                    fatal(std::string(p_end <= p_ptrn_lines ? "Premature" : "Overdue") + " '---' at line " +
                                          num(p_input_line) + "; check line numbers at line " + num(p_hunk_beg));
                                } else if (!repl_could_be_missing) {
                                    fatal("duplicate '---' at line " + num(p_input_line) + "; check line numbers at line " +
                                          num(p_hunk_beg + repl_beginning));
                                } else {
                                    repl_missing = true;
                                    goto hunk_done;
                                }
                            }
                            repl_beginning = p_end;
                            repl_backtrack_position = pfp;
                            repl_patch_line = p_input_line;
                            repl_context = context;
                            p_line[p_end] = buf;
                            p_Char[p_end] = '=';
                            const char* s = buf.c_str();
                            while (*s && !is_digit(*s)) s++;
                            s = scan_linenum(s, p_newfirst);
                            if (*s == ',') {
                                do {
                                    if (!*++s) malformed();
                                } while (!is_digit(*s));
                                scan_linenum(s, p_repl_lines);
                                p_repl_lines += 1 - p_newfirst;
                                if (p_repl_lines < 0) malformed();
                            } else if (p_newfirst) p_repl_lines = 1;
                            else {
                                p_repl_lines = 0;
                                p_newfirst = 1;
                            }
                            p_max = p_repl_lines + p_end;
                            while (p_max + 1 >= hunkmax) hunkmax *= 2;
                            if (p_repl_lines != ptrn_copiable && (p_prefix_context != 0 || context != 0 || p_repl_lines != 1))
                                repl_could_be_missing = false;
                            context = 0;
                        }
                        break;
                    case '+': case '!':
                        repl_could_be_missing = false;
                    change_line: {
                        size_t off = 1;
                        chars_read--;
                        if (buf[1] == '\n' && canonicalize_ws) {
                            buf = buf.substr(0, 1) + " \n";
                            chars_read = 2;
                        }
                        if (buf[off] == ' ' || buf[off] == '\t') {
                            off++;
                            chars_read--;
                        } else if (repl_beginning && repl_could_be_missing) {
                            repl_missing = true;
                            goto hunk_done;
                        }
                        if (!repl_beginning) {
                            if (ptrn_prefix_context == -1) ptrn_prefix_context = context;
                        } else if (repl_prefix_context == -1) repl_prefix_context = context;
                        chars_read -= (1 < chars_read && p_end == (repl_beginning ? p_max : p_ptrn_lines) && incomplete_line());
                        p_line[p_end] = buf.substr(off, chars_read);
                        context = 0;
                        break;
                    }
                    case '\t': case '\n': {   // assume the spaces got eaten
                        if (buf[0] == '\t') chars_read--;
                        if (repl_beginning && repl_could_be_missing && (!ptrn_spaces_eaten || difftype == NEW_CONTEXT_DIFF)) {
                            repl_missing = true;
                            goto hunk_done;
                        }
                        chars_read -= (1 < chars_read && p_end == (repl_beginning ? p_max : p_ptrn_lines) && incomplete_line());
                        p_line[p_end] = buf.substr(0, chars_read);
                        if (p_end != p_ptrn_lines + 1) {
                            ptrn_spaces_eaten |= repl_beginning != 0;
                            some_context = true;
                            context++;
                            if (repl_beginning) repl_copiable++;
                            else ptrn_copiable++;
                            p_Char[p_end] = ' ';
                        }
                        break;
                    }
                    case ' ': {
                        size_t off = 1;
                        chars_read--;
                        if (buf[1] == '\n' && canonicalize_ws) chars_read = 1;
                        if (buf[off] == ' ' || buf[off] == '\t') {
                            off++;
                            chars_read--;
                        } else if (repl_beginning && repl_could_be_missing) {
                            repl_missing = true;
                            goto hunk_done;
                        }
                        some_context = true;
                        context++;
                        if (repl_beginning) repl_copiable++;
                        else ptrn_copiable++;
                        chars_read -= (1 < chars_read && p_end == (repl_beginning ? p_max : p_ptrn_lines) && incomplete_line());
                        p_line[p_end] = buf.substr(off, chars_read);
                        break;
                    }
                    default:
                        if (repl_beginning && repl_could_be_missing) {
                            repl_missing = true;
                            goto hunk_done;
                        }
                        malformed();
                }
            }
        hunk_done:
            if (p_end >= 0 && !repl_beginning) fatal("no '---' found in patch at line " + num(p_hunk_beg));
            if (repl_missing) {
                // Back to just after "---": the new context lines were left out.
                p_input_line = repl_patch_line;
                context = repl_context;
                pfp = repl_backtrack_position;
                fillsrc = 1;
                filldst = repl_beginning + 1;
                fillcnt = p_repl_lines;
                p_end = p_max;
                ensure(p_end);
            } else if (!ptrn_missing && ptrn_copiable != repl_copiable) {
                fatal("context mangled in hunk at line " + num(p_hunk_beg));
            } else if (!some_context && fillcnt == 1) {
                // A null first hunk with no context where one line was expected.
                while (filldst < p_end) {
                    p_line[filldst] = p_line[filldst + 1];
                    p_Char[filldst] = p_Char[filldst + 1];
                    filldst++;
                }
                p_end--;
                p_first++;
                fillcnt = 0;
                p_ptrn_lines = 0;
            }
            p_prefix_context = (repl_prefix_context == -1 || (ptrn_prefix_context != -1 && ptrn_prefix_context < repl_prefix_context))
                                   ? ptrn_prefix_context : repl_prefix_context;
            p_suffix_context = (ptrn_suffix_context != -1 && ptrn_suffix_context < context) ? ptrn_suffix_context : context;
            if (p_prefix_context == -1 || p_suffix_context == -1)
                fatal("replacement text or line numbers mangled in hunk at line " + num(p_hunk_beg));
            if (difftype == CONTEXT_DIFF && (fillcnt || (p_first > 1 && p_prefix_context + p_suffix_context < ptrn_copiable))) {
                if (verbosity == VERBOSE)
                    say("(Fascinating -- this is really a new-style context diff but without\n"
                        "the telltale extra asterisks on the *** line that usually indicate\n"
                        "the new style...)\n");
                diff_type = difftype = NEW_CONTEXT_DIFF;
            }
            if (fillcnt) {
                while (fillcnt-- > 0) {
                    while (fillsrc <= p_end && fillsrc != repl_beginning && p_Char[fillsrc] != ' ') fillsrc++;
                    if (p_end < fillsrc || fillsrc == repl_beginning)
                        fatal("replacement text or line numbers mangled in hunk at line " + num(p_hunk_beg));
                    p_line[filldst] = p_line[fillsrc];
                    p_Char[filldst] = p_Char[fillsrc];
                    fillsrc++;
                    filldst++;
                }
                while (fillsrc <= p_end && fillsrc != repl_beginning) {
                    if (p_Char[fillsrc] == ' ')
                        fatal("replacement text or line numbers mangled in hunk at line " + num(p_hunk_beg));
                    fillsrc++;
                }
            }
        } else if (difftype == UNI_DIFF) {
            size_t line_beginning = pfp;
            size_t chars_read = get_line();
            if (chars_read <= 4 || strncmp(buf.c_str(), "@@ -", 4) != 0) {
                next_intuit_at(line_beginning, p_input_line);
                return 0;
            }
            const char* s = scan_linenum(buf.c_str() + 4, p_first);
            if (*s == ',') s = scan_linenum(s + 1, p_ptrn_lines);
            else p_ptrn_lines = 1;
            if (*s == ' ') s++;
            if (*s != '+') malformed();
            s = scan_linenum(s + 1, p_newfirst);
            if (*s == ',') s = scan_linenum(s + 1, p_repl_lines);
            else p_repl_lines = 1;
            if (*s == ' ') s++;
            if (*s++ != '@') malformed();
            if (*s++ == '@' && *s == ' ') {
                const char* e = strchr(s, '\n');
                p_c_function.assign(s, e ? (size_t)(e - s) : strlen(s));
                has_c_function = true;
            }
            if (!p_ptrn_lines) p_first++;   // append rather than insert
            if (!p_repl_lines) p_newfirst++;
            p_max = p_ptrn_lines + p_repl_lines + 1;
            while (p_max + 1 >= hunkmax) hunkmax *= 2;
            long fillsrc = 1, filldst = 1 + p_ptrn_lines;
            p_end = filldst + p_repl_lines;
            ensure(p_end);
            p_line[0] = "*** " + num(p_first) + "," + num(p_first + p_ptrn_lines - 1) + " ****\n";
            p_Char[0] = '*';
            p_line[filldst] = "--- " + num(p_newfirst) + "," + num(p_newfirst + p_repl_lines - 1) + " ----\n";
            p_Char[filldst++] = '=';
            p_prefix_context = -1;
            p_hunk_beg = p_input_line + 1;
            char ch = 0;
            while (fillsrc <= p_ptrn_lines || filldst <= p_end) {
                chars_read = get_line();
                if (!chars_read) {
                    if (p_max - filldst < 3) {
                        buf = " \n";   // assume blank lines got chopped
                        chars_read = 2;
                    } else fatal("unexpected end of file in patch");
                }
                std::string line;
                if (buf[0] == '\t' || buf[0] == '\n') {
                    ch = ' ';   // assume the space got eaten
                    line = buf.substr(0, chars_read);
                } else {
                    ch = buf[0];
                    line = buf.substr(1, --chars_read);
                }
                switch (ch) {
                    case '-':
                        if (fillsrc > p_ptrn_lines) malformed();
                        chars_read -= fillsrc == p_ptrn_lines && incomplete_line();
                        p_Char[fillsrc] = ch;
                        p_line[fillsrc++] = line.substr(0, chars_read);
                        break;
                    case '=':
                        ch = ' ';
                        [[fallthrough]];
                    case ' ':
                        if (fillsrc > p_ptrn_lines) malformed();
                        context++;
                        chars_read -= fillsrc == p_ptrn_lines && incomplete_line();
                        p_Char[fillsrc] = ch;
                        p_line[fillsrc++] = line.substr(0, chars_read);
                        line = line.substr(0, chars_read);
                        [[fallthrough]];
                    case '+':
                        if (filldst > p_end) malformed();
                        chars_read -= filldst == p_end && incomplete_line();
                        p_Char[filldst] = ch;
                        p_line[filldst++] = line.substr(0, chars_read);
                        break;
                    default:
                        p_end = filldst;
                        malformed();
                }
                if (ch != ' ') {
                    if (p_prefix_context == -1) p_prefix_context = context;
                    context = 0;
                }
            }
            if (p_prefix_context == -1) malformed();
            p_suffix_context = context;
        } else {   // a normal diff: fake it up
            size_t line_beginning = pfp;
            p_prefix_context = p_suffix_context = 0;
            size_t chars_read = get_line();
            if (!chars_read || !is_digit(buf[0])) {
                next_intuit_at(line_beginning, p_input_line);
                return 0;
            }
            const char* s = scan_linenum(buf.c_str(), p_first);
            if (*s == ',') {
                s = scan_linenum(s + 1, p_ptrn_lines);
                p_ptrn_lines += 1 - p_first;
            } else p_ptrn_lines = *s != 'a';
            char hunk_type = *s;
            if (hunk_type == 'a') p_first++;
            long mn, mx;
            s = scan_linenum(s + 1, mn);
            if (*s == ',') scan_linenum(s + 1, mx);
            else mx = mn;
            if (mn > mx) malformed();
            if (hunk_type == 'd') mn++;
            p_newfirst = mn;
            p_repl_lines = mx - mn + 1;
            p_end = p_ptrn_lines + p_repl_lines + 1;
            while (p_end + 1 >= hunkmax) hunkmax *= 2;
            ensure(p_end);
            p_line[0] = "*** " + num(p_first) + "," + num(p_first + p_ptrn_lines - 1) + "\n";
            p_Char[0] = '*';
            long i = 1;
            for (; i <= p_ptrn_lines; i++) {
                chars_read = get_line();
                if (!chars_read) fatal("unexpected end of file in patch at line " + num(p_input_line));
                if (buf[0] != '<' || (buf[1] != ' ' && buf[1] != '\t'))
                    fatal("'<' followed by space or tab expected at line " + num(p_input_line) + " of patch");
                chars_read -= 2 + (i == p_ptrn_lines && incomplete_line());
                p_line[i] = buf.substr(2, chars_read);
                p_Char[i] = '-';
            }
            if (hunk_type == 'c') {
                chars_read = get_line();
                if (!chars_read) fatal("unexpected end of file in patch at line " + num(p_input_line));
                if (buf[0] != '-') fatal("'---' expected at line " + num(p_input_line) + " of patch");
            }
            p_line[i] = "--- " + num(mn) + "," + num(mx) + "\n";
            p_Char[i] = '=';
            for (i++; i <= p_end; i++) {
                chars_read = get_line();
                if (!chars_read) fatal("unexpected end of file in patch at line " + num(p_input_line));
                if (buf[0] != '>' || (buf[1] != ' ' && buf[1] != '\t'))
                    fatal("'>' followed by space or tab expected at line " + num(p_input_line) + " of patch");
                chars_read -= 2 + (i == p_end && incomplete_line());
                p_line[i] = buf.substr(2, chars_read);
                p_Char[i] = '+';
            }
        }
        if (rev) pch_swap();
        ensure(p_end);
        p_Char[p_end + 1] = '^';
        return 1;
    }

    // The old and new halves of the hunk trade places.
    void pch_swap() {
        std::swap(p_first, p_newfirst);
        std::vector<std::string> tl = p_line;
        std::vector<char> tc = p_Char;
        long i = p_ptrn_lines + 1;
        bool blankline = false;
        if (tc[i] == '\n') {   // a blank line where the --- line goes
            blankline = true;
            i++;
        }
        long n = 0;
        for (; i <= p_end; i++, n++) {
            p_line[n] = tl[i];
            p_Char[n] = tc[i] == '+' ? '-' : tc[i];
        }
        if (blankline) {
            i = p_ptrn_lines + 1;
            p_line[n] = tl[i];
            p_Char[n] = tc[i];
            n++;
        }
        p_Char[0] = '*';
        for (char& ch : p_line[0]) if (ch == '-') ch = '*';
        tc[0] = '=';
        for (char& ch : tl[0]) if (ch == '*') ch = '-';
        for (i = 0; n <= p_end; i++, n++) {
            p_line[n] = tl[i];
            p_Char[n] = tc[i] == '-' ? '+' : tc[i];
        }
        std::swap(p_ptrn_lines, p_repl_lines);
        p_Char[p_end + 1] = '^';
    }

    void pch_normalize(Diff format) {
        long old = 1, nw = p_ptrn_lines + 1;
        while (pch_char(nw) == '=' || pch_char(nw) == '\n') nw++;
        if (format == UNI_DIFF) {
            for (; old <= p_ptrn_lines; old++) if (p_Char[old] == '!') p_Char[old] = '-';
            for (; nw <= p_end; nw++) if (p_Char[nw] == '!') p_Char[nw] = '+';
            return;
        }
        while (old <= p_ptrn_lines) {
            if (p_Char[old] == '-') {
                if (nw <= p_end && p_Char[nw] == '+') {
                    do { p_Char[old] = '!'; old++; } while (old <= p_ptrn_lines && p_Char[old] == '-');
                    do { p_Char[nw] = '!'; nw++; } while (nw <= p_end && p_Char[nw] == '+');
                } else {
                    do old++; while (old <= p_ptrn_lines && p_Char[old] == '-');
                }
            } else if (nw <= p_end && p_Char[nw] == '+') {
                do nw++; while (nw <= p_end && p_Char[nw] == '+');
            } else {
                old++;
                nw++;
            }
        }
    }

    // ── Applying hunks ──
    struct OutState {
        std::string text;
        bool after_newline = true, zero_output = true;
    } os;

    bool similar(const std::string& as, const std::string& bs) const {
        const char* a = as.data();
        const char* b = bs.data();
        size_t alen = as.size(), blen = bs.size();
        alen -= alen && a[alen - 1] == '\n';
        blen -= blen && b[blen - 1] == '\n';
        for (;;) {
            if (!blen || *b == ' ' || *b == '\t') {
                while (blen && (*b == ' ' || *b == '\t')) b++, blen--;
                if (alen) {
                    if (!(*a == ' ' || *a == '\t')) return false;
                    do a++, alen--;
                    while (alen && (*a == ' ' || *a == '\t'));
                }
                if (!alen || !blen) return alen == blen;
            } else if (!alen || *a++ != *b++) return false;
            else alen--, blen--;
        }
    }

    bool patch_match(long base_line, long offset, long prefix_fuzz, long suffix_fuzz) const {
        long pline = 1 + prefix_fuzz;
        long pat_lines = p_ptrn_lines - suffix_fuzz;
        for (long iline = base_line + offset + prefix_fuzz; pline <= pat_lines; pline++, iline++) {
            const std::string& p = ifetch(iline);
            if (canonicalize_ws) {
                if (!similar(p, p_line[pline])) return false;
            } else if (p != p_line[pline]) return false;
        }
        return true;
    }

    long locate_hunk(long fuzz) {
        long first_guess = p_first + in_offset;
        long pat_lines = p_ptrn_lines;
        long prefix_context = p_prefix_context, suffix_context = p_suffix_context;
        long context = std::max(prefix_context, suffix_context);
        long prefix_fuzz = fuzz + prefix_context - context;
        long suffix_fuzz = fuzz + suffix_context - context;
        long max_where = input_lines - (pat_lines - suffix_fuzz) + 1;
        long min_where = last_frozen_line + 1;
        long max_pos_offset = max_where - first_guess;
        long max_neg_offset = first_guess - min_where;
        long max_offset = std::max(max_pos_offset, max_neg_offset);
        if (!pat_lines) return first_guess;   // a null range always matches
        if (first_guess <= max_neg_offset) max_neg_offset = first_guess - 1;
        if (prefix_fuzz < 0 && p_first <= 1) {
            // It can only match the start of the file.
            if (suffix_fuzz < 0)   // ... or the whole file
                if (pat_lines != input_lines || prefix_context < last_frozen_line) return 0;
            long offset = 1 - first_guess;
            if (last_frozen_line <= prefix_context && offset <= max_pos_offset && patch_match(first_guess, offset, 0, suffix_fuzz)) {
                in_offset += offset;
                return first_guess + offset;
            }
            return 0;
        } else if (prefix_fuzz < 0) prefix_fuzz = 0;
        if (suffix_fuzz < 0) {
            // It can only match the end of the file.
            long offset = first_guess - (input_lines - pat_lines + 1);
            if (offset <= max_neg_offset && patch_match(first_guess, -offset, prefix_fuzz, 0)) {
                in_offset -= offset;
                return first_guess - offset;
            }
            return 0;
        }
        long min_offset = max_pos_offset < 0 ? first_guess - max_where : max_neg_offset < 0 ? first_guess - min_where : 0;
        for (long offset = min_offset; offset <= max_offset; offset++) {
            if (offset <= max_pos_offset && patch_match(first_guess, offset, prefix_fuzz, suffix_fuzz)) {
                in_offset += offset;
                return first_guess + offset;
            }
            if (offset <= max_neg_offset && patch_match(first_guess, -offset, prefix_fuzz, suffix_fuzz)) {
                in_offset -= offset;
                return first_guess - offset;
            }
        }
        return 0;
    }

    [[noreturn]] void mangled_patch(long old, long nw) {
        fatal("Out-of-sync patch, lines " + num(p_hunk_beg + old) + "," + num(p_hunk_beg + nw) +
              " -- mangled text or line numbers, maybe?");
    }

    bool write_line(long i) {
        const std::string& s = p_line[i];
        os.text += s;
        return !s.empty() && s.back() == '\n';
    }

    bool copy_till(long lastline) {
        long r = last_frozen_line;
        if (r > lastline) {
            say("misordered hunks! output would be garbled\n");
            return false;
        }
        while (r < lastline) {
            const std::string& s = ifetch(++r);
            if (!s.empty()) {
                if (!os.after_newline) os.text += '\n';
                os.text += s;
                os.after_newline = s.back() == '\n';
                os.zero_output = false;
            }
        }
        last_frozen_line = r;
        return true;
    }

    void put_define(const char* tmpl, bool skip_newline) {
        std::string t = tmpl + (skip_newline ? 1 : 0);
        size_t p = t.find("%s");
        if (p != std::string::npos) t.replace(p, 2, do_defines);
        os.text += t;
    }

    bool apply_hunk(long where) {
        static const char* if_defined = "\n#ifdef %s\n";
        static const char* not_defined = "\n#ifndef %s\n";
        static const char* else_defined = "\n#else\n";
        static const char* end_defined = "\n#endif\n";
        enum { OUTSIDE, IN_IFNDEF, IN_IFDEF, IN_ELSE } def_state = OUTSIDE;
        bool R = !do_defines.empty();
        long old = 1, lastline = p_ptrn_lines, nw = lastline + 1, pat_end = p_end;
        where--;
        while (pch_char(nw) == '=' || pch_char(nw) == '\n') nw++;
        while (old <= lastline) {
            if (pch_char(old) == '-') {
                if (!copy_till(where + old - 1)) return false;
                if (R) {
                    if (def_state == OUTSIDE) { put_define(not_defined, os.after_newline); def_state = IN_IFNDEF; }
                    else if (def_state == IN_IFDEF) { put_define(else_defined, os.after_newline); def_state = IN_ELSE; }
                    os.after_newline = write_line(old);
                    os.zero_output = false;
                }
                last_frozen_line++;
                old++;
            } else if (nw > pat_end) {
                break;
            } else if (pch_char(nw) == '+') {
                if (!copy_till(where + old - 1)) return false;
                if (R) {
                    if (def_state == IN_IFNDEF) { put_define(else_defined, os.after_newline); def_state = IN_ELSE; }
                    else if (def_state == OUTSIDE) { put_define(if_defined, os.after_newline); def_state = IN_IFDEF; }
                }
                os.after_newline = write_line(nw);
                os.zero_output = false;
                nw++;
            } else if (pch_char(nw) != pch_char(old)) {
                mangled_patch(old, nw);
            } else if (pch_char(nw) == '!') {
                if (!copy_till(where + old - 1)) return false;
                if (R) { put_define(not_defined, true); def_state = IN_IFNDEF; }
                do {
                    if (R) os.after_newline = write_line(old);
                    last_frozen_line++;
                    old++;
                } while (pch_char(old) == '!');
                if (R) { put_define(else_defined, os.after_newline); def_state = IN_ELSE; }
                do {
                    os.after_newline = write_line(nw);
                    nw++;
                } while (pch_char(nw) == '!');
                os.zero_output = false;
            } else {
                old++;
                nw++;
                if (R && def_state != OUTSIDE) {
                    put_define(end_defined, os.after_newline);
                    os.after_newline = true;
                    def_state = OUTSIDE;
                }
            }
        }
        if (nw <= pat_end && pch_char(nw) == '+') {
            if (!copy_till(where + old - 1)) return false;
            if (R) {
                if (def_state == OUTSIDE) { put_define(if_defined, os.after_newline); def_state = IN_IFDEF; }
                else if (def_state == IN_IFNDEF) { put_define(else_defined, os.after_newline); def_state = IN_ELSE; }
                os.zero_output = false;
            }
            do {
                if (!os.after_newline) os.text += '\n';
                os.after_newline = write_line(nw);
                os.zero_output = false;
                nw++;
            } while (nw <= pat_end && pch_char(nw) == '+');
        }
        if (R && def_state != OUTSIDE) {
            put_define(end_defined, os.after_newline);
            os.after_newline = true;
        }
        out_offset += p_repl_lines - p_ptrn_lines;
        return true;
    }

    bool spew_output() {
        if (last_frozen_line < input_lines && !copy_till(input_lines)) return false;
        return true;
    }

    bool check_line_endings(long where) const {
        if (p_line.size() < 2 || p_line[1].empty()) return false;
        const std::string& p = p_line[1];
        bool patch_crlf = p.size() >= 2 && p[p.size() - 2] == '\r' && p.back() == '\n';
        if (!input_lines) return false;
        if (where > input_lines) where = input_lines;
        const std::string& l = ifetch(where);
        if (l.empty()) return false;
        bool input_crlf = l.size() >= 2 && l[l.size() - 2] == '\r' && l.back() == '\n';
        return patch_crlf != input_crlf;
    }

    // ── Rejects ──
    std::string rej;
    void print_header_line(const char* tag, bool which) {
        rej += std::string(tag) + " " + (p_name[which].empty() ? "/dev/null" : p_name[which]) + p_timestr[which] + "\n";
    }
    static std::string unidiff_range(long start, long count) {
        if (count == 0) return num(start - 1) + ",0";
        if (count == 1) return num(start);
        return num(start) + "," + num(count);
    }
    void abort_hunk_unified(bool header, bool rev) {
        long old = 1, lastline = p_ptrn_lines, nw = lastline + 1;
        if (header) {
            if (!p_name[INDEX].empty()) rej += "Index: " + p_name[INDEX] + "\n";
            print_header_line("---", rev);
            print_header_line("+++", !rev);
        }
        rej += "@@ -" + unidiff_range(p_first + out_offset, lastline) + " +" + unidiff_range(p_newfirst + out_offset, p_repl_lines) +
               " @@" + (has_c_function ? p_c_function : "") + "\n";
        while (pch_char(nw) == '=' || pch_char(nw) == '\n') nw++;
        if (diff_type != UNI_DIFF) pch_normalize(UNI_DIFF);
        for (;; old++, nw++) {
            for (; pch_char(old) == '-'; old++) rej += "-" + p_line[old];
            for (; pch_char(nw) == '+'; nw++) rej += "+" + p_line[nw];
            if (old > lastline) break;
            if (pch_char(nw) != pch_char(old)) mangled_patch(old, nw);
            rej += " " + p_line[old];
        }
        if (pch_char(nw) != '^') mangled_patch(old, nw);
    }
    void abort_hunk_context(bool header, bool rev) {
        long oldfirst = p_first + out_offset, newfirst = p_newfirst + out_offset;
        long oldlast = oldfirst + p_ptrn_lines - 1, newlast = newfirst + p_repl_lines - 1;
        const char* stars = diff_type >= NEW_CONTEXT_DIFF ? " ****" : "";
        const char* minuses = diff_type >= NEW_CONTEXT_DIFF ? " ----" : " -----";
        if (diff_type == UNI_DIFF) pch_normalize(NEW_CONTEXT_DIFF);
        if (header) {
            if (!p_name[INDEX].empty()) rej += "Index: " + p_name[INDEX] + "\n";
            print_header_line("***", rev);
            print_header_line("---", !rev);
        }
        rej += std::string("***************") + (has_c_function ? p_c_function : "") + "\n";
        for (long i = 0; i <= p_end; i++) {
            switch (pch_char(i)) {
                case '*':
                    if (oldlast < oldfirst) rej += std::string("*** 0") + stars + "\n";
                    else if (oldlast == oldfirst) rej += "*** " + num(oldfirst) + stars + "\n";
                    else rej += "*** " + num(oldfirst) + "," + num(oldlast) + stars + "\n";
                    break;
                case '=':
                    if (newlast < newfirst) rej += std::string("--- 0") + minuses + "\n";
                    else if (newlast == newfirst) rej += "--- " + num(newfirst) + minuses + "\n";
                    else rej += "--- " + num(newfirst) + "," + num(newlast) + minuses + "\n";
                    break;
                case ' ': case '-': case '+': case '!':
                    rej += std::string(1, pch_char(i)) + " " + p_line[i];
                    break;
                case '\n':
                    rej += p_line[i];
                    break;
                default:
                    fatal("fatal internal error in abort_hunk_context");
            }
        }
    }
    void abort_hunk(bool header, bool rev) {
        if (reject_format == UNI_DIFF || (reject_format == NO_DIFF && diff_type == UNI_DIFF)) abort_hunk_unified(header, rev);
        else abort_hunk_context(header, rev);
    }

    // ── Backups and output ──
    std::string backup_name(const std::string& to) {
        if (has_origprae || has_origbase || has_origsuff) {
            size_t slash = to.rfind('/');
            std::string dir = slash == std::string::npos ? "" : to.substr(0, slash + 1);
            std::string b = slash == std::string::npos ? to : to.substr(slash + 1);
            return origprae + dir + origbase + b + origsuff;
        }
        std::string vc = version_control;
        bool numbered = vc == "numbered" || vc == "t";
        if (vc.empty() || vc == "existing" || vc == "nil") {
            // Numbered when numbered backups are already there.
            std::vector<vfs::Entry> es;
            std::string vp = vpath(to);
            std::string bn = vfs::basename(vp) + ".~";
            if (vfs::list_dir(vfs::dirname(vp), es))
                for (auto& e : es)
                    if (starts_with(e.name, bn) && e.name.size() > bn.size() + 1 && e.name.back() == '~') numbered = true;
        }
        if (!numbered) return to + simple_backup_suffix;
        int highest = 0;
        std::vector<vfs::Entry> es;
        std::string vp = vpath(to);
        std::string bn = vfs::basename(vp) + ".~";
        if (vfs::list_dir(vfs::dirname(vp), es)) {
            for (auto& e : es) {
                if (!starts_with(e.name, bn) || e.name.back() != '~') continue;
                std::string mid = e.name.substr(bn.size(), e.name.size() - bn.size() - 1);
                if (!mid.empty() && mid.find_first_not_of("0123456789") == std::string::npos) highest = std::max(highest, atoi(mid.c_str()));
            }
        }
        return to + ".~" + num(highest + 1) + "~";
    }

    void create_backup(const std::string& to, bool leave_original) {
        St st = stat_file(to);
        if (st.exists && st.dir) fatal("File " + to + " is not a regular file -- refusing to create backup");
        if (st.exists && lookup_file_id(to) == CREATED) return;   // backed up already
        std::string bak = backup_name(to);
        if (!st.exists) {
            write_out(bak, "");
            return;
        }
        std::string data, e;
        if (!vfs::read_file(vpath(to), data, (size_t)-1, &e)) pfatal("Can't rename file " + quote(to) + " to " + quote(bak), e);
        write_out(bak, data);
        if (!leave_original) remove_out(to);
    }

    // The patched text goes to `to` (after its backup, when asked).
    void move_into(const std::string& data, const std::string& to, bool backup, int64_t mtime) {
        if (backup) create_backup(to, false);
        write_out(to, data);
        if (mtime != -1) vfs::set_mtime(vpath(to), mtime);
        insert_file_id(to, CREATED);
    }

    struct Queued {
        bool has_data;
        std::string data, to;
        bool backup;
        int64_t mtime;
    };
    std::vector<Queued> queued;          // git diffs change files after reading them all
    std::set<std::string> queued_targets;
    void output_files() {
        for (auto& q : queued) {
            if (q.has_data) move_into(q.data, q.to, q.backup, q.mtime);
            else if (q.backup) backup_copy(q.to);
        }
        queued.clear();
        queued_targets.clear();
    }

    struct ToDelete {
        std::string name;
        bool backup;
    };
    std::vector<ToDelete> to_delete;
    void delete_file_later(const std::string& name, bool backup) {
        to_delete.push_back({name, backup});
        insert_file_id(name, DELETE_LATER);
    }
    void removedirs(const std::string& name) {
        for (size_t i = name.size(); i-- > 1;) {
            if (name[i] != '/' || name[i - 1] == '/') continue;
            std::string d = name.substr(0, i);
            std::string vp = vpath(d);
            std::vector<vfs::Entry> es;
            if (!vfs::is_dir(vp) || !vfs::list_dir(vp, es) || !es.empty()) continue;
            c.before_write(vp);
            if (vfs::remove_tree(vp) && verbosity == VERBOSE) say("Removed empty directory " + quote(d) + "\n");
        }
    }
    void delete_files() {
        for (auto& d : to_delete) {
            if (lookup_file_id(d.name) != DELETE_LATER) continue;
            if (verbosity == VERBOSE) say("Removing file " + quote(d.name) + "\n");
            if (d.backup) create_backup(d.name, false);
            else remove_out(d.name);
            removedirs(d.name);
        }
        to_delete.clear();
    }

    // Hands the patched text to its file (or the git queue).
    void output_file(const std::string* data, const std::string& to, bool backup, int64_t mtime = -1) {
        if (!data) {
            delete_file_later(to, backup);
        } else if (p_git_diff && p_says_nonexistent[reverse] != 2) {
            queued.push_back({true, *data, to, backup, mtime});
        } else {
            move_into(*data, to, backup, mtime);
        }
    }
    // Nothing changed: only the backup, a copy of the file as it is. (GNU
    // patch then tries the copy even when the file isn't there.)
    void backup_copy(const std::string& name) {
        St st = stat_file(name);
        std::string bak = backup_name(name), data, e;
        if (!st.exists || st.dir) {
            write_out(bak, "");   // made before the copy fails
            pfatal("Can't reopen file " + quote(name), st.dir ? "Is a directory" : "No such file or directory");
        }
        if (!vfs::read_file(vpath(name), data, (size_t)-1, &e)) pfatal("Can't reopen file " + quote(name), e);
        write_out(bak, data);
    }
    void output_backup_only(const std::string& name, bool backup) {
        if (p_git_diff && p_says_nonexistent[reverse] != 2) queued.push_back({false, "", name, backup, -1});
        else if (backup) backup_copy(name);
    }

    // ── Reading the file to patch ──
    bool get_input_file(const std::string& filename, int file_type) {
        if (inerrno == -1) {
            instat = stat_file(filename);
            inerrno = instat.exists ? 0 : ENOENT;
        }
        if (inerrno) {
            instat = St();
        } else if (!((file_type == kReg || file_type == kLnk) && (instat.dir ? kDir : kReg) == file_type)) {
            say("File " + quote(filename) + " is not a " + (file_type == kLnk ? "symbolic link" : "regular file") + " -- refusing to patch\n");
            return false;
        }
        return true;
    }

    void scan_input(const std::string& filename) {
        i_lines.assign(1, std::string());
        input_lines = 0;
        std::string data;
        if (!inerrno) {
            std::string e;
            if (!vfs::read_file(vpath(filename), data, (size_t)-1, &e)) pfatal("can't open file " + quote(filename), e);
        }
        size_t s = 0;
        while (s < data.size()) {
            size_t e = data.find('\n', s);
            if (e == std::string::npos) e = data.size() - 1;
            i_lines.push_back(data.substr(s, e - s + 1));
            s = e + 1;
        }
        input_lines = (long)i_lines.size() - 1;
        if (!revision.empty()) {
            bool found = false;
            size_t rl = revision.size();
            if (rl <= data.size()) {
                size_t limit = data.size() - rl;
                for (size_t k = 0; k <= limit; k++) {
                    if (data.compare(k, rl, revision) != 0) continue;
                    if ((k == 0 || is_space(data[k - 1])) && (k + 1 == limit || k + rl >= data.size() || is_space(data[k + rl]))) {
                        found = true;
                        break;
                    }
                }
            }
            std::string rev = quote(revision);
            if (found) {
                if (verbosity == VERBOSE) say("Good.  This file appears to be the " + rev + " version.\n");
            } else if (force) {
                if (verbosity != SILENT) say("Warning: this file doesn't appear to be the " + rev + " version -- patching anyway.\n");
            } else if (batch) {
                fatal("This file doesn't appear to be the " + rev + " version -- aborting.");
            } else {
                ask("This file doesn't appear to be the " + rev + " version -- patch anyway? [n] ");
                fatal("aborted");
            }
        }
    }

    // An ed script, run by a small ed of our own (a, i, c, d and s/.//).
    std::string ed_result;
    void do_ed_script(bool apply) {
        std::vector<std::string> cmds;
        for (;;) {
            size_t begin = pfp;
            size_t n = get_line();
            if (!n) {
                next_intuit_at(begin, p_input_line);
                break;
            }
            char letter = get_ed_command_letter(buf.c_str());
            if (!letter) {
                next_intuit_at(begin, p_input_line);
                break;
            }
            cmds.push_back(buf);
            if (letter != 'd' && letter != 's') {
                pass_comments = true;
                while (get_line() != 0) {
                    cmds.push_back(buf);
                    if (buf == ".\n") break;
                }
                pass_comments = false;
            }
        }
        if (!apply) return;
        std::vector<std::string> lines(i_lines.begin() + 1, i_lines.end());
        if (verbosity == VERBOSE) {
            size_t total = 0;
            for (auto& l : lines) total += l.size();
            say(num((long)total) + "\n");
        }
        long cur = (long)lines.size();
        size_t k = 0;
        auto failed = [&]() { fatal("ed FAILED"); };
        while (k < cmds.size()) {
            const char* p = cmds[k++].c_str();
            long a1 = cur, a2 = cur;
            bool has_addr = false;
            if (is_digit(*p)) {
                a1 = strtol(p, (char**)&p, 10);
                a2 = a1;
                has_addr = true;
                if (*p == ',') {
                    p++;
                    a2 = strtol(p, (char**)&p, 10);
                }
            }
            (void)has_addr;
            char letter = *p;
            std::vector<std::string> text;
            if (letter == 'a' || letter == 'i' || letter == 'c') {
                while (k < cmds.size() && cmds[k] != ".\n") text.push_back(cmds[k++]);
                if (k < cmds.size()) k++;
            }
            long size = (long)lines.size();
            switch (letter) {
                case 'a':
                    if (a1 < 0 || a1 > size) failed();
                    lines.insert(lines.begin() + a1, text.begin(), text.end());
                    cur = a1 + (long)text.size();
                    break;
                case 'i':
                    if (a1 < 0 || a1 > size) failed();
                    if (a1 == 0) a1 = 1;
                    lines.insert(lines.begin() + (a1 - 1), text.begin(), text.end());
                    cur = text.empty() ? a1 : a1 - 1 + (long)text.size();
                    break;
                case 'c':
                case 'd':
                    if (a1 < 1 || a2 < a1 || a2 > size) failed();
                    lines.erase(lines.begin() + (a1 - 1), lines.begin() + a2);
                    if (letter == 'c') {
                        lines.insert(lines.begin() + (a1 - 1), text.begin(), text.end());
                        cur = text.empty() ? a1 - 1 : a1 - 1 + (long)text.size();
                    } else cur = a1 <= (long)lines.size() ? a1 : (long)lines.size();
                    break;
                case 's':
                    if (cur < 1 || cur > size || lines[cur - 1].empty() || lines[cur - 1][0] == '\n') failed();
                    lines[cur - 1].erase(0, 1);
                    break;
                default:
                    failed();
            }
        }
        ed_result.clear();
        for (auto& l : lines) ed_result += l;
        if (verbosity == VERBOSE) say(num((long)ed_result.size()) + "\n");
    }

    void reinitialize_almost_everything() {
        input_lines = 0;
        last_frozen_line = 0;
        if (!explicit_inname) inname.clear();
        in_offset = 0;
        out_offset = 0;
        diff_type = NO_DIFF;
        revision.clear();
        reverse = reverse_flag_specified;
        skip_rest_of_patch = false;
    }

    int run(Diff forced) {
        bool somefailed = false;
        bool written_to_rejname = false;
        bool have_git_diff = false;
        bool apply_empty_patch = false;
        int file_type = kReg;
        reverse = reverse_flag_specified;
        diff_type = forced;
        if (outfile == "-") msgs_to_err = true;
        if (!inname.empty() && !outfile.empty()) {
            // An empty patch copies the file to the output.
            apply_empty_patch = true;
            file_type = kReg;
            inerrno = -1;
        }
        for (;;) {
            if (!(there_is_another_patch(!(!inname.empty() || posixly_correct), file_type) || apply_empty_patch)) break;
            int hunk = 0, failed = 0;
            bool mismatch = false;
            std::string outname;
            bool skip_reject_file = false;
            if (skip_rest_of_patch) somefailed = true;
            if (have_git_diff != p_git_diff) {
                if (have_git_diff) {
                    output_files();
                    inerrno = -1;
                }
                have_git_diff = !have_git_diff;
            }
            rej.clear();
            if (!skip_rest_of_patch && !file_type) {
                char b[160];
                snprintf(b, sizeof b, "File %s: can't change file type from 0%o to 0%o.\n", quote(inname).c_str(),
                         (unsigned)(p_mode[reverse] & kFmt), (unsigned)(p_mode[!reverse] & kFmt));
                say(b);
                skip_rest_of_patch = true;
                somefailed = true;
            }
            if (!skip_rest_of_patch) {
                if (!outfile.empty()) outname = outfile;
                else if (pch_copy() || pch_rename()) outname = p_name[!reverse];
                else outname = inname;
            }
            if (p_git_diff && !skip_rest_of_patch) {
                // A file a git diff changes twice: what came before goes out first.
                bool out_exists;
                if (inname == outname) {
                    if (inerrno == -1) {
                        instat = stat_file(inname);
                        inerrno = instat.exists ? 0 : ENOENT;
                    }
                    out_exists = !inerrno;
                } else out_exists = stat_file(outname).exists;
                if (out_exists) {
                    if (queued_targets.count(vpath(outname))) {
                        output_files();
                        inerrno = -1;
                    }
                    queued_targets.insert(vpath(outname));
                }
            }
            if (!skip_rest_of_patch && !get_input_file(inname, file_type)) {
                skip_rest_of_patch = true;
                somefailed = true;
            }
            if (read_only != 0 && !inerrno && !inname.empty() && !skip_rest_of_patch) {
                std::string why;
                if (!vfs::writable(vpath(inname), &why)) {
                    if (read_only == 1) say("File " + quote(inname) + " is read-only; trying to patch anyway\n");
                    else {
                        say("File " + quote(inname) + " is read-only; refusing to patch\n");
                        skip_rest_of_patch = true;
                        somefailed = true;
                    }
                }
            }
            if (diff_type == ED_DIFF) {
                os.zero_output = false;
                somefailed |= skip_rest_of_patch;
                bool apply = !dry_run && !skip_rest_of_patch;
                if (apply) {
                    if (inerrno) fatal("can't open file " + quote(inname));
                    scan_input(inname);
                }
                do_ed_script(apply);
                if (apply) {
                    if (!outfile.empty()) os.text += ed_result;
                    else {
                        os.text = ed_result;
                        os.zero_output = ed_result.empty();
                    }
                }
            } else {
                bool apply_anyway = false;
                if (!skip_rest_of_patch && diff_type == GIT_BINARY_DIFF) {
                    say("File " + quote(outname) + ": git binary diffs are not supported.\n");
                    skip_rest_of_patch = true;
                    somefailed = true;
                }
                if (!skip_rest_of_patch && outfile.empty()) os = OutState();
                if (!skip_rest_of_patch) {
                    scan_input(inname);
                    if (verbosity != SILENT) {
                        bool renamed = inname != outname;
                        bool skip_rename = !renamed && pch_rename();
                        say(std::string(dry_run ? "checking" : "patching") + " " + (file_type == kLnk ? "symbolic link" : "file") + " " +
                            quote(outname) + (renamed || skip_rename ? " " : "\n"));
                        if (renamed || skip_rename)
                            say(std::string("(") + (skip_rename ? "already " : "") + (pch_copy() ? "copied" : pch_rename() ? "renamed" : "read") +
                                " from " + (!skip_rename ? inname : p_name[inname == p_name[OLD] ? NEW : OLD]) + ")\n");
                        if (verbosity == VERBOSE) say("Using Plan A...\n");
                    }
                }
                while (another_hunk(diff_type, reverse) > 0) {
                    long where = 0, fuzz = 0;
                    long context = std::max(p_prefix_context, p_suffix_context);
                    long mymaxfuzz = std::min(maxfuzz, context);
                    hunk++;
                    if (!skip_rest_of_patch) {
                        do {
                            where = locate_hunk(fuzz);
                            if (!where || fuzz || in_offset) mismatch = true;
                            if (hunk == 1 && !where && !(force || apply_anyway) && reverse == reverse_flag_specified) {
                                // Perhaps it is reversed?
                                pch_swap();
                                where = locate_hunk(fuzz);
                                if (where && ok_to_reverse(std::string(reverse ? "Unreversed" : "Reversed (or previously applied)") + " patch detected!")) {
                                    reverse = !reverse;
                                } else {
                                    pch_swap();
                                    if (where) {
                                        apply_anyway = true;
                                        fuzz--;   // undo the ++fuzz below
                                        where = 0;
                                    }
                                }
                            }
                        } while (!skip_rest_of_patch && !where && ++fuzz <= mymaxfuzz);
                    }
                    long newwhere = (where ? where : p_first) + out_offset;
                    if (skip_rest_of_patch || (where == 1 && p_says_nonexistent[reverse] == 2 && instat.size) || !where || !apply_hunk(where)) {
                        if (!skip_reject_file) abort_hunk(!failed, reverse);
                        failed++;
                        if (verbosity == VERBOSE || (!skip_rest_of_patch && verbosity != SILENT))
                            say("Hunk #" + num(hunk) + " " + (skip_rest_of_patch ? "ignored" : "FAILED") + " at " + num(newwhere) +
                                (!skip_rest_of_patch && check_line_endings(newwhere) ? " (different line endings)" : "") + ".\n");
                    } else if (verbosity == VERBOSE || (verbosity != SILENT && (fuzz || in_offset))) {
                        std::string m = "Hunk #" + num(hunk) + " succeeded at " + num(newwhere);
                        if (fuzz) m += " with fuzz " + num(fuzz);
                        if (in_offset) m += " (offset " + num(in_offset) + " line" + (in_offset == 1 ? "" : "s") + ")";
                        say(m + ".\n");
                    }
                }
                if (!skip_rest_of_patch && !spew_output()) {
                    say("Skipping patch.\n");
                    skip_rest_of_patch = true;
                }
            }

            // Where the patched text goes.
            if (!skip_rest_of_patch && outfile.empty()) {
                bool backup = make_backups || (backup_if_mismatch && (mismatch || failed));
                if (os.zero_output && (remove_empty_files || (p_says_nonexistent[!reverse] == 2 && !posixly_correct) || file_type == kLnk)) {
                    if (!dry_run) output_file(nullptr, outname, backup);
                } else {
                    if (!os.zero_output && p_says_nonexistent[!reverse] == 2 && (remove_empty_files || !posixly_correct)) {
                        mismatch = true;
                        somefailed = true;
                        if (verbosity != SILENT) say("Not deleting file " + quote(outname) + " as content differs from patch\n");
                    }
                    if (!dry_run) {
                        bool set_mode = p_mode[!reverse] && p_mode[reverse] != p_mode[!reverse];
                        if (failed < hunk || diff_type == ED_DIFF || set_mode || pch_copy() || pch_rename()) {
                            int64_t new_time = p_timestamp[!reverse], mtime = -1;
                            if ((set_time || set_utc) && new_time != -1) {
                                int64_t old_time = p_timestamp[reverse];
                                if (!force && !inerrno && p_says_nonexistent[reverse] != 2 && old_time != -1 && old_time != instat.mtime)
                                    say("Not setting time of file " + quote(outname) + " (time mismatch)\n");
                                else if (!force && (mismatch || failed))
                                    say("Not setting time of file " + quote(outname) + " (contents mismatch)\n");
                                else mtime = new_time;
                            }
                            output_file(&os.text, outname, backup, mtime);
                            if (pch_rename()) output_file(nullptr, inname, backup);
                        } else output_backup_only(outname, backup);
                    }
                }
            }
            if (diff_type != ED_DIFF && failed && !skip_reject_file) {
                somefailed = true;
                std::string m = num(failed) + " out of " + num(hunk) + " hunk" + (hunk == 1 ? "" : "s") + " " +
                                (skip_rest_of_patch ? "ignored" : "FAILED");
                if (!outname.empty() && (rejname.empty() || rejname != "-")) {
                    std::string r = rejname.empty() ? outname + ".rej" : rejname;
                    if (!dry_run) {
                        say(m + " -- saving rejects to file " + quote(r) + "\n");
                        if (!rejname.empty()) {
                            write_out(r, rej, written_to_rejname);
                            written_to_rejname = true;
                        } else {
                            bool append = stat_file(r).exists && lookup_file_id(r) == CREATED;
                            write_out(r, rej, append);
                            insert_file_id(r, CREATED);
                        }
                    } else say(m + "\n");
                } else say(m + "\n");
            }
            reinitialize_almost_everything();
            apply_empty_patch = false;
        }
        finish_outfile();
        output_files();
        delete_files();
        flush_pending();
        return somefailed ? 1 : 0;
    }

    void finish_outfile() {
        if (outfile.empty()) return;
        if (outfile == "-") c.out += os.text;
        else write_out(outfile, os.text);
    }
};

// GNU getopt_long's long options of patch: name, takes a value, short name.
struct LongOpt {
    const char* name;
    bool arg;
    int key;
};
const LongOpt kLongOpts[] = {
    {"backup", false, 'b'}, {"prefix", true, 'B'}, {"context", false, 'c'}, {"directory", true, 'd'},
    {"ifdef", true, 'D'}, {"ed", false, 'e'}, {"remove-empty-files", false, 'E'}, {"force", false, 'f'},
    {"fuzz", true, 'F'}, {"get", true, 'g'}, {"input", true, 'i'}, {"ignore-whitespace", false, 'l'},
    {"normal", false, 'n'}, {"forward", false, 'N'}, {"output", true, 'o'}, {"strip", true, 'p'},
    {"reject-file", true, 'r'}, {"reverse", false, 'R'}, {"quiet", false, 's'}, {"silent", false, 's'},
    {"batch", false, 't'}, {"set-time", false, 'T'}, {"unified", false, 'u'}, {"version", false, 'v'},
    {"version-control", true, 'V'}, {"debug", true, 'x'}, {"basename-prefix", true, 'Y'}, {"suffix", true, 'z'},
    {"set-utc", false, 'Z'}, {"dry-run", false, 1001}, {"verbose", false, 1002}, {"binary", false, 1003},
    {"help", false, 1004}, {"backup-if-mismatch", false, 1005}, {"no-backup-if-mismatch", false, 1006},
    {"posix", false, 1007}, {"quoting-style", true, 1008}, {"reject-format", true, 1009}, {"read-only", true, 1010},
    {"follow-symlinks", false, 1011},
};
const char* kShortWithArg = "BdDFgiopVrxYz";
const char* kShortNoArg = "bceEflnNRstTuvZ";

const char* kHelp =
    "Usage: patch [OPTION]... [ORIGFILE [PATCHFILE]]\n"
    "\n"
    "Input options:\n"
    "\n"
    "  -p NUM  --strip=NUM  Strip NUM leading components from file names.\n"
    "  -F LINES  --fuzz LINES  Set the fuzz factor to LINES for inexact matching.\n"
    "  -l  --ignore-whitespace  Ignore white space changes between patch and input.\n"
    "\n"
    "  -c  --context  Interpret the patch as a context difference.\n"
    "  -e  --ed  Interpret the patch as an ed script.\n"
    "  -n  --normal  Interpret the patch as a normal difference.\n"
    "  -u  --unified  Interpret the patch as a unified difference.\n"
    "\n"
    "  -N  --forward  Ignore patches that appear to be reversed or already applied.\n"
    "  -R  --reverse  Assume patches were created with old and new files swapped.\n"
    "\n"
    "  -i PATCHFILE  --input=PATCHFILE  Read patch from PATCHFILE instead of stdin.\n"
    "\n"
    "Output options:\n"
    "\n"
    "  -o FILE  --output=FILE  Output patched files to FILE.\n"
    "  -r FILE  --reject-file=FILE  Output rejects to FILE.\n"
    "\n"
    "  -D NAME  --ifdef=NAME  Make merged if-then-else output using NAME.\n"
    "  -E  --remove-empty-files  Remove output files that are empty after patching.\n"
    "\n"
    "  -Z  --set-utc  Set times of patched files, assuming diff uses UTC (GMT).\n"
    "  -T  --set-time  Likewise, assuming local time.\n"
    "\n"
    "  --quoting-style=WORD   output file names using quoting style WORD.\n"
    "    Valid WORDs are: literal, shell, shell-always, c, escape.\n"
    "    Default is taken from QUOTING_STYLE env variable, or 'shell' if unset.\n"
    "\n"
    "Backup and version control options:\n"
    "\n"
    "  -b  --backup  Back up the original contents of each file.\n"
    "  --backup-if-mismatch  Back up if the patch does not match exactly.\n"
    "  --no-backup-if-mismatch  Back up mismatches only if otherwise requested.\n"
    "\n"
    "  -V STYLE  --version-control=STYLE  Use STYLE version control.\n"
    "\tSTYLE is either 'simple', 'numbered', or 'existing'.\n"
    "  -B PREFIX  --prefix=PREFIX  Prepend PREFIX to backup file names.\n"
    "  -Y PREFIX  --basename-prefix=PREFIX  Prepend PREFIX to backup file basenames.\n"
    "  -z SUFFIX  --suffix=SUFFIX  Append SUFFIX to backup file names.\n"
    "\n"
    "  -g NUM  --get=NUM  Get files from RCS etc. if positive; ask if negative.\n"
    "\n"
    "Miscellaneous options:\n"
    "\n"
    "  -t  --batch  Ask no questions; skip bad-Prereq patches; assume reversed.\n"
    "  -f  --force  Like -t, but ignore bad-Prereq patches, and assume unreversed.\n"
    "  -s  --quiet  --silent  Work silently unless an error occurs.\n"
    "  --verbose  Output extra information about the work being done.\n"
    "  --dry-run  Do not actually change any files; just print what would happen.\n"
    "  --posix  Conform to the POSIX standard.\n"
    "\n"
    "  -d DIR  --directory=DIR  Change the working directory to DIR first.\n"
    "  --reject-format=FORMAT  Create 'context' or 'unified' rejects.\n"
    "  --binary  Read and write data in binary mode.\n"
    "  --read-only=BEHAVIOR  How to handle read-only input files: 'ignore' that they\n"
    "                        are read-only, 'warn' (default), or 'fail'.\n"
    "\n"
    "  -v  --version  Output version info.\n"
    "  --help  Output this help.\n";

}  // namespace

int c_patch(Cmd& c) {
    Patcher pt(c);
    pt.base = c.sh->cwd;
    auto var = [&](const char* n) -> std::string {
        auto it = c.sh->vars.find(n);
        return it == c.sh->vars.end() ? std::string() : it->second;
    };
    pt.posixly_correct = c.sh->vars.count("POSIXLY_CORRECT") > 0;
    pt.backup_if_mismatch = !pt.posixly_correct;
    if (!var("SIMPLE_BACKUP_SUFFIX").empty()) pt.simple_backup_suffix = var("SIMPLE_BACKUP_SUFFIX");
    pt.version_control = !var("PATCH_VERSION_CONTROL").empty() ? var("PATCH_VERSION_CONTROL") : var("VERSION_CONTROL");
    auto set_quoting = [&](const std::string& w) {
        if (w == "literal") pt.quoting = Q_LITERAL;
        else if (w == "shell") pt.quoting = Q_SHELL;
        else if (w == "shell-always") pt.quoting = Q_SHELL_ALWAYS;
        else if (w == "c") pt.quoting = Q_C;
        else if (w == "escape") pt.quoting = Q_ESCAPE;
        else return false;
        return true;
    };
    if (!var("QUOTING_STYLE").empty()) set_quoting(var("QUOTING_STYLE"));

    auto usage_err = [&]() {
        live_err(c, "patch: Try 'patch --help' for more information.\n");
        return 2;
    };
    Diff forced = NO_DIFF;
    std::vector<std::string> operands;
    try {
        auto numeric = [&](const std::string& s, bool negative_ok, const char* what) -> long {
            const char* p = s.c_str();
            int sign = *p == '-' ? -1 : 1;
            p += *p == '-' || *p == '+';
            long v = 0;
            do {
                int digit = *p - '0';
                if (digit < 0 || digit > 9) pt.fatal(std::string(what) + " " + pt.quote(s) + " is not a number");
                v = v * 10 + sign * digit;
                if (v > INT_MAX || v < INT_MIN) pt.fatal(std::string(what) + " " + pt.quote(s) + " is too large");
            } while (*++p);
            if (v < 0 && !negative_ok) pt.fatal(std::string(what) + " " + pt.quote(s) + " is negative");
            return v;
        };
        // Returns 0 to go on, or an exit status.
        auto apply = [&](int key, const std::string& val) -> int {
            switch (key) {
                case 'b': pt.make_backups = true; break;
                case 'B':
                    if (val.empty()) pt.fatal("backup prefix is empty");
                    pt.origprae = val;
                    pt.has_origprae = true;
                    break;
                case 'c': forced = CONTEXT_DIFF; break;
                case 'd': {
                    std::string d = vfs::normalize(pt.base, val);
                    if (!vfs::is_dir(d))
                        pt.pfatal("Can't change to directory " + pt.quote(val), vfs::exists(d) ? "Not a directory" : "No such file or directory");
                    pt.base = d;
                    break;
                }
                case 'D': pt.do_defines = val; break;
                case 'e': forced = ED_DIFF; break;
                case 'E': pt.remove_empty_files = true; break;
                case 'f': pt.force = true; break;
                case 'F': pt.maxfuzz = numeric(val, false, "fuzz factor"); break;
                case 'g': numeric(val, true, "get option value"); break;
                case 'i': pt.patchname = val; break;
                case 'l': pt.canonicalize_ws = true; break;
                case 'n': forced = NORMAL_DIFF; break;
                case 'N': pt.noreverse = true; break;
                case 'o': pt.outfile = val; break;
                case 'p': pt.strippath = (int)numeric(val, false, "strip count"); break;
                case 'r': pt.rejname = val; break;
                case 'R': pt.reverse_flag_specified = true; break;
                case 's': pt.verbosity = SILENT; break;
                case 't': pt.batch = true; break;
                case 'T': pt.set_time = true; break;
                case 'u': forced = UNI_DIFF; break;
                case 'v':
                    c.out += "patch (nxsh) works like GNU patch 2.7.6\n";
                    return -1;
                case 'V': pt.version_control = val; break;
                case 'x': numeric(val, true, "debugging option"); break;
                case 'Y':
                    if (val.empty()) pt.fatal("backup basename prefix is empty");
                    pt.origbase = val;
                    pt.has_origbase = true;
                    break;
                case 'z':
                    if (val.empty()) pt.fatal("backup suffix is empty");
                    pt.origsuff = val;
                    pt.has_origsuff = true;
                    break;
                case 'Z': pt.set_utc = true; break;
                case 1001: pt.dry_run = true; break;
                case 1002: pt.verbosity = VERBOSE; break;
                case 1003: pt.no_strip_trailing_cr = true; break;
                case 1004:
                    c.out += kHelp;
                    return -1;
                case 1005: pt.backup_if_mismatch = true; break;
                case 1006: pt.backup_if_mismatch = false; break;
                case 1007: pt.posixly_correct = true; break;
                case 1008:
                    if (!set_quoting(val)) {
                        live_err(c, "patch: invalid argument '" + val + "' for '--quoting-style'\n"
                                    "Valid arguments are:\n  - 'literal'\n  - 'shell'\n  - 'shell-always'\n  - 'c'\n  - 'escape'\n");
                        return usage_err();
                    }
                    break;
                case 1009:
                    if (val == "context") pt.reject_format = NEW_CONTEXT_DIFF;
                    else if (val == "unified") pt.reject_format = UNI_DIFF;
                    else return usage_err();
                    break;
                case 1010:
                    if (val == "ignore") pt.read_only = 0;
                    else if (val == "warn") pt.read_only = 1;
                    else if (val == "fail") pt.read_only = 2;
                    else return usage_err();
                    break;
                default: break;
            }
            return 0;
        };
        const auto& a = c.args;
        bool only_operands = false;
        for (size_t i = 1; i < a.size(); i++) {
            const std::string& s = a[i];
            if (only_operands || s.size() < 2 || s[0] != '-') {
                operands.push_back(s);
                continue;
            }
            if (s == "--") {
                only_operands = true;
                continue;
            }
            if (s[1] == '-') {
                std::string name = s.substr(2), val;
                bool has_val = false;
                size_t eq = name.find('=');
                if (eq != std::string::npos) {
                    val = name.substr(eq + 1);
                    name = name.substr(0, eq);
                    has_val = true;
                }
                const LongOpt* hit = nullptr;
                std::vector<const LongOpt*> partial;
                for (auto& lo : kLongOpts) {
                    if (name == lo.name) { hit = &lo; break; }
                    if (starts_with(lo.name, name)) {
                        bool same = false;
                        for (auto* p : partial) same |= p->key == lo.key;
                        if (!same) partial.push_back(&lo);
                    }
                }
                if (!hit) {
                    if (partial.size() == 1) hit = partial[0];
                    else if (partial.empty()) {
                        live_err(c, "patch: unrecognized option '--" + name + "'\n");
                        return usage_err();
                    } else {
                        std::string m = "patch: option '--" + name + "' is ambiguous; possibilities:";
                        for (auto* p : partial) m += std::string(" '--") + p->name + "'";
                        live_err(c, m + "\n");
                        return usage_err();
                    }
                }
                if (hit->arg && !has_val) {
                    if (i + 1 >= a.size()) {
                        live_err(c, std::string("patch: option '--") + hit->name + "' requires an argument\n");
                        return usage_err();
                    }
                    val = a[++i];
                } else if (!hit->arg && has_val) {
                    live_err(c, std::string("patch: option '--") + hit->name + "' doesn't allow an argument\n");
                    return usage_err();
                }
                int r = apply(hit->key, val);
                if (r) return r < 0 ? 0 : r;
                continue;
            }
            for (size_t k = 1; k < s.size(); k++) {
                char ch = s[k];
                if (strchr(kShortWithArg, ch)) {
                    std::string val;
                    if (k + 1 < s.size()) val = s.substr(k + 1);
                    else if (i + 1 < a.size()) val = a[++i];
                    else {
                        live_err(c, std::string("patch: option requires an argument -- '") + ch + "'\n");
                        return usage_err();
                    }
                    int r = apply(ch, val);
                    if (r) return r < 0 ? 0 : r;
                    break;
                }
                if (!strchr(kShortNoArg, ch)) {
                    live_err(c, std::string("patch: invalid option -- '") + ch + "'\n");
                    return usage_err();
                }
                int r = apply(ch, "");
                if (r) return r < 0 ? 0 : r;
            }
        }
        if (!operands.empty()) {
            pt.inname = operands[0];
            pt.explicit_inname = true;
            if (operands.size() > 1) pt.patchname = operands[1];
            if (operands.size() > 2) {
                live_err(c, "patch: " + pt.quote(operands[2]) + ": extra operand\n");
                return usage_err();
            }
        }
        // The patch itself.
        if (pt.patchname.empty() || pt.patchname == "-") {
            pt.pdata = c.has_in && c.in ? *c.in : std::string();
        } else {
            std::string vp = vfs::normalize(pt.base, pt.patchname), e;
            vfs::Stat st = vfs::stat(vp);
            if (!st.exists) pt.pfatal("Can't open patch file " + pt.quote(pt.patchname), "No such file or directory");
            if (st.is_dir) pt.pfatal("read error", "Is a directory");
            if (!vfs::read_file(vp, pt.pdata, (size_t)-1, &e)) pt.pfatal("Can't open patch file " + pt.quote(pt.patchname), e);
        }
        return pt.run(forced);
    } catch (const Fatal&) {
        try { pt.finish_outfile(); } catch (const Fatal&) {}
        return 2;
    }
}

}  // namespace oc::nxsh
