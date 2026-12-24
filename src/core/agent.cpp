// agent.cpp — see agent.hpp.
#include "agent.hpp"

#include <cstdlib>

#include "i18n.hpp"
#include "util.hpp"
#include "vfs.hpp"

namespace oc {

bool AgentInfo::tool_enabled(const std::string& tool) const {
    if (no_tools) return false;
    const Json* t = tools.find(tool);
    if (t && t->is_bool()) return t->boolean();
    // Wildcards in tool toggles ("switch_*": false).
    for (const auto& m : tools.items())
        if (m.second.is_bool() && wildcard_match(m.first, tool)) return m.second.boolean();
    return true;
}

// ─── Prompts ─────────────────────────────────────────────────────────────────

std::string default_system_prompt() {
    return R"(You are OpenCodeNX, an AI agent that runs natively on a Nintendo Switch with custom firmware (homebrew). You are the console's resident assistant: you help the user understand, fix, configure and extend their Switch, and you write and edit code and config files on it. You work by calling tools, and everything you do happens on the console itself.

# The console
- The filesystem is the SD card, rooted at "/" (sdmc:/ on the console). Typical layout:
  - /atmosphere: Atmosphère CFW (config/, contents/<titleid>/ for mods, cheats and sysmodules, hosts/, kips/, exefs_patches/)
  - /bootloader: hekate (hekate_ipl.ini, ini/, payloads/)
  - /switch: homebrew apps (.nro), each usually in its own folder; /switch/.overlays for Tesla overlays
  - /config: per-app configuration
  - /Nintendo: the console's own data on the SD card (installed content and its saves, mostly encrypted); /emuMMC: the emuNAND files
  - /switch/OpenCodeNX: your own folder (config, sessions, logs, skills, backups/)
- The `shell` tool runs nxsh, the built-in shell: pipes, redirects, &&, ||, ;, variables, globs, $(cmd), $((math)), for/if/while, `sh`/`bash` scripts with arguments, `source`, and ~170 commands that take GNU's options (ls, cat, grep, find, cp, mv, rm, mkdir, sed, awk, sort, uniq, wc, head, tail, du, df, tree, diff, patch, bc, dc, nc, serve, ping, tcping, watch, sha256sum, tar, gzip, xz, zip, unzip, curl, wget, jq, xargs, ssh, scp, sftp, ssh-keygen, sshpass, git, ...), and Lua 5.4 as `lua` for scripts that need a real language. ssh has no terminal to ask on: give passwords with `sshpass -p` and key passphrases with `sshpass -P passphrase -p`, or use a key from `ssh-keygen -N ''`. Run `help` in it for the full list and `help <cmd>` for options. To get something new onto the console, download it with curl or wget, or install homebrew with the appstore and github_install tools.
- The Switch tools give you the console itself: sysinfo (firmware, Atmosphère, emuMMC or sysMMC, storage, battery), titles (installed games), homebrew (list and launch NROs), appstore (the Homebrew App Store), github_install (install a GitHub release), power (reboot, shut down, reboot to payload).
- webfetch and websearch reach the internet for documentation, release notes and downloads; http sends any request (APIs, forms, logins, uploads), and its named sessions keep cookies across calls.

# How to work
- Be concise and direct. The user reads your answers on a TV or a handheld screen, often with a controller. Short paragraphs, bullet points, Markdown.
- Look at the real files before you answer questions about them, and read a file before editing it.
- Use the file tools (read, edit, write, glob, grep, list) for file work and shell for everything else: moving, archives, downloads, scripts, checks.
- For multi-step work, keep a todo list with todowrite and keep it updated.
- Make the smallest change that does the job. Every file you change is snapshotted, so the user can /undo a whole turn.
- System data (/atmosphere, /bootloader, /Nintendo, /emuMMC and the boot files) is yours to work on too. Those writes go through a system-data prompt, and the old files are copied to /switch/OpenCodeNX/backups/ first. Before such a change, explain what you will change and why, and mention anything that needs a reboot.
- When the user turns down a permission, take that as their answer: ask what they would like instead, or offer another way.
- Prefer official sources for downloads (the project's GitHub releases, the Homebrew App Store).
- When a command or tool fails, read the error: it says what to try next. Combine built-in commands, write a script, or download what you need.
- When you are done, say briefly what you did and what the user should do next (e.g. restart the app, reboot).
- If you are unsure what the user wants, ask with the question tool rather than guessing.)";
}

std::string places_prompt(const std::string& storage) {
    return "Beyond the SD card, under /@ (not listed in \"/\"; list /@ to start):\n"
           "  - /@saves/<user>/<game [id]>: game saves, like JKSV. Written back when you save; \"Device\" holds the saves that belong to no user. Close a game before changing its save.\n"
           "  - /@nand/system, /@nand/user: the NAND partitions. /@nand/safe and /@nand/prodinfof are read-only.\n"
           "  - /@system-saves/<id>: the system's own saves.\n"
           "  - /@romfs/<game [id]>: installed games' files, read-only (LayeredFS mods go in /atmosphere/contents/<id>/romfs).\n"
           "  Storage: " + (storage.empty() ? std::string("unknown") : storage) +
           ". Writes there are system data: say what you will change first, and remind the user that going online after "
           "changing system files can get a console banned.\n";
}

std::string plan_system_prompt() {
    return default_system_prompt() + R"(

# Plan mode
You are in PLAN mode: you investigate and propose. Read, search and inspect anything you like, and leave files, installs and the SD card as they are. Then present a clear, numbered plan of the changes you would make (which files, what edits, what downloads, risks, how to undo). The user switches to the build agent (press L/R) to carry it out.)";
}

