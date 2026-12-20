// llm_anthropic.cpp — Anthropic Messages API with streaming, tools, thinking
// blocks and prompt caching. Also works with Anthropic-compatible endpoints
// (e.g. DeepSeek's /anthropic), and with a Claude.ai login (Pro/Max
// subscription OAuth): Bearer token, the oauth beta flags, Claude Code's
// billing header and "mcp_" PascalCase tool names.
#include <map>
#include <mutex>

#include "claude_oauth.hpp"
#include "http.hpp"
#include "llm.hpp"
#include "util.hpp"

namespace oc::llm {

std::unique_ptr<Provider> make_openai_provider(const ProviderConfig& cfg);
std::unique_ptr<Provider> make_responses_provider(const ProviderConfig& cfg);

namespace {

// Serializes token refreshes across threads (each request builds its own
// provider, and refresh tokens rotate: only one request may refresh at once).
std::mutex g_oauth_mu;

class AnthropicProvider : public Provider {
public:
    explicit AnthropicProvider(ProviderConfig c) : cfg_(std::move(c)) {
        while (!cfg_.base_url.empty() && cfg_.base_url.back() == '/') cfg_.base_url.pop_back();
        if (cfg_.base_url.empty()) cfg_.base_url = "https://api.anthropic.com";
        session_id_ = new_id("sess");
    }

    bool oauth() const { return cfg_.has_oauth(); }

    std::string endpoint(const std::string& path) const {
        // Accept both ".../v1" and the bare host as base URL.
        if (ends_with(cfg_.base_url, "/v1")) return cfg_.base_url + path;
        return cfg_.base_url + "/v1" + path;
    }

    std::vector<std::pair<std::string, std::string>> headers() const {
        std::vector<std::pair<std::string, std::string>> h;
        h.emplace_back("Content-Type", "application/json");
        h.emplace_back("anthropic-version", "2023-06-01");
        if (oauth()) {
            h.emplace_back("Authorization", "Bearer " + cfg_.oauth_access);
        } else if (!cfg_.api_key.empty()) {
            h.emplace_back("x-api-key", cfg_.api_key);
        }
        for (auto& x : cfg_.headers) {
            if (oauth() && to_lower(x.first) == "x-api-key") continue;
            h.push_back(x);
        }
        if (oauth()) {
            // The oauth beta is required for subscription tokens; keep any
            // beta flags the config already asks for.
            std::string beta = claude::kBetas;
            for (auto it = h.begin(); it != h.end();)
                if (to_lower(it->first) == "anthropic-beta") { beta = it->second + "," + beta; it = h.erase(it); }
                else ++it;
            h.emplace_back("anthropic-beta", beta);
            // Claude Code's wire contract for subscription requests.
            h.emplace_back("anthropic-dangerous-direct-browser-access", "true");
            h.emplace_back("x-app", "cli");
            h.emplace_back("x-client-request-id", new_id("req"));
            h.emplace_back("x-claude-code-session-id", session_id_);
        }
        return h;
    }

    // Makes sure a fresh access token is available. Returns false (and leaves
    // an error in *err_out) when the login can no longer be refreshed.
    bool ensure_token(std::string* err_out) {
        if (!oauth()) return true;
        if (!cfg_.oauth_expired()) return true;
        return refresh(false, err_out);
    }

    // Refreshes the token. `force` refreshes even when not yet expired
    // (after a 401). Serialized across threads; on a rotated-refresh failure
    // the freshest stored credential is re-read and retried once.
    bool refresh(bool force, std::string* err_out) {
        std::lock_guard<std::mutex> g(g_oauth_mu);
        std::string a, r;
        int64_t e = 0;
        if (cfg_.on_oauth_reload && cfg_.on_oauth_reload(a, r, e) && !a.empty()) {
            cfg_.oauth_access = a;
            cfg_.oauth_refresh = r;
            cfg_.oauth_expires = e;
        }
        if (!force && !cfg_.oauth_expired()) return true;
        claude::Tokens t{cfg_.oauth_access, cfg_.oauth_refresh, cfg_.oauth_expires};
        std::string err;
        if (claude::refresh_tokens(t, &err)) {
            cfg_.oauth_access = t.access;
            cfg_.oauth_refresh = t.refresh;
            cfg_.oauth_expires = t.expires_at;
            if (cfg_.on_oauth_saved) cfg_.on_oauth_saved(t.access, t.refresh, t.expires_at);
            return true;
        }
        // Another request may have rotated the refresh token just now.
        a.clear(); r.clear(); e = 0;
        if (cfg_.on_oauth_reload && cfg_.on_oauth_reload(a, r, e) && !a.empty()) {
            cfg_.oauth_access = a;
            cfg_.oauth_refresh = r;
            cfg_.oauth_expires = e;
            if (!force && !cfg_.oauth_expired()) return true;
        }
        if (err_out) *err_out = "claude.ai login expired: " + trim(err) +
                                ". Log in again from Providers & API keys (claude.ai).";
        return false;
    }

