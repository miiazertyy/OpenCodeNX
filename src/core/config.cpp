// config.cpp — see config.hpp.
#include "config.hpp"

#include <algorithm>
#include <cstdlib>

#include "catalog.hpp"
#include "util.hpp"
#include "vfs.hpp"

namespace oc {

const ModelInfo* ProviderInfo::model(const std::string& mid) const {
    for (const auto& m : models)
        if (m.id == mid) return &m;
    return nullptr;
}

static ModelInfo mk(const char* id, const char* name, int64_t ctx, int64_t out, bool images = false, bool reasoning = false,
                    double cin = 0, double cout = 0, double ccache = 0) {
    ModelInfo m;
    m.id = id;
    m.name = name;
    m.context = ctx;
    m.output = out;
    m.images = images;
    m.reasoning = reasoning;
    m.cost_input = cin;
    m.cost_output = cout;
    m.cost_cache_read = ccache;
    return m;
}

static ProviderInfo preset(const char* id, const char* name, const char* api, const char* url, const char* env,
                           const char* key_url, std::vector<ModelInfo> models, bool needs_key = true) {
    ProviderInfo p;
    p.id = id;
    p.name = name;
    p.api = api;
    p.base_url = url;
    p.env = env;
    p.key_url = key_url;
    p.models = std::move(models);
    p.needs_key = needs_key;
    p.builtin = true;
    p.preset = true;
    return p;
}

std::vector<ProviderInfo> Config::presets() {
    std::vector<ProviderInfo> v;
    {
        ProviderInfo p = preset("deepseek", "DeepSeek", "openai", "https://api.deepseek.com", "DEEPSEEK_API_KEY",
                                "platform.deepseek.com/api_keys",
                                {mk("deepseek-chat", "DeepSeek Chat", 128000, 8192),
                                 mk("deepseek-reasoner", "DeepSeek Reasoner", 128000, 32768, false, true),
                                 mk("deepseek-flash", "DeepSeek Flash", 1000000, 64000, true, true),
                                 mk("deepseek-v4-pro", "DeepSeek V4 Pro", 1000000, 64000, false, true)});
        p.send_reasoning = true;
        v.push_back(p);
    }
    {
        ProviderInfo p = preset("anthropic", "Anthropic", "anthropic", "https://api.anthropic.com", "ANTHROPIC_API_KEY",
                                "console.anthropic.com/settings/keys",
                                {mk("claude-sonnet-5-5", "Claude Sonnet 5.5", 200000, 32000, true, true),
                                 mk("claude-opus-5-5", "Claude Opus 5.5", 200000, 32000, true, true),
                                 mk("claude-haiku-5-5", "Claude Haiku 5.5", 200000, 16000, true, false)});
        p.claude_login = true;   // "Log in with claude.ai" (Pro/Max subscription, no API key)
        v.push_back(p);
    }
    v.push_back(preset("openai", "OpenAI", "openai", "https://api.openai.com/v1", "OPENAI_API_KEY",
                       "platform.openai.com/api-keys",
                       {mk("gpt-5", "GPT-5", 400000, 128000, true, true), mk("gpt-5-mini", "GPT-5 mini", 400000, 128000, true, true),
                        mk("gpt-4.1", "GPT-4.1", 1000000, 32768, true)}));
    v.push_back(preset("google", "Google Gemini", "openai", "https://generativelanguage.googleapis.com/v1beta/openai",
                       "GEMINI_API_KEY", "aistudio.google.com/apikey",
                       {mk("gemini-2.5-flash", "Gemini 2.5 Flash", 1000000, 65536, true, true),
                        mk("gemini-2.5-pro", "Gemini 2.5 Pro", 1000000, 65536, true, true)}));
    {
        ProviderInfo p = preset("openrouter", "OpenRouter", "openai", "https://openrouter.ai/api/v1", "OPENROUTER_API_KEY",
                                "openrouter.ai/keys", {});
        p.headers.emplace_back("HTTP-Referer", "https://github.com/miiazertyy/OpenCodeNX");
        p.headers.emplace_back("X-Title", "OpenCodeNX");
        v.push_back(p);
    }
    {
        // Free models work without an account: OpenCode sends the key
        // "public" when none is set, and so does OpenCodeNX.
        ProviderInfo p = preset("opencode", "OpenCode Zen", "openai", "https://opencode.ai/zen/v1", "OPENCODE_API_KEY",
                                "opencode.ai/auth", {});
        p.keyless = true;
        v.push_back(p);
    }
    v.push_back(preset("groq", "Groq", "openai", "https://api.groq.com/openai/v1", "GROQ_API_KEY", "console.groq.com/keys",
                       {mk("llama-3.3-70b-versatile", "Llama 3.3 70B", 131072, 32768)}));
    v.push_back(preset("mistral", "Mistral", "openai", "https://api.mistral.ai/v1", "MISTRAL_API_KEY",
                       "console.mistral.ai/api-keys",
                       {mk("mistral-large-latest", "Mistral Large", 128000, 8192), mk("codestral-latest", "Codestral", 256000, 8192)}));
    v.push_back(preset("xai", "xAI", "openai", "https://api.x.ai/v1", "XAI_API_KEY", "console.x.ai",
                       {mk("grok-4", "Grok 4", 256000, 16384, true, true)}));
    v.push_back(preset("together", "Together AI", "openai", "https://api.together.xyz/v1", "TOGETHER_API_KEY",
                       "api.together.ai/settings/api-keys", {}));
    v.push_back(preset("fireworks", "Fireworks", "openai", "https://api.fireworks.ai/inference/v1", "FIREWORKS_API_KEY",
                       "fireworks.ai/account/api-keys", {}));
    v.push_back(preset("cerebras", "Cerebras", "openai", "https://api.cerebras.ai/v1", "CEREBRAS_API_KEY",
                       "cloud.cerebras.ai", {}));
    v.push_back(preset("ollama", "Ollama (LAN)", "openai", "http://192.168.1.2:11434/v1", "", "", {}, false));
    v.push_back(preset("lmstudio", "LM Studio (LAN)", "openai", "http://192.168.1.2:1234/v1", "", "", {}, false));
    return v;
}

Json Config::default_config_json() {
    Json j = Json::object();
    j["$schema"] = "https://raw.githubusercontent.com/miiazertyy/OpenCodeNX/main/schema.json";
    j["model"] = "deepseek/deepseek-chat";
    j["theme"] = "opencode";
    j["server"]["enabled"] = true;
    j["server"]["port"] = 4096;
    j["server"]["password"] = "";
    j["permission"] = Json::object();
    return j;
}

void substitute_variables(Json& j, const std::string& config_dir) {
    if (j.is_string()) {
        std::string s = j.str();
        if (s.find('{') == std::string::npos) return;
        std::string out;
        size_t i = 0;
        while (i < s.size()) {
            size_t open = s.find('{', i);
            if (open == std::string::npos) { out += s.substr(i); break; }
            out += s.substr(i, open - i);
            size_t close = s.find('}', open);
            if (close == std::string::npos) { out += s.substr(open); break; }
            std::string inner = s.substr(open + 1, close - open - 1);
            if (starts_with(inner, "env:")) {
                const char* v = getenv(inner.substr(4).c_str());
                out += v ? v : "";
            } else if (starts_with(inner, "file:")) {
                std::string path = vfs::normalize(config_dir, inner.substr(5));
                std::string content;
                if (vfs::read_file(path, content, 1 << 20)) out += trim(content);
            } else {
                out += s.substr(open, close - open + 1);
            }
            i = close + 1;
        }
        j = Json(out);
    } else if (j.is_array()) {
        for (auto& e : j.elements()) substitute_variables(e, config_dir);
    } else if (j.is_object()) {
        for (auto& m : j.items()) substitute_variables(m.second, config_dir);
    }
}

ProviderInfo* Config::provider(const std::string& id) {
    for (auto& p : providers)
        if (p.id == id) return &p;
    return nullptr;
}

const ProviderInfo* Config::provider(const std::string& id) const {
    for (const auto& p : providers)
        if (p.id == id) return &p;
    return nullptr;
}

bool Config::resolve_model(const std::string& ref, const ProviderInfo*& p, ModelInfo& m) const {
    size_t slash = ref.find('/');
    if (slash == std::string::npos) return false;
    std::string pid = ref.substr(0, slash), mid = ref.substr(slash + 1);
    // OpenCode's "provider/model#variant": the variant is the caller's business.
    size_t hash = mid.find('#');
    if (hash != std::string::npos) mid.resize(hash);
    p = provider(pid);
    if (!p || mid.empty()) return false;
    const ModelInfo* known = p->model(mid);
    if (known) m = *known;
    else {
        m = ModelInfo();
        m.id = mid;
        m.name = mid;
    }
    return true;
}

std::string Config::effective_model() const {
    auto usable = [&](const std::string& ref) {
        const ProviderInfo* p;
        ModelInfo m;
        return !ref.empty() && resolve_model(ref, p, m) && p->usable(m);
    };
    if (usable(model)) return model;
    for (const auto& r : recent_models)
        if (usable(r)) return r;
    for (const auto& p : providers) {
        if (!p.has_key() || !p.needs_key || !p.supported()) continue;
        if (!p.models.empty()) return p.id + "/" + p.models[0].id;
    }
    // No key anywhere: a free OpenCode Zen model, as OpenCode does.
    for (const auto& p : providers) {
        if (!p.keyless || !p.supported()) continue;
        for (const auto& m : p.models)
            if (m.free && m.api != "none" && !m.deprecated()) return p.id + "/" + m.id;
    }
    return model;
}

std::string Config::effective_small_model() const {
    const ProviderInfo* p;
    ModelInfo m;
    if (!small_model.empty() && resolve_model(small_model, p, m) && p->usable(m)) return small_model;
    return effective_model();
}

void Config::apply(const Json& j) {
    if (j["model"].is_string()) model = j["model"].str();
    if (j["small_model"].is_string()) small_model = j["small_model"].str();
    if (j["default_agent"].is_string()) default_agent = j["default_agent"].str();
    if (j["theme"].is_string()) theme = j["theme"].str();
    tls_verify = j["tls_verify"].boolean(tls_verify);
    if (j["autoupdate"].is_bool()) autoupdate = j["autoupdate"].boolean();
    if (j["update"].is_string()) autoupdate = j["update"].str() != "disable";
    models_refresh = j["models_refresh"].boolean(models_refresh);
    if (getenv("OPENCODE_DISABLE_MODELS_FETCH")) models_refresh = false;
    snapshots = j["snapshots"].boolean(snapshots);
    const Json& comp = j["compaction"];
    auto_compact = comp["auto"].boolean(auto_compact);
    if (comp["buffer"].is_string()) {
        double share = strtod(comp["buffer"].str().c_str(), nullptr);
        if (ends_with(trim(comp["buffer"].str()), "%") && share >= 1 && share < 100) compaction_buffer_share = share;
        else errors.push_back("compaction.buffer: \"" + comp["buffer"].str() + "\" isn't a share such as \"20%\"");
    } else {
        compaction_buffer = comp["buffer"].integer(compaction_buffer);
    }
    automations = j["automations"].boolean(automations);
    compaction_keep_tokens = comp["keep"]["tokens"].integer(compaction_keep_tokens);
    const Json& srv = j["server"];
    server_enabled = srv["enabled"].boolean(server_enabled);
    server_port = (int)srv["port"].integer(server_port);
    if (srv["password"].is_string()) server_password = srv["password"].str();
    const Json& to = j["tool_output"];
    tool_max_lines = to["max_lines"].integer(tool_max_lines);
    tool_max_bytes = to["max_bytes"].integer(tool_max_bytes);
    max_steps = (int)j["max_steps"].integer(max_steps);
    if (j["instructions"].is_array()) {
        instructions.clear();
        for (auto& s : j["instructions"].elements())
            if (s.is_string()) instructions.push_back(s.str());
    }
    if (j["skills"].is_array()) {
        skill_paths.clear();
        for (auto& s : j["skills"].elements())
            if (s.is_string()) skill_paths.push_back(s.str());
    }
    if (j["tools"].is_object()) tools_enabled = j["tools"];
}

static ModelInfo model_from_catalog(const catalog::Model& c) {
    ModelInfo m;
    m.id = c.id;
    m.name = c.name.empty() ? c.id : c.name;
    if (c.context > 0) m.context = c.context;
    if (c.output > 0) m.output = c.output;
    m.cost_input = c.cost_input;
    m.cost_output = c.cost_output;
    m.cost_cache_read = c.cost_cache_read;
    m.cost_cache_write = c.cost_cache_write;
    m.tools = c.tools;
    m.images = c.images;
    m.reasoning = c.reasoning;
    m.reasoning_options = c.reasoning_options;
    m.api = c.api;
    m.base_url = c.base_url;
    m.status = c.status;
    m.free = c.free;
    return m;
}

void Config::merge_catalog() {
    if (!catalog) return;
    // The presets keep their ids (saved keys use them) where models.dev's differ.
    auto preset_id = [](const std::string& id) -> std::string {
        if (id == "togetherai") return "together";
        if (id == "fireworks-ai") return "fireworks";
        return id;
    };
    for (const auto& cp : catalog->providers) {
        // Deprecated models stay known (sessions that used them keep their
        // limits and prices); the pickers hide them.
        std::vector<ModelInfo> models;
        models.reserve(cp.models.size());
        for (const auto& cm : cp.models) models.push_back(model_from_catalog(cm));
        if (ProviderInfo* p = provider(preset_id(cp.id))) {
            if (!models.empty()) {
                // A preset model the catalog no longer lists still works with
                // the API (deepseek-chat): keep it after the catalog's.
                for (auto& pm : p->models) {
                    bool known = false;
                    for (const auto& m : models)
                        if (m.id == pm.id) known = true;
                    if (!known) models.push_back(std::move(pm));
                }
                p->models = std::move(models);
            }
            if (p->npm.empty()) p->npm = cp.npm;
            if (p->doc.empty()) p->doc = cp.doc;
            // The catalog knows the current endpoint, except for servers on
            // your own network, whose address is yours.
            bool lan = p->id == "ollama" || p->id == "lmstudio";
            if (!lan && cp.supported() && !cp.base_url.empty()) {
                p->base_url = cp.base_url;
                p->api = cp.api;
            }
            continue;
        }
        ProviderInfo np;
        np.id = cp.id;
        np.name = cp.name;
        np.api = cp.api;
        np.base_url = cp.base_url;
        np.env = cp.env;
        np.npm = cp.npm;
        np.doc = cp.doc;
        np.needs_key = !cp.env.empty();
        np.builtin = true;
        np.models = std::move(models);
        providers.push_back(std::move(np));
    }
}

void Config::set_catalog(std::shared_ptr<const catalog::Data> c) {
    catalog = std::move(c);
    build_providers();
}

void Config::load_providers() {
    providers = presets();
    merge_catalog();
    const Json& pj = raw["provider"].is_object() ? raw["provider"] : raw["providers"];
    for (const auto& m : pj.items()) {
        const Json& c = m.second;
        ProviderInfo* p = provider(m.first);
        if (!p) {
            ProviderInfo np;
            np.id = m.first;
            np.name = m.first;
            np.api = "openai";
            np.needs_key = false;
            providers.push_back(np);
            p = &providers.back();
        }
        if (c["name"].is_string()) p->name = c["name"].str();
        if (c["api"].is_string()) p->api = c["api"].str();
        // OpenCode's "npm" field names the SDK package; map the common ones.
        std::string npm = c["npm"].str(c["package"].str());
        if (contains(npm, "anthropic")) p->api = "anthropic";
        else if (!npm.empty()) p->api = "openai";
        const Json& opt = c["options"].is_object() ? c["options"] : c["settings"];
        if (opt["baseURL"].is_string()) p->base_url = opt["baseURL"].str();
        if (opt["apiKey"].is_string() && !opt["apiKey"].str().empty()) {
            p->api_key = opt["apiKey"].str();
            p->needs_key = true;
        }
        if (c["env"].is_string()) p->env = c["env"].str();
        if (c["env"].is_array() && !c["env"].empty()) p->env = c["env"][0].str();
        if (c["send_reasoning"].is_bool()) p->send_reasoning = c["send_reasoning"].boolean();
        if (c["needs_key"].is_bool()) p->needs_key = c["needs_key"].boolean();
        if (c["claude_login"].is_bool()) p->claude_login = c["claude_login"].boolean();
        for (const auto& h : c["headers"].items()) p->headers.emplace_back(h.first, h.second.str());
        for (const auto& h : opt["headers"].items()) p->headers.emplace_back(h.first, h.second.str());
        p->options = opt;
        for (const auto& mm : c["models"].items()) {
            const Json& mc = mm.second;
            ModelInfo* mi = nullptr;
            for (auto& x : p->models)
                if (x.id == mm.first) mi = &x;
            if (!mi) {
                ModelInfo n;
                n.id = mm.first;
                n.name = mm.first;
                n.custom = true;
                p->models.push_back(n);
                mi = &p->models.back();
            }
            if (mc["id"].is_string()) mi->id = mc["id"].str();
            if (mc["modelID"].is_string()) mi->id = mc["modelID"].str();
            if (mc["name"].is_string()) mi->name = mc["name"].str();
            mi->context = mc["limit"]["context"].integer(mi->context);
            mi->output = mc["limit"]["output"].integer(mi->output);
            mi->cost_input = mc["cost"]["input"].number(mi->cost_input);
            mi->cost_output = mc["cost"]["output"].number(mi->cost_output);
            mi->cost_cache_read = mc["cost"]["cache_read"].number(mi->cost_cache_read);
            mi->cost_cache_write = mc["cost"]["cache_write"].number(mi->cost_cache_write);
            mi->tools = mc["tool_call"].boolean(mc["capabilities"]["tools"].boolean(mi->tools));
            mi->images = mc["attachment"].boolean(mc["capabilities"]["images"].boolean(mi->images));
            mi->reasoning = mc["reasoning"].boolean(mi->reasoning);
            mi->temperature = mc["temperature"].number(mi->temperature);
            if (mc["reasoning_effort"].is_string()) mi->reasoning_effort = mc["reasoning_effort"].str();
            if (mc["options"].is_object()) mi->options = mc["options"];
            if (mc["variants"].is_object()) mi->variants = mc["variants"];
        }
    }
}

static bool load_json_file(const std::string& path, Json& out, std::vector<std::string>& errors) {
    if (!vfs::is_file(path)) return false;
    std::string text, err;
    if (!vfs::read_file(path, text, 4 << 20, &err)) {
        errors.push_back(path + ": " + err);
        return false;
    }
    if (!Json::parse(text, out, &err, true)) {
        errors.push_back(path + ": " + err);
        return false;
    }
    return true;
}

std::vector<std::pair<std::string, std::string>> Config::config_files(const std::string& dir, const std::string& project_dir) {
    std::vector<std::pair<std::string, std::string>> files;   // path, its folder
    for (const char* name : {"opencode.jsonc", "opencode.json", "opencodenx.jsonc", "opencodenx.json"})
        files.emplace_back(dir + "/" + name, dir);
    // Project configs from the SD root down to the working directory.
    std::vector<std::string> chain;
    std::string cur = project_dir.empty() ? "/" : project_dir;
    for (;;) {
        chain.insert(chain.begin(), cur);
        if (cur == "/") break;
        cur = vfs::dirname(cur);
    }
    for (const auto& d : chain) {
        if (d == dir) continue;
        // A project made for OpenCode keeps its settings in these.
        for (const char* name : {"opencode.jsonc", "opencode.json"}) files.emplace_back(vfs::join(d, name), d);
        for (const char* name : {"opencode.jsonc", "opencode.json"})
            files.emplace_back(vfs::join(d, std::string(".opencode/") + name), vfs::join(d, ".opencode"));
        files.emplace_back(vfs::join(d, "opencodenx.json"), d);
        files.emplace_back(vfs::join(d, ".opencodenx/opencodenx.json"), vfs::join(d, ".opencodenx"));
    }
    if (const char* env = getenv("OPENCODENX_CONFIG")) {
        std::string p = vfs::normalize("/", env);
        files.emplace_back(p, vfs::dirname(p));
    }
    return files;
}

// OpenCode 2 renamed much of its config; it still reads the old names, and
// those are the ones the rest of this program knows.
void Config::old_names(Json& j) {
    if (!j.is_object()) return;
    const Json& in = j;   // reading through it adds no keys
    auto move = [](Json& at, const char* from, const char* to) {
        if (!at.is_object() || !at.has(from)) return;
        Json v = at[from];
        at.erase(from);
        const Json& c = at;
        if (v.is_object() && c[to].is_object()) {
            Json both = c[to];
            both.merge(v);
            v = both;
        }
        at[to] = v;
    };
    move(j, "reference", "references");
    if (in["commands"].is_object()) {
        for (const auto& kv : in["commands"].items()) move(j["commands"][kv.first], "subagent", "subtask");
        move(j, "commands", "command");
    }
    if (in["agents"].is_object()) {
        for (const auto& kv : in["agents"].items()) {
            move(j["agents"][kv.first], "system", "prompt");
            move(j["agents"][kv.first], "disabled", "disable");
        }
        move(j, "agents", "agent");
    }
    if (in["providers"].is_object()) {
        for (const auto& kv : in["providers"].items()) {
            Json& p = j["providers"][kv.first];
            const Json& cp = p;
            if (!p.is_object()) continue;
            move(p, "package", "npm");
            move(p, "settings", "options");
            for (const auto& mv : cp["models"].items()) {
                Json& m = p["models"][mv.first];
                const Json& cm = m;
                if (!m.is_object()) continue;
                move(m, "settings", "options");
                move(m, "body", "options");
                if (cm["variants"].is_array()) {
                    Json by = Json::object();
                    for (const auto& v : cm["variants"].elements()) {
                        Json o = v["settings"].is_object() ? v["settings"] : Json::object();
                        if (v["body"].is_object()) o.merge(v["body"]);
                        if (!v["id"].str().empty()) by[v["id"].str()] = o;
                    }
                    m["variants"] = by;
                }
                if (cm["cost"].is_array()) m["cost"] = Json(cm["cost"][0]);
                if (cm["cost"]["cache"].is_object()) {
                    const Json c = cm["cost"]["cache"];
                    if (c.has("read")) m["cost"]["cache_read"] = c["read"];
                    if (c.has("write")) m["cost"]["cache_write"] = c["write"];
                }
                const Json caps = cm["capabilities"];
                if (caps["tools"].is_bool()) m["tool_call"] = caps["tools"];
                if (caps["reasoning"].is_object()) m["reasoning"] = caps["reasoning"]["supported"];
                if (caps["input"].is_array()) {
                    bool images = false;
                    for (const auto& i : caps["input"].elements()) images |= i.str() == "image" || starts_with(i.str(), "image/");
                    m["attachment"] = images;
                }
            }
        }
        move(j, "providers", "provider");
    }
    // {"mcp": {"servers": {...}, "timeout": {...}}}, unless "servers" is a server.
    if (const Json& sv = in["mcp"]["servers"]; sv.is_object() && !sv.has("command") && !sv.has("url")) {
        const Json servers = sv, timeout = in["mcp"]["timeout"];
        Json mcp = in["mcp"];
        mcp.erase("servers");
        if (!timeout.has("command") && !timeout.has("url")) mcp.erase("timeout");
        for (const auto& kv : servers.items()) {
            Json s = kv.second;
            if (!s.is_object()) continue;
            if (s.has("disabled")) s["enabled"] = !s["disabled"].boolean();
            s.erase("disabled");
            const Json t = s.has("timeout") ? s["timeout"] : timeout;
            s.erase("timeout");
            int64_t ms = t.is_object() ? t["execution"].integer() : t.integer();
            if (ms > 0) s["timeout"] = (double)ms;
            mcp[kv.first] = s;
        }
        j["mcp"] = mcp;
    }
    if (in["plugins"].is_array()) {
        Json all = in["plugin"].is_array() ? in["plugin"] : Json::array();
        for (const auto& p : in["plugins"].elements()) {
            if (!p.is_object()) { all.push_back(p); continue; }
            Json one = Json::array();
            one.push_back(p["package"]);
            if (p["options"].is_object()) one.push_back(p["options"]);
            all.push_back(one);
        }
        j["plugin"] = all;
        j.erase("plugins");
    }
    if (in["model"].is_object()) {
        std::string m = in["model"]["providerID"].str() + "/" + in["model"]["model"].str(in["model"]["modelID"].str());
        j["model"] = m;
    }
}

bool Config::read_config_file(const std::string& path, Json& out) {
    std::vector<std::string> ignored;
    return load_json_file(path, out, ignored) && out.is_object();
}

Json Config::load_mcp(const std::string& dir, const std::string& project_dir, std::map<std::string, std::string>* origins) {
    Json mcp = Json::object();
    for (const auto& f : config_files(dir, project_dir)) {
        Json j;
        if (!read_config_file(f.first, j)) continue;
        old_names(j);
        if (!j["mcp"].is_object()) continue;
        Json m = j["mcp"];
        substitute_variables(m, f.second);
        for (const auto& kv : m.items())
            if (origins) (*origins)[kv.first] = f.first;
        mcp.merge(m);
    }
    return mcp;
}

bool Config::load(const std::string& dir, const std::string& project_dir) {
    data_dir = dir;
    errors.clear();
    raw = Json::object();
    permissions.clear();
    references.clear();

    auto files = config_files(dir, project_dir);

    for (const auto& f : files) {
        Json j;
        if (!load_json_file(f.first, j, errors)) continue;
        old_names(j);
        if (!j.is_object()) { errors.push_back(f.first + ": not a JSON object"); continue; }
        substitute_variables(j, f.second);
        if (j.has("permission")) parse_rules(j["permission"], permissions);
        if (j.has("permissions")) parse_rules(j["permissions"], permissions);
        // Their folders are named from the file they are in.
        for (const auto& kv : ((const Json&)j)["references"].items()) {
            const Json& v = kv.second;
            Reference r;
            r.name = kv.first;
            if (r.name.empty() || r.name.find_first_of("/ \t\n`,") != std::string::npos) continue;
            r.description = v["description"].str();
            r.hidden = v["hidden"].boolean();
            r.branch = v["branch"].str();
            std::string at = v.is_string() ? v.str() : v["path"].str();
            if (v.is_string() && !starts_with(at, ".") && !starts_with(at, "~") && !starts_with(at, "/") && !starts_with(at, "sdmc:/")) r.repository = at;
            else if (!v.is_string() && at.empty()) r.repository = v["repository"].str();
            else r.path = vfs::normalize(f.second, at == "~" || starts_with(at, "~/") ? vfs::home() + at.substr(1) : at);
            references.erase(std::remove_if(references.begin(), references.end(), [&](const Reference& x) { return x.name == r.name; }), references.end());
            if (!r.path.empty() || !r.repository.empty()) references.push_back(r);
        }
        raw.merge(j);
    }
    apply(raw);
    if (!catalog) {
        auto c = std::make_shared<catalog::Data>();
        if (catalog::load(*c)) catalog = std::move(c);
    }
    build_providers();

    // UI state.
    Json st;
    if (load_json_file(state_path(), st, errors)) {
        if (st["model"].is_string() && !raw.has("model_locked")) {
            // A model picked in the UI wins over the config default.
            std::string m = st["model"].str();
            if (!m.empty()) model = m;
        }
        if (st["theme"].is_string()) theme = st["theme"].str();
        auto_approve = st["auto_approve"].boolean(auto_approve);
        expert_mode = st["expert_mode"].boolean(expert_mode);
        perf_overlay = st["perf_overlay"].boolean(perf_overlay);
        sidebar = st["sidebar"].boolean(sidebar);
        clock = st["clock"].str(clock);
        if (clock != "analog" && clock != "open" && clock != "full") clock = "digital";
        server_pairing = st["server_pairing"].boolean(server_pairing);
        chat_when_closed = st["chat_when_closed"].boolean(chat_when_closed);
        show_thinking = st["show_thinking"].boolean(show_thinking);
        show_details = st["show_details"].boolean(show_details);
        followup = st["followup"].str(followup) == "steer" ? "steer" : "queue";
        language = utf8_truncate(st["language"].str(language), 40);
        menu_language = utf8_truncate(st["menu_language"].str(menu_language), 8);
        font_scale = st["font_scale"].number(font_scale);
        keyboard = st["keyboard"].str(keyboard) == "nintendo" ? "nintendo" : "builtin";
        if (st["kb_layouts"].is_array()) {
            kb_layouts.clear();
            for (auto& l : st["kb_layouts"].elements())
                if (l.is_string() && !l.str().empty() && kb_layouts.size() < 16) kb_layouts.push_back(l.str());
        }
        std::string place = st["kb_place"].str(kb_place);
        if (place == "docked" || place == "floating" || place == "split" || place == "left" || place == "right") kb_place = place;
        kb_scale = std::clamp(st["kb_scale"].number(kb_scale), 0.8, 1.25);
        kb_opacity = std::clamp(st["kb_opacity"].number(kb_opacity), 0.6, 1.0);
        kb_code_row = st["kb_code_row"].boolean(kb_code_row);
        kb_suggest = st["kb_suggest"].boolean(kb_suggest);
        kb_dual = st["kb_dual"].boolean(kb_dual);
        kb_rumble = st["kb_rumble"].boolean(kb_rumble);
        renderer = st["renderer"].str(renderer) == "cpu" ? "cpu" : "gpu";
        const Json& ftp = st["ftp"];
        ftp_enabled = ftp["enabled"].boolean(ftp_enabled);
        int fp = (int)ftp["port"].integer(ftp_port);
        if (fp > 0 && fp < 65536) ftp_port = fp;
        ftp_user = ftp["user"].str(ftp_user);
        ftp_password = ftp["password"].str(ftp_password);
        mtp_enabled = st["mtp"].boolean(mtp_enabled);
        kb_float_x = (int)st["kb_float_x"].number(kb_float_x);
        kb_float_y = (int)st["kb_float_y"].number(kb_float_y);
        workspace = st["workspace"].str(workspace);
        if (st["recent_folders"].is_array()) {
            recent_folders.clear();
            for (auto& f : st["recent_folders"].elements())
                if (f.is_string() && !f.str().empty() && recent_folders.size() < 10) recent_folders.push_back(f.str());
        }
        for (auto* l : {&favorite_models, &pinned_sessions}) {
            l->clear();
            for (auto& r : st[l == &favorite_models ? "favorite_models" : "pinned_sessions"].elements())
                if (r.is_string() && l->size() < 200) l->push_back(r.str());
        }
        recent_models.clear();
        for (auto& r : st["recent_models"].elements())
            if (r.is_string()) recent_models.push_back(r.str());
        model_variants.clear();
        for (const auto& v : st["model_variants"].items())
            if (v.second.is_string() && !v.second.str().empty() && model_variants.size() < 200) model_variants[v.first] = v.second.str();
    }
    return errors.empty();
}

void Config::build_providers() {
    std::vector<std::string> ignored;
    Json st;
    bool have_state = load_json_file(state_path(), st, ignored);
    if (have_state) show_deprecated = st["show_deprecated"].boolean(show_deprecated);
    load_providers();   // presets, the catalog, then the config's "provider"

    // API keys: auth.json, then environment variables.
    Json auth;
    std::vector<std::string> auth_errors;
    bool have_auth = load_json_file(auth_path(), auth, auth_errors);
    for (const auto& e : auth_errors)
        if (std::find(errors.begin(), errors.end(), e) == errors.end()) errors.push_back(e);
    if (have_auth) {
        for (const auto& m : auth.items()) {
            ProviderInfo* p = provider(m.first);
            if (!p) continue;
            if (m.second.is_object() && m.second["type"].str() == "oauth") {
                p->oauth_access = m.second["access"].str();
                p->oauth_refresh = m.second["refresh"].str();
                p->oauth_expires = m.second["expires"].integer();
                if (p->has_oauth()) p->needs_key = true;
            } else {
                std::string key = m.second.is_string() ? m.second.str() : m.second["key"].str();
                if (!key.empty()) { p->api_key = key; p->needs_key = true; }
            }
            if (m.second["baseURL"].is_string()) p->base_url = m.second["baseURL"].str();
        }
    }
    for (auto& p : providers) {
        if (!p.api_key.empty() || p.env.empty()) continue;
        if (const char* v = getenv(p.env.c_str())) p.api_key = v;
    }

    if (!have_state) return;
    for (const auto& pb : st["provider_base_urls"].items()) {
        ProviderInfo* p = provider(pb.first);
        if (p && pb.second.is_string()) p->base_url = pb.second.str();
    }
    for (const auto& pm : st["provider_models"].items()) {
        ProviderInfo* p = provider(pm.first);
        if (!p) continue;
        for (auto& id : pm.second.elements()) {
            if (!id.is_string() || p->model(id.str())) continue;
            ModelInfo mi;
            mi.id = id.str();
            mi.name = id.str();
            mi.custom = true;
            p->models.push_back(mi);
        }
    }
}

bool Config::set_api_key(const std::string& provider_id, const std::string& key, std::string* err) {
    Json auth = Json::object();
    std::vector<std::string> ignored;
    load_json_file(auth_path(), auth, ignored);
    if (!auth.is_object()) auth = Json::object();
    auth[provider_id]["type"] = "api";
    auth[provider_id]["key"] = key;
    if (!vfs::write_file_atomic(auth_path(), auth.dump(2) + "\n", err)) return false;
    if (ProviderInfo* p = provider(provider_id)) { p->api_key = key; p->needs_key = true; }
    return true;
}

bool Config::set_oauth(const std::string& provider_id, const std::string& access, const std::string& refresh,
                       int64_t expires_at, std::string* err) {
    Json auth = Json::object();
    std::vector<std::string> ignored;
    load_json_file(auth_path(), auth, ignored);
    if (!auth.is_object()) auth = Json::object();
    auth[provider_id]["type"] = "oauth";
    auth[provider_id]["access"] = access;
    auth[provider_id]["refresh"] = refresh;
    auth[provider_id]["expires"] = expires_at;
    if (!vfs::write_file_atomic(auth_path(), auth.dump(2) + "\n", err)) return false;
    if (ProviderInfo* p = provider(provider_id)) {
        p->oauth_access = access;
        p->oauth_refresh = refresh;
        p->oauth_expires = expires_at;
        p->needs_key = true;
    }
    return true;
}

bool Config::remove_api_key(const std::string& provider_id) {
    Json auth;
    std::vector<std::string> ignored;
    if (!load_json_file(auth_path(), auth, ignored)) return false;
    auth.erase(provider_id);
    if (ProviderInfo* p = provider(provider_id)) {
        p->api_key.clear();
        p->oauth_access.clear();
        p->oauth_refresh.clear();
        p->oauth_expires = 0;
    }
    return vfs::write_file_atomic(auth_path(), auth.dump(2) + "\n");
}

bool Config::toggle(std::vector<std::string>& list, const std::string& id) {
    auto it = std::find(list.begin(), list.end(), id);
    if (it == list.end()) { list.push_back(id); return true; }
    list.erase(it);
    return false;
}

void Config::remember_model(const std::string& ref) {
    model = ref;
    std::vector<std::string> r = {ref};
    for (auto& x : recent_models)
        if (x != ref && r.size() < 10) r.push_back(x);
    recent_models = r;
}

bool Config::save_state(std::string* err) const {
    Json st = Json::object();
    std::vector<std::string> ignored;
    load_json_file(state_path(), st, ignored);
    if (!st.is_object()) st = Json::object();
    st["model"] = model;
    st["theme"] = theme;
    st["auto_approve"] = auto_approve;
    st["expert_mode"] = expert_mode;
    st["perf_overlay"] = perf_overlay;
    st["sidebar"] = sidebar;
    st["clock"] = clock;
    st["server_pairing"] = server_pairing;
    st["chat_when_closed"] = chat_when_closed;
    st["show_thinking"] = show_thinking;
    st["show_details"] = show_details;
    st["followup"] = followup;
    st["language"] = language;
    st["menu_language"] = menu_language;
    st["font_scale"] = font_scale;
    st["show_deprecated"] = show_deprecated;
    st["keyboard"] = keyboard;
    Json kl = Json::array();
    for (auto& l : kb_layouts) kl.push_back(l);
    st["kb_layouts"] = kl;
    st["kb_place"] = kb_place;
    st["kb_scale"] = kb_scale;
    st["kb_opacity"] = kb_opacity;
    st["kb_code_row"] = kb_code_row;
    st["kb_suggest"] = kb_suggest;
    st["kb_dual"] = kb_dual;
    st["kb_rumble"] = kb_rumble;
    st["renderer"] = renderer;
    Json ftp = Json::object();
    ftp["enabled"] = ftp_enabled;
    ftp["port"] = ftp_port;
    ftp["user"] = ftp_user;
    ftp["password"] = ftp_password;
    st["ftp"] = ftp;
    st["mtp"] = mtp_enabled;
    st["kb_float_x"] = kb_float_x;
    st["kb_float_y"] = kb_float_y;
    st["workspace"] = workspace;
    Json rf = Json::array();
    for (auto& f : recent_folders) rf.push_back(f);
    st["recent_folders"] = rf;
    Json rm = Json::array();
    for (auto& r : recent_models) rm.push_back(r);
    st["recent_models"] = rm;
    for (const auto* l : {&favorite_models, &pinned_sessions}) {
        Json a = Json::array();
        for (const auto& r : *l) a.push_back(r);
        st[l == &favorite_models ? "favorite_models" : "pinned_sessions"] = a;
    }
    Json mv = Json::object();
    for (const auto& v : model_variants) mv[v.first] = v.second;
    st["model_variants"] = mv;
    Json pm = Json::object();
    // Only models added by hand: the rest come from the presets and the catalog.
    for (const auto& p : providers) {
        Json ids = Json::array();
        for (const auto& m : p.models)
            if (m.custom) ids.push_back(m.id);
        if (!ids.empty()) pm[p.id] = ids;
    }
    st["provider_models"] = pm;
    Json pb = Json::object();
    for (const auto& p : providers)
        if (p.id == "ollama" || p.id == "lmstudio") pb[p.id] = p.base_url;
    st["provider_base_urls"] = pb;
    return vfs::write_file_atomic(state_path(), st.dump(2) + "\n", err);
}

bool Config::save_config_value(const std::string& key, const Json& value, std::string* err) {
    Json j = Json::object();
    std::vector<std::string> ignored;
    load_json_file(config_path(), j, ignored);
    if (!j.is_object()) j = Json::object();
    Json* cur = &j;
    auto parts = split(key, '.', false);
    for (size_t i = 0; i + 1 < parts.size(); i++) cur = &(*cur)[parts[i]];
    (*cur)[parts.back()] = value;
    if (!vfs::write_file_atomic(config_path(), j.dump(2) + "\n", err)) return false;
    return true;
}

bool Config::remove_config_value(const std::string& key, std::string* err) {
    Json j;
    if (!read_config_file(config_path(), j)) return false;
    Json* cur = &j;
    auto parts = split(key, '.', false);
    for (size_t i = 0; i + 1 < parts.size(); i++) {
        cur = cur->find(parts[i]);
        if (!cur || !cur->is_object()) return false;
    }
    if (!cur->find(parts.back())) return false;
    cur->erase(parts.back());
    return vfs::write_file_atomic(config_path(), j.dump(2) + "\n", err);
}

}  // namespace oc
