// app_util.hpp — small helpers app.cpp and app_menus.cpp share (each file
// keeps its own copy: they're in an unnamed namespace).
#pragma once

#include <cstdio>
#include <string>

#include "app.hpp"
#include "core/i18n.hpp"
#include "core/util.hpp"

namespace oc::ui {

namespace {

constexpr const char* kVersion = APP_VERSION;

inline std::string fmt_tokens(int64_t n) {
    char b[32];
    if (n >= 1000000) snprintf(b, sizeof b, "%.1fM", n / 1e6);
    else if (n >= 1000) snprintf(b, sizeof b, "%.1fK", n / 1e3);
    else snprintf(b, sizeof b, "%lld", (long long)n);
    return b;
}

inline std::string fmt_cost(double c) {
    char b[32];
    snprintf(b, sizeof b, c > 0 && c < 0.01 ? "$%.4f" : "$%.2f", c);
    return b;
}

inline std::string fmt_duration(int64_t ms) {
    char b[32];
    if (ms < 60000) snprintf(b, sizeof b, "%.1fs", ms / 1000.0);
    else snprintf(b, sizeof b, "%lldm %llds", (long long)(ms / 60000), (long long)(ms / 1000 % 60));
    return b;
}

inline std::string ago(int64_t ms) {
    int64_t s = std::max<int64_t>(0, (now_ms() - ms) / 1000);
    if (s < 60) return T("just now");
    if (s < 3600) return T("{0} min ago", {std::to_string(s / 60)});
    if (s < 86400) return T("{0} h ago", {std::to_string(s / 3600)});
    return count_text((size_t)(s / 86400), T("{0} day ago"), T("{0} days ago"));
}

inline std::string capitalize(std::string s) {
    if (!s.empty() && s[0] >= 'a' && s[0] <= 'z') s[0] = (char)(s[0] - 32);
    return s;
}

inline std::string first_line(const std::string& s) {
    size_t e = s.find('\n');
    return e == std::string::npos ? s : s.substr(0, e);
}

inline std::string shorten(const std::string& s, size_t max_bytes) {
    std::string one = first_line(s);
    if (one.size() <= max_bytes) return one;
    return utf8_truncate(one, max_bytes) + "…";
}

inline void pop_utf8(std::string& s) {
    if (s.empty()) return;
    size_t i = s.size() - 1;
    while (i > 0 && ((unsigned char)s[i] & 0xC0) == 0x80) i--;
    s.erase(i);
}

inline Run run(const std::string& text, uint32_t fg, uint8_t style = 0) {
    Run r;
    r.text = text;
    r.fg = fg;
    r.style = style;
    return r;
}

}  // namespace

}  // namespace oc::ui
