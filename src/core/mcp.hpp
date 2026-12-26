// mcp.hpp — MCP servers, as OpenCode's "mcp" config names them: their tools
// join the agent's. Remote servers speak Streamable HTTP (or the older HTTP +
// SSE); local ones run a command and speak JSON-RPC on its standard input and
// output: a process on a computer, nxsh (node, python3, lua...) on the console.
#pragma once
#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "json.hpp"
#include "llm.hpp"

namespace oc::mcp {

struct ServerConfig {
    std::string name;
    std::string type = "local";                 // local | remote
    std::vector<std::string> command;           // local
    std::map<std::string, std::string> environment;
    std::string url;                            // remote
    std::vector<std::pair<std::string, std::string>> headers;
    bool enabled = true;
    bool nxsh = false;                          // local: run in nxsh (always on the console)
    int timeout_ms = 30000;                     // starting up and listing tools
    bool plain = false;                         // tools named as the server names them (OpenCodeNX's plugin host)
    // From opencode.json's {"type": "local", "command": [...], ...}.
    static bool from_json(const std::string& name, const Json& j, ServerConfig& out, std::string* err);
    std::string target() const;                 // the URL, or the command line
};

struct ToolDef {
    std::string id;            // <server>_<tool>, as OpenCode names it
    std::string server, name;  // the server's own names
    std::string description;
    Json schema;
};

struct Status {
    std::string name, type, target;
    std::string status;        // connected | connecting | failed | disabled
    std::string error;
    std::string server_name;   // what the server calls itself
    int tools = 0;
    Json to_json() const;
};

struct CallResult {
    std::string text;
    std::vector<llm::Image> images;
    bool error = false;
};

class Client;

class Manager {
public:
    Manager();
    ~Manager();
    // Starts, restarts and stops servers to match `mcp` (the config's "mcp"
    // object), each on a thread of its own. cwd: where local commands start.
    void configure(const Json& mcp, const std::string& cwd);
    // Waits up to timeout_ms for servers still starting (tests, the CLI).
    void wait_ready(int timeout_ms);
    std::vector<ToolDef> tools();
    bool find(const std::string& id, ToolDef& out);
    // Calls a tool; false (with out.text saying why) when it failed to run.
    // meta: sent as the call's "_meta" (the session and the call it is for).
    bool call(const std::string& id, const Json& args, const std::atomic<bool>* cancel, int timeout_ms, CallResult& out,
              const Json& meta = Json());
    // Any request, or a notification, to one connected server.
    bool request(const std::string& name, const std::string& method, const Json& params, Json& result, std::string& err,
                 int timeout_ms, const std::atomic<bool>* cancel = nullptr);
    bool notify(const std::string& name, const std::string& method, const Json& params);
    // The prompts servers offer, as the slash commands OpenCode makes of them.
    struct Prompt {
        std::string server, name, description;
        std::vector<std::pair<std::string, bool>> args;   // name, required
        std::string command() const;                      // <server>:<prompt>
    };
    std::vector<Prompt> prompts();
    // A prompt's text, its arguments filled in from argv in order (the last
    // one takes the rest).
    bool prompt_text(const Prompt& p, const std::vector<std::string>& argv, std::string& text, std::string& err);
    // Whether a connected server offers resources.
    bool has_resources();
    // One kind of a server's resources: resources/list, or the addresses with
    // parameters ({"uriTemplate"}). A view for a client to draw is left out.
    bool list_resources(const std::string& name, bool templates, std::vector<Json>& out, std::string& err,
                        const std::atomic<bool>* cancel = nullptr);
    // What the server said it offers when it connected ({} when it isn't).
    Json capabilities(const std::string& name);
    // Answers the servers' own requests that MCP doesn't define: 1 answered
    // (result), -1 failed (err), 0 not offered.
    using RequestFn = std::function<int(const std::string& method, const Json& params, Json& result, std::string& err)>;
    void on_request(RequestFn fn);
    std::vector<Status> status();
    bool status(const std::string& name, Status& out);
    // Connects (again, on a thread of its own) or disconnects one server now;
    // false: no such server.
    bool connect(const std::string& name);
    bool disconnect(const std::string& name);
    void shutdown();
    // Called (from any thread) when a server's status or tools change.
    void on_change(std::function<void(const std::string& name)> fn);

private:
    struct Notify {
        std::mutex m;
        std::function<void(const std::string&)> fn;
    };
    std::mutex m_;
    std::string cwd_;
    std::map<std::string, std::shared_ptr<Client>> clients_;
    std::map<std::string, std::string> fingerprints_;   // config each client was made from
    std::map<std::string, std::string> bad_;            // servers whose config is wrong, and why
    std::shared_ptr<Notify> notify_ = std::make_shared<Notify>();
    std::shared_ptr<RequestFn> request_fn_ = std::make_shared<RequestFn>();
    void start(const std::shared_ptr<Client>& c);
};

// OpenCode's tool names: the server's and the tool's, with anything but
// letters, digits, '_' and '-' made '_'.
std::string tool_id(const std::string& server, const std::string& tool);

}  // namespace oc::mcp
