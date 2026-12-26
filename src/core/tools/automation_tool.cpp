// automation_tool.cpp — the automation tool: prompts that run on a schedule,
// made and managed by the agent, as OpenCode's automation tools do.
#include <algorithm>
#include <ctime>

#include "../../platform/platform.hpp"
#include "../automation.hpp"
#include "../engine.hpp"
#include "../util.hpp"
#include "tool.hpp"
#include "tools_internal.hpp"

namespace oc {

// "in 20m", "every 2h", "hourly :15", "daily 09:00", "weekdays 7:30",
// "mon,thu 18:00", "2026-12-24 18:00" or "18:00" (the next one), local time.
bool parse_when(const std::string& text, int64_t now, const std::function<int(int64_t)>& offset, Schedule& out, std::string* err) {
    static const char* const kDays[] = {"sun", "mon", "tue", "wed", "thu", "fri", "sat"};
    out = Schedule();
    std::string s = to_lower(trim(text));
    auto bad = [&] {
        if (err) *err = "\"" + text + "\" isn't a time: write in 20m, every 2h, hourly, daily 09:00, weekdays 09:00, mon,thu 18:30, 18:30 or 2026-12-24 18:30";
        return false;
    };
    // "20m", "2 hours", "1 day": minutes.
    auto length = [](const std::string& t) -> int64_t {
        char* end = nullptr;
        double n = strtod(t.c_str(), &end);
        std::string unit = trim(std::string(end));
        double m = unit.empty() ? 0 : unit[0] == 'm' && !starts_with(unit, "mo") ? 1 : unit[0] == 'h' ? 60 : unit[0] == 'd' ? 1440 : unit[0] == 'w' ? 10080 : 0;
        if (end == t.c_str()) return 0;
        return n * m >= 1 && n * m <= 525600 ? (int64_t)(n * m + 0.5) : 0;
    };
    auto clock = [](const std::string& t, int& h, int& m) {
        int n = 0;
        m = 0;
        char half = 0;
        if (sscanf(t.c_str(), "%2d:%2d%n", &h, &m, &n) != 2) { n = 0; m = 0; if (sscanf(t.c_str(), "%2d%n", &h, &n) != 1) return false; }
        std::string rest = trim(t.substr((size_t)n));
        if (rest == "am" || rest == "pm") half = rest[0];
        else if (!rest.empty() || t.find(':') == std::string::npos) return false;
        if (half && (h < 1 || h > 12)) return false;
        if (half) h = h % 12 + (half == 'p' ? 12 : 0);
        return h >= 0 && h < 24 && m >= 0 && m < 60;
    };
    if (starts_with(s, "in ")) {
        int64_t m = length(trim(s.substr(3)));
        if (!m) return bad();
        out.kind = "once";
        out.at = now + m * 60000;
        return true;
    }
    if (starts_with(s, "every ")) {
        std::string t = trim(s.substr(6));
        if (t == "hour") t = "1h";
        if (t == "minute") t = "1m";
        if (int64_t m = length(t)) {
            out.kind = "interval";
            out.every = (int)m;
            return out.valid(err);
        }
        s = starts_with(t, "day") ? "daily" + t.substr(3) : starts_with(t, "weekday") ? "weekdays" + t.substr(starts_with(t, "weekdays") ? 8 : 7) : t;
    }
    s = replace_all(s, " at ", " ");
    if (s == "hourly" || starts_with(s, "hourly ")) {
        out.kind = "hourly";
        out.minute = 0;
        std::string t = trim(s.substr(6));
        if (!t.empty() && (sscanf(t.c_str(), t[0] == ':' ? ":%d" : "%d", &out.minute) != 1)) return bad();
        return out.valid(err) || bad();
    }
    int y = 0, mo = 0, d = 0, n = 0;
    if (sscanf(s.c_str(), "%4d-%2d-%2d%n", &y, &mo, &d, &n) == 3) {
        std::string t = trim(replace_all(s.substr((size_t)n), "t", " "));
        if (std::count(t.begin(), t.end(), ':') == 2) t = t.substr(0, t.rfind(':'));
        if (!clock(t, out.hour, out.minute)) return bad();
        char iso[32];
        snprintf(iso, sizeof iso, "%04d-%02d-%02dT%02d:%02d:00", y, mo, d, out.hour, out.minute);
        int64_t local = parse_utc(iso, false);
        if (!local) return bad();
        int64_t at = local - (int64_t)offset(local) * 1000;
        out.kind = "once";
        out.at = local - (int64_t)offset(at) * 1000;   // the zone as it is then
        return true;
    }
    if (clock(s, out.hour, out.minute)) {   // the next time the clock says so
        Schedule daily = out;
        daily.kind = "daily";
        out.kind = "once";
        out.at = daily.next_after(now, offset);
        return true;
    }
    size_t sp = s.find_last_of(' ');
    if (sp != std::string::npos && (trim(s.substr(sp)) == "am" || trim(s.substr(sp)) == "pm")) sp = s.find_last_of(' ', sp - 1);
    if (sp == std::string::npos || !clock(trim(s.substr(sp)), out.hour, out.minute)) return bad();
    std::string on = trim(s.substr(0, sp));
    if (on == "daily" || on == "weekdays") { out.kind = on; return true; }
    out.kind = "weekly";
    if (on == "weekend" || on == "weekends") { out.days = {0, 6}; return true; }
    on = replace_all(replace_all(on, " and ", ","), " ", ",");
    for (const auto& w : split(on, ',', false)) {
        int k = 0;
        while (k < 7 && !starts_with(w, kDays[k])) k++;
        if (k == 7) return bad();
        if (std::find(out.days.begin(), out.days.end(), k) == out.days.end()) out.days.push_back(k);
    }
    std::sort(out.days.begin(), out.days.end());
    return !out.days.empty() || bad();
}

namespace {

std::string local_time(int64_t ms) {
    if (!ms) return "";
    time_t t = (time_t)(ms / 1000 + platform::utc_offset(ms));
    struct tm tmv;
    gmtime_r(&t, &tmv);
    char b[40];
    strftime(b, sizeof b, "%a %Y-%m-%d %H:%M", &tmv);
    return b;
}

std::string line(const Automation& a) {
    std::string p = utf8_truncate(replace_all(a.prompt, "\n", " "), 100);
    std::string l = a.id + "  \"" + a.name + "\"  " + a.schedule.describe() + " · " + a.status;
    if (a.status == "active" && a.next_run) l += " · next " + local_time(a.next_run);
    if (a.last_run) l += " · last " + local_time(a.last_run) + " (" + std::to_string(a.runs) + (a.runs == 1 ? " run)" : " runs)");
    if (!a.last_error.empty()) l += " · failed: " + a.last_error;
    if (!a.session_id.empty()) l += (a.same_session ? " · in " : " · last in ") + a.session_id;
    return l + "\n    " + p;
}

class AutomationTool : public Tool {
public:
    std::string name() const override { return "automation"; }
    std::string description() const override {
        return "Prompts that run by themselves: at a time, every so often, or on days of the week. Use it when the user asks to schedule, "
               "remind, repeat or check back on something, in place of waiting or polling. They run while OpenCodeNX is open (or its chat "
               "agent works); one missed while it was closed waits for its next time.\n"
               "- create: prompt is what the agent is asked at that time, so write it whole. session says where: a new session each time, "
               "the same one every time, or this one (reminders, follow-ups).\n"
               "- list: every automation, with its id, next run and last result.\n"
               "- update: changes the fields given. pause, resume, delete, and run (once, now) take an id.\n"
               "Reply with what changed and when it runs next.";
    }
    Json schema() const override {
        return schema_object({{"action", schema_enum("What to do", {"create", "list", "update", "pause", "resume", "delete", "run"})},
                              {"id", schema_string("The automation (aut_...): every action but create and list")},
                              {"name", schema_string("A short name")},
                              {"prompt", schema_string("What the agent is asked to do")},
                              {"when", schema_string("In local time: \"in 20m\", \"every 2h\", \"hourly\", \"daily 09:00\", \"weekdays 09:00\", \"mon,thu 18:30\", \"18:30\" or \"2026-12-24 18:30\"")},
                              {"session", schema_enum("Where it runs (default new)", {"new", "same", "this"})},
                              {"agent", schema_string("The agent (default: the default one)")},
                              {"model", schema_string("provider/model (default: the default one)")},
                              {"directory", schema_string("The folder it works in (default: this session's)")}},
                             {"action"});
    }
    std::string title(const Json& in) const override {
        std::string a = in["action"].str("list"), what = in["name"].str(in["id"].str());
        return a + (what.empty() ? "" : " " + what);
    }
    bool offered(Engine& e) const override { return e.config().automations; }
    std::vector<PermissionNeed> permissions(const Json& in, const ToolContext& ctx) const override {
        std::string a = in["action"].str();
        if (a == "list" || a == "pause") return {};
        PermissionNeed n;
        n.action = "automation";
        n.resources = {a};
        n.always = {a};
        std::string what = in["name"].str();
        Automation old;
        if (what.empty() && ctx.engine && ctx.engine->automations().get(in["id"].str(), old)) what = old.name;
        if (what.empty()) what = utf8_truncate(in["prompt"].str(in["id"].str()), 60);
        n.title = std::string(a == "create" ? "Create" : a == "update" ? "Change" : a == "resume" ? "Resume" : a == "run" ? "Run" : "Delete") +
                  " the automation " + what + (in["when"].str().empty() ? "" : " (" + in["when"].str() + ")");
        n.metadata = Json::object();
        n.metadata["input"] = in;
        return {n};
    }

