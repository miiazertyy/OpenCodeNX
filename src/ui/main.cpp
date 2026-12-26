// main.cpp — the console app: the Switch NRO entry point, and a desktop
// preview of the same interface (keyboard/mouse/gamepad, plus a headless
// --screenshot mode used for documentation and CI).
#include <SDL.h>
#include <SDL_ttf.h>
#include <zlib.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#ifdef __SWITCH__
#include <switch.h>
#else
#include <climits>
#include <csignal>
#include <unistd.h>
#endif

#include "app.hpp"
#include "miniapp_screen.hpp"
#ifndef __SWITCH__
#include "bench.hpp"
#include "tour.hpp"
#endif
#include "core/console_ctl.hpp"
#include "core/i18n.hpp"
#include "core/lang.hpp"
#include "core/engine.hpp"
#include "core/miniapp.hpp"
#include "core/updater.hpp"
#include "core/http.hpp"
#include "core/util.hpp"
#include "core/vfs.hpp"
#include "platform/platform.hpp"
#include "server/agentd.hpp"
#include "server/server.hpp"
#include "server/ftp_server.hpp"
#include "core/mtp.hpp"
#include "core/hekate.hpp"

#ifndef APP_VERSION
#define APP_VERSION "0.1.0"
#endif

using namespace oc;
using namespace oc::ui;

namespace {

const char* kDataDir = "/switch/OpenCodeNX";

#ifndef __SWITCH__
bool file_exists(const std::string& p) {
    FILE* f = fopen(p.c_str(), "rb");
    if (!f) return false;
    fclose(f);
    return true;
}

// Writes an ARGB8888 buffer as a PNG (zlib-compressed, RGB).
bool write_png(const std::string& path, const uint32_t* px, int w, int h, int pitch_px) {
    std::string raw;
    raw.reserve((size_t)(w * 3 + 1) * (size_t)h);
    for (int y = 0; y < h; y++) {
        raw.push_back(0);
        for (int x = 0; x < w; x++) {
            uint32_t c = px[(size_t)y * (size_t)pitch_px + (size_t)x];
            raw.push_back((char)((c >> 16) & 0xff));
            raw.push_back((char)((c >> 8) & 0xff));
            raw.push_back((char)(c & 0xff));
        }
    }
    uLongf zlen = compressBound((uLong)raw.size());
    std::string z(zlen, '\0');
    if (compress2((Bytef*)&z[0], &zlen, (const Bytef*)raw.data(), (uLong)raw.size(), 6) != Z_OK) return false;
    z.resize(zlen);
    std::string out = "\x89PNG\r\n\x1a\n";
    auto be32 = [](std::string& s, uint32_t v) {
        s.push_back((char)(v >> 24));
        s.push_back((char)(v >> 16));
        s.push_back((char)(v >> 8));
        s.push_back((char)v);
    };
    auto chunk = [&](const char* type, const std::string& data) {
        be32(out, (uint32_t)data.size());
        std::string td = std::string(type, 4) + data;
        out += td;
        be32(out, crc32_update(0, td.data(), td.size()));
    };
    std::string ihdr;
    be32(ihdr, (uint32_t)w);
    be32(ihdr, (uint32_t)h);
    ihdr += std::string("\x08\x02\x00\x00\x00", 5);
    chunk("IHDR", ihdr);
    chunk("IDAT", z);
    chunk("IEND", "");
    FILE* f = fopen(path.c_str(), "wb");
    if (!f) return false;
    bool ok = fwrite(out.data(), 1, out.size(), f) == out.size();
    fclose(f);
    return ok;
}
#endif

// Repeats a held direction like a keyboard does.
struct Repeat {
    int64_t since = 0, last = 0;
    bool fire(bool held, int64_t now) {
        if (!held) { since = 0; return false; }
        if (since == 0) { since = last = now; return true; }
        if (now - since > 380 && now - last > 70) { last = now; return true; }
        return false;
    }
};

}  // namespace

#ifdef __SWITCH__
// ─── Nintendo Switch ─────────────────────────────────────────────────────────

// How far the last exit got, one line a step, so a crash on the way out says
// where it happened (sdmc:/switch/OpenCodeNX/logs/exit.log).
static void exit_log(const std::string& step, bool first = false) {
    std::string path = std::string("sdmc:") + kDataDir + "/logs/exit.log";
    FILE* f = fopen(path.c_str(), first ? "w" : "a");
    if (!f) return;
    fprintf(f, "%lld %s\n", (long long)(now_us() / 1000), step.c_str());
    fclose(f);
}

static bool swkbd_input(const std::string& title, const std::string& initial, bool multiline, bool secret, std::string& out) {
    SwkbdConfig kbd;
    if (R_FAILED(swkbdCreate(&kbd, 0))) return false;
    swkbdConfigMakePresetDefault(&kbd);
    if (secret) swkbdConfigMakePresetPassword(&kbd);
    std::string header = utf8_truncate(title, 120);
    swkbdConfigSetHeaderText(&kbd, header.c_str());
    swkbdConfigSetGuideText(&kbd, multiline ? T("@file to attach · /command · !shell") : "");
    swkbdConfigSetInitialText(&kbd, initial.c_str());
    swkbdConfigSetStringLenMax(&kbd, 2000);
    if (multiline) swkbdConfigSetTextDrawType(&kbd, SwkbdTextDrawType_Box);
    std::vector<char> buf(8192, 0);
    Result rc = swkbdShow(&kbd, buf.data(), buf.size());
    swkbdClose(&kbd);
    if (R_FAILED(rc)) return false;
    out = buf.data();
    return true;
}

// A homebrew app's controller, touch screen and keyboard on the console.
static MiniappHost switch_host(SDL_Renderer* ren, PadState& pad) {
    MiniappHost h;
    h.ren = ren;
    h.poll = [&pad](miniapp::Pad& p) {
        if (!appletMainLoop() || platform::exit_requested()) return false;
        padUpdate(&pad);
        u64 held = padGetButtons(&pad);
        struct Map { u64 mask; uint32_t bit; };
        const Map maps[] = {{HidNpadButton_A, miniapp::B_A},         {HidNpadButton_B, miniapp::B_B},
                            {HidNpadButton_X, miniapp::B_X},         {HidNpadButton_Y, miniapp::B_Y},
                            {HidNpadButton_L, miniapp::B_L},         {HidNpadButton_R, miniapp::B_R},
                            {HidNpadButton_ZL, miniapp::B_ZL},       {HidNpadButton_ZR, miniapp::B_ZR},
                            {HidNpadButton_Plus, miniapp::B_PLUS},   {HidNpadButton_Minus, miniapp::B_MINUS},
                            {HidNpadButton_Left, miniapp::B_LEFT},   {HidNpadButton_Up, miniapp::B_UP},
                            {HidNpadButton_Right, miniapp::B_RIGHT}, {HidNpadButton_Down, miniapp::B_DOWN},
                            {HidNpadButton_StickL, miniapp::B_LSTICK}, {HidNpadButton_StickR, miniapp::B_RSTICK}};
        for (const auto& m : maps)
            if (held & m.mask) p.held |= m.bit;
        HidAnalogStickState ls = padGetStickPos(&pad, 0), rs = padGetStickPos(&pad, 1);
        p.lx = ls.x / 32767.0f;
        p.ly = ls.y / 32767.0f;
        p.rx = rs.x / 32767.0f;
        p.ry = rs.y / 32767.0f;
        HidTouchScreenState ts = {};
        if (hidGetTouchScreenStates(&ts, 1) && ts.count > 0) {
            p.touching = true;
            p.tx = (int)ts.touches[0].x;
            p.ty = (int)ts.touches[0].y;
        }
        platform::haptic_update(now_ms());
        return true;
    };
    h.keyboard = [](const std::string& title, const std::string& initial, std::string& out) {
        return swkbd_input(title, initial, false, false, out);
    };
    h.hidden = [] { return platform::in_background(); };
    return h;
}

