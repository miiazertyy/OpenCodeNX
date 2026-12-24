// sysmodules_tool.cpp: the console's other sysmodules, through OpenCodeNX's
// own (sysmodule/source/ctl_sysmods.cpp): what is installed, what runs, the
// RAM it takes, and switching one on or off.
#include <cmath>
#include <cstdio>
#include <cstdlib>

#include "../console_ctl.hpp"
#include "../engine.hpp"
#include "../sysmodule_names.hpp"
#include "../vfs.hpp"
#include "tool.hpp"
#include "tools_internal.hpp"

namespace oc {
namespace {

std::string mb(double bytes) {
    char b[32];
    double m = bytes / (1024.0 * 1024.0);
    snprintf(b, sizeof b, m < 10 ? "%.1f MB" : "%.0f MB", m);
    return b;
}

// The name a sysmodule's own answer has, or the one a known id is known by.
std::string name_of(const Json& m) {
    std::string n = m["name"].str();
    return n.empty() ? sysmodule_name(m["id"].str()) : n;
}

class SysmodulesTool : public Tool {
public:
    std::string name() const override { return "sysmodules"; }
    std::string description() const override {
        return "The console's sysmodules (sys-clk, MissionControl, sys-ftpd...): list shows the installed ones, whether each is on (starts "
               "with the console) and running, the RAM it takes, and how much of the console's memory is used and free; all: true adds "
               "every other process with its RAM, by program id. enable starts one now and with the console, disable stops it and keeps "
               "it from starting; one that needs a restart changes at the next one. Sysmodules share a few MB of system memory, so "
               "switching off one that isn't needed makes room for another.";
    }
    Json schema() const override {
        return schema_object({{"action", schema_enum("What to do", {"list", "enable", "disable"})},
                              {"id", schema_string("enable, disable: the sysmodule's 16-digit id, from list")},
                              {"all", schema_bool("list: the system's own processes too")}},
                             {"action"});
    }
    bool offered(Engine& e) const override {
        console::Target t;
        std::string err;
        return console::target(e, t, err);
    }
    std::string title(const Json& in) const override {
        std::string a = in["action"].str(), id = in["id"].str();
        if (a == "list") return "sysmodules";
        std::string n = sysmodule_name(id);
        if (n.empty() && id.size() == 16 && id.find('/') == std::string::npos) {
            // Its own name, when this is the console's SD card.
            std::string data;
            if (vfs::read_file("/atmosphere/contents/" + id + "/toolbox.json", data)) n = Json::parse_or(data)["name"].str().substr(0, 64);
        }
        return "sysmodules: " + a + " " + (n.empty() ? id : n);
    }
    std::vector<PermissionNeed> permissions(const Json& in, const ToolContext&) const override {
        std::string a = in["action"].str();
        if (a != "enable" && a != "disable") return {};
        PermissionNeed n;
        n.action = "console";
        n.resources = {"sysmodules"};
        n.title = title(in);
        return {n};
    }
    ToolResult execute(const Json& in, ToolContext& ctx) override {
        console::Target t;
        std::string err, a = in["action"].str();
        if (!console::target(*ctx.engine, t, err)) return ToolResult::fail(err);
        t.cancel = ctx.cancel;
        ToolResult r;
        if (a == "list") {
            bool all = in["all"].boolean();
            console::Reply rep = console::call(t, "GET", all ? "/v1/sysmodules?all=1" : "/v1/sysmodules");
            if (!rep.ok()) return failed(rep);
            r = ToolResult();
            r.output = memory(rep.json);
            for (const auto& m : rep.json["sysmodules"].elements()) {
                bool boot = m["boot"].boolean(), runs = m["running"].boolean();
                r.output += m["id"].str() + "  " + name_of(m) + ": " + (boot ? "on" : "off") +
                            (runs ? (boot ? ", running" : ", still running until the restart") : boot ? ", not running" : "") +
                            (m["memory"].number() > 0 ? ", " + mb(m["memory"].number()) : "") +
                            (m["ours"].boolean() ? " (OpenCodeNX's own)"
                             : m["id"].str() == "420000000007E51A" ? " (OpenCodeNX's overlay runs in it)"
                             : m["needs_restart"].boolean() ? " (changes at a restart)" : "") + "\n";
            }
            if (!rep.json["sysmodules"].size()) r.output += "No sysmodules installed.\n";
            if (all) {
                r.output += "All processes, by RAM:\n";
                for (const auto& p : rep.json["processes"].elements()) {
                    std::string n = sysmodule_name(p["id"].str());
                    r.output += p["id"].str() + "  " + (p["memory"].number() > 0 ? mb(p["memory"].number()) : "?") + (n.empty() ? "" : "  " + n) + "\n";
                }
            }
        } else if (a == "enable" || a == "disable") {
            bool on = a == "enable";
            Json body = Json::object();
            body["id"] = in["id"].str();
            body["on"] = on;
            console::Reply rep = console::call(t, "POST", "/v1/sysmodules", body.dump());
            if (!rep.ok()) return failed(rep);
            const Json& m = rep.json;
            std::string n = name_of(m);
            r.output = (n.empty() ? m["id"].str() : n) + (on ? " is on: " : " is off: ");
            if (m["running"].boolean() == on) r.output += on ? "it runs now and starts with the console." : "it stopped, and stays off when the console starts.";
            else r.output += (m["error_now"].str().empty() ? std::string("it needs a restart") : m["error_now"].str()) +
                             (on ? ". It starts with the console's next restart." : ". It is gone after the console's next restart.");
        } else {
            return ToolResult::fail("unknown action \"" + a + "\"");
        }
        r.title = title(in);
        return r;
    }

private:
    static ToolResult failed(const console::Reply& rep) {
        if (rep.status == 404) return ToolResult::fail("the console runs an older OpenCodeNX sysmodule: open OpenCodeNX there once to update it");
        return ToolResult::fail(rep.message());
    }
    static std::string memory(const Json& j) {
        std::string s;
        for (const auto& p : j["pools"].elements())
            if (p["total"].number() > 0)
                s += (s.empty() ? "RAM in use: " : ", ") + p["name"].str() + " " + mb(p["used"].number()) + " of " + mb(p["total"].number());
        if (!s.empty()) s += "\n";
        if (j["system_free"].is_number()) s += "Free for sysmodules: " + mb(j["system_free"].number()) + "\n";
        return s;
    }
};

}  // namespace

void register_sysmodules_tool(ToolRegistry& reg) { reg.add(std::make_unique<SysmodulesTool>()); }

}  // namespace oc
