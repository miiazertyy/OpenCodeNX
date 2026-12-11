// runner_tool.cpp — the `runner` tool: a command on the PC paired with the
// console (core/runner.hpp), offered while one is connected.
#include <algorithm>

#include "../engine.hpp"
#include "../runner.hpp"
#include "../util.hpp"
#include "../vfs.hpp"
#include "tool.hpp"
#include "tools_internal.hpp"

namespace oc {

namespace {

bool under(const std::string& p, const std::string& root) {
    return root == "/" || p == root || starts_with(p, root + "/");
}

class RunnerTool : public Tool {
public:
    std::string name() const override { return "runner"; }
    std::string description() const override {
        return "Runs a command on the PC paired with the console (`opencodenx runner`), in its real shell (bash), with the PC's own "
               "tools: compilers, make, Python, git, package managers, Docker, devkitPro. The session's working folder is copied to "
               "the PC before the command and what the command changed comes back after it, both ways (node_modules, __pycache__, "
               ".venv and the patterns in the folder's .runnerignore stay where they are; files over 32 MB too). Use it for work that "
               "needs a PC: building code, real toolchains, heavy jobs. With `install`, an .nro the command built is "
               "installed on the console as /switch/<name>/<name>.nro. Default timeout 10 minutes, max 60.";
    }
    std::string describe(Engine&) const override {
        runner::Pc pc = runner::hub().current();
        std::string d = description();
        if (pc.id.empty()) return d;
        d += "\n\nThe PC now: " + pc.name + " (" + pc.os + "), workspace " + pc.workspace + ".";
        std::vector<std::string> tools;
        for (const auto& kv : pc.tools.items()) tools.push_back(kv.first + (kv.second.str().empty() ? "" : " (" + kv.second.str() + ")"));
        if (!tools.empty()) d += " It has: " + join(tools, ", ") + ".";
        return d;
    }
    Json schema() const override {
        return schema_object({{"command", schema_string("The command to run in bash on the PC")},
                              {"description", schema_string("What this does, in 5-10 words (shown to the user)")},
                              {"workdir", schema_string("Folder to run in, a console path inside the session's folder (default: the session's folder)")},
                              {"timeout", schema_number("Timeout in milliseconds (default 600000, max 3600000)")},
                              {"sync", schema_bool("Copy the folder to the PC and back around the command (default true)")},
                              {"install", schema_string("An .nro the command builds, relative to workdir, to install on the console")}},
                             {"command"});
    }
    bool offered(Engine&) const override { return runner::hub().connected(); }
    std::string title(const Json& in) const override {
        std::string d = in["description"].str();
        return "PC: " + (d.empty() ? utf8_truncate(in["command"].str(), 76) : d);
    }

    std::vector<PermissionNeed> permissions(const Json& in, const ToolContext&) const override {
        std::vector<PermissionNeed> needs;
        PermissionNeed p;
        p.action = "runner";
        std::string cmd = trim(in["command"].str());
        p.resources = {cmd};
        p.title = "On the PC: " + cmd;
        auto words = split(cmd, ' ', false);
        p.always = {words.empty() ? "*" : words[0] + " *"};
        p.metadata["command"] = cmd;
        p.metadata["description"] = in["description"].str();
        needs.push_back(p);
        if (!in["install"].str().empty()) {
            PermissionNeed i;
            i.action = "install";
            i.resources = {runner::nro_path(in["install"].str())};
            i.title = "Install " + vfs::basename(in["install"].str()) + " on the console";
            i.always = i.resources;
            needs.push_back(i);
        }
        return needs;
    }

    ToolResult execute(const Json& in, ToolContext& ctx) override {
        runner::Hub& hub = runner::hub();
        if (!hub.connected()) return ToolResult::fail("No PC is connected. On the PC, run `opencodenx runner` (pair it first with the code in Settings › Phone & PC).");
        runner::Hub::Run r;
        r.command = in["command"].str();
        if (trim(r.command).empty()) return ToolResult::fail("command is empty");
        r.folder = ctx.cwd;
        r.dir = in["workdir"].str().empty() ? ctx.cwd : resolve_path(ctx, in["workdir"].str());
        if (!under(r.dir, r.folder)) r.folder = r.dir;   // a folder elsewhere is synced on its own
        if (!vfs::is_dir(r.dir)) return ToolResult::fail("workdir does not exist on the console: " + r.dir);
        r.timeout_ms = std::clamp<int64_t>(in["timeout"].integer(600000), 1000, 3600000);
        r.sync = in["sync"].boolean(true);
        r.install = in["install"].str();
        r.cancelled = [&] { return ctx.cancelled(); };
        r.before_change = [&](const std::string& vp) {
            if (ctx.snapshot) ctx.snapshot(vp);
        };
        std::string live;
        int64_t last = 0;
        r.on_output = [&](const std::string& chunk) {
            live += chunk;
            if (live.size() > 64 * 1024) live.erase(0, live.size() - 48 * 1024);
            if (ctx.update && now_ms() - last > 250) {
                last = now_ms();
                ctx.update(title(in), Json::object().set("output", live.size() > 8192 ? live.substr(live.size() - 8192) : live));
            }
        };
        int64_t t0 = now_ms();
        hub.run(r);
        if (!r.exec.error.empty() && r.exec.code < 0 && r.exec.output.empty()) return ToolResult::fail(r.exec.error);

        size_t max_bytes = (size_t)ctx.engine->config().tool_max_bytes, max_lines = (size_t)ctx.engine->config().tool_max_lines;
        bool cut = false;
        std::string out = truncate_output(r.exec.output, max_bytes, max_lines, ctx.engine->tool_output_path(ctx.call_id), &cut);
        if (out.empty()) out = "(no output)";
        if (r.exec.code != 0) out += "\n\nExit code: " + std::to_string(r.exec.code);
        if (r.exec.timed_out) out += "\n(The command timed out after " + std::to_string(r.timeout_ms / 1000) + " s.)";
        if (r.exec.cancelled) out += "\n(The command was interrupted by the user.)";
        if (!r.exec.error.empty()) out += "\n(" + r.exec.error + ")";
        std::string notes = r.notes();
        if (!notes.empty()) out += "\n\n" + notes;

        ToolResult res;
        res.title = title(in);
        res.output = out;
        res.metadata["exit"] = r.exec.code;
        res.metadata["description"] = in["description"].str();
        res.metadata["output"] = r.exec.output.size() > 16384 ? r.exec.output.substr(r.exec.output.size() - 16384) : r.exec.output;
        res.metadata["duration_ms"] = (double)(now_ms() - t0);
        res.metadata["truncated"] = cut;
        res.metadata["pc"] = hub.current().name;
        return res;
    }
};

}  // namespace

void register_runner_tool(ToolRegistry& reg) { reg.add(std::make_unique<RunnerTool>()); }

}  // namespace oc
