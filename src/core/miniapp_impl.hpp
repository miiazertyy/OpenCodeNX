// miniapp_impl.hpp: what the homebrew app runtime's script bindings share
// (miniapp.cpp, miniapp_lua.cpp, miniapp_js.cpp). Not for other code.
#pragma once

#include <chrono>
#include <string>
#include <string_view>
#include <vector>

#include "miniapp.hpp"

namespace oc::miniapp {

// A script engine: Lua or QuickJS.
struct Script {
    virtual ~Script() = default;
    // Runs the main file. err gets the message (with file and line).
    virtual bool run_main(const std::string& name, const std::string& src, std::string& err) = 0;
    // Calls a global function when the script defined it: with dt when
    // dt >= 0, without arguments otherwise.
    virtual bool call(const char* fn, double dt, std::string& err) = 0;
};
std::unique_ptr<Script> make_lua(Runtime::Impl& I);
std::unique_ptr<Script> make_js(Runtime::Impl& I);

// Parses a colour: 0xRRGGBB, 0xAARRGGBB, "#rgb", "#rrggbb", "#rrggbbaa".
uint32_t color_from_number(int64_t v);
bool color_from_string(std::string_view s, uint32_t& out);

struct Runtime::Impl {
    Runtime& rt;
    Info info;
    Files files;
    std::string storage_path;
    Json storage = Json::object();
    bool storage_dirty = false;
    double since_save = 0;
    std::string log;
    int log_lines = 0;
    std::unique_ptr<Script> script;
    bool dead = false;              // an error stopped it
    bool quit_asked = false;        // app.quit()
    std::chrono::steady_clock::time_point deadline;
    double time = 0;                // seconds of frames so far
    std::map<std::string, img::Image> images;

    // Input this frame.
    Pad pad, prev;
    uint32_t down = 0, up = 0;
    bool was_touching = false;
    int touch_start_x = 0, touch_start_y = 0;
    bool tap = false;
    int tap_x = 0, tap_y = 0;
    double held_for[4] = {0, 0, 0, 0};   // up, down, left, right: for repeats in menus
    double next_repeat[4] = {0, 0, 0, 0};
    uint32_t nav = 0;               // menu presses this frame, with repeats

    // The ui kit.
    struct Ui {
        int x = 64, top = 48, w = 1152, y = 48;
        int focus = 0, count = 0, prev_count = 0;
        int scroll = 0, want_top = -1, want_bottom = -1;
        bool act = false;
        int lr = 0;
        std::vector<std::string> lines;
    } ui;

    explicit Impl(Runtime& r) : rt(r) {}
    TtfFont& font(bool mono) { return mono ? rt.fonts_.mono : rt.fonts_.ui; }
    img::Surface& screen() { return rt.screen_; }
    bool out_of_time() const { return std::chrono::steady_clock::now() > deadline; }
    void print(const std::string& line);
    // A file of the app, by its path inside the app.
    const std::string* file(const std::string& path) const;

    // gfx
    int text(int x, int y, const std::string& s, int size, uint32_t color, bool mono, int max_w);
    int measure(const std::string& s, int size, bool mono);
    bool image(const std::string& path, int x, int y, int w, int h, int alpha, std::string& err);
    bool image_size(const std::string& path, int& w, int& h, std::string& err);

    // input
    bool is_down(uint32_t b) const { return down & b; }
    bool is_held(uint32_t b) const { return pad.held & b; }
    bool is_up(uint32_t b) const { return up & b; }

    // ui (indexes from 0)
    void ui_panel(int x, int y, int w);
    void ui_title(const std::string& s);
    void ui_text(const std::string& s, uint32_t color);
    bool ui_button(const std::string& s);
    bool ui_toggle(const std::string& s, bool v);
    double ui_slider(const std::string& s, double v, double lo, double hi, double step);
    int ui_choice(const std::string& s, const std::vector<std::string>& options, int index);
    std::string ui_input(const std::string& s, const std::string& value);
    void ui_space(int px) { ui.y += px; }
    void ui_separator();

    // storage
    const Json* storage_get(const std::string& key) const { return storage.find(key); }
    void storage_set(const std::string& key, Json v);
    void storage_remove(const std::string& key);
    void save();

    // http
    struct Reply { long status = 0; std::string body, error; };
    Reply http(const std::string& method, const std::string& url, const std::string& body, const std::string& type);

private:
    int widget(int h, bool& focused, bool& activated, bool focusable = true);
    void box(int top, int h, bool focused);
};

}  // namespace oc::miniapp
