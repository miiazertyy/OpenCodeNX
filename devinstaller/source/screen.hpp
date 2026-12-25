// screen.hpp: the Dev Installer's screen in OpenCode's look: its dark theme,
// JetBrains Mono, the OpenCode wordmark, square panels with a bar on the
// left and key hints along the bottom. It's drawn into a picture without a
// GPU (oc::img::Surface), so the host tests draw it too.
#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "../../src/core/image.hpp"
#include "../../src/core/ttf.hpp"

namespace devinstaller {

struct View {
    std::string version;   // this installer's
    std::string status;    // under the logo: what it's doing now
    // The newest build of main, once GitHub said.
    std::string build;     // "dev-bb06336"
    std::string checks;    // "passed", "failed", "still running", ...
    std::vector<std::pair<std::string, std::string>> rows;   // label, value
    // A download under way ("" for none).
    std::string task;
    uint64_t done = 0, total = 0;
    double rate = 0;       // bytes a second
    enum Kind { Info, Ok, Warn, Error };
    struct Note { Kind kind; std::string text; };
    std::vector<Note> notes;
    std::vector<std::pair<std::string, std::string>> keys;   // {"A", "Install"}
    // Asking for a GitHub token: the steps, the page's address and its QR code.
    struct Ask {
        bool on = false;
        std::string why;            // what led here ("" the first time)
        std::string url;            // the page on the local network ("" without one)
        int qr = 0;                 // the QR code's modules a side (0: none)
        std::vector<uint8_t> mods;  // qr * qr, 1 for dark
        std::string result;         // the last try's answer
        bool ok = false;
    } ask;
};

struct Fonts {
    oc::TtfFont regular, bold;
};

void draw(oc::img::Surface& s, Fonts& f, const View& v);

}  // namespace devinstaller
