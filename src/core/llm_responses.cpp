// llm_responses.cpp — OpenAI's Responses API (POST /responses) with
// streaming tools. Some models only answer here, among them two of OpenCode
// Zen's free ones; OpenCode uses it for them too.
#include <map>

#include "http.hpp"
#include "llm.hpp"
#include "util.hpp"

namespace oc::llm {

namespace {

class ResponsesProvider : public Provider {
public:
    explicit ResponsesProvider(ProviderConfig c) : cfg_(std::move(c)) {
        while (!cfg_.base_url.empty() && cfg_.base_url.back() == '/') cfg_.base_url.pop_back();
    }

    std::vector<std::pair<std::string, std::string>> headers() const {
        std::vector<std::pair<std::string, std::string>> h;
        h.emplace_back("Content-Type", "application/json");
        if (!cfg_.api_key.empty()) h.emplace_back("Authorization", "Bearer " + cfg_.api_key);
        for (auto& x : cfg_.headers) h.push_back(x);
        return h;
    }

    // Our history in the Responses API's "input" items, a message at a time.
    // A message's input items.
    static void input_items(const Message& m, const ItemSink& put) {
        {
            switch (m.role) {
                case Role::System: {
                    Json j = Json::object();
                    j["role"] = "developer";
                    j["content"] = m.text;
                    put(j);
                    break;
                }
                case Role::User: {
                    Json j = Json::object();
                    j["role"] = "user";
                    Json parts = Json::array();
                    if (!m.text.empty() || m.images.empty()) {
                        Json t = Json::object();
                        t["type"] = "input_text";
                        t["text"] = m.text;
                        parts.push_back(t);
                    }
                    for (const auto& img : m.images) {
                        Json p = Json::object();
                        p["type"] = "input_image";
                        p["image_url"] = "data:" + img.mime + ";base64," + img.base64;
                        parts.push_back(p);
                    }
                    j["content"] = parts;
                    put(j);
                    break;
                }
                case Role::Assistant: {
                    if (!m.text.empty()) {
                        Json j = Json::object();
                        j["role"] = "assistant";
                        j["content"] = m.text;
                        put(j);
                    }
                    for (const auto& tc : m.tool_calls) {
                        Json c = Json::object();
                        c["type"] = "function_call";
                        c["call_id"] = tc.id;
                        c["name"] = tc.name;
                        c["arguments"] = tc.arguments.empty() ? std::string("{}") : tc.arguments;
                        put(c);
                    }
                    break;
                }
                case Role::Tool: {
                    Json o = Json::object();
                    o["type"] = "function_call_output";
                    o["call_id"] = m.tool_call_id;
                    o["output"] = m.text.empty() ? std::string("(no output)") : m.text;
                    put(o);
                    break;
                }
            }
        }
    }

    static Json body_for(const Request& req) {
        Json body = Json::object();
        body["model"] = req.model;
        if (!req.system.empty()) body["instructions"] = req.system;
        body["input"] = Json();   // written in its place when sent, one item at a time
        body["stream"] = true;
        body["store"] = false;   // stateless: the whole history is sent each time
        if (!req.tools.empty()) {
            Json tools = Json::array();
            for (const auto& t : req.tools) {
                Json tj = Json::object();
                tj["type"] = "function";
                tj["name"] = t.name;
                tj["description"] = t.description;
                tj["parameters"] = t.parameters;
                tools.push_back(tj);
            }
            body["tools"] = tools;
        }
        if (req.temperature >= 0) body["temperature"] = req.temperature;
        if (req.top_p >= 0) body["top_p"] = req.top_p;
        if (req.max_tokens > 0) body["max_output_tokens"] = req.max_tokens;
        if (!req.reasoning_effort.empty()) {
            body["reasoning"]["effort"] = req.reasoning_effort;
            body["reasoning"]["summary"] = "auto";
        }
        if (req.extra_body.is_object()) body.merge(req.extra_body);
        return body;
    }

