// http.cpp — see http.hpp.
#include "http.hpp"

#include <curl/curl.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>

#include "util.hpp"
#include "vfs.hpp"

namespace oc::http {

static std::string g_user_agent = "OpenCodeNX";
static bool g_verify = true;
static std::string g_ca_file;
static std::mutex g_mu;

// One cache shared by every request: open connections (keep-alive), DNS
// answers and TLS sessions. The second request to a provider then skips the
// DNS lookup, the TCP connect and the TLS handshake, which on the console's
// Wi-Fi is most of the time before the first word.
static CURLSH* g_share = nullptr;
static std::mutex g_share_mu[CURL_LOCK_DATA_LAST];
static std::atomic<uint64_t> g_requests{0}, g_connects{0};

static void share_lock(CURL*, curl_lock_data d, curl_lock_access, void*) { g_share_mu[d].lock(); }
static void share_unlock(CURL*, curl_lock_data d, void*) { g_share_mu[d].unlock(); }

void global_init() {
    curl_global_init(CURL_GLOBAL_DEFAULT);
    if (g_share) return;
    g_share = curl_share_init();
    if (!g_share) return;
    curl_share_setopt(g_share, CURLSHOPT_LOCKFUNC, share_lock);
    curl_share_setopt(g_share, CURLSHOPT_UNLOCKFUNC, share_unlock);
    curl_share_setopt(g_share, CURLSHOPT_SHARE, CURL_LOCK_DATA_DNS);
    curl_share_setopt(g_share, CURLSHOPT_SHARE, CURL_LOCK_DATA_SSL_SESSION);
    curl_share_setopt(g_share, CURLSHOPT_SHARE, CURL_LOCK_DATA_CONNECT);   // ignored by curl older than 7.57
}

void global_cleanup() {
    if (g_share) curl_share_cleanup(g_share);
    g_share = nullptr;
    curl_global_cleanup();
}

Stats stats() { return Stats{g_requests.load(), g_connects.load()}; }
void set_user_agent(const std::string& ua) { std::lock_guard<std::mutex> l(g_mu); g_user_agent = ua; }
void set_tls_verify(bool v) { std::lock_guard<std::mutex> l(g_mu); g_verify = v; }
void set_ca_file(const std::string& p) { std::lock_guard<std::mutex> l(g_mu); g_ca_file = p; }
bool tls_verify() { std::lock_guard<std::mutex> l(g_mu); return g_verify; }
std::string ca_file() { std::lock_guard<std::mutex> l(g_mu); return g_ca_file; }

std::string Response::header(const std::string& name) const {
    std::string n = to_lower(name);
    for (const auto& h : headers)
        if (to_lower(h.first) == n) return h.second;
    return "";
}

namespace {

struct Ctx {
    const Request* req;
    Response* resp;
    bool streaming_error_body = false;
    bool told_headers = false;
};

size_t on_write(char* ptr, size_t size, size_t nmemb, void* ud) {
    Ctx* c = (Ctx*)ud;
    size_t n = size * nmemb;
    if (c->req->cancel && c->req->cancel->load()) { c->resp->cancelled = true; return 0; }
    if (c->req->on_data && c->resp->status >= 200 && c->resp->status < 300) {
        if (!c->told_headers) {
            c->told_headers = true;
            if (c->req->on_headers && !c->req->on_headers(c->resp->status, c->resp->headers)) { c->resp->cancelled = true; return 0; }
        }
        if (!c->req->on_data(ptr, n)) { c->resp->cancelled = true; return 0; }
        return n;
    }
    if (c->resp->body.size() + n > c->req->max_body) return 0;
    c->resp->body.append(ptr, n);
    return n;
}

size_t on_header(char* buf, size_t size, size_t nitems, void* ud) {
    Ctx* c = (Ctx*)ud;
    size_t n = size * nitems;
    std::string line(buf, n);
    if (starts_with(line, "HTTP/")) {
        // A new response (after a redirect or 100-continue): reset.
        c->resp->headers.clear();
        c->told_headers = false;
        c->resp->status_line = trim(line);
        size_t sp = line.find(' ');
        if (sp != std::string::npos) c->resp->status = strtol(line.c_str() + sp + 1, nullptr, 10);
        return n;
    }
    size_t colon = line.find(':');
    if (colon != std::string::npos)
        c->resp->headers.emplace_back(trim(line.substr(0, colon)), trim(line.substr(colon + 1)));
    return n;
}

int on_xferinfo(void* ud, curl_off_t dltotal, curl_off_t dlnow, curl_off_t, curl_off_t) {
    Ctx* c = (Ctx*)ud;
    if (c->req->cancel && c->req->cancel->load()) { c->resp->cancelled = true; return 1; }
    if (c->req->on_progress && !c->req->on_progress((uint64_t)dlnow, (uint64_t)dltotal)) { c->resp->cancelled = true; return 1; }
    return 0;
}

}  // namespace

Response perform(const Request& req) {
    Response resp;
    CURL* curl = curl_easy_init();
    if (!curl) { resp.error = "curl_easy_init failed"; return resp; }
    Ctx ctx{&req, &resp};

    std::string ua, ca;
    bool verify;
    {
        std::lock_guard<std::mutex> l(g_mu);
        ua = g_user_agent; ca = g_ca_file; verify = g_verify;
    }

    curl_easy_setopt(curl, CURLOPT_URL, req.url.c_str());
    curl_easy_setopt(curl, CURLOPT_USERAGENT, req.user_agent.empty() ? ua.c_str() : req.user_agent.c_str());
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, req.follow_redirects ? 1L : 0L);
    curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 8L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, req.connect_timeout_sec);
    if (req.timeout_sec > 0) curl_easy_setopt(curl, CURLOPT_TIMEOUT, req.timeout_sec);
    if (req.low_speed_time_sec > 0) {
        curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 1L);
        curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, req.low_speed_time_sec);
    }
    curl_easy_setopt(curl, CURLOPT_ACCEPT_ENCODING, "");   // gzip/deflate when offered
    if (g_share) curl_easy_setopt(curl, CURLOPT_SHARE, g_share);
    curl_easy_setopt(curl, CURLOPT_DNS_CACHE_TIMEOUT, 600L);
    curl_easy_setopt(curl, CURLOPT_TCP_KEEPALIVE, 1L);      // long streams survive quiet stretches
    curl_easy_setopt(curl, CURLOPT_TCP_KEEPIDLE, 30L);
    curl_easy_setopt(curl, CURLOPT_TCP_KEEPINTVL, 15L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, verify ? 1L : 0L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, verify ? 2L : 0L);
    if (!ca.empty()) curl_easy_setopt(curl, CURLOPT_CAINFO, ca.c_str());
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, on_write);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &ctx);
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, on_header);
    curl_easy_setopt(curl, CURLOPT_HEADERDATA, &ctx);
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, on_xferinfo);
    curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &ctx);

    struct curl_slist* hdrs = nullptr;
    bool has_expect = false;
    for (const auto& h : req.headers) {
        hdrs = curl_slist_append(hdrs, (h.first + ": " + h.second).c_str());
        if (to_lower(h.first) == "expect") has_expect = true;
    }
    // curl asks "Expect: 100-continue" before a body over 1 MB (a chat with
    // screenshots) and waits for "HTTP/1.1 100 Continue". Some servers and
    // proxies answer that and then drop the request, which left a turn
    // failed with "HTTP 100": the body goes at once instead.
    if (!has_expect && (req.method == "POST" || req.method == "PUT" || req.method == "PATCH" || !req.body.empty()))
        hdrs = curl_slist_append(hdrs, "Expect:");
    if (hdrs) curl_easy_setopt(curl, CURLOPT_HTTPHEADER, hdrs);

    if (req.method == "POST" || req.method == "PUT" || req.method == "PATCH" || !req.body.empty()) {
        curl_easy_setopt(curl, CURLOPT_POSTFIELDS, req.body.data());
        curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE_LARGE, (curl_off_t)req.body.size());
    }
    if (req.method != "GET" && req.method != "POST") curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, req.method.c_str());
    if (req.method == "HEAD") curl_easy_setopt(curl, CURLOPT_NOBODY, 1L);
    if (req.cookies) {
        curl_easy_setopt(curl, CURLOPT_COOKIEFILE, "");   // turns the cookie engine on
        for (const auto& c : *req.cookies) curl_easy_setopt(curl, CURLOPT_COOKIELIST, c.c_str());
    }

    CURLcode rc = curl_easy_perform(curl);
    long status = 0, connects = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
    curl_easy_getinfo(curl, CURLINFO_NUM_CONNECTS, &connects);
    g_requests++;
    g_connects += (uint64_t)connects;
    resp.new_connections = connects;
    if (status) resp.status = status;
    // Only an interim reply (1xx) came, never the answer: a lost connection,
    // which callers retry, not an HTTP status.
    bool interim = resp.status >= 100 && resp.status < 200;
    if (interim) resp.status = 0;
    char* redirect = nullptr;
    if (curl_easy_getinfo(curl, CURLINFO_REDIRECT_URL, &redirect) == CURLE_OK && redirect) resp.redirect_url = redirect;
    struct curl_slist* jar = nullptr;
    if (req.cookies && curl_easy_getinfo(curl, CURLINFO_COOKIELIST, &jar) == CURLE_OK) {
        req.cookies->clear();
        for (auto* c = jar; c; c = c->next) req.cookies->push_back(c->data);
        curl_slist_free_all(jar);
    }
    if (rc != CURLE_OK) {
        if (resp.cancelled) resp.error = "cancelled";
        else if (rc == CURLE_WRITE_ERROR && resp.body.size() >= req.max_body) resp.error = "response too large";
        else resp.error = curl_easy_strerror(rc);
    }
    if (interim && !resp.cancelled)
        resp.error = "the server answered \"" + resp.status_line + "\" and then " +
                     (rc == CURLE_OK ? std::string("nothing") : std::string(curl_easy_strerror(rc)));
    if (hdrs) curl_slist_free_all(hdrs);
    curl_easy_cleanup(curl);
    return resp;
}

