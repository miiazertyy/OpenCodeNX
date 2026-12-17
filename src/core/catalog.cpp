// catalog.cpp — see catalog.hpp.
#include "catalog.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "http.hpp"
#include "json.hpp"
#include "util.hpp"
#include "vfs.hpp"
#include "zip.hpp"

namespace oc::catalog {

const Provider* Data::provider(const std::string& id) const {
    for (const auto& p : providers)
        if (p.id == id) return &p;
    return nullptr;
}

size_t Data::model_count() const {
    size_t n = 0;
    for (const auto& p : providers) n += p.models.size();
    return n;
}

std::string api_for_npm(const std::string& npm, std::string& base) {
    struct Known {
        const char* npm;
        const char* api;
        const char* base;   // used when the catalog gives none
    };
    static const Known known[] = {
        {"@ai-sdk/openai-compatible", "openai", ""},
        {"@ai-sdk/openai", "openai", "https://api.openai.com/v1"},
        {"@ai-sdk/anthropic", "anthropic", "https://api.anthropic.com"},
        {"@openrouter/ai-sdk-provider", "openai", "https://openrouter.ai/api/v1"},
        {"@ai-sdk/xai", "openai", "https://api.x.ai/v1"},
        {"@ai-sdk/groq", "openai", "https://api.groq.com/openai/v1"},
        {"@ai-sdk/cerebras", "openai", "https://api.cerebras.ai/v1"},
        {"@ai-sdk/mistral", "openai", "https://api.mistral.ai/v1"},
        {"@ai-sdk/deepinfra", "openai", "https://api.deepinfra.com/v1/openai"},
        {"@ai-sdk/perplexity", "openai", "https://api.perplexity.ai"},
        {"@ai-sdk/togetherai", "openai", "https://api.together.xyz/v1"},
        {"@ai-sdk/fireworks", "openai", "https://api.fireworks.ai/inference/v1"},
        {"@ai-sdk/deepseek", "openai", "https://api.deepseek.com"},
        {"@ai-sdk/cohere", "openai", "https://api.cohere.ai/compatibility/v1"},
        {"@ai-sdk/gateway", "openai", "https://ai-gateway.vercel.sh/v1"},
        {"@aihubmix/ai-sdk-provider", "openai", "https://aihubmix.com/v1"},
        {"venice-ai-sdk-provider", "openai", "https://api.venice.ai/api/v1"},
        // Google's own API is not OpenAI's, but Gemini also answers on an
        // OpenAI-compatible endpoint. Only for Google itself (no base given):
        // a gateway's Google path speaks the native protocol.
        {"@ai-sdk/google", "openai", "https://generativelanguage.googleapis.com/v1beta/openai"},
    };
    for (const auto& k : known) {
        if (npm != k.npm) continue;
        if (npm == "@ai-sdk/google" && !base.empty()) return "";
        if (base.empty()) base = k.base;
        return base.empty() ? "" : k.api;
    }
    return "";   // Bedrock, Azure, Vertex, GitLab, watsonx and other SDKs of their own
}

// ─────────────────────────────── models.dev ───────────────────────────────

static void skip_ws(std::string_view s, size_t& i) {
    while (i < s.size() && (s[i] == ' ' || s[i] == '\n' || s[i] == '\r' || s[i] == '\t')) i++;
}

// Skips one JSON string starting at s[i] == '"'; leaves i after its closing quote.
static bool skip_string(std::string_view s, size_t& i) {
    if (i >= s.size() || s[i] != '"') return false;
    for (i++; i < s.size(); i++) {
        if (s[i] == '\\') { i++; continue; }
        if (s[i] == '"') { i++; return true; }
    }
    return false;
}

// Skips one JSON value; leaves i just after it.
static bool skip_value(std::string_view s, size_t& i) {
    skip_ws(s, i);
    if (i >= s.size()) return false;
    if (s[i] == '"') return skip_string(s, i);
    if (s[i] == '{' || s[i] == '[') {
        int depth = 0;
        while (i < s.size()) {
            char c = s[i];
            if (c == '"') {
                if (!skip_string(s, i)) return false;
                continue;
            }
            if (c == '{' || c == '[') depth++;
            else if (c == '}' || c == ']') {
                if (--depth == 0) { i++; return true; }
            }
            i++;
        }
        return false;
    }
    while (i < s.size() && s[i] != ',' && s[i] != '}' && s[i] != ']') i++;   // number, true, false, null
    return true;
}

static std::string clean(std::string s) {
    for (char& c : s)
        if (c == '\t' || c == '\n' || c == '\r') c = ' ';
    return trim(s);
}

static bool chat_model(const Json& m) {
    const Json& out = m["modalities"]["output"];
    if (!out.is_array() || out.empty()) return true;
    for (const auto& o : out.elements())
        if (o.str() == "text") return true;
    return false;
}

static void add_effort(Reasoning& r, const Json& values) {
    for (const auto& v : values.elements()) {
        std::string e = v.str();
        // "default" is the provider's own default, not something to pick.
        if (e.empty() || e == "default" || std::find(r.efforts.begin(), r.efforts.end(), e) != r.efforts.end()) continue;
        r.efforts.push_back(e);
    }
}

static void add_budget(Reasoning& r, const Json& b) {
    r.budget = true;
    if (b["min"].is_number()) r.budget_min = b["min"].integer();
    if (b["max"].is_number()) r.budget_max = b["max"].integer();
}

// models.dev: [{type: effort, values}, {type: toggle}, {type: budget_tokens, min, max}]
static Reasoning reasoning_from_models_dev(const Json& opts) {
    Reasoning r;
    if (!opts.is_array()) return r;
    r.known = true;
    for (const auto& o : opts.elements()) {
        std::string type = o["type"].str();
        if (type == "effort") add_effort(r, o["values"]);
        else if (type == "toggle") r.toggle = true;
        else if (type == "budget_tokens") add_budget(r, o);
    }
    return r;
}

// Zen: {supported, toggle, effort: [...], budget: {min, max}}
static Reasoning reasoning_from_zen(const Json& j) {
    Reasoning r;
    if (!j.is_object()) return r;
    r.known = true;
    if (!j["supported"].boolean(true)) return r;
    r.toggle = j["toggle"].boolean(false);
    add_effort(r, j["effort"]);
    if (j["budget"].is_object()) add_budget(r, j["budget"]);
    return r;
}

static Model model_from_models_dev(const Json& m, const std::string& id, const Provider& p) {
    Model x;
    x.id = id;
    x.name = clean(m["name"].str(id));
    x.context = m["limit"]["context"].integer();
    x.output = m["limit"]["output"].integer();
    const Json& c = m["cost"];
    if (c.is_object()) {
        x.has_cost = true;
        x.cost_input = c["input"].number();
        x.cost_output = c["output"].number();
        x.cost_cache_read = c["cache_read"].number();
        x.cost_cache_write = c["cache_write"].number();
        x.free = x.cost_input == 0 && x.cost_output == 0;
    }
    x.tools = m["tool_call"].boolean(true);
    x.reasoning = m["reasoning"].boolean(false);
    x.reasoning_options = reasoning_from_models_dev(m["reasoning_options"]);
    x.images = m["attachment"].boolean(false);
    if (!x.images)
        for (const auto& in : m["modalities"]["input"].elements())
            if (in.str() == "image") x.images = true;
    x.status = m["status"].str();
    // A model served on another protocol or path than its provider's.
    const Json& mp = m["provider"];
    std::string npm = mp["npm"].str();
    std::string base = mp["api"].str();
    if (!npm.empty() && npm != p.npm) {
        std::string b = base;
        std::string api = api_for_npm(npm, b);
        // The provider speaks Chat Completions; a model that asks for
        // OpenAI's own SDK wants the Responses API (as OpenCode does).
        if (npm == "@ai-sdk/openai" && !base.empty()) api = "openai-responses";
        x.api = api.empty() ? "none" : api;
        x.base_url = b;
    } else if (!base.empty() && base != p.base_url) {
        x.base_url = base;
    }
    return x;
}

bool parse_models_dev(std::string_view s, Data& out, std::string* err) {
    out.providers.clear();
    size_t i = 0;
    skip_ws(s, i);
    if (i >= s.size() || s[i] != '{') {
        if (err) *err = "models.dev: not a JSON object";
        return false;
    }
    i++;
    for (;;) {
        skip_ws(s, i);
        if (i < s.size() && s[i] == '}') break;
        size_t ks = i;
        if (!skip_string(s, i)) {
            if (err) *err = "models.dev: bad key";
            return false;
        }
        std::string key = std::string(s.substr(ks + 1, i - ks - 2));
        skip_ws(s, i);
        if (i >= s.size() || s[i] != ':') {
            if (err) *err = "models.dev: expected ':'";
            return false;
        }
        i++;
        skip_ws(s, i);
        size_t vs = i;
        if (!skip_value(s, i)) {
            if (err) *err = "models.dev: truncated";
            return false;
        }
        // One provider at a time keeps memory small.
        Json pj;
        if (Json::parse(s.substr(vs, i - vs), pj, nullptr, false) && pj.is_object()) {
            Provider p;
            p.id = pj["id"].str(key);
            p.name = clean(pj["name"].str(p.id));
            p.npm = pj["npm"].str();
            p.base_url = pj["api"].str();
            p.api = api_for_npm(p.npm, p.base_url);
            const Json& env = pj["env"];
            p.env = env.is_array() && !env.empty() ? env[0].str() : env.str();
            p.doc = pj["doc"].str();
            for (const auto& mm : pj["models"].items()) {
                if (!mm.second.is_object() || !chat_model(mm.second)) continue;
                if (mm.second["type"].is_string() && mm.second["type"].str() != "chat") continue;
                p.models.push_back(model_from_models_dev(mm.second, mm.second["id"].str(mm.first), p));
            }
            out.providers.push_back(std::move(p));
        }
        skip_ws(s, i);
        if (i < s.size() && s[i] == ',') { i++; continue; }
        if (i < s.size() && s[i] == '}') break;
        if (err) *err = "models.dev: expected ',' or '}'";
        return false;
    }
    std::sort(out.providers.begin(), out.providers.end(),
              [](const Provider& a, const Provider& b) { return to_lower(a.name) < to_lower(b.name); });
    return !out.providers.empty();
}

// ─────────────────────────────── OpenCode Zen ───────────────────────────────

static double zen_price(const Json& j) {
    if (j.is_number()) return j.number();
    return j["price"].number();
}

bool parse_zen(std::string_view text, std::vector<Model>& out, std::string* err) {
    Json j;
    std::string perr;
    if (!Json::parse(text, j, &perr, false)) {
        if (err) *err = "Zen model list: " + perr;
        return false;
    }
    const Json& data = j["data"].is_array() ? j["data"] : j;
    if (!data.is_array()) {
        if (err) *err = "Zen model list: no data";
        return false;
    }
    out.clear();
    for (const auto& m : data.elements()) {
        if (!m.is_object() || m["id"].str().empty()) continue;
        std::string type = m["type"].str("chat");
        if (type != "chat") continue;
        Model x;
        x.id = m["id"].str();
        x.name = clean(m["name"].str(x.id));
        x.context = m["limit"]["context"].integer();
        x.output = m["limit"]["output"].integer();
        const Json& t = m["cost"]["text"];
        if (t.is_object()) {
            x.has_cost = true;
            x.cost_input = zen_price(t["input"]);
            x.cost_output = zen_price(t["output"]);
            x.cost_cache_read = t["input"]["cache"]["read"].number();
            x.cost_cache_write = t["input"]["cache"]["write"].number();
            x.free = x.cost_input == 0 && x.cost_output == 0;
        }
        const Json& caps = m["capabilities"];
        x.tools = caps["tools"]["supported"].boolean(caps["tools"].boolean(true));
        x.reasoning = caps["reasoning"]["supported"].boolean(caps["reasoning"].boolean(false));
        x.reasoning_options = reasoning_from_zen(caps["reasoning"]);
        for (const auto& in : m["modalities"]["input"].elements())
            if (in.str() == "image") x.images = true;
        x.status = m["status"].str();
        std::string rec = m["recommended_api"].str();
        const Json& api = m["api"];
        if (rec.empty() && api.is_object() && !api.items().empty()) rec = api.items()[0].first;
        x.base_url = api[rec]["base_url"].str();
        if (rec == "chat-completions") x.api = "openai";
        else if (rec == "responses") x.api = "openai-responses";
        else if (rec == "messages") x.api = "anthropic";
        else x.api = "none";   // Google's protocol and others the console doesn't speak yet
        out.push_back(std::move(x));
    }
    return !out.empty();
}

void apply_zen(Data& d, std::vector<Model> zen, int64_t when_ms) {
    if (zen.empty()) return;
    // Free models first, then by name, as OpenCode's picker shows them.
    std::stable_sort(zen.begin(), zen.end(), [](const Model& a, const Model& b) {
        if (a.free != b.free) return a.free;
        return to_lower(a.name) < to_lower(b.name);
    });
    Provider* p = nullptr;
    for (auto& x : d.providers)
        if (x.id == "opencode") p = &x;
    if (!p) {
        Provider np;
        np.id = "opencode";
        np.name = "OpenCode Zen";
        np.npm = "@ai-sdk/openai-compatible";
        np.api = "openai";
        np.base_url = "https://opencode.ai/zen/v1";
        np.env = "OPENCODE_API_KEY";
        np.doc = "https://opencode.ai/docs/zen";
        d.providers.push_back(np);
        p = &d.providers.back();
    }
    // Keep a per-model base URL only when it differs from the provider's.
    for (auto& m : zen)
        if (m.base_url == p->base_url) m.base_url.clear();
    p->models = std::move(zen);
    d.zen_ms = when_ms;
}

// ─────────────────────────────── compact text ───────────────────────────────
//
//   OCCAT 2 <updated_ms> <zen_ms>
//   P id name api npm base_url env doc
//   M id name context output in out cache_read cache_write flags status api base_url reasoning
//
// Fields are tab-separated; flags are letters: t tools, r reasoning,
// i images, f free, c has a price. reasoning is what the model lets you
// change, ";"-separated: "e:low,medium,high", "t" (on/off), "b:MIN:MAX"
// (a budget; either may be empty); "-" when nothing, empty when unknown.
// Version 1 files had no reasoning field.

static std::string encode_reasoning(const Reasoning& r) {
    if (!r.known) return "";
    std::string o;
    auto add = [&](const std::string& part) { o += (o.empty() ? "" : ";") + part; };
    if (!r.efforts.empty()) add("e:" + join(r.efforts, ","));
    if (r.toggle) add("t");
    if (r.budget)
        add("b:" + (r.budget_min >= 0 ? std::to_string(r.budget_min) : std::string()) + ":" +
            (r.budget_max >= 0 ? std::to_string(r.budget_max) : std::string()));
    return o.empty() ? "-" : o;
}

static Reasoning decode_reasoning(std::string_view f) {
    Reasoning r;
    if (f.empty()) return r;
    r.known = true;
    for (const auto& part : split(std::string(f), ';', false)) {
        if (part.rfind("e:", 0) == 0) {
            for (const auto& e : split(part.substr(2), ',', false))
                if (!e.empty()) r.efforts.push_back(e);
        } else if (part == "t") {
            r.toggle = true;
        } else if (part.rfind("b:", 0) == 0) {
            r.budget = true;
            auto mm = split(part.substr(2), ':', true);
            if (mm.size() > 0 && !mm[0].empty()) r.budget_min = std::strtoll(mm[0].c_str(), nullptr, 10);
            if (mm.size() > 1 && !mm[1].empty()) r.budget_max = std::strtoll(mm[1].c_str(), nullptr, 10);
        }
    }
    return r;
}

static std::string num(double v) {
    if (v == (double)(int64_t)v) return std::to_string((int64_t)v);
    char b[32];
    snprintf(b, sizeof b, "%.6g", v);
    return b;
}

std::string encode(const Data& d) {
    std::string o;
    o.reserve(d.model_count() * 90 + d.providers.size() * 120);
    o += "OCCAT\t2\t" + std::to_string(d.updated_ms) + "\t" + std::to_string(d.zen_ms) + "\n";
    for (const auto& p : d.providers) {
        o += "P\t" + p.id + "\t" + p.name + "\t" + p.api + "\t" + p.npm + "\t" + p.base_url + "\t" + p.env + "\t" + p.doc + "\n";
        for (const auto& m : p.models) {
            std::string flags;
            if (m.tools) flags += 't';
            if (m.reasoning) flags += 'r';
            if (m.images) flags += 'i';
            if (m.free) flags += 'f';
            if (m.has_cost) flags += 'c';
            o += "M\t" + m.id + "\t" + (m.name == m.id ? std::string() : m.name) + "\t" + std::to_string(m.context) + "\t" +
                 std::to_string(m.output) + "\t" + num(m.cost_input) + "\t" + num(m.cost_output) + "\t" + num(m.cost_cache_read) +
                 "\t" + num(m.cost_cache_write) + "\t" + flags + "\t" + m.status + "\t" + m.api + "\t" + m.base_url + "\t" +
                 encode_reasoning(m.reasoning_options) + "\n";
        }
    }
    return o;
}

static std::vector<std::string_view> fields(std::string_view line) {
    std::vector<std::string_view> f;
    size_t s = 0;
    for (size_t i = 0; i <= line.size(); i++)
        if (i == line.size() || line[i] == '\t') {
            f.push_back(line.substr(s, i - s));
            s = i + 1;
        }
    return f;
}

static int64_t to_i(std::string_view s) { return std::strtoll(std::string(s).c_str(), nullptr, 10); }
static double to_d(std::string_view s) { return std::strtod(std::string(s).c_str(), nullptr); }

static std::function<bool(const std::string&)> g_keep;
void set_model_filter(std::function<bool(const std::string&)> keep) { g_keep = std::move(keep); }

bool decode(std::string_view text, Data& out, std::string* err) {
    bool keep = true;
    out = Data();
    size_t pos = 0;
    bool header = false;
    while (pos < text.size()) {
        size_t nl = text.find('\n', pos);
        if (nl == std::string_view::npos) nl = text.size();
        std::string_view line = text.substr(pos, nl - pos);
        pos = nl + 1;
        if (line.empty()) continue;
        auto f = fields(line);
        if (!header) {
            if (f.size() < 3 || f[0] != "OCCAT" || (f[1] != "1" && f[1] != "2")) {
                if (err) *err = "not a model catalog";
                return false;
            }
            out.updated_ms = to_i(f[2]);
            if (f.size() > 3) out.zen_ms = to_i(f[3]);
            header = true;
            continue;
        }
        if (f[0] == "P" && f.size() >= 8) {
            Provider p;
            p.id = std::string(f[1]);
            p.name = std::string(f[2]);
            p.api = std::string(f[3]);
            p.npm = std::string(f[4]);
            p.base_url = std::string(f[5]);
            p.env = std::string(f[6]);
            p.doc = std::string(f[7]);
            keep = !g_keep || g_keep(p.id);
            out.providers.push_back(std::move(p));
        } else if (f[0] == "M" && f.size() >= 13 && !out.providers.empty() && keep) {
            Model m;
            m.id = std::string(f[1]);
            m.name = f[2].empty() ? m.id : std::string(f[2]);
            m.context = to_i(f[3]);
            m.output = to_i(f[4]);
            m.cost_input = to_d(f[5]);
            m.cost_output = to_d(f[6]);
            m.cost_cache_read = to_d(f[7]);
            m.cost_cache_write = to_d(f[8]);
            std::string_view fl = f[9];
            m.tools = fl.find('t') != std::string_view::npos;
            m.reasoning = fl.find('r') != std::string_view::npos;
            m.images = fl.find('i') != std::string_view::npos;
            m.free = fl.find('f') != std::string_view::npos;
            m.has_cost = fl.find('c') != std::string_view::npos;
            m.status = std::string(f[10]);
            m.api = std::string(f[11]);
            m.base_url = std::string(f[12]);
            if (f.size() > 13) m.reasoning_options = decode_reasoning(f[13]);
            out.providers.back().models.push_back(std::move(m));
        }
    }
    if (!header) {
        if (err) *err = "empty model catalog";
        return false;
    }
    return true;
}


// ─────────────────────────────── files ───────────────────────────────

std::string cache_path() { return vfs::join(vfs::home(), "cache/models.tsv.gz"); }
std::string builtin_path() { return "romfs:/models.tsv"; }

static bool load_file(const std::string& path, Data& out, std::string* err) {
    std::string gz, text;
    if (!vfs::read_file(path, gz, 16u << 20, err)) return false;
    if (!zip::gunzip(gz, text)) {
        if (err) *err = path + ": not a gzip file";
        return false;
    }
    return decode(text, out, err);
}

bool load(Data& out, std::string* err) {
    std::string e1, e2;
    Data sd, built;
    bool have_sd = vfs::is_file(cache_path()) && load_file(cache_path(), sd, &e1);
#ifdef OCNX_AGENTD
    // One copy at a time: the SD's, which the app keeps current.
    if (have_sd) {
        out = std::move(sd);
        return true;
    }
#endif
    std::string text;
    bool have_built = zip::read_bundled(builtin_path(), text, 16u << 20) && decode(text, built, &e2);
    if (!have_built && e2.empty()) e2 = builtin_path() + ": not found";
    // The newer of the two: an old SD copy loses to a newer app's built-in one.
    if (have_sd && (!have_built || sd.updated_ms >= built.updated_ms)) {
        out = std::move(sd);
        return true;
    }
    if (have_built) {
        out = std::move(built);
        return true;
    }
    if (err) *err = !e1.empty() ? e1 : e2;
    return false;
}

bool save(const Data& d, std::string* err) {
    std::string gz;
    if (!zip::gzip(encode(d), gz)) {
        if (err) *err = "gzip failed";
        return false;
    }
    vfs::mkdirs(vfs::dirname(cache_path()));
    return vfs::write_file_atomic(cache_path(), gz, err);
}

bool refresh(Data& d, const std::atomic<bool>* cancel, std::string* err) {
    bool any = false;
    std::string errors;
    {
        http::Request req;
        req.url = kModelsDevUrl;
        req.timeout_sec = 120;
        req.low_speed_time_sec = 30;
        req.max_body = 32u << 20;
        req.cancel = cancel;
        http::Response r = http::perform(req);
        Data nd;
        std::string perr;
        if (r.ok() && parse_models_dev(r.body, nd, &perr)) {
            nd.updated_ms = now_ms();
            // Keep Zen's live list across a models.dev refresh.
            if (const Provider* oz = d.provider("opencode"); oz && d.zen_ms > 0) {
                for (auto& p : nd.providers)
                    if (p.id == "opencode") p.models = oz->models;
                nd.zen_ms = d.zen_ms;
            }
            d = std::move(nd);
            any = true;
        } else {
            errors += "models.dev: " + (!r.error.empty() ? r.error : !perr.empty() ? perr : "HTTP " + std::to_string(r.status));
        }
    }
    if (cancel && cancel->load()) return false;
    {
        http::Request req;
        req.url = kZenModelsUrl;
        req.timeout_sec = 60;
        req.cancel = cancel;
        http::Response r = http::perform(req);
        std::vector<Model> zen;
        std::string perr;
        if (r.ok() && parse_zen(r.body, zen, &perr)) {
            apply_zen(d, std::move(zen), now_ms());
            any = true;
        } else {
            if (!errors.empty()) errors += "; ";
            errors += "OpenCode Zen: " + (!r.error.empty() ? r.error : !perr.empty() ? perr : "HTTP " + std::to_string(r.status));
        }
    }
    if (any) {
        std::string serr;
        if (!save(d, &serr)) errors += (errors.empty() ? "" : "; ") + serr;
    }
    if (err) *err = errors;
    return any;
}

}  // namespace oc::catalog
