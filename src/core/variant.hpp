// variant.hpp — model variants: the reasoning efforts a model offers (low,
// high, max...), as OpenCode builds them (packages/core/src/variant.ts).
//
// The catalog says what each model takes (catalog::Reasoning): effort levels,
// thinking on and off, or a thinking budget. Each protocol spells them its
// own way: Anthropic wants adaptive thinking and output_config.effort (or a
// budget on older Claude models), Chat Completions reasoning_effort, the
// Responses API reasoning.effort, OpenRouter a reasoning object. /effort
// (also /variants and /thinking) picks one, remembered per model.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "config.hpp"
#include "json.hpp"
#include "llm.hpp"

namespace oc {

struct Variant {
    std::string id;          // what the user picks: none, minimal, low, medium, high, xhigh, max, thinking
    std::string effort;      // reasoning effort sent ("": none)
    std::string thinking;    // Anthropic thinking: "", "disabled", "enabled" (a budget), "adaptive"
    int64_t budget = 0;      // thinking budget in tokens (thinking == "enabled")
    Json body;               // fields merged into the request body
};

// The variants a model offers, in order. Empty: its reasoning can't be changed.
std::vector<Variant> model_variants(const ProviderInfo& p, const ModelInfo& m);
std::vector<std::string> variant_ids(const std::vector<Variant>& v);
const Variant* find_variant(const std::vector<Variant>& v, const std::string& id);
// What a cycle key picks next: the default, then each variant, then the
// default again. "" is the default.
std::string cycle_variant(const std::vector<Variant>& v, const std::string& current);
// The variant a request uses: `id` when the model offers it, else the effort
// the config names (agent or model "reasoning_effort"), else none.
bool pick_variant(const ProviderInfo& p, const ModelInfo& m, const std::string& id, const std::string& config_effort, Variant& out);
// Puts what the variant changes on a request.
void apply_variant(const Variant& v, llm::Request& req);

}  // namespace oc
