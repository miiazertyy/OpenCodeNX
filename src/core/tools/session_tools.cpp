// session_tools.cpp — todowrite, todoread, question, task (subagents), skill.
#include <algorithm>

#include "../engine.hpp"
#include "../util.hpp"
#include "../vfs.hpp"
#include "tool.hpp"
#include "tools_internal.hpp"

namespace oc {

namespace {

std::string todos_text(const std::vector<Todo>& todos) {
    if (todos.empty()) return "(no todos)";
    std::string out;
    for (const auto& t : todos) {
        const char* box = t.status == "completed" ? "[x]" : t.status == "in_progress" ? "[~]" : t.status == "cancelled" ? "[-]" : "[ ]";
        out += std::string(box) + " " + t.content + (t.priority == "high" ? " (high)" : "") + "\n";
    }
    return out;
}

class TodoWriteTool : public Tool {
public:
    std::string name() const override { return "todowrite"; }
    std::string description() const override {
        return "Creates and updates the task list for this session, shown to the user. Use it for work with 3 or more steps (installing "
               "a CFW setup, a multi-file fix): add the steps first, mark one in_progress before starting it, and mark it completed as "
               "soon as it is done. Send the whole list every time. Skip it for one-step requests.";
    }
    Json schema() const override {
        Json item = schema_object({{"content", schema_string("What to do")},
                                   {"status", schema_enum("Status", {"pending", "in_progress", "completed", "cancelled"})},
                                   {"priority", schema_enum("Priority", {"high", "medium", "low"})},
                                   {"id", schema_string("Stable id")}},
                                  {"content", "status"});
        return schema_object({{"todos", schema_array("The full, updated todo list", item)}}, {"todos"});
    }
    std::string title(const Json& in) const override {
        size_t open = 0;
        for (const auto& t : in["todos"].elements())
            if (t["status"].str() != "completed" && t["status"].str() != "cancelled") open++;
        return std::to_string(open) + " todos";
    }
    ToolResult execute(const Json& in, ToolContext& ctx) override {
        std::vector<Todo> todos;
        int n = 0;
        for (const auto& j : in["todos"].elements()) {
            Todo t;
            t.content = j["content"].str();
            t.status = j["status"].str("pending");
            t.priority = j["priority"].str("medium");
            t.id = j["id"].str(std::to_string(++n));
            if (!t.content.empty()) todos.push_back(t);
        }
        if (ctx.engine) ctx.engine->set_todos(ctx.session_id, todos);
        ToolResult r;
        r.title = title(in);
        Json arr = Json::array();
        for (const auto& t : todos) arr.push_back(t.to_json());
        r.output = todos_text(todos);
        r.metadata["todos"] = arr;
        return r;
    }
};

class TodoReadTool : public Tool {
public:
    std::string name() const override { return "todoread"; }
    std::string description() const override { return "Reads the session's current todo list."; }
    Json schema() const override { return schema_object({}, {}); }
    ToolResult execute(const Json&, ToolContext& ctx) override {
        std::vector<Todo> todos;
        if (ctx.engine) todos = ctx.engine->todos(ctx.session_id);
        ToolResult r;
        r.title = std::to_string(todos.size()) + " todos";
        r.output = todos_text(todos);
        return r;
    }
};

class QuestionTool : public Tool {
public:
    std::string name() const override { return "question"; }
    std::string description() const override {
        return "Asks the user one or more questions with choices, shown as a dialog on the console (they answer with the controller or "
               "touch). Use it when a decision is really theirs (which CFW config to keep, which of several releases to install, "
               "emuMMC vs sysMMC) instead of guessing. Keep labels short; the user can always type their own answer. Set multiple to "
               "allow several choices. Do not ask for permission to run tools: the permission system does that.";
    }
    Json schema() const override {
        Json option = schema_object({{"label", schema_string("Short choice text (1-5 words)")},
                                     {"description", schema_string("What this choice means")}},
                                    {"label"});
        Json q = schema_object({{"question", schema_string("The full question")},
                                {"header", schema_string("Very short label (max 12 chars)")},
                                {"options", schema_array("2-6 choices", option)},
                                {"multiple", schema_bool("Allow several choices")}},
                               {"question", "options"});
        return schema_object({{"questions", schema_array("Questions to ask (1-4)", q)}}, {"questions"});
    }
    std::string title(const Json& in) const override {
        const auto& qs = in["questions"].elements();
        return qs.empty() ? "question" : utf8_truncate(qs[0]["question"].str(), 80);
    }
    ToolResult execute(const Json& in, ToolContext& ctx) override {
        if (!ctx.engine) return ToolResult::fail("No user interface to ask");
        if (in["questions"].elements().empty()) return ToolResult::fail("questions is empty");
        Json answers;
        std::string err;
        if (!ctx.engine->ask_question(ctx, in["questions"], answers, &err)) return ToolResult::fail(err.empty() ? "The user dismissed the question." : err);
        std::string out = "The user answered:\n";
        const auto& qs = in["questions"].elements();
        for (size_t i = 0; i < qs.size(); i++) {
            std::vector<std::string> picked;
            for (const auto& a : answers[i].elements()) picked.push_back(a.str());
            out += "- " + qs[i]["question"].str() + " → " + (picked.empty() ? "(no answer)" : join(picked, ", ")) + "\n";
        }
        ToolResult r;
        r.title = title(in);
        r.output = out;
        r.metadata["answers"] = answers;
        return r;
    }
};

class TaskTool : public Tool {
public:
    std::string name() const override { return "task"; }
    std::string description() const override { return "Runs a subagent in a child session and returns its final answer."; }
    std::string describe(Engine& e) const override {
        std::string d =
            "Starts a subagent: a separate session with its own context that works on a task on its own and returns one final "
            "message. Use it for broad searches across the SD card (explore) or self-contained multi-step jobs (general), so your own "
            "context stays small. Give it a complete, detailed prompt: it starts with only that prompt. Say whether it should only "
            "research or also change files. Its answer is not shown to the user: summarise it. Pass task_id to continue an earlier "
            "subagent session.\n\nWith background: true it starts and returns at once with a task id, and you keep working while it "
            "runs; several background subagents run at the same time. When one ends you get a <task-notification> with its answer. "
            "Meanwhile task_status shows how they are doing, task_wait waits for one and task_cancel stops one. Use the background for "
            "independent pieces of work that take a while; run it in the foreground when you need the answer before going on.\n\n"
            "Available agents:\n";
        for (const AgentInfo* a : e.agents().subagents())
            if (!a->hidden) d += "- " + a->name + ": " + a->description + "\n";
        return d;
    }
    Json schema() const override {
        return schema_object({{"description", schema_string("Short (3-5 words) description of the task")},
                              {"prompt", schema_string("The full task for the agent")},
                              {"subagent_type", schema_string("Which agent to use (e.g. general, explore)")},
                              {"task_id", schema_string("Continue this earlier subagent session")},
                              {"background", schema_bool("Run it in the background and return a task id at once")}},
                             {"description", "prompt", "subagent_type"});
    }
    std::string title(const Json& in) const override { return in["description"].str("task"); }
    std::vector<PermissionNeed> permissions(const Json& in, const ToolContext&) const override {
        PermissionNeed n;
        n.action = "subagent";
        n.resources = {in["subagent_type"].str("general")};
        n.title = "Run the " + n.resources[0] + " agent: " + in["description"].str();
        n.always = {n.resources[0]};
        return {n};
    }
    ToolResult execute(const Json& in, ToolContext& ctx) override {
        if (!ctx.engine) return ToolResult::fail("Subagents need the engine");
        std::string agent = in["subagent_type"].str("general");
        const AgentInfo* a = ctx.engine->agents().get(agent);
        if (!a || a->disabled || !a->is_subagent()) {
            std::vector<std::string> names;
            for (const AgentInfo* s : ctx.engine->agents().subagents()) names.push_back(s->name);
            return ToolResult::fail("Unknown subagent '" + agent + "'. Available: " + join(names, ", "));
        }
        std::string child = in["task_id"].str();
        std::string output, err;
        if (in["background"].boolean()) {
            if (ctx.engine->root_session(ctx.session_id) != ctx.session_id)
                return ToolResult::fail("Background tasks start from the main session; run this one in the foreground (background: false).");
            Engine::BgTask t;
            if (!ctx.engine->start_task(ctx, agent, in["description"].str(), in["prompt"].str(), child, t, &err))
                return ToolResult::fail("The subagent didn't start: " + err);
            ToolResult r;
            r.title = in["description"].str();
            r.metadata["session_id"] = t.child_session;
            r.metadata["agent"] = agent;
            r.metadata["task"] = t.id;
            r.metadata["background"] = true;
            r.output = "Started in the background as task " + t.id + " (its session: " + t.child_session +
                       "). You'll get a <task-notification> with its answer when it ends; keep working meanwhile. "
                       "task_status, task_wait and task_cancel take this id.";
            return r;
        }
        if (ctx.update) {
            Json meta = Json::object();
            meta["agent"] = agent;
            ctx.update(in["description"].str(), meta);
        }
        bool ok = ctx.engine->run_subagent(ctx, agent, in["description"].str(), in["prompt"].str(), child, output, &err);
        ToolResult r;
        r.title = in["description"].str();
        r.metadata["session_id"] = child;
        r.metadata["agent"] = agent;
        if (!ok) {
            r.error = true;
            r.output = "The subagent failed: " + err + (output.empty() ? "" : "\n\nPartial result:\n" + output) + "\n\ntask_id: " + child;
            return r;
        }
        r.output = "<task_result>\n" + output + "\n</task_result>\n\ntask_id: " + child + " (pass it as task_id to continue this subagent)";
        return r;
    }
};

// The background tasks the task and shell tools started (Engine::BgTask).
std::string task_line(const Engine::BgTask& t) {
    std::string s = t.id + "  " + t.status + "  " + (t.kind == "agent" ? "@" + t.agent : "shell") + "  " + t.description;
    if (t.status == "running") s += "  (" + std::to_string((now_ms() - t.started) / 1000) + " s)";
    return s;
}

class TaskStatusTool : public Tool {
public:
    std::string name() const override { return "task_status"; }
    std::string description() const override {
        return "Shows the background tasks of this session (subagents and shell commands started with background: true): "
               "with an id, that task's state and result or output so far; without one, a line per task.";
    }
    Json schema() const override { return schema_object({{"id", schema_string("A task id (tsk_...); leave it out for the list")}}, {}); }
    std::string title(const Json& in) const override { return in["id"].str("Background tasks"); }
    std::vector<PermissionNeed> permissions(const Json&, const ToolContext&) const override { return {}; }
    ToolResult execute(const Json& in, ToolContext& ctx) override {
        if (!ctx.engine) return ToolResult::fail("Background tasks need the engine");
        std::string id = in["id"].str();
        ToolResult r;
        if (id.empty()) {
            auto list = ctx.engine->tasks(ctx.session_id);
            r.title = std::to_string(list.size()) + " background task" + (list.size() == 1 ? "" : "s");
            if (list.empty()) { r.output = "No background tasks in this session."; return r; }
            for (const auto& t : list) r.output += task_line(t) + "\n";
            r.output += "\nPass an id for its result or output.";
            return r;
        }
        Engine::BgTask t;
        if (!ctx.engine->task(id, t)) return ToolResult::fail("Unknown task " + id + ". task_status without an id lists them.");
        r.title = t.description;
        r.output = t.summary();
        if (t.kind == "shell" && t.status == "running" && t.output_bytes > 0) {
            std::string out;
            vfs::read_file(t.log, out, 1 << 20);
            if (out.size() > 4096) out = "…" + out.substr(out.size() - 4096);
            r.output += "\n<output_so_far>\n" + out + "\n</output_so_far>";
        }
        if (t.status != "running" && t.session_id == ctx.session_id) ctx.engine->mark_task_delivered(id);
        r.metadata["task"] = t.to_json();
        return r;
    }
};

class TaskWaitTool : public Tool {
public:
    std::string name() const override { return "task_wait"; }
    std::string description() const override {
        return "Waits for a background task to end and returns its result (a subagent's answer, or a shell command's exit code "
               "and output). Waits up to timeout milliseconds (default 10 minutes, at most 1 hour); if it is still running then, "
               "it says so and the task keeps going.";
    }
    Json schema() const override {
        return schema_object({{"id", schema_string("The task id (tsk_...)")},
                              {"timeout", schema_number("How long to wait, in milliseconds (default 600000)")}},
                             {"id"});
    }
    std::string title(const Json& in) const override { return "Waiting for " + in["id"].str(); }
    std::vector<PermissionNeed> permissions(const Json&, const ToolContext&) const override { return {}; }
    ToolResult execute(const Json& in, ToolContext& ctx) override {
        if (!ctx.engine) return ToolResult::fail("Background tasks need the engine");
        std::string id = in["id"].str();
        Engine::BgTask t;
        if (!ctx.engine->task(id, t)) return ToolResult::fail("Unknown task " + id + ". task_status lists them.");
        if (ctx.update) ctx.update("Waiting for " + t.description, Json::object());
        int64_t timeout = std::clamp<int64_t>(in["timeout"].integer(600000), 0, 3600000);
        bool ended = ctx.engine->wait_task(id, timeout, ctx.cancel, t.session_id == ctx.session_id);
        ctx.engine->task(id, t);
        if (ended && t.session_id == ctx.session_id) ctx.engine->mark_task_delivered(id);
        ToolResult r;
        r.title = t.description;
        r.output = t.summary();
        if (!ended && ctx.cancelled()) r.output = "Stopped waiting (interrupted). " + r.output;
        r.metadata["task"] = t.to_json();
        return r;
    }
};

class TaskCancelTool : public Tool {
public:
    std::string name() const override { return "task_cancel"; }
    std::string description() const override {
        return "Stops a running background task: a subagent stops its turn, a shell command is interrupted. Its partial "
               "output stays (a shell command's in its log file).";
    }
    Json schema() const override { return schema_object({{"id", schema_string("The task id (tsk_...)")}}, {"id"}); }
    std::string title(const Json& in) const override { return "Stop " + in["id"].str(); }
    std::vector<PermissionNeed> permissions(const Json&, const ToolContext&) const override { return {}; }
    ToolResult execute(const Json& in, ToolContext& ctx) override {
        if (!ctx.engine) return ToolResult::fail("Background tasks need the engine");
        std::string id = in["id"].str();
        Engine::BgTask t;
        if (!ctx.engine->task(id, t)) return ToolResult::fail("Unknown task " + id + ". task_status lists them.");
        if (t.status != "running") {
            ctx.engine->mark_task_delivered(id);
            return ToolResult::fail("Task " + id + " already ended (" + t.status + ").\n" + t.summary());
        }
        ctx.engine->cancel_task(id);
        ctx.engine->wait_task(id, 5000, ctx.cancel);
        ctx.engine->task(id, t);
        ToolResult r;
        r.title = t.description;
        r.output = t.status == "running" ? "Stopping task " + id + "; it ends at its next checkpoint." : "Stopped.\n" + t.summary();
        r.metadata["task"] = t.to_json();
        return r;
    }
};

class SkillTool : public Tool {
public:
    std::string name() const override { return "skill"; }
    std::string description() const override { return "Loads a skill: specialised instructions for a kind of task."; }
    std::string describe(Engine& e) const override {
        std::string d = "Loads a skill (a SKILL.md with instructions and resources) into the conversation. Load one when the task "
                        "matches its description, before starting the work.";
        auto skills = e.skills();
        if (skills.empty()) return d + "\n\nNo skills are installed (they live in /switch/OpenCodeNX/skills/<name>/SKILL.md).";
        d += "\n\n<available_skills>\n";
        for (const auto& s : skills) d += "  <skill><name>" + s.name + "</name><description>" + s.description + "</description></skill>\n";
        d += "</available_skills>";
        return d;
    }
    Json schema() const override { return schema_object({{"name", schema_string("The skill's name")}}, {"name"}); }
    std::string title(const Json& in) const override { return in["name"].str(); }
    std::vector<PermissionNeed> permissions(const Json& in, const ToolContext&) const override {
        PermissionNeed n;
        n.action = "skill";
        n.resources = {in["name"].str()};
        n.title = "Load skill " + in["name"].str();
        n.always = {in["name"].str()};
        return {n};
    }
    ToolResult execute(const Json& in, ToolContext& ctx) override {
        if (!ctx.engine) return ToolResult::fail("No skills available");
        std::string want = in["name"].str();
        for (const auto& s : ctx.engine->skills()) {
            if (s.name != want) continue;
            std::string text;
            if (!vfs::read_file(s.path, text, 256 * 1024)) return ToolResult::fail("Cannot read " + s.path);
            std::string out = "<skill name=\"" + s.name + "\" dir=\"" + s.dir + "\">\n" + text + "\n</skill>\n";
            // List the skill's other files so the model can read them.
            std::vector<std::string> files;
            vfs::WalkOptions wo;
            wo.max_depth = 3;
            vfs::walk(s.dir, wo, [&](const std::string& vp, const vfs::Entry& e) {
                if (!e.is_dir && vp != s.path) files.push_back(vp);
                return files.size() < 50;
            });
            if (!files.empty()) out += "\nFiles in this skill (read them when the instructions mention them):\n" + join(files, "\n") + "\n";
            ToolResult r;
            r.title = s.name;
            r.output = out;
            r.metadata["dir"] = s.dir;
            return r;
        }
        std::vector<std::string> names;
        for (const auto& s : ctx.engine->skills()) names.push_back(s.name);
        return ToolResult::fail("Unknown skill '" + want + "'" + (names.empty() ? "" : ". Available: " + join(names, ", ")));
    }
};

}  // namespace

void register_session_tools(ToolRegistry& reg) {
    reg.add(std::make_unique<TodoWriteTool>());
    reg.add(std::make_unique<TodoReadTool>());
    reg.add(std::make_unique<QuestionTool>());
    reg.add(std::make_unique<TaskTool>());
    reg.add(std::make_unique<TaskStatusTool>());
    reg.add(std::make_unique<TaskWaitTool>());
    reg.add(std::make_unique<TaskCancelTool>());
    reg.add(std::make_unique<SkillTool>());
}

}  // namespace oc
