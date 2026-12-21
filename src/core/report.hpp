// report.hpp — the report for help: one zip with every OpenCodeNX log, the
// console's newest Atmosphère crash and fatal reports, and report.txt (what
// made it, the versions, memory, the sysmodules and overlays on the SD card,
// and what's in the zip). The app, the WebUI and the sysmodule's console page
// (the app closed) all make it the same way, into <data>/logs/report.zip.
//
// Nothing secret goes in: no config.json, auth.json, devices.json or chats.
// It needs only stdio, so the sysmodule (no zlib, no exceptions) builds it
// too: there the entries are stored, elsewhere deflated (unless
// OC_REPORT_STORED is defined).
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace oc {
class Engine;
}

namespace oc::report {

struct Options {
    std::string data_dir;     // real path of OpenCodeNX's folder (/switch/OpenCodeNX)
    std::string sd_root;      // real path of the SD card's root ("" on the console: "/atmosphere/...")
    std::string out;          // real path of the zip to write (<data>/logs/report.zip)
    std::string made_by;      // "the app, OpenCodeNX 1.4.0"
    std::string info;         // more lines for report.txt (versions, memory, status)
    int64_t now = 0;          // Unix time, 0 when the clock isn't known
    // The name of a program (a game) from its id ("0100ABF008968000"), or "".
    std::function<std::string(const std::string&)> name_of;
};

struct Result {
    bool ok = false;
    std::string error;
    uint64_t size = 0;                    // the zip's size
    std::vector<std::string> files;       // the names in the zip
};

Result write(const Options& o);

// "opencodenx-report-20261221-1403.zip" (the name a browser saves it as).
std::string download_name(int64_t now);

// Names of well-known sysmodules by program id (upper-case hex), or "".
const char* known_name(const std::string& id);

#ifndef OC_REPORT_STORED
// The app's report (report_app.cpp): its facts, the console's, and the
// sysmodule's status. by: "the app" or "the WebUI".
// One at a time: the app's menu and a phone that scanned its QR code can ask
// together. `zip` gets the file's bytes, read back before the next one starts.
Result make(Engine& e, const std::string& by, std::string* zip = nullptr);
#endif

}  // namespace oc::report
