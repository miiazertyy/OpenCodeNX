// logs.hpp — where OpenCodeNX keeps its logs: all of them in <data>/logs/
// (/switch/OpenCodeNX/logs on the console), so one folder holds what a
// report needs:
//   exit.log             how far the app's last exit got
//   server.log           the app's WebUI port (when it stopped working, and why)
//   console-control.log  why console control wasn't answering, as + › Console control said
//   agentd.log           the chat agent (the app closed)
//   sysmodule.log        the sysmodule (its ports, the chat agent, memory)
//   overlay.log          the in-game overlay
// Each keeps its last 64 KB, then the older part goes to <name>.1.
#pragma once

#include <string>

#include "vfs.hpp"

namespace oc::logs {

inline std::string dir(const std::string& data_dir) { return data_dir + "/logs"; }
inline std::string path(const std::string& data_dir, const std::string& name) { return dir(data_dir) + "/" + name; }

// A log where an older version kept it (and its ".1") goes to its place in
// logs/; when that one exists already, the old one goes.
inline void adopt(const std::string& from, const std::string& to) {
    for (const char* ext : {"", ".1"}) {
        std::string a = from + ext, b = to + ext;
        if (!vfs::is_file(a)) continue;
        vfs::mkdirs(vfs::dirname(b));
        if (vfs::is_file(b) || !vfs::rename(a, b)) vfs::remove_file(a);
    }
}

// Every log an older version left elsewhere in the data folder.
inline void adopt_old(const std::string& data_dir) {
    adopt(data_dir + "/exit.log", path(data_dir, "exit.log"));
    adopt(data_dir + "/server.log", path(data_dir, "server.log"));
    adopt(data_dir + "/console-control.log", path(data_dir, "console-control.log"));
    adopt(data_dir + "/agentd/agentd.log", path(data_dir, "agentd.log"));
    adopt(data_dir + "/sysmodule/web.log", path(data_dir, "sysmodule.log"));
    adopt(data_dir + "/overlay.log", path(data_dir, "overlay.log"));
}

}  // namespace oc::logs
