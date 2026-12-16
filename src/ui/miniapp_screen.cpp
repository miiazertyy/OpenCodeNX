// miniapp_screen.cpp: a mini-app full screen (see miniapp_screen.hpp).
#include "miniapp_screen.hpp"

#include <algorithm>
#include <mutex>
#include <thread>

#include "../core/util.hpp"
#include "../core/vfs.hpp"

namespace oc {

namespace {
std::mutex g_mu;
std::string g_request;
}  // namespace

void miniapp_install_opener() {
    miniapp::set_opener([](const std::string& dir, std::string*) {
        std::lock_guard<std::mutex> l(g_mu);
        g_request = dir;
        return true;
    });
}

bool miniapp_take_request(std::string& dir) {
    std::lock_guard<std::mutex> l(g_mu);
    if (g_request.empty()) return false;
    dir.swap(g_request);
    g_request.clear();
    return true;
}

bool run_miniapp(MiniappHost& host, const std::string& dir) {
    miniapp::Info info;
    miniapp::Files files;
    std::string err;
    if (!miniapp::read_info(dir, info, &err) || !miniapp::load_files(dir, files, &err)) {
        // Shown on the app's screen, as a script error would be.
        info.name = info.name.empty() ? vfs::basename(dir) : info.name;
        files.clear();
        info.main = "main.lua";
        files["main.lua"] = "error(" + Json(err).dump() + ", 0)\n";
    }
    return run_miniapp(host, info, std::move(files), vfs::join(dir, "storage.json"));
}

bool run_miniapp(MiniappHost& host, const miniapp::Info& info, miniapp::Files files, const std::string& storage_path) {
    auto fonts = miniapp::make_fonts();
    miniapp::Runtime rt(*fonts);
    rt.keyboard = host.keyboard;
    rt.show_hint = true;
    rt.start(info, std::move(files), storage_path, nullptr);   // an error is drawn on the screen
    SDL_Texture* tex = host.present ? nullptr : SDL_CreateTexture(host.ren, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STREAMING, miniapp::kWidth, miniapp::kHeight);
    bool keep_running = true;
    // Buttons still down from opening the app (A in a menu) count once let go.
    uint32_t ignore = ~0u;
    int64_t last = now_us();
    const uint32_t leave = miniapp::B_PLUS | miniapp::B_MINUS;
    while (true) {
        miniapp::Pad pad;
        if (!host.poll(pad)) {
            keep_running = false;
            break;
        }
        if ((pad.held & leave) == leave) break;
        ignore &= pad.held;
        pad.held &= ~ignore;
        int64_t now = now_us();
        double dt = std::clamp((now - last) / 1e6, 0.0, 0.1);
        last = now;
        if (host.hidden && host.hidden()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            continue;
        }
        rt.frame(pad, dt);
        if (rt.quit_requested()) break;
        if (host.present) {
            host.present((const uint8_t*)rt.screen().pixels(), miniapp::kWidth, miniapp::kHeight);
        } else {
            if (tex) SDL_UpdateTexture(tex, nullptr, rt.screen().pixels(), miniapp::kWidth * 4);
            SDL_SetRenderDrawColor(host.ren, 0, 0, 0, 255);
            SDL_RenderClear(host.ren);
            if (tex) SDL_RenderCopy(host.ren, tex, nullptr, nullptr);
            SDL_RenderPresent(host.ren);
        }
        // Presenting waits for the screen where vsync is on; elsewhere, rest.
        int64_t spent = now_us() - now;
        if (spent < 15000) std::this_thread::sleep_for(std::chrono::microseconds(16000 - spent));
    }
    rt.stop();
    if (tex) SDL_DestroyTexture(tex);
    return keep_running;
}

}  // namespace oc