    Result chat(const Request& req, const Callbacks& cb, const std::atomic<bool>* cancel) override {
        Result res;
        Json body = body_for(req);

        struct Pending { int index = 0; std::string id, name, args; };
        std::map<int64_t, Pending> calls;   // by output_index
        bool completed = false;
        std::string stream_error, incomplete;

        auto read_usage = [&](const Json& u) {
            if (!u.is_object()) return;
            res.usage.input = u["input_tokens"].integer(res.usage.input);
            res.usage.output = u["output_tokens"].integer(res.usage.output);
            res.usage.reasoning = u["output_tokens_details"]["reasoning_tokens"].integer(res.usage.reasoning);
            res.usage.cache_read = u["input_tokens_details"]["cached_tokens"].integer(res.usage.cache_read);
        };
        auto start_call = [&](int64_t out_index, const Json& item) {
            if (calls.count(out_index)) return;
            Pending p;
            p.index = (int)calls.size();
            p.id = item["call_id"].str(item["id"].str());
            p.name = item["name"].str();
            p.args = item["arguments"].str();
            calls[out_index] = p;
            res.streamed_anything = true;
            if (cb.on_tool_start) cb.on_tool_start(p.index, p.id, p.name);
            if (!p.args.empty() && cb.on_tool_delta) cb.on_tool_delta(p.index, p.args);
        };

        http::SseParser sse([&](const std::string& event, const std::string& data) {
            Json ev;
            if (!Json::parse(data, ev, nullptr, false)) return;
            std::string type = ev["type"].str(event);
            if (type == "response.output_text.delta") {
                std::string d = ev["delta"].str();
                if (d.empty()) return;
                res.text += d;
                res.streamed_anything = true;
                if (cb.on_text) cb.on_text(d);
            } else if (type == "response.reasoning_summary_text.delta" || type == "response.reasoning_text.delta") {
                std::string d = ev["delta"].str();
                if (d.empty()) return;
                res.reasoning += d;
                res.streamed_anything = true;
                if (cb.on_reasoning) cb.on_reasoning(d);
            } else if (type == "response.reasoning_summary_part.done") {
                // Separate summary paragraphs.
                if (!res.reasoning.empty()) {
                    res.reasoning += "\n\n";
                    if (cb.on_reasoning) cb.on_reasoning("\n\n");
                }
            } else if (type == "response.output_item.added") {
                const Json& item = ev["item"];
                if (item["type"].str() == "function_call") start_call(ev["output_index"].integer(), item);
            } else if (type == "response.function_call_arguments.delta") {
                int64_t oi = ev["output_index"].integer();
                if (!calls.count(oi)) start_call(oi, Json::object());
                std::string d = ev["delta"].str();
                Pending& p = calls[oi];
                p.args += d;
                if (!d.empty() && cb.on_tool_delta) cb.on_tool_delta(p.index, d);
            } else if (type == "response.output_item.done") {
                const Json& item = ev["item"];
                if (item["type"].str() != "function_call") return;
                int64_t oi = ev["output_index"].integer();
                if (!calls.count(oi)) start_call(oi, item);
                Pending& p = calls[oi];
                // The final item carries the whole arguments and the ids.
                if (item["arguments"].is_string()) p.args = item["arguments"].str();
                if (p.id.empty()) p.id = item["call_id"].str(item["id"].str());
                if (p.name.empty()) p.name = item["name"].str();
            } else if (type == "response.completed") {
                completed = true;
                read_usage(ev["response"]["usage"]);
            } else if (type == "response.incomplete") {
                completed = true;
                read_usage(ev["response"]["usage"]);
                incomplete = ev["response"]["incomplete_details"]["reason"].str("incomplete");
            } else if (type == "response.failed") {
                completed = true;
                read_usage(ev["response"]["usage"]);
                const Json& e = ev["response"]["error"];
                stream_error = e["message"].str(e.str("The model failed to answer."));
            } else if (type == "error") {
                std::string m = ev["message"].str();
                if (m.empty()) m = ev["error"]["message"].str();
                stream_error = m.empty() ? extract_error_message(data, 200) : m;
            }
        });

        http::Request hr;
        hr.method = "POST";
        hr.url = cfg_.base_url + "/responses";
        hr.headers = headers();
        hr.headers.emplace_back("Accept", "text/event-stream");
        for (auto& h : req.extra_headers) hr.headers.push_back(h);
        body_with_list(hr, std::move(body), "input", req.units(), [&req](size_t i, const ItemSink& put) {
            req.each_in(i, [&](const Message& m) { input_items(m, put); });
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
        } else if (!completed) {
            res.error = "Connection lost: " + (r.error.empty() ? std::string("the answer ended early") : r.error);
            res.retryable = true;
        }

        for (auto& kv : calls) {
            ToolCall tc;
            tc.id = kv.second.id.empty() ? new_id("call") : kv.second.id;
            tc.name = kv.second.name;
            tc.arguments = kv.second.args;
            res.tool_calls.push_back(std::move(tc));
        }
        if (!res.error.empty()) res.finish_reason = res.finish_reason == "cancelled" ? "cancelled" : "error";
        else if (!res.tool_calls.empty()) res.finish_reason = "tool_calls";
        else if (incomplete == "max_output_tokens") res.finish_reason = "length";
        else res.finish_reason = "stop";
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
        for (const auto& m : j["data"].elements())
            if (!m["id"].str().empty()) out.push_back(m["id"].str());
        return true;
    }

private:
    ProviderConfig cfg_;
};

}  // namespace

std::unique_ptr<Provider> make_responses_provider(const ProviderConfig& cfg) {
    return std::make_unique<ResponsesProvider>(cfg);
}

}  // namespace oc::llm
