// agentd.cpp — the headless agent's life: the engine and the WebUI's server,
// until idle or told to go (see agentd.hpp).
#include "agentd.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <set>
#include <thread>

#include "core/catalog.hpp"
#include "core/config.hpp"
#include "core/engine.hpp"
#include "core/util.hpp"
#include "core/hekate.hpp"
#include "core/vfs.hpp"
#include "platform/platform.hpp"
#include "server.hpp"

namespace oc::agentd {

// Only the models of the providers it can use are read: those with a key or
// a login, the settings' own providers and models, and OpenCode's (its free
// models need no key). Every provider stays listed. The whole list (about
// 10,000 models) takes more memory than the agent has.
static void keep_usable_models(const std::string& data_dir) {
    std::set<std::string> keep = {"opencode"};
    Json auth;
    if (Config::read_config_file(data_dir + "/auth.json", auth))
        for (const auto& m : auth.items()) keep.insert(m.first);
    Json cfg;
    if (Config::read_config_file(data_dir + "/opencodenx.json", cfg)) {
        for (const char* k : {"model", "small_model"}) {
            std::string m = cfg[k].str();
            if (m.find('/') != std::string::npos) keep.insert(m.substr(0, m.find('/')));
        }
        const Json& pj = cfg["provider"].is_object() ? cfg["provider"] : cfg["providers"];
        for (const auto& m : pj.items()) keep.insert(m.first);
    }
    catalog::set_model_filter([keep](const std::string& id) {
        // models.dev's ids for two providers whose saved keys use other ones.
        std::string as = id == "togetherai" ? "together" : id == "fireworks-ai" ? "fireworks" : id;
        return keep.count(id) > 0 || keep.count(as) > 0;
    });
}

int run(const Options& o, const std::atomic<bool>* stop) {
    std::string log = o.log_path.empty() ? o.data_dir + "/logs/agentd.log" : o.log_path;
    keep_usable_models(o.data_dir);
    Engine eng;
    std::string err;
    eng.set_history_images(2);   // a screenshot is a few hundred KB, and 6 to 16 MB must do
    // A chat read whole takes about its file's size in memory: a big one
    // is read lean, and the files are only added to.
    eng.set_lean_loading(4096, o.chat_budget);
    eng.note = [log](const std::string& line) { log_line(log, line); };
    // Its threads come out of what every system program shares: saving and
    // telling the sysmodule where it is run on this one, below.
    eng.set_inline_saver(true);
    bool up = eng.init(o.data_dir, o.root, &err);
    catalog::set_model_filter(nullptr);   // read once, at the start
    if (!up) {
        log_line(log, "the engine didn't start: " + err);
        return 1;
    }
    // The session list read once before anyone asks: from then on it comes
    // from memory (SessionStore::list), so the overlay's first request
    // doesn't wait for a stat of every session file on the SD card.
    {
        int64_t t0 = now_ms();
        size_t n = eng.list_sessions(true).size();
        log_line(log, std::to_string(n) + (n == 1 ? " session" : " sessions") + " listed in " + std::to_string(now_ms() - t0) + " ms");
    }
    Server srv(eng);
    srv.set_agentd(true);
    srv.note = [log](const std::string& line) { log_line(log, line); };
    int port = o.port > 0 ? o.port : eng.config().server_port;
    if (!srv.start(port, eng.config().server_password, &err)) {
        log_line(log, "port " + std::to_string(port) + ": " + err);
        return 1;
    }
    log_line(log, "chat on port " + std::to_string(port) + " while OpenCodeNX is closed");
    // A task OpenCodeNX was doing when it closed (or before the agent
    // restarted the console) carries on here.
    if (platform::is_switch() && oc::hekate::restore_ini()) log_line(log, "hekate_ipl.ini put back after the agent's restart");
    if (int n = eng.resume_saved())
        log_line(log, "carrying on " + std::to_string(n) + (n == 1 ? " task" : " tasks") + " cut off when OpenCodeNX closed");
    int64_t started = now_ms();
    bool give_back = true;
    std::string why;
    int threads_low = 0;   // seconds in a row
    for (int tick = 1;; tick++) {
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
        if (stop && stop->load()) { why = "stopped"; break; }
        eng.saver_tick();
        srv.announce_tick();
        // The memory every sysmodule shares: at 0 the console crashes, so it
        // goes before that (the sysmodule stops it a little earlier still).
        if (tick % 4 == 0) {
            uint64_t sys_free = 0, sys_total = 0;
            bool known = o.system_free ? o.system_free(sys_free) : platform::system_memory(sys_free, sys_total);
            if (known && sys_free < kMemoryQuitBelow) {
                char mb[32];
                snprintf(mb, sizeof mb, "%.1f MB", (double)sys_free / 1048576.0);
                why = std::string("the console needed its memory back (") + mb + " free)";
                vfs::write_file(o.data_dir + "/agentd/error.txt", "stopped: " + why);
                break;
            }
            // Threads too: Atmosphere's fatal handler needs a few of the ones
            // every system program shares, or the console crashes.
            // A game starting takes some for a moment: only a shortage
            // that lasts ends the chat.
            int64_t threads = -1;
            if (platform::system_threads_left(threads) && threads < kThreadsQuitBelow) {
                if (++threads_low == 1)
                    log_line(log, "the console is short of threads (" + std::to_string(threads) + " left): the chat ends if it lasts " +
                                      std::to_string(kThreadsQuitAfter) + " s");
                if (threads_low >= kThreadsQuitAfter) {
                    why = "the console was short of threads for its own services (" + std::to_string(threads) + " left for " +
                          std::to_string(kThreadsQuitAfter) + " s)";
                    vfs::write_file(o.data_dir + "/agentd/error.txt", "stopped: " + why);
                    break;
                }
            } else {
                threads_low = 0;
            }
        }
        int q = srv.quit_requested();
        if (q) {
            give_back = q == 1;
            why = give_back ? "asked to quit" : "OpenCodeNX is opening";
            break;
        }
        if (tick % 4 == 0) eng.note_working(platform::process_id());
        // Reading (pages, the event stream) doesn't keep it: a browser tab
        // left open would hold the system's memory for good.
        int64_t last = std::max<int64_t>(srv.last_action_ms(), started);
        if (eng.working()) last = now_ms();
        if (now_ms() - last > o.idle_ms) {
            why = o.idle_ms >= 60000 ? "unused for " + std::to_string(o.idle_ms / 60000) + " min"
                                     : "unused for " + std::to_string(o.idle_ms / 1000) + " s";
            break;
        }
    }
    if (o.on_quit) o.on_quit();
    // A turn still running is cut off: whoever runs next (OpenCodeNX
    // opening, or this agent started again) carries it on.
    if (eng.save_resume()) log_line(log, "a task was running: OpenCodeNX carries it on when it opens");
    srv.stop(give_back);
    // A turn still running ends here: its session is saved as it stands.
    eng.shutdown();
    log_line(log, "quit: " + why);
    return 0;
}

}  // namespace oc::agentd
