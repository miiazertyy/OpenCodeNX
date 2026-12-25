// agentd.hpp — the headless agent: the engine and the WebUI's server with no
// screen, for chatting while the app is closed. The OpenCodeNX sysmodule
// starts it (as its own program) when a browser opens the WebUI and the app
// isn't running; it takes the WebUI's port from the sysmodule, quits when
// nothing has used it for a while, and lets go of the port when the app opens.
#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <string>

namespace oc::agentd {

struct Options {
    std::string data_dir = "/switch/OpenCodeNX";
    std::string root = "/";
    int port = 0;                         // 0: the WebUI's port from the settings
    // Quits this long after the last thing done in it (a message sent, a
    // prompt answered...) once no turn runs; open pages don't keep it.
    int64_t idle_ms = 5 * 60 * 1000;
    std::string log_path;                 // "": <data_dir>/logs/agentd.log
    // The system's free memory (tests; else platform::system_memory). Under
    // kMemoryQuitBelow it quits: the console needs it back.
    std::function<bool(uint64_t&)> system_free;
    // A chat bigger than this is read lean (SessionStore::Lean): its long
    // texts cut short in memory, its oldest messages squeezed.
    size_t chat_budget = 2u << 20;
    // Called once it has decided to quit, before it saves and stops.
    std::function<void()> on_quit;
};
constexpr uint64_t kMemoryQuitBelow = 5ull << 20;
// Under this many of the system's shared threads left for kThreadsQuitAfter,
// it quits too (its own threads stop short of kThreadReserve: the console's
// services keep those, Atmosphère's error screen among them).
constexpr int64_t kThreadsQuitBelow = 6;
constexpr int kThreadsQuitAfter = 5;   // seconds in a row

// Runs until idle, told to quit, or *stop is set. 0 when it ran.
int run(const Options& o, const std::atomic<bool>* stop = nullptr);

// One line in the agent's log (kept short: 64 KB, then .1).
void log_line(const std::string& path, const std::string& line);

}  // namespace oc::agentd
