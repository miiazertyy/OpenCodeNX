// llm_openai.cpp — OpenAI-compatible Chat Completions with streaming tools.
#include <functional>
#include <map>

#include "http.hpp"
#include "llm.hpp"
#include "util.hpp"

namespace oc::llm {

bool looks_like_context_overflow(const std::string& msg) {
    std::string m = to_lower(msg);
    return contains(m, "context length") || contains(m, "context_length") || contains(m, "maximum context") ||
           contains(m, "context window") || contains(m, "too many tokens") || contains(m, "prompt is too long") ||
           contains(m, "input is too long") || contains(m, "reduce the length") || contains(m, "exceeds the limit");
}

std::string extract_error_message(const std::string& body, long status) {
    Json j;
    if (Json::parse(body, j, nullptr, false)) {
        const Json& e = j["error"];
        if (e.is_string()) return e.str();
        if (e.is_object()) {
            std::string m = e["message"].str();
            if (!m.empty()) return m;
        }
        if (j["message"].is_string()) return j["message"].str();
        if (j["detail"].is_string()) return j["detail"].str();
    }
    std::string t = trim(body);
    if (t.size() > 400) t = utf8_truncate(t, 400) + "…";
    if (t.empty()) return "HTTP " + std::to_string(status);
    return "HTTP " + std::to_string(status) + ": " + t;
}

void Request::each_in(size_t unit, const std::function<void(const Message&)>& fn) const {
    size_t h = history ? history_units : 0;
    if (unit >= h) {
        fn(messages[unit - h]);
        return;
    }
    std::vector<Message> made;
    history(unit, made);
    for (const auto& m : made) fn(m);
}

std::vector<Message> all_messages(const Request& req) {
    std::vector<Message> out;
    for (size_t i = 0; i < req.units(); i++) req.each_in(i, [&](const Message& m) { out.push_back(m); });
    return out;
}

void body_with_list(http::Request& hr, Json body, const char* key, size_t units,
                    std::function<void(size_t i, const ItemSink& put)> each) {
    static const char* kHere = "\x01oc:list\x01";
    body[key] = kHere;
    std::string head = body.dump();
    body = Json();
    std::string mark = json_quote(kHere);
    size_t at = head.find(mark);
    struct List {
        std::string head, tail;
        size_t units = 0, n = 0;
        std::function<void(size_t, const ItemSink&)> each;
    };
    auto l = std::make_shared<List>();
    l->tail = head.substr(at + mark.size());
    head.resize(at);
    l->head = std::move(head);
    l->units = units;
    l->each = std::move(each);
    size_t n = 0, size = l->head.size() + 2 + l->tail.size();
    for (size_t i = 0; i < units; i++) l->each(i, [&](const Json& j) { size += j.dump_size() + (n++ ? 1 : 0); });
    hr.body.clear();
    hr.body_size = size;
    // Piece 0 is the head, then one for each unit's items, then the tail.
    hr.body_piece = [l](size_t i, std::string& out) {
        if (i == 0) {
            l->n = 0;
            out = l->head + "[";
        } else if (i <= l->units) {
            l->each(i - 1, [&](const Json& j) {
                if (l->n++) out += ',';
                out += j.dump();
            });
        } else if (i == l->units + 1) {
            out = "]" + l->tail;
        } else {
            return false;
        }
        return true;
    };
}

namespace {

class OpenAIProvider : public Provider {
public:
    explicit OpenAIProvider(ProviderConfig c) : cfg_(std::move(c)) {
        while (!cfg_.base_url.empty() && cfg_.base_url.back() == '/') cfg_.base_url.pop_back();
    }

    std::vector<std::pair<std::string, std::string>> headers() const {
        std::vector<std::pair<std::string, std::string>> h;
        h.emplace_back("Content-Type", "application/json");
        if (!cfg_.api_key.empty()) h.emplace_back("Authorization", "Bearer " + cfg_.api_key);
        for (auto& x : cfg_.headers) h.push_back(x);
        return h;
    }