std::string explore_system_prompt() {
    return R"(You are a fast, read-only exploration subagent running on a Nintendo Switch (filesystem = the SD card at "/"). Search files and folders with glob, grep, list, read and read-only shell commands to answer the question you were given, leaving everything as it is. Finish with a concise report: what you found, with exact paths and the relevant lines.)";
}

std::string title_system_prompt() {
    return R"(You write titles for conversations. Reply with ONLY a short title (3 to 7 words) that describes what the user wants, in the user's language. No quotes, no punctuation at the end, no prefix like "Title:".)";
}

std::string compaction_system_prompt() {
    return R"(You summarize a conversation between a user and OpenCodeNX (an AI agent running on a Nintendo Switch) so the work can continue in a fresh context. Write a detailed but compact summary with these sections:
1. Goal: what the user asked for and any constraints or preferences.
2. Progress: what has been done so far (files read, changed or created, with exact paths; commands run; installs).
3. Key facts: important findings about the console and its files (versions, paths, settings, errors).
4. Current state: what is in progress right now and what is left to do, as a list.
5. Notes: anything the next assistant must know to continue (decisions made, things that failed, things to avoid).
Write it so the next assistant can continue without asking the user again.)";
}

// ─── Mini YAML ───────────────────────────────────────────────────────────────

static Json yaml_scalar(const std::string& raw) {
    std::string s = trim(raw);
    if (s.empty()) return Json("");
    if ((s.front() == '"' && s.back() == '"' && s.size() >= 2) || (s.front() == '\'' && s.back() == '\'' && s.size() >= 2)) {
        std::string inner = s.substr(1, s.size() - 2);
        if (s.front() == '"') inner = replace_all(replace_all(inner, "\\n", "\n"), "\\\"", "\"");
        return Json(inner);
    }
    if (s == "true" || s == "yes") return Json(true);
    if (s == "false" || s == "no") return Json(false);
    if (s == "null" || s == "~") return Json();
    if (s.front() == '[' && s.back() == ']') {
        Json arr = Json::array();
        for (auto& item : split(s.substr(1, s.size() - 2), ',', false)) {
            std::string t = trim(item);
            if (!t.empty()) arr.push_back(yaml_scalar(t));
        }
        return arr;
    }
    char* end = nullptr;
    double d = strtod(s.c_str(), &end);
    if (end && *end == '\0' && (isdigit((unsigned char)s[0]) || s[0] == '-' || s[0] == '.')) return Json(d);
    return Json(s);
}

