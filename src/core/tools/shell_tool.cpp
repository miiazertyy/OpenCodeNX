// shell_tool.cpp — the `shell` tool, backed by nxsh.
#include <algorithm>
#include <set>

#include "../engine.hpp"
#include "../nxsh.hpp"
#include "../permission.hpp"
#include "../util.hpp"
#include "../vfs.hpp"
#include "tool.hpp"
#include "tools_internal.hpp"

namespace oc {

namespace {

// "Always allow" pattern for a command: its first word, or the first two for
// commands with sub-commands (`unzip -l`, `curl -o` stay specific enough).
std::string always_pattern(const std::string& command) {
    auto words = split(trim(command), ' ', false);
    if (words.empty()) return "*";
    return words[0] + " *";
}

class ShellTool : public Tool {
public:
    std::string name() const override { return "shell"; }
    std::string description() const override {
        return "Runs a script in nxsh, OpenCodeNX's built-in shell, which runs inside the app on the console. Supports pipelines, redirects (> >> 2> 2>&1 &> <), && || ;, quoting, $VAR, $(cmd), "
               "$((math)), globs, if/for/while/case-free scripts, and ~70 built-ins: ls cat head tail wc grep find mkdir rm rmdir cp mv "
               "touch truncate stat du df tree sort uniq cut tr sed diff basename dirname realpath env export echo printf test seq sleep "
               "date uname sysinfo which help sha256sum md5sum crc32 hexdump base64 unzip curl wget tee xargs file strings rev nl jq read. "
               "Run `help` for the list and `help <cmd>` for options. Paths are on the SD card (/ = SD root). "
               "Prefer the dedicated tools for reading (read), searching (grep/glob) and editing (edit/write); use shell for "
               "moving/copying/deleting files, archives, downloads and quick checks. Output over the limit is truncated and the full "
               "output saved to a file. Default timeout 2 minutes, max 10.\n\nWith background: true the command starts on its own and "
               "the tool returns at once with a task id: use it for builds, servers, downloads and other long jobs while you keep "
               "working. Its output goes to a log file in /switch/OpenCodeNX/jobs/ (read it with the read tool); you get a "
               "<task-notification> when it ends, and task_status, task_wait and task_cancel take its id. A background command's "
               "timeout defaults to 1 hour, at most 24.";
    }
    Json schema() const override {
        return schema_object({{"command", schema_string("The script to run")},
                              {"description", schema_string("What this does, in 5-10 words (shown to the user)")},
                              {"workdir", schema_string("Folder to run in (default: the session's working folder)")},
                              {"timeout", schema_number("Timeout in milliseconds (max 600000; in the background 86400000)")},
                              {"background", schema_bool("Run it in the background and return a task id at once")}},
                             {"command"});
    }
    std::string title(const Json& in) const override {
        std::string d = in["description"].str();
        return d.empty() ? utf8_truncate(in["command"].str(), 80) : d;
    }

    std::vector<PermissionNeed> permissions(const Json& in, const ToolContext& ctx) const override {
        std::string cwd = in["workdir"].str().empty() ? ctx.cwd : resolve_path(ctx, in["workdir"].str());
        std::string cmd = in["command"].str();
        nxsh::Analysis a = nxsh::analyze(cmd, cwd);
        std::vector<PermissionNeed> needs;
        PermissionNeed sh;
        sh.action = "shell";
        sh.title = cmd;
        if (!a.ok || a.commands.empty()) sh.resources = {trim(cmd)};
        else sh.resources = a.commands;
        std::set<std::string> always;
        for (const auto& c : sh.resources) always.insert(always_pattern(c));
        sh.always.assign(always.begin(), always.end());
        sh.metadata["command"] = cmd;
        sh.metadata["description"] = in["description"].str();
        needs.push_back(sh);
        if (!a.write_paths.empty()) {
            PermissionNeed ed;
            ed.action = "edit";
            std::set<std::string> uniq(a.write_paths.begin(), a.write_paths.end());
            ed.resources.assign(uniq.begin(), uniq.end());
            ed.title = "Shell writes " + join(ed.resources, ", ");
            for (const auto& p : ed.resources) ed.always.push_back(vfs::dirname(p) + "/*");
            ed.metadata["command"] = cmd;
            needs.push_back(ed);
        }
        if (a.network) {
            PermissionNeed net;
            net.action = "webfetch";
            net.resources = {"*"};
            net.title = "Shell downloads from the network";
            net.always = {"*"};
            needs.push_back(net);
        }
        return needs;
    }

