// bench.hpp — the desktop preview's --bench mode: measures the console UI
// and the session store on a long chat, 500 saved sessions and a model that
// streams a long answer (a fake server on 127.0.0.1), and prints the numbers.
// Desktop only; the numbers before and after each speed-up go in PLAN-0.2.md.
#pragma once
#ifndef __SWITCH__
#include <SDL.h>

#include <string>

namespace oc {
class Engine;
}

namespace oc::ui {
class App;
class Gfx;

namespace bench {
// Before the engine starts: writes a config whose model is the fake server,
// the saved sessions and the long chat under the virtual SD card. Returns the
// long chat's id.
bool prepare(const std::string& data_dir, std::string* long_id, std::string* err);
// Runs the measurements and prints them; 0 when everything ran.
int run(Engine& eng, App& app, Gfx& gfx, const std::string& long_id);
void stop();
}  // namespace bench
}  // namespace oc::ui
#endif
