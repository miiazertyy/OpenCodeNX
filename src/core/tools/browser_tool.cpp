// browser_tool.cpp — the browser tool: web pages run in the console browser
// (romfs/js/browser, on QuickJS), read as snapshots in which every element the
// agent can use has a ref, and used as a person would use them: links,
// buttons, typing, forms, keys, tabs and history. Each chat session has a
// browser of its own; each page gets a fresh JavaScript context.
#include <algorithm>
#include <chrono>
#include <map>
#include <memory>
#include <mutex>

#include "../../third_party/quickjs/quickjs.h"
#include "../engine.hpp"
#include "../http.hpp"
#include "../nxsh.hpp"
#include "../runner.hpp"
#include "../updater.hpp"
#include "../../platform/platform.hpp"
#ifndef __SWITCH__
#include "../screenshot.hpp"
#endif
#include "../util.hpp"
#include "../vfs.hpp"
#include "../zip.hpp"
#include "tool.hpp"
#include "tools_internal.hpp"

namespace oc {
namespace {

using Clock = std::chrono::steady_clock;

std::string to_upper(std::string s) {
    for (auto& c : s) c = (char)toupper((unsigned char)c);
    return s;
}

const char* const kEngineFiles[] = {"url", "dom", "html", "css", "window", "render"};
constexpr int kMaxTabs = 6;
constexpr int kMaxBrowsers = 3;
constexpr int kMaxRequests = 400;   // per call: a page's scripts, styles and fetches

// OCNX_BROWSER_TRACE=1 prints how long each stage of a page takes (host builds).
void trace(const char* what, Clock::time_point& t0) {
    static const bool on = getenv("OCNX_BROWSER_TRACE") != nullptr;
    if (!on) return;
    auto now = Clock::now();
    fprintf(stderr, "[browser] %s: %lld ms\n", what, (long long)std::chrono::duration_cast<std::chrono::milliseconds>(now - t0).count());
    t0 = now;
}

std::string user_agent() {
    return std::string("Mozilla/5.0 (Nintendo Switch; ARM64) OpenCodeNX/") + updater::current_version() + " (console browser)";
}

// ─── The engine's bytecode, compiled once ────────────────────────────────────

struct EngineCode {
    std::mutex mu;
    std::vector<std::string> files;   // bytecode, one per engine file
    std::string error;
};
EngineCode& engine_code() {
    static EngineCode c;
    return c;
}

std::string js_str(JSContext* ctx, JSValueConst v) {
    size_t n = 0;
    const char* s = JS_ToCStringLen(ctx, &n, v);
    if (!s) {
        JS_FreeValue(ctx, JS_GetException(ctx));
        return "";
    }
    std::string r(s, n);
    JS_FreeCString(ctx, s);
    return r;
}

// The pending exception as "Error: message" (and the first lines of its stack).
std::string js_error(JSContext* ctx) {
    JSValue e = JS_GetException(ctx);
    std::string s = js_str(ctx, e);
    if (JS_IsObject(e)) {
        JSValue st = JS_GetPropertyStr(ctx, e, "stack");
        std::string stack = JS_IsString(st) ? js_str(ctx, st) : "";
        JS_FreeValue(ctx, st);
        if (!stack.empty()) {
            auto lines = split_lines(stack);
            if (lines.size() > 4) lines.resize(4);
            s += "\n" + join(lines, "\n");
        }
    }
    JS_FreeValue(ctx, e);
    return s;
}

bool load_engine_code(JSContext* ctx, std::string& err) {
    EngineCode& c = engine_code();
    std::lock_guard<std::mutex> l(c.mu);
    if (!c.files.empty()) return true;
    if (!c.error.empty()) { err = c.error; return false; }
    std::vector<std::string> out;
    for (const char* f : kEngineFiles) {
        std::string src, name = std::string("romfs:/js/browser/") + f + ".js";
        if (!zip::read_bundled(name, src)) { err = c.error = "the browser engine is missing (" + name + ")"; return false; }
        JSValue fn = JS_Eval(ctx, src.data(), src.size(), name.c_str(), JS_EVAL_TYPE_GLOBAL | JS_EVAL_FLAG_COMPILE_ONLY);
        if (JS_IsException(fn)) { err = c.error = "the browser engine does not compile: " + js_error(ctx); return false; }
        size_t len = 0;
        uint8_t* buf = JS_WriteObject(ctx, &len, fn, JS_WRITE_OBJ_BYTECODE);
        JS_FreeValue(ctx, fn);
        if (!buf) { err = "out of memory"; JS_FreeValue(ctx, JS_GetException(ctx)); return false; }
        out.emplace_back((const char*)buf, len);
        js_free(ctx, buf);
    }
    c.files = std::move(out);
    return true;
}

// ─── Browsers, tabs and history ──────────────────────────────────────────────

struct HistEntry {
    std::string url, method = "GET", body, content_type;
};

struct Tab {
    int id = 0;
    JSContext* ctx = nullptr;
    std::vector<HistEntry> hist;
    int index = -1;
    int ref_base = 0;
    std::string url;
    long status = 0;
};

struct Rejection {
    JSContext* ctx;
    JSValue promise, reason;
};

struct Browser {
    std::mutex mu;
    JSRuntime* rt = nullptr;
    std::vector<std::unique_ptr<Tab>> tabs;
    int current = -1;
    int next_tab = 1;
    std::vector<std::string> cookies;   // the Netscape cookie-file lines
    std::map<std::string, std::string> storage[2];   // localStorage, sessionStorage: origin -> JSON
    Clock::time_point used = Clock::now();
    // During a call:
    ToolContext* call = nullptr;
    Clock::time_point deadline;
    int requests = 0;
    std::vector<std::string> asked_ok;   // URLs allowed during this call
    std::string refused;                 // a request the user refused
    std::vector<Rejection> rejections;