    static Json text_block(const std::string& t) {
        Json b = Json::object();
        b["type"] = "text";
        b["text"] = t;
        return b;
    }

    // Builds the alternating user/assistant message list. Consecutive tool
    // results become tool_result blocks of a single user message.
    static Json build_messages(const std::vector<Message>& in, bool oauth) {
        Json out = Json::array();
        auto append = [&](const std::string& role, Json block) {
            if (!out.empty() && out[out.size() - 1]["role"].str() == role) {
                out[out.size() - 1]["content"].push_back(std::move(block));
            } else {
                Json m = Json::object();
                m["role"] = role;
                m["content"] = Json::array();
                m["content"].push_back(std::move(block));
                out.push_back(std::move(m));
            }
        };
        for (const auto& m : in) {
            if (m.role == Role::User) {
                for (auto& img : m.images) {
                    Json b = Json::object();
                    b["type"] = "image";
                    b["source"]["type"] = "base64";
                    b["source"]["media_type"] = img.mime;
                    b["source"]["data"] = img.base64;
                    append("user", b);
                }
                append("user", text_block(m.text.empty() ? std::string("(empty)") : m.text));
            } else if (m.role == Role::Assistant) {
                bool any = false;
                if (!m.reasoning.empty() && !m.reasoning_signature.empty()) {
                    Json b = Json::object();
                    b["type"] = "thinking";
                    b["thinking"] = m.reasoning;
                    b["signature"] = m.reasoning_signature;
                    append("assistant", b);
                    any = true;
                }
                if (!m.text.empty()) { append("assistant", text_block(m.text)); any = true; }
                for (auto& tc : m.tool_calls) {
                    Json b = Json::object();
                    b["type"] = "tool_use";
                    b["id"] = tc.id;
                    b["name"] = oauth ? claude::to_cc_tool_name(tc.name) : tc.name;
                    Json input = Json::parse_or(tc.arguments.empty() ? std::string("{}") : tc.arguments, Json::object());
                    if (!input.is_object()) input = Json::object();
                    b["input"] = input;
                    append("assistant", b);
                    any = true;
                }
                if (!any) append("assistant", text_block("(no content)"));
            } else if (m.role == Role::Tool) {
                Json b = Json::object();
                b["type"] = "tool_result";
                b["tool_use_id"] = m.tool_call_id;
                if (m.images.empty()) {
                    b["content"] = m.text.empty() ? std::string("(no output)") : m.text;
                } else {
                    Json parts = Json::array();
                    parts.push_back(text_block(m.text.empty() ? std::string("(no output)") : m.text));
                    for (auto& img : m.images) {
                        Json ib = Json::object();
                        ib["type"] = "image";
                        ib["source"]["type"] = "base64";
                        ib["source"]["media_type"] = img.mime;
                        ib["source"]["data"] = img.base64;
                        parts.push_back(ib);
                    }
                    b["content"] = parts;
                }
                if (m.tool_error) b["is_error"] = true;
                append("user", b);
            }
        }
        // The API wants the conversation to start with a user turn.
        if (!out.empty() && out[0]["role"].str() != "user") {
            Json m = Json::object();
            m["role"] = "user";
            m["content"] = Json::array();
            m["content"].push_back(text_block("(continue)"));
            out.elements().insert(out.elements().begin(), m);
        }
        return out;
    }

    Result chat(const Request& req, const Callbacks& cb, const std::atomic<bool>* cancel) override {
        if (oauth()) {
            std::string err;
            if (!ensure_token(&err)) {
                Result res;
                res.error = err;
                res.finish_reason = "error";
                return res;
            }
        }
        for (int attempt = 0; attempt < 2; attempt++) {
            Result res = chat_once(req, cb, cancel);
            // A 401 mid-request means the token expired or was rotated while
            // streaming: refresh once and retry.
            if (oauth() && attempt == 0 && (res.http_status == 401 || res.http_status == 403) &&
                res.finish_reason != "cancelled") {
                std::string err;
                if (!refresh(true, &err) || cfg_.oauth_access.empty()) return res;
                continue;
            }
            return res;
        }
        Result res;   // unreachable
        res.error = "authentication failed";
        res.finish_reason = "error";
        return res;
    }

