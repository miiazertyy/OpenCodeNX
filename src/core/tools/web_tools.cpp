// web_tools.cpp — webfetch and websearch.
#include <algorithm>

#include "../engine.hpp"
#include "../http.hpp"
#include "../util.hpp"
#include "tool.hpp"
#include "tools_internal.hpp"

namespace oc {

namespace {

constexpr size_t kMaxFetch = 5u << 20;

std::string host_pattern(const std::string& url) {
    std::string host = http::url_host(url);
    size_t s = url.find("://");
    std::string scheme = s == std::string::npos ? "https" : url.substr(0, s);
    return host.empty() ? url : scheme + "://" + host + "/*";
}

class WebFetchTool : public Tool {
public:
    std::string name() const override { return "webfetch"; }
    std::string description() const override {
        return "Fetches a URL and returns its content as markdown (default), text or raw html. Use it to read documentation, GitHub "
               "READMEs and release notes, homebrew wikis, or any page the user gives. Max 5 MiB, 30 s default timeout (120 max). "
               "Use github_install / appstore to install homebrew rather than downloading by hand.";
    }
    Json schema() const override {
        return schema_object({{"url", schema_string("The http(s) URL to fetch")},
                              {"format", schema_enum("Output format (default markdown)", {"markdown", "text", "html"})},
                              {"timeout", schema_number("Timeout in seconds (max 120)")}},
                             {"url"});
    }
    std::string title(const Json& in) const override { return in["url"].str(); }
    std::vector<PermissionNeed> permissions(const Json& in, const ToolContext&) const override {
        PermissionNeed n;
        n.action = "webfetch";
        n.resources = {in["url"].str()};
        n.title = "Fetch " + in["url"].str();
        n.always = {host_pattern(in["url"].str())};
        return {n};
    }
    ToolResult execute(const Json& in, ToolContext& ctx) override {
        std::string url = trim(in["url"].str());
        if (!starts_with(url, "http://") && !starts_with(url, "https://")) {
            if (url.find("://") != std::string::npos) return ToolResult::fail("Only http:// and https:// URLs are supported");
            url = "https://" + url;
        }
        std::string format = in["format"].str("markdown");
        http::Request req;
        req.url = url;
        req.timeout_sec = std::clamp<long>((long)in["timeout"].integer(30), 1, 120);
        req.max_body = kMaxFetch;
        req.cancel = ctx.cancel;
        std::string accept = format == "html" ? "text/html;q=1.0, application/xhtml+xml;q=0.9, */*;q=0.1"
                           : format == "text" ? "text/plain;q=1.0, text/markdown;q=0.9, text/html;q=0.8, */*;q=0.1"
                                              : "text/markdown;q=1.0, text/x-markdown;q=0.9, text/plain;q=0.8, text/html;q=0.7, */*;q=0.1";
        req.headers = {{"Accept", accept}, {"Accept-Language", "en-US,en;q=0.9"}};
        http::Response res = http::perform(req);
        if (res.cancelled) return ToolResult::fail("Cancelled");
        if (!res.error.empty()) return ToolResult::fail("Request failed: " + res.error);
        if (res.status < 200 || res.status >= 300)
            return ToolResult::fail("Request failed with status " + std::to_string(res.status) + ":\n" + utf8_truncate(html_to_text(res.body), 2000));
        std::string ctype = to_lower(res.header("content-type"));
        ToolResult r;
        r.title = url + " (" + (ctype.empty() ? "unknown" : ctype.substr(0, ctype.find(';'))) + ")";
        if (starts_with(ctype, "image/")) {
            bool vision = ctx.engine && ctx.engine->model_supports_images(ctx.session_id);
            if (vision && res.body.size() < 8u << 20) {
                r.images.push_back({ctype.substr(0, ctype.find(';')), base64_encode(res.body)});
                r.output = "Image fetched: " + url + " (" + human_bytes(res.body.size()) + ")";
            } else r.output = url + " is an image (" + human_bytes(res.body.size()) + ")";
            return r;
        }
        bool html = contains(ctype, "html") || (ctype.empty() && icontains(res.body.substr(0, 512), "<html"));
        if (!html && vfs_looks_binary(res.body))
            return ToolResult::fail("The response is binary (" + (ctype.empty() ? std::string("unknown type") : ctype) + ", " +
                                    human_bytes(res.body.size()) + "). Use the shell's curl -o to download files.");
        std::string body = utf8_sanitize(res.body);
        if (html) {
            std::string page_title = html_title(body);
            if (format == "markdown") body = html_to_markdown(body, url);
            else if (format == "text") body = html_to_text(body);
            if (!page_title.empty() && format != "html") body = "# " + page_title + "\n\n" + body;
        }
        size_t max_bytes = ctx.engine ? (size_t)ctx.engine->config().tool_max_bytes * 2 : 100 * 1024;
        bool cut = false;
        r.output = truncate_output(body, max_bytes, 4000, ctx.engine ? ctx.engine->tool_output_path(ctx.call_id) : "", &cut);
        r.metadata["status"] = (double)res.status;
        r.metadata["content_type"] = ctype;
        r.metadata["bytes"] = (double)res.body.size();
        r.metadata["truncated"] = cut;
        return r;
    }

private:
    static bool vfs_looks_binary(const std::string& s) {
        size_t n = std::min<size_t>(s.size(), 4096);
        size_t bad = 0;
        for (size_t i = 0; i < n; i++) {
            unsigned char c = (unsigned char)s[i];
            if (c == 0) return true;
            if (c < 8 || (c > 13 && c < 32)) bad++;
        }
        return n > 0 && bad * 10 > n;
    }
};

// ─────────────────────────────── websearch ───────────────────────────────

struct SearchHit {
    std::string title, url, snippet;
};

std::string url_decode(const std::string& s) {
    std::string out;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '%' && i + 2 < s.size() && isxdigit((unsigned char)s[i + 1]) && isxdigit((unsigned char)s[i + 2])) {
            out += (char)std::stoi(s.substr(i + 1, 2), nullptr, 16);
            i += 2;
        } else if (s[i] == '+') out += ' ';
        else out += s[i];
    }
    return out;
}

