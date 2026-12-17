// agentd.cpp — the headless agent's life: the engine and the WebUI's server,
// until idle or told to go (see agentd.hpp).
#include "agentd.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <thread>

#include "core/engine.hpp"
#include "core/util.hpp"
#include "core/vfs.hpp"
#include "server.hpp"

namespace oc::agentd {

void log_line(const std::string& path, const std::string& line) {
    vfs::mkdirs(vfs::dirname(path));
    std::string real = vfs::real(path);
    if (vfs::stat(path).size > 64 * 1024) vfs::rename(path, path + ".1");
    if (FILE* f = fopen(real.c_str(), "ab")) {
        fprintf(f, "%s  %s\n", local_time_string(now_ms()).c_str(), line.c_str());
        fclose(f);
    }
}

int run(const Options& o, const std::atomic<bool>* stop) {
    std::string log = o.log_path.empty() ? o.data_dir + "/agentd/agentd.log" : o.log_path;
    Engine eng;
    std::string err;
    if (!eng.init(o.data_dir, o.root, &err)) {
        log_line(log, "the engine didn't start: " + err);
        return 1;
    }
    Server srv(eng);
    srv.set_agentd(true);
    int port = o.port > 0 ? o.port : eng.config().server_port;
    if (!srv.start(port, eng.config().server_password, &err)) {
        log_line(log, "port " + std::to_string(port) + ": " + err);
        return 1;
    }
    log_line(log, "chat on port " + std::to_string(port) + " while OpenCodeNX is closed");
    int64_t started = now_ms();
    bool give_back = true;
    std::string why;
    for (;;) {
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
        if (stop && stop->load()) { why = "stopped"; break; }
        int q = srv.quit_requested();
        if (q) {
            give_back = q == 1;
            why = give_back ? "asked to quit" : "OpenCodeNX is opening";
            break;
        }
        int64_t last = std::max<int64_t>(srv.last_request_ms(), started);
        if (now_ms() - last > o.idle_ms && srv.open_connections() == 0 && !eng.working()) {
            why = o.idle_ms >= 60000 ? "no browser for " + std::to_string(o.idle_ms / 60000) + " min"
                                     : "no browser for " + std::to_string(o.idle_ms / 1000) + " s";
            break;
        }
    }
    srv.stop(give_back);
    // A turn still running ends here: its session is saved as it stands.
    eng.shutdown();
    log_line(log, "quit: " + why);
    return 0;
}

}  // namespace oc::agentd
