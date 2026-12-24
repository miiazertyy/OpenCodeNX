// report_app.cpp — the report for help as the app makes it (report.hpp):
// the app's own facts first, then the sysmodule's status when it answers.
// Nothing secret: the console control key is taken out, providers are named
// without their keys.
#include <ctime>
#include <mutex>

#include "console_ctl.hpp"
#include "engine.hpp"
#include "platform/platform.hpp"
#include "report.hpp"
#include "updater.hpp"
#include "util.hpp"
#include "vfs.hpp"

namespace oc::report {

Result make(Engine& e, const std::string& by, std::string* zip) {
    static std::mutex one_at_a_time;
    std::lock_guard<std::mutex> g(one_at_a_time);
    Options o;
    o.data_dir = vfs::real(e.data_dir());
    o.sd_root = vfs::real("/");
    while (!o.sd_root.empty() && o.sd_root.back() == '/') o.sd_root.pop_back();
    o.out = o.data_dir + "/logs/report.zip";
    o.made_by = by + ", OpenCodeNX " + updater::current_version() + (updater::is_dev_build() ? " (development build)" : "");
    int64_t now = (int64_t)time(nullptr);
    o.now = now > 946684800 ? now : 0;

    std::string t = "Running on: " + platform::name() + "\n";
    t += "The console has been on for " + std::to_string(platform::uptime_ms() / 60000) + " min\n";
    uint64_t used = 0, total = 0, sys_free = 0, sys_total = 0;
    if (platform::memory_info(&used, &total)) t += "The app's memory: " + human_bytes(used) + " used of " + human_bytes(total) + "\n";
    platform::HeapInfo h = platform::heap_info();
    if (h.used || h.free) t += "The app's heap: " + human_bytes(h.used) + " used, " + human_bytes(h.free) + " free\n";
    if (platform::system_memory(sys_free, sys_total)) t += "System pool: " + human_bytes(sys_free) + " free of " + human_bytes(sys_total) + "\n";
    int64_t threads = 0;
    if (platform::system_threads_left(threads)) t += "Left in the System resource limit: " + std::to_string(threads) + " threads\n";
    t += "Threads in the app: " + std::to_string(platform::live_threads()) + "\n";
    t += "Model for new chats: " + (e.config().model.empty() ? std::string("(none)") : e.config().model) + "\n";

    t += "\nThe console (the app's view):\n" + platform::system_info().dump(2) + "\n";
    Json cs = console::state(e);
    cs.erase("token");
    t += "\nConsole control (the app's view):\n" + cs.dump(2) + "\n";
    console::Target tg;
    std::string err;
    if (cs["running"].boolean() && console::target(e, tg, err)) {
        console::Reply r = console::call(tg, "GET", "/v1/status", "", 5);
        t += "\nSysmodule status (GET /v1/status):\n" + (r.ok() ? r.json.dump(2) : "it didn't answer: " + r.message()) + "\n";
        r = console::call(tg, "GET", "/v1/sysmodules", "", 5);
        if (r.ok()) {
            t += "\nSysmodules that run, and their RAM:\n";
            for (const auto& m : r.json["sysmodules"].elements())
                if (m["running"].boolean())
                    t += "  " + (m["name"].str().empty() ? m["id"].str() : m["name"].str()) + ": " +
                         (m.has("memory") ? human_bytes((uint64_t)m["memory"].number()) : std::string("not known")) + "\n";
        }
    }
    o.info = t;

    std::vector<platform::Title> titles;
    bool listed = false;
    o.name_of = [&](const std::string& id) {
        if (!listed) {
            listed = true;
            platform::list_titles(titles, nullptr);
        }
        for (const auto& ti : titles) {
            char b[20];
            snprintf(b, sizeof b, "%016llX", (unsigned long long)ti.id);
            if (id == b) return ti.name;
        }
        return std::string();
    };
    Result r = write(o);
    if (r.ok && zip && !vfs::read_file(e.data_dir() + "/logs/report.zip", *zip, 64u << 20)) {
        r.ok = false;
        r.error = "the report couldn't be read back";
    }
    return r;
}

}  // namespace oc::report