Response download(const std::string& url, const std::string& vpath,
                  const std::function<bool(uint64_t, uint64_t)>& progress,
                  const std::atomic<bool>* cancel) {
    std::string part = vpath + ".part";
    std::string err;
    if (!vfs::mkdirs(vfs::dirname(vpath), &err) || !vfs::writable(part, &err)) { Response r; r.error = err; return r; }
    FILE* f = fopen(vfs::real(part).c_str(), "wb");
    if (!f) { Response r; r.error = "cannot write " + part + ": " + vfs::errno_string(); return r; }
    Request req;
    req.url = url;
    req.low_speed_time_sec = 30;
    req.cancel = cancel;
    req.on_progress = progress;
    bool write_failed = false;
    req.on_data = [&](const char* d, size_t n) {
        if (fwrite(d, 1, n, f) != n) { write_failed = true; return false; }
        return true;
    };
    Response r = perform(req);
    bool closed = fclose(f) == 0;
    if (write_failed || !closed) r.error = "write failed (SD card full?)";
    if (!r.ok()) {
        vfs::remove_file(part);
        if (r.error.empty()) r.error = "HTTP " + std::to_string(r.status);
        return r;
    }
    vfs::remove_file(vpath);
    if (!vfs::rename(part, vpath, &err)) r.error = err;
    return r;
}