// A USB keyboard read through hid, for CPU drawing (SDL isn't running then
// to turn it into events): US layout, with SDL's keys and a repeat.
struct HidKeys {
    HidKeyboardState prev = {};
    int repeat_key = -1;
    int64_t repeat_at = 0;
};

static void hid_keyboard(App& app, HidKeys& k, int64_t now) {
    HidKeyboardState st = {};
    if (!hidGetKeyboardStates(&st, 1)) return;
    bool shift = (st.modifiers & HidKeyboardModifier_Shift) != 0, ctrl = (st.modifiers & HidKeyboardModifier_Control) != 0;
    bool caps = (st.modifiers & HidKeyboardModifier_CapsLock) != 0;
    auto press = [&](int key) {
        if (key == HidKeyboardKey_Backspace) app.key_backspace();
        else if (key == HidKeyboardKey_Return || key == HidKeyboardKey_NumPadEnter) app.key_enter(shift);
        else if (key == HidKeyboardKey_LeftArrow) app.key_edit(0, shift, ctrl);
        else if (key == HidKeyboardKey_RightArrow) app.key_edit(1, shift, ctrl);
        else if (key == HidKeyboardKey_Home) app.key_edit(2, shift, false);
        else if (key == HidKeyboardKey_End) app.key_edit(3, shift, false);
        else if (key == HidKeyboardKey_Delete) app.key_edit(4, false, false);
        else if (ctrl && key == HidKeyboardKey_Z) app.key_edit(5, false, false);
        else if (ctrl && key == HidKeyboardKey_Y) app.key_edit(6, false, false);
        else if (ctrl && key == HidKeyboardKey_A) app.key_edit(7, false, false);
        else if (ctrl && key == HidKeyboardKey_S) app.key_edit(8, false, false);
        else if (key == HidKeyboardKey_Tab) app.key_edit(9, shift, false);
        else if (key == HidKeyboardKey_UpArrow) app.key_edit(10, shift, false);
        else if (key == HidKeyboardKey_DownArrow) app.key_edit(11, shift, false);
        else if (!ctrl) {
            char c = 0;
            if (key >= HidKeyboardKey_A && key <= HidKeyboardKey_Z) c = (char)((shift != caps ? 'A' : 'a') + (key - HidKeyboardKey_A));
            else if (key >= HidKeyboardKey_D1 && key <= HidKeyboardKey_D0) {
                static const char plain[] = "1234567890", up[] = "!@#$%^&*()";
                c = (shift ? up : plain)[key - HidKeyboardKey_D1];
            } else {
                static const struct { int key; char plain, up; } punct[] = {
                    {HidKeyboardKey_Space, ' ', ' '},        {HidKeyboardKey_Minus, '-', '_'},
                    {HidKeyboardKey_Plus, '=', '+'},         {HidKeyboardKey_OpenBracket, '[', '{'},
                    {HidKeyboardKey_CloseBracket, ']', '}'}, {HidKeyboardKey_Pipe, '\\', '|'},
                    {HidKeyboardKey_Semicolon, ';', ':'},    {HidKeyboardKey_Quote, '\'', '"'},
                    {HidKeyboardKey_Backquote, '`', '~'},    {HidKeyboardKey_Comma, ',', '<'},
                    {HidKeyboardKey_Period, '.', '>'},       {HidKeyboardKey_Slash, '/', '?'}};
                for (const auto& p : punct)
                    if (p.key == key) c = shift ? p.up : p.plain;
            }
            if (c) app.text_input(std::string(1, c));
        }
    };
    int newest = -1;
    for (int key = HidKeyboardKey_A; key <= HidKeyboardKey_NumPadEnter; key++)
        if (hidKeyboardStateGetKey(&st, (HidKeyboardKey)key) && !hidKeyboardStateGetKey(&k.prev, (HidKeyboardKey)key)) {
            press(key);
            newest = key;
        }
    if (newest >= 0) {
        k.repeat_key = newest;
        k.repeat_at = now + 400;
    } else if (k.repeat_key >= 0 && hidKeyboardStateGetKey(&st, (HidKeyboardKey)k.repeat_key)) {
        if (now >= k.repeat_at) {
            press(k.repeat_key);
            k.repeat_at = now + 40;
        }
    } else {
        k.repeat_key = -1;
    }
    k.prev = st;
}

