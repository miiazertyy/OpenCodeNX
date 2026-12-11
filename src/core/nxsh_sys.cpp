// nxsh_sys.cpp — time and system commands of nxsh (Phase 6.1b): date with
// -d and GNU formats, sleep, timeout, uname, id, nproc, free, uptime, ps and
// the checksum commands (md5sum, sha1sum, sha256sum, sha384sum, sha512sum,
// cksum, crc32) with -c.
#include <algorithm>
#include <cstring>
#include <ctime>
#include <map>
#include <mutex>
#include <string>

#include "../platform/platform.hpp"
#include "nxsh.hpp"
#include "nxsh_cmd.hpp"
#include "nxsh_tty.hpp"
#include "util.hpp"
#include "vfs.hpp"

namespace oc::nxsh {

// ─── Time ────────────────────────────────────────────────────────────────────

namespace {

int64_t days_from_civil(int64_t y, int64_t m, int64_t d) {
    y -= m <= 2;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    int64_t yoe = y - era * 400;
    int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

// Seconds since 1970 of a UTC date and time; the month may be out of 1..12
// and the day out of range (they carry over).
int64_t utc_epoch(int64_t y, int64_t mo, int64_t d, int64_t h, int64_t mi, int64_t s) {
    y += (mo - 1) >= 0 ? (mo - 1) / 12 : -((12 - mo) / 12);
    mo = ((mo - 1) % 12 + 12) % 12 + 1;
    return days_from_civil(y, mo, 1) * 86400 + (d - 1) * 86400 + h * 3600 + mi * 60 + s;
}

int tz_offset(int64_t t, bool utc) { return utc ? 0 : platform::utc_offset(t * 1000); }

// Local fields → seconds since 1970, using the console's time zone.
int64_t local_epoch(int64_t y, int64_t mo, int64_t d, int64_t h, int64_t mi, int64_t s, bool utc) {
    int64_t u = utc_epoch(y, mo, d, h, mi, s);
    if (utc) return u;
    int off = tz_offset(u, false);
    int off2 = tz_offset(u - off, false);
    return u - off2;
}

}  // namespace

int64_t utc_seconds(int64_t y, int64_t mo, int64_t d, int64_t h, int64_t mi, int64_t s) { return utc_epoch(y, mo, d, h, mi, s); }

void broken_down(int64_t t, bool utc, struct tm& out, int& off) {
    off = tz_offset(t, utc);
    time_t x = (time_t)(t + off);
    gmtime_r(&x, &out);
}

std::string fmt_time(int64_t sec) {
    struct tm tmv;
    int off;
    broken_down(sec, false, tmv, off);
    char buf[32];
    strftime(buf, sizeof buf, "%Y-%m-%d %H:%M", &tmv);
    return buf;
}

std::string format_date(const std::string& fmt, int64_t t, long nsec, bool utc) {
    struct tm tmv;
    int off;
    broken_down(t, utc, tmv, off);
    std::string out;
    for (size_t i = 0; i < fmt.size(); i++) {
        if (fmt[i] != '%' || i + 1 >= fmt.size()) { out += fmt[i]; continue; }
        size_t j = i + 1;
        char flag = 0;
        while (j < fmt.size() && strchr("-_0^#", fmt[j])) flag = fmt[j++];
        int width = -1;
        if (j < fmt.size() && isdigit((unsigned char)fmt[j])) { width = 0; while (j < fmt.size() && isdigit((unsigned char)fmt[j])) width = width * 10 + (fmt[j++] - '0'); }
        int colons = 0;
        while (j < fmt.size() && fmt[j] == ':') { colons++; j++; }
        if (j < fmt.size() && (fmt[j] == 'E' || fmt[j] == 'O')) j++;
        if (j >= fmt.size()) { out += fmt.substr(i); break; }
        char conv = fmt[j];
        i = j;
        std::string v;
        bool numeric = true;
        char buf[128];
        auto num = [&](long long n, int w, char pad = '0') {
            snprintf(buf, sizeof buf, pad == '0' ? "%0*lld" : "%*lld", w, n);
            return std::string(buf);
        };
        switch (conv) {
            case '%': v = "%"; numeric = false; break;
            case 'n': v = "\n"; numeric = false; break;
            case 't': v = "\t"; numeric = false; break;
            case 'N': {
                snprintf(buf, sizeof buf, "%09ld", nsec);
                v = buf;
                if (width > 0 && width < 9) { v = v.substr(0, (size_t)width); width = -1; }
                break;
            }
            case 's': v = std::to_string(t); break;
            case 'z': {
                int a = off < 0 ? -off : off;
                char sign = off < 0 ? '-' : '+';
                if (colons == 0) snprintf(buf, sizeof buf, "%c%02d%02d", sign, a / 3600, a / 60 % 60);
                else if (colons == 1) snprintf(buf, sizeof buf, "%c%02d:%02d", sign, a / 3600, a / 60 % 60);
                else if (colons == 2) snprintf(buf, sizeof buf, "%c%02d:%02d:%02d", sign, a / 3600, a / 60 % 60, a % 60);
                else if (a % 3600 == 0) snprintf(buf, sizeof buf, "%c%02d", sign, a / 3600);
                else snprintf(buf, sizeof buf, "%c%02d:%02d", sign, a / 3600, a / 60 % 60);
                v = buf;
                numeric = false;
                break;
            }
            case 'Z': {
                numeric = false;
                if (off == 0) { v = "UTC"; break; }
#ifdef OC_HOST
                time_t x = (time_t)t;
                struct tm lt;
                if (!utc && localtime_r(&x, &lt) && lt.tm_zone) { v = lt.tm_zone; break; }
#endif
                int a = off < 0 ? -off : off;
                if (a % 3600) snprintf(buf, sizeof buf, "%c%02d%02d", off < 0 ? '-' : '+', a / 3600, a / 60 % 60);
                else snprintf(buf, sizeof buf, "%c%02d", off < 0 ? '-' : '+', a / 3600);
                v = buf;
                break;
            }
            case 'k': v = num(tmv.tm_hour, 2, ' '); break;
            case 'l': v = num(tmv.tm_hour % 12 == 0 ? 12 : tmv.tm_hour % 12, 2, ' '); break;
            case 'e': v = num(tmv.tm_mday, 2, ' '); break;
            case 'P': v = tmv.tm_hour < 12 ? "am" : "pm"; numeric = false; break;
            case 'q': v = std::to_string(tmv.tm_mon / 3 + 1); break;
            case 'C': v = num((tmv.tm_year + 1900) / 100, 2); break;
            case 'D': snprintf(buf, sizeof buf, "%02d/%02d/%02d", tmv.tm_mon + 1, tmv.tm_mday, tmv.tm_year % 100); v = buf; numeric = false; break;
            case 'F': snprintf(buf, sizeof buf, "%04d-%02d-%02d", tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday); v = buf; numeric = false; break;
            case 'T': snprintf(buf, sizeof buf, "%02d:%02d:%02d", tmv.tm_hour, tmv.tm_min, tmv.tm_sec); v = buf; numeric = false; break;
            case 'R': snprintf(buf, sizeof buf, "%02d:%02d", tmv.tm_hour, tmv.tm_min); v = buf; numeric = false; break;
            case 'c': {
                // The C locale's %c, as GNU date prints it.
                char f[] = "%a %b %e %H:%M:%S %Y";
                strftime(buf, sizeof buf, f, &tmv);
                v = buf;
                numeric = false;
                break;
            }
            default: {
                char f[3] = {'%', conv, 0};
                size_t n = strftime(buf, sizeof buf, f, &tmv);
                v.assign(buf, n);
                numeric = strchr("dHIjmMSuUVwWyYgG", conv) != nullptr;
                if (!strchr("aAbBhpxXrdHIjmMSuUVwWyYgG", conv)) { v = std::string("%") + conv; numeric = false; }
            }
        }
        // GNU's flags: - (no padding), _ (spaces), 0 (zeros), ^ (upper case), # (swap case).
        if (flag == '-' && numeric) {
            size_t k = 0;
            while (k + 1 < v.size() && (v[k] == '0' || v[k] == ' ')) k++;
            v = v.substr(k);
        } else if (flag == '_' && numeric) {
            for (size_t k = 0; k + 1 < v.size() && v[k] == '0'; k++) v[k] = ' ';
        } else if (flag == '0' && numeric) {
            for (size_t k = 0; k + 1 < v.size() && v[k] == ' '; k++) v[k] = '0';
        } else if (flag == '^' || flag == '#') {
            bool all_upper = std::all_of(v.begin(), v.end(), [](char ch) { return !islower((unsigned char)ch); });
            for (auto& ch : v) ch = (char)(flag == '#' && all_upper ? tolower((unsigned char)ch) : toupper((unsigned char)ch));
        }
        if (width > 0 && (int)v.size() < width) {
            char pad = flag == '_' || (!numeric && flag != '0') || flag == '-' ? ' ' : '0';
            if (flag == '-') pad = ' ';
            if (numeric && !v.empty() && v[0] == '-' && pad == '0') v = "-" + std::string((size_t)width - v.size(), '0') + v.substr(1);
            else v = std::string((size_t)width - v.size(), pad) + v;
        }
        out += v;
    }
    return out;
}

namespace {

struct DateParse {
    const std::string s;
    size_t i = 0;
    bool has_date = false, has_time = false, has_tz = false, has_epoch = false, has_wday = false;
    int64_t Y = 0, M = 0, D = 0, h = 0, mi = 0, sec = 0, epoch = 0;
    int tz = 0;
    int wday = 0, wday_ord = 0;
    int64_t ry = 0, rmo = 0, rd = 0, rs = 0;