    static Json message_json(const Message& m) {
        Json j = Json::object();
        switch (m.role) {
            case Role::System:
                j["role"] = "system";
                j["content"] = m.text;
                break;
            case Role::User:
                j["role"] = "user";
                if (m.images.empty()) {
                    j["content"] = m.text;
                } else {
                    Json parts = Json::array();
                    if (!m.text.empty()) {
                        Json t = Json::object();
                        t["type"] = "text";
                        t["text"] = m.text;
                        parts.push_back(t);
                    }
                    for (auto& img : m.images) {
                        Json p = Json::object();
                        p["type"] = "image_url";
                        p["image_url"]["url"] = "data:" + img.mime + ";base64," + img.base64;
                        parts.push_back(p);
                    }
                    j["content"] = parts;
                }
                break;
            case Role::Assistant:
                j["role"] = "assistant";
                if (m.text.empty() && !m.tool_calls.empty()) j["content"] = Json();
                else j["content"] = m.text;
                if (m.send_reasoning && !m.reasoning.empty()) j["reasoning_content"] = m.reasoning;
                if (!m.tool_calls.empty()) {
                    Json calls = Json::array();
                    for (auto& tc : m.tool_calls) {
                        Json c = Json::object();
                        c["id"] = tc.id;
                        c["type"] = "function";
                        c["function"]["name"] = tc.name;
                        c["function"]["arguments"] = tc.arguments.empty() ? std::string("{}") : tc.arguments;
                        calls.push_back(c);
                    }
                    j["tool_calls"] = calls;
                }
                break;
            case Role::Tool:
                j["role"] = "tool";
                j["tool_call_id"] = m.tool_call_id;
                j["content"] = m.text.empty() ? std::string("(no output)") : m.text;
                break;
        }
        return j;
    }

    Result chat(const Request& req, const Callbacks& cb, const std::atomic<bool>* cancel) override {
        Result res;
        Json body = Json::object();
        body["model"] = req.model;
        body["messages"] = Json();   // written in its place below, one at a time
        body["stream"] = true;
        body["stream_options"]["include_usage"] = true;
        if (!req.tools.empty()) {
            Json tools = Json::array();
            for (auto& t : req.tools) {
                Json tj = Json::object();
                tj["type"] = "function";
                tj["function"]["name"] = t.name;
                tj["function"]["description"] = t.description;
                tj["function"]["parameters"] = t.parameters;
                tools.push_back(tj);
            }
            body["tools"] = tools;
        }
        if (req.temperature >= 0) body["temperature"] = req.temperature;
        if (req.top_p >= 0) body["top_p"] = req.top_p;
        if (req.max_tokens > 0) body["max_tokens"] = req.max_tokens;
        if (!req.reasoning_effort.empty()) body["reasoning_effort"] = req.reasoning_effort;
        if (req.extra_body.is_object()) body.merge(req.extra_body);

        struct Pending { std::string id, name, args; };
        std::map<int, Pending> calls;
        bool done = false;
        std::string stream_error;

        http::SseParser sse([&](const std::string&, const std::string& data) {
            if (data == "[DONE]") { done = true; return; }
            Json chunk;
            if (!Json::parse(data, chunk, nullptr, false)) return;
            if (chunk.has("error")) {
                stream_error = extract_error_message(data, 200);
                return;
            }
            const Json& usage = chunk["usage"];
            if (usage.is_object()) {
                res.usage.input = usage["prompt_tokens"].integer(res.usage.input);
                res.usage.output = usage["completion_tokens"].integer(res.usage.output);
                res.usage.reasoning = usage["completion_tokens_details"]["reasoning_tokens"].integer(res.usage.reasoning);
                int64_t cached = usage["prompt_tokens_details"]["cached_tokens"].integer(-1);
                if (cached < 0) cached = usage["prompt_cache_hit_tokens"].integer(0);   // DeepSeek
                res.usage.cache_read = cached;
            }
            const Json& choices = chunk["choices"];
            if (!choices.is_array() || choices.empty()) return;
            const Json& ch = choices[0];
            const Json& delta = ch["delta"];
            std::string content = delta["content"].str();
            if (!content.empty()) {
                res.text += content;
                res.streamed_anything = true;
                if (cb.on_text) cb.on_text(content);
            }
            std::string reasoning = delta["reasoning_content"].str();
            if (reasoning.empty()) reasoning = delta["reasoning"].str();   // OpenRouter, some others
            if (!reasoning.empty()) {
                res.reasoning += reasoning;
                res.streamed_anything = true;
                if (cb.on_reasoning) cb.on_reasoning(reasoning);
            }
            const Json& tcs = delta["tool_calls"];
            if (tcs.is_array()) {
                for (const auto& tc : tcs.elements()) {
                    int idx = (int)tc["index"].integer((int64_t)calls.size());
                    auto it = calls.find(idx);
                    bool fresh = it == calls.end();
                    Pending& p = calls[idx];
                    std::string id = tc["id"].str();
                    std::string name = tc["function"]["name"].str();
                    if (!id.empty()) p.id = id;
                    if (!name.empty()) p.name += name;
                    if (fresh && cb.on_tool_start) cb.on_tool_start(idx, p.id, p.name);
                    std::string args = tc["function"]["arguments"].str();
                    if (!args.empty()) {
                        p.args += args;
                        if (cb.on_tool_delta) cb.on_tool_delta(idx, args);
                    }
                    res.streamed_anything = true;
                }
            }
            std::string fr = ch["finish_reason"].str();
            if (!fr.empty()) res.finish_reason = fr;
        });

        http::Request hr;
        hr.method = "POST";
        hr.url = cfg_.base_url + "/chat/completions";
        hr.headers = headers();
        hr.headers.emplace_back("Accept", "text/event-stream");
        for (auto& h : req.extra_headers) hr.headers.push_back(h);
        bool sys = !req.system.empty();
        body_with_list(hr, std::move(body), "messages", req.units() + sys, [&req, sys](size_t i, const ItemSink& put) {
            if (sys && i == 0) {
                Message m;
                m.role = Role::System;
                m.text = req.system;
                put(message_json(m));
            } else {
                req.each_in(i - sys, [&](const Message& m) { put(message_json(m)); });
            }
        });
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
            res.finish_reason = "cancelled";
            res.error = "cancelled";
        } else if (!r.error.empty() && r.status == 0) {
            res.error = "Network error: " + r.error;
            res.retryable = true;
        } else if (r.status < 200 || r.status >= 300) {
            res.error = extract_error_message(r.body, r.status);
            res.retryable = r.status == 429 || r.status >= 500 || r.status == 408;
            res.context_overflow = looks_like_context_overflow(res.error);
        } else if (!stream_error.empty()) {
            res.error = stream_error;
            res.context_overflow = looks_like_context_overflow(res.error);
            res.retryable = contains(to_lower(stream_error), "overloaded") || contains(to_lower(stream_error), "rate");
        } else if (!r.error.empty() && !done) {
            res.error = "Connection lost: " + r.error;
            res.retryable = true;
        }

