// ctl_sysmods.cpp: the console's other sysmodules (/v1/sysmodules): which
// are installed, which run, the RAM each takes, and switching them on and
// off. On: started now and with the console (flags/boot2.flag); off: stopped
// now and not started any more. A sysmodule whose toolbox.json asks for a
// restart (or that has none, so nothing says it can stop) changes at the
// next one only, as the sysmodule menus of Ultrahand and Tesla do it.
#include "ctl.hpp"

#include "../../src/core/sysmodule_names.hpp"

#include <dirent.h>
#include <sys/stat.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace ocnxd {

namespace {

constexpr uint64_t kSelf = 0x420000000000C0DEull;
constexpr uint64_t kStartFree = 3ull << 20;   // system memory left to start one more

std::string hex16(uint64_t v) {
    char b[24];
    snprintf(b, sizeof b, "%016llX", (unsigned long long)v);
    return b;
}

// Nintendo's own system modules and applets, which a folder in contents may
// patch: they are never switched on or off.
bool system_id(uint64_t id) {
    uint64_t low = id - 0x0100000000000000ull;
    return low < 0x100 || (low >= 0x800 && low < 0xC00) || (low >= 0x1000 && low < 0x2000) || (low >= 0x10000 && (id >> 56) == 0x01);
}

bool exists(const std::string& p) {
    struct stat st;
    return stat(p.c_str(), &st) == 0;
}

struct Mod {
    std::string name, dir;
    bool boot = false, reboot = true, toolbox = false;
};

// What the SD card says about one; false when there's no sysmodule there.
bool read_mod(const std::string& sd, uint64_t id, Mod& m) {
    m.dir = sd + "/atmosphere/contents/" + hex16(id);
    m.boot = exists(m.dir + "/flags/boot2.flag");
    char buf[1024];
    size_t n = 0;
    if (FILE* f = fopen((m.dir + "/toolbox.json").c_str(), "rb")) {
        n = fread(buf, 1, sizeof buf, f);
        fclose(f);
    }
    Json t = Json::parse_or(std::string(buf, n), Json());
    if (t.is_object()) {
        m.toolbox = true;
        m.name = t["name"].str().substr(0, 64);
        m.reboot = t["requires_reboot"].boolean(true);
    }
    if (m.name.empty()) m.name = oc::sysmodule_name(hex16(id));
    return m.boot || m.toolbox || exists(m.dir + "/exefs.nsp");
}

}  // namespace

bool Server::sysmodules(bool all, Json& res, std::string& err) {
    std::vector<Backend::Proc> procs;
    be_.processes(procs);
    auto running = [&](uint64_t id) -> const Backend::Proc* {
        for (const auto& p : procs)
            if (p.program_id == id) return &p;
        return nullptr;
    };
    Json arr = Json::array();
    DIR* d = opendir((sd_root_ + "/atmosphere/contents").c_str());
    if (!d) { err = "the SD card has no /atmosphere/contents folder"; return false; }
    std::vector<uint64_t> ids;
    while (dirent* e = readdir(d)) {
        char* end = nullptr;
        uint64_t id = strtoull(e->d_name, &end, 16);
        if (strlen(e->d_name) == 16 && end && !*end && !system_id(id)) ids.push_back(id);
    }
    closedir(d);
    std::sort(ids.begin(), ids.end());
    for (uint64_t id : ids) {
        Mod m;
        if (!read_mod(sd_root_, id, m)) continue;
        Json j = Json::object();
        j["id"] = hex16(id);
        j["name"] = m.name;
        j["boot"] = m.boot;
        const Backend::Proc* p = running(id);
        j["running"] = p != nullptr;
        if (p && p->memory) j["memory"] = (double)p->memory;
        j["needs_restart"] = m.reboot;
        if (id == kSelf || id == kChatAgent) j["ours"] = true;
        arr.push_back(j);
    }
    res["sysmodules"] = arr;
    std::vector<Backend::Pool> pools;
    be_.memory_pools(pools);
    arr = Json::array();
    for (const auto& p : pools)
        arr.push_back(Json::object().set("name", p.name).set("total", (double)p.total).set("used", (double)p.used));
    res["pools"] = arr;
    uint64_t free = 0;
    if (be_.system_memory(free)) res["system_free"] = (double)free;
    if (all) {
        std::sort(procs.begin(), procs.end(), [](const Backend::Proc& a, const Backend::Proc& b) { return a.memory > b.memory; });
        arr = Json::array();
        for (const auto& p : procs)
            arr.push_back(Json::object().set("id", hex16(p.program_id)).set("pid", (double)p.pid).set("memory", (double)p.memory));
        res["processes"] = arr;
    }
    return true;
}