    explicit DateParse(std::string str) : s(to_lower(str)) {}

    void skip() { while (i < s.size() && (isspace((unsigned char)s[i]) || s[i] == ',')) i++; }
    bool digit(size_t k) const { return k < s.size() && isdigit((unsigned char)s[k]); }
    int64_t number(size_t& len) {
        size_t st = i;
        int64_t v = 0;
        while (digit(i)) v = v * 10 + (s[i++] - '0');
        len = i - st;
        return v;
    }
    std::string word() {
        size_t st = i;
        while (i < s.size() && isalpha((unsigned char)s[i])) i++;
        std::string w = s.substr(st, i - st);
        if (i < s.size() && s[i] == '.') i++;
        return w;
    }
    static int month_of(const std::string& w) {
        static const char* m[] = {"january", "february", "march", "april", "may", "june", "july", "august", "september", "october", "november", "december"};
        if (w.size() < 3) return 0;
        for (int k = 0; k < 12; k++)
            if (strncmp(m[k], w.c_str(), w.size()) == 0 || (w == "sept" && k == 8)) return k + 1;
        return 0;
    }
    static int wday_of(const std::string& w) {
        static const char* d[] = {"sunday", "monday", "tuesday", "wednesday", "thursday", "friday", "saturday"};
        if (w.size() < 3) return -1;
        for (int k = 0; k < 7; k++) {
            if (strncmp(d[k], w.c_str(), w.size()) == 0) return k;
            if (w == "tues" && k == 2) return k;
            if ((w == "wednes" || w == "wed") && k == 3) return k;
            if ((w == "thur" || w == "thurs") && k == 4) return k;
        }
        return -1;
    }
    // Seconds per unit, or 0 for months (-1) and years (-2).
    static int64_t unit_of(const std::string& w) {
        std::string u = w;
        if (u.size() > 1 && u.back() == 's') u.pop_back();
        if (u == "sec" || u == "second") return 1;
        if (u == "min" || u == "minute") return 60;
        if (u == "hour") return 3600;
        if (u == "day") return 86400;
        if (u == "week") return 7 * 86400;
        if (u == "fortnight") return 14 * 86400;
        if (u == "month") return -1;
        if (u == "year") return -2;
        return 0;
    }
    void add_rel(int64_t n, int64_t unit) {
        if (unit == -1) rmo += n;
        else if (unit == -2) ry += n;
        else if (unit % 86400 == 0) rd += n * (unit / 86400);
        else rs += n * unit;
    }
    bool tz_word(const std::string& w) {
        static const std::map<std::string, int> zones = {
            {"utc", 0}, {"gmt", 0}, {"ut", 0}, {"z", 0}, {"wet", 0}, {"bst", 1}, {"cet", 1}, {"cest", 2}, {"met", 1}, {"eet", 2},
            {"eest", 3}, {"msk", 3}, {"ist", 5 * 60 + 30}, {"jst", 9}, {"kst", 9}, {"aest", 10}, {"est", -5}, {"edt", -4},
            {"cst", -6}, {"cdt", -5}, {"mst", -7}, {"mdt", -6}, {"pst", -8}, {"pdt", -7}, {"akst", -9}, {"hst", -10}};
        auto it = zones.find(w);
        if (it == zones.end()) return false;
        tz = w == "ist" ? it->second * 60 : it->second * 3600;
        has_tz = true;
        return true;
    }
    // +hh, +hhmm, +hh:mm after a time.
    bool numeric_tz() {
        if (i >= s.size() || (s[i] != '+' && s[i] != '-') || !digit(i + 1)) return false;
        size_t save = i;
        int sign = s[i] == '-' ? -1 : 1;
        i++;
        size_t len;
        int64_t v = number(len);
        int hh, mm = 0;
        if (len == 4) { hh = (int)(v / 100); mm = (int)(v % 100); }
        else if (len <= 2) {
            hh = (int)v;
            if (i < s.size() && s[i] == ':' && digit(i + 1)) { i++; mm = (int)number(len); }
        } else { i = save; return false; }
        // "+2 days" is relative, not a zone.
        size_t k = i;
        while (k < s.size() && s[k] == ' ') k++;
        size_t ws = k;
        while (k < s.size() && isalpha((unsigned char)s[k])) k++;
        if (k > ws && unit_of(s.substr(ws, k - ws))) { i = save; return false; }
        tz = sign * (hh * 3600 + mm * 60);
        has_tz = true;
        return true;
    }
    bool time_at(size_t k) const { return digit(k) && ((k + 1 < s.size() && s[k + 1] == ':') || (digit(k + 1) && k + 2 < s.size() && s[k + 2] == ':')); }
    bool parse_time() {
        size_t len;
        h = number(len);
        if (i >= s.size() || s[i] != ':') return false;
        i++;
        mi = number(len);
        sec = 0;
        if (i < s.size() && s[i] == ':' && digit(i + 1)) {
            i++;
            sec = number(len);
            if (i < s.size() && (s[i] == '.' || s[i] == ',') && digit(i + 1)) { i++; number(len); }
        }
        skip();
        size_t save = i;
        std::string w = word();
        if (w == "am" || w == "a") { if (h == 12) h = 0; }
        else if (w == "pm" || w == "p") { if (h < 12) h += 12; }
        else i = save;
        has_time = true;
        skip();
        if (!numeric_tz()) {
            save = i;
            std::string z = word();
            if (z.empty() || !tz_word(z)) i = save;
        }
        return h < 24 && mi < 60 && sec < 61;
    }

