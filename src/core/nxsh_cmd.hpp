// nxsh_cmd.hpp — helpers the built-in commands share (option parsing, regular
// expressions, sizes), defined in nxsh_builtins.cpp.
#pragma once
#include <cstdint>
#include <ctime>
#include <map>
#include <regex>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "nxsh.hpp"

namespace oc::nxsh {

// Minimal getopt: flags may be combined (-la); options listed in `with_value`
// take a value (-n 5 / -n5). "--" ends options. Long options are kept as-is
// in `longs` ("--max-time=5" → {"max-time", "5"}).
struct Opts {
    std::set<char> flags;
    std::map<char, std::string> vals;
    std::vector<std::pair<std::string, std::string>> longs;
    std::vector<std::string> ops;
    bool has(char c) const { return flags.count(c) > 0; }
    std::string val(char c, const std::string& def = "") const {
        auto it = vals.find(c);
        return it == vals.end() ? def : it->second;
    }
    bool has_long(const std::string& n) const {
        for (auto& l : longs) if (l.first == n) return true;
        return false;
    }
    std::string long_val(const std::string& n, const std::string& def = "") const {
        for (auto& l : longs) if (l.first == n) return l.second;
        return def;
    }
};
Opts getopts(const std::vector<std::string>& args, const char* with_value, const std::vector<std::string>& long_with_value = {});

std::string fmt_time(int64_t sec);                 // 2026-12-06 14:02, local time
std::string size_str(uint64_t n, bool human);
uint64_t parse_size(const std::string& s);         // 10K 2M 1G (powers of 1024)
std::string bre_to_ecma(const std::string& p);     // GNU basic regex → ECMAScript
bool make_regex(const std::string& pat, bool extended, bool icase, bool word, bool fixed, std::regex& re, std::string& err);
std::string unescape(const std::string& s);        // \n \t \\ \e \0 \a
// What the command has printed so far goes to its destination now, so that
// what comes next (its stderr, or the output of a command it runs) lands
// after it, as with a real process. Returns where to write from here on.
std::string& live_out(Cmd& c);
void live_err(Cmd& c, const std::string& s);   // stderr, right now

// Dates (nxsh_sys.cpp). The console's time zone unless utc.
void broken_down(int64_t t, bool utc, struct tm& out, int& offset);
// GNU date's formats: strftime's, plus %N %s %:z %-d %_d %^a and widths.
std::string format_date(const std::string& fmt, int64_t t, long nsec, bool utc);
// GNU date -d: "@1700000000", "2024-01-02 10:00", "tomorrow", "next friday",
// "3 days ago", "Jan 5 2024 3pm UTC" and the like.
bool parse_date(const std::string& s, int64_t now, bool utc, int64_t& out);
// Seconds since 1970 of a UTC date and time (timegm, which the console lacks).
int64_t utc_seconds(int64_t y, int64_t mo, int64_t d, int64_t h, int64_t mi, int64_t s);
// fnmatch, ignoring case when asked (the console's fnmatch has no FNM_CASEFOLD).
bool fnmatch_case(const std::string& pat, const std::string& s, bool icase, int flags = 0);
// Records of a text split at `sep` (without it); a last record without one counts.
void split_records(const std::string& d, char sep, std::vector<std::string>& out);

}  // namespace oc::nxsh