    Result chat_once(const Request& req, const Callbacks& cb, const std::atomic<bool>* cancel) {
        Result res;
        Json body = Json::object();
        body["model"] = req.model;
        body["max_tokens"] = req.max_tokens > 0 ? req.max_tokens : (int64_t)8192;
        if (!req.system.empty()) {
            if (oauth()) {
                // The current OpenCode plugins keep only the Claude Code
                // identity as the first system block; the real prompt stays
                // in system[] after it.
                Json sys = Json::array();
                sys.push_back(text_block(claude::identity_text()));
                sys.push_back(text_block(claude::sanitize_system_text(req.system)));
                body["system"] = sys;
            } else {
                Json sys = Json::array();
                Json b = text_block(req.system);
                b["cache_control"]["type"] = "ephemeral";
                sys.push_back(b);
                body["system"] = sys;
            }
        }
        std::vector<Message> made;
        if (req.history) made = all_messages(req);
        auto msgs = std::make_shared<Json>(build_messages(req.history ? made : req.messages, oauth()));
        made.clear();
        made.shrink_to_fit();
        // Cache the conversation prefix: mark the last block of the last message.
        if (!msgs->empty()) {
            Json& last = (*msgs)[msgs->size() - 1]["content"];
            if (last.is_array() && !last.empty()) last[last.size() - 1]["cache_control"]["type"] = "ephemeral";
        }
        body["messages"] = Json();   // written in its place when sent, a message at a time
        body["stream"] = true;
        if (!req.tools.empty()) {
            Json tools = Json::array();
            for (auto& t : req.tools) {
                Json tj = Json::object();
                tj["name"] = oauth() ? claude::to_cc_tool_name(t.name) : t.name;
                tj["description"] = t.description;
                tj["input_schema"] = t.parameters;
                tools.push_back(tj);
            }
            body["tools"] = tools;
        }
        // Reasoning: current Claude models think adaptively, with
        // output_config.effort saying how much; older ones take a budget
        // (which must stay under max_tokens). An effort with no thinking mode
        // (a request built by hand) keeps the old budget mapping.
        std::string thinking = req.thinking;
        int64_t budget = req.thinking_budget;
        std::string effort = req.reasoning_effort;
        if (thinking.empty() && !effort.empty()) {
            if (effort == "none") {
                thinking = "disabled";
            } else {
                thinking = "enabled";
                budget = effort == "low" ? 2048 : effort == "medium" ? 8192 : 16384;
            }
            effort.clear();
        }
        if (thinking == "disabled") {
            body["thinking"]["type"] = "disabled";
        } else if (thinking == "adaptive") {
            body["thinking"]["type"] = "adaptive";
            body["thinking"]["display"] = "summarized";   // newer models send nothing to show otherwise
        } else if (thinking == "enabled") {
            if (budget < 1024) budget = 1024;
            if (body["max_tokens"].integer() <= budget) body["max_tokens"] = budget + 4096;
            body["thinking"]["type"] = "enabled";
            body["thinking"]["budget_tokens"] = budget;
        }
        if (!effort.empty() && effort != "none" && thinking != "disabled") body["output_config"]["effort"] = effort;
        if (req.temperature >= 0 && (thinking.empty() || thinking == "disabled")) body["temperature"] = req.temperature;
        if (req.extra_body.is_object()) body.merge(req.extra_body);

        struct Block { std::string type, id, name, json; int tool_index = -1; };
        std::map<int, Block> blocks;
        int tool_count = 0;
        std::string stream_error;
        bool stopped = false;

        http::SseParser sse([&](const std::string& event, const std::string& data) {
            Json j;
            if (!Json::parse(data, j, nullptr, false)) return;
            std::string type = j["type"].str();
            if (type.empty()) type = event;
            if (type == "message_start") {
                const Json& u = j["message"]["usage"];
                int64_t in = u["input_tokens"].integer();
                res.usage.cache_read = u["cache_read_input_tokens"].integer();
                res.usage.cache_write = u["cache_creation_input_tokens"].integer();
                res.usage.input = in + res.usage.cache_read + res.usage.cache_write;
                res.usage.output = u["output_tokens"].integer();
            } else if (type == "content_block_start") {
                int idx = (int)j["index"].integer();
                const Json& cbk = j["content_block"];
                Block b;
                b.type = cbk["type"].str();
                if (b.type == "tool_use") {
                    b.id = cbk["id"].str();
                    b.name = cbk["name"].str();
                    if (oauth()) b.name = claude::from_cc_tool_name(b.name);
                    b.tool_index = tool_count++;
                    if (cb.on_tool_start) cb.on_tool_start(b.tool_index, b.id, b.name);
                    res.streamed_anything = true;
                }
                blocks[idx] = b;
            } else if (type == "content_block_delta") {
                int idx = (int)j["index"].integer();
                const Json& d = j["delta"];
                std::string dt = d["type"].str();
                Block& b = blocks[idx];
                if (dt == "text_delta") {
                    std::string t = d["text"].str();
                    res.text += t;
                    res.streamed_anything = true;
                    if (cb.on_text) cb.on_text(t);
                } else if (dt == "thinking_delta") {
                    std::string t = d["thinking"].str();
                    res.reasoning += t;
                    res.streamed_anything = true;
                    if (cb.on_reasoning) cb.on_reasoning(t);
                } else if (dt == "signature_delta") {
                    res.reasoning_signature += d["signature"].str();
                } else if (dt == "input_json_delta") {
                    std::string p = d["partial_json"].str();
                    b.json += p;
                    if (cb.on_tool_delta && b.tool_index >= 0) cb.on_tool_delta(b.tool_index, p);
                }
            } else if (type == "message_delta") {
                std::string sr = j["delta"]["stop_reason"].str();
                if (!sr.empty()) {
                    if (sr == "end_turn" || sr == "stop_sequence") res.finish_reason = "stop";
                    else if (sr == "tool_use") res.finish_reason = "tool_calls";
                    else if (sr == "max_tokens") res.finish_reason = "length";
                    else res.finish_reason = sr;
                }
                const Json& u = j["usage"];
                if (u.has("output_tokens")) res.usage.output = u["output_tokens"].integer();
            } else if (type == "message_stop") {
                stopped = true;
            } else if (type == "error") {
                stream_error = j["error"]["message"].str();
                if (stream_error.empty()) stream_error = data;
            }
        });

        http::Request hr;
        hr.method = "POST";
        hr.url = endpoint("/messages");
        hr.headers = headers();
        hr.headers.emplace_back("Accept", "text/event-stream");
        for (auto& h : req.extra_headers) hr.headers.push_back(h);
        if (oauth()) hr.user_agent = claude::user_agent();
        // Written as it goes: a long chat's request is a few MB, which the
        // chat agent has once.
        body_with_list(hr, std::move(body), "messages", msgs->size(), [msgs](size_t i, const ItemSink& put) { put((*msgs)[i]); });
        hr.timeout_sec = cfg_.timeout_sec;
        hr.low_speed_time_sec = cfg_.idle_timeout_sec;
        hr.cancel = cancel;
        hr.on_data = [&](const char* d, size_t n) { sse.feed(d, n); return !(cancel && cancel->load()); };

        http::Response r = http::perform(hr);
        sse.finish();
        res.http_status = r.status;
        res.sent_bytes = hr.body_size;
        res.sent_at = r.sent_at;

        if (r.cancelled || (cancel && cancel->load())) {
            res.error = "cancelled";
            res.finish_reason = "cancelled";
        } else if (!r.error.empty() && r.status == 0) {
            res.error = "Network error: " + r.error;
            res.retryable = true;
        } else if (r.status < 200 || r.status >= 300) {
            res.error = extract_error_message(r.body, r.status);
            res.retryable = r.status == 429 || r.status >= 500 || r.status == 529 || r.status == 408;
            res.context_overflow = looks_like_context_overflow(res.error);
        } else if (!stream_error.empty()) {
            res.error = stream_error;
            res.retryable = contains(to_lower(stream_error), "overloaded");
            res.context_overflow = looks_like_context_overflow(res.error);
        } else if (!r.error.empty() && !stopped) {
            res.error = "Connection lost: " + r.error;
            res.retryable = true;
        }

        for (auto& kv : blocks) {
            if (kv.second.type != "tool_use") continue;
            ToolCall tc;
            tc.id = kv.second.id;
            tc.name = kv.second.name;
            tc.arguments = kv.second.json.empty() ? std::string("{}") : kv.second.json;
            res.tool_calls.push_back(std::move(tc));
        }
        if (res.finish_reason.empty()) res.finish_reason = res.tool_calls.empty() ? "stop" : "tool_calls";
        if (!res.error.empty() && res.finish_reason != "cancelled") res.finish_reason = "error";
        return res;
    }

    bool list_models(std::vector<std::string>& out, std::string* err) override {
        http::Request hr;
        hr.url = endpoint("/models?limit=100");
        hr.headers = headers();
        hr.timeout_sec = 20;
        http::Response r = http::perform(hr);
        if (!r.ok()) {
            if (err) *err = r.error.empty() ? extract_error_message(r.body, r.status) : r.error;
            return false;
        }
        Json j = Json::parse_or(r.body);
        for (const auto& m : j["data"].elements()) {
            std::string id = m["id"].str();
            if (!id.empty()) out.push_back(id);
        }
        return true;
    }

private:
    ProviderConfig cfg_;
    std::string session_id_;   // x-claude-code-session-id: stable per provider
};

}  // namespace

std::unique_ptr<Provider> make_provider(const ProviderConfig& cfg) {
    if (cfg.api == "anthropic") return std::make_unique<AnthropicProvider>(cfg);
    if (cfg.api == "openai-responses") return make_responses_provider(cfg);
    return make_openai_provider(cfg);
}

}  // namespace oc::llm