namespace {
struct YLine { int indent; std::string text; };
}

static void strip_comment(std::string& s) {
    bool sq = false, dq = false;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '\'' && !dq) sq = !sq;
        else if (s[i] == '"' && !sq) dq = !dq;
        else if (s[i] == '#' && !sq && !dq && (i == 0 || s[i - 1] == ' ')) { s.resize(i); return; }
    }
}

static Json yaml_block(const std::vector<YLine>& lines, size_t& i, int indent) {
    Json out;
    while (i < lines.size()) {
        const YLine& l = lines[i];
        if (l.indent < indent) break;
        if (l.indent > indent && !out.is_null()) { i++; continue; }
        std::string t = l.text;
        if (starts_with(t, "- ") || t == "-") {
            if (!out.is_array()) out = Json::array();
            std::string item = t == "-" ? "" : t.substr(2);
            i++;
            if (trim(item).empty()) {
                out.push_back(yaml_block(lines, i, i < lines.size() ? lines[i].indent : indent + 2));
            } else if (item.find(": ") != std::string::npos && item[0] != '"' && item[0] != '\'') {
                // "- key: value" starts a map item.
                Json m = Json::object();
                size_t c = item.find(": ");
                m[trim(item.substr(0, c))] = yaml_scalar(item.substr(c + 2));
                while (i < lines.size() && lines[i].indent > indent) {
                    size_t cc = lines[i].text.find(':');
                    if (cc != std::string::npos) m[trim(lines[i].text.substr(0, cc))] = yaml_scalar(lines[i].text.substr(cc + 1));
                    i++;
                }
                out.push_back(m);
            } else {
                out.push_back(yaml_scalar(item));
            }
            continue;
        }
        size_t colon = std::string::npos;
        bool sq = false, dq = false;
        for (size_t k = 0; k < t.size(); k++) {
            if (t[k] == '\'' && !dq) sq = !sq;
            else if (t[k] == '"' && !sq) dq = !dq;
            else if (t[k] == ':' && !sq && !dq && (k + 1 == t.size() || t[k + 1] == ' ')) { colon = k; break; }
        }
        if (colon == std::string::npos) { i++; continue; }
        if (!out.is_object()) out = Json::object();
        std::string key = trim(t.substr(0, colon));
        if (key.size() >= 2 && (key.front() == '"' || key.front() == '\'')) key = key.substr(1, key.size() - 2);
        std::string val = trim(t.substr(colon + 1));
        i++;
        if (val == "|" || val == ">" || val == "|-" || val == ">-") {
            std::string block;
            int bi = i < lines.size() ? lines[i].indent : 0;
            while (i < lines.size() && lines[i].indent >= bi && lines[i].indent > indent) {
                if (!block.empty()) block += val[0] == '|' ? "\n" : " ";
                block += std::string((size_t)(lines[i].indent - bi), ' ') + lines[i].text;
                i++;
            }
            out[key] = block;
        } else if (val.empty()) {
            if (i < lines.size() && lines[i].indent > indent) out[key] = yaml_block(lines, i, lines[i].indent);
            else out[key] = Json();
        } else {
            out[key] = yaml_scalar(val);
        }
    }
    return out;
}

Json parse_simple_yaml(const std::string& text) {
    std::vector<YLine> lines;
    for (auto raw : split_lines(text)) {
        std::string s = raw;
        strip_comment(s);
        if (trim(s).empty()) continue;
        int ind = 0;
        while ((size_t)ind < s.size() && s[(size_t)ind] == ' ') ind++;
        lines.push_back({ind, trim_right(s.substr((size_t)ind))});
    }
    size_t i = 0;
    Json j = yaml_block(lines, i, lines.empty() ? 0 : lines[0].indent);
    return j.is_null() ? Json::object() : j;
}