    ~Browser() {
        for (auto& t : tabs)
            if (t->ctx) JS_FreeContext(t->ctx);
        tabs.clear();
        for (auto& r : rejections) {
            JS_FreeValue(r.ctx, r.promise);
            JS_FreeValue(r.ctx, r.reason);
        }
        if (rt) JS_FreeRuntime(rt);
    }
    Tab* tab() { return current >= 0 && current < (int)tabs.size() ? tabs[current].get() : nullptr; }
    bool out_of_time() const { return Clock::now() > deadline || (call && call->cancelled()); }
};

std::mutex g_mu;
std::map<std::string, std::shared_ptr<Browser>> g_browsers;

char* module_normalize(JSContext* ctx, const char* base, const char* name, void*);
JSModuleDef* module_loader(JSContext* ctx, const char* name, void*);

int interrupt(JSRuntime*, void* opaque) {
    Browser* b = (Browser*)opaque;
    return b && b->call && b->out_of_time() ? 1 : 0;
}

void track_rejection(JSContext* ctx, JSValueConst promise, JSValueConst reason, JS_BOOL handled, void* opaque) {
    Browser* b = (Browser*)opaque;
    if (handled) {
        for (size_t i = 0; i < b->rejections.size(); i++)
            if (JS_VALUE_GET_PTR(b->rejections[i].promise) == JS_VALUE_GET_PTR(promise)) {
                JS_FreeValue(ctx, b->rejections[i].promise);
                JS_FreeValue(ctx, b->rejections[i].reason);
                b->rejections.erase(b->rejections.begin() + (long)i);
                return;
            }
        return;
    }
    b->rejections.push_back({ctx, JS_DupValue(ctx, promise), JS_DupValue(ctx, reason)});
}

std::shared_ptr<Browser> browser_for(const std::string& session, bool create) {
    std::lock_guard<std::mutex> l(g_mu);
    auto it = g_browsers.find(session);
    if (it != g_browsers.end()) return it->second;
    if (!create) return nullptr;
    // A few browsers at most: the one used longest ago goes.
    while ((int)g_browsers.size() >= kMaxBrowsers) {
        auto old = g_browsers.begin();
        for (auto i = g_browsers.begin(); i != g_browsers.end(); ++i)
            if (i->second->used < old->second->used) old = i;
        g_browsers.erase(old);
    }
    auto b = std::make_shared<Browser>();
    b->rt = JS_NewRuntime();
    if (!b->rt) return nullptr;
    JS_SetMemoryLimit(b->rt, 96u << 20);
    JS_SetMaxStackSize(b->rt, 512u << 10);
    JS_SetInterruptHandler(b->rt, interrupt, b.get());
    JS_SetHostPromiseRejectionTracker(b->rt, track_rejection, b.get());
    JS_SetModuleLoaderFunc(b->rt, module_normalize, module_loader, nullptr);
    g_browsers[session] = b;
    return b;
}

std::string scheme_host(const std::string& url) {
    size_t s = url.find("://");
    return (s == std::string::npos ? "https" : url.substr(0, s)) + "://" + http::url_host(url);
}

std::string origin_of(const std::string& url) {
    size_t s = url.find("://");
    if (s == std::string::npos) return "null";
    size_t e = url.find_first_of("/?#", s + 3);
    return url.substr(0, e);
}

// Asks for a permission the page needs while it runs: a navigation to
// another site, a form that posts, a script that sends data.
bool allowed(Browser& b, const std::string& action, const std::string& url, const std::string& what) {
    std::string key = action + " " + (action == "webfetch_post" && what.rfind("The page", 0) == 0 ? scheme_host(url) : url);
    if (std::find(b.asked_ok.begin(), b.asked_ok.end(), key) != b.asked_ok.end()) return true;
    if (!b.call || !b.call->ask) return true;
    PermissionNeed n;
    n.action = action;
    n.resources = {url};
    n.title = what;
    n.always = {scheme_host(url) + "/*"};
    std::string why;
    if (!b.call->ask(n, &why)) {
        b.refused = what + (why.empty() ? "" : " (" + why + ")");
        return false;
    }
    b.asked_ok.push_back(key);
    return true;
}

// ─── Text in the page's charset ──────────────────────────────────────────────

std::string latin1_to_utf8(const std::string& s) {
    static const uint16_t cp1252[32] = {0x20AC, 0x81, 0x201A, 0x192, 0x201E, 0x2026, 0x2020, 0x2021, 0x2C6, 0x2030, 0x160, 0x2039, 0x152, 0x8D, 0x17D, 0x8F,
                                        0x90, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0x2DC, 0x2122, 0x161, 0x203A, 0x153, 0x9D, 0x17E, 0x178};
    std::string out;
    out.reserve(s.size() + s.size() / 8);
    for (unsigned char c : s) {
        uint32_t cp = c >= 0x80 && c < 0xA0 ? cp1252[c - 0x80] : c;
        if (cp < 0x80) out += (char)cp;
        else if (cp < 0x800) { out += (char)(0xC0 | (cp >> 6)); out += (char)(0x80 | (cp & 0x3F)); }
        else { out += (char)(0xE0 | (cp >> 12)); out += (char)(0x80 | ((cp >> 6) & 0x3F)); out += (char)(0x80 | (cp & 0x3F)); }
    }
    return out;
}

std::string charset_of(const std::string& ctype, const std::string& body) {
    std::string ct = to_lower(ctype);
    size_t p = ct.find("charset=");
    if (p != std::string::npos) {
        std::string v = trim(ct.substr(p + 8, ct.find(';', p) - p - 8));
        v.erase(std::remove(v.begin(), v.end(), '"'), v.end());
        v.erase(std::remove(v.begin(), v.end(), '\''), v.end());
        return v;
    }
    if (ct.find("html") == std::string::npos && !ct.empty()) return "";
    std::string head = to_lower(body.substr(0, 2048));
    p = head.find("charset=");
    if (p == std::string::npos) return "";
    size_t s = p + 8;
    while (s < head.size() && (head[s] == '"' || head[s] == '\'')) s++;
    size_t e = s;
    while (e < head.size() && (isalnum((unsigned char)head[e]) || head[e] == '-' || head[e] == '_')) e++;
    return head.substr(s, e - s);
}

std::string page_text(const std::string& ctype, const std::string& body) {
    std::string cs = charset_of(ctype, body);
    if (cs == "iso-8859-1" || cs == "latin1" || cs == "windows-1252" || cs == "cp1252" || cs == "us-ascii" || cs == "iso-8859-15")
        return latin1_to_utf8(body);
    return utf8_sanitize(body);
}

bool textual(const std::string& ctype) {
    std::string c = to_lower(ctype);
    return c.empty() || starts_with(c, "text/") || contains(c, "json") || contains(c, "javascript") || contains(c, "ecmascript") ||
           contains(c, "xml") || contains(c, "x-www-form-urlencoded") || contains(c, "svg");
}

// ─── Requests ────────────────────────────────────────────────────────────────

struct Fetched {
    http::Response res;
    std::string url;               // where it ended up
    std::vector<std::string> hops; // "302 https://..."
    std::string error;
};

// One request and its redirects, as a browser makes them: the method turns
// into GET after 301, 302 (from POST) and 303, cookies come and go on the way.
Fetched fetch_url(Browser& b, std::string method, std::string url, std::vector<std::pair<std::string, std::string>> headers,
                  std::string body, bool cookies, bool follow, const std::string& referrer, size_t max_body) {
    Fetched f;
    auto drop = [&](const char* name) {
        headers.erase(std::remove_if(headers.begin(), headers.end(), [&](const auto& h) { return to_lower(h.first) == name; }), headers.end());
    };
    for (int hop = 0;; hop++) {
        if (b.out_of_time()) { f.error = b.call && b.call->cancelled() ? "cancelled" : "out of time"; break; }
        http::Request req;
        req.method = method;
        req.url = url;
        req.headers = headers;
        if (!referrer.empty() && std::none_of(headers.begin(), headers.end(), [](const auto& h) { return to_lower(h.first) == "referer"; }))
            req.headers.emplace_back("Referer", referrer);
        req.body = body;
        req.follow_redirects = false;
        req.user_agent = user_agent();
        long left = (long)std::chrono::duration_cast<std::chrono::seconds>(b.deadline - Clock::now()).count();
        req.timeout_sec = std::clamp<long>(left, 1, 60);
        req.max_body = max_body;
        req.cancel = b.call ? b.call->cancel : nullptr;
        req.cookies = cookies ? &b.cookies : nullptr;
        f.res = http::perform(req);
        f.url = url;
        bool redirect = f.res.status == 301 || f.res.status == 302 || f.res.status == 303 || f.res.status == 307 || f.res.status == 308;
        if (!follow || !redirect || f.res.redirect_url.empty() || !f.res.error.empty()) break;
        if (hop == 15) { f.error = "too many redirects"; break; }
        f.hops.push_back(std::to_string(f.res.status) + " " + f.res.redirect_url);
        if ((f.res.status == 303 && method != "HEAD") || ((f.res.status == 301 || f.res.status == 302) && method == "POST")) {
            method = "GET";
            body.clear();
            drop("content-type");
            drop("content-length");
            drop("origin");
        }
        if (scheme_host(f.res.redirect_url) != scheme_host(url)) drop("authorization");
        url = f.res.redirect_url;
    }
    if (f.error.empty() && !f.res.error.empty() && f.res.status == 0) f.error = f.res.error;
    return f;
}

Browser* browser_of(JSContext* ctx) { return (Browser*)JS_GetContextOpaque(ctx); }

std::string arg(JSContext* ctx, int argc, JSValueConst* argv, int i) {
    return i < argc && !JS_IsUndefined(argv[i]) && !JS_IsNull(argv[i]) ? js_str(ctx, argv[i]) : "";
}

std::string page_url(JSContext* ctx) {
    JSValue g = JS_GetGlobalObject(ctx);
    JSValue nxi = JS_GetPropertyStr(ctx, g, "__nxi");
    JSValue u = JS_GetPropertyStr(ctx, nxi, "url");
    std::string s = js_str(ctx, u);
    JS_FreeValue(ctx, u);
    JS_FreeValue(ctx, nxi);
    JS_FreeValue(ctx, g);
    return s;
}

// __host.request(method, url, headers, body, opts) -> {status, statusText,
// headers, url, redirected, body | raw} or {error}.
JSValue h_request(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    Browser& b = *browser_of(ctx);
    std::string method = to_upper(arg(ctx, argc, argv, 0)), url = arg(ctx, argc, argv, 1);
    JSValue out = JS_NewObject(ctx);
    auto fail = [&](const std::string& e) {
        JS_SetPropertyStr(ctx, out, "error", JS_NewString(ctx, e.c_str()));
        return out;
    };
    if (method.empty()) method = "GET";
    if (!starts_with(url, "http://") && !starts_with(url, "https://")) return fail("unsupported URL");
    if (++b.requests > kMaxRequests) return fail("too many requests for one call");
    std::string from = page_url(ctx);
    if (method != "GET" && method != "HEAD" && method != "OPTIONS" &&
        !allowed(b, "webfetch_post", url, "The page at " + from + " sends " + method + " " + url))
        return fail("refused by the user");
    std::vector<std::pair<std::string, std::string>> headers;
    if (argc > 2 && JS_IsObject(argv[2])) {
        JSPropertyEnum* props = nullptr;
        uint32_t n = 0;
        if (JS_GetOwnPropertyNames(ctx, &props, &n, argv[2], JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) == 0) {
            for (uint32_t i = 0; i < n; i++) {
                JSValue v = JS_GetProperty(ctx, argv[2], props[i].atom);
                const char* k = JS_AtomToCString(ctx, props[i].atom);
                if (k) {
                    std::string key = k, lk = to_lower(k);
                    if (lk != "cookie" && lk != "host" && lk != "content-length" && lk != "user-agent") headers.emplace_back(key, js_str(ctx, v));
                    JS_FreeCString(ctx, k);
                }
                JS_FreeValue(ctx, v);
            }
            JS_FreePropertyEnum(ctx, props, n);
        }
    }
    std::string body;
    if (argc > 3 && !JS_IsUndefined(argv[3]) && !JS_IsNull(argv[3])) {
        size_t len = 0;
        uint8_t* p = JS_GetArrayBuffer(ctx, &len, argv[3]);
        if (p) body.assign((const char*)p, len);
        else {
            JS_FreeValue(ctx, JS_GetException(ctx));
            body = js_str(ctx, argv[3]);
        }
    }
    std::string credentials = "same-origin", redirect = "follow";
    if (argc > 4 && JS_IsObject(argv[4])) {
        JSValue c = JS_GetPropertyStr(ctx, argv[4], "credentials"), r = JS_GetPropertyStr(ctx, argv[4], "redirect");
        if (JS_IsString(c)) credentials = js_str(ctx, c);
        if (JS_IsString(r)) redirect = js_str(ctx, r);
        JS_FreeValue(ctx, c);
        JS_FreeValue(ctx, r);
    }
    if (method != "GET" && method != "HEAD" && std::none_of(headers.begin(), headers.end(), [](const auto& h) { return to_lower(h.first) == "origin"; }))
        headers.emplace_back("Origin", origin_of(from));
    bool cookies = credentials == "include" || (credentials != "omit" && origin_of(url) == origin_of(from));
    if (credentials == "same-origin" && origin_of(url) != origin_of(from)) cookies = true;   // the jar's own rules decide (SameSite is not kept)
    Fetched f = fetch_url(b, method, url, headers, body, cookies, redirect != "manual", from, 16u << 20);
    if (!f.error.empty()) return fail(f.error);
    JS_SetPropertyStr(ctx, out, "status", JS_NewInt32(ctx, (int)f.res.status));
    std::string st = f.res.status_line;
    size_t sp = st.find(' ');
    sp = sp == std::string::npos ? std::string::npos : st.find(' ', sp + 1);
    JS_SetPropertyStr(ctx, out, "statusText", JS_NewString(ctx, sp == std::string::npos ? "" : trim(st.substr(sp + 1)).c_str()));
    JSValue hs = JS_NewObject(ctx);
    std::map<std::string, std::string> merged;
    for (const auto& h : f.res.headers) {
        std::string k = to_lower(h.first);
        if (k == "set-cookie") continue;
        merged[k] = merged.count(k) ? merged[k] + ", " + h.second : h.second;
    }
    for (const auto& h : merged) JS_SetPropertyStr(ctx, hs, h.first.c_str(), JS_NewStringLen(ctx, h.second.data(), h.second.size()));
    JS_SetPropertyStr(ctx, out, "headers", hs);
    JS_SetPropertyStr(ctx, out, "url", JS_NewString(ctx, f.url.c_str()));
    JS_SetPropertyStr(ctx, out, "redirected", JS_NewBool(ctx, !f.hops.empty()));
    std::string ctype = f.res.header("content-type");
    if (textual(ctype)) {
        std::string t = page_text(ctype, f.res.body);
        JS_SetPropertyStr(ctx, out, "body", JS_NewStringLen(ctx, t.data(), t.size()));
    } else {
        JS_SetPropertyStr(ctx, out, "raw", JS_NewArrayBufferCopy(ctx, (const uint8_t*)f.res.body.data(), f.res.body.size()));
        JS_SetPropertyStr(ctx, out, "body", JS_NewString(ctx, ""));
    }
    return out;
}

// __host.evalScript(code, name): a classic script in the page.
JSValue h_eval_script(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    std::string code = arg(ctx, argc, argv, 0), name = arg(ctx, argc, argv, 1);
    if (name.empty()) name = "<script>";
    return JS_Eval(ctx, code.data(), code.size(), name.c_str(), JS_EVAL_TYPE_GLOBAL);
}

// __host.evalModule(code, name): a module script; its imports are fetched.
JSValue h_eval_module(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    std::string code = arg(ctx, argc, argv, 0), name = arg(ctx, argc, argv, 1);
    if (name.empty()) name = page_url(ctx);
    JSValue r = JS_Eval(ctx, code.data(), code.size(), name.c_str(), JS_EVAL_TYPE_MODULE);
    if (JS_IsException(r)) return r;
    JS_FreeValue(ctx, r);   // a promise of the module's evaluation; a failure is reported as a rejection
    return JS_UNDEFINED;
}

char* module_normalize(JSContext* ctx, const char* base, const char* name, void*) {
    JSValue g = JS_GetGlobalObject(ctx);
    JSValue nxi = JS_GetPropertyStr(ctx, g, "__nxi");
    JSValue fn = JS_GetPropertyStr(ctx, nxi, "resolveURL");
    JSValue args[2] = {JS_NewString(ctx, name), JS_NewString(ctx, base)};
    JSValue r = JS_Call(ctx, fn, nxi, 2, args);
    std::string s = JS_IsString(r) ? js_str(ctx, r) : std::string(name);
    if (JS_IsException(r)) JS_FreeValue(ctx, JS_GetException(ctx));
    JS_FreeValue(ctx, r);
    JS_FreeValue(ctx, args[0]);
    JS_FreeValue(ctx, args[1]);
    JS_FreeValue(ctx, fn);
    JS_FreeValue(ctx, nxi);
    JS_FreeValue(ctx, g);
    return js_strdup(ctx, s.c_str());
}

JSModuleDef* module_loader(JSContext* ctx, const char* name, void*) {
    Browser& b = *browser_of(ctx);
    std::string url = name;
    if (!starts_with(url, "http://") && !starts_with(url, "https://")) {
        JS_ThrowReferenceError(ctx, "could not load module '%s'", name);
        return nullptr;
    }
    if (++b.requests > kMaxRequests) {
        JS_ThrowInternalError(ctx, "too many requests for one call");
        return nullptr;
    }
    Fetched f = fetch_url(b, "GET", url, {{"Accept", "*/*"}}, "", true, true, page_url(ctx), 8u << 20);
    if (!f.error.empty() || f.res.status >= 400) {
        JS_ThrowReferenceError(ctx, "could not load module '%s' (%s)", name, f.error.empty() ? std::to_string(f.res.status).c_str() : f.error.c_str());
        return nullptr;
    }
    std::string src = page_text(f.res.header("content-type"), f.res.body);
    JSValue fn = JS_Eval(ctx, src.data(), src.size(), url.c_str(), JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY);
    if (JS_IsException(fn)) return nullptr;
    JSModuleDef* m = (JSModuleDef*)JS_VALUE_GET_PTR(fn);
    JS_FreeValue(ctx, fn);
    return m;
}

JSValue h_storage(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    Browser& b = *browser_of(ctx);
    auto& m = b.storage[arg(ctx, argc, argv, 0) == "session" ? 1 : 0];
    auto it = m.find(arg(ctx, argc, argv, 1));
    return it == m.end() ? JS_NULL : JS_NewStringLen(ctx, it->second.data(), it->second.size());
}

JSValue h_set_storage(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    Browser& b = *browser_of(ctx);
    b.storage[arg(ctx, argc, argv, 0) == "session" ? 1 : 0][arg(ctx, argc, argv, 1)] = arg(ctx, argc, argv, 2);
    return JS_UNDEFINED;
}

JSValue h_jar(JSContext* ctx, JSValueConst, int, JSValueConst*) {
    Browser& b = *browser_of(ctx);
    JSValue a = JS_NewArray(ctx);
    uint32_t i = 0;
    for (const auto& l : b.cookies) JS_SetPropertyUint32(ctx, a, i++, JS_NewStringLen(ctx, l.data(), l.size()));
    return a;
}

JSValue h_set_jar(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    Browser& b = *browser_of(ctx);
    if (argc < 1 || !JS_IsArray(ctx, argv[0])) return JS_UNDEFINED;
    std::vector<std::string> lines;
    JSValue len = JS_GetPropertyStr(ctx, argv[0], "length");
    uint32_t n = 0;
    JS_ToUint32(ctx, &n, len);
    JS_FreeValue(ctx, len);
    for (uint32_t i = 0; i < n && i < 3000; i++) {
        JSValue v = JS_GetPropertyUint32(ctx, argv[0], i);
        lines.push_back(js_str(ctx, v));
        JS_FreeValue(ctx, v);
    }
    b.cookies = std::move(lines);
    return JS_UNDEFINED;
}

// ─── Driving a page ──────────────────────────────────────────────────────────

// __nx.<fn>(args...): the engine's control object. Takes the arguments.
JSValue nx_call(JSContext* ctx, const char* fn, std::vector<JSValue> args = {}) {
    JSValue g = JS_GetGlobalObject(ctx);
    JSValue nx = JS_GetPropertyStr(ctx, g, "__nx");
    JSValue f = JS_GetPropertyStr(ctx, nx, fn);
    JSValue r = JS_Call(ctx, f, nx, (int)args.size(), args.data());
    for (auto& a : args) JS_FreeValue(ctx, a);
    JS_FreeValue(ctx, f);
    JS_FreeValue(ctx, nx);
    JS_FreeValue(ctx, g);
    return r;
}

std::string nx_string(JSContext* ctx, const char* fn, std::vector<JSValue> args = {}, std::string* err = nullptr) {
    JSValue r = nx_call(ctx, fn, std::move(args));
    if (JS_IsException(r)) {
        std::string e = js_error(ctx);
        if (err) *err = e;
        return "";
    }
    std::string s = JS_IsUndefined(r) || JS_IsNull(r) ? "" : js_str(ctx, r);
    JS_FreeValue(ctx, r);
    return s;
}

bool nx_bool(JSContext* ctx, const char* fn, std::vector<JSValue> args = {}) {
    JSValue r = nx_call(ctx, fn, std::move(args));
    if (JS_IsException(r)) { JS_FreeValue(ctx, JS_GetException(ctx)); return false; }
    bool v = JS_ToBool(ctx, r) > 0;
    JS_FreeValue(ctx, r);
    return v;
}

double nx_number(JSContext* ctx, const char* fn) {
    JSValue r = nx_call(ctx, fn);
    double d = 0;
    if (JS_IsException(r)) JS_FreeValue(ctx, JS_GetException(ctx));
    else JS_ToFloat64(ctx, &d, r);
    JS_FreeValue(ctx, r);
    return d;
}

JSValue json_value(JSContext* ctx, const Json& j) {
    std::string s = j.dump();
    return JS_ParseJSON(ctx, s.c_str(), s.size(), "<json>");
}

// Promise jobs until none are left, then the rejections nobody handled.
void run_jobs(Browser& b, JSContext* ctx) {
    for (int i = 0; i < 200000 && JS_IsJobPending(b.rt); i++) {
        JSContext* c2 = nullptr;
        if (JS_ExecutePendingJob(b.rt, &c2) < 0) {
            JSValue e = JS_GetException(c2 ? c2 : ctx);
            if (c2 == ctx) {
                JSValue g = JS_GetGlobalObject(ctx), nxi = JS_GetPropertyStr(ctx, g, "__nxi"), f = JS_GetPropertyStr(ctx, nxi, "reportError");
                JSValue r = JS_Call(ctx, f, nxi, 1, &e);
                JS_FreeValue(ctx, r);
                JS_FreeValue(ctx, f);
                JS_FreeValue(ctx, nxi);
                JS_FreeValue(ctx, g);
            }
            JS_FreeValue(c2 ? c2 : ctx, e);
            if (b.out_of_time()) break;
        }
    }
    auto rs = std::move(b.rejections);
    b.rejections.clear();
    for (auto& r : rs) {
        if (r.ctx == ctx) {
            JSValue g = JS_GetGlobalObject(ctx), nxi = JS_GetPropertyStr(ctx, g, "__nxi"), f = JS_GetPropertyStr(ctx, nxi, "rejection");
            if (JS_IsFunction(ctx, f)) {
                JSValue v = JS_Call(ctx, f, nxi, 1, &r.reason);
                if (JS_IsException(v)) JS_FreeValue(ctx, JS_GetException(ctx));
                JS_FreeValue(ctx, v);
            }
            JS_FreeValue(ctx, f);
            JS_FreeValue(ctx, nxi);
            JS_FreeValue(ctx, g);
        }
        JS_FreeValue(r.ctx, r.promise);
        JS_FreeValue(r.ctx, r.reason);
    }
}

// Runs the page until it settles: the load's steps, promise jobs, and the
// timers due within `horizon` milliseconds of the page's clock (which jumps
// ahead rather than waiting). Stops early at a navigation, which it returns,
// or when `until` holds.
Json settle(Browser& b, Tab& t, double horizon, const std::function<bool()>& until = nullptr) {
    JSContext* ctx = t.ctx;
    auto nav = [&]() -> Json {
        std::string s = nx_string(ctx, "takeNav");
        Json j;
        if (!s.empty() && Json::parse(s, j, nullptr, false)) return j;
        return Json();
    };
    run_jobs(b, ctx);
    for (int i = 0; i < 5000 && !b.out_of_time(); i++) {
        bool more = nx_bool(ctx, "step");
        run_jobs(b, ctx);
        Json n = nav();
        if (n.is_object()) return n;
        if (!more) break;
    }
    double end = nx_number(ctx, "now") + horizon;
    Clock::time_point stop = std::min(b.deadline, Clock::now() + std::chrono::seconds(8));
    int ticks = 0;
    for (; ticks < 20000; ticks++) {
        if (until && until()) break;
        if (Clock::now() > stop || (b.call && b.call->cancelled())) break;
        if (!nx_bool(ctx, "tick", {JS_NewFloat64(ctx, end)})) break;
        run_jobs(b, ctx);
        Json n = nav();
        if (n.is_object()) return n;
    }
    if (getenv("OCNX_BROWSER_TRACE")) fprintf(stderr, "[browser] %d timers ran; the page's clock is at %.0f ms\n", ticks, nx_number(ctx, "now"));
    return Json();
}

std::string engine_error;

// A fresh context with the engine loaded, for one page.
JSContext* new_page(Browser& b, std::string& err) {
    JSContext* ctx = JS_NewContext(b.rt);
    if (!ctx) { err = "out of memory"; return nullptr; }
    JS_SetContextOpaque(ctx, &b);
    if (!load_engine_code(ctx, err)) { JS_FreeContext(ctx); return nullptr; }
    JSValue g = JS_GetGlobalObject(ctx);
    JSValue nxi = JS_NewObject(ctx);
    std::string ua = user_agent();
    JS_SetPropertyStr(ctx, nxi, "userAgent", JS_NewString(ctx, ua.c_str()));
    JSValue host = JS_NewObject(ctx);
    struct Fn { const char* name; JSCFunction* fn; int len; };
    static const Fn fns[] = {{"request", h_request, 5}, {"evalScript", h_eval_script, 2}, {"evalModule", h_eval_module, 2},
                             {"storage", h_storage, 2}, {"setStorage", h_set_storage, 3}, {"jar", h_jar, 0}, {"setJar", h_set_jar, 1}};
    for (const auto& f : fns) JS_SetPropertyStr(ctx, host, f.name, JS_NewCFunction(ctx, f.fn, f.name, f.len));
    JS_SetPropertyStr(ctx, g, "__nxi", nxi);
    JS_SetPropertyStr(ctx, g, "__host", host);
    JS_FreeValue(ctx, g);
    for (const auto& code : engine_code().files) {
        JSValue fn = JS_ReadObject(ctx, (const uint8_t*)code.data(), code.size(), JS_READ_OBJ_BYTECODE);
        JSValue r = JS_IsException(fn) ? fn : JS_EvalFunction(ctx, fn);
        if (JS_IsException(r)) {
            err = "the browser engine failed to start: " + js_error(ctx);
            JS_FreeContext(ctx);
            return nullptr;
        }
        JS_FreeValue(ctx, r);
    }
    run_jobs(b, ctx);
    return ctx;
}

struct Nav {
    std::string url, method = "GET", body, content_type, target;
    int history = 0;
    bool reload = false, replace = false;
};

Nav nav_from(const Json& j) {
    Nav n;
    n.url = j["url"].str();
    n.method = to_upper(j["method"].str("GET"));
    n.body = j["body"].str();
    if (j.has("body64")) n.body = base64_decode(j["body64"].str());
    n.content_type = j["contentType"].str(j["enctype"].str());
    n.target = j["target"].str();
    n.history = (int)j["history"].integer(0);
    n.reload = j["reload"].boolean();
    n.replace = j["replace"].boolean();
    return n;
}

// Loads a page in the tab: fetch, a new context, the engine's load, and the
// page's scripts until it settles; then any navigation the page asks for.
// Returns an error, or "".
std::string load_page(Browser& b, Tab& t, Nav n, int depth = 0) {
    if (depth > 12) return "too many navigations in a row (the last was to " + n.url + ")";
    if (n.history) {
        int to = t.index + n.history;
        if (to < 0 || to >= (int)t.hist.size()) return "";   // nothing there, as in a browser
        HistEntry e = t.hist[to];
        t.index = to;
        Nav h;
        h.url = e.url;
        h.method = e.method;
        h.body = e.body;
        h.content_type = e.content_type;
        h.reload = true;   // the entry stays where it is
        return load_page(b, t, h, depth + 1);
    }
    if (!starts_with(n.url, "http://") && !starts_with(n.url, "https://")) {
        if (starts_with(n.url, "about:blank")) {
            n.url = "about:blank";
        } else
            return "the console browser opens only http:// and https:// pages (" + n.url + ")";
    }
    bool post = n.method != "GET" && n.method != "HEAD";
    std::string referrer = t.url;
    if (n.url != "about:blank") {
        if (post ? !allowed(b, "webfetch_post", n.url, "Send a form (" + n.method + ") to " + n.url)
                 : !allowed(b, "webfetch", n.url, "Open " + n.url))
            return std::string("the user did not allow ") + (post ? "sending a form to " : "opening ") + n.url;
    }
    http::Response res;
    std::string final_url = n.url, ctype = "text/html", body;
    std::vector<std::string> hops;
    if (n.url != "about:blank") {
        std::vector<std::pair<std::string, std::string>> headers = {
            {"Accept", "text/html,application/xhtml+xml,application/xml;q=0.9,*/*;q=0.8"}, {"Accept-Language", "en-US,en;q=0.9"}};
        if (post) {
            headers.emplace_back("Content-Type", n.content_type.empty() ? "application/x-www-form-urlencoded" : n.content_type);
            if (!referrer.empty()) headers.emplace_back("Origin", origin_of(referrer));
        }
        b.requests++;
        Fetched f = fetch_url(b, n.method, n.url, headers, n.body, true, true, referrer, 24u << 20);
        if (!f.error.empty()) return "could not open " + n.url + ": " + f.error;
        res = std::move(f.res);
        final_url = f.url;
        hops = f.hops;
        ctype = res.header("content-type");
        body = textual(ctype) ? page_text(ctype, res.body) : std::string();
    }
    Clock::time_point t0 = Clock::now();
    std::string err;
    JSContext* ctx = new_page(b, err);
    if (!ctx) return err;
    trace("context", t0);
    if (t.ctx) {
        t.ref_base = std::max(t.ref_base, (int)nx_number(t.ctx, "refSeq"));
        JS_FreeContext(t.ctx);
    }
    t.ctx = ctx;
    t.url = final_url;
    t.status = res.status;
    HistEntry e;
    e.url = final_url;
    if (post && hops.empty()) {
        e.method = n.method;
        e.body = n.body;
        e.content_type = n.content_type;
    }
    if (n.reload) {
        if (t.index >= 0 && t.index < (int)t.hist.size()) t.hist[t.index] = e;
        else { t.hist.push_back(e); t.index = (int)t.hist.size() - 1; }
    } else if (n.replace && t.index >= 0) {
        t.hist[t.index] = e;
    } else {
        t.hist.resize(t.index + 1);
        t.hist.push_back(e);
        t.index = (int)t.hist.size() - 1;
    }
    Json opts = Json::object();
    opts["historyLength"] = (double)t.hist.size();
    opts["refBase"] = (double)t.ref_base;
    opts["referrer"] = referrer;
    opts["size"] = (double)res.body.size();
    JSValue r = nx_call(ctx, "load", {JS_NewString(ctx, final_url.c_str()), JS_NewInt32(ctx, (int)res.status),
                                     JS_NewString(ctx, (ctype.empty() ? "text/html" : ctype).c_str()), JS_NewStringLen(ctx, body.data(), body.size()),
                                     json_value(ctx, opts)});
    if (JS_IsException(r)) return "the page could not be loaded: " + js_error(ctx);
    JS_FreeValue(ctx, r);
    trace("parse", t0);
    Json next = settle(b, t, 3000);
    trace("scripts", t0);
    if (next.is_object()) {
        Nav nn = nav_from(next);
        if (!nn.target.empty() && nn.target != "_self" && nn.target != "_top" && nn.target != "_parent") {
            // A new tab, as a link with target="_blank" opens.
            if ((int)b.tabs.size() < kMaxTabs) {
                auto nt = std::make_unique<Tab>();
                nt->id = b.next_tab++;
                nt->ref_base = t.ref_base + 1000;
                Tab* p = nt.get();
                b.tabs.push_back(std::move(nt));
                b.current = (int)b.tabs.size() - 1;
                nn.target.clear();
                return load_page(b, *p, nn, depth + 1);
            }
        }
        return load_page(b, t, nn, depth + 1);
    }
    return "";
}

// After an action: the page settles, and follows a navigation it asked for.
std::string after_action(Browser& b, Tab*& t, double horizon, const std::function<bool()>& until = nullptr) {
    Json next = settle(b, *t, horizon, until);
    if (!next.is_object()) return "";
    Nav n = nav_from(next);
    if (!n.target.empty() && n.target != "_self" && n.target != "_top" && n.target != "_parent" && (int)b.tabs.size() < kMaxTabs) {
        auto nt = std::make_unique<Tab>();
        nt->id = b.next_tab++;
        nt->ref_base = t->ref_base + 1000;
        Tab* p = nt.get();
        b.tabs.push_back(std::move(nt));
        b.current = (int)b.tabs.size() - 1;
        t = p;
        n.target.clear();
    }
    return load_page(b, *t, n);
}

// The page as the agent reads it: where it is, the snapshot, and what the
// page said on its console, in dialogs and in notes.
std::string report(Browser& b, Tab& t, const std::string& format, const std::string& lead, const std::string& scope = "") {
    JSContext* ctx = t.ctx;
    std::string out = lead;
    if (!out.empty() && !ends_with(out, "\n")) out += "\n";
    std::string title = nx_string(ctx, "title"), url = nx_string(ctx, "url");
    out += "Page: " + (title.empty() ? "(no title)" : title) + "\nURL: " + url + "\n";
    if (t.status >= 400) out += "Status: " + std::to_string(t.status) + "\n";
    if (b.tabs.size() > 1) out += "Tab " + std::to_string(t.id) + " of " + std::to_string(b.tabs.size()) + " open (action tabs lists them)\n";
    if (format != "none") {
        Json o = Json::object();
        o["format"] = format;
        if (!scope.empty()) o["target"] = scope;
        std::string err;
        Clock::time_point t0 = Clock::now();
        std::string snap = nx_string(ctx, "snapshot", {json_value(ctx, o)}, &err);
        trace("snapshot", t0);
        if (!err.empty()) snap = "(The snapshot failed: " + err + ")";
        out += "\n" + (trim(snap).empty() ? std::string("(The page shows nothing.)") : snap) + "\n";
    }
    Json d;
    std::string drained = nx_string(ctx, "drain");
    if (Json::parse(drained, d, nullptr, false)) {
        std::vector<std::string> lines;
        for (const auto& l : d["logs"].elements()) {
            std::string lv = l["level"].str("log");
            lines.push_back((lv == "log" ? "" : lv + ": ") + utf8_truncate(l["text"].str(), 1000));
        }
        if (lines.size() > 40) {
            size_t extra = lines.size() - 40;
            lines.resize(40);
            lines.push_back("(" + std::to_string(extra) + " more)");
        }
        if (!lines.empty()) out += "\nConsole:\n" + join(lines, "\n") + "\n";
        std::vector<std::string> dl;
        for (const auto& x : d["dialogs"].elements()) {
            std::string s = x["type"].str() + ": \"" + x["message"].str() + "\"";
            if (x["type"].str() == "confirm") s += x["answer"].boolean() ? " (answered OK)" : " (answered Cancel)";
            if (x["type"].str() == "prompt") s += " (answered \"" + x["answer"].str() + "\")";
            dl.push_back(s);
        }
        if (!dl.empty()) out += "\nDialogs:\n" + join(dl, "\n") + "\n";
        std::vector<std::string> notes;
        for (const auto& x : d["notes"].elements()) notes.push_back(x.str());
        if (!notes.empty()) out += "\nNotes:\n" + join(notes, "\n") + "\n";
    }
    return out;
}

std::string tab_list(Browser& b) {
    std::string out;
    for (size_t i = 0; i < b.tabs.size(); i++) {
        Tab& t = *b.tabs[i];
        std::string title = t.ctx ? nx_string(t.ctx, "title") : "";
        std::string url = t.ctx ? nx_string(t.ctx, "url") : t.url;
        out += std::to_string(t.id) + ". " + (title.empty() ? "(no title)" : title) + " — " + (url.empty() ? "about:blank" : url) +
               ((int)i == b.current ? "  [current]" : "") + "\n";
    }
    return out.empty() ? "No tabs are open.\n" : out;
}

class BrowserTool : public Tool {
public:
    std::string name() const override { return "browser"; }
    std::string description() const override {
        return "A web browser that runs pages with their JavaScript, for sites that need scripts, logins, forms or clicks; use "
               "webfetch to read a page's text and http for APIs.\n"
               "- `open` loads a URL and returns a snapshot: the page as Markdown in which links read [text](url){e3} and controls "
               "{e7 textbox \"Email\": \"value\"}. The {eN} refs name elements for the next actions; they stay with their element "
               "while the page is open.\n"
               "- Act with `target` set to a ref (e7), text=Sign in (an element with that text or name), label=Email (a control "
               "by its label) or a CSS selector: click, dblclick, type (`text`, replacing the value; `append` adds; `submit` "
               "presses Enter after), select (`values`: option values or their text), check, uncheck, press (`key`: Enter, Tab, "
               "Escape, ArrowDown, Control+A; space-separated for several), hover, focus, submit (the form), scroll (`target`, "
               "or `text` up, down, top or bottom), upload (`files`: paths on the SD card).\n"
               "- After each action the page runs until it settles (its timers run on a fast clock) and the new snapshot comes "
               "back, with what the page logged on its console, its alert, confirm and prompt dialogs (confirm is answered OK), "
               "and notes on what it asked for.\n"
               "- `snapshot` shows the page again: `format` markdown (default), text, tree (an accessibility tree) or html; with "
               "`target`, only that element. `wait` waits for a `target` or for `text` to appear (`timeout` seconds). `eval` "
               "runs `script` in the page and returns its value (with `target`, `script` is a function that gets the element, "
               "like el => el.value).\n"
               "- back, forward and reload move in the tab's history; tabs lists the tabs, new_tab opens one (with `url`), "
               "switch_tab and close_tab take `tab`; close ends the browser. Links that open a new window open a new tab.\n"
               "- Cookies and localStorage last while the browser is open; give `session` the name of an http tool session to "
               "share its cookies (a login made with one holds in the other) and keep them across restarts.\n"
               "- `screenshot` shows the page as Chrome draws it, through a paired PC that has Chrome (`full_page` for the whole "
               "page): Chrome loads the tab's URL with the browser's cookies, so it shows what the page looks like when it loads. "
               "The image is attached and saved under <data>/screenshots.\n"
               "- `show` puts a page in front of the user, for what they do themselves (a sign-in, a captcha, a consent "
               "page): `url`, or the tab's page. `on` console (the Switch's own browser, on its screen) or pc (a Chrome window "
               "on the paired PC; its cookies come back into this browser when it ends, so the sign-in holds here). `until` is a "
               "URL prefix that ends it when a page reaches it (an OAuth redirect, the signed-in home page); otherwise it ends "
               "when the user closes it, or after `timeout` seconds (default 600). The tab then opens the page it ended on. "
               "Tell the user in the chat what to do there before calling it.\n"
               "- The browser itself builds no layout: sizes and positions are rough, and canvas, video and WebSockets stay idle.";
    }
    Json schema() const override {
        Json file = schema_object({{"path", schema_string("A file on the SD card")},
                                   {"name", schema_string("The file name the page sees (default: the file's own)")},
                                   {"type", schema_string("Its type (default: from the name)")}},
                                  {"path"});
        Json strs = Json::object();
        strs["type"] = "array";
        strs["items"] = schema_string("");
        strs["description"] = "For select: the options to choose, by value or by their text";
        return schema_object(
            {{"action", schema_enum("What to do", {"open", "snapshot", "screenshot", "show", "click", "dblclick", "type", "select", "check", "uncheck", "press",
                                                   "hover", "focus", "submit", "scroll", "upload", "wait", "eval", "back", "forward",
                                                   "reload", "tabs", "new_tab", "switch_tab", "close_tab", "close"})},
             {"url", schema_string("For open and new_tab: the http(s) URL")},
             {"target", schema_string("The element: a ref from the snapshot (e7), text=..., label=... or a CSS selector")},
             {"text", schema_string("For type: the text; for wait: text to wait for; for scroll: up, down, top or bottom")},
             {"values", strs},
             {"key", schema_string("For press: a key such as Enter, Tab, Escape, ArrowDown or Control+A")},
             {"script", schema_string("For eval: JavaScript run in the page")},
             {"format", schema_enum("The snapshot's form (default markdown)", {"markdown", "text", "tree", "html", "none"})},
             {"tab", schema_number("For switch_tab and close_tab: the tab's number from tabs")},
             {"files", schema_array("For upload: the files to choose", file)},
             {"append", schema_bool("For type: add to the field's value instead of replacing it")},
             {"submit", schema_bool("For type: press Enter after typing")},
             {"session", schema_string("An http tool session whose cookies the browser uses and keeps")},
             {"full_page", schema_bool("For screenshot: the whole page, not only the first screen")},
             {"on", schema_enum("For show: where the user sees the page (default: console on the Switch, pc elsewhere)", {"console", "pc"})},
             {"until", schema_string("For show: a URL prefix (or a path on the page's site); the page closes when it reaches a URL that starts with it")},
             {"timeout", schema_number("Seconds the call may take (default 30, max 120); for wait, how long to wait (default 10); "
                                       "for show, how long the page stays open (default 600, max 1800)")}},
            {"action"});
    }
    static std::string url_of(const Json& in) {
        std::string url = trim(in["url"].str());
        if (!url.empty() && url.find("://") == std::string::npos && !starts_with(url, "about:")) url = "https://" + url;
        return url;
    }
    std::string title(const Json& in) const override {
        std::string a = in["action"].str("snapshot"), t = in["target"].str(), u = url_of(in);
        if (!u.empty()) return a + " " + u;
        if (!t.empty()) return a + " " + t;
        if (a == "press") return "press " + in["key"].str();
        return a;
    }
    std::vector<PermissionNeed> permissions(const Json& in, const ToolContext& ctx) const override {
        std::string a = in["action"].str(), url = url_of(in);
        std::vector<PermissionNeed> needs;
        if ((a == "open" || a == "new_tab" || a == "show") && !url.empty() && url != "about:blank") {
            PermissionNeed n;
            n.action = "webfetch";
            n.resources = {url};
            n.title = "Open " + url + " in the browser";
            n.always = {scheme_host(url) + "/*"};
            needs.push_back(n);
        }
        if (a == "upload") {
            std::vector<std::string> paths;
            for (const auto& f : in["files"].elements()) paths.push_back(resolve_path(ctx, f["path"].str()));
            if (!paths.empty()) {
                PermissionNeed n;
                n.action = "webfetch_post";
                n.resources = paths;
                n.title = "Give " + join(paths, ", ") + " to a web page's file field";
                n.always = {"*"};
                needs.push_back(n);
            }
        }
        return needs;
    }

