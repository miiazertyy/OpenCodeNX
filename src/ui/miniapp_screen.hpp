// miniapp_screen.hpp: a mini-app full screen, on the console or in the
// desktop preview (src/core/miniapp.hpp runs it; this shows it).
#pragma once

#include <SDL.h>

#include <functional>
#include <string>

#include "../core/miniapp.hpp"

namespace oc {

struct MiniappHost {
    SDL_Renderer* ren = nullptr;
    // Without a renderer: shows a frame (bytes R, G, B, A, w x h) itself,
    // as the console's framebuffer does.
    std::function<void(const uint8_t* rgba, int w, int h)> present;
    // Reads the controller and the touch screen; false when the program
    // should end (the HOME menu's close, the window's close).
    std::function<bool(miniapp::Pad& pad)> poll;
    // Text entry for ui.input.
    std::function<bool(const std::string& title, const std::string& initial, std::string& out)> keyboard;
    // True while the screen isn't seen (the HOME menu is up): frames wait.
    std::function<bool()> hidden;
};

// Runs the app in the folder (or the given files) until it quits or + and -
// are held together. Returns false when the program should end.
bool run_miniapp(MiniappHost& host, const std::string& dir);
bool run_miniapp(MiniappHost& host, const miniapp::Info& info, miniapp::Files files, const std::string& storage_path);

// The mini-app the agent or the menu asked to open (miniapp::open), if any.
void miniapp_install_opener();
bool miniapp_take_request(std::string& dir);

}  // namespace oc
