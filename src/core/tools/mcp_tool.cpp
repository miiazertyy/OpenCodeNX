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

std::string cut_output(const std::string& out, ToolContext& ctx, ToolResult& r) {
    bool cut = false;
    std::string s = truncate_output(out, ctx.engine ? (size_t)ctx.engine->config().tool_max_bytes : 50 * 1024,
                                    ctx.engine ? (size_t)ctx.engine->config().tool_max_lines : 2000,
                                    ctx.engine ? ctx.engine->tool_output_path(ctx.call_id) : "", &cut);
    r.metadata["truncated"] = cut;
    return s;
}

// The resources of MCP servers (OpenCode's two tools for them), offered
// while a server that has some is connected.
class ListResourcesTool : public Tool {
public:
    std::string name() const override { return "list_mcp_resources"; }
    std::string description() const override {
        return "Lists documents, records and other data that MCP servers offer. Use it when the user refers to something that is not a "
               "file, such as a URI with a scheme of its own, then load a match with read_mcp_resource. Templates are resources with "
               "parameters in their address: fill in the uriTemplate's {placeholders} before reading.";
    }
    Json schema() const override { return schema_object({{"server", schema_string("The MCP server's name; every server when left out")}}, {}); }
    std::string title(const Json& in) const override { return in["server"].str("MCP resources"); }
    bool offered(Engine& e) const override { return e.mcp().has_resources(); }
    ToolResult execute(const Json& in, ToolContext& ctx) override {
        if (!ctx.engine) return ToolResult::fail("MCP servers need the engine");
        mcp::Manager& m = ctx.engine->mcp();
        const std::string only = in["server"].str();
        ToolResult r;
        int n = 0;
        bool known = false;
        for (const auto& s : m.status()) {
            if (!only.empty() && s.name != only) continue;
            known = true;
            if (s.status != "connected" || !m.capabilities(s.name).has("resources")) {
                if (!only.empty()) return ToolResult::fail("The MCP server " + only + (s.status == "connected" ? " offers no resources" : " is " + s.status));
                continue;
            }
            for (const char* kind : {"resources", "resourceTemplates"}) {
                const bool tpl = kind[8] == 'T';
                std::string cursor, err;
                for (int page = 0; page < 20 && !ctx.cancelled(); page++) {
                    Json params = Json::object(), res;
                    if (!cursor.empty()) params["cursor"] = cursor;
                    if (!m.request(s.name, tpl ? "resources/templates/list" : "resources/list", params, res, err, 30000, ctx.cancel)) {
                        if (!tpl) r.output += s.name + ": " + err + "\n";
                        break;
                    }
                    for (const auto& x : res[kind].elements()) {
                        std::string uri = x[tpl ? "uriTemplate" : "uri"].str();
                        if (uri.empty() || starts_with(uri, "ui://")) continue;   // views for a client to draw
                        r.output += s.name + (tpl ? "  template  " : "  ") + uri + "  " + x["name"].str(x["title"].str());
                        if (!x["mimeType"].str().empty()) r.output += " (" + x["mimeType"].str() + ")";
                        if (!x["description"].str().empty()) r.output += ": " + x["description"].str();
                        r.output += "\n";
                        n++;
                    }
                    cursor = res["nextCursor"].str();
                    if (cursor.empty()) break;
                }
            }
        }
        if (!only.empty() && !known) return ToolResult::fail("No MCP server is named " + only);
        if (r.output.empty()) r.output = "No resources.";
        r.output = cut_output(r.output, ctx, r);
        r.title = title(in);
        r.metadata["count"] = n;
        return r;
    }
};

class ReadResourceTool : public Tool {
public:
    std::string name() const override { return "read_mcp_resource"; }
    std::string description() const override {
        return "Reads one resource of an MCP server by its URI, whole (a long one is cut and saved to a file you can read). Images are shown to you.";
    }
    Json schema() const override {
        return schema_object({{"server", schema_string("The server that list_mcp_resources names")},
                              {"uri", schema_string("The resource's exact URI, or a template's with its parameters filled in")}},
                             {"server", "uri"});
    }
    std::string title(const Json& in) const override { return in["server"].str() + " · " + in["uri"].str(); }
    bool offered(Engine& e) const override { return e.mcp().has_resources(); }
    std::vector<PermissionNeed> permissions(const Json& in, const ToolContext&) const override {
        PermissionNeed n;
        n.action = name();
        n.resources = {in["server"].str() + ":" + in["uri"].str()};
        n.title = "Read " + in["uri"].str() + " from the MCP server " + in["server"].str();
        n.always = {in["server"].str() + ":*"};
        return {n};
    }
    ToolResult execute(const Json& in, ToolContext& ctx) override {
        if (!ctx.engine) return ToolResult::fail("MCP servers need the engine");
        Json res;
        std::string err, out;
        if (!ctx.engine->mcp().request(in["server"].str(), "resources/read", Json::object().set("uri", in["uri"].str()), res, err, 120000, ctx.cancel))
            return ToolResult::fail("Reading " + in["uri"].str() + " failed: " + err);
        ToolResult r;
        const bool sees = ctx.engine->model_supports_images(ctx.session_id);
        for (const auto& c : res["contents"].elements()) {
            std::string mime = c["mimeType"].str();
            if (c.has("text")) out += "[Resource " + c["uri"].str() + "]\n" + c["text"].str() + "\n";
            else if (starts_with(mime, "image/") && sees) {
                out += "[Resource " + c["uri"].str() + " (" + mime + ")]\n";
                r.images.push_back({mime, c["blob"].str()});
            } else
                out += "[Resource " + c["uri"].str() + (mime.empty() ? "" : " (" + mime + ")") + ": " + std::to_string(c["blob"].str().size() * 3 / 4) + " bytes of binary data left out]\n";
        }
        r.output = cut_output(out.empty() ? "(The resource is empty.)" : out, ctx, r);
        r.title = title(in);
        r.metadata["server"] = in["server"].str();
        return r;
    }
};

}  // namespace

void register_mcp_resource_tools(ToolRegistry& reg) {
    reg.add(std::make_unique<ListResourcesTool>());
    reg.add(std::make_unique<ReadResourceTool>());
}

std::unique_ptr<Tool> make_mcp_tool(mcp::Manager& m, const mcp::ToolDef& d, bool plugin) { return std::make_unique<McpTool>(m, d, plugin); }

}  // namespace oc
