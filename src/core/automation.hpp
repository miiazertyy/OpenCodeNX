// automation.hpp — prompts that run on a schedule, like OpenCode's
// Automations: "every day at 9:00", "weekdays", "Mondays and Fridays",
// "every hour", "every 30 minutes" or once. They run while OpenCodeNX is
// open (on the console, or `opencodenx serve` on a PC, which can drive the
// console through ocnxd while the app is closed); a run missed while it
// was closed is skipped, not caught up.
#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

#include "json.hpp"

namespace oc {

class Engine;

struct Schedule {
    std::string kind = "daily";   // hourly | daily | weekdays | weekly | interval | once
    int hour = 9, minute = 0;     // the time of day (hourly uses the minute)
    std::vector<int> days;        // weekly: 0 = Sunday … 6 = Saturday
    int every = 60;               // interval: minutes
    int64_t at = 0;               // once: epoch ms

    Json to_json() const;
    static Schedule from_json(const Json& j);
    // Checks the fields; err says what is wrong.
    bool valid(std::string* err) const;
    // The first run strictly after `after` (epoch ms), 0 for none. offset
    // gives the time zone's seconds east of UTC at a moment.
    int64_t next_after(int64_t after, const std::function<int(int64_t)>& offset) const;
    std::string describe() const;  // "Every day at 09:00"
};

struct Automation {
    std::string id, name, prompt, agent, model, cwd = "/";
    Schedule schedule;
    std::string status = "active";   // active | paused | completed
    bool same_session = false;       // every run in one session, instead of a new one each time
    std::string session_id;          // the last run's session
    int64_t created = 0, updated = 0, last_run = 0, next_run = 0;
    int runs = 0;
    std::string last_error;

    Json to_json() const;
    static Automation from_json(const Json& j);
};

// "in 20m", "every 2h", "daily 09:00", "mon,thu 18:30", "2026-12-24 18:30"…
// in local time (automation_tool.cpp).
bool parse_when(const std::string& text, int64_t now, const std::function<int(int64_t)>& offset, Schedule& out, std::string* err);

class Automations {
public:
    explicit Automations(Engine& e);
    // Reads the list (<data>/automations.json) and plans the next runs.
    void load(const std::string& path, int64_t now);
    std::vector<Automation> list();
    bool get(const std::string& id, Automation& out);
    // From JSON fields (name, prompt, agent, model, cwd, schedule, status,
    // same_session). err says what is wrong.
    bool create(const Json& fields, Automation& out, std::string* err, int64_t now);
    bool update(const std::string& id, const Json& fields, Automation& out, std::string* err, int64_t now);
    bool remove(const std::string& id);
    // Starts a run now, whatever the schedule. session_id gets its session.
    bool run_now(const std::string& id, std::string* session_id, std::string* err, int64_t now);
    // Starts what is due. Called every few seconds.
    void tick(int64_t now);
    // For tests: the time zone (defaults to the platform's), and the engine's
    // own ticks by the clock turned off, so that only the test's ticks run.
    std::function<int(int64_t)> offset;
    std::atomic<bool> clock_ticks{true};

private:
    bool apply(Automation& a, const Json& f, std::string* err, int64_t now);
    bool start(const Automation& a, int64_t now, std::string& sid, std::string* err);
    void finish_run(const std::string& id, const std::string& sid, const std::string& err, int64_t now, bool scheduled);
    void save_locked();
    void emit(const Automation& a);

    Engine& e_;
    std::mutex mu_;
    std::string path_;
    std::vector<Automation> items_;
};

}  // namespace oc