std::string strip_tags(const std::string& html) {
    std::string out;
    bool in_tag = false;
    for (char c : html) {
        if (c == '<') in_tag = true;
        else if (c == '>') in_tag = false;
        else if (!in_tag) out += c;
    }
    return trim(html_unescape(out));
}

// DuckDuckGo's HTML endpoint (no key). Result links look like
// <a class="result__a" href="//duckduckgo.com/l/?uddg=https%3A%2F%2F...">Title</a>
bool search_duckduckgo(const std::string& query, size_t limit, const std::atomic<bool>* cancel, std::vector<SearchHit>& out,
                       std::string& err) {
    http::Request req;
    req.method = "POST";
    req.url = "https://html.duckduckgo.com/html/";
    req.body = "q=" + http::url_encode(query) + "&kl=wt-wt";
    req.headers = {{"Content-Type", "application/x-www-form-urlencoded"}, {"Accept", "text/html"}};
    req.timeout_sec = 25;
    req.cancel = cancel;
    http::Response res = http::perform(req);
    if (!res.ok()) {
        err = res.error.empty() ? "DuckDuckGo returned status " + std::to_string(res.status) : res.error;
        return false;
    }
    const std::string& b = res.body;
    size_t pos = 0;
    while (out.size() < limit) {
        size_t a = b.find("result__a", pos);
        if (a == std::string::npos) break;
        size_t tag_start = b.rfind("<a", a);
        size_t href = b.find("href=\"", tag_start);
        size_t gt = b.find('>', a);
        if (href == std::string::npos || gt == std::string::npos || href > gt) { pos = a + 9; continue; }
        size_t href_end = b.find('"', href + 6);
        std::string link = html_unescape(b.substr(href + 6, href_end - href - 6));
        size_t close = b.find("</a>", gt);
        std::string title = strip_tags(b.substr(gt + 1, close - gt - 1));
        size_t ud = link.find("uddg=");
        if (ud != std::string::npos) {
            std::string enc = link.substr(ud + 5);
            size_t amp = enc.find('&');
            if (amp != std::string::npos) enc = enc.substr(0, amp);
            link = url_decode(enc);
        } else if (starts_with(link, "//")) link = "https:" + link;
        std::string snippet;
        size_t sn = b.find("result__snippet", close);
        size_t next = b.find("result__a", close);
        if (sn != std::string::npos && (next == std::string::npos || sn < next)) {
            size_t sgt = b.find('>', sn);
            size_t send = b.find("</a>", sgt);
            if (send == std::string::npos) send = b.find("</div>", sgt);
            if (sgt != std::string::npos && send != std::string::npos) snippet = strip_tags(b.substr(sgt + 1, send - sgt - 1));
        }
        pos = close == std::string::npos ? a + 9 : close;
        if (contains(link, "duckduckgo.com/y.js")) continue;   // ads
        out.push_back({title, link, snippet});
    }
    if (out.empty()) {
        err = contains(b, "anomaly") ? "DuckDuckGo asked for a captcha" : "no results";
        return false;
    }
    return true;
}