    ToolResult execute(const Json& in, ToolContext& ctx) override {
        std::string action = in["action"].str("snapshot");
        if (action == "close") {
            std::lock_guard<std::mutex> l(g_mu);
            bool had = g_browsers.erase(ctx.session_id) > 0;
            ToolResult r;
            r.output = had ? "The browser is closed; its tabs, cookies and storage are gone." : "No browser was open.";
            r.title = "close";
            return r;
        }
        std::shared_ptr<Browser> bp = browser_for(ctx.session_id, true);
        if (!bp) return ToolResult::fail("The browser could not start (out of memory).");
        Browser& b = *bp;
        std::lock_guard<std::mutex> hold(b.mu);
        b.used = Clock::now();
        JS_UpdateStackTop(b.rt);
        long timeout = std::clamp<long>((long)in["timeout"].integer(30), 1, 120);
        if (action == "wait") timeout = std::max<long>(timeout, std::min<long>((long)in["timeout"].integer(10) + 15, 120));
        b.deadline = Clock::now() + std::chrono::seconds(timeout);
        b.call = &ctx;
        b.requests = 0;
        b.asked_ok.clear();
        b.refused.clear();
        // The page's own requests may ask for permission while it runs; the
        // URL the agent opens was allowed before the call.
        std::string url = url_of(in);
        if ((action == "open" || action == "new_tab") && !url.empty()) b.asked_ok.push_back("webfetch " + url);

        // A named session lends its cookies for the call and gets them back.
        std::string data_dir = ctx.engine ? ctx.engine->data_dir() : "/switch/OpenCodeNX";
        WebSession sess;
        sess.name = trim(in["session"].str());
        std::unique_lock<std::mutex> sess_hold;
        if (!sess.name.empty()) {
            if (!web_session_name_ok(sess.name)) { b.call = nullptr; return ToolResult::fail("Session names use letters, digits, '.', '_' and '-' (64 at most)"); }
            sess_hold = std::unique_lock<std::mutex>(web_session_lock(sess.name));
            web_session_load(data_dir, sess);
            // The session's cookies, then the browser's own for other sites.
            std::vector<std::string> merged = sess.cookies;
            for (const auto& c : b.cookies)
                if (std::find(merged.begin(), merged.end(), c) == merged.end()) merged.push_back(c);
            b.cookies = merged;
        }

        ToolResult r = run(b, action, in, ctx);

        if (!sess.name.empty()) {
            sess.cookies = b.cookies;
            std::string err;
            if (!web_session_save(data_dir, sess, &err)) r.output += "\n(The session " + sess.name + " could not be saved: " + err + ")";
        }
        b.call = nullptr;
        size_t max_bytes = ctx.engine ? (size_t)ctx.engine->config().tool_max_bytes * 2 : 100 * 1024;
        bool cut = false;
        r.output = truncate_output(r.output, max_bytes, 3000, ctx.engine ? ctx.engine->tool_output_path(ctx.call_id) : "", &cut);
        r.metadata["truncated"] = cut;
        return r;
    }

private:
    ToolResult run(Browser& b, const std::string& action, const Json& in, ToolContext& ctx) {
        std::string format = in["format"].str("markdown");
        if (format != "markdown" && format != "text" && format != "tree" && format != "html" && format != "none") format = "markdown";
        ToolResult r;
        r.title = title(in);
        auto done = [&](const std::string& err, Tab* t, const std::string& lead, const std::string& scope = "") {
            if (!err.empty() && (!t || !t->ctx)) return ToolResult::fail(cap_first(err) + (b.refused.empty() ? "" : "."));
            std::string head = lead;
            if (!err.empty()) head = (head.empty() ? "" : head + "\n") + cap_first(err) + ".";
            if (!b.refused.empty() && err.empty()) head += std::string(head.empty() ? "" : "\n") + "The user refused: " + b.refused + ".";
            r.output = report(b, *t, format, head, scope);
            r.metadata["url"] = t->url;
            r.metadata["tab"] = (double)t->id;
            r.error = !err.empty() && lead.empty();
            return r;
        };

        if (action == "tabs") {
            r.output = tab_list(b);
            return r;
        }
        if (action == "new_tab" || (action == "open" && !b.tab())) {
            if ((int)b.tabs.size() >= kMaxTabs) return ToolResult::fail("Six tabs are open already; close one first");
            auto t = std::make_unique<Tab>();
            t->id = b.next_tab++;
            t->ref_base = (t->id - 1) * 1000;
            b.tabs.push_back(std::move(t));
            b.current = (int)b.tabs.size() - 1;
            if (action == "new_tab" && url_of(in).empty()) {
                Nav n;
                n.url = "about:blank";
                std::string err = load_page(b, *b.tab(), n);
                return done(err, b.tab(), "Opened tab " + std::to_string(b.tab()->id) + ".");
            }
        }
        if (action == "switch_tab" || action == "close_tab") {
            int id = (int)in["tab"].integer(b.tab() ? b.tab()->id : 0);
            auto it = std::find_if(b.tabs.begin(), b.tabs.end(), [&](const auto& t) { return t->id == id; });
            if (it == b.tabs.end()) return ToolResult::fail("There is no tab " + std::to_string(id) + ".\n" + tab_list(b));
            if (action == "switch_tab") {
                b.current = (int)(it - b.tabs.begin());
                Tab* t = b.tab();
                if (!t->ctx) { r.output = "Tab " + std::to_string(id) + " is empty."; return r; }
                return done("", t, "Switched to tab " + std::to_string(id) + ".");
            }
            int idx = (int)(it - b.tabs.begin());
            if ((*it)->ctx) JS_FreeContext((*it)->ctx);
            b.tabs.erase(it);
            if (b.current >= idx) b.current = std::max(0, b.current - 1);
            if (b.tabs.empty()) { b.current = -1; r.output = "Closed tab " + std::to_string(id) + "; no tabs are left."; return r; }
            Tab* t = b.tab();
            if (!t->ctx) { r.output = "Closed tab " + std::to_string(id) + "."; return r; }
            return done("", t, "Closed tab " + std::to_string(id) + ".");
        }
        if (action == "open" || action == "new_tab") {
            std::string url = url_of(in);
            if (url.empty()) return ToolResult::fail("open needs a url");
            Nav n;
            n.url = url;
            Tab* t = b.tab();
            std::string err = load_page(b, *t, n);
            t = b.tab();   // a page can open a tab of its own
            if (!err.empty() && !t->ctx) return ToolResult::fail(cap_first(err));
            return done(err, t, "");
        }

        if (action == "show") return show(b, in, ctx, done);

        Tab* t = b.tab();
        if (!t || !t->ctx) return ToolResult::fail("No page is open; use action open with a url first");
        JSContext* jc = t->ctx;

        if (action == "snapshot") return done("", t, "", in["target"].str());
        if (action == "screenshot") return screenshot(b, *t, in, ctx);
        if (action == "back" || action == "forward" || action == "reload") {
            std::string code = action == "back" ? "history.back()" : action == "forward" ? "history.forward()" : "location.reload()";
            JSValue v = JS_Eval(jc, code.data(), code.size(), "<browser>", JS_EVAL_TYPE_GLOBAL);
            if (JS_IsException(v)) JS_FreeValue(jc, JS_GetException(jc));
            JS_FreeValue(jc, v);
            std::string before = nx_string(jc, "url");
            std::string err = after_action(b, t, 1000);
            t = b.tab();
            std::string lead;
            if (err.empty() && nx_string(t->ctx, "url") == before && action != "reload")
                lead = action == "back" ? "There is no page before this one." : "There is no page after this one.";
            return done(err, t, lead);
        }
        if (action == "eval") {
            std::string script = in["script"].str();
            if (trim(script).empty()) return ToolResult::fail("eval needs a script");
            JSValue a[2] = {JS_NewStringLen(jc, script.data(), script.size()), JS_NewString(jc, in["target"].str().c_str())};
            JSValue v = nx_call(jc, "evaluate", {a[0], a[1]});
            if (JS_IsException(v)) return ToolResult::fail("The script stopped: " + js_error(jc));
            JS_FreeValue(jc, v);
            Json res;
            std::string err = after_action(b, t, 1000, [&] {
                std::string s = nx_string(jc, "evalResult");
                return Json::parse(s, res, nullptr, false) && res["done"].boolean();
            });
            if (t->ctx == jc && !res["done"].boolean()) Json::parse(nx_string(jc, "evalResult"), res, nullptr, false);
            t = b.tab();
            std::string lead;
            if (res.has("error")) lead = "The script threw: " + res["error"].str();
            else if (res["done"].boolean()) lead = "Result: " + res["value"].str();
            else lead = "The script's promise has not settled.";
            r.metadata["result"] = res;
            ToolResult out = done(err, t, lead);
            out.error = res.has("error");
            return out;
        }
        if (action == "wait") {
            std::string target = in["target"].str(), text = in["text"].str();
            if (target.empty() && text.empty()) return ToolResult::fail("wait needs a target or text");
            double secs = std::clamp<double>(in["timeout"].number(10), 0.1, 110);
            bool found = false;
            auto check = [&] {
                if (!t->ctx) return false;
                found = !target.empty() ? nx_bool(t->ctx, "has", {JS_NewString(t->ctx, target.c_str())})
                                        : nx_bool(t->ctx, "hasText", {JS_NewString(t->ctx, text.c_str())});
                return found;
            };
            std::string err;
            if (!check()) err = after_action(b, t, secs * 1000, check);
            t = b.tab();
            if (!found && t->ctx) check();
            std::string what = !target.empty() ? target : "\"" + text + "\"";
            ToolResult out = done(err, t, found ? "Found " + what + "." : "After " + fmt_num(secs) + " s, the page still has no " + what + ".");
            out.metadata["found"] = found;
            return out;
        }

        // Actions on elements.
        static const char* acts[] = {"click", "dblclick", "type", "select", "check", "uncheck", "press", "hover", "focus", "submit", "scroll", "upload"};
        if (std::find(std::begin(acts), std::end(acts), action) == std::end(acts)) return ToolResult::fail("Unknown action " + action);
        Json a = Json::object();
        a["action"] = action;
        if (in.has("target")) a["target"] = in["target"].str();
        if (in.has("text")) a["text"] = in["text"].str();
        if (in["values"].is_array()) a["values"] = in["values"];
        else if (in["values"].is_string()) { a["values"] = Json::array(); a["values"].push_back(in["values"].str()); }
        if (in.has("key")) a["key"] = in["key"].str();
        a["append"] = in["append"].boolean();
        a["submit"] = in["submit"].boolean();
        if (action == "upload") {
            Json files = Json::array();
            for (const auto& f : in["files"].elements()) {
                std::string path = resolve_path(ctx, f["path"].str()), data, err;
                if (!vfs::is_file(path) || !vfs::read_file(path, data, 64u << 20, &err)) return ToolResult::fail("Cannot read " + path + (err.empty() ? "" : ": " + err));
                Json o = Json::object();
                o["name"] = f["name"].str(vfs::basename(path));
                o["type"] = f["type"].str(nxsh::mime_type(path));
                o["base64"] = base64_encode(data);
                files.push_back(o);
            }
            if (files.empty()) return ToolResult::fail("upload needs files: [{path}]");
            a["files"] = files;
        }
        if ((action == "type") && !in.has("text")) return ToolResult::fail("type needs text");
        std::string res_s = nx_string(jc, "act", {JS_NewString(jc, a.dump().c_str())});
        Json res;
        if (!Json::parse(res_s, res, nullptr, false)) res["error"] = "the action did not finish (" + res_s + ")";
        if (res.has("error")) {
            ToolResult out = done("", t, res["error"].str());
            out.error = true;
            return out;
        }
        std::string err = after_action(b, t, 2000);
        t = b.tab();
        std::string what = in["target"].str();
        std::string picked;
        for (const auto& v : a["values"].elements()) picked += (picked.empty() ? "\"" : ", \"") + v.str() + "\"";
        std::string lead = cap_first(action == "dblclick" ? "double-clicked" : action == "type" ? "typed into" : action == "select" ? "selected " + picked + " in"
                                     : action == "check" ? "checked" : action == "uncheck" ? "unchecked" : action == "press" ? "pressed " + in["key"].str() + " on"
                                     : action == "hover" ? "hovered" : action == "focus" ? "focused" : action == "submit" ? "submitted"
                                     : action == "scroll" ? "scrolled" : action == "upload" ? "chose files for" : "clicked");
        if (!what.empty()) lead += " " + what;
        else if (action == "press") lead = "Pressed " + in["key"].str();
        lead += ".";
        return done(err, t, lead);
    }

