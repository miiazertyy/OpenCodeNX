// permission.hpp — OpenCode-style permission rules.
//
// A rule is {action, resource, effect}. '*' and '?' are wildcards. The LAST
// matching rule wins. A request with several resources is denied if any is
// denied, asks if any asks, and is allowed otherwise.
#pragma once
#include <string>
#include <vector>

#include "json.hpp"

namespace oc {

enum class Effect { Allow, Ask, Deny };

const char* effect_name(Effect e);
bool parse_effect(const std::string& s, Effect& out);

struct PermissionRule {
    std::string action;
    std::string resource = "*";
    Effect effect = Effect::Allow;
    Json to_json() const;
    static bool from_json(const Json& j, PermissionRule& out);
};

using Ruleset = std::vector<PermissionRule>;

Effect evaluate(const Ruleset& rules, const std::string& action, const std::string& resource, bool* matched = nullptr);
Effect evaluate_all(const Ruleset& rules, const std::string& action, const std::vector<std::string>& resources);

// Accepts V2 arrays ([{action, resource, effect}]) and the V1 map
// ({"edit": "ask", "shell": {"rm *": "ask"}}); "bash" is read as "shell"
// and "task" as "subagent".
void parse_rules(const Json& j, Ruleset& out);
std::string canonical_action(const std::string& action);

// System data: the console's own folders (/Nintendo, /emuMMC) and the boot
// chain (/atmosphere, /bootloader, boot files). Writes there ask with a red
// "system data" prompt, are backed up to <data>/backups/ first, and are only
// auto-approved in Expert mode.
bool is_system_path(const std::string& vpath);

// The places beyond the SD card that the folder pickers offer (none on the host).
struct PlaceInfo {
    std::string path, name, what;
};
std::vector<PlaceInfo> console_places();
// Said before a write beyond the SD card: which NAND, and the ban risk.
std::string places_warning();
const std::vector<std::string>& system_dirs();
const std::vector<std::string>& system_files();

// The defaults every agent starts from on the Switch.
Ruleset default_rules();
// Read-only shell commands (allowed for plan/explore).
const std::vector<std::string>& readonly_shell_commands();

}  // namespace oc
