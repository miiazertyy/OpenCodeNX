// miniapp.hpp: the homebrew apps the agent writes in Lua or JavaScript.
//
// An app's sources sit next to its .nro: /switch/<id>/source holds app.json
// ({"name", "author", "version", "main": "main.lua" or "main.js",
// "description"}) and its scripts and PNG images, and the build is
// /switch/<id>/<id>.nro, a homebrew app like any other (the homebrew menu
// shows it). It draws a 1280x720 screen with `gfx`, reads the controller and
// the touch screen with `input`, builds menus with the `ui` kit, keeps data
// with `storage` (/config/<id>/storage.json) and fetches with `http`. The
// `homebrew` tool makes, runs (without a screen, to look at the picture) and
// builds them; the .nro is a copy of OpenCodeNX's that starts straight into
// the app.
//
// The screen is drawn by the program (image.hpp, ttf.hpp), so the same
// code runs in the app, in tools and in tests.
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "image.hpp"
#include "json.hpp"
#include "ttf.hpp"

namespace oc::miniapp {

constexpr int kWidth = 1280, kHeight = 720;

// The controller, as bits.
enum : uint32_t {
    B_A = 1u << 0, B_B = 1u << 1, B_X = 1u << 2, B_Y = 1u << 3, B_L = 1u << 4, B_R = 1u << 5,
    B_ZL = 1u << 6, B_ZR = 1u << 7, B_PLUS = 1u << 8, B_MINUS = 1u << 9, B_LEFT = 1u << 10,
    B_UP = 1u << 11, B_RIGHT = 1u << 12, B_DOWN = 1u << 13, B_LSTICK = 1u << 14, B_RSTICK = 1u << 15,
};
// "a", "left", "zl"... (0 when unknown).
uint32_t button_bit(const std::string& name);
std::string button_names(uint32_t bits);

struct Pad {
    uint32_t held = 0;          // down now; pressed and released are worked out
    float lx = 0, ly = 0, rx = 0, ry = 0;   // sticks, -1..1, up is positive
    bool touching = false;
    int tx = 0, ty = 0;         // touch position in screen pixels
};

struct Info {
    std::string id, name, author = "OpenCodeNX", version = "1.0.0", description, main = "main.lua";
    std::string dir;            // its sources (empty for a built one)
    std::string nro;            // where it builds: /switch/<id>/<id>.nro
    std::string lang() const;   // "lua" or "js"
    std::string storage() const;   // /config/<id>/storage.json
};

// An app's files: path inside the app -> bytes.
using Files = std::map<std::string, std::string>;

std::string apps_root();   // /switch
bool read_info(const std::string& dir, Info& out, std::string* err = nullptr);
// The apps with sources in root/<id>/source.
std::vector<Info> list(const std::string& root);
// The app's sources from an id, a name, a folder or its .nro.
bool find(const std::string& root, const std::string& cwd, const std::string& what, Info& out, std::string* err);
bool load_files(const std::string& dir, Files& out, std::string* err = nullptr);
// The id a new app called name gets: a folder in root no other app has.
std::string new_id(const std::string& root, const std::string& name);
// A new app from a template, in root/<id>/source (a folder no other app has).
bool create(const std::string& root, const std::string& name, const std::string& lang, Info& out, std::string* err);

// Fonts: the system's (the console's shared fonts, added by the app at
// start) and JetBrains Mono from the romfs.
void add_system_font(const void* data, size_t size);
struct Fonts {
    TtfFont ui, mono;
};
std::unique_ptr<Fonts> make_fonts();   // one per thread that draws

class Runtime {
public:
    explicit Runtime(Fonts& fonts);
    ~Runtime();
    Runtime(const Runtime&) = delete;
    Runtime& operator=(const Runtime&) = delete;

    // Runs the main script and init(). False (and err) when it fails to
    // load; a later error is shown on the screen and kept in error().
    bool start(const Info& info, Files files, const std::string& storage_path, std::string* err);
    // One frame: update(dt), then draw() on a cleared screen.
    void frame(const Pad& pad, double dt);
    void stop();   // saves storage

    const img::Surface& screen() const { return screen_; }
    bool quit_requested() const { return quit_; }
    const std::string& error() const { return error_; }
    std::string take_log();
    // What the ui kit drew in the last frame, a line per widget ("> " marks
    // the focused one), for a model that reads the screen as text.
    std::string ui_text() const;
    uint64_t frames() const { return frames_; }

    // Text entry for ui.input (the console's keyboard); answers false when
    // there is none.
    std::function<bool(const std::string& title, const std::string& initial, std::string& out)> keyboard;
    // How long one frame's scripts may run before they are stopped.
    double frame_budget_s = 3;
    // False: storage is read but never written (a trial run).
    bool save_storage = true;
    // A note at the bottom for the first seconds: how to go back.
    bool show_hint = false;
    // Asked before each http request (a tool asks the user); allowed when unset.
    std::function<bool(const std::string& method, const std::string& url, std::string* why)> net_check;

    struct Impl;

private:
    Fonts& fonts_;
    img::Surface screen_;
    std::unique_ptr<Impl> impl_;
    bool quit_ = false;
    std::string error_;
    uint64_t frames_ = 0;
    friend struct Impl;
};

// ── The .nro ──
// base_nro: OpenCodeNX's own .nro. The copy keeps its code and romfs (not the
// Python it carries), gets the app's name, author, version and icon
// (icon.png or icon.jpg in the app, else one drawn from its name), and
// carries the app's files.
bool build_nro(const std::string& base_nro, const Info& info, const Files& files, const std::string& out_vpath,
               std::string* err);
// True for an .nro built here (it carries an app).
bool carries_app(const std::string& nro_vpath);
// Starts an .nro when OpenCodeNX quits; one built here comes back after.
bool launch(const std::string& nro_vpath, std::string* err);
// The app a built .nro carries (false for OpenCodeNX itself).
bool bundled(const std::string& nro_vpath, Info& info, Files& files);
// A 256x256 icon for the app.
img::Image make_icon(const Info& info, const Files& files, Fonts& fonts);

}  // namespace oc::miniapp
