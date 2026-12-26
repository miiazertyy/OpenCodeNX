// config.hpp — opencodenx.json (opencode.json-shaped), provider presets,
// auth.json (API keys) and state.json (what the UI remembers).
#pragma once
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "catalog.hpp"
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
    catalog::Reasoning reasoning_options;   // effort levels, on/off, budget (variant.hpp)
    Json variants;             // the config's own: {"high": {"reasoningEffort": "high"}, "low": {"disabled": true}}
    // From the model catalog (models.dev, OpenCode Zen).
    std::string api;           // protocol when it differs from the provider's ("none" = not spoken yet)
    std::string base_url;      // endpoint when it differs from the provider's
    std::string status;        // "", "alpha", "beta", "deprecated"
    bool free = false;         // costs nothing
    bool custom = false;       // added by the user (kept in state.json)
    bool deprecated() const { return status == "deprecated"; }
};

// A folder, or a Git repository, the agent may look in (references.cpp).
struct Reference {
    std::string name, path, description, repository, branch;
    bool hidden = false;   // not told to the agent
};
bool is_url(const std::string& s);
// "owner/repo", "github:owner/repo", "host/path", git@host:path or an
// address: what git clones, and its folder's name.
bool parse_repository(const std::string& input, std::string& remote, std::string& folder);

struct ProviderInfo {
    std::string id;
    std::string name;
    std::string api = "openai";       // openai | openai-responses | anthropic; "" = not spoken on the console yet
    std::string base_url;
    std::string api_key;
    std::string env;                  // environment variable holding the key
    std::string key_url;              // where to get a key (shown in /connect)
    bool needs_key = true;
    bool claude_login = false;        // offers "Log in with claude.ai" (OAuth)
    bool send_reasoning = false;      // echo reasoning_content back (DeepSeek)
    bool builtin = false;
    bool preset = false;              // one of OpenCodeNX's own presets (shown first)
    bool keyless = false;             // free models work without a key (OpenCode Zen's "public" key)
    std::string npm;                  // the AI SDK package OpenCode uses for it
    std::string doc;                  // its documentation (from models.dev)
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
    bool supported() const { return !api.empty(); }
    // Can this model be used right now: a key, or a free model of a keyless provider.
    bool usable(const ModelInfo& m) const { return supported() && (has_key() || (keyless && m.free)); }
    const ModelInfo* model(const std::string& id) const;
};

