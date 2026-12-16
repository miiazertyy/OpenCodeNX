// engine_rt.hpp — the engine's private per-session and per-task state,
// shared by engine.cpp and engine_tasks.cpp.
#pragma once
#include <atomic>
#include <cstdint>
#include <deque>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "engine.hpp"

namespace oc {

struct Engine::SessionRt {
    SessionInfo info;
    uint64_t version = 1;
    std::atomic<bool> abort{false};
    std::deque<PromptInput> queue;
    bool worker_running = false;
    bool busy = false;
    std::string turn_variant;                    // PromptInput::variant of the running turn
    std::string activity;                        // what it is doing (Engine::activity)
    std::map<std::string, int64_t> read_times;   // vpath -> mtime when last read
    std::set<std::string> snapshotted;           // "message|path"
    int64_t last_save = 0;
    bool save_pending = false;                   // changed since the saver last wrote it
    // What the files on the SD card hold (the saver's own bookkeeping): the
    // messages in order with a hash of each as last written (0 = not known),
    // and the size of the log on top of the full file.
    std::vector<std::pair<std::string, uint64_t>> saved;
    bool saved_full = false;
    size_t log_bytes = 0, full_bytes = 0;
};

struct Engine::TaskRt {
    BgTask info;
    std::atomic<bool> cancel{false};
    int waiters = 0;
    std::string message_id;   // the message whose tool call started it (shell: snapshots for /undo)
    std::string agent;        // shell: the agent whose rules its writes follow
};

}  // namespace oc
