// updater.hpp — finds the newest OpenCodeNX release on GitHub, downloads it
// and installs it over this copy (the same flow as TomoToolNX's updater).
//
// Check:    GET /repos/miiazertyy/OpenCodeNX/releases/latest; read the tag,
//           the notes and the OpenCodeNX.nro asset (URL, size, "sha256:…").
// Download: to "<this nro>.new.part", hashing as it arrives, picked up where
//           it stopped with a range request when the connection stalls (five
//           tries); then the size, the SHA-256 (when GitHub gives one) and
//           the NRO header are checked, and the file becomes "<this nro>.new".
// Install:  when the app closes: this copy becomes ".old", ".new" takes its
//           name, and with "Restart now" the loader starts it. The ".old"
//           copy is removed on the next start.
//
// The version comes from the release tag the build was made from (the
// Makefile takes APP_VERSION from the workflow). Any other build is a
// development build (0.0.0-dev, or CI's dev-<commit>): every release is newer than it.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "json.hpp"

namespace oc::updater {

constexpr const char* kRepo = "miiazertyy/OpenCodeNX";
constexpr const char* kAsset = "OpenCodeNX.nro";

enum class State {
    Idle,
    Checking,
    UpdateAvailable,   // a newer release exists
    NoUpdate,
    Error,
    Downloading,       // progress() goes 0 → 1
    Ready,             // downloaded and checked; installs when the app closes
};

struct Release {
    std::string version;   // "0.2.0" (no "v")
    std::string notes;     // Markdown, as written on GitHub
    std::string url;       // the asset's download URL ("" when not attached yet)
    std::string sha256;    // hex, from the asset's digest ("" when GitHub gave none)
    uint64_t size = 0;
};

const char* current_version();   // APP_VERSION
bool is_dev_build();
// True if version a is newer than b. A leading "v" and anything after the
// numbers are ignored ("0.2.0-beta" counts as 0.2.0).
bool version_greater(const std::string& a, const std::string& b);
// Reads GitHub's release object. False when it has no usable version.
bool parse_release(const Json& j, Release& out);
// Size, SHA-256 and the "NRO0" magic of a downloaded file.
bool verify_download(const std::string& vpath, const Release& r, std::string* why);
// For tests: where GitHub's API is ("https://api.github.com").
void set_api_base(const std::string& base);

// Background work (one worker thread at a time).
void start_check();
void start_download();       // "Update now" (checks again first if the release has no file yet)
void cancel();
// On exit: cancels and waits for the worker (a thread still running when the
// app closes its services would crash it). False if it did not stop in time.
bool shutdown(int timeout_ms = 3000);
State state();
Release latest();
std::string error();
float progress();
Json status_json();          // for the WebUI

// "Test the update": the whole way an update goes, without installing
// anything: the check, the download (picked up where it stopped if the
// connection stalls), its size, SHA-256 and NRO header, and renaming a file
// next to this copy as installing does. The test copy is removed after.
struct TestStep {
    bool ok = false;
    std::string text;
};
struct TestReport {
    bool running = false, done = false, ok = false;
    float progress = 0;   // the download, 0..1
    std::vector<TestStep> steps;
};
void start_test();
TestReport test_report();

// Where this copy lives, from argv[0] ("sdmc:/switch/OpenCodeNX/OpenCodeNX.nro").
void set_self_path(const std::string& argv0);
std::string self_path();     // virtual path
void clean_leftovers();      // .part/.new/.old from an earlier update
void request_restart();
bool restart_requested();
// Puts the downloaded copy in place of this one (call once nothing holds the
// file open). True when it did; with a restart requested the caller then
// asks the loader to start self_path().
bool finish_install();

}  // namespace oc::updater
