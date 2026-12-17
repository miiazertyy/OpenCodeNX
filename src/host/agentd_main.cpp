// agentd_main.cpp — the headless agent on a PC, for tests: the same program
// the OpenCodeNX sysmodule starts on the console while the app is closed.
//   opencodenx-agentd [--data DIR] [--root DIR] [--port N] [--idle SECONDS]
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <string>

#include "server/agentd.hpp"

static std::atomic<bool> g_stop{false};

int main(int argc, char** argv) {
    signal(SIGPIPE, SIG_IGN);
    signal(SIGINT, [](int) { g_stop = true; });
    signal(SIGTERM, [](int) { g_stop = true; });
    oc::agentd::Options o;
    o.data_dir = "./data";
    o.root = ".";
    for (int i = 1; i + 1 < argc; i += 2) {
        std::string k = argv[i], v = argv[i + 1];
        if (k == "--data") o.data_dir = v;
        else if (k == "--root") o.root = v;
        else if (k == "--port") o.port = atoi(v.c_str());
        else if (k == "--idle") o.idle_ms = atoll(v.c_str()) * 1000;
    }
    return oc::agentd::run(o, &g_stop);
}