    // Cookie-file lines from elsewhere replace the browser's cookies of the same
    // domain, path and name.
    static void merge_cookies(Browser& b, const std::vector<std::string>& lines) {
        auto key = [](const std::string& line) {
            std::string l = starts_with(line, "#HttpOnly_") ? line.substr(10) : line;
            auto f = split(l, '\t', true);
            if (f.size() < 7) return std::string();
            std::string d = f[0];
            if (starts_with(d, ".")) d = d.substr(1);
            return d + "\t" + f[2] + "\t" + f[5];
        };
        for (const auto& line : lines) {
            std::string k = key(line);
            if (k.empty()) continue;
            b.cookies.erase(std::remove_if(b.cookies.begin(), b.cookies.end(), [&](const std::string& c) { return key(c) == k; }), b.cookies.end());
            b.cookies.push_back(line);
        }
    }

    // A page put in front of the user: the console's web applet, or a Chrome
    // window on the paired PC (or on this computer) whose cookies come back.
    template <class Done>
    ToolResult show(Browser& b, const Json& in, ToolContext& ctx, Done& done) {
        Tab* cur = b.tab();
        std::string url = url_of(in);
        if (url.empty() && cur && cur->ctx) url = nx_string(cur->ctx, "url");
        if (!starts_with(url, "http://") && !starts_with(url, "https://"))
            return ToolResult::fail("show needs a url, or a tab with a web page open");
        std::string until = trim(in["until"].str());
        if (starts_with(until, "/") && !starts_with(until, "//")) until = origin_of(url) + until;   // a path on the page's site
#ifdef __SWITCH__
        std::string on = in["on"].str("console");
#else
        std::string on = in["on"].str("pc");
#endif
        long secs = std::clamp<long>((long)in["timeout"].integer(600), 10, 1800);
        std::string ended, final_url, where, cookie_note;
        if (on == "console") {
            platform::WebPage p;
            p.url = url;
            p.until = until;
            p.timeout_ms = secs * 1000;
            p.cancelled = [&] { return ctx.cancelled(); };
            platform::WebPageResult res = platform::show_web_page(p);
            if (!res.shown && res.ended != "cancelled" && res.ended != "timeout")
                return ToolResult::fail("The console's browser did not open: " + res.error + ". With on: \"pc\", Chrome on a paired PC shows the page.");
            ended = res.ended;
            final_url = res.last_url;
            where = "the console's browser";
            cookie_note = "Sign-ins made there stay in the console's browser: it gives no cookies back. If the page it ended on "
                          "carries what the sign-in gave (an OAuth code), the tab has it now.";
        } else {
            runner::Hub& hub = runner::hub();
            std::vector<std::string> got;
            if (hub.connected()) {
                runner::Pc pc = hub.current();
                if (!pc.tools.has("show"))
                    return ToolResult::fail("The PC " + pc.name + " has no Chrome, Chromium or Edge that `opencodenx runner` found (or "
                                            "its opencodenx is older than this app's): install one there, update opencodenx, and run "
                                            "`opencodenx runner` again.");
                auto quote = [](const std::string& v) {
                    std::string q = "'";
                    for (char c : v) q += c == '\'' ? std::string("'\\''") : std::string(1, c);
                    return q + "'";
                };
                std::string name = ".opencodenx/show-" + std::to_string(now_ms()) + ".txt";
                std::string cmd = "mkdir -p .opencodenx && \"${OPENCODENX:-opencodenx}\" show " + quote(url) + " --cookies-out " + name +
                                  " --timeout " + std::to_string(secs);
                if (!until.empty()) cmd += " --until " + quote(until);
                std::string jar = join(b.cookies, "\n");
                if (!jar.empty()) cmd += " --cookies-b64 " + base64_encode(jar);
                runner::ExecResult ex = hub.exec("", cmd, (int)(secs * 1000 + 60000), [&] { return ctx.cancelled(); }, nullptr);
                if (!ex.error.empty()) return ToolResult::fail("The PC could not show the page: " + ex.error);
                if (ex.code != 0) return ToolResult::fail("Chrome on " + pc.name + " could not show the page: " + trim(ex.output));
                for (const auto& l : split_lines(ex.output)) {
                    if (starts_with(l, "ended: ")) ended = l.substr(7);
                    else if (starts_with(l, "url: ")) final_url = l.substr(5);
                }
                std::string text, err;
                if (hub.fetch(name, text, &err))
                    for (const auto& l : split_lines(text))
                        if (!l.empty() && (l[0] != '#' || starts_with(l, "#HttpOnly_"))) got.push_back(l);
                hub.exec("", "rm -f " + name, 15000, nullptr, nullptr);
                where = "Chrome on " + pc.name;
            } else {
#ifndef __SWITCH__
                screenshot::ShowOptions o;
                o.url = url;
                o.until = until;
                o.cookies = b.cookies;
                o.timeout_ms = (int)secs * 1000;
                o.headless = getenv("OCNX_SHOW_HEADLESS") != nullptr;
                o.cancelled = [&] { return ctx.cancelled(); };
                screenshot::ShowResult res;
                std::string err;
                if (!screenshot::show(o, res, err)) return ToolResult::fail("Chrome could not show the page: " + err);
                ended = res.ended;
                final_url = res.final_url;
                got = res.cookies;
                where = "Chrome";
#else
                return ToolResult::fail("Pages are shown on a PC through a paired one: pair it in Settings › Phone & PC and run "
                                        "`opencodenx runner` there; on: \"console\" shows the page in the console's own browser.");
#endif
            }
            merge_cookies(b, got);
            cookie_note = std::to_string(got.size()) + (got.size() == 1 ? " cookie" : " cookies") + " came back from " + where +
                          " into this browser.";
        }
        std::string lead;
        if (ended == "until") lead = "The page reached " + until + " in " + where + ": " + final_url;
        else if (ended == "timeout") lead = "The page was open in " + where + " for " + std::to_string(secs) + " s" +
                                            (until.empty() ? "" : " without reaching " + until) + "; it is closed now";
        else if (ended == "cancelled") lead = "The call was cancelled; " + where + " closed the page";
        else lead = "The user closed the page in " + where + (final_url.empty() ? "" : ", at " + final_url);
        lead += ".\n" + cookie_note;
        b.deadline = Clock::now() + std::chrono::seconds(30);   // the wait used the call's time
        if (ended == "cancelled" || (!starts_with(final_url, "http://") && !starts_with(final_url, "https://"))) {
            ToolResult r;
            r.title = "show " + url;
            r.output = lead;
            r.metadata["ended"] = ended;
            if (!final_url.empty()) r.metadata["url"] = final_url;
            return r;
        }
        // The tab goes on from where the user left off.
        if (!cur) {
            auto t = std::make_unique<Tab>();
            t->id = b.next_tab++;
            t->ref_base = (t->id - 1) * 1000;
            b.tabs.push_back(std::move(t));
            b.current = (int)b.tabs.size() - 1;
        }
        b.asked_ok.push_back("webfetch " + final_url);
        Nav n;
        n.url = final_url;
        std::string err = load_page(b, *b.tab(), n);
        Tab* t = b.tab();
        if (!t->ctx) return ToolResult::fail(lead + "\n" + cap_first(err));
        ToolResult r = done(err, t, lead);
        r.metadata["ended"] = ended;
        return r;
    }

