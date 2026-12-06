// config.hpp — opencodenx.json (opencode.json-shaped), provider presets,
// auth.json (API keys) and state.json (what the UI remembers).
#pragma once
#include <string>
#include <utility>
#include <vector>

#include "json.hpp"
#include "permission.hpp"
#include "util.hpp"

namespace oc {

struct ModelInfo {
    std::string id;            // sent to the provider
    std::string name;          // shown in the UI
    int64_t context = 128000;
    int64_t output = 8192;
    double cost_input = 0;     // USD per million tokens
    double cost_output = 0;
    double cost_cache_read = 0;
    double cost_cache_write = 0;
    bool tools = true;
    bool images = false;
    bool reasoning = false;
    double temperature = -1;
    std::string reasoning_effort;
    Json options;              // merged into the request body
};

struct ProviderInfo {
    std::string id;
    std::string name;
    std::string api = "openai";       // openai | anthropic
    std::string base_url;
    std::string api_key;
    std::string env;                  // environment variable holding the key
    std::string key_url;              // where to get a key (shown in /connect)
    bool needs_key = true;
    bool claude_login = false;        // offers "Log in with claude.ai" (OAuth)
    bool send_reasoning = false;      // echo reasoning_content back (DeepSeek)
    bool builtin = false;
    std::vector<std::pair<std::string, std::string>> headers;
    std::vector<ModelInfo> models;
    Json options;
    // Claude.ai OAuth credential (auth.json "type": "oauth").
    std::string oauth_access;
    std::string oauth_refresh;
    int64_t oauth_expires = 0;        // unix ms
    bool has_oauth() const { return !oauth_refresh.empty() || !oauth_access.empty(); }
    bool oauth_expired() const { return oauth_expires > 0 && now_ms() > oauth_expires - 60000; }
    bool has_key() const { return !needs_key || !api_key.empty() || has_oauth(); }
    const ModelInfo* model(const std::string& id) const;
};

class Config {
public:
    // Loads defaults, then <data>/opencodenx.json(c), then project configs from
    // the SD root down to `project_dir`, then auth.json and state.json.
    bool load(const std::string& data_dir, const std::string& project_dir);

    Json raw;                         // the merged config
    std::vector<std::string> errors;  // problems found while loading

    std::vector<ProviderInfo> providers;
    std::string model;                // provider/model for new sessions
    std::string small_model;          // titles and summaries
    std::string default_agent = "build";
    std::string theme = "opencode";
    bool tls_verify = true;
    bool autoupdate = true;
    bool snapshots = true;
    bool auto_compact = true;
    int64_t compaction_keep_tokens = 20000;
    bool server_enabled = true;
    int server_port = 4096;
    std::string server_password;
    bool server_pairing = true;       // devices sign in by scanning the QR code (state.json)
    int64_t tool_max_lines = 2000;
    int64_t tool_max_bytes = 50 * 1024;
    int max_steps = 60;
    std::vector<std::string> instructions;
    std::vector<std::string> skill_paths;
    std::vector<PermissionRule> permissions;   // config rules (after the defaults)
    Json tools_enabled;                        // {"websearch": false}

    // UI state (state.json).
    bool auto_approve = false;
    bool expert_mode = false;      // auto-approve also covers system data
    bool perf_overlay = false;     // frame time, draw calls, CPU and memory on screen
    bool show_thinking = true;
    bool show_details = true;
    std::vector<std::string> recent_models;
    double font_scale = 1.0;

    std::string data_dir;             // virtual path, e.g. /switch/OpenCodeNX

    ProviderInfo* provider(const std::string& id);
    const ProviderInfo* provider(const std::string& id) const;
    // Resolves "provider/model". A model the provider does not list is
    // accepted with default limits (any id the API knows works).
    bool resolve_model(const std::string& ref, const ProviderInfo*& p, ModelInfo& m) const;
    // The model for a new session: state/config choice, else the first
    // provider that has a key.
    std::string effective_model() const;
    std::string effective_small_model() const;

    bool set_api_key(const std::string& provider_id, const std::string& key, std::string* err = nullptr);
    bool remove_api_key(const std::string& provider_id);
    // Claude.ai OAuth credential ("type": "oauth" in auth.json).
    bool set_oauth(const std::string& provider_id, const std::string& access, const std::string& refresh,
                   int64_t expires_at, std::string* err = nullptr);
    bool save_state(std::string* err = nullptr) const;
    void remember_model(const std::string& ref);
    // Writes a key into opencodenx.json (comments in that file are lost).
    bool save_config_value(const std::string& key, const Json& value, std::string* err = nullptr);

    std::string config_path() const { return data_dir + "/opencodenx.json"; }
    std::string auth_path() const { return data_dir + "/auth.json"; }
    std::string state_path() const { return data_dir + "/state.json"; }

    static std::vector<ProviderInfo> presets();
    static Json default_config_json();
private:
    void apply(const Json& j);
    void load_providers();
};

// {env:NAME} and {file:path} substitution inside every string of a JSON tree.
void substitute_variables(Json& j, const std::string& config_dir);

}  // namespace oc
