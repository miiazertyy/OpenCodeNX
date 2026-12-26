// automation.cpp — see automation.hpp.
#include "automation.hpp"

#include <algorithm>
#include <cstdio>
#include <ctime>

#include "../platform/platform.hpp"
#include "engine.hpp"
#include "util.hpp"
#include "vfs.hpp"

namespace oc {

namespace {

const char* kDayShort[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};

std::string hhmm(int h, int m) {
    char b[8];
    snprintf(b, sizeof b, "%02d:%02d", h, m);
    return b;
}

int64_t floor_div(int64_t a, int64_t b) { return a >= 0 ? a / b : -((-a + b - 1) / b); }

// "2026-12-08 09:00" in the console's time zone.
std::string local_stamp(int64_t ms, const std::function<int(int64_t)>& offset) {
    time_t t = (time_t)(ms / 1000 + offset(ms));
    struct tm tmv;
    gmtime_r(&t, &tmv);
    char b[32];
    strftime(b, sizeof b, "%Y-%m-%d %H:%M", &tmv);
    return b;
}

const int64_t kMissed = 10 * 60 * 1000;   // older than this when OpenCodeNX starts: skipped

}  // namespace

// ─────────────────────────────── Schedule ───────────────────────────────

Json Schedule::to_json() const {
    Json j = Json::object();
    j["kind"] = kind;
    if (kind == "interval") j["every"] = (double)every;
    else if (kind == "once") j["at"] = (double)at;
    else {
        j["hour"] = (double)hour;
        j["minute"] = (double)minute;
        if (kind == "weekly") {
            Json d = Json::array();
            for (int x : days) d.push_back((double)x);
            j["days"] = d;
        }
    }
    return j;
}

Schedule Schedule::from_json(const Json& j) {
    Schedule s;
    s.kind = j["kind"].str("daily");
    s.hour = (int)j["hour"].integer(9);
    s.minute = (int)j["minute"].integer(0);
    s.every = (int)j["every"].integer(60);
    s.at = j["at"].integer(0);
    for (const auto& d : j["days"].elements()) s.days.push_back((int)d.integer(-1));
    std::sort(s.days.begin(), s.days.end());
    s.days.erase(std::unique(s.days.begin(), s.days.end()), s.days.end());
    return s;
}

bool Schedule::valid(std::string* err) const {
    auto fail = [&](const char* m) { if (err) *err = m; return false; };
    if (kind != "hourly" && kind != "daily" && kind != "weekdays" && kind != "weekly" && kind != "interval" && kind != "once")
        return fail("the schedule is hourly, daily, weekdays, weekly, interval or once");
    if (hour < 0 || hour > 23 || minute < 0 || minute > 59) return fail("the time is HH:MM, from 00:00 to 23:59");
    if (kind == "weekly") {
        if (days.empty()) return fail("pick at least one day");
        for (int d : days)
            if (d < 0 || d > 6) return fail("days go from 0 (Sunday) to 6 (Saturday)");
    }
    if (kind == "interval" && (every < 15 || every > 7 * 24 * 60)) return fail("the interval is from 15 minutes to 7 days");
    if (kind == "once" && at <= 0) return fail("pick when it runs");
    return true;
}

int64_t Schedule::next_after(int64_t after, const std::function<int(int64_t)>& offset) const {
    if (kind == "once") return at > after ? at : 0;
    if (kind == "interval") return after + (int64_t)every * 60000;
    // Work in local seconds, then turn the candidate back into UTC with the
    // offset at that moment (daylight saving moves it).
    int64_t local = floor_div(after, 1000) + offset(after);
    auto to_utc = [&](int64_t lsec) {
        int64_t guess = lsec - offset(after);
        return (lsec - offset(guess * 1000)) * 1000;
    };
    if (kind == "hourly") {
        int64_t hour_start = floor_div(local, 3600) * 3600;
        for (int k = 0; k < 3; k++) {
            int64_t t = to_utc(hour_start + k * 3600 + minute * 60);
            if (t > after) return t;
        }
        return 0;
    }
    int64_t day = floor_div(local, 86400);
    for (int d = 0; d < 9; d++) {
        int wd = (int)(((day + d) % 7 + 11) % 7);   // 1970-01-01 was a Thursday
        if (kind == "weekdays" && (wd == 0 || wd == 6)) continue;
        if (kind == "weekly" && std::find(days.begin(), days.end(), wd) == days.end()) continue;
        int64_t t = to_utc((day + d) * 86400 + hour * 3600 + minute * 60);
        if (t > after) return t;
    }
    return 0;
}

std::string Schedule::describe() const {
    if (kind == "interval") {
        if (every % 1440 == 0) return every == 1440 ? "Every day" : "Every " + std::to_string(every / 1440) + " days";
        if (every % 60 == 0) return every == 60 ? "Every hour" : "Every " + std::to_string(every / 60) + " hours";
        return "Every " + std::to_string(every) + " minutes";
    }
    if (kind == "hourly") return minute ? "Every hour at :" + hhmm(0, minute).substr(3) : "Every hour";
    std::string t = hhmm(hour, minute);
    if (kind == "daily") return "Every day at " + t;
    if (kind == "weekdays") return "Weekdays at " + t;
    if (kind == "weekly") {
        if (days.size() == 7) return "Every day at " + t;
        if (days == std::vector<int>{1, 2, 3, 4, 5}) return "Weekdays at " + t;
        if (days == std::vector<int>{0, 6}) return "Weekends at " + t;
        std::string list;
        for (size_t i = 0; i < days.size(); i++) list += (i ? ", " : "") + std::string(kDayShort[days[i] % 7]);
        return "Every " + list + " at " + t;
    }
    if (kind == "once") return "Once";
    return kind;
}

// ─────────────────────────────── Automation ───────────────────────────────

Json Automation::to_json() const {
    Json j = Json::object();
    j["id"] = id;
    j["name"] = name;
    j["prompt"] = prompt;
    j["agent"] = agent;
    j["model"] = model;
    j["cwd"] = cwd;
    j["schedule"] = schedule.to_json();
    j["status"] = status;
    j["same_session"] = same_session;
    j["sessionID"] = session_id;
    j["time"] = Json::object().set("created", (double)created).set("updated", (double)updated)
                    .set("last_run", (double)last_run).set("next_run", (double)next_run);
    j["runs"] = (double)runs;
    j["last_error"] = last_error;
    return j;
}

Automation Automation::from_json(const Json& j) {
    Automation a;
    a.id = j["id"].str();
    a.name = j["name"].str();
    a.prompt = j["prompt"].str();
    a.agent = j["agent"].str();
    a.model = j["model"].str();
    a.cwd = j["cwd"].str("/");
    a.schedule = Schedule::from_json(j["schedule"]);
    a.status = j["status"].str("active");
    a.same_session = j["same_session"].boolean(false);
    a.session_id = j["sessionID"].str();
    const Json& t = j["time"];
    a.created = t["created"].integer(0);
    a.updated = t["updated"].integer(0);
    a.last_run = t["last_run"].integer(0);
    a.next_run = t["next_run"].integer(0);
    a.runs = (int)j["runs"].integer(0);
    a.last_error = j["last_error"].str();
    return a;
}

// ─────────────────────────────── Automations ───────────────────────────────

Automations::Automations(Engine& e) : offset(platform::utc_offset), e_(e) {}

void Automations::load(const std::string& path, int64_t now) {
    std::lock_guard<std::mutex> lk(mu_);
    path_ = path;
    items_.clear();
    std::string text;
    if (!vfs::read_file(path, text, 4u << 20)) return;
    Json j = Json::parse_or(text, Json());
    bool changed = false;
    for (const auto& x : j["automations"].elements()) {
        Automation a = Automation::from_json(x);
        if (a.id.empty() || a.prompt.empty()) continue;
        // Missed while OpenCodeNX was closed: plan the next one instead.
        if (a.status == "active" && (a.next_run == 0 || a.next_run < now - kMissed)) {
            a.next_run = a.schedule.next_after(now, offset);
            if (!a.next_run) a.status = "completed";
            changed = true;
        }
        items_.push_back(a);
    }
    if (changed) save_locked();
}

void Automations::save_locked() {
    if (path_.empty()) return;
    Json arr = Json::array();
    for (const auto& a : items_) arr.push_back(a.to_json());
    Json j = Json::object();
    j["automations"] = arr;
    vfs::write_file_atomic(path_, j.dump(2));
}

void Automations::emit(const Automation& a) {
    e_.emit("automation.updated", Json::object().set("automation", a.to_json()));
}

std::vector<Automation> Automations::list() {
    std::lock_guard<std::mutex> lk(mu_);
    return items_;
}

bool Automations::get(const std::string& id, Automation& out) {
    std::lock_guard<std::mutex> lk(mu_);
    for (const auto& a : items_)
        if (a.id == id) { out = a; return true; }
    return false;
}

bool Automations::apply(Automation& a, const Json& f, std::string* err, int64_t now) {
    auto fail = [&](const std::string& m) { if (err) *err = m; return false; };
    Automation b = a;
    if (f.has("prompt")) b.prompt = trim(f["prompt"].str());
    if (b.prompt.empty()) return fail("write what the agent should do");
    if (f.has("name")) b.name = trim(f["name"].str());
    if (b.name.empty()) {
        std::string first = b.prompt.substr(0, b.prompt.find('\n'));
        b.name = utf8_truncate(first, 48);
    }
    if (f.has("agent")) b.agent = f["agent"].str();
    if (f.has("model")) b.model = f["model"].str();
    if (f.has("cwd")) {
        b.cwd = vfs::normalize("/", f["cwd"].str("/"));
        vfs::Stat st = vfs::stat(b.cwd);
        if (!st.exists || !st.is_dir) return fail("no such folder: " + b.cwd);
    }
    if (f.has("same_session")) b.same_session = f["same_session"].boolean(false);
    if (f.has("sessionID")) b.session_id = f["sessionID"].str();   // where a same_session one runs
    bool replan = false;
    if (f.has("schedule")) {
        b.schedule = Schedule::from_json(f["schedule"]);
        if (!b.schedule.valid(err)) return false;
        if (b.schedule.kind == "once" && b.schedule.at <= now) return fail("that time has passed");
        replan = true;
    }
    if (f.has("status")) {
        std::string s = f["status"].str();
        if (s != "active" && s != "paused") return fail("the status is active or paused");
        if (s != b.status) replan = true;
        b.status = s;
    }
    if (replan || b.created == 0) {
        if (b.status == "completed") b.status = "active";   // a new schedule starts it again
        b.next_run = b.status == "active" ? b.schedule.next_after(now, offset) : 0;
        if (b.status == "active" && !b.next_run) return fail("that schedule never runs");
    }
    a = b;
    return true;
}

bool Automations::create(const Json& fields, Automation& out, std::string* err, int64_t now) {
    Automation a;
    if (!fields.has("schedule")) { if (err) *err = "pick a schedule"; return false; }
    if (!apply(a, fields, err, now)) return false;
    a.id = new_id("aut");
    a.created = a.updated = now;
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (items_.size() >= 100) { if (err) *err = "that's 100 automations already"; return false; }
        items_.push_back(a);
        save_locked();
    }
    emit(a);
    out = a;
    return true;
}