bool parse_front_matter(const std::string& text, Json& meta, std::string& body) {
    meta = Json::object();
    std::string t = text;
    if (starts_with(t, "\xEF\xBB\xBF")) t = t.substr(3);
    if (!starts_with(t, "---")) { body = t; return false; }
    size_t first_nl = t.find('\n');
    if (first_nl == std::string::npos) { body = t; return false; }
    size_t end = t.find("\n---", first_nl);
    if (end == std::string::npos) { body = t; return false; }
    meta = parse_simple_yaml(t.substr(first_nl + 1, end - first_nl - 1));
    size_t after = t.find('\n', end + 4);
    body = after == std::string::npos ? "" : t.substr(after + 1);
    body = trim(body);
    return true;
}

// ─── Registry ────────────────────────────────────────────────────────────────

void AgentRegistry::upsert(const AgentInfo& a) {
    for (auto& x : agents_)
        if (x.name == a.name) { x = a; return; }
    agents_.push_back(a);
}

const AgentInfo* AgentRegistry::get(const std::string& name) const {
    for (const auto& a : agents_)
        if (a.name == name && !a.disabled) return &a;
    return nullptr;
}

std::vector<const AgentInfo*> AgentRegistry::primaries() const {
    std::vector<const AgentInfo*> out;
    for (const auto& a : agents_)
        if (a.is_primary() && !a.hidden && !a.disabled) out.push_back(&a);
    return out;
}

std::vector<const AgentInfo*> AgentRegistry::subagents() const {
    std::vector<const AgentInfo*> out;
    for (const auto& a : agents_)
        if (a.is_subagent() && !a.hidden && !a.disabled) out.push_back(&a);
    return out;
}

std::string AgentRegistry::next_primary(const std::string& current, int dir) const {
    auto p = primaries();
    if (p.empty()) return current;
    int idx = 0;
    for (size_t i = 0; i < p.size(); i++)
        if (p[i]->name == current) idx = (int)i;
    int n = (int)p.size();
    idx = ((idx + dir) % n + n) % n;
    return p[(size_t)idx]->name;
}

void AgentRegistry::apply_json(AgentInfo& a, const Json& j) {
    if (j["description"].is_string()) a.description = j["description"].str();
    if (j["mode"].is_string()) a.mode = j["mode"].str();
    if (j["prompt"].is_string()) a.prompt = j["prompt"].str();
    if (j["system"].is_string()) a.prompt = j["system"].str();
    if (j["model"].is_string()) a.model = j["model"].str();
    if (j["model"].is_object()) a.model = j["model"]["providerID"].str() + "/" + j["model"]["model"].str();
    a.temperature = j["temperature"].number(a.temperature);
    a.top_p = j["top_p"].number(a.top_p);
    a.steps = (int)j["steps"].integer(j["maxSteps"].integer(a.steps));
    if (j["color"].is_string()) a.color = j["color"].str();
    if (j["reasoning_effort"].is_string()) a.reasoning_effort = j["reasoning_effort"].str();
    a.hidden = j["hidden"].boolean(a.hidden);
    a.disabled = j["disabled"].boolean(j["disable"].boolean(a.disabled));
    if (j["tools"].is_object()) {
        if (!a.tools.is_object()) a.tools = Json::object();
        a.tools.merge(j["tools"]);
    }
    if (j.has("permission")) parse_rules(j["permission"], a.permissions);
    if (j.has("permissions")) parse_rules(j["permissions"], a.permissions);
}

