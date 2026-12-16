// tour.hpp — the desktop preview's --tour mode: records the console UI as
// frames while a script uses it (a prompt typed in, an agent that reads a
// file and edits Atmosphère's settings after asking, the command palette,
// the sessions, the themes and Phone & PC). The agent is a scripted model on
// 127.0.0.1 that streams like a real one. tools/tour_webp.py turns the
// frames into the README's animated WebP. Desktop only.
#pragma once
#ifndef __SWITCH__
#include <SDL.h>

#include <string>

namespace oc {
class Engine;
}

namespace oc::ui {
class App;

namespace tour {
// Before the engine starts: the scripted model, a config that uses it, and
// the files the agent works on, under the virtual SD card.
bool prepare(const std::string& data_dir, std::string* err);
// Plays the script and writes <out_dir>/NNNN.png and <out_dir>/frames.txt
// ("NNNN.png <ms>" per line). 0 when it ran to the end.
int run(Engine& eng, App& app, SDL_Renderer* ren, SDL_Surface* surface, const std::string& out_dir);
void stop();
}  // namespace tour
}  // namespace oc::ui
#endif