int main(int argc, char** argv) {
    romfsInit();
    platform::init();
    plInitialize(PlServiceType_User);
    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    PadState pad;
    padInitializeDefault(&pad);
    hidInitializeTouchScreen();
    hidInitializeKeyboard();

    vfs::set_root("sdmc:");
    vfs::set_romfs("romfs:");
    vfs::set_home(kDataDir);
    http::global_init();
    http::set_user_agent(std::string("OpenCodeNX/") + APP_VERSION);
    updater::set_self_path(argc > 0 ? argv[0] : "");
    updater::clean_leftovers();

    // SDL2 draws on the GPU; with "renderer": "cpu" the UI is drawn into the
    // framebuffer instead, and SDL's window (with its graphics stack) never opens.
    SDL_Window* win = nullptr;
    SDL_Renderer* ren = nullptr;
    auto open_sdl = [&] {
        if (ren) return;
        SDL_Init(SDL_INIT_VIDEO);
        win = SDL_CreateWindow("OpenCodeNX", 0, 0, 1280, 720, 0);
        ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    };
    TTF_Init();

    // The console's fonts, for the apps the agent builds.
    const PlSharedFontType font_types[] = {PlSharedFontType_Standard, PlSharedFontType_ChineseSimplified,
                                           PlSharedFontType_ExtChineseSimplified, PlSharedFontType_ChineseTraditional,
                                           PlSharedFontType_KO, PlSharedFontType_NintendoExt};
    for (auto t : font_types) {
        PlFontData fd;
        if (R_SUCCEEDED(plGetSharedFontByType(&fd, t))) miniapp::add_system_font(fd.address, fd.size);
    }
    // An .nro the agent built is that app, and only that. Started from
    // OpenCodeNX (--return PATH), it goes back there when it quits.
    miniapp::Info solo;
    miniapp::Files solo_files;
    bool standalone = miniapp::bundled(updater::self_path(), solo, solo_files);
    if (standalone) {
        open_sdl();
        MiniappHost host = switch_host(ren, pad);
        run_miniapp(host, solo, std::move(solo_files), solo.storage());
        for (int i = 1; i + 1 < argc; i++) {
            std::string back = argv[i + 1];
            if (back.size() > 1 && back.front() == '"' && back.back() == '"') back = back.substr(1, back.size() - 2);
            if (std::string(argv[i]) == "--return" && vfs::is_file(back)) platform::launch_nro(back, "", nullptr);
        }
    }

    // Everything that runs threads lives in this block, and is stopped and
    // destroyed before the system services close (as TomoToolNX does): a
    // thread still running then crashes the app on its way out, and the
    // console says the software was closed because an error occurred.
    if (!standalone) {
        Engine eng;
        std::string err;
        eng.init(kDataDir, "/", &err);
        // Console control is on by default, and its sysmodule follows the app's updates.
        platform::spawn_thread([&eng] { console::startup(eng); }, 128 * 1024);
        if (eng.config().autoupdate && platform::online()) updater::start_check();
        if (eng.config().models_refresh && platform::online()) eng.start_catalog_refresh();

        // Packed with Brotli, or gzip where the build had no brotli tool.
        auto bundled = [](const std::string& p) { return FontSource{vfs::is_file(p + ".br") ? p + ".br" : p + ".gz"}; };
        // No italic: the NRO leaves JetBrains Mono Italic out for room, and
        // Regular is slanted instead (Gfx::set_size).
        FontSource regular = bundled("romfs:/fonts/JetBrainsMono-Regular.ttf"), bold = bundled("romfs:/fonts/JetBrainsMono-Bold.ttf"),
                   italic;
        std::vector<FontSource> fallbacks;
        const PlSharedFontType types[] = {PlSharedFontType_Standard, PlSharedFontType_ChineseSimplified,
                                          PlSharedFontType_ExtChineseSimplified, PlSharedFontType_ChineseTraditional,
                                          PlSharedFontType_KO, PlSharedFontType_NintendoExt};
        for (auto t : types) {
            PlFontData fd;
            if (R_SUCCEEDED(plGetSharedFontByType(&fd, t))) {
                FontSource s;
                s.data = fd.address;
                s.size = fd.size;
                s.chinese = t == PlSharedFontType_ChineseSimplified || t == PlSharedFontType_ExtChineseSimplified ||
                            t == PlSharedFontType_ChineseTraditional;
                fallbacks.push_back(s);
            }
        }
        bool cpu = eng.config().renderer == "cpu";
        Framebuffer fb = {};
        if (cpu) {
            if (R_SUCCEEDED(framebufferCreate(&fb, nwindowGetDefault(), 1280, 720, PIXEL_FORMAT_RGBA_8888, 2)))
                framebufferMakeLinear(&fb);
            else
                cpu = false;   // SDL2 then
        }
        if (!cpu) open_sdl();
        HidKeys keys;
        // A frame drawn by the CPU: into the framebuffer's next buffer, shown
        // at framebufferEnd. Returns the microseconds spent waiting for it.
        Gfx gfx;
        auto begin_frame = [&]() -> int64_t {
            int64_t t0 = now_us();
            u32 stride = 0;
            void* px = framebufferBegin(&fb, &stride);
            gfx.set_canvas(Canvas{(uint32_t*)px, 1280, 720, (int)(stride / 4)});
            return now_us() - t0;
        };

        int base_px = 20;
        auto init_gfx = [&](int px, const FontSource& r, const FontSource& b, const FontSource& i) {
            return cpu ? gfx.init(Canvas{nullptr, 1280, 720, 1280}, px, r, b, i, fallbacks, &err)
                       : gfx.init(ren, px, r, b, i, fallbacks, &err);
        };
        gfx.set_chinese(lang::resolve(eng.config().menu_language) == "zh");
        if (!init_gfx((int)(base_px * eng.config().font_scale), regular, bold, italic)) {
            // Without romfs fonts, use the system font for everything.
            if (!fallbacks.empty()) init_gfx(base_px, fallbacks[0], fallbacks[0], fallbacks[0]);
        }

        Server srv(eng);
        // What happens to the WebUI's port when it stops working (the
        // network went down or came back), for reports.
        srv.note = [](const std::string& line) { agentd::log_line(std::string(kDataDir) + "/logs/server.log", line); };
        bool port = !eng.config().server_enabled || srv.start(eng.config().server_port, eng.config().server_password, &err);
        // A task cut off when OpenCodeNX (or the chat agent, which let go of
        // the port just now) closed carries on; after the agent's restart,
        // hekate_ipl.ini goes back as it was (if the sysmodule hasn't).
        if (platform::is_switch()) oc::hekate::restore_ini();
        eng.resume_saved(30 * 60, port);
        int64_t noted = 0;   // when the turns at work were noted, should it be ended without a word

        App app(eng, &srv, gfx, 1280, 720);
        app.set_base_font_px(base_px);
        app.set_keyboard(swkbd_input);
        app.set_osk_allowed(true);
        if (!eng.config().errors.empty()) app.toast("Config: " + eng.config().errors[0], 0xf5a742);

        Repeat rep_up, rep_down, rep_left, rep_right;
        bool touching = false;
        int touch_x = 0, touch_y = 0;

        AppletFocusState focus = appletGetFocusState();
        while (appletMainLoop() && !app.quit_requested() && !platform::exit_requested()) {
            int64_t pass_start = now_us();
            int64_t now = now_ms();
            AppletFocusState f = appletGetFocusState();
            if (f != focus) {   // back from the HOME menu or an overlay: draw again
                focus = f;
                app.invalidate();
            }
            if (now - noted >= 1000) {
                noted = now;
                eng.note_working(platform::process_id());
            }
            padUpdate(&pad);
            u64 down = padGetButtonsDown(&pad);
            u64 held = padGetButtons(&pad);
            struct Map { u64 mask; Btn b; };
            const Map maps[] = {{HidNpadButton_A, Btn::A}, {HidNpadButton_B, Btn::B}, {HidNpadButton_X, Btn::X},
                                {HidNpadButton_Y, Btn::Y}, {HidNpadButton_L, Btn::L}, {HidNpadButton_R, Btn::R},
                                {HidNpadButton_ZL, Btn::ZL}, {HidNpadButton_ZR, Btn::ZR}, {HidNpadButton_Plus, Btn::Plus},
                                {HidNpadButton_Minus, Btn::Minus}};
            for (const auto& m : maps)
                if (down & m.mask) app.press(m.b);
            u64 up = padGetButtonsUp(&pad);
            if (up & HidNpadButton_A) app.release(Btn::A);
            if (up & HidNpadButton_B) app.release(Btn::B);
            if (up & HidNpadButton_ZL) app.release(Btn::ZL);
            platform::haptic_update(now);
            platform::run_ui_requests();   // the web applet, when a tool asked for it
            if (rep_up.fire(held & HidNpadButton_Up, now)) app.press(Btn::Up);
            if (rep_down.fire(held & HidNpadButton_Down, now)) app.press(Btn::Down);
            if (rep_left.fire(held & HidNpadButton_Left, now)) app.press(Btn::Left);
            if (rep_right.fire(held & HidNpadButton_Right, now)) app.press(Btn::Right);

            // Sticks: the app turns them into steps in menus and smooth scrolling
            // elsewhere, timed in seconds rather than frames.
            HidAnalogStickState ls = padGetStickPos(&pad, 0), rs = padGetStickPos(&pad, 1);
            app.sticks(ls.x / 32767.0f, ls.y / 32767.0f, rs.x / 32767.0f, rs.y / 32767.0f);

            // Touch: one finger; the app decides between a tap and a drag.
            HidTouchScreenState ts = {};
            if (hidGetTouchScreenStates(&ts, 1) && ts.count > 0) {
                int tx = (int)ts.touches[0].x, ty = (int)ts.touches[0].y;
                if (!touching) {
                    touching = true;
                    app.touch_down(tx, ty);
                } else {
                    app.touch_move(tx, ty);
                }
                touch_x = tx;
                touch_y = ty;
            } else if (touching) {
                touching = false;
                app.touch_up(touch_x, touch_y);
            }

            // A USB keyboard types into the prompt.
            if (cpu) hid_keyboard(app, keys, now);
            SDL_Event ev;
            while (!cpu && SDL_PollEvent(&ev)) {
                if (ev.type == SDL_QUIT) platform::request_exit();
                else if (ev.type == SDL_TEXTINPUT) app.text_input(ev.text.text);
                else if (ev.type == SDL_KEYDOWN) {
                    SDL_Keycode k = ev.key.keysym.sym;
                    bool shift = (ev.key.keysym.mod & KMOD_SHIFT) != 0, ctrl = (ev.key.keysym.mod & KMOD_CTRL) != 0;
                    if (k == SDLK_BACKSPACE) app.key_backspace();
                    else if (k == SDLK_RETURN) app.key_enter(shift);
                    else if (k == SDLK_LEFT) app.key_edit(0, shift, ctrl);
                    else if (k == SDLK_RIGHT) app.key_edit(1, shift, ctrl);
                    else if (k == SDLK_HOME) app.key_edit(2, shift, false);
                    else if (k == SDLK_END) app.key_edit(3, shift, false);
                    else if (k == SDLK_DELETE) app.key_edit(4, false, false);
                    else if (ctrl && k == SDLK_z) app.key_edit(5, false, false);
                    else if (ctrl && k == SDLK_y) app.key_edit(6, false, false);
                    else if (ctrl && k == SDLK_a) app.key_edit(7, false, false);
                    else if (ctrl && k == SDLK_s) app.key_edit(8, false, false);   // save, in the editor
                    else if (k == SDLK_TAB) app.key_edit(9, shift, false);
                    else if (k == SDLK_UP) app.key_edit(10, shift, false);
                    else if (k == SDLK_DOWN) app.key_edit(11, shift, false);
                }
            }

            // Draw only when something changed; otherwise rest until the next
            // pass, about one screen refresh away (presenting waits for it too).
            app.update();
            if (platform::in_background()) {   // the HOME menu is on the screen: work goes on, nothing to draw
                svcSleepThread(50'000'000);
                continue;
            }
            bool drew = app.frame_due();
            int64_t waited = 0;
            if (drew && cpu) waited = begin_frame();
            if (drew) app.render();
            app.perf_sample(now_us() - pass_start - waited, drew);
            if (drew && cpu) framebufferEnd(&fb);
            else if (drew) SDL_RenderPresent(ren);
            else svcSleepThread(16'000'000);
        }

        // Say so while everything stops (a few seconds at worst).
        exit_log("closing", true);
        if (!platform::in_background()) {
            app.toast(T("Closing OpenCodeNX…"), 0x9d9d9d);
            app.update();
            if (cpu) begin_frame();
            app.render();
            if (cpu) framebufferEnd(&fb);
            else SDL_RenderPresent(ren);
        }

        // A task still running carries on: the sysmodule starts the chat
        // agent for it when it takes the port back, or the app does next time.
        if (eng.save_resume()) exit_log("a task was running: saved to carry on");
        // Stop every thread while all the services are still up: the Web UI
        // server, the agent's turns, the update check, the saver.
        srv.stop();
        ftp::shared().stop();
        mtp::stop();
        exit_log("servers stopped");
        updater::shutdown();
        eng.shutdown();
        exit_log("engine stopped");
        // Then wait for every other thread (a shell command, a compaction, a
        // download) and close it before anything is destroyed: the homebrew
        // loader takes the app's code away once main returns and loads hbmenu
        // where the app's memory was, so no thread may run on, and no thread's
        // stack may stay mapped (TomoToolNX joins each of its threads the
        // same way).
        if (!platform::wait_threads(8000)) {
            // One that won't end: paused for good and closed, so it never
            // runs once the code is gone; then the usual way out.
            exit_log("still running: " + platform::live_thread_report());
            int n = platform::stop_threads();
            exit_log("paused and closed " + std::to_string(n));
        }
        exit_log("threads ended");
        platform::set_busy(false);
        platform::set_background_work(false);
        gfx.shutdown();
        if (cpu) framebufferClose(&fb);
    }   // the app, the server and the engine are destroyed here
    exit_log("ui closed");

    if (ren) SDL_DestroyRenderer(ren);
    if (win) SDL_DestroyWindow(win);
    TTF_Quit();
    SDL_Quit();
    http::global_cleanup();
    plExit();
    platform::shutdown();   // sockets, network, settings...
    romfsExit();
    // A downloaded update replaces this copy now that nothing holds it open;
    // "Restart now" starts it straight away.
    if (updater::finish_install() && updater::restart_requested()) platform::launch_nro(updater::self_path(), "", nullptr);
    exit_log(platform::next_nro().empty() ? "back to the homebrew menu" : "opening " + platform::next_nro());
    return 0;
}