    bool parse() {
        int ordinal = 0;
        bool have_ord = false;
        for (;;) {
            skip();
            if (i >= s.size()) break;
            char ch = s[i];
            if (ch == '@') {
                i++;
                bool neg = i < s.size() && s[i] == '-';
                if (neg || (i < s.size() && s[i] == '+')) i++;
                size_t len;
                epoch = number(len);
                if (!len) return false;
                if (neg) epoch = -epoch;
                if (i < s.size() && s[i] == '.') { i++; number(len); }
                has_epoch = true;
            } else if (digit(i) || ((ch == '+' || ch == '-') && (digit(i + 1) || (i + 2 < s.size() && s[i + 1] == ' ' && digit(i + 2))))) {
                if ((ch == '+' || ch == '-') && has_time && numeric_tz()) continue;
                int sign = 1;
                bool signed_num = false;
                if (ch == '+' || ch == '-') { sign = ch == '-' ? -1 : 1; i++; while (i < s.size() && s[i] == ' ') i++; signed_num = true; }
                size_t start = i;
                if (!signed_num && time_at(i)) {
                    if (!parse_time()) return false;
                    continue;
                }
                size_t len;
                int64_t v = number(len);
                if (!signed_num && i < s.size() && s[i] == '-' && digit(i + 1) && len >= 3) {
                    // YYYY-MM-DD, maybe followed by T or a space and a time.
                    Y = v;
                    i++;
                    M = number(len);
                    if (i >= s.size() || s[i] != '-') return false;
                    i++;
                    D = number(len);
                    has_date = true;
                    if (i < s.size() && s[i] == 't' && digit(i + 1)) { i++; if (!parse_time()) return false; continue; }
                } else if (!signed_num && i < s.size() && s[i] == '/' && digit(i + 1)) {
                    i++;
                    size_t l2;
                    int64_t b = number(l2);
                    if (i < s.size() && s[i] == '/' && digit(i + 1)) {
                        i++;
                        size_t l3;
                        int64_t c = number(l3);
                        if (len >= 3) { Y = v; M = b; D = c; }
                        else { M = v; D = b; Y = l3 <= 2 ? (c < 69 ? 2000 + c : 1900 + c) : c; }
                    } else {
                        M = v;
                        D = b;
                        Y = -1;
                    }
                    has_date = true;
                } else if (!signed_num && len == 8 && !has_date) {
                    Y = v / 10000;
                    M = v / 100 % 100;
                    D = v % 100;
                    has_date = true;
                } else {
                    skip();
                    size_t save = i;
                    std::string w = word();
                    int64_t unit = unit_of(w);
                    if (unit) {
                        add_rel(sign * v, unit);
                    } else if (!signed_num && (w == "am" || w == "pm" || w == "a" || w == "p")) {
                        h = v % 12 + (w[0] == 'p' ? 12 : 0);
                        mi = sec = 0;
                        has_time = true;
                    } else if (!signed_num && month_of(w) && v <= 31) {
                        D = v;
                        M = month_of(w);
                        if (Y == 0) Y = -1;
                        has_date = true;
                    } else if (!signed_num && has_date && Y == -1 && len == 4) {
                        i = save;
                        Y = v;
                    } else if (!signed_num && has_date && D == 0 && v <= 31) {
                        i = save;
                        D = v;
                    } else if (!signed_num && (has_date || has_time) && len == 4) {
                        i = save;
                        Y = v;
                        if (!has_date) { has_date = true; M = 1; D = 1; }
                    } else {
                        (void)start;
                        return false;
                    }
                }
            } else if (isalpha((unsigned char)ch)) {
                std::string w = word();
                int64_t unit;
                int mo, wd;
                if (w == "now" || w == "today" || w == "this") { if (w == "this") { ordinal = 0; have_ord = true; } }
                else if (w == "yesterday") add_rel(-1, 86400);
                else if (w == "tomorrow") add_rel(1, 86400);
                else if (w == "noon") { h = 12; mi = sec = 0; has_time = true; }
                else if (w == "midnight") { h = mi = sec = 0; has_time = true; }
                else if (w == "next") { ordinal = 1; have_ord = true; }
                else if (w == "last") { ordinal = -1; have_ord = true; }
                else if (w == "ago") { ry = -ry; rmo = -rmo; rd = -rd; rs = -rs; } else if (w == "t" && digit(i)) {
                    if (!parse_time()) return false;
                } else if ((unit = unit_of(w)) != 0) {
                    add_rel(have_ord ? ordinal : 1, unit);
                    have_ord = false;
                } else if ((wd = wday_of(w)) >= 0) {
                    has_wday = true;
                    wday = wd;
                    wday_ord = have_ord ? ordinal : 0;
                    have_ord = false;
                } else if ((mo = month_of(w)) != 0) {
                    M = mo;
                    has_date = true;
                    D = 0;
                    Y = -1;
                    skip();
                    if (digit(i) && !time_at(i)) {
                        size_t len;
                        size_t save = i;
                        int64_t v = number(len);
                        if (len <= 2) D = v;
                        else if (len == 4) { Y = v; D = 1; }
                        else i = save;
                        skip();
                        if (D && digit(i) && !time_at(i)) {
                            save = i;
                            v = number(len);
                            if (len == 4) Y = v;
                            else i = save;
                        }
                    }
                    if (D == 0) D = 1;
                } else if (tz_word(w)) {
                } else {
                    return false;
                }
            } else {
                return false;
            }
        }
        return true;
    }
};

}  // namespace

bool parse_date(const std::string& str, int64_t now, bool utc, int64_t& out) {
    DateParse p(str);
    if (!p.parse()) return false;
    int64_t t;
    if (p.has_epoch) {
        t = p.epoch;
        t += p.rd * 86400 + p.rs;
        if (p.ry || p.rmo) {
            struct tm tmv;
            int off;
            broken_down(t, utc, tmv, off);
            t = local_epoch(tmv.tm_year + 1900 + p.ry, tmv.tm_mon + 1 + p.rmo, tmv.tm_mday, tmv.tm_hour, tmv.tm_min, tmv.tm_sec, utc);
        }
        out = t;
        return true;
    }
    bool zone_utc = utc || p.has_tz;
    struct tm cur;
    if (p.has_tz) {
        time_t x = (time_t)(now + p.tz);
        gmtime_r(&x, &cur);
    } else {
        int off;
        broken_down(now, utc, cur, off);
    }
    int64_t Y = cur.tm_year + 1900, M = cur.tm_mon + 1, D = cur.tm_mday, h = cur.tm_hour, mi = cur.tm_min, sec = cur.tm_sec;
    if (p.has_date) {
        if (p.Y != -1) Y = p.Y;
        M = p.M;
        D = p.D;
        if (M < 1 || M > 12 || D < 1 || D > 31) return false;
        h = mi = sec = 0;
    }
    if (p.has_time) { h = p.h; mi = p.mi; sec = p.sec; }
    // A weekday moves to that day, also after a date ("2023-11-14 friday"),
    // as current GNU date does: "next" skips today, "last" goes back a week.
    if (p.has_wday) {
        int curw = (int)((days_from_civil(Y, M, D) % 7 + 11) % 7);   // 1970-01-01 was a Thursday
        int delta = (p.wday - curw + 7) % 7 + 7 * (p.wday_ord - (p.wday_ord > 0 && curw != p.wday));
        D += delta;
        if (!p.has_time) h = mi = sec = 0;
    }
    Y += p.ry;
    M += p.rmo;
    if (zone_utc) t = utc_epoch(Y, M, D, h, mi, sec) - (p.has_tz ? p.tz : 0);
    else t = local_epoch(Y, M, D, h, mi, sec, false);
    t += p.rd * 86400 + p.rs;
    out = t;
    return true;
}

namespace {

// ─── date, sleep, timeout ────────────────────────────────────────────────────

int c_date(Cmd& c) {
    std::string fmt, date_str, ref_file, date_file;
    bool utc = false, has_d = false, has_r = false, has_f = false, set = false;
    for (size_t i = 1; i < c.args.size(); i++) {
        const std::string& a = c.args[i];
        if (!a.empty() && a[0] == '+') { fmt = a.substr(1); continue; }
        auto value = [&](const std::string& opt) -> bool {
            return a == opt && i + 1 < c.args.size();
        };
        if (value("-d") || value("--date")) { date_str = c.args[++i]; has_d = true; }
        else if (starts_with(a, "--date=")) { date_str = a.substr(7); has_d = true; }
        else if (starts_with(a, "-d") && a.size() > 2) { date_str = a.substr(2); has_d = true; }
        else if (value("-r") || value("--reference")) { ref_file = c.args[++i]; has_r = true; }
        else if (starts_with(a, "--reference=")) { ref_file = a.substr(12); has_r = true; }
        else if (value("-f") || value("--file")) { date_file = c.args[++i]; has_f = true; }
        else if (a == "-u" || a == "--utc" || a == "--universal") utc = true;
        else if (a == "-R" || a == "--rfc-email" || a == "--rfc-2822") fmt = "%a, %d %b %Y %H:%M:%S %z";
        else if (starts_with(a, "-I") || starts_with(a, "--iso-8601")) {
            std::string spec = a[1] == 'I' ? a.substr(2) : (a.size() > 11 ? a.substr(11) : "");
            if (spec.empty() || spec == "date") fmt = "%Y-%m-%d";
            else if (spec == "hours") fmt = "%Y-%m-%dT%H%:z";
            else if (spec == "minutes") fmt = "%Y-%m-%dT%H:%M%:z";
            else if (spec == "seconds") fmt = "%Y-%m-%dT%H:%M:%S%:z";
            else if (spec == "ns") fmt = "%Y-%m-%dT%H:%M:%S,%N%:z";
            else return c.fail("invalid argument '" + spec + "' for '--iso-8601'");
        } else if (starts_with(a, "--rfc-3339=")) {
            std::string spec = a.substr(11);
            if (spec == "date") fmt = "%Y-%m-%d";
            else if (spec == "seconds") fmt = "%Y-%m-%d %H:%M:%S%:z";
            else if (spec == "ns") fmt = "%Y-%m-%d %H:%M:%S.%N%:z";
            else return c.fail("invalid argument '" + spec + "' for '--rfc-3339'");
        } else if (a == "-s" || starts_with(a, "--set")) set = true;
        else if (a == "--debug") {}
        else if (!a.empty() && a[0] == '-' && a.size() > 1) return c.fail("invalid option -- '" + a.substr(1) + "'");
        else if (!set) return c.fail("invalid date '" + a + "'");
    }
    if (set) return c.fail("cannot set date: the console's clock is set in System Settings");
    if (fmt.empty()) fmt = "%a %b %e %H:%M:%S %Z %Y";
    int64_t now_msv = now_ms();
    int64_t now = now_msv / 1000;
    long nsec = (long)(now_msv % 1000) * 1000000L;
    auto show = [&](const std::string& ds) -> bool {
        int64_t t;
        if (!parse_date(ds, now, utc, t)) { c.fail("invalid date '" + ds + "'"); return false; }
        c.out += format_date(fmt, t, 0, utc) + "\n";
        return true;
    };
    if (has_f) {
        std::string d;
        if (!c.read_input(date_file, d)) return 1;
        int st = 0;
        for (auto& l : split_lines(d)) if (!show(l)) st = 1;
        return st;
    }
    if (has_d) return show(date_str) ? 0 : 1;
    if (has_r) {
        vfs::Stat st = vfs::stat(c.path(ref_file));
        if (!st.exists) return c.fail(ref_file + ": No such file or directory");
        c.out += format_date(fmt, st.mtime, 0, utc) + "\n";
        return 0;
    }
    c.out += format_date(fmt, now, nsec, utc) + "\n";
    return 0;
}

// "1.5", "2m", "1h30m" is not GNU; GNU takes NUMBER[smhd] and adds several.
bool parse_duration(const std::string& s, double& secs) {
    if (s.empty()) return false;
    char* end;
    double v = strtod(s.c_str(), &end);
    if (end == s.c_str() || v < 0) return false;
    std::string u = end;
    if (u.empty() || u == "s") secs = v;
    else if (u == "m") secs = v * 60;
    else if (u == "h") secs = v * 3600;
    else if (u == "d") secs = v * 86400;
    else return false;
    return true;
}

int c_sleep(Cmd& c) {
    double total = 0;
    if (c.args.size() < 2) return c.fail("missing operand");
    for (size_t i = 1; i < c.args.size(); i++) {
        double s;
        if (c.args[i] == "infinity" || c.args[i] == "inf") s = 1e9;
        else if (!parse_duration(c.args[i], s)) return c.fail("invalid time interval '" + c.args[i] + "'");
        total += s;
    }
    int64_t until = now_ms() + (int64_t)(total * 1000);
    while (now_ms() < until && c.alive()) {
        int64_t left = until - now_ms();
        struct timespec ts = {0, (long)std::min<int64_t>(left, 50) * 1000 * 1000};
        nanosleep(&ts, nullptr);
    }
    return 0;
}

int c_timeout(Cmd& c) {
    size_t i = 1;
    bool preserve = false, verbose = false;
    while (i < c.args.size() && c.args[i].size() > 1 && c.args[i][0] == '-') {
        const std::string& a = c.args[i];
        if (a == "--preserve-status") preserve = true;
        else if (a == "-v" || a == "--verbose") verbose = true;
        else if (a == "--foreground") {}
        else if ((a == "-s" || a == "-k" || a == "--signal" || a == "--kill-after") && i + 1 < c.args.size()) i++;
        else if (starts_with(a, "-s") || starts_with(a, "-k") || starts_with(a, "--signal=") || starts_with(a, "--kill-after=")) {}
        else if (a == "--") { i++; break; }
        else return c.fail("invalid option -- '" + a.substr(1) + "'", 125);
        i++;
    }
    if (i >= c.args.size()) return c.fail("missing operand", 125);
    double secs;
    if (!parse_duration(c.args[i], secs)) return c.fail("invalid time interval '" + c.args[i] + "'", 125);
    i++;
    if (i >= c.args.size()) return c.fail("missing operand", 125);
    std::vector<std::string> argv(c.args.begin() + (long)i, c.args.end());
    Shell& sh = *c.sh;
    int64_t saved = sh.deadline_ms;
    int64_t mine = secs > 0 ? now_ms() + (int64_t)(secs * 1000) : 0;
    bool ours = mine && (!saved || mine < saved);
    if (ours) sh.deadline_ms = mine;
    int st = sh.run_argv(argv, c.in, c.has_in, live_out(c));
    bool fired = ours && sh.timed_out;
    sh.deadline_ms = saved;
    if (fired) {
        sh.timed_out = false;
        if (verbose) c.err += "timeout: sending signal TERM to command '" + argv[0] + "'\n";
        return preserve ? 143 : 124;
    }
    return st;
}

// ─── uname, id, nproc, free, uptime, ps ──────────────────────────────────────

int c_uname(Cmd& c) {
    std::string sys = "Horizon", node = platform::is_switch() ? "nintendo-switch" : "nxsh-host", rel, ver = "#1", mach = "aarch64",
                os = "Horizon";
    Json info = platform::system_info();
    rel = info["firmware"].is_string() ? info["firmware"].str() : "";
    rel = rel.substr(0, rel.find(' '));
    if (rel.empty()) rel = "unknown";
    if (!platform::is_switch()) {
        std::string m = info["machine"].is_string() ? info["machine"].str() : "";
        if (!m.empty()) mach = m;
    }
    std::vector<char> want;
    for (size_t i = 1; i < c.args.size(); i++) {
        const std::string& a = c.args[i];
        static const std::map<std::string, char> longs = {
            {"--all", 'a'}, {"--kernel-name", 's'}, {"--nodename", 'n'}, {"--kernel-release", 'r'}, {"--kernel-version", 'v'},
            {"--machine", 'm'}, {"--processor", 'p'}, {"--hardware-platform", 'i'}, {"--operating-system", 'o'}};
        if (longs.count(a)) { want.push_back(longs.at(a)); continue; }
        if (a.size() < 2 || a[0] != '-') return c.fail("extra operand '" + a + "'");
        for (size_t k = 1; k < a.size(); k++) {
            if (!strchr("asnrvmpio", a[k])) return c.fail(std::string("invalid option -- '") + a[k] + "'");
            want.push_back(a[k]);
        }
    }
    if (want.empty()) want.push_back('s');
    bool all = std::find(want.begin(), want.end(), 'a') != want.end();
    auto has = [&](char ch) { return all || std::find(want.begin(), want.end(), ch) != want.end(); };
    std::vector<std::string> parts;
    if (has('s')) parts.push_back(sys);
    if (has('n')) parts.push_back(node);
    if (has('r')) parts.push_back(rel);
    if (has('v')) parts.push_back(ver);
    if (has('m')) parts.push_back(mach);
    if (has('p') && !all) parts.push_back(mach);
    if (has('i') && !all) parts.push_back(platform::is_switch() ? "nintendo-switch" : mach);
    if (has('o')) parts.push_back(os);
    c.out += join(parts, " ") + "\n";
    return 0;
}

// The one user of the console.
const char* kUser = "switch";
const int kUid = 1000;

int c_id(Cmd& c) {
    bool u = false, g = false, G = false, n = false;
    for (size_t i = 1; i < c.args.size(); i++) {
        const std::string& a = c.args[i];
        if (a == "--user") { u = true; continue; }
        if (a == "--group") { g = true; continue; }
        if (a == "--groups") { G = true; continue; }
        if (a == "--name") { n = true; continue; }
        if (a.size() > 1 && a[0] == '-') {
            for (size_t k = 1; k < a.size(); k++) {
                if (a[k] == 'u') u = true;
                else if (a[k] == 'g') g = true;
                else if (a[k] == 'G') G = true;
                else if (a[k] == 'n') n = true;
                else if (a[k] == 'r' || a[k] == 'z') {}
                else return c.fail(std::string("invalid option -- '") + a[k] + "'");
            }
            continue;
        }
        if (a != kUser && a != "root") return c.fail("'" + a + "': no such user");
    }
    std::string v = n ? kUser : std::to_string(kUid);
    if (u || g || G) c.out += v + "\n";
    else c.out += "uid=1000(switch) gid=1000(switch) groups=1000(switch)\n";
    return 0;
}

int c_groups(Cmd& c) { c.out += std::string(kUser) + "\n"; return 0; }
int c_logname(Cmd& c) { c.out += std::string(kUser) + "\n"; return 0; }

int c_nproc(Cmd& c) {
    int n = platform::cpu_count();
    for (size_t i = 1; i < c.args.size(); i++) {
        std::string v;
        if (starts_with(c.args[i], "--ignore=")) n -= atoi(c.args[i].c_str() + 9);
        else if (c.args[i] == "--ignore" && i + 1 < c.args.size()) n -= atoi(c.args[++i].c_str());
    }
    c.out += std::to_string(std::max(1, n)) + "\n";
    return 0;
}

int c_free(Cmd& c) {
    uint64_t used = 0, total = 0;
    platform::memory_info(&used, &total);
    uint64_t div = 1024;
    bool human = false, totals = false;
    for (size_t i = 1; i < c.args.size(); i++) {
        const std::string& a = c.args[i];
        if (a == "-b" || a == "--bytes") div = 1;
        else if (a == "-k" || a == "--kibi") div = 1024;
        else if (a == "-m" || a == "--mebi") div = 1 << 20;
        else if (a == "-g" || a == "--gibi") div = 1 << 30;
        else if (a == "-h" || a == "--human") human = true;
        else if (a == "-t" || a == "--total") totals = true;
        else if (a == "-w" || a == "--wide" || a == "-l") {}
        else return c.fail("invalid option -- '" + a.substr(1) + "'");
    }
    auto f = [&](uint64_t v) {
        if (!human) return std::to_string(v / div);
        const char* u = "BKMGT";
        double x = (double)v;
        int k = 0;
        while (x >= 1024 && k < 4) { x /= 1024; k++; }
        char buf[32];
        if (k == 0) snprintf(buf, sizeof buf, "%.0fB", x);
        else snprintf(buf, sizeof buf, x < 10 ? "%.1f%ci" : "%.0f%ci", x, u[k]);
        return std::string(buf);
    };
    char buf[256];
    snprintf(buf, sizeof buf, "%15s %11s %11s %11s %11s %11s\n", "total", "used", "free", "shared", "buff/cache", "available");
    c.out += buf;
    uint64_t freeb = total > used ? total - used : 0;
    snprintf(buf, sizeof buf, "%-7s %11s %11s %11s %11s %11s %11s\n", "Mem:", f(total).c_str(), f(used).c_str(), f(freeb).c_str(), f(0).c_str(),
             f(0).c_str(), f(freeb).c_str());
    c.out += buf;
    snprintf(buf, sizeof buf, "%-7s %11s %11s %11s\n", "Swap:", f(0).c_str(), f(0).c_str(), f(0).c_str());
    c.out += buf;
    if (totals) {
        snprintf(buf, sizeof buf, "%-7s %11s %11s %11s\n", "Total:", f(total).c_str(), f(used).c_str(), f(freeb).c_str());
        c.out += buf;
    }
    return 0;
}

int c_uptime(Cmd& c) {
    int64_t up = platform::uptime_ms() / 1000;
    bool pretty = false, since = false;
    for (size_t i = 1; i < c.args.size(); i++) {
        if (c.args[i] == "-p" || c.args[i] == "--pretty") pretty = true;
        else if (c.args[i] == "-s" || c.args[i] == "--since") since = true;
        else return c.fail("invalid option -- '" + c.args[i].substr(1) + "'");
    }
    int64_t now = now_ms() / 1000;
    if (since) { c.out += format_date("%Y-%m-%d %H:%M:%S", now - up, 0, false) + "\n"; return 0; }
    int64_t days = up / 86400, hours = up / 3600 % 24, mins = up / 60 % 60;
    if (pretty) {
        std::vector<std::string> p;
        auto add = [&](int64_t n, const char* u) { if (n) p.push_back(std::to_string(n) + " " + u + (n == 1 ? "" : "s")); };
        add(days / 7, "week");
        add(days % 7, "day");
        add(hours, "hour");
        add(mins, "minute");
        if (p.empty()) p.push_back("0 minutes");
        c.out += "up " + join(p, ", ") + "\n";
        return 0;
    }
    char buf[160];
    std::string upstr;
    if (days) upstr = std::to_string(days) + (days == 1 ? " day, " : " days, ");
    if (hours) { snprintf(buf, sizeof buf, "%2lld:%02lld", (long long)hours, (long long)mins); upstr += buf; }
    else upstr += std::to_string(mins) + " min";
    c.out += " " + format_date("%H:%M:%S", now, 0, false) + " up " + upstr + ",  1 user,  load average: 0.00, 0.00, 0.00\n";
    return 0;
}

struct Daemon {
    std::string cmd;
    std::function<void()> stop;
};
std::mutex g_daemon_mu;
std::map<int, Daemon> g_daemons;
int g_next_daemon = 4100;

}  // namespace

int add_daemon(const std::string& cmd, std::function<void()> stop) {
    std::lock_guard<std::mutex> lk(g_daemon_mu);
    int pid = g_next_daemon++;
    g_daemons[pid] = Daemon{cmd, std::move(stop)};
    return pid;
}

void remove_daemon(int pid) {
    std::lock_guard<std::mutex> lk(g_daemon_mu);
    g_daemons.erase(pid);
}

bool stop_daemon(int pid) {
    std::function<void()> stop;
    {
        std::lock_guard<std::mutex> lk(g_daemon_mu);
        auto it = g_daemons.find(pid);
        if (it == g_daemons.end()) return false;
        stop = it->second.stop;
        g_daemons.erase(it);
    }
    if (stop) stop();
    return true;
}

std::vector<std::pair<int, std::string>> daemons() {
    std::lock_guard<std::mutex> lk(g_daemon_mu);
    std::vector<std::pair<int, std::string>> out;
    for (auto& kv : g_daemons) out.push_back({kv.first, kv.second.cmd});
    return out;
}

namespace {

int c_ps(Cmd& c) {
    bool full = false, bsd = false;
    for (size_t i = 1; i < c.args.size(); i++) {
        const std::string& a = c.args[i];
        if (a.find('f') != std::string::npos && a[0] == '-') full = true;
        if (a.find('u') != std::string::npos && a[0] != '-') bsd = true;
        if (a == "aux" || a == "-aux" || a == "auxf" || a == "ax") bsd = true;
    }
    struct P { int pid; std::string cmd; };
    std::vector<P> procs = {{1, "opencodenx"}, {2, "nxsh"}};
    for (auto* list : {&c.sh->jobs, &c.sh->orphans})
        for (auto& j : *list)
            if (!c.sh->job_done(j)) procs.push_back({j.pid, j.cmd});
    for (auto& d : daemons()) procs.push_back({d.first, d.second});
    std::sort(procs.begin() + 2, procs.end(), [](const P& x, const P& y) { return x.pid < y.pid; });
    procs.push_back({3, c.args[0]});
    char buf[512];
    if (bsd) {
        c.out += "USER         PID %CPU %MEM    VSZ   RSS TTY      STAT START   TIME COMMAND\n";
        for (auto& p : procs) {
            snprintf(buf, sizeof buf, "%-8s %7d  0.0  0.0      0     0 ?        S    00:00   0:00 %s\n", kUser, p.pid, p.cmd.c_str());
            c.out += buf;
        }
    } else if (full) {
        c.out += "UID          PID    PPID  C STIME TTY          TIME CMD\n";
        for (auto& p : procs) {
            snprintf(buf, sizeof buf, "%-8s %7d %7d  0 00:00 ?        00:00:00 %s\n", kUser, p.pid, p.pid == 1 ? 0 : 1, p.cmd.c_str());
            c.out += buf;
        }
    } else {
        c.out += "    PID TTY          TIME CMD\n";
        for (auto& p : procs) {
            std::string name = p.cmd.substr(0, p.cmd.find(' '));
            snprintf(buf, sizeof buf, "%7d ?        00:00:00 %s\n", p.pid, name.c_str());
            c.out += buf;
        }
    }
    return 0;
}

int c_arch(Cmd& c) {
    Json info = platform::system_info();
    std::string m = !platform::is_switch() && info["machine"].is_string() ? info["machine"].str() : "aarch64";
    c.out += m + "\n";
    return 0;
}

int c_tty(Cmd& c) {
    bool silent = c.args.size() > 1 && (c.args[1] == "-s" || c.args[1] == "--silent" || c.args[1] == "--quiet");
    if (c.sh->opt.tty && !c.has_in) { if (!silent) c.out += "/dev/pts/0\n"; return 0; }
    if (c.tty && c.sh->opt.terminal) { if (!silent) c.out += "/dev/console\n"; return 0; }
    if (!silent) c.out += "not a tty\n";
    return 1;
}

// ─── stty, tput, reset, clear ────────────────────────────────────────────────
// The terminal of interactive() (nxsh_tty.hpp): its size, raw or cooked, and
// the xterm escapes a script asks tput for. Written from the commands' manual
// pages and checked against GNU coreutils' stty and ncurses' tput.

static const char* kStdinNotTty = "'standard input': Inappropriate ioctl for device";

int c_stty(Cmd& c) {
    Tty* t = c.sh->opt.tty;
    std::vector<std::string> a(c.args.begin() + 1, c.args.end());
    if (!a.empty() && (a[0] == "-F" || a[0] == "--file")) {
        if (a.size() < 2) { c.err += "stty: option requires an argument -- 'F'\n"; return 1; }
        if (a[1] != "/dev/tty" && a[1] != "/dev/pts/0") { c.err += "stty: " + a[1] + ": No such file or directory\n"; return 1; }
        a.erase(a.begin(), a.begin() + 2);
    } else if (!a.empty() && a[0].compare(0, 7, "--file=") == 0) {
        a.erase(a.begin());
    }
    if (!t || c.has_in) { c.err += std::string("stty: ") + kStdinNotTty + "\n"; return 1; }
    if (a.empty() || a[0] == "-a" || a[0] == "--all") {
        bool raw = t->raw();
        c.out += "speed 38400 baud; rows " + std::to_string(t->rows()) + "; columns " + std::to_string(t->cols()) + "; line = 0;\n";
        c.out += "intr = ^C; quit = ^\\; erase = ^?; kill = ^U; eof = ^D; eol = <undef>; eol2 = <undef>; swtch = <undef>;\n"
                 "start = ^Q; stop = ^S; susp = ^Z; rprnt = ^R; werase = ^W; lnext = ^V; discard = ^O; min = 1; time = 0;\n";
        if (a.empty()) return 0;
        c.out += std::string(raw ? "-icrnl -opost -onlcr -isig -icanon -iexten -echo" : "icrnl opost onlcr isig icanon iexten echo") + "\n";
        return 0;
    }
    for (size_t i = 0; i < a.size(); i++) {
        const std::string& w = a[i];
        if (w == "size") { c.out += std::to_string(t->rows()) + " " + std::to_string(t->cols()) + "\n"; continue; }
        if (w == "-g" || w == "--save") { c.out += std::string(t->raw() ? "raw" : "sane") + ":" + std::to_string(t->rows()) + ":" + std::to_string(t->cols()) + "\n"; continue; }
        if (w == "raw" || w == "-cooked") { t->set_raw(true); continue; }
        if (w == "-raw" || w == "cooked" || w == "sane") { t->set_raw(false); continue; }
        if (w == "rows" || w == "cols" || w == "columns") {
            if (i + 1 >= a.size()) { c.err += "stty: missing argument to '" + w + "'\n"; return 1; }
            const std::string& n = a[++i];
            char* end = nullptr;
            long v = strtol(n.c_str(), &end, 10);
            if (n.empty() || *end || v < 1 || v > 9999) { c.err += "stty: invalid integer argument: '" + n + "'\n"; return 1; }
            if (w == "rows") t->resize((int)v, t->cols()); else t->resize(t->rows(), (int)v);
            continue;
        }
        // A saved setting (stty -g) put back: "raw:ROWS:COLS".
        size_t c1 = w.find(':');
        if (c1 != std::string::npos && (w.compare(0, c1, "raw") == 0 || w.compare(0, c1, "sane") == 0)) {
            t->set_raw(w.compare(0, c1, "raw") == 0);
            continue;
        }
        // Settings the line discipline here has no switch for: echo is the
        // line editor's, and the rest belong to a serial line. Taken, so a
        // script's `stty -echo` ... `stty echo` runs.
        static const char* known[] = {"echo", "icanon", "isig", "iexten", "icrnl", "onlcr", "opost", "ixon", "ixoff",
                                      "echoe", "echok", "echoctl", "echoke", "ignbrk", "brkint", "inlcr", "igncr",
                                      "ocrnl", "onocr", "onlret", "crtscts", "clocal", "cread", "hupcl", "istrip",
                                      "tostop", "ixany", "imaxbel", "iutf8", "parenb", "cs8", "min", "time",
                                      "intr", "quit", "erase", "kill", "eof", "susp", "speed", "ispeed", "ospeed", nullptr};
        std::string base = w[0] == '-' ? w.substr(1) : w;
        bool ok = false;
        for (int k = 0; known[k]; k++) if (base == known[k]) { ok = true; break; }
        if (!ok) { c.err += "stty: invalid argument '" + w + "'\nTry 'stty --help' for more information.\n"; return 1; }
        if ((base == "min" || base == "time" || base == "intr" || base == "quit" || base == "erase" || base == "kill" ||
             base == "eof" || base == "susp" || base == "ispeed" || base == "ospeed") && w[0] != '-') {
            if (i + 1 >= a.size()) { c.err += "stty: missing argument to '" + w + "'\n"; return 1; }
            i++;
        }
        if (base == "speed") c.out += "38400\n";
    }
    return 0;
}

// The xterm escapes ncurses' terminfo gives for xterm-256color; with
// TERM=dumb only the sizes are there.
int c_tput(Cmd& c) {
    std::vector<std::string> a(c.args.begin() + 1, c.args.end());
    std::string term = c.sh->get("TERM");
    bool quiet = false;
    while (!a.empty() && a[0].size() > 1 && a[0][0] == '-') {
        if (a[0].compare(0, 2, "-T") == 0) {
            if (a[0].size() > 2) term = a[0].substr(2);
            else if (a.size() > 1) { term = a[1]; a.erase(a.begin()); }
            else { c.err += "tput: option requires an argument -- 'T'\n"; return 2; }
        } else if (a[0] == "-S") {
            // Capabilities one per line on stdin.
            std::vector<std::string> lines;
            std::string l;
            const std::string empty, &in = c.in ? *c.in : empty;
            for (char ch : in) { if (ch == '\n') { if (!l.empty()) lines.push_back(l); l.clear(); } else l += ch; }
            if (!l.empty()) lines.push_back(l);
            int rc = 0;
            for (auto& line : lines) {
                Cmd sub = c;
                sub.args = {"tput", "-T" + term};
                std::string w;
                for (char ch : line) { if (ch == ' ' || ch == '\t') { if (!w.empty()) sub.args.push_back(w); w.clear(); } else w += ch; }
                if (!w.empty()) sub.args.push_back(w);
                sub.out.clear(); sub.err.clear(); sub.has_in = false; sub.in = nullptr;
                int r = c_tput(sub);
                c.out += sub.out; c.err += sub.err;
                if (r) rc = r;
            }
            return rc;
        } else if (a[0] == "-x") {
        } else if (a[0] == "-V") { c.out += "ncurses 6.4.20240113\n"; return 0; }
        else if (a[0] == "-q") quiet = true;
        else { c.err += "tput: unknown option -- '" + a[0].substr(1, 1) + "'\nUsage: tput [-T TERM] [-V] [-S] [-x] capname [parm...]\n"; return 2; }
        a.erase(a.begin());
    }
    (void)quiet;
    if (term.empty()) { c.err += "tput: No value for $TERM and no -T specified\n"; return 2; }
    if (a.empty()) { c.err += "Usage: tput [-T TERM] [-V] [-S] [-x] capname [parm...]\n"; return 2; }
    bool xterm = term.compare(0, 5, "xterm") == 0 || term.compare(0, 6, "screen") == 0 || term.compare(0, 4, "tmux") == 0 ||
                 term == "linux" || term == "vt100" || term == "vt220" || term.compare(0, 4, "rxvt") == 0;
    if (!xterm && term != "dumb" && term != "unknown") { c.err += "tput: unknown terminal \"" + term + "\"\n"; return 3; }
    Tty* t = c.sh->opt.tty;
    std::string cap = a[0];
    auto num = [&](size_t i, long& v) {
        if (i >= a.size()) { v = 0; return true; }
        char* end = nullptr;
        v = strtol(a[i].c_str(), &end, 10);
        return !a[i].empty() && !*end;
    };
    if (cap == "cols" || cap == "columns") {
        long v = t ? t->cols() : atol(c.sh->get("COLUMNS").c_str());
        c.out += std::to_string(v > 0 ? v : 80) + "\n";
        return 0;
    }
    if (cap == "lines") {
        long v = t ? t->rows() : atol(c.sh->get("LINES").c_str());
        c.out += std::to_string(v > 0 ? v : xterm ? 24 : -1) + "\n";
        return 0;
    }
    if (cap == "colors") { c.out += std::string(!xterm ? "-1" : term.find("256") != std::string::npos ? "256" : "8") + "\n"; return 0; }
    if (cap == "longname") { c.out += term == "dumb" ? "80-column dumb tty" : "xterm with 256 colors"; return 0; }
    if (cap == "init" || cap == "reset") { if (xterm) c.out += cap == "reset" ? "\033c\033]104\007\033[!p\033[?3;4l\033[4l\033>" : "\033[!p\033[?3;4l\033[4l\033>"; return 0; }
    if (!xterm) return cap == "clear" ? 2 : 1;
    static const std::map<std::string, std::string> s = {
        {"clear", "\033[H\033[2J\033[3J"}, {"sgr0", "\033(B\033[m"}, {"bold", "\033[1m"}, {"dim", "\033[2m"},
        {"sitm", "\033[3m"}, {"ritm", "\033[23m"}, {"smul", "\033[4m"}, {"rmul", "\033[24m"}, {"rev", "\033[7m"},
        {"blink", "\033[5m"}, {"invis", "\033[8m"}, {"smso", "\033[7m"}, {"rmso", "\033[27m"},
        {"civis", "\033[?25l"}, {"cnorm", "\033[?12l\033[?25h"}, {"cvvis", "\033[?12;25h"},
        {"smcup", "\033[?1049h\033[22;0;0t"}, {"rmcup", "\033[?1049l\033[23;0;0t"},
        {"el", "\033[K"}, {"el1", "\033[1K"}, {"ed", "\033[J"}, {"home", "\033[H"}, {"cr", "\r"},
        {"cuu1", "\033[A"}, {"cud1", "\n"}, {"cuf1", "\033[C"}, {"cub1", "\b"}, {"bel", "\007"},
        {"sc", "\0337"}, {"rc", "\0338"}, {"smam", "\033[?7h"}, {"rmam", "\033[?7l"},
        {"ind", "\n"}, {"ri", "\033M"}, {"il1", "\033[L"}, {"dl1", "\033[M"}, {"dch1", "\033[P"},
        {"smkx", "\033[?1h\033="}, {"rmkx", "\033[?1l\033>"}, {"op", "\033[39;49m"},
    };
    auto it = s.find(cap);
    if (it != s.end()) { c.out += it->second; return 0; }
    // Capabilities terminfo knows that xterm doesn't have.
    if (cap == "tsl" || cap == "fsl" || cap == "dsl" || cap == "hs" || cap == "flash" || cap == "smxon" || cap == "rmxon") return 1;
    long p1 = 0, p2 = 0;
    if (!num(1, p1) || !num(2, p2)) { c.err += "tput: invalid parameter for '" + cap + "'\n"; return 1; }
    auto color = [&](bool fg) {
        if (p1 < 8) return std::string("\033[") + (fg ? "3" : "4") + std::to_string(p1) + "m";
        if (p1 < 16) return std::string("\033[") + (fg ? "9" : "10") + std::to_string(p1 - 8) + "m";
        return std::string("\033[") + (fg ? "38;5;" : "48;5;") + std::to_string(p1) + "m";
    };
    if (cap == "setaf") { c.out += color(true); return 0; }
    if (cap == "setab") { c.out += color(false); return 0; }
    if (cap == "cup") { c.out += "\033[" + std::to_string(p1 + 1) + ";" + std::to_string(p2 + 1) + "H"; return 0; }
    if (cap == "hpa") { c.out += "\033[" + std::to_string(p1 + 1) + "G"; return 0; }
    if (cap == "vpa") { c.out += "\033[" + std::to_string(p1 + 1) + "d"; return 0; }
    if (cap == "cuu" || cap == "cud" || cap == "cuf" || cap == "cub" || cap == "ich" || cap == "dch" || cap == "il" ||
        cap == "dl" || cap == "ech" || cap == "indn" || cap == "rin") {
        static const std::map<std::string, std::string> f = {{"cuu", "A"}, {"cud", "B"}, {"cuf", "C"}, {"cub", "D"},
            {"ich", "@"}, {"dch", "P"}, {"il", "L"}, {"dl", "M"}, {"ech", "X"}, {"indn", "S"}, {"rin", "T"}};
        c.out += "\033[" + std::to_string(p1) + f.at(cap);
        return 0;
    }
    if (cap == "csr") { c.out += "\033[" + std::to_string(p1 + 1) + ";" + std::to_string(p2 + 1) + "r"; return 0; }
    c.err += "tput: unknown terminfo capability '" + cap + "'\n";
    return 4;
}

// clear and reset write to the terminal; anywhere else (the agent's shell,
// a pipe with no terminal behind it) they have nothing to clear.
int c_clear(Cmd& c) {
    bool keep = false;
    for (size_t i = 1; i < c.args.size(); i++) {
        if (c.args[i] == "-x") keep = true;
        else if (c.args[i] == "-T" && i + 1 < c.args.size()) i++;
        else if (c.args[i] == "-V") { c.out += "ncurses 6.4.20240113\n"; return 0; }
    }
    if (!c.sh->opt.tty && !(c.tty && c.sh->opt.terminal)) return 0;
    std::string term = c.sh->get("TERM");
    if (term.empty() || term == "dumb") return 0;
    c.out += keep ? "\033[H\033[2J" : "\033[H\033[2J\033[3J";
    return 0;
}

int c_reset(Cmd& c) {
    if (Tty* t = c.sh->opt.tty) t->set_raw(false);
    if (!c.sh->opt.tty && !(c.tty && c.sh->opt.terminal)) return 0;
    std::string term = c.sh->get("TERM");
    if (term.empty() || term == "dumb") return 0;
    c.out += "\033c\033]104\007\033[!p\033[?3;4l\033[4l\033>";
    return 0;
}

// ─── Checksums ───────────────────────────────────────────────────────────────

uint32_t posix_cksum(const std::string& d) {
    static uint32_t table[256];
    static bool init = false;
    if (!init) {
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t r = i << 24;
            for (int k = 0; k < 8; k++) r = (r & 0x80000000u) ? (r << 1) ^ 0x04C11DB7u : r << 1;
            table[i] = r;
        }
        init = true;
    }
    uint32_t crc = 0;
    for (unsigned char ch : d) crc = (crc << 8) ^ table[(crc >> 24) ^ ch];
    for (uint64_t n = d.size(); n; n >>= 8) crc = (crc << 8) ^ table[(crc >> 24) ^ (n & 0xff)];
    return ~crc;
}

std::string digest(const std::string& algo, const std::string& d) {
    if (algo == "md5") return md5_hex(d);
    if (algo == "sha1") return sha1_hex(d);
    if (algo == "sha256") return sha256_hex(d);
    if (algo == "sha384") return sha384_hex(d);
    if (algo == "sha512") return sha512_hex(d);
    char buf[16];
    snprintf(buf, sizeof buf, "%08x", crc32_update(0, d.data(), d.size()));
    return buf;
}

std::string algo_tag(const std::string& algo) {
    if (algo == "md5") return "MD5";
    if (algo == "sha1") return "SHA1";
    std::string t = algo;
    for (auto& ch : t) ch = (char)toupper((unsigned char)ch);
    return t;
}

int sum_cmd(Cmd& c, const std::string& algo) {
    bool check = false, quiet = false, status_only = false, tag = false, warn = false, strict = false, zero = false;
    std::vector<std::string> files;
    for (size_t i = 1; i < c.args.size(); i++) {
        const std::string& a = c.args[i];
        if (a == "-" || a.empty() || a[0] != '-') { files.push_back(a); continue; }
        if (a == "--check") check = true;
        else if (a == "--quiet") quiet = true;
        else if (a == "--status") status_only = true;
        else if (a == "--tag") tag = true;
        else if (a == "--warn") warn = true;
        else if (a == "--strict") strict = true;
        else if (a == "--zero") zero = true;
        else if (a == "--binary" || a == "--text" || a == "--ignore-missing") {}
        else if (a[1] != '-') {
            for (size_t k = 1; k < a.size(); k++) {
                if (a[k] == 'c') check = true;
                else if (a[k] == 'w') warn = true;
                else if (a[k] == 'z') zero = true;
                else if (a[k] == 'b' || a[k] == 't') {}
                else return c.fail(std::string("invalid option -- '") + a[k] + "'");
            }
        } else return c.fail("unrecognized option '" + a + "'");
    }
    (void)warn;
    (void)strict;
    if (files.empty()) files.push_back("-");
    int status = 0;
    if (!check) {
        for (auto& f : files) {
            std::string d;
            if (!c.read_input(f, d)) { status = 1; continue; }
            std::string h = digest(algo, d);
            if (tag) c.out += algo_tag(algo) + " (" + f + ") = " + h;
            else c.out += h + "  " + f;
            c.out += zero ? '\0' : '\n';
        }
        return status;
    }
    size_t bad = 0, unreadable = 0, malformed = 0;
    for (auto& list : files) {
        std::string d;
        if (!c.read_input(list, d)) { status = 1; continue; }
        for (auto& line : split_lines(d)) {
            if (trim(line).empty()) continue;
            std::string want, name;
            size_t sp = line.find(' ');
            size_t open = line.find(" (");
            if (open != std::string::npos && line.find(") = ") != std::string::npos) {
                size_t close = line.rfind(") = ");
                name = line.substr(open + 2, close - open - 2);
                want = line.substr(close + 4);
            } else if (sp != std::string::npos && sp + 1 < line.size()) {
                want = line.substr(0, sp);
                name = line.substr(sp + 1);
                if (!name.empty() && (name[0] == ' ' || name[0] == '*')) name = name.substr(1);
            } else {
                malformed++;
                continue;
            }
            std::string data, saved = c.err;
            if (!c.read_input(name, data)) {
                c.err = saved;
                unreadable++;
                if (!status_only) c.out += name + ": FAILED open or read\n";
                c.err += c.args[0] + ": " + name + ": No such file or directory\n";
                continue;
            }
            bool ok = to_lower(want) == digest(algo, data);
            if (!ok) bad++;
            if (!status_only && (!ok || !quiet)) c.out += name + (ok ? ": OK\n" : ": FAILED\n");
        }
    }
    if (malformed && !status_only) c.err += c.args[0] + ": WARNING: " + std::to_string(malformed) + " line" + (malformed == 1 ? " is" : "s are") + " improperly formatted\n";
    if (unreadable && !status_only) c.err += c.args[0] + ": WARNING: " + std::to_string(unreadable) + " listed file" + (unreadable == 1 ? "" : "s") + " could not be read\n";
    if (bad && !status_only) c.err += c.args[0] + ": WARNING: " + std::to_string(bad) + " computed checksum" + (bad == 1 ? "" : "s") + " did NOT match\n";
    return bad || unreadable || status ? 1 : 0;
}

int c_md5sum(Cmd& c) { return sum_cmd(c, "md5"); }
int c_sha1sum(Cmd& c) { return sum_cmd(c, "sha1"); }
int c_sha256sum(Cmd& c) { return sum_cmd(c, "sha256"); }
int c_sha384sum(Cmd& c) { return sum_cmd(c, "sha384"); }
int c_sha512sum(Cmd& c) { return sum_cmd(c, "sha512"); }
int c_crc32(Cmd& c) { return sum_cmd(c, "crc32"); }

int c_cksum(Cmd& c) {
    std::string algo;
    std::vector<std::string> files;
    std::vector<std::string> rest = {c.args[0]};
    for (size_t i = 1; i < c.args.size(); i++) {
        const std::string& a = c.args[i];
        if ((a == "-a" || a == "--algorithm") && i + 1 < c.args.size()) { algo = c.args[++i]; continue; }
        if (starts_with(a, "--algorithm=")) { algo = a.substr(12); continue; }
        if (starts_with(a, "-a") && a.size() > 2) { algo = a.substr(2); continue; }
        rest.push_back(a);
        if (a == "-" || a.empty() || a[0] != '-') files.push_back(a);
    }
    if (!algo.empty() && algo != "crc") {
        if (algo == "sha2") algo = "sha256";
        if (algo != "md5" && algo != "sha1" && algo != "sha256" && algo != "sha384" && algo != "sha512")
            return c.fail("invalid argument '" + algo + "' for '--algorithm'");
        rest.insert(rest.begin() + 1, "--tag");
        c.args = rest;
        return sum_cmd(c, algo);
    }
    if (files.empty()) files.push_back("-");
    int status = 0;
    for (auto& f : files) {
        std::string d;
        if (!c.read_input(f, d)) { status = 1; continue; }
        c.out += std::to_string(posix_cksum(d)) + " " + std::to_string(d.size()) + (f == "-" ? "" : " " + f) + "\n";
    }
    return status;
}

}  // namespace

void sys_builtins(std::map<std::string, Builtin>& m) {
    m["date"] = c_date;
    m["sleep"] = c_sleep;
    m["timeout"] = c_timeout;
    m["uname"] = c_uname;
    m["id"] = c_id;
    m["groups"] = c_groups;
    m["logname"] = c_logname;
    m["nproc"] = c_nproc;
    m["free"] = c_free;
    m["uptime"] = c_uptime;
    m["ps"] = c_ps;
    m["arch"] = c_arch;
    m["tty"] = c_tty;
    m["stty"] = c_stty;
    m["tput"] = c_tput;
    m["clear"] = c_clear;
    m["reset"] = c_reset;
    m["md5sum"] = c_md5sum;
    m["sha1sum"] = c_sha1sum;
    m["sha256sum"] = c_sha256sum;
    m["sha384sum"] = c_sha384sum;
    m["sha512sum"] = c_sha512sum;
    m["crc32"] = c_crc32;
    m["cksum"] = c_cksum;
}

void sys_help(std::map<std::string, std::string>& h) {
    h["date"] = "date [-u] [-d DATE | -r FILE] [-I | -R] [+FORMAT]   show a date (\"@1700000000\", \"tomorrow 9:00\", \"2 days ago\")";
    h["sleep"] = "sleep N[smhd]...                   wait";
    h["timeout"] = "timeout DURATION CMD [ARGS]        stop a command that runs too long (exit 124)";
    h["uname"] = "uname [-asnrvmo]                   system name, firmware version";
    h["id"] = "id [-u|-g|-G] [-n]                 user and group (the console has one user)";
    h["nproc"] = "nproc                              CPU cores this app may use";
    h["free"] = "free [-b|-k|-m|-g|-h]              memory of the app";
    h["uptime"] = "uptime [-p|-s]                     time since the console started";
    h["ps"] = "ps [-ef|aux]                       the app, the shell and background jobs";
    h["md5sum"] = "md5sum [-c] [--tag] [FILE...]      MD5 checksums (also sha1sum sha256sum sha384sum sha512sum)";
    h["sha256sum"] = "sha256sum [-c] [--tag] [FILE...]   SHA-256 checksums; -c checks a list";
    h["cksum"] = "cksum [-a ALGO] [FILE...]          POSIX CRC and size";
    h["crc32"] = "crc32 [FILE...]                    CRC-32 checksums";
}

}  // namespace oc::nxsh