    ToolResult execute(const Json& in, ToolContext& ctx) override {
        if (!ctx.engine) return ToolResult::fail("Automations need the engine");
        Engine& e = *ctx.engine;
        Automations& au = e.automations();
        if (!e.config().automations) return ToolResult::fail("Automations are turned off in opencodenx.json (\"automations\": false)");
        const std::string a = in["action"].str(), id = in["id"].str();
        const int64_t now = now_ms();
        ToolResult r;
        r.title = title(in);
        if (a == "list") {
            r.output = "Now: " + local_time(now) + "\n";
            auto all = au.list();
            for (const auto& x : all) r.output += line(x) + "\n";
            if (all.empty()) r.output += "No automations.";
            r.metadata["count"] = (double)all.size();
            return r;
        }
        std::string err;
        Automation got;
        if (a == "delete") {
            if (!au.remove(id)) return ToolResult::fail("Unknown automation '" + id + "'. The list action shows them.");
            r.output = "Deleted " + id + ".";
            return r;
        }
        if (a == "run") {
            std::string sid;
            if (!au.run_now(id, &sid, &err, now)) return ToolResult::fail("It didn't run: " + err);
            r.output = "Running in the session " + sid + ".";
            r.metadata["session_id"] = sid;
            return r;
        }
        Json f = Json::object();
        for (const char* k : {"name", "prompt", "agent", "model"})
            if (in[k].is_string()) f[k] = in[k].str();
        if (!in["model"].str().empty()) {
            const ProviderInfo* p;
            ModelInfo m;
            if (!e.config().resolve_model(in["model"].str(), p, m)) return ToolResult::fail("Unknown model '" + in["model"].str() + "'");
        }
        if (!in["agent"].str().empty() && !e.agents().get(in["agent"].str())) return ToolResult::fail("Unknown agent '" + in["agent"].str() + "'");
        if (in["directory"].is_string() || a == "create") f["cwd"] = resolve_path(ctx, in["directory"].str("."));
        if (in["when"].is_string()) {
            Schedule s;
            if (!parse_when(in["when"].str(), now, au.offset, s, &err)) return ToolResult::fail(err);
            f["schedule"] = s.to_json();
        }
        if (in["session"].is_string()) {
            const std::string where = in["session"].str();
            f["same_session"] = where != "new";
            if (where == "this") f["sessionID"] = ctx.session_id;
        }
        if (a == "pause" || a == "resume") f["status"] = a == "pause" ? "paused" : "active";
        if (a == "create" && !f.has("schedule")) return ToolResult::fail("create needs when");
        if (a != "create" && a != "update" && a != "pause" && a != "resume") return ToolResult::fail("Unknown action '" + a + "'");
        if (a == "update" && f.items().empty()) return ToolResult::fail("update needs a field to change");
        bool ok = a == "create" ? au.create(f, got, &err, now) : au.update(id, f, got, &err, now);
        if (!ok) return ToolResult::fail(err == "no such automation" ? "Unknown automation '" + id + "'. The list action shows them." : err);
        r.output = std::string(a == "create" ? "Created" : a == "pause" ? "Paused" : a == "resume" ? "Resumed" : "Updated") + ": " + line(got);
        r.metadata["id"] = got.id;
        r.metadata["next_run"] = (double)got.next_run;
        return r;
    }
};

}  // namespace

void register_automation_tool(ToolRegistry& reg) { reg.add(std::make_unique<AutomationTool>()); }

}  // namespace oc
