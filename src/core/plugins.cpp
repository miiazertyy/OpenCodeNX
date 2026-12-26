// plugins.cpp — OpenCode plugins, as OpenCode loads them: the "plugin" list in
// the config files (paths, file:// URLs and packages, with options) and the JS
// or TS files in <data>/plugin(s) and a project's .opencode/plugin(s). They run
// in one process of nxsh's node, romfs:/js/plugin/host.js, which speaks MCP's
// JSON-RPC: the engine reaches it through an mcp::Manager of its own. Its
// tools join the agent's under their own names, and its hooks are asked for
// by name (OpenCode's tool.execute.before, permission.ask, shell.env...).
#include <algorithm>
#include <set>

#include "engine.hpp"
#include "mcp.hpp"
#include "updater.hpp"
#include "util.hpp"
#include "vfs.hpp"
#include "zip.hpp"

namespace oc {

#ifdef OCNX_AGENTD
// The chat agent (the app closed) has no node: plugins run with the app.
Json Engine::plugin_status() { return Json::object().set("status", "off").set("plugins", Json::array()); }
bool Engine::plugin_has(const std::string&) { return false; }
bool Engine::plugin_hook(const std::string&, const Json&, Json&, std::string*) { return true; }
void Engine::set_local_server(const std::string&, const std::string&) {}
void Engine::configure_plugins() {}
void Engine::plugin_request_hooks(const std::string&, const AgentInfo&, const ProviderInfo&, const ModelInfo&, llm::Request&) {}
#else

namespace {

const char* kHost = "plugins";   // the host's name in plugins_

bool plugin_file(const std::string& name) {
    for (const char* ext : {".js", ".mjs", ".cjs", ".ts", ".mts", ".cts"})
        if (ends_with(name, ext)) return true;
    return false;
}

// A spec relative to the config file that names it, as OpenCode resolves it.
std::string resolve_spec(const std::string& spec, const std::string& folder) {
    if (starts_with(spec, "./") || starts_with(spec, "../")) return "file://" + vfs::normalize(folder, spec);
    return spec;
}

}  // namespace

void Engine::configure_plugins() {
    Json specs = Json::array();
    std::set<std::string> seen;
    auto add = [&](const std::string& spec, const Json& options) {
        if (spec.empty() || !seen.insert(spec).second) return;
        Json e = Json::object();
        e["spec"] = spec;
        if (options.is_object()) e["options"] = options;
        specs.push_back(e);
    };
    // Files in the plugin folders, then the config files' lists (OpenCode's order).
    std::vector<std::string> dirs = {data_dir_ + "/plugin", data_dir_ + "/plugins"};
    {
        std::vector<std::string> chain;
        std::string cur = project_dir_;
        for (;;) {
            chain.insert(chain.begin(), cur);
            if (cur == "/" || cur.empty()) break;
            cur = vfs::dirname(cur);
        }
        for (const auto& d : chain)
            for (const char* sub : {".opencode/plugin", ".opencode/plugins", ".opencodenx/plugin", ".opencodenx/plugins"})
                dirs.push_back(vfs::join(d, sub));
    }
    std::string stamp;
    for (const auto& d : dirs) {
        std::vector<vfs::Entry> es;
        if (!vfs::is_dir(d) || !vfs::list_dir(d, es)) continue;
        std::sort(es.begin(), es.end(), [](const vfs::Entry& a, const vfs::Entry& b) { return a.name < b.name; });
        for (const auto& e : es)
            if (!e.is_dir && plugin_file(e.name) && e.name[0] != '.') {
                add(d + "/" + e.name, Json());
                stamp += e.name + ":" + std::to_string(e.mtime) + ":" + std::to_string(e.size) + ";";
            }
    }
    for (const auto& f : Config::config_files(data_dir_, project_dir_)) {
        Json j;
        if (!Config::read_config_file(f.first, j)) continue;
        Config::old_names(j);
        if (!j["plugin"].is_array()) continue;
        for (const auto& p : j["plugin"].elements()) {
            if (p.is_string()) add(resolve_spec(p.str(), f.second), Json());
            else if (p.is_array() && p.size() >= 1 && p[0].is_string()) add(resolve_spec(p[0].str(), f.second), p.size() > 1 ? p[1] : Json());
        }
    }
    Json servers = Json::object();
    if (specs.size() > 0) {
        // The host itself: a file node can run, kept up to date from the romfs.
        std::string src, host = data_dir_ + "/cache/plugin-host.js", have;
        if (zip::read_bundled("romfs:/js/plugin/host.js", src)) {
            if (!vfs::read_file(host, have) || have != src) {
                vfs::mkdirs(data_dir_ + "/cache");
                vfs::write_file(host, src);
            }
        }
        Json env = Json::object();
        env["OPENCODENX_PLUGINS"] = specs.dump();
        env["OPENCODENX_DIR"] = project_dir_;
        env["OPENCODENX_DATA"] = data_dir_;
        env["OPENCODENX_VERSION"] = updater::current_version();
        env["OPENCODENX_STAMP"] = stamp;   // an edited plugin file starts the host again
        Json cmd = Json::array();
        cmd.push_back("node");
        cmd.push_back(host);
        Json h = Json::object();
        h["type"] = "local";
        h["command"] = cmd;
        h["nxsh"] = true;
        h["_plain"] = true;
        h["timeout"] = 120000.0;   // loading TypeScript plugins on the console takes a while
        h["environment"] = env;
        servers[kHost] = h;
    }
    if (!plugins_wired_) {
        plugins_wired_ = true;
        plugins_->on_change([this](const std::string&) {
            Json caps = plugins_->capabilities(kHost)["experimental"]["opencodenx"];
            std::set<std::string> hooks;
            for (const auto& h : caps["hooks"].elements()) hooks.insert(h.str());
            {
                std::lock_guard<std::mutex> g(plugin_mu_);
                plugin_hooks_ = hooks;
            }
            plugin_events_ = hooks.count("event") > 0;
            emit("plugin.updated", plugin_status());
        });
        plugins_->on_request([this](const std::string& method, const Json&, Json& result, std::string&) {
            if (method != "opencodenx/server") return 0;
            std::lock_guard<std::mutex> g(plugin_mu_);
            result = Json::object();
            result["url"] = local_url_;
            result["key"] = local_key_;
            return 1;
        });
        // Every event goes to the plugins' event hooks, as OpenCode's bus does.
        subscribe([this](const Event& e) {
            if (!plugin_events_.load() || e.type == "plugin.updated") return;
            Json ev = Json::object();
            ev["type"] = e.type;
            ev["properties"] = e.properties;
            plugins_->notify(kHost, "notifications/opencodenx/event", Json::object().set("event", ev));
        });
    }
    if (servers.size() == 0) {   // the host stops: its hooks go with it now
        std::lock_guard<std::mutex> g(plugin_mu_);
        plugin_hooks_.clear();
        plugin_events_ = false;
    }
    plugins_->configure(servers, project_dir_);
}

void Engine::set_local_server(const std::string& url, const std::string& key) {
    std::lock_guard<std::mutex> g(plugin_mu_);
    local_url_ = url;
    local_key_ = key;
}

Json Engine::plugin_status() {
    Json out = Json::object();
    mcp::Status st;
    if (!plugins_->status(kHost, st)) {
        out["status"] = "none";
        out["plugins"] = Json::array();
        return out;
    }
    out["status"] = st.status;
    if (!st.error.empty()) out["error"] = st.error;
    Json caps = plugins_->capabilities(kHost)["experimental"]["opencodenx"];
    out["plugins"] = caps["plugins"].is_array() ? caps["plugins"] : Json::array();
    out["hooks"] = caps["hooks"].is_array() ? caps["hooks"] : Json::array();
    return out;
}

bool Engine::plugin_has(const std::string& hook) {
    std::lock_guard<std::mutex> g(plugin_mu_);
    return plugin_hooks_.count(hook) > 0;
}

bool Engine::plugin_hook(const std::string& hook, const Json& input, Json& output, std::string* err) {
    if (!plugin_has(hook)) return true;
    Json params = Json::object();
    params["name"] = hook;
    params["input"] = input;
    params["output"] = output;
    Json result;
    std::string e;
    if (!plugins_->request(kHost, "opencodenx/hook", params, result, e, 30000)) {
        if (err) *err = e;
        return false;
    }
    if (result["output"].is_object()) output = result["output"];
    return true;
}

void Engine::plugin_request_hooks(const std::string& session_id, const AgentInfo& agent, const ProviderInfo& provider,
                                  const ModelInfo& model, llm::Request& req) {
    Json mref = Json::object().set("id", model.id).set("providerID", provider.id).set("modelID", model.id);
    if (plugin_has("chat.params")) {
        Json in = Json::object();
        in["sessionID"] = session_id;
        in["agent"] = agent.name;
        in["model"] = mref;
        in["provider"] = Json::object().set("id", provider.id).set("name", provider.name);
        Json out = Json::object();
        out["temperature"] = req.temperature >= 0 ? Json(req.temperature) : Json();
        out["topP"] = req.top_p >= 0 ? Json(req.top_p) : Json();
        out["options"] = req.extra_body.is_object() ? req.extra_body : Json::object();
        if (plugin_hook("chat.params", in, out)) {
            if (out["temperature"].is_number()) req.temperature = out["temperature"].number();
            if (out["topP"].is_number()) req.top_p = out["topP"].number();
            if (out["options"].is_object() && out["options"].size() > 0) req.extra_body = out["options"];
        }
    }
    if (plugin_has("experimental.chat.system.transform")) {
        Json in = Json::object().set("sessionID", session_id).set("model", mref);
        Json out = Json::object();
        Json sys = Json::array();
        sys.push_back(req.system);
        out["system"] = sys;
        if (plugin_hook("experimental.chat.system.transform", in, out) && out["system"].is_array()) {
            std::vector<std::string> parts;
            for (const auto& p : out["system"].elements())
                if (p.is_string() && !p.str().empty()) parts.push_back(p.str());
            req.system = join(parts, "\n\n");
        }
    }
}

#endif

}  // namespace oc