#else
// ─── Desktop preview ─────────────────────────────────────────────────────────

// A homebrew app on the desktop: keys and a game controller for the console's
// buttons, the mouse for a finger.
static MiniappHost desktop_host(SDL_Renderer* ren, SDL_GameController*& pad) {
    MiniappHost h;
    h.ren = ren;
    h.poll = [&pad](miniapp::Pad& p) {
        SDL_Event ev;
        bool leave = false;
        while (SDL_PollEvent(&ev)) {
            if (ev.type == SDL_QUIT) return false;
            if (ev.type == SDL_KEYDOWN && ev.key.keysym.sym == SDLK_ESCAPE) leave = true;
            if (ev.type == SDL_CONTROLLERDEVICEADDED && !pad) pad = SDL_GameControllerOpen(ev.cdevice.which);
        }
        const Uint8* k = SDL_GetKeyboardState(nullptr);
        struct Key { SDL_Scancode sc; uint32_t bit; };
        const Key keys[] = {{SDL_SCANCODE_RETURN, miniapp::B_A}, {SDL_SCANCODE_A, miniapp::B_A},   {SDL_SCANCODE_BACKSPACE, miniapp::B_B},
                            {SDL_SCANCODE_B, miniapp::B_B},      {SDL_SCANCODE_X, miniapp::B_X},   {SDL_SCANCODE_Y, miniapp::B_Y},
                            {SDL_SCANCODE_Q, miniapp::B_L},      {SDL_SCANCODE_W, miniapp::B_R},   {SDL_SCANCODE_1, miniapp::B_ZL},
                            {SDL_SCANCODE_2, miniapp::B_ZR},     {SDL_SCANCODE_EQUALS, miniapp::B_PLUS},
                            {SDL_SCANCODE_MINUS, miniapp::B_MINUS}, {SDL_SCANCODE_LEFT, miniapp::B_LEFT},
                            {SDL_SCANCODE_UP, miniapp::B_UP},    {SDL_SCANCODE_RIGHT, miniapp::B_RIGHT},
                            {SDL_SCANCODE_DOWN, miniapp::B_DOWN}};
        for (const auto& key : keys)
            if (k[key.sc]) p.held |= key.bit;
        if (leave) p.held |= miniapp::B_PLUS | miniapp::B_MINUS;
        if (pad) {
            struct Btn2 { SDL_GameControllerButton b; uint32_t bit; };
            const Btn2 bs[] = {{SDL_CONTROLLER_BUTTON_A, miniapp::B_A},          {SDL_CONTROLLER_BUTTON_B, miniapp::B_B},
                               {SDL_CONTROLLER_BUTTON_X, miniapp::B_X},          {SDL_CONTROLLER_BUTTON_Y, miniapp::B_Y},
                               {SDL_CONTROLLER_BUTTON_LEFTSHOULDER, miniapp::B_L}, {SDL_CONTROLLER_BUTTON_RIGHTSHOULDER, miniapp::B_R},
                               {SDL_CONTROLLER_BUTTON_START, miniapp::B_PLUS},   {SDL_CONTROLLER_BUTTON_BACK, miniapp::B_MINUS},
                               {SDL_CONTROLLER_BUTTON_DPAD_LEFT, miniapp::B_LEFT}, {SDL_CONTROLLER_BUTTON_DPAD_UP, miniapp::B_UP},
                               {SDL_CONTROLLER_BUTTON_DPAD_RIGHT, miniapp::B_RIGHT}, {SDL_CONTROLLER_BUTTON_DPAD_DOWN, miniapp::B_DOWN},
                               {SDL_CONTROLLER_BUTTON_LEFTSTICK, miniapp::B_LSTICK}, {SDL_CONTROLLER_BUTTON_RIGHTSTICK, miniapp::B_RSTICK}};
            for (const auto& b : bs)
                if (SDL_GameControllerGetButton(pad, b.b)) p.held |= b.bit;
            if (SDL_GameControllerGetAxis(pad, SDL_CONTROLLER_AXIS_TRIGGERLEFT) > 16000) p.held |= miniapp::B_ZL;
            if (SDL_GameControllerGetAxis(pad, SDL_CONTROLLER_AXIS_TRIGGERRIGHT) > 16000) p.held |= miniapp::B_ZR;
            auto ax = [&](SDL_GameControllerAxis a) { return SDL_GameControllerGetAxis(pad, a) / 32767.0f; };
            p.lx = ax(SDL_CONTROLLER_AXIS_LEFTX);
            p.ly = -ax(SDL_CONTROLLER_AXIS_LEFTY);
            p.rx = ax(SDL_CONTROLLER_AXIS_RIGHTX);
            p.ry = -ax(SDL_CONTROLLER_AXIS_RIGHTY);
        }
        int mx, my;
        if (SDL_GetMouseState(&mx, &my) & SDL_BUTTON(SDL_BUTTON_LEFT)) {
            p.touching = true;
            p.tx = mx;
            p.ty = my;
        }
        return true;
    };
    h.keyboard = [](const std::string&, const std::string&, std::string&) { return false; };
    return h;
}