// Exa's public MCP endpoint (the same keyless search opencode uses).
bool search_exa(const std::string& query, size_t limit, const std::atomic<bool>* cancel, std::string& text, std::string& err) {
    Json body = Json::object();
    body["jsonrpc"] = "2.0";
    body["id"] = 1;
    body["method"] = "tools/call";
    body["params"]["name"] = "web_search_exa";
    body["params"]["arguments"]["query"] = query;
    body["params"]["arguments"]["type"] = "auto";
    body["params"]["arguments"]["numResults"] = (double)limit;
    body["params"]["arguments"]["livecrawl"] = "fallback";
    body["params"]["arguments"]["contextMaxCharacters"] = 10000;
    http::Request req;
    req.method = "POST";
    req.url = "https://mcp.exa.ai/mcp";
    req.body = body.dump();
    req.headers = {{"Content-Type", "application/json"}, {"Accept", "application/json, text/event-stream"}};
    req.timeout_sec = 30;
    req.cancel = cancel;
    http::Response res = http::perform(req);
    if (!res.ok()) {
        err = res.error.empty() ? "Exa returned status " + std::to_string(res.status) : res.error;
        return false;
    }
    auto take = [&](const Json& j) {
        for (const auto& c : j["result"]["content"].elements())
            if (c["type"].str() == "text") text += c["text"].str();
        if (j["error"].is_object()) err = j["error"]["message"].str();
    };
    Json j;
    if (Json::parse(res.body, j, nullptr, false)) take(j);
    else {
        for (const auto& line : split_lines(res.body)) {
            if (!starts_with(line, "data:")) continue;
            Json d;
            if (Json::parse(trim(line.substr(5)), d, nullptr, false)) take(d);
        }
    }
    if (text.empty()) {
        if (err.empty()) err = "no results";
        return false;
    }
    return true;
}

bool search_brave(const std::string& query, size_t limit, const std::string& key, const std::atomic<bool>* cancel, std::vector<SearchHit>& out,
                  std::string& err) {
    http::Request req;
    req.url = "https://api.search.brave.com/res/v1/web/search?q=" + http::url_encode(query) + "&count=" + std::to_string(limit);
    req.headers = {{"Accept", "application/json"}, {"X-Subscription-Token", key}};
    req.timeout_sec = 25;
    req.cancel = cancel;
    http::Response res = http::perform(req);
    if (!res.ok()) { err = res.error.empty() ? "Brave returned status " + std::to_string(res.status) : res.error; return false; }
    Json j = Json::parse_or(res.body);
    for (const auto& r : j["web"]["results"].elements())
        out.push_back({strip_tags(r["title"].str()), r["url"].str(), strip_tags(r["description"].str())});
    if (out.empty()) { err = "no results"; return false; }
    return true;
}

