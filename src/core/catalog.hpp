// catalog.hpp — every model OpenCode knows about: the models.dev catalog
// (providers, models, limits, prices) plus OpenCode Zen's live model list.
//
// The full models.dev file is about 7 MB of JSON; parsing it into one tree
// takes ~80 MB, too much for the console. It is read one provider at a time
// and kept as a compact text file (~1 MB, gzipped on the SD card and in the
// app's romfs as the offline copy).
#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace oc::catalog {

constexpr const char* kModelsDevUrl = "https://models.dev/api.json";
constexpr const char* kZenModelsUrl = "https://opencode.ai/zen/v1/models";
constexpr int64_t kRefreshMs = 24LL * 3600 * 1000;   // once a day, like OpenCode

// What a model lets you change about its reasoning: models.dev's
// "reasoning_options", OpenCode Zen's capabilities.reasoning. OpenCode builds
// its model variants (low, high, max...) from these.
struct Reasoning {
    bool known = false;                  // the catalog said (else guessed from `reasoning`)
    std::vector<std::string> efforts;    // effort levels it takes, in order
    bool toggle = false;                 // thinking can be switched off and on
    bool budget = false;                 // takes a thinking budget in tokens
    int64_t budget_min = -1, budget_max = -1;   // -1: not given
};

struct Model {
    std::string id, name;
    int64_t context = 0, output = 0;
    double cost_input = 0, cost_output = 0, cost_cache_read = 0, cost_cache_write = 0;   // USD per million tokens
    bool has_cost = false;       // the catalog gives a price
    bool tools = true, reasoning = false, images = false;
    bool free = false;           // costs nothing (input and output both 0)
    std::string status;          // "", "alpha", "beta", "deprecated"
    std::string api;             // per-model protocol when it differs from the provider's
    std::string base_url;        // per-model endpoint when it differs
    Reasoning reasoning_options;
    bool deprecated() const { return status == "deprecated"; }
};

struct Provider {
    std::string id, name;
    std::string api;             // "openai", "openai-responses", "anthropic"; "" = not supported on the console yet
    std::string npm;             // the AI SDK package OpenCode uses (tells which API it speaks)
    std::string base_url;
    std::string env;             // first environment variable for the key
    std::string doc;             // where to read about it / get a key
    std::vector<Model> models;
    bool supported() const { return !api.empty(); }
};

struct Data {
    int64_t updated_ms = 0;      // when models.dev was last downloaded (0 = built-in copy)
    int64_t zen_ms = 0;          // when Zen's live list was last downloaded
    std::vector<Provider> providers;
    const Provider* provider(const std::string& id) const;
    size_t model_count() const;
};

// Which of our protocols an AI SDK package speaks, filling in its usual base
// URL when the catalog gives none. "" when the console can't speak it yet.
std::string api_for_npm(const std::string& npm, std::string& base_url);

// models.dev's api.json (v1). Chat models only (no image, audio or video
// generators, no embeddings).
bool parse_models_dev(std::string_view json, Data& out, std::string* err = nullptr);
// opencode.ai/zen/v1/models: OpenCode Zen's live list, chat models only.
bool parse_zen(std::string_view json, std::vector<Model>& out, std::string* err = nullptr);
// Puts Zen's live list in place of the catalog's "opencode" models: models
// Zen no longer serves disappear, new ones appear, free ones come first.
void apply_zen(Data& d, std::vector<Model> zen, int64_t when_ms);

// The compact text form (tab-separated lines).
std::string encode(const Data& d);
bool decode(std::string_view text, Data& out, std::string* err = nullptr);

// Files: the SD card copy, else the built-in one in romfs.
std::string cache_path();        // ~/cache/models.tsv.gz
std::string builtin_path();      // romfs:/models.tsv, packed (.br or .gz)
bool load(Data& out, std::string* err = nullptr);
// Only these providers' models are read (every provider is still listed):
// the chat agent keeps the ones it can use. Empty: all of them.
void set_model_filter(std::function<bool(const std::string& provider_id)> keep);
bool save(const Data& d, std::string* err = nullptr);

// Downloads models.dev and Zen's list and saves the result. Either half may
// fail on its own; returns false only when neither could be fetched.
bool refresh(Data& d, const std::atomic<bool>* cancel = nullptr, std::string* err = nullptr);

}  // namespace oc::catalog