    ToolResult execute(const Json& in, ToolContext& ctx) override {
        std::string cmd = in["command"].str();
        if (trim(cmd).empty()) return ToolResult::fail("command is empty");
        nxsh::Options opt;
        opt.cwd = in["workdir"].str().empty() ? ctx.cwd : resolve_path(ctx, in["workdir"].str());
        if (!vfs::is_dir(opt.cwd)) return ToolResult::fail("workdir does not exist: " + opt.cwd);
        if (in["background"].boolean()) {
            if (!ctx.engine) return ToolResult::fail("Background commands need the engine");
            if (ctx.engine->root_session(ctx.session_id) != ctx.session_id)
                return ToolResult::fail("Background commands start from the main session; run this one in the foreground.");
            Engine::BgTask t;
            std::string err;
            if (!ctx.engine->start_job(ctx, cmd, in["description"].str(), opt.cwd, in["timeout"].integer(0), t, &err))
                return ToolResult::fail("The command didn't start: " + err);
            ToolResult r;
            r.title = title(in);
            r.output = "Started in the background as task " + t.id + ". Its output goes to " + t.log +
                       ". You'll get a <task-notification> when it ends; keep working meanwhile. task_status, task_wait and "
                       "task_cancel take this id.";
            r.metadata["task"] = t.id;
            r.metadata["background"] = true;
            r.metadata["log"] = t.log;
            r.metadata["description"] = in["description"].str();
            return r;
        }
        int64_t timeout = in["timeout"].integer(120000);
        opt.timeout_ms = std::clamp<int64_t>(timeout, 1000, 600000);
        opt.cancel = ctx.cancel;
        opt.env["HOME"] = vfs::home();
        opt.env["OPENCODENX"] = "1";
        // Plugins' shell.env: variables of their own for the command.
        if (ctx.engine && ctx.engine->plugin_has("shell.env")) {
            Json pin = Json::object().set("cwd", opt.cwd).set("command", cmd).set("sessionID", ctx.session_id).set("callID", ctx.call_id);
            Json pout = Json::object().set("env", Json::object());
            if (ctx.engine->plugin_hook("shell.env", pin, pout))
                for (const auto& kv : pout["env"].items())
                    if (kv.second.is_string()) opt.env[kv.first] = kv.second.str();
        }
        // Runtime check for paths the static analysis could not see ($VAR,
        // globs): writes need the edit permission like the edit tools do.
        std::set<std::string> asked;
        {
            nxsh::Analysis a = nxsh::analyze(cmd, opt.cwd);   // already approved before execute()
            asked.insert(a.write_paths.begin(), a.write_paths.end());
        }
        opt.before_write = [&](const std::string& vpath) {
            if (ctx.engine && !asked.count(vpath)) {
                asked.insert(vpath);
                Ruleset rules = ctx.engine->rules_for(ctx.session_id, ctx.agent);
                Effect e = evaluate(rules, "edit", vpath);
                if (e != Effect::Allow && ctx.ask) {
                    PermissionNeed n;
                    n.action = "edit";
                    n.resources = {vpath};
                    n.title = "Shell modifies " + vpath;
                    n.always = {vfs::dirname(vpath) + "/*"};
                    std::string why;
                    if (!ctx.ask(n, &why)) throw nxsh::Denied{"permission denied: " + vpath + (why.empty() ? "" : " (" + why + ")")};
                }
            }
            if (ctx.snapshot) ctx.snapshot(vpath);
        };
        // python3 unpacking CPython from the app, the first time it runs.
        opt.confirm = [&](const std::string& what, const std::string& question) {
            if (!ctx.ask) return true;
            PermissionNeed n;
            n.action = "install";
            n.resources = {what};
            n.always = {what};
            n.title = question;
            std::string why;
            return ctx.ask(n, &why);
        };
        std::string live;
        int64_t last_update = 0;
        opt.on_output = [&](const std::string& chunk) {
            live += chunk;
            if (live.size() > 64 * 1024) live.erase(0, live.size() - 48 * 1024);
            int64_t now = now_ms();
            if (ctx.update && now - last_update > 250) {
                last_update = now;
                Json meta = Json::object();
                meta["output"] = live.size() > 8192 ? live.substr(live.size() - 8192) : live;
                ctx.update(title(in), meta);
            }
        };
        int64_t t0 = now_ms();
        nxsh::Result res = nxsh::run(cmd, opt);
        int64_t dt = now_ms() - t0;

        size_t max_bytes = 50 * 1024, max_lines = 2000;
        if (ctx.engine) {
            max_bytes = (size_t)ctx.engine->config().tool_max_bytes;
            max_lines = (size_t)ctx.engine->config().tool_max_lines;
        }
        bool cut = false;
        std::string save = ctx.engine ? ctx.engine->tool_output_path(ctx.call_id) : "";
        std::string out = truncate_output(res.output, max_bytes, max_lines, save, &cut);
        if (out.empty()) out = "(no output)";
        if (res.exit_code != 0) out += "\n\nExit code: " + std::to_string(res.exit_code);
        if (res.timed_out) out += "\n(The command timed out after " + std::to_string(opt.timeout_ms / 1000) + " s.)";
        if (res.cancelled) out += "\n(The command was interrupted by the user.)";
        if (res.truncated) out += "\n(Output exceeded the shell's buffer and was cut.)";

        ToolResult r;
        r.title = title(in);
        r.output = out;
        r.metadata["exit"] = res.exit_code;
        r.metadata["description"] = in["description"].str();
        r.metadata["output"] = res.output.size() > 16384 ? res.output.substr(res.output.size() - 16384) : res.output;
        r.metadata["duration_ms"] = (double)dt;
        r.metadata["truncated"] = cut;
        if (res.cwd != opt.cwd) r.metadata["cwd"] = res.cwd;
        return r;
    }
};

}  // namespace

void register_shell_tool(ToolRegistry& reg) { reg.add(std::make_unique<ShellTool>()); }

}  // namespace oc