std::string url_encode(const std::string& s) {
    std::string out;
    for (unsigned char c : s) {
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') out += (char)c;
        else {
            char buf[4];
            snprintf(buf, sizeof buf, "%%%02X", c);
            out += buf;
        }
    }
    return out;
}

std::string url_host(const std::string& url) {
    size_t s = url.find("://");
    size_t start = s == std::string::npos ? 0 : s + 3;
    size_t end = url.find_first_of("/?#", start);
    std::string host = url.substr(start, end == std::string::npos ? std::string::npos : end - start);
    size_t at = host.find('@');
    if (at != std::string::npos) host = host.substr(at + 1);
    size_t colon = host.find(':');
    if (colon != std::string::npos) host = host.substr(0, colon);
    return to_lower(host);
}

// ─── SSE ─────────────────────────────────────────────────────────────────────

void SseParser::feed(const char* data, size_t len) {
    buf_.append(data, len);
    size_t start = 0;
    for (;;) {
        size_t nl = buf_.find('\n', start);
        if (nl == std::string::npos) break;
        std::string l = buf_.substr(start, nl - start);
        if (!l.empty() && l.back() == '\r') l.pop_back();
        line(l);
        start = nl + 1;
    }
    buf_.erase(0, start);
}

void SseParser::finish() {
    if (!buf_.empty()) { line(buf_); buf_.clear(); }
    line("");
}

void SseParser::line(const std::string& l) {
    if (l.empty()) {
        if (has_data_) handler_(event_.empty() ? "message" : event_, data_);
        event_.clear();
        data_.clear();
        has_data_ = false;
        return;
    }
    if (l[0] == ':') return;
    size_t colon = l.find(':');
    std::string field = colon == std::string::npos ? l : l.substr(0, colon);
    std::string value = colon == std::string::npos ? "" : l.substr(colon + 1);
    if (!value.empty() && value[0] == ' ') value.erase(0, 1);
    if (field == "data") {
        if (has_data_) data_ += '\n';
        data_ += value;
        has_data_ = true;
    } else if (field == "event") {
        event_ = value;
    }
}

}  // namespace oc::http
