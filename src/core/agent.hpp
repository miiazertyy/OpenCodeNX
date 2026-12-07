// agent.hpp — agents (build, plan, general, explore, hidden helpers) and
// custom agents from Markdown files with YAML front matter.
#pragma once
#include <string>
#include <vector>

#include "json.hpp"
#include "permission.hpp"

namespace oc {

struct AgentInfo {
    std::string name;
    std::string description;
    std::string mode = "primary";     // primary | subagent | all
    std::string prompt;               // replaces the default system prompt when set
    std::string model;                // provider/model, empty = session model
    double temperature = -1;
    double top_p = -1;
    int steps = 0;                    // 0 = config max_steps
    std::string color;
    std::string reasoning_effort;
    bool hidden = false;
    bool disabled = false;
    bool builtin = false;
    bool no_tools = false;
    Ruleset permissions;              // appended after the global rules
    Json tools;                       // {"write": false} (V1 style tool toggles)
    std::string source;               // where it was defined

    bool is_primary() const { return mode == "primary" || mode == "all"; }
    bool is_subagent() const { return mode == "subagent" || mode == "all"; }
    bool tool_enabled(const std::string& tool) const;
};

class AgentRegistry {
public:
    // Built-ins, then config "agent"/"agents", then Markdown files in the
    // given folders (later definitions override earlier ones by name).
    void load(const Json& config, const std::vector<std::string>& md_dirs);
    const std::vector<AgentInfo>& all() const { return agents_; }
    const AgentInfo* get(const std::string& name) const;
    std::vector<const AgentInfo*> primaries() const;
    std::vector<const AgentInfo*> subagents() const;
    std::string next_primary(const std::string& current, int dir) const;
private:
    void upsert(const AgentInfo& a);
    void apply_json(AgentInfo& a, const Json& j);
    std::vector<AgentInfo> agents_;
};

// YAML front matter (--- ... ---) → JSON + body. Supports the subset agents,
// commands and skills use: scalars, nested maps, lists, quoted strings.
bool parse_front_matter(const std::string& text, Json& meta, std::string& body);
Json parse_simple_yaml(const std::string& text);

// Prompts.
std::string default_system_prompt();
// The console's places beyond the SD card (vfs places), for the prompt's <env>.
std::string places_prompt(const std::string& storage);
std::string plan_system_prompt();
std::string explore_system_prompt();
std::string title_system_prompt();
std::string compaction_system_prompt();

}  // namespace oc
