// tool.hpp — the tool interface and registry.
#pragma once
#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "../json.hpp"
#include "../llm.hpp"

namespace oc {

class Engine;

// What a tool call needs permission for, computed before it runs.
struct PermissionNeed {
    std::string action;                  // edit, shell, webfetch, install...
    std::vector<std::string> resources;  // paths, commands, URLs
    std::string title;                   // shown in the dialog
    std::vector<std::string> always;     // patterns "Always" would allow
    Json metadata;                       // e.g. a diff preview
};

struct ToolContext {
    Engine* engine = nullptr;
    std::string session_id;
    std::string message_id;
    std::string part_id;
    std::string call_id;
    std::string agent;
    std::string cwd = "/";
    const std::atomic<bool>* cancel = nullptr;
    // Ask for a permission discovered while running. Returns true when allowed.
    std::function<bool(const PermissionNeed&, std::string* why)> ask;
    // Record a file's content before it is changed (for /undo).
    std::function<void(const std::string& vpath)> snapshot;
    // Live progress for the UI.
    std::function<void(const std::string& title, const Json& metadata)> update;
    bool cancelled() const { return cancel && cancel->load(); }
};

struct ToolResult {
    std::string output;
    std::string title;
    Json metadata;
    bool error = false;
    std::vector<llm::Image> images;
    static ToolResult fail(const std::string& msg) {
        ToolResult r;
        r.output = msg;
        r.error = true;
        return r;
    }
};

class Tool {
public:
    virtual ~Tool() = default;
    virtual std::string name() const = 0;
    virtual std::string description() const = 0;
    // The description sent to the model; tools that list agents or skills
    // build it from the engine's current state.
    virtual std::string describe(Engine& engine) const { (void)engine; return description(); }
    virtual Json schema() const = 0;   // JSON Schema of the arguments
    // Permissions to check before running (empty: always allowed).
    virtual std::vector<PermissionNeed> permissions(const Json&, const ToolContext&) const { return {}; }
    // A one-line title for the UI before/while it runs.
    virtual std::string title(const Json&) const { return name(); }
    virtual ToolResult execute(const Json& input, ToolContext& ctx) = 0;
    // Hidden from the model unless enabled by the platform (Switch-only tools
    // are still available on the host build, simulated).
    virtual bool available() const { return true; }
    // Offered to the model right now (the runner tool: while a PC is connected).
    virtual bool offered(Engine& engine) const { (void)engine; return true; }
};

class ToolRegistry {
public:
    void add(std::unique_ptr<Tool> t) { tools_.push_back(std::move(t)); }
    Tool* get(const std::string& name) const;
    const std::vector<std::unique_ptr<Tool>>& all() const { return tools_; }
private:
    std::vector<std::unique_ptr<Tool>> tools_;
};

// Schema helpers.
Json schema_object(std::initializer_list<std::pair<const char*, Json>> props, std::initializer_list<const char*> required);
Json schema_string(const char* description);
Json schema_number(const char* description);
Json schema_bool(const char* description);
Json schema_enum(const char* description, std::initializer_list<const char*> values);
Json schema_array(const char* description, Json items);

// Registers every built-in tool.
void register_builtin_tools(ToolRegistry& reg);

// A tool of an MCP server (mcp_tool.cpp).
namespace mcp { class Manager; struct ToolDef; }
// plugin: a tool of an OpenCode plugin (named as the plugin names it).
std::unique_ptr<Tool> make_mcp_tool(mcp::Manager& m, const mcp::ToolDef& d, bool plugin = false);

// Helpers shared by tools.
std::string resolve_path(const ToolContext& ctx, const std::string& path);
std::string truncate_output(const std::string& out, size_t max_bytes, size_t max_lines, const std::string& save_path, bool* truncated = nullptr);

}  // namespace oc