std::string Server::sysmodules_text() {
    Json r = Json::object();
    std::string err;
    if (!sysmodules(false, r, err)) return "";
    std::vector<std::pair<uint64_t, std::string>> on;
    uint64_t sum = 0;
    for (const auto& m : r["sysmodules"].elements()) {
        if (!m["running"].boolean()) continue;
        uint64_t mem = (uint64_t)m["memory"].number();
        sum += mem;
        on.push_back({mem, m["name"].str().empty() ? m["id"].str() : m["name"].str()});
    }
    if (on.empty()) return "";
    std::sort(on.begin(), on.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    auto mb = [](uint64_t b) {
        char t[32];
        snprintf(t, sizeof t, "%.1f MB", (double)b / 1048576.0);
        return std::string(t);
    };
    std::string t = std::to_string(on.size()) + " running, " + mb(sum) + " in all: ";
    for (size_t i = 0; i < on.size(); i++) t += (i ? ", " : "") + on[i].second + " " + (on[i].first ? mb(on[i].first) : std::string("?"));
    return t;
}

bool Server::sysmodule_set(uint64_t id, bool on, Json& res, std::string& err) {
    if (id == kSelf || id == kChatAgent) {
        err = "that is OpenCodeNX's own: Settings, Console control in the app switches it";
        return false;
    }
    Mod m;
    if (system_id(id) || !read_mod(sd_root_, id, m) || (!m.boot && !exists(m.dir + "/exefs.nsp"))) {
        err = "no sysmodule with that id is installed on the SD card";
        return false;
    }
    std::string flag = m.dir + "/flags/boot2.flag";
    if (on && !m.boot) {
        mkdir((m.dir + "/flags").c_str(), 0777);
        FILE* f = fopen(flag.c_str(), "wb");
        if (!f) { err = "can't write " + flag; return false; }
        fclose(f);
    } else if (!on && m.boot && remove(flag.c_str()) != 0) {
        err = "can't remove " + flag;
        return false;
    }
    bool runs = be_.program_running(id);
    std::string why;
    if (runs != on && !m.reboot) {
        uint64_t free = 0;
        if (on && be_.system_memory(free) && free < kStartFree)
            why = "only " + std::to_string(free >> 10) + " KB of system memory is free";
        else if (on)
            be_.program_start(id, why);
        else if (!be_.program_stop(id))
            why = "the console didn't stop it";
        for (int i = 0; i < 20 && why.empty() && (runs = be_.program_running(id)) != on; i++) be_.sleep_ms(100);
        if (why.empty() && runs != on) why = on ? "it ended right after it started" : "it is still running";
    }
    note("sysmodule " + hex16(id) + (m.name.empty() ? "" : " (" + m.name + ")") + (on ? ": on" : ": off") +
         (runs == on ? "" : m.reboot ? ", at the next restart" : ", " + why));
    res["id"] = hex16(id);
    res["name"] = m.name;
    res["boot"] = on;
    res["running"] = runs;
    if (runs != on) {
        res["needs_restart"] = true;
        if (!why.empty()) res["error_now"] = why;
    }
    return true;
}

}  // namespace ocnxd