static void usage() {
    printf(
        "opencodenx-ui — desktop preview of the OpenCodeNX console interface\n\n"
        "  --root DIR          folder that stands in for the SD card (default ./sdcard)\n"
        "  --romfs DIR         the app bundle (fonts), default ./romfs\n"
        "  --size WxH          window size (default 1280x720)\n"
        "  --font-px N         base text size (default 20)\n"
        "  --session ID        open a session\n"
        "  --prompt TEXT       send a prompt at start (again: queued behind it)\n"
        "  --open NAME         open palette|sessions|models|agents|settings|themes|connect|help|commands|phone|\n"
        "                      phone-connect:<provider>|openrouter|console|console-control\n"
        "  --theme NAME        use a theme\n"
        "  --no-server         do not start the Web UI server\n"
        "  --soft              draw with the CPU into pixels in memory, as the console's framebuffer mode does\n"
        "  --with-server       with --screenshot: start the Web UI server anyway\n"
        "  --screenshot FILE   render headless to a PNG and exit\n"
        "  --wait              with --screenshot: wait for the agent (or a dialog) first\n"
        "  --timeout SEC       with --wait (default 300)\n"
        "  --drag X,Y,DY[,MS]  with --screenshot: drag a finger DY px from X,Y over MS ms (default 150), then let it fling\n"
        "  --stick LY[,MS]     with --screenshot: hold the left stick at LY (-1..1, up is +) for MS ms (default 1000)\n"
        "  --osk               use the built-in on-screen keyboard (the mouse is a finger)\n"
        "  --type TEXT         type TEXT into the prompt without sending it\n"
        "  --kb-place P        with --osk: docked, floating or split\n"
        "  --kb-dual           with --osk: dual-stick typing\n"
        "  --kb-layouts IDS    with --osk: layouts, comma-separated (en-us,fr-azerty,ru,ko,ja...)\n"
        "  --buttons LIST      with --screenshot: press controller buttons in turn (A,B,X,Y,L,R,ZL,ZR,Plus,Minus,Up,Down,Left,Right)\n"
        "  --taps X,Y;X,Y...   with --screenshot: tap these points in turn (after --buttons)\n"
        "  --places DIR        show DIR's folders as the console's /@ places (a preview)\n"
        "  --app DIR           run the homebrew app whose sources are in DIR (keys: arrows, Enter/A, Backspace/B, X, Y, Q/W for L/R,\n"
        "                      1/2 for ZL/ZR, = and - for + and -, Esc to leave; the mouse is a finger)\n"
        "  --hold X,Y,MS       with --screenshot: hold a finger at X,Y for MS ms and take the shot before it lifts\n"
        "  --bench             measure the UI and the session store, headless; ERASES --root's OpenCodeNX folder\n"
        "  --tour DIR          record the tour (a scripted agent at work) as frames in DIR/frames, headless;\n"
        "                      DIR must be new, and DIR/sd is its SD card. tools/tour_webp.py makes the WebP\n\n"
        "Keys: Enter send · Shift+Enter newline · Esc back/stop · Tab agent · F1 help · F2/Ctrl+P commands\n"
        "      F3 sessions · F4 models · F5 menu · PgUp/PgDn scroll · a/x/b/y answer dialogs\n");
}