    // The tab's URL as Chrome on the paired PC draws it, with the browser's cookies.
    ToolResult screenshot(Browser& b, Tab& t, const Json& in, ToolContext& ctx) {
        runner::Hub& hub = runner::hub();
        runner::Pc pc = hub.current();
        if (!hub.connected())
            return ToolResult::fail("Screenshots come from Chrome on a paired PC: pair one in Settings › Phone & PC and run "
                                    "`opencodenx runner` on it; the snapshot shows the page as text meanwhile.");
        if (!pc.tools.has("screenshot"))
            return ToolResult::fail("The PC " + pc.name + " has no Chrome, Chromium or Edge that `opencodenx runner` found (or its "
                                    "opencodenx is older than this app's): install one there, update opencodenx, and run "
                                    "`opencodenx runner` again.");
        std::string url = nx_string(t.ctx, "url");
        if (!starts_with(url, "http://") && !starts_with(url, "https://")) return ToolResult::fail("The tab shows " + url + ", which Chrome has no copy of.");
        auto quote = [](const std::string& v) {
            std::string q = "'";
            for (char c : v) q += c == '\'' ? std::string("'\\''") : std::string(1, c);
            return q + "'";
        };
        std::string name = ".opencodenx/shot-" + std::to_string(now_ms()) + ".png";
        std::string cmd = "mkdir -p .opencodenx && \"${OPENCODENX:-opencodenx}\" screenshot " + quote(url) + " --out " + name +
                          " --width 1280 --height 720" + (in["full_page"].boolean() ? " --full" : "");
        std::string jar = join(b.cookies, "\n");
        if (!jar.empty()) cmd += " --cookies-b64 " + base64_encode(jar);
        runner::ExecResult ex = hub.exec("", cmd, 90000, [&] { return ctx.cancelled(); }, nullptr);
        if (!ex.error.empty()) return ToolResult::fail("The PC could not take the screenshot: " + ex.error);
        if (ex.code != 0) return ToolResult::fail("Chrome on " + pc.name + " could not take the screenshot: " + trim(ex.output));
        std::string png, err;
        bool got = hub.fetch(name, png, &err);
        hub.exec("", "rm -f " + name, 15000, nullptr, nullptr);
        if (!got) return ToolResult::fail("The screenshot could not be copied from the PC: " + err);
        // A copy on the SD card, for the user.
        std::string data_dir = ctx.engine ? ctx.engine->data_dir() : "/switch/OpenCodeNX";
        std::string saved = data_dir + "/screenshots/browser-" + std::to_string(now_ms() / 1000) + ".png";
        vfs::mkdirs(vfs::dirname(saved));
        bool kept = vfs::write_file(saved, png);
        ToolResult r;
        r.title = "screenshot " + url;
        r.output = "Chrome on " + pc.name + " drew " + url + (in["full_page"].boolean() ? " (the whole page)" : "") + " with the browser's cookies";
        r.output += kept ? "; saved to " + saved + ".\n" : ".\n";
        if (ctx.engine && ctx.engine->model_supports_images(ctx.session_id)) {
            r.images.push_back({"image/png", base64_encode(png)});
            r.output += "(The image is attached.)\n";
        } else
            r.output += "(The model in use reads no images; the snapshot gives the page as text.)\n";
        r.metadata["url"] = url;
        r.metadata["tab"] = (double)t.id;
        if (kept) r.metadata["saved"] = saved;
        return r;
    }

    static std::string cap_first(std::string s) {
        if (!s.empty() && s[0] >= 'a' && s[0] <= 'z') s[0] = (char)(s[0] - 32);
        return s;
    }
    static std::string fmt_num(double d) {
        char buf[32];
        snprintf(buf, sizeof buf, "%g", d);
        return buf;
    }
};

}  // namespace

void register_browser_tool(ToolRegistry& reg) { reg.add(std::make_unique<BrowserTool>()); }

}  // namespace oc
