// http.hpp — HTTP(S) client on libcurl, with streaming and Server-Sent Events.
#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace oc::http {

struct Request {
    std::string method = "GET";
    std::string url;
    std::vector<std::pair<std::string, std::string>> headers;
    std::string body;
    // Or a body written while it goes, for one too big to hold whole (a long
    // chat's model request, in the chat agent's few MB): body_size bytes, from
    // the pieces body_piece(i, out) appends for i = 0, 1, ... until it
    // returns false.
    size_t body_size = 0;
    std::function<bool(size_t i, std::string& out)> body_piece;
    std::string user_agent;         // overrides the global UA when set
    long timeout_sec = 0;           // whole transfer; 0 = none
    long connect_timeout_sec = 20;
    long low_speed_time_sec = 0;    // abort when < 1 byte/s for this long (0 = off)
    size_t max_body = 64u << 20;    // bytes kept in Response::body
    bool follow_redirects = true;
    // Streaming: called with each chunk as it arrives. Return false to abort.
    // When set, the body is not accumulated in Response::body unless the
    // status is an error (so error messages can still be read).
    std::function<bool(const char* data, size_t len)> on_data;
    // With on_data: called once before the first chunk of a 2xx response,
    // with its status and headers. Return false to abort.
    std::function<bool(long status, const std::vector<std::pair<std::string, std::string>>& headers)> on_headers;
    // Progress (downloaded, total). Return false to abort.
    std::function<bool(uint64_t now, uint64_t total)> on_progress;
    const std::atomic<bool>* cancel = nullptr;
    // Cookies in the Netscape cookie-file format, one per line: sent where
    // they match, and replaced by the jar as it stands after the request.
    std::vector<std::string>* cookies = nullptr;
};

struct Response {
    long status = 0;
    std::string body;
    std::vector<std::pair<std::string, std::string>> headers;
    std::string error;          // transport error; empty when a response arrived
    bool cancelled = false;
    long new_connections = 0;   // 0 when an open connection was reused
    std::string status_line;    // "HTTP/1.1 200 OK"
    std::string redirect_url;   // where a 3xx points, resolved (when not followed)
    int64_t sent_at = 0;        // when a body_piece body was all sent (now_ms)
    bool ok() const { return error.empty() && status >= 200 && status < 300; }
    std::string header(const std::string& name) const;   // case-insensitive
};

// global_init also sets up the cache shared by every request (open
// connections, DNS answers, TLS sessions).
void global_init();
void global_cleanup();

// Requests made and new connections opened for them (the rest reused one).
struct Stats {
    uint64_t requests = 0;
    uint64_t connects = 0;
};
Stats stats();
void set_user_agent(const std::string& ua);
void set_tls_verify(bool verify);
void set_ca_file(const std::string& real_path);
bool tls_verify();
std::string ca_file();   // the CA bundle set_ca_file named, or empty

Response perform(const Request& req);

// Downloads to a virtual path (via "<path>.part", renamed when complete).
Response download(const std::string& url, const std::string& vpath,
                  const std::function<bool(uint64_t, uint64_t)>& progress = nullptr,
                  const std::atomic<bool>* cancel = nullptr);

std::string url_encode(const std::string& s);
// Splits "https://host:port/path?q" into its host ("host").
std::string url_host(const std::string& url);

// Incremental Server-Sent Events parser.
class SseParser {
public:
    using Handler = std::function<void(const std::string& event, const std::string& data)>;
    explicit SseParser(Handler h) : handler_(std::move(h)) {}
    void feed(const char* data, size_t len);
    void finish();
private:
    void line(const std::string& l);
    Handler handler_;
    std::string buf_, event_, data_;
    bool has_data_ = false;
};

}  // namespace oc::http