bool Automations::update(const std::string& id, const Json& fields, Automation& out, std::string* err, int64_t now) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = std::find_if(items_.begin(), items_.end(), [&](const Automation& a) { return a.id == id; });
        if (it == items_.end()) { if (err) *err = "no such automation"; return false; }
        if (!apply(*it, fields, err, now)) return false;
        it->updated = now;
        out = *it;
        save_locked();
    }
    emit(out);
    return true;
}

bool Automations::remove(const std::string& id) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = std::find_if(items_.begin(), items_.end(), [&](const Automation& a) { return a.id == id; });
        if (it == items_.end()) return false;
        items_.erase(it);
        save_locked();
    }
    e_.emit("automation.deleted", Json::object().set("id", id));
    return true;
}

// Opens the run's session and sends the prompt (the turn runs on its own thread).
bool Automations::start(const Automation& a, int64_t now, std::string& sid, std::string* err) {
    if (a.same_session && !a.session_id.empty() && e_.has_session(a.session_id)) {
        sid = a.session_id;
    } else {
        sid = e_.create_session("", a.name + " · " + local_stamp(now, offset), a.agent);
        if (sid.empty()) { if (err) *err = "couldn't create a session"; return false; }
        if (a.cwd != "/") e_.set_session_cwd(sid, a.cwd);
        if (!a.model.empty()) e_.set_session_model(sid, a.model);
    }
    PromptInput in;
    in.session_id = sid;
    in.text = a.prompt;
    in.agent = a.agent;
    in.model = a.model;
    return e_.prompt(in, err);
}