        for (auto& kv : calls) {
            ToolCall tc;
            tc.id = kv.second.id.empty() ? new_id("call") : kv.second.id;
            tc.name = kv.second.name;
            tc.arguments = kv.second.args;
            res.tool_calls.push_back(std::move(tc));
        }
        if (res.finish_reason.empty()) res.finish_reason = res.error.empty() ? (res.tool_calls.empty() ? "stop" : "tool_calls") : "error";
        if (!res.error.empty() && res.finish_reason != "cancelled") res.finish_reason = "error";
        return res;
    }

    bool list_models(std::vector<std::string>& out, std::string* err) override {
        http::Request hr;
        hr.url = cfg_.base_url + "/models";
        hr.headers = headers();
        hr.timeout_sec = 20;
        http::Response r = http::perform(hr);
        if (!r.ok()) {
            if (err) *err = r.error.empty() ? extract_error_message(r.body, r.status) : r.error;
            return false;
        }
        Json j;
        if (!Json::parse(r.body, j, nullptr, false)) { if (err) *err = "bad JSON from /models"; return false; }
        const Json& data = j["data"].is_array() ? j["data"] : j["models"];
        for (const auto& m : data.elements()) {
            std::string id = m["id"].str();
            if (id.empty()) id = m["name"].str();
            if (starts_with(id, "models/")) id = id.substr(7);   // Gemini
            if (!id.empty()) out.push_back(id);
        }
        return true;
    }

private:
    ProviderConfig cfg_;
};

}  // namespace

std::unique_ptr<Provider> make_openai_provider(const ProviderConfig& cfg) {
    return std::make_unique<OpenAIProvider>(cfg);
}

}  // namespace oc::llm