bool search_tavily(const std::string& query, size_t limit, const std::string& key, const std::atomic<bool>* cancel, std::vector<SearchHit>& out,
                   std::string& err) {
    Json body = Json::object();
    body["query"] = query;
    body["max_results"] = (double)limit;
    http::Request req;
    req.method = "POST";
    req.url = "https://api.tavily.com/search";
    req.body = body.dump();
    req.headers = {{"Content-Type", "application/json"}, {"Authorization", "Bearer " + key}};
    req.timeout_sec = 30;
    req.cancel = cancel;
    http::Response res = http::perform(req);
    if (!res.ok()) { err = res.error.empty() ? "Tavily returned status " + std::to_string(res.status) : res.error; return false; }
    Json j = Json::parse_or(res.body);
    for (const auto& r : j["results"].elements()) out.push_back({r["title"].str(), r["url"].str(), r["content"].str()});
    if (out.empty()) { err = "no results"; return false; }
    return true;
}

class WebSearchTool : public Tool {
public:
    std::string name() const override { return "websearch"; }
    std::string description() const override {
        return "Searches the web and returns titles, URLs and snippets. Use it for current information: latest firmware/Atmosphère "
               "compatibility, homebrew releases, error codes, guides. Then use webfetch to read a result. Results may be out of date; "
               "today's date is " + local_time_string(now_ms()).substr(0, 10) + ".";
    }
    Json schema() const override {
        return schema_object({{"query", schema_string("The search query")},
                              {"numResults", schema_number("Number of results (default 8, max 20)")}},
                             {"query"});
    }
    std::string title(const Json& in) const override { return in["query"].str(); }
    std::vector<PermissionNeed> permissions(const Json& in, const ToolContext&) const override {
        PermissionNeed n;
        n.action = "websearch";
        n.resources = {in["query"].str()};
        n.title = "Search the web: " + in["query"].str();
        n.always = {"*"};
        return {n};
    }
    ToolResult execute(const Json& in, ToolContext& ctx) override {
        std::string query = trim(in["query"].str());
        if (query.empty()) return ToolResult::fail("query is empty");
        size_t limit = (size_t)std::clamp<int64_t>(in["numResults"].integer(8), 1, 20);
        std::string provider = "auto", key;
        if (ctx.engine) {
            const Json& ws = ctx.engine->config().raw["websearch"];
            provider = ws["provider"].str("auto");
            key = ws["api_key"].str();
        }
        std::vector<std::string> order;
        if (provider == "auto") order = {"exa", "duckduckgo"};
        else order = {provider};
        std::vector<std::string> errors;
        ToolResult r;
        r.title = query;
        for (const auto& p : order) {
            std::vector<SearchHit> hits;
            std::string err, text;
            bool ok = false;
            if (p == "exa") {
                ok = search_exa(query, limit, ctx.cancel, text, err);
                if (ok) {
                    bool cut = false;
                    r.output = truncate_output(text, 60 * 1024, 3000, "", &cut);
                    r.metadata["provider"] = "exa";
                    return r;
                }
            } else if (p == "duckduckgo" || p == "ddg") ok = search_duckduckgo(query, limit, ctx.cancel, hits, err);
            else if (p == "brave") ok = search_brave(query, limit, key, ctx.cancel, hits, err);
            else if (p == "tavily") ok = search_tavily(query, limit, key, ctx.cancel, hits, err);
            else err = "unknown provider";
            if (ok) {
                std::string out = "Search results for \"" + query + "\":\n";
                int i = 1;
                for (const auto& h : hits) {
                    out += "\n" + std::to_string(i++) + ". " + h.title + "\n   " + h.url + "\n";
                    if (!h.snippet.empty()) out += "   " + h.snippet + "\n";
                }
                r.output = out;
                r.metadata["provider"] = p;
                r.metadata["count"] = (double)hits.size();
                return r;
            }
            errors.push_back(p + ": " + err);
            if (ctx.cancelled()) break;
        }
        return ToolResult::fail("Web search failed (" + join(errors, "; ") + ")");
    }
};

}  // namespace

void register_web_tools(ToolRegistry& reg) {
    reg.add(std::make_unique<WebFetchTool>());
    reg.add(std::make_unique<WebSearchTool>());
}

}  // namespace oc
