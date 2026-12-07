// variant.cpp — model variants, after OpenCode's packages/core/src/variant.ts.
#include "variant.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <functional>

#include "util.hpp"

namespace oc {

namespace {

// One thing the catalog says a model takes.
struct Support {
    enum Type { Effort, Toggle, Budget } type = Effort;
    std::vector<std::string> values;   // Effort: empty = the protocol's usual levels
    int64_t min = -1, max = -1;        // Budget: -1 = not given
};

std::vector<Support> supports_of(const ModelInfo& m) {
    std::vector<Support> out;
    const catalog::Reasoning& r = m.reasoning_options;
    if (!r.known) {
        // A model the catalog doesn't describe (added in the config, or an
        // old catalog copy): one that reasons takes the usual effort levels,
        // as OpenCode assumes for models from the config.
        if (m.reasoning) out.push_back(Support{Support::Effort, {}, -1, -1});
        return out;
    }
    if (r.toggle) out.push_back(Support{Support::Toggle, {}, -1, -1});
    if (!r.efforts.empty()) out.push_back(Support{Support::Effort, r.efforts, -1, -1});
    if (r.budget) out.push_back(Support{Support::Budget, {}, r.budget_min, r.budget_max});
    return out;
}

const Support* find_support(const std::vector<Support>& s, Support::Type t) {
    for (const auto& x : s)
        if (x.type == t) return &x;
    return nullptr;
}

Variant effort_v(const std::string& id) {
    Variant v;
    v.id = id;
    v.effort = id;
    return v;
}

std::vector<Variant> efforts(const std::vector<std::string>& values, Variant (*spell)(const std::string&)) {
    std::vector<Variant> out;
    for (const auto& e : values) out.push_back(spell(e));
    return out;
}

std::vector<std::string> or_default(const Support& s, std::vector<std::string> def) {
    return s.values.empty() ? def : s.values;
}

// High and max thinking budgets under the model's output limit (OpenCode's
// budgets(): max is the largest allowed, high half of it).
std::vector<Variant> budgets(const ModelInfo& m, const Support& s, int64_t ceiling, const std::function<void(Variant&, int64_t)>& spell) {
    int64_t output = m.output > 0 ? m.output : ceiling;
    int64_t maximum = std::min({s.max >= 0 ? s.max : ceiling - 1, output - 1, ceiling - 1});
    if (maximum <= 0) return {};
    int64_t high = std::min(std::max(s.min >= 0 ? s.min : 0, (maximum + 1) / 2), maximum);
    Variant h, x;
    h.id = "high";
    spell(h, high);
    x.id = "max";
    spell(x, maximum);
    return {h, x};
}

std::vector<Variant> toggle(Variant off, Variant on) {
    off.id = "none";
    on.id = "thinking";
    return {off, on};
}

// ── Claude ──

struct ClaudeInfo {
    std::string family;
    int major = -1, minor = 0;
    bool manual = false;   // thinking takes a budget (Claude 3.7 and 4.0–4.5)
    bool always = false;   // thinking can't be switched off (Fable, Mythos)
};

bool read_num(const std::string& s, size_t& i, int& out) {
    size_t st = i;
    long v = 0;
    while (i < s.size() && std::isdigit((unsigned char)s[i]) && i - st < 9) v = v * 10 + (s[i++] - '0');
    if (i == st) return false;
    out = (int)v;
    return true;
}

// "<n>" then optionally "[.-]<n>"; a date-sized second number is a snapshot
// date (claude-opus-4-20250514), not a minor version.
bool read_version(const std::string& s, size_t& i, int& major, int& minor) {
    size_t st = i;
    if (!read_num(s, i, major)) return false;
    if (i - st > 2) {   // sonnet-20250219: a date, not a version
        i = st;
        return false;
    }
    minor = 0;
    if (i + 1 < s.size() && (s[i] == '.' || s[i] == '-') && std::isdigit((unsigned char)s[i + 1])) {
        size_t j = i + 1;
        int mn = 0;
        if (read_num(s, j, mn) && j - (i + 1) <= 2) {
            minor = mn;
            i = j;
        }
    }
    return true;
}

ClaudeInfo claude_info(const std::string& model_id) {
    ClaudeInfo c;
    std::string id = to_lower(model_id);
    static const char* fams[] = {"opus", "sonnet", "haiku", "fable", "mythos"};
    // family-version: claude-opus-4-5, opus-4.6
    for (const char* f : fams) {
        size_t at = id.find(f);
        while (at != std::string::npos) {
            size_t i = at + std::strlen(f);
            int ma = -1, mi = 0;
            if (i < id.size() && id[i] == '-' && read_version(id, ++i, ma, mi)) {
                c.family = f;
                c.major = ma;
                c.minor = mi;
                break;
            }
            at = id.find(f, at + 1);
        }
        if (!c.family.empty()) break;
    }
    // version-family: claude-3-7-sonnet
    if (c.family.empty()) {
        size_t at = id.find("claude-");
        if (at != std::string::npos) {
            size_t i = at + 7;
            int ma = -1, mi = 0;
            if (read_version(id, i, ma, mi) && i < id.size() && id[i] == '-')
                for (const char* f : fams)
                    if (id.compare(i + 1, std::strlen(f), f) == 0) {
                        c.family = f;
                        c.major = ma;
                        c.minor = mi;
                    }
        }
    }
    if (c.family.empty())
        for (const char* f : fams)
            if (id.find(f) != std::string::npos) c.family = f;
    c.manual = (c.major == 3 && c.minor == 7) || (c.major == 4 && c.minor < 6);
    c.always = c.family == "fable" || c.family == "mythos";
    return c;
}

Variant thinking_off() {
    Variant v;
    v.thinking = "disabled";
    return v;
}

Variant adaptive() {
    Variant v;
    v.thinking = "adaptive";
    return v;
}

// A fixed budget for Claude models that need one to think (OpenCode's manualThinking).
bool manual_thinking(const ModelInfo& m, Variant& v) {
    int64_t output = m.output > 0 ? m.output : 8192;
    int64_t tokens = std::min<int64_t>(16000, output - 1);
    if (tokens < 1024) return false;
    v = Variant();
    v.thinking = "enabled";
    v.budget = tokens;
    return true;
}

constexpr int64_t kAnthropicOutputMax = 32000;

std::vector<Variant> anthropic(const ModelInfo& m, const Support& s) {
    ClaudeInfo info = claude_info(m.id);
    bool opus45 = info.family == "opus" && info.major == 4 && info.minor == 5;
    switch (s.type) {
    case Support::Effort: {
        if (info.manual && !opus45) return anthropic(m, Support{Support::Budget, {}, 1024, -1});
        Variant enabled;
        if (opus45) {
            if (!manual_thinking(m, enabled)) return {};
        } else {
            enabled = adaptive();
        }
        std::vector<std::string> def = {"low", "medium", "high", "xhigh", "max"};
        if (info.major == 4 && info.minor == 6) def = {"low", "medium", "high", "max"};
        std::vector<Variant> out;
        for (const auto& e : or_default(s, def)) {
            if (info.always && e == "none") continue;
            Variant v = e == "none" ? thinking_off() : enabled;
            v.id = e;
            if (e != "none") v.effort = e;
            out.push_back(v);
        }
        return out;
    }
    case Support::Toggle: {
        if (info.always) return {};
        Variant on;
        if (info.manual) {
            if (!manual_thinking(m, on)) return {};
        } else {
            on = adaptive();
        }
        return toggle(thinking_off(), on);
    }
    case Support::Budget:
        return budgets(m, s, kAnthropicOutputMax, [](Variant& v, int64_t t) {
            v.thinking = "enabled";
            v.budget = t;
        });
    }
    return {};
}

// ── OpenAI and the others ──

std::vector<Variant> openai_chat(const ModelInfo&, const Support& s) {
    if (s.type != Support::Effort) return {};
    return efforts(or_default(s, {"low", "medium", "high"}), effort_v);
}

std::vector<Variant> openai_responses(const ModelInfo&, const Support& s, bool openai) {
    if (s.type != Support::Effort) return {};
    std::vector<std::string> def = {"low", "medium", "high"};
    if (openai) def = {"none", "minimal", "low", "medium", "high", "xhigh"};
    return efforts(or_default(s, def), effort_v);
}

// OpenRouter's own reasoning object.
std::vector<Variant> openrouter(const ModelInfo& m, const Support& s) {
    switch (s.type) {
    case Support::Effort:
        return efforts(or_default(s, {"low", "medium", "high"}), [](const std::string& e) {
            Variant v;
            v.id = e;
            v.body["reasoning"]["effort"] = e;
            return v;
        });
    case Support::Toggle: {
        Variant off, on;
        off.body["reasoning"]["enabled"] = false;
        on.body["reasoning"]["enabled"] = true;
        return toggle(off, on);
    }
    case Support::Budget:
        return budgets(m, s, m.output > 0 ? m.output : 32000, [](Variant& v, int64_t t) { v.body["reasoning"]["max_tokens"] = t; });
    }
    return {};
}

// Gemini through Google's OpenAI-compatible endpoint, which takes
// reasoning_effort for every model ("none" turns thinking off where it can
// be, and low/medium/high stand for budgets on the 2.5 models).
std::vector<Variant> google_chat(const ModelInfo&, const Support& s) {
    switch (s.type) {
    case Support::Effort:
        return efforts(or_default(s, {"low", "medium", "high"}), effort_v);
    case Support::Toggle:
        return toggle(effort_v("none"), Variant());
    case Support::Budget:
        return efforts({"low", "medium", "high"}, effort_v);
    }
    return {};
}

enum class Dialect { None, Anthropic, OpenAIChat, OpenAIResponses, OpenResponses, OpenRouter, GoogleChat };

Dialect dialect_of(const ProviderInfo& p, const ModelInfo& m) {
    const std::string& api = model_api(p, m);
    if (api == "anthropic") return Dialect::Anthropic;
    if (api == "openai-responses")
        return p.id == "openai" || p.npm == "@ai-sdk/openai" || contains(to_lower(m.id), "gpt") ? Dialect::OpenAIResponses
                                                                                                : Dialect::OpenResponses;
    if (api == "openai") {
        if (p.id == "openrouter" || p.npm == "@openrouter/ai-sdk-provider") return Dialect::OpenRouter;
        if (p.id == "google" || p.npm == "@ai-sdk/google") return Dialect::GoogleChat;
        return Dialect::OpenAIChat;
    }
    return Dialect::None;
}

std::vector<Variant> spell(Dialect d, const ModelInfo& m, const Support& s) {
    switch (d) {
    case Dialect::Anthropic: return anthropic(m, s);
    case Dialect::OpenAIChat: return openai_chat(m, s);
    case Dialect::OpenAIResponses: return openai_responses(m, s, true);
    case Dialect::OpenResponses: return openai_responses(m, s, false);
    case Dialect::OpenRouter: return openrouter(m, s);
    case Dialect::GoogleChat: return google_chat(m, s);
    case Dialect::None: break;
    }
    return {};
}

bool has_upper(const std::string& s) {
    for (char c : s)
        if (std::isupper((unsigned char)c)) return true;
    return false;
}

// A variant from the config, in OpenCode's shape: provider options such as
// {"reasoningEffort": "high"} or {"thinking": {"type": "enabled", "budgetTokens": 16000}}.
void apply_config(Variant& v, const Json& c) {
    for (const auto& kv : c.items()) {
        const std::string& k = kv.first;
        const Json& val = kv.second;
        if (k == "disabled") continue;
        if (k == "reasoningEffort" || k == "reasoning_effort" || k == "effort") {
            v.effort = val.str();
        } else if (k == "thinking" && val.is_object()) {
            v.thinking = val["type"].str(v.thinking);
            int64_t b = val["budgetTokens"].integer(val["budget_tokens"].integer(0));
            if (b > 0) {
                v.budget = b;
                if (v.thinking.empty()) v.thinking = "enabled";
            }
        } else if (!has_upper(k)) {
            // Request fields (reasoning, chat_template_kwargs...). The AI SDK's
            // camelCase options have no meaning here.
            v.body[k] = val;
        }
    }
}

}  // namespace

std::vector<Variant> model_variants(const ProviderInfo& p, const ModelInfo& m) {
    std::vector<Variant> all;
    Dialect d = dialect_of(p, m);
    if (d != Dialect::None) {
        std::vector<Support> sup = supports_of(m);
        std::vector<Variant> tog;
        if (const Support* t = find_support(sup, Support::Toggle)) tog = spell(d, m, *t);
        std::vector<Variant> main;
        if (const Support* e = find_support(sup, Support::Effort)) main = spell(d, m, *e);
        else if (const Support* b = find_support(sup, Support::Budget)) main = spell(d, m, *b);
        else main = tog;
        // "Off" from the toggle comes first; the toggle's "on" only when nothing else says how much.
        for (const auto& v : tog)
            if (v.id == "none") all.push_back(v);
        for (const auto& v : main)
            if (!find_variant(all, v.id)) all.push_back(v);
    }
    // The config's own variants: change, add or hide ("disabled": true).
    for (const auto& kv : m.variants.items()) {
        const Json& c = kv.second;
        if (!c.is_object()) continue;
        auto it = std::find_if(all.begin(), all.end(), [&](const Variant& v) { return v.id == kv.first; });
        if (c["disabled"].boolean(false)) {
            if (it != all.end()) all.erase(it);
            continue;
        }
        if (it == all.end()) {
            Variant v;
            v.id = kv.first;
            all.push_back(v);
            it = all.end() - 1;
        }
        apply_config(*it, c);
    }
    return all;
}

std::vector<std::string> variant_ids(const std::vector<Variant>& v) {
    std::vector<std::string> out;
    for (const auto& x : v) out.push_back(x.id);
    return out;
}

const Variant* find_variant(const std::vector<Variant>& v, const std::string& id) {
    for (const auto& x : v)
        if (x.id == id) return &x;
    return nullptr;
}

std::string cycle_variant(const std::vector<Variant>& v, const std::string& current) {
    if (v.empty()) return "";
    if (current.empty() || current == "default") return v[0].id;
    for (size_t i = 0; i < v.size(); i++)
        if (v[i].id == current) return i + 1 < v.size() ? v[i + 1].id : "";
    return "";
}

bool pick_variant(const ProviderInfo& p, const ModelInfo& m, const std::string& id, const std::string& config_effort, Variant& out) {
    std::vector<Variant> vs = model_variants(p, m);
    if (!id.empty() && id != "default")
        if (const Variant* v = find_variant(vs, id)) {
            out = *v;
            return true;
        }
    if (config_effort.empty()) return false;
    if (const Variant* v = find_variant(vs, config_effort)) {
        out = *v;
        return true;
    }
    // An effort the model's variants don't list: send it as it is, the way
    // the protocol spells an effort.
    out = Variant();
    out.id = config_effort;
    Dialect d = dialect_of(p, m);
    if (d == Dialect::OpenRouter) {
        out.body["reasoning"]["effort"] = config_effort;
    } else if (d == Dialect::Anthropic) {
        ClaudeInfo info = claude_info(m.id);
        if (config_effort == "none") {
            if (info.always) return false;
            out.thinking = "disabled";
        } else if (info.manual) {
            // Older Claude models think with a budget, not an effort.
            out.thinking = "enabled";
            out.budget = config_effort == "low" ? 2048 : config_effort == "medium" ? 8192 : 16384;
        } else {
            out.thinking = "adaptive";
            out.effort = config_effort;
        }
    } else {
        out.effort = config_effort;
    }
    return true;
}

void apply_variant(const Variant& v, llm::Request& req) {
    req.reasoning_effort = v.effort;
    req.thinking = v.thinking;
    req.thinking_budget = v.budget;
    if (v.body.is_object() && !v.body.empty()) {
        if (!req.extra_body.is_object()) req.extra_body = Json::object();
        req.extra_body.merge(v.body);
    }
}

}  // namespace oc
