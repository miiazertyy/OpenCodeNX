// llm.hpp — provider-neutral chat types and the provider interface.
//
// Two wire formats cover almost every provider: OpenAI-compatible Chat
// Completions (DeepSeek, OpenAI, OpenRouter, Groq, Mistral, xAI, Gemini's
// OpenAI endpoint, Ollama, LM Studio...) and Anthropic Messages.
#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "json.hpp"
#include "util.hpp"

namespace oc::http {
struct Request;
}

namespace oc::llm {

struct ToolSpec {
    std::string name;
    std::string description;
    Json parameters;   // JSON Schema (type: object)
};

struct ToolCall {
    std::string id;
    std::string name;
    std::string arguments;   // raw JSON text as produced by the model
};

struct Image {
    std::string mime;        // image/png, image/jpeg
    std::string base64;
};

enum class Role { System, User, Assistant, Tool };

struct Message {
    Role role = Role::User;
    std::string text;
    // Assistant only.
    std::string reasoning;
    std::string reasoning_signature;    // Anthropic thinking signature
    bool send_reasoning = false;        // echo reasoning back (DeepSeek tool loops)
    std::vector<ToolCall> tool_calls;
    // Tool results only.
    std::string tool_call_id;
    std::string tool_name;
    bool tool_error = false;
    // User (and tool results on providers that accept them).
    std::vector<Image> images;
};

struct Usage {
    int64_t input = 0;        // prompt tokens, including cached ones
    int64_t output = 0;       // completion tokens, including reasoning
    int64_t reasoning = 0;
    int64_t cache_read = 0;
    int64_t cache_write = 0;
};

struct Request {
    std::string model;
    std::string system;
    std::vector<Message> messages;
    // The chat's messages made as the request is written, so a long chat's
    // are never all copied in memory (the chat agent's few MB): history(i,
    // out) puts the messages of the chat's i-th, for i = 0 .. history_units-1,
    // ahead of `messages`.
    size_t history_units = 0;
    std::function<void(size_t i, std::vector<Message>& out)> history;
    // The history's units, then one for each of `messages`; each_in calls fn
    // with a unit's messages.
    size_t units() const { return (history ? history_units : 0) + messages.size(); }
    void each_in(size_t unit, const std::function<void(const Message&)>& fn) const;
    std::vector<ToolSpec> tools;
    double temperature = -1;      // < 0: provider default
    double top_p = -1;
    int64_t max_tokens = 0;       // 0: provider default
    std::string reasoning_effort; // "", "none", "minimal", "low", "medium", "high", "xhigh", "max"
    // Anthropic: "" (unset), "disabled", "enabled" (with thinking_budget) or
    // "adaptive". variant.hpp sets these from the model's chosen variant.
    std::string thinking;
    int64_t thinking_budget = 0;
    Json extra_body;              // merged into the JSON body
    std::vector<std::pair<std::string, std::string>> extra_headers;
};

struct Callbacks {
    std::function<void(const std::string& delta)> on_text;
    std::function<void(const std::string& delta)> on_reasoning;
    std::function<void(int index, const std::string& id, const std::string& name)> on_tool_start;
    std::function<void(int index, const std::string& args_delta)> on_tool_delta;
};

struct Result {
    std::string text;
    std::string reasoning;
    std::string reasoning_signature;
    std::vector<ToolCall> tool_calls;
    std::string finish_reason;     // stop, tool_calls, length, error, cancelled
    Usage usage;
    std::string error;
    long http_status = 0;
    size_t sent_bytes = 0;         // the request's size, and when it was all sent (now_ms)
    int64_t sent_at = 0;
    bool retryable = false;
    bool context_overflow = false;
    bool streamed_anything = false;
    bool ok() const { return error.empty(); }
};

struct ProviderConfig {
    std::string id;
    std::string api = "openai";    // openai (Chat Completions) | openai-responses | anthropic
    std::string base_url;
    std::string api_key;
    std::vector<std::pair<std::string, std::string>> headers;
    long timeout_sec = 600;        // whole request
    long idle_timeout_sec = 180;   // no bytes for this long → abort
    // Claude.ai OAuth (claude.ai login): a Bearer token refreshed by the
    // provider. on_oauth_saved persists a rotation; on_oauth_reload re-reads
    // the freshest credential (after another thread rotated it).
    std::string oauth_access;
    std::string oauth_refresh;
    int64_t oauth_expires = 0;     // unix ms
    std::function<void(const std::string& access, const std::string& refresh, int64_t expires_at)> on_oauth_saved;
    std::function<bool(std::string& access, std::string& refresh, int64_t& expires_at)> on_oauth_reload;
    bool has_oauth() const { return !oauth_refresh.empty() || !oauth_access.empty(); }
    // Refresh a bit early so requests never leave with a token about to die.
    bool oauth_expired() const { return oauth_expires > 0 && now_ms() > oauth_expires - 60000; }
};

class Provider {
public:
    virtual ~Provider() = default;
    virtual Result chat(const Request& req, const Callbacks& cb, const std::atomic<bool>* cancel) = 0;
    // Model ids from the provider's /models endpoint.
    virtual bool list_models(std::vector<std::string>& out, std::string* err) = 0;
};

std::unique_ptr<Provider> make_provider(const ProviderConfig& cfg);

// Helpers shared by providers.
bool looks_like_context_overflow(const std::string& msg);
std::string extract_error_message(const std::string& body, long status);
// A request's text with its list of messages at `key` written one item at a
// time: `each` hands every item to the function it gets, and is called twice
// (to size the text, then to write it). The whole list as JSON took more
// than the chat agent has for a long chat. `body` is freed before.
// All of a request's messages in one list, its history's included.
std::vector<Message> all_messages(const Request& req);
using ItemSink = std::function<void(const Json&)>;
// Sets hr's body: `body` with its `key` holding the items each(i, put) puts
// for i = 0 .. units-1, written while the request goes, so a long chat's
// request is never whole in memory (the chat agent's few MB).
void body_with_list(http::Request& hr, Json body, const char* key, size_t units,
                    std::function<void(size_t i, const ItemSink& put)> each);

}  // namespace oc::llm
