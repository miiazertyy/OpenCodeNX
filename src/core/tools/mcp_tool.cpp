// mcp_tool.cpp — an MCP server's tool, as the engine runs it: the arguments go
// to the server, and its text and images come back as the tool's result.
#include "../engine.hpp"
#include "../mcp.hpp"
#include "../util.hpp"
#include "tool.hpp"
#include "tools_internal.hpp"

namespace oc {
namespace {

class McpTool : public Tool {
public:
    McpTool(mcp::Manager& m, mcp::ToolDef d, bool plugin) : m_(m), d_(std::move(d)), plugin_(plugin) {}
    std::string name() const override { return d_.id; }
    std::string description() const override { return d_.description; }
    Json schema() const override { return d_.schema; }
    std::string title(const Json&) const override { return plugin_ ? d_.name : d_.server + " · " + d_.name; }
    // OpenCode's rules name MCP tools by their id ("github_*": "ask"); with no
    // rule they run, as in OpenCode.
    std::vector<PermissionNeed> permissions(const Json& in, const ToolContext&) const override {
        PermissionNeed n;
        n.action = d_.id;
        n.resources = {"*"};
        n.title = plugin_ ? "Use the plugin tool " + d_.name : "Use " + d_.name + " from the MCP server " + d_.server;
        n.always = {"*"};
        n.metadata = Json::object();
        n.metadata["input"] = in;
        return {n};
    }
    ToolResult execute(const Json& in, ToolContext& ctx) override {
        mcp::CallResult cr;
        Json meta;
        if (plugin_) {   // what OpenCode hands a plugin tool's execute()
            meta = Json::object();
            meta["sessionID"] = ctx.session_id;
            meta["messageID"] = ctx.message_id;
            meta["agent"] = ctx.agent;
            meta["callID"] = ctx.call_id;
            meta["directory"] = ctx.cwd;
        }
        m_.call(d_.id, in, ctx.cancel, 600000, cr, meta);
        ToolResult r;
        r.title = title(in);
        r.error = cr.error;
        r.output = cr.text.empty() && !cr.error ? "(The tool returned nothing.)" : cr.text;
        if (!cr.images.empty()) {
            if (ctx.engine && ctx.engine->model_supports_images(ctx.session_id)) r.images = cr.images;
            else r.output += "\n(" + std::to_string(cr.images.size()) + " image(s) left out: the model in use reads no images.)";
        }
        size_t max_bytes = ctx.engine ? (size_t)ctx.engine->config().tool_max_bytes : 50 * 1024;
        size_t max_lines = ctx.engine ? (size_t)ctx.engine->config().tool_max_lines : 2000;
        bool cut = false;
        r.output = truncate_output(r.output, max_bytes, max_lines, ctx.engine ? ctx.engine->tool_output_path(ctx.call_id) : "", &cut);
        if (!plugin_) r.metadata["server"] = d_.server;
        else r.metadata["plugin"] = true;
        r.metadata["tool"] = d_.name;
        r.metadata["truncated"] = cut;
        return r;
    }

private:
    mcp::Manager& m_;
    mcp::ToolDef d_;
    bool plugin_ = false;
};

}  // namespace

std::unique_ptr<Tool> make_mcp_tool(mcp::Manager& m, const mcp::ToolDef& d, bool plugin) { return std::make_unique<McpTool>(m, d, plugin); }

}  // namespace oc
