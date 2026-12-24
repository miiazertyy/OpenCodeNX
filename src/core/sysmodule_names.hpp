// sysmodule_names.hpp: the names well-known sysmodules go by, for those
// without a toolbox.json. Shared by the app, the chat agent and the sysmodule.
#pragma once

#include <string>

namespace oc {

// By the 16-digit id; "" when it isn't a known one.
inline const char* sysmodule_name(const std::string& id) {
    static const char* const kNames[][2] = {
        {"420000000000C0DE", "OpenCodeNX's sysmodule"},
        {"420000000000C0DF", "OpenCodeNX's chat agent"},
        {"420000000007E51A", "nx-ovlloader (overlays)"},
        {"00FF0000636C6BFF", "sys-clk"},
        {"690000000000000D", "sys-con"},
        {"010000000000BD00", "MissionControl"},
        {"4200000000000010", "ldn_mitm"},
        {"0100000000000352", "emuiibo"},
        {"0100000000000F12", "Fizeau"},
        {"00FF0000A53BB665", "SysDVR"},
        {"0100000000000C20", "Switch Frame Tap"},
    };
    std::string u = id;
    for (auto& c : u) c = (char)(c >= 'a' && c <= 'z' ? c - 32 : c);
    for (const auto& k : kNames)
        if (u == k[0]) return k[1];
    return "";
}

}  // namespace oc