void Automations::finish_run(const std::string& id, const std::string& sid, const std::string& err, int64_t now, bool scheduled) {
    Automation copy;
    {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = std::find_if(items_.begin(), items_.end(), [&](const Automation& a) { return a.id == id; });
        if (it == items_.end()) return;
        it->last_run = now;
        it->runs++;
        it->last_error = err;
        if (!sid.empty()) it->session_id = sid;
        if (scheduled && it->status == "active") {
            it->next_run = it->schedule.next_after(now, offset);
            if (!it->next_run) it->status = "completed";
        }
        copy = *it;
        save_locked();
    }
    emit(copy);
}

bool Automations::run_now(const std::string& id, std::string* session_id, std::string* err, int64_t now) {
    Automation a;
    if (!get(id, a)) { if (err) *err = "no such automation"; return false; }
    std::string sid, e;
    bool ok = start(a, now, sid, &e);
    finish_run(id, sid, ok ? "" : e, now, false);
    if (session_id) *session_id = sid;
    if (!ok && err) *err = e;
    return ok;
}

void Automations::tick(int64_t now) {
    std::vector<Automation> due;
    {
        std::lock_guard<std::mutex> lk(mu_);
        for (auto& a : items_) {
            if (a.status != "active" || !a.next_run || now < a.next_run) continue;
            if (now - a.next_run > kMissed) {
                // The console slept through it: wait for the next one.
                a.next_run = a.schedule.next_after(now, offset);
                if (!a.next_run) a.status = "completed";
                save_locked();
                continue;
            }
            a.next_run = 0;   // not twice
            due.push_back(a);
        }
    }
    for (const auto& a : due) {
        std::string sid, err;
        bool ok = start(a, now, sid, &err);
        finish_run(a.id, sid, ok ? "" : err, now, true);
    }
}

}  // namespace oc
