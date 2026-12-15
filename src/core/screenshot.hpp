// screenshot.hpp — pages captured by Chrome on the paired PC (host builds).
#pragma once
#include <functional>
#include <string>
#include <vector>

namespace oc::screenshot {

struct Options {
    std::string url;
    std::vector<std::string> cookies;   // curl's cookie-file lines
    int width = 1280, height = 720;
    bool full_page = false;
    int wait_ms = 800;           // after the load event, for late rendering
    int timeout_ms = 45000;
    std::string user_agent, chrome;   // chrome: its path ("" finds one)
};

// Chrome, Chromium, Edge or Brave on this PC ("" when there is none).
std::string find_chrome();
// The page as a PNG, or false with err.
bool capture(const Options& o, std::string& png, std::string& err);
// `opencodenx screenshot URL --out FILE ...`
int main_command(const std::vector<std::string>& args);

// A Chrome window the user works in (a sign-in, a captcha): it opens `url`
// with `cookies`, and ends when a page's URL starts with `until`, when the
// user closes it, or at the timeout. The cookies it then has come back.
struct ShowOptions {
    std::string url, until;
    std::vector<std::string> cookies;   // curl's cookie-file lines
    int timeout_ms = 600000;            // 0: no limit
    int width = 1100, height = 800;
    bool headless = false;              // tests: no window
    std::string user_agent, chrome;
    std::function<bool()> cancelled;
};
struct ShowResult {
    std::string ended;                  // "until", "closed", "timeout", "cancelled"
    std::string final_url;
    std::vector<std::string> cookies;   // curl's cookie-file lines
};
bool show(const ShowOptions& o, ShowResult& out, std::string& err);
// `opencodenx show URL [--until PREFIX] [--cookies-out FILE] ...`
int show_command(const std::vector<std::string>& args);

}  // namespace oc::screenshot