// The protocol a request to this model uses.
inline const std::string& model_api(const ProviderInfo& p, const ModelInfo& m) { return m.api.empty() ? p.api : m.api; }
inline const std::string& model_base_url(const ProviderInfo& p, const ModelInfo& m) {
    return m.base_url.empty() ? p.base_url : m.base_url;
}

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
    bool models_refresh = true;       // download the model catalog once a day
    bool snapshots = true;
    bool auto_compact = true;
    int64_t compaction_keep_tokens = 20000;
    double compaction_buffer_share = 0;   // "20%" of the model's window kept free (0: compaction_buffer)
    int64_t compaction_buffer = -1;       // tokens kept free (-1: what fits the model)
    bool automations = true;              // false: none starts by itself
    std::vector<Reference> references;
    bool server_enabled = true;
    int server_port = 4096;
    std::string server_password;
    bool server_pairing = true;       // devices sign in by scanning the QR code (state.json)
    bool chat_when_closed = true;     // the chat agent answers the WebUI while the app is closed (state.json)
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
    bool sidebar = true;           // the console's side panel, when the screen has room for it
    bool perf_overlay = false;     // frame time, draw calls, CPU and memory on screen
    // The clock at the top right, as a tap on it cycles: "digital", "analog",
    // "open" (the time and how long OpenCodeNX has been open) or "full" (all
    // of them, with seconds).
    std::string clock = "digital";
    bool show_thinking = true;
    bool show_details = true;
    // A prompt sent while the agent works: "queue" waits for the turn to
    // end, "steer" joins it between two steps.
    std::string followup = "queue";
    std::string language;          // the agent answers in it (empty: the one you write in)
    std::string menu_language;     // the menus', "fr" (empty: the console's)
    std::vector<std::string> recent_models;
    std::vector<std::string> favorite_models;    // provider/model, first in the model lists
    std::vector<std::string> pinned_sessions;    // session ids, first in the session lists
    static bool toggle(std::vector<std::string>& list, const std::string& id);   // true: now in it
    // The variant picked for each model ("provider/model" -> "high"), as
    // OpenCode remembers it. Missing: the model's default.
    std::map<std::string, std::string> model_variants;
    double font_scale = 1.0;
    // How the console draws the UI: "gpu" (SDL2 on the GPU) or "cpu" (the
    // framebuffer, drawn by the processor). Read when the app starts.
    std::string renderer = "gpu";
    // File transfer from + > FTP server and + > MTP over USB: the SD card.
    bool ftp_enabled = false;
    int ftp_port = 5000;
    std::string ftp_user;       // empty: any name
    std::string ftp_password;   // empty: no password
    bool mtp_enabled = false;
    // The keyboard: OpenCodeNX's own ("builtin") or the system one ("nintendo").
    std::string keyboard = "builtin";
    std::vector<std::string> kb_layouts;   // enabled layouts, in order (empty: from the console's language)
    std::string kb_place = "docked";       // docked | floating | split | left | right
    double kb_scale = 1.0;                 // key size, 0.8–1.25
    double kb_opacity = 1.0;               // 0.6–1
    bool kb_code_row = false;              // Tab, Esc, Ctrl, arrows and brackets above the letters
    bool kb_suggest = true;                // the suggestion bar
    bool kb_dual = false;                  // dual-stick typing: each stick picks a key on its half, L and R type them
    bool kb_rumble = false;                // a short HD Rumble click on each key
    int kb_float_x = -1, kb_float_y = -1;  // where the floating keyboard was left (-1: default)
    // Folders: where new sessions start, and the ones opened lately (newest first).
    std::string workspace;
    std::vector<std::string> recent_folders;

    std::string data_dir;             // virtual path, e.g. /switch/OpenCodeNX

    // Every model OpenCode knows (models.dev + OpenCode Zen), merged into
    // `providers`. Loaded from the SD card or the built-in copy.
    std::shared_ptr<const catalog::Data> catalog;
    bool show_deprecated = false;     // list models the catalog marks deprecated
    bool listed(const ModelInfo& m) const { return show_deprecated || !m.deprecated() || m.custom; }
    // Swaps in a newer catalog and rebuilds the provider list. Only call it
    // when nothing holds a reference into `providers` (no agent running).
    void set_catalog(std::shared_ptr<const catalog::Data> c);

    ProviderInfo* provider(const std::string& id);
    const ProviderInfo* provider(const std::string& id) const;
    // Resolves "provider/model" (or OpenCode's "provider/model#variant",
    // the variant left out). A model the provider does not list is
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
    // Removes a key from opencodenx.json; true when it was there and the file was written.
    bool remove_config_value(const std::string& key, std::string* err = nullptr);
    // The config files read, lowest priority first: (path, the folder their
    // {file:} paths start from).
    static std::vector<std::pair<std::string, std::string>> config_files(const std::string& dir, const std::string& project_dir);
    // A config file as written ({env:} and {file:} left as they are); false
    // when it is missing or not JSON.
    static bool read_config_file(const std::string& path, Json& out);
    // OpenCode 2's names for its settings, made the ones it had before.
    static void old_names(Json& j);
    // The "mcp" object merged from every config file, {env:} and {file:}
    // filled in. origins: the file each server's entry last came from.
    static Json load_mcp(const std::string& dir, const std::string& project_dir,
                         std::map<std::string, std::string>* origins = nullptr);

    std::string config_path() const { return data_dir + "/opencodenx.json"; }
    std::string auth_path() const { return data_dir + "/auth.json"; }
    std::string state_path() const { return data_dir + "/state.json"; }

    static std::vector<ProviderInfo> presets();
    static Json default_config_json();
private:
    void apply(const Json& j);
    void load_providers();
    void merge_catalog();
    void build_providers();   // presets + catalog + config, then keys and UI state
};

// {env:NAME} and {file:path} substitution inside every string of a JSON tree.
void substitute_variables(Json& j, const std::string& config_dir);

}  // namespace oc