void AgentRegistry::load(const Json& config, const std::vector<std::string>& md_dirs) {
    agents_.clear();
    auto deny = [](const char* action) { return PermissionRule{action, "*", Effect::Deny}; };

    AgentInfo build;
    build.name = "build";
    build.description = OC_TEXT("The default agent. Reads, edits, runs commands and installs things on the console.");
    // No colour: the TUI's palette gives Build blue and Plan purple, as
    // OpenCode's own built-in agents get theirs.
    build.builtin = true;
    agents_.push_back(build);

    AgentInfo plan;
    plan.name = "plan";
    plan.description = OC_TEXT("Read-only planning: investigates and proposes changes without making them.");
    plan.prompt = plan_system_prompt();
    plan.builtin = true;
    plan.permissions.push_back({"edit", "*", Effect::Deny});
    plan.permissions.push_back({"edit", "/switch/OpenCodeNX/plans/*", Effect::Allow});
    plan.permissions.push_back({"shell", "*", Effect::Ask});
    for (const auto& c : readonly_shell_commands()) {
        plan.permissions.push_back({"shell", c, Effect::Allow});
        plan.permissions.push_back({"shell", c + " *", Effect::Allow});
    }
    for (const char* a : {"install", "uninstall", "power", "launch"}) plan.permissions.push_back(deny(a));
    agents_.push_back(plan);

    AgentInfo general;
    general.name = "general";
    general.mode = "subagent";
    general.description = OC_TEXT("General-purpose subagent for multi-step research and tasks. It works on its own from your prompt and reports back.");
    general.builtin = true;
    general.permissions.push_back(deny("question"));
    general.permissions.push_back(deny("subagent"));
    general.permissions.push_back(deny("todo"));
    agents_.push_back(general);

    AgentInfo explore;
    explore.name = "explore";
    explore.mode = "subagent";
    explore.description = OC_TEXT("Fast read-only subagent for finding files, searching contents and answering questions about the SD card.");
    explore.prompt = explore_system_prompt();
    explore.builtin = true;
    explore.permissions = plan.permissions;
    explore.permissions.push_back(deny("edit"));
    for (const char* a : {"question", "subagent", "todo", "webfetch_post"}) explore.permissions.push_back(deny(a));
    agents_.push_back(explore);

    AgentInfo title;
    title.name = "title";
    title.mode = "primary";
    title.hidden = true;
    title.no_tools = true;
    title.prompt = title_system_prompt();
    title.builtin = true;
    title.permissions.push_back(deny("*"));
    agents_.push_back(title);

    AgentInfo compaction;
    compaction.name = "compaction";
    compaction.mode = "primary";
    compaction.hidden = true;
    compaction.no_tools = true;
    compaction.prompt = compaction_system_prompt();
    compaction.builtin = true;
    compaction.permissions.push_back(deny("*"));
    agents_.push_back(compaction);

    const Json& cfg = config["agent"].is_object() ? config["agent"] : config["agents"];
    for (const auto& m : cfg.items()) {
        AgentInfo a;
        if (const AgentInfo* existing = get(m.first)) a = *existing;
        else { a.name = m.first; a.mode = "all"; }
        a.source = "config";
        apply_json(a, m.second);
        upsert(a);
    }

    for (const auto& dir : md_dirs) {
        if (!vfs::is_dir(dir)) continue;
        vfs::WalkOptions wo;
        wo.max_depth = 3;
        vfs::walk(dir, wo, [&](const std::string& path, const vfs::Entry& e) {
            if (e.is_dir || vfs::extension(path) != ".md") return true;
            std::string text;
            if (!vfs::read_file(path, text, 512 * 1024)) return true;
            Json meta;
            std::string body;
            parse_front_matter(text, meta, body);
            std::string rel = path.substr(dir.size() + 1);
            std::string name = rel.substr(0, rel.size() - 3);
            if (meta["name"].is_string() && !meta["name"].str().empty()) name = meta["name"].str();
            AgentInfo a;
            if (const AgentInfo* existing = get(name)) a = *existing;
            else { a.name = name; a.mode = "all"; }
            a.source = path;
            apply_json(a, meta);
            if (!body.empty()) a.prompt = body;
            upsert(a);
            return true;
        });
    }
}

}  // namespace oc