int main(int argc, char** argv) {
    std::string root = "sdcard", romfs = "romfs", screenshot, session, open_what, theme, drag, stick;
    std::vector<std::string> prompts;   // --prompt, in turn: the later ones wait in the queue
    std::string kb_place, kb_layouts, buttons, hold, type_text, taps, places, mini_dir, tour_dir;
    bool osk = false, kb_dual = false, soft = false;
    int w = 1280, h = 720, font_px = 20, timeout = 300;
    bool no_server = false, wait = false, with_server = false, bench_mode = false;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        auto next = [&]() -> std::string { return i + 1 < argc ? argv[++i] : ""; };
        if (a == "--root") root = next();
        else if (a == "--romfs") romfs = next();
        else if (a == "--size") {
            std::string s = next();
            if (sscanf(s.c_str(), "%dx%d", &w, &h) != 2) { w = 1280; h = 720; }
        } else if (a == "--font-px") font_px = atoi(next().c_str());
        else if (a == "--session") session = next();
        else if (a == "--prompt") prompts.push_back(next());
        else if (a == "--open") open_what = next();
        else if (a == "--theme") theme = next();
        else if (a == "--no-server") no_server = true;
        else if (a == "--soft") soft = true;
        else if (a == "--with-server") with_server = true;
        else if (a == "--screenshot") screenshot = next();
        else if (a == "--wait") wait = true;
        else if (a == "--timeout") timeout = atoi(next().c_str());
        else if (a == "--drag") drag = next();
        else if (a == "--stick") stick = next();
        else if (a == "--bench") bench_mode = true;
        else if (a == "--osk") osk = true;
        else if (a == "--kb-place") kb_place = next();
        else if (a == "--kb-layouts") kb_layouts = next();
        else if (a == "--kb-dual") kb_dual = true;
        else if (a == "--buttons") buttons = next();
        else if (a == "--hold") hold = next();
        else if (a == "--type") type_text = next();
        else if (a == "--taps") taps = next();
        else if (a == "--places") places = next();
        else if (a == "--app") mini_dir = next();
        else if (a == "--tour") tour_dir = next();
        else if (a == "-h" || a == "--help") { usage(); return 0; }
        else { fprintf(stderr, "unknown option %s\n", a.c_str()); usage(); return 1; }
    }
    signal(SIGPIPE, SIG_IGN);
    if (!tour_dir.empty()) {
        if (file_exists(tour_dir + "/sd")) {
            fprintf(stderr, "--tour wants a new folder (%s/sd is there already)\n", tour_dir.c_str());
            return 1;
        }
        root = tour_dir + "/sd";
        if (system(("mkdir -p '" + tour_dir + "/frames'").c_str()) != 0) {}
    }
    if (system(("mkdir -p '" + root + "'").c_str()) != 0) {}
    char real_root[PATH_MAX], real_romfs[PATH_MAX];
    if (!realpath(root.c_str(), real_root)) { fprintf(stderr, "bad --root\n"); return 1; }
    vfs::set_root(real_root);
    if (realpath(romfs.c_str(), real_romfs)) vfs::set_romfs(real_romfs);
    vfs::set_home(kDataDir);
    platform::init();
    char real_places[PATH_MAX];
    if (!places.empty() && realpath(places.c_str(), real_places)) vfs::set_provider(vfs::FolderPlaces::preview(real_places));
    http::global_init();
    http::set_user_agent(std::string("OpenCodeNX/") + APP_VERSION);
    if (const char* ca = getenv("SSL_CERT_FILE")) http::set_ca_file(ca);

    std::string bench_id;
    if (bench_mode) {
        std::string berr;
        if (!bench::prepare(kDataDir, &bench_id, &berr)) {
            fprintf(stderr, "bench: %s\n", berr.c_str());
            return 1;
        }
        with_server = true;
    }
    if (!tour_dir.empty()) {
        std::string terr;
        if (!tour::prepare(kDataDir, &terr)) {
            fprintf(stderr, "tour: %s\n", terr.c_str());
            return 1;
        }
        with_server = true;
    }

    if (!mini_dir.empty()) {   // one homebrew app, in a window of its own
        char real_dir[PATH_MAX];
        if (!realpath(mini_dir.c_str(), real_dir)) {
            fprintf(stderr, "no folder %s\n", mini_dir.c_str());
            return 1;
        }
        std::string vdir = std::string(real_dir).rfind(vfs::root(), 0) == 0 ? std::string(real_dir).substr(vfs::root().size()) : "";
        if (vdir.empty()) {
            fprintf(stderr, "the app's folder must be inside --root (%s)\n", vfs::root().c_str());
            return 1;
        }
        SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMECONTROLLER);
        SDL_Window* mw = SDL_CreateWindow("Homebrew app (preview)", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, 1280, 720, 0);
        SDL_Renderer* mr = SDL_CreateRenderer(mw, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
        if (!mr) mr = SDL_CreateRenderer(mw, -1, SDL_RENDERER_SOFTWARE);
        SDL_GameController* mpad = nullptr;
        MiniappHost host = desktop_host(mr, mpad);
        run_miniapp(host, vdir);
        SDL_DestroyRenderer(mr);
        SDL_DestroyWindow(mw);
        SDL_Quit();
        return 0;
    }

    Engine eng;
    std::string err;
    eng.init(kDataDir, "/", &err);
    if (!err.empty()) fprintf(stderr, "config: %s\n", err.c_str());
    if (!theme.empty()) eng.config().theme = theme;

    bool headless = !screenshot.empty() || bench_mode || !tour_dir.empty();
    if (!headless && eng.config().models_refresh) eng.start_catalog_refresh();
    SDL_Window* win = nullptr;
    SDL_Renderer* ren = nullptr;
    SDL_Surface* surface = nullptr;
    if (headless) {
        SDL_Init(0);
        surface = SDL_CreateRGBSurfaceWithFormat(0, w, h, 32, SDL_PIXELFORMAT_ARGB8888);
        ren = SDL_CreateSoftwareRenderer(surface);
    } else {
        if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMECONTROLLER) != 0) {
            fprintf(stderr, "SDL: %s\n", SDL_GetError());
            return 1;
        }
        win = SDL_CreateWindow("OpenCodeNX (preview)", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, w, h, 0);
        ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
        if (!ren) ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_SOFTWARE);
        SDL_StartTextInput();
    }
    if (!ren) {
        fprintf(stderr, "SDL renderer: %s\n", SDL_GetError());
        return 1;
    }
    TTF_Init();

    auto pick = [&](const std::vector<std::string>& paths) {
        for (const auto& p : paths)
            if (file_exists(p)) return FontSource{p};
        return FontSource{};
    };
    const std::string sys = "/usr/share/fonts/truetype/";
    FontSource regular = pick({romfs + "/fonts/JetBrainsMono-Regular.ttf.gz", sys + "jetbrains-mono/JetBrainsMono-Regular.ttf",
                               sys + "dejavu/DejaVuSansMono.ttf"});
    FontSource bold = pick({romfs + "/fonts/JetBrainsMono-Bold.ttf.gz", sys + "jetbrains-mono/JetBrainsMono-Bold.ttf",
                            sys + "dejavu/DejaVuSansMono-Bold.ttf"});
    FontSource italic = pick({romfs + "/fonts/JetBrainsMono-Italic.ttf.gz", sys + "jetbrains-mono/JetBrainsMono-Italic.ttf",
                              sys + "dejavu/DejaVuSansMono-Oblique.ttf"});
    std::vector<FontSource> fallbacks;
    for (const char* f : {"dejavu/DejaVuSansMono.ttf", "dejavu/DejaVuSans.ttf", "wqy/wqy-microhei.ttc", "wqy/wqy-zenhei.ttc",
                          "fonts-japanese-gothic.ttf", "freefont/FreeSerif.ttf"})
        if (file_exists(sys + f)) fallbacks.push_back(FontSource{sys + f});

    // --soft: the UI is drawn into soft_px, then shown through a texture
    // (a window) or copied to the screenshot's surface.
    std::vector<uint32_t> soft_px;
    SDL_Texture* soft_tex = nullptr;
    if (soft) {
        if (!tour_dir.empty()) {
            fprintf(stderr, "--soft doesn't record the tour\n");
            return 1;
        }
        soft_px.assign((size_t)w * h, 0xff000000u);
        if (!headless) soft_tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STREAMING, w, h);
    }
    auto present = [&] {
        if (soft && soft_tex) {
            SDL_UpdateTexture(soft_tex, nullptr, soft_px.data(), w * 4);
            SDL_RenderCopy(ren, soft_tex, nullptr, nullptr);
        } else if (soft && surface) {   // bytes R, G, B, A to the surface's ARGB words
            for (int y = 0; y < h; y++) {
                uint32_t* d = (uint32_t*)((uint8_t*)surface->pixels + (size_t)y * surface->pitch);
                const uint32_t* sp = soft_px.data() + (size_t)y * w;
                for (int x = 0; x < w; x++) {
                    uint32_t p = sp[x];
                    d[x] = (p & 0xff00ff00u) | ((p & 0xffu) << 16) | ((p >> 16) & 0xffu);
                }
            }
        }
        SDL_RenderPresent(ren);
    };

    Gfx gfx;
    int gfx_px = (int)(font_px * eng.config().font_scale);
    bool gfx_ok = soft ? gfx.init(Canvas{soft_px.data(), w, h, w}, gfx_px, regular, bold, italic, fallbacks, &err)
                       : gfx.init(ren, gfx_px, regular, bold, italic, fallbacks, &err);
    if (!gfx_ok) {
        fprintf(stderr, "%s\n", err.c_str());
        return 1;
    }

    Server srv(eng);
    Server* srvp = nullptr;
    if (!no_server && (!headless || with_server) && eng.config().server_enabled) {
        if (srv.start(eng.config().server_port, eng.config().server_password, &err)) srvp = &srv;
        else fprintf(stderr, "web ui: %s\n", err.c_str());
    }

    App app(eng, srvp, gfx, w, h);
    app.set_base_font_px(font_px);
    if (osk) {
        if (!kb_place.empty()) eng.config().kb_place = kb_place;
        if (!kb_layouts.empty()) eng.config().kb_layouts = split(kb_layouts, ',', false);
        if (kb_dual) eng.config().kb_dual = true;
        app.set_osk_allowed(true);
    }
    if (!session.empty()) app.open_session(session);
    for (const auto& prompt : prompts) {
        app.paste(prompt);
        app.key_enter(false);
    }
    if (!open_what.empty()) app.open(open_what);
    if (!type_text.empty()) app.paste(type_text);

    if (bench_mode) {
        int rc = bench::run(eng, app, gfx, bench_id);
        if (!app.session().empty()) {
            eng.abort(app.session());
            eng.wait_idle(app.session());
        }
        bench::stop();
        srv.stop();
        gfx.shutdown();
        SDL_DestroyRenderer(ren);
        SDL_FreeSurface(surface);
        TTF_Quit();
        SDL_Quit();
        return rc;
    }

    if (!tour_dir.empty()) {
        char real_frames[PATH_MAX];
        int rc = realpath((tour_dir + "/frames").c_str(), real_frames) ? tour::run(eng, app, ren, surface, real_frames) : 1;
        for (const auto& p : eng.pending_permissions()) eng.reply_permission(p.id, "reject");
        if (!app.session().empty()) {
            eng.abort(app.session());
            eng.wait_idle(app.session());
        }
        tour::stop();
        srv.stop();
        gfx.shutdown();
        SDL_DestroyRenderer(ren);
        SDL_FreeSurface(surface);
        TTF_Quit();
        SDL_Quit();
        return rc;
    }

    if (headless) {
        if (wait && !app.session().empty()) {
            int64_t deadline = now_ms() + (int64_t)timeout * 1000;
            while (now_ms() < deadline) {
                if (!eng.busy(app.session())) break;
                if (!eng.pending_permissions().empty() || !eng.pending_questions().empty()) break;
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
        }
        for (int i = 0; i < 3; i++) {
            app.update();
            app.render();
        }
        // Scripted input, in real time, so scrolling can be checked headless.
        auto frame = [&]() {
            std::this_thread::sleep_for(std::chrono::milliseconds(16));
            app.update();
            app.render();
        };
        int dx = 0, dy0 = 0, ddy = 0, dms = 150;
        if (!drag.empty() && sscanf(drag.c_str(), "%d,%d,%d,%d", &dx, &dy0, &ddy, &dms) >= 3) {
            app.touch_down(dx, dy0);
            int steps = std::max(1, dms / 16);
            for (int i = 1; i <= steps; i++) {
                app.touch_move(dx, dy0 + ddy * i / steps);
                frame();
            }
            app.touch_up(dx, dy0 + ddy);
            for (int i = 0; i < 300 && app.animating(); i++) frame();
        }
        if (!buttons.empty()) {
            static const std::pair<const char*, Btn> kNames[] = {
                {"A", Btn::A}, {"B", Btn::B}, {"X", Btn::X}, {"Y", Btn::Y}, {"L", Btn::L}, {"R", Btn::R}, {"ZL", Btn::ZL},
                {"ZR", Btn::ZR}, {"Plus", Btn::Plus}, {"Minus", Btn::Minus}, {"Up", Btn::Up}, {"Down", Btn::Down},
                {"Left", Btn::Left}, {"Right", Btn::Right}};
            for (const auto& name : split(buttons, ',', false)) {
                // Between buttons: "/find text" sends that, "wait" is a second.
                if (starts_with(name, "/")) {
                    app.paste(name);
                    app.key_enter(false);
                } else if (name == "wait") {
                    for (int64_t end = now_ms() + 1000; now_ms() < end;) frame();
                }
                for (const auto& n : kNames)
                    if (name == n.first) {
                        app.press(n.second);
                        frame();
                        app.release(n.second);
                    }
                frame();
            }
        }
        for (const auto& t : split(taps, ';', false)) {
            int tx = 0, ty = 0;
            if (sscanf(t.c_str(), "%d,%d", &tx, &ty) != 2) continue;
            app.touch_down(tx, ty);
            frame();
            app.touch_up(tx, ty);
            frame();
        }
        int hx = 0, hy = 0, hms = 600;
        bool holding = !hold.empty() && sscanf(hold.c_str(), "%d,%d,%d", &hx, &hy, &hms) >= 2;
        if (holding) {
            app.touch_down(hx, hy);
            int64_t end = now_ms() + hms;
            while (now_ms() < end) frame();
        }
        float sly = 0;
        int sms = 1000;
        if (!stick.empty() && sscanf(stick.c_str(), "%f,%d", &sly, &sms) >= 1) {
            int64_t end = now_ms() + sms;
            while (now_ms() < end) {
                app.sticks(0, sly, 0, 0);
                frame();
            }
            app.sticks(0, 0, 0, 0);
            frame();
        }
        app.update();
        app.render();
        present();
        bool ok = write_png(screenshot, (const uint32_t*)surface->pixels, w, h, surface->pitch / 4);
        if (!ok) fprintf(stderr, "cannot write %s\n", screenshot.c_str());
        else printf("%s\n", screenshot.c_str());
        // Leave the agent alone: deny anything still pending so workers end.
        for (const auto& p : eng.pending_permissions()) eng.reply_permission(p.id, "reject");
        for (const auto& q : eng.pending_questions()) eng.reject_question(q.id);
        if (!app.session().empty()) {
            eng.abort(app.session());
            eng.wait_idle(app.session());
        }
        srv.stop();
        gfx.shutdown();
        SDL_DestroyRenderer(ren);
        SDL_FreeSurface(surface);
        TTF_Quit();
        SDL_Quit();
        return ok ? 0 : 1;
    }

    SDL_GameController* pad = nullptr;
    bool mouse_down = false;
    while (!app.quit_requested() && !platform::exit_requested()) {
        SDL_Event ev;
        bool got = SDL_WaitEventTimeout(&ev, 16);
        while (got) {
            switch (ev.type) {
                case SDL_QUIT: platform::request_exit(); break;
                case SDL_WINDOWEVENT: app.invalidate(); break;
                case SDL_TEXTINPUT: app.text_input(ev.text.text); break;
                case SDL_KEYDOWN: {
                    SDL_Keycode k = ev.key.keysym.sym;
                    bool ctrl = (ev.key.keysym.mod & KMOD_CTRL) != 0, shift = (ev.key.keysym.mod & KMOD_SHIFT) != 0;
                    if (k == SDLK_RETURN || k == SDLK_KP_ENTER) app.key_enter(shift);
                    else if (k == SDLK_BACKSPACE) app.key_backspace();
                    else if (k == SDLK_ESCAPE) app.press(app.keyboard_up() ? Btn::Minus : Btn::B);
                    else if (k == SDLK_UP) { if (!app.key_edit(10, shift, false)) app.press(Btn::Up); }
                    else if (k == SDLK_DOWN) { if (!app.key_edit(11, shift, false)) app.press(Btn::Down); }
                    else if (k == SDLK_LEFT) { if (!app.key_edit(0, shift, ctrl)) app.press(Btn::Left); }
                    else if (k == SDLK_RIGHT) { if (!app.key_edit(1, shift, ctrl)) app.press(Btn::Right); }
                    else if (k == SDLK_HOME) app.key_edit(2, shift, false);
                    else if (k == SDLK_END) app.key_edit(3, shift, false);
                    else if (k == SDLK_DELETE) app.key_edit(4, false, false);
                    else if (ctrl && k == SDLK_z) app.key_edit(5, false, false);
                    else if (ctrl && k == SDLK_y) app.key_edit(6, false, false);
                    else if (ctrl && k == SDLK_a) app.key_edit(7, false, false);
                    else if (k == SDLK_PAGEUP) app.press(Btn::ZL);
                    else if (k == SDLK_PAGEDOWN) app.press(Btn::ZR);
                    else if (k == SDLK_TAB) { if (!app.key_edit(9, shift, false)) app.press(shift ? Btn::L : Btn::R); }
                    else if (k == SDLK_F1) app.press(Btn::Minus);
                    else if (k == SDLK_F2 || (ctrl && k == SDLK_p)) app.press(Btn::X);
                    else if (ctrl && k == SDLK_s && app.key_edit(8, false, false)) {}   // save, in the editor
                    else if (k == SDLK_F3 || (ctrl && k == SDLK_s)) app.press(Btn::Y);
                    else if (k == SDLK_F4 || (ctrl && k == SDLK_o)) app.open("models");
                    else if (k == SDLK_F5 || (ctrl && k == SDLK_COMMA)) app.press(Btn::Plus);
                    else if (ctrl && k == SDLK_n) app.open("new");
                    else if (ctrl && k == SDLK_c) app.press(Btn::B);
                    else if (ctrl && k == SDLK_v) {
                        if (char* t = SDL_GetClipboardText()) {
                            app.paste(t);
                            SDL_free(t);
                        }
                    } else if (!app.typing()) {
                        // Dialog shortcuts when no text field has focus.
                        if (k == SDLK_a) app.press(Btn::A);
                        else if (k == SDLK_b) app.press(Btn::B);
                        else if (k == SDLK_x) app.press(Btn::X);
                        else if (k == SDLK_y) app.press(Btn::Y);
                        else if (k == SDLK_PLUS || k == SDLK_KP_PLUS) app.press(Btn::Plus);
                    }
                    break;
                }
                case SDL_MOUSEWHEEL: app.scroll_by(-(float)ev.wheel.y * 60.0f); break;
                // The mouse stands in for a finger.
                case SDL_MOUSEBUTTONDOWN:
                    if (ev.button.button == SDL_BUTTON_LEFT) {
                        mouse_down = true;
                        app.touch_down(ev.button.x, ev.button.y);
                    }
                    break;
                case SDL_MOUSEMOTION:
                    if (mouse_down) app.touch_move(ev.motion.x, ev.motion.y);
                    break;
                case SDL_MOUSEBUTTONUP:
                    if (ev.button.button == SDL_BUTTON_LEFT && mouse_down) {
                        mouse_down = false;
                        app.touch_up(ev.button.x, ev.button.y);
                    }
                    break;
                case SDL_CONTROLLERDEVICEADDED:
                    if (!pad) pad = SDL_GameControllerOpen(ev.cdevice.which);
                    break;
                case SDL_CONTROLLERBUTTONUP:
                    if (ev.cbutton.button == SDL_CONTROLLER_BUTTON_A) app.release(Btn::A);
                    if (ev.cbutton.button == SDL_CONTROLLER_BUTTON_B) app.release(Btn::B);
                    break;
                case SDL_CONTROLLERBUTTONDOWN: {
                    switch (ev.cbutton.button) {
                        case SDL_CONTROLLER_BUTTON_A: app.press(Btn::A); break;
                        case SDL_CONTROLLER_BUTTON_B: app.press(Btn::B); break;
                        case SDL_CONTROLLER_BUTTON_X: app.press(Btn::X); break;
                        case SDL_CONTROLLER_BUTTON_Y: app.press(Btn::Y); break;
                        case SDL_CONTROLLER_BUTTON_LEFTSHOULDER: app.press(Btn::L); break;
                        case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER: app.press(Btn::R); break;
                        case SDL_CONTROLLER_BUTTON_START: app.press(Btn::Plus); break;
                        case SDL_CONTROLLER_BUTTON_BACK: app.press(Btn::Minus); break;
                        case SDL_CONTROLLER_BUTTON_DPAD_UP: app.press(Btn::Up); break;
                        case SDL_CONTROLLER_BUTTON_DPAD_DOWN: app.press(Btn::Down); break;
                        case SDL_CONTROLLER_BUTTON_DPAD_LEFT: app.press(Btn::Left); break;
                        case SDL_CONTROLLER_BUTTON_DPAD_RIGHT: app.press(Btn::Right); break;
                        default: break;
                    }
                    break;
                }
                default: break;
            }
            got = SDL_PollEvent(&ev);
        }
        int64_t pass_start = now_us();
        if (pad) {
            // SDL reports down as positive; the app wants up positive, like libnx.
            auto ax = [&](SDL_GameControllerAxis a) { return SDL_GameControllerGetAxis(pad, a) / 32767.0f; };
            app.sticks(ax(SDL_CONTROLLER_AXIS_LEFTX), -ax(SDL_CONTROLLER_AXIS_LEFTY), ax(SDL_CONTROLLER_AXIS_RIGHTX),
                       -ax(SDL_CONTROLLER_AXIS_RIGHTY));
        }
        app.update();
        bool drew = app.frame_due();
        if (drew) app.render();
        app.perf_sample(now_us() - pass_start, drew);
        if (drew) present();
    }
    srv.stop();
    ftp::shared().stop();
    if (!app.session().empty()) eng.abort(app.session());
    gfx.shutdown();
    if (soft_tex) SDL_DestroyTexture(soft_tex);
    SDL_DestroyRenderer(ren);
    SDL_DestroyWindow(win);
    TTF_Quit();
    SDL_Quit();
    return 0;
}
#endif
