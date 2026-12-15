// screenshot.hpp — pages captured by Chrome on the paired PC (host builds).
#pragma once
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

}  // namespace oc::screenshot
