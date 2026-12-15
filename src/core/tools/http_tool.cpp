// http_tool.cpp — the http tool: requests with any method, headers and body,
// and named sessions whose cookies and headers last across calls and restarts.
#include <algorithm>
#include <map>
#include <mutex>

#include "../engine.hpp"
#include "../http.hpp"
#include "../nxsh.hpp"
#include "../util.hpp"
#include "../vfs.hpp"
#include "tool.hpp"
#include "tools_internal.hpp"

namespace oc {

// ─── Named web sessions ──────────────────────────────────────────────────────

bool web_session_name_ok(const std::string& n) {
    if (n.empty() || n.size() > 64 || n[0] == '.') return false;
    for (char c : n)
        if (!isalnum((unsigned char)c) && c != '-' && c != '_' && c != '.') return false;
    return true;
}

std::string web_session_dir(const std::string& data_dir) { return data_dir + "/web-sessions"; }

void web_session_load(const std::string& data_dir, WebSession& s) {
    s.cookies.clear();
    s.headers.clear();
    std::string base = web_session_dir(data_dir) + "/" + s.name, text;
    if (vfs::read_file(base + ".cookies", text))
        for (const auto& l : split_lines(text))
            if (!trim(l).empty() && (l[0] != '#' || starts_with(l, "#HttpOnly_"))) s.cookies.push_back(l);
    Json j;
    if (vfs::read_file(base + ".json", text) && Json::parse(text, j, nullptr, false))
        for (const auto& h : j["headers"].items()) s.headers.emplace_back(h.first, h.second.str());
}

bool web_session_save(const std::string& data_dir, const WebSession& s, std::string* err) {
    std::string dir = web_session_dir(data_dir), base = dir + "/" + s.name;
    if (!vfs::mkdirs(dir, err)) return false;
    // The file curl's -b and -c read and write.
    std::string jar = "# Netscape HTTP Cookie File\n# The cookies of OpenCodeNX's web session \"" + s.name + "\".\n\n";
    for (const auto& c : s.cookies) jar += c + "\n";
    Json j = Json::object();
    j["headers"] = Json::object();
    for (const auto& h : s.headers) j["headers"][h.first] = h.second;
    return vfs::write_file_atomic(base + ".cookies", jar, err) && vfs::write_file_atomic(base + ".json", j.dump(2) + "\n", err);
}

std::vector<std::string> web_session_list(const std::string& data_dir) {
    std::vector<std::string> out;
    std::vector<vfs::Entry> entries;
    if (vfs::list_dir(web_session_dir(data_dir), entries))
        for (const auto& e : entries)
            if (ends_with(e.name, ".json")) out.push_back(e.name.substr(0, e.name.size() - 5));
    std::sort(out.begin(), out.end());
    return out;
}

std::mutex& web_session_lock(const std::string& name) {
    static std::mutex mu;
    static std::map<std::string, std::unique_ptr<std::mutex>> locks;
    std::lock_guard<std::mutex> l(mu);
    auto& m = locks[name];
    if (!m) m = std::make_unique<std::mutex>();
    return *m;
}

namespace {

std::string scheme_host(const std::string& url) {
    size_t s = url.find("://");
    return (s == std::string::npos ? "https" : url.substr(0, s)) + "://" + http::url_host(url);
}

bool header_named(const std::pair<std::string, std::string>& h, const char* name) { return to_lower(h.first) == name; }

// The value of a form field or header given as a number or true/false.
std::string scalar(const Json& v) {
    if (v.is_string()) return v.str();
    if (v.is_null()) return "";
    return v.dump();
}

std::string quote_field(const std::string& s) {
    std::string out;
    for (char c : s) out += c == '"' ? std::string("%22") : c == '\r' ? std::string("%0D") : c == '\n' ? std::string("%0A") : std::string(1, c);
    return out;
}

class HttpTool : public Tool {
public:
    std::string name() const override { return "http"; }
    std::string description() const override {
        return "Sends an HTTP request with any method, headers and body, and returns the status line, the response headers and the "
               "body. Use it for APIs, form posts, logins, uploads and downloads; use webfetch to read a page as Markdown.\n"
               "- Body: `body` (text as is), `json` (sent as application/json), `form` (URL-encoded, or multipart/form-data when "
               "`files` is given), `files` (uploads from the SD card: [{field, path, filename?, type?}]) or `body_file` (a file's bytes "
               "as the body). The method defaults to POST when a body is given, GET otherwise.\n"
               "- Sessions: give `session` a name and its cookies are kept across calls and app restarts, so a login made in one call "
               "holds in the next. `session_headers` are saved in the session and sent with each of its later requests (an API token, "
               "say); give a header an empty value to drop it, or set `clear_session` to start the session over. The cookie jar is "
               "<data>/web-sessions/<name>.cookies, in the cookie-file format the shell's curl -b and -c use.\n"
               "- Redirects are followed as browsers do (POST turns into GET after 301, 302 and 303), with cookies set along the way; "
               "set follow_redirects to false to see the 3xx itself.\n"
               "- `save_to` writes a successful response's body to a file instead of returning it (downloads, binary files), with "
               "live progress. A download that stops part way keeps what it got in <file>.part, and the same call again resumes it "
               "where it stopped (`resume`: false starts over).";
    }
    std::string describe(Engine& engine) const override {
        std::vector<std::string> names = web_session_list(engine.data_dir());
        std::string d = description();
        if (!names.empty()) d += "\nSaved sessions: " + join(names, ", ") + ".";
        return d;
    }
    Json schema() const override {
        Json strings = Json::object();
        strings["type"] = "object";
        strings["additionalProperties"] = schema_string("");
        auto obj = [&](const char* desc) {
            Json o = strings;
            o["description"] = desc;
            return o;
        };
        Json file = schema_object({{"field", schema_string("The form field name")},
                                   {"path", schema_string("The file to upload")},
                                   {"filename", schema_string("The file name sent (default: the file's own)")},
                                   {"type", schema_string("Its Content-Type (default: from the file name)")}},
                                  {"field", "path"});
        Json json = Json::object();
        json["type"] = "object";
        json["description"] = "A JSON body (sets Content-Type: application/json). For a top-level array, put it in body.";
        return schema_object({{"url", schema_string("The http(s) URL")},
                              {"method", schema_string("GET, POST, PUT, PATCH, DELETE, HEAD, OPTIONS or any other method")},
                              {"headers", obj("Request headers, name to value")},
                              {"body", schema_string("The request body, sent as is")},
                              {"json", json},
                              {"form", obj("Form fields, name to value")},
                              {"files", schema_array("Files to upload as multipart/form-data, with the form fields", file)},
                              {"body_file", schema_string("Send this file's bytes as the body")},
                              {"auth", schema_string("user:password for HTTP Basic authentication")},
                              {"session", schema_string("A session name (letters, digits, . _ -): cookies and session headers kept across calls")},
                              {"session_headers", obj("Headers to save in the session and send with its requests; an empty value drops one")},
                              {"clear_session", schema_bool("Forget the session's cookies and headers before this request")},
                              {"follow_redirects", schema_bool("Follow redirects (default true)")},
                              {"save_to", schema_string("Write the response body to this file instead of returning it")},
                              {"resume", schema_bool("With save_to: continue a download that stopped part way (default true)")},
                              {"format", schema_enum("How to return an HTML body (default raw)", {"raw", "markdown", "text"})},
                              {"timeout", schema_number("Timeout in seconds (default 30, max 300)")}},
                             {"url"});
    }
    static std::string method_of(const Json& in) {
        std::string m = trim(in["method"].str());
        for (auto& c : m) c = (char)toupper((unsigned char)c);
        if (!m.empty()) return m;
        bool body = !in["body"].str().empty() || in.has("json") || in["form"].is_object() || in["files"].is_array() || !in["body_file"].str().empty();
        return body ? "POST" : "GET";
    }
    static std::string url_of(const Json& in) {
        std::string url = trim(in["url"].str());
        if (url.find("://") == std::string::npos && !url.empty()) url = "https://" + url;
        return url;
    }
    std::string title(const Json& in) const override { return method_of(in) + " " + url_of(in); }
    std::vector<PermissionNeed> permissions(const Json& in, const ToolContext& ctx) const override {
        std::string m = method_of(in), url = url_of(in);
        PermissionNeed n;
        // Reading asks as webfetch does; anything that can change something
        // on a server is webfetch_post.
        n.action = m == "GET" || m == "HEAD" || m == "OPTIONS" ? "webfetch" : "webfetch_post";
        n.resources = {url};
        n.title = m + " " + url;
        std::vector<std::string> ups;
        for (const auto& f : in["files"].elements()) ups.push_back(resolve_path(ctx, f["path"].str()));
        if (!in["body_file"].str().empty()) ups.push_back(resolve_path(ctx, in["body_file"].str()));
        if (!ups.empty()) n.title += " (uploads " + join(ups, ", ") + ")";
        n.always = {scheme_host(url) + "/*"};
        std::vector<PermissionNeed> needs = {n};
        if (!in["save_to"].str().empty()) {
            PermissionNeed ed;
            ed.action = "edit";
            ed.resources = {resolve_path(ctx, in["save_to"].str())};
            ed.title = "Save the response of " + url + " to " + ed.resources[0];
            ed.always = {vfs::dirname(ed.resources[0]) + "/*"};
            needs.push_back(ed);
        }
        return needs;
    }

    ToolResult execute(const Json& in, ToolContext& ctx) override {
        std::string url = url_of(in), method = method_of(in);
        if (!starts_with(url, "http://") && !starts_with(url, "https://")) return ToolResult::fail("Only http:// and https:// URLs are supported");
        std::string data_dir = ctx.engine ? ctx.engine->data_dir() : "/switch/OpenCodeNX";

        // The session, held for the whole call so two calls on one session
        // see each other's cookies.
        WebSession sess;
        sess.name = trim(in["session"].str());
        std::unique_lock<std::mutex> hold;
        if (!sess.name.empty()) {
            if (!web_session_name_ok(sess.name)) return ToolResult::fail("Session names use letters, digits, '.', '_' and '-' (64 at most)");
            hold = std::unique_lock<std::mutex>(web_session_lock(sess.name));
            if (!in["clear_session"].boolean()) web_session_load(data_dir, sess);
            for (const auto& h : in["session_headers"].items()) {
                auto& hs = sess.headers;
                hs.erase(std::remove_if(hs.begin(), hs.end(), [&](const auto& x) { return to_lower(x.first) == to_lower(h.first); }), hs.end());
                if (!scalar(h.second).empty()) hs.emplace_back(h.first, scalar(h.second));
            }
        }

        // Headers: the session's, then this call's (which win).
        std::vector<std::pair<std::string, std::string>> headers = sess.headers;
        auto set_header = [&](const std::string& k, const std::string& v) {
            headers.erase(std::remove_if(headers.begin(), headers.end(), [&](const auto& x) { return to_lower(x.first) == to_lower(k); }),
                          headers.end());
            headers.emplace_back(k, v);
        };
        for (const auto& h : in["headers"].items()) set_header(h.first, scalar(h.second));
        if (!in["auth"].str().empty()) set_header("Authorization", "Basic " + base64_encode(in["auth"].str()));
        auto has_header = [&](const char* name) {
            return std::any_of(headers.begin(), headers.end(), [&](const auto& h) { return header_named(h, name); });
        };

        // The body.
        std::string body, err;
        if (in.has("json")) {
            body = in["json"].dump();
            if (!has_header("content-type")) set_header("Content-Type", "application/json");
        } else if (in["files"].is_array() && !in["files"].empty()) {
            std::string boundary = "----OpenCodeNX" + std::to_string(random_u64() % 1000000000000ULL);
            for (const auto& f : in["form"].items())
                body += "--" + boundary + "\r\nContent-Disposition: form-data; name=\"" + quote_field(f.first) + "\"\r\n\r\n" + scalar(f.second) + "\r\n";
            for (const auto& f : in["files"].elements()) {
                std::string path = resolve_path(ctx, f["path"].str()), data;
                if (!vfs::is_file(path) || !vfs::read_file(path, data, 256u << 20, &err))
                    return ToolResult::fail("Cannot read " + path + (err.empty() ? "" : ": " + err));
                std::string fname = f["filename"].str(vfs::basename(path)), type = f["type"].str(nxsh::mime_type(path));
                body += "--" + boundary + "\r\nContent-Disposition: form-data; name=\"" + quote_field(f["field"].str("file")) + "\"; filename=\"" +
                        quote_field(fname) + "\"\r\nContent-Type: " + type + "\r\n\r\n" + data + "\r\n";
            }
            body += "--" + boundary + "--\r\n";
            set_header("Content-Type", "multipart/form-data; boundary=" + boundary);
        } else if (in["form"].is_object()) {
            for (const auto& f : in["form"].items())
                body += (body.empty() ? "" : "&") + http::url_encode(f.first) + "=" + http::url_encode(scalar(f.second));
            if (!has_header("content-type")) set_header("Content-Type", "application/x-www-form-urlencoded");
        } else if (!in["body_file"].str().empty()) {
            std::string path = resolve_path(ctx, in["body_file"].str());
            if (!vfs::is_file(path) || !vfs::read_file(path, body, 256u << 20, &err))
                return ToolResult::fail("Cannot read " + path + (err.empty() ? "" : ": " + err));
            if (!has_header("content-type")) set_header("Content-Type", nxsh::mime_type(path));
        } else {
            body = in["body"].str();
        }

        // Where a download goes.
        std::string save = in["save_to"].str().empty() ? "" : resolve_path(ctx, in["save_to"].str());
        if (!save.empty()) {
            if (vfs::is_romfs(save)) return ToolResult::fail("romfs: is the app's read-only bundle; save on the SD card instead");
            if (vfs::is_dir(save) || ends_with(in["save_to"].str(), "/")) {
                std::string name = url.substr(0, url.find_first_of("?#"));
                name = name.substr(name.rfind('/') + 1);
                save = vfs::join(save, name.empty() || name.find(':') != std::string::npos ? "index.html" : name);
            }
            if (!vfs::mkdirs(vfs::dirname(save), &err) || !vfs::writable(save + ".part", &err)) return ToolResult::fail(err);
        }

        // A download that stopped part way goes on from where it stopped,
        // if the file has not changed since (If-Range).
        uint64_t have = 0;
        std::string part = save.empty() ? "" : save + ".part", tag_file = part + ".tag", validator;
        if (!save.empty() && method == "GET" && in["resume"].boolean(true) && vfs::is_file(part)) {
            have = (uint64_t)vfs::stat(part).size;
            vfs::read_file(tag_file, validator, 1024);
            if (have > 0 && !has_header("range")) {
                set_header("Range", "bytes=" + std::to_string(have) + "-");
                if (!validator.empty()) set_header("If-Range", validator);
            } else have = 0;
        }
        bool appending = false;
        uint64_t total = 0;
        int64_t last_update = 0;

        // The requests, one per redirect, so a method changes as browsers
        // change it and cookies are kept between them.
        bool follow = in["follow_redirects"].boolean(true);
        long timeout = std::clamp<long>((long)in["timeout"].integer(30), 1, 300);
        std::vector<std::string> hops;
        http::Response res;
        FILE* out = nullptr;
        bool write_failed = false;
        uint64_t saved = 0;
        for (int hop = 0;; hop++) {
            http::Request req;
            req.method = method;
            req.url = url;
            req.headers = headers;
            req.body = body;
            req.follow_redirects = false;
            req.timeout_sec = timeout;
            req.max_body = 32u << 20;
            req.cancel = ctx.cancel;
            req.cookies = &sess.cookies;
            if (!save.empty()) {
                req.on_headers = [&](long status, const std::vector<std::pair<std::string, std::string>>& hs) {
                    auto get = [&](const char* name) {
                        for (const auto& h : hs) if (to_lower(h.first) == name) return h.second;
                        return std::string();
                    };
                    // 206 from where the part ends: append; anything else starts over.
                    appending = status == 206 && have > 0 && starts_with(get("content-range"), "bytes " + std::to_string(have) + "-");
                    if (status == 206 && !appending) return false;
                    uint64_t len = strtoull(get("content-length").c_str(), nullptr, 10);
                    total = len ? len + (appending ? have : 0) : 0;
                    std::string tag = get("etag");
                    if (tag.empty() || starts_with(tag, "W/")) tag = get("last-modified");
                    if (!appending) {
                        if (tag.empty()) vfs::remove_file(tag_file);
                        else vfs::write_file(tag_file, tag);
                    }
                    return true;
                };
                req.on_data = [&](const char* d, size_t n) {
                    if (!out && !(out = fopen(vfs::real(part).c_str(), appending ? "ab" : "wb"))) { write_failed = true; return false; }
                    if (fwrite(d, 1, n, out) != n) { write_failed = true; return false; }
                    saved += n;
                    return true;
                };
                req.on_progress = [&](uint64_t now, uint64_t) {
                    int64_t t = now_ms();
                    if (ctx.update && saved && t - last_update > 250) {
                        last_update = t;
                        uint64_t done = saved + (appending ? have : 0);
                        Json p = Json::object();
                        p["done"] = (double)done;
                        if (total) p["total"] = (double)total;
                        ctx.update(title(in), Json::object().set("progress", p));
                    }
                    (void)now;
                    return true;
                };
            }
            res = http::perform(req);
            bool redirect = res.status == 301 || res.status == 302 || res.status == 303 || res.status == 307 || res.status == 308;
            if (!follow || !redirect || res.redirect_url.empty() || !res.error.empty()) break;
            if (hop == 10) return ToolResult::fail("Too many redirects (" + join(hops, " -> ") + ")");
            hops.push_back(std::to_string(res.status) + " " + res.redirect_url);
            if ((res.status == 303 && method != "HEAD") || ((res.status == 301 || res.status == 302) && method == "POST")) {
                method = "GET";
                body.clear();
                headers.erase(std::remove_if(headers.begin(), headers.end(), [](const auto& h) {
                                  return header_named(h, "content-type") || header_named(h, "content-length");
                              }), headers.end());
            }
            // Credentials stay with the host they were given for.
            if (scheme_host(res.redirect_url) != scheme_host(url))
                headers.erase(std::remove_if(headers.begin(), headers.end(), [](const auto& h) {
                                  return header_named(h, "authorization") || header_named(h, "cookie");
                              }), headers.end());
            url = res.redirect_url;
        }
        if (out && fclose(out) != 0) write_failed = true;

        // The session is saved whatever the answer: a server can set cookies
        // on errors too.
        std::string save_err;
        if (!sess.name.empty() && !web_session_save(data_dir, sess, &save_err)) save_err = "the session could not be saved: " + save_err;
        // What a stopped download got stays, to be resumed.
        auto kept = [&]() -> std::string {
            if (save.empty()) return "";
            uint64_t n = vfs::is_file(part) ? (uint64_t)vfs::stat(part).size : 0;
            if (method != "GET" || !n || write_failed) { vfs::remove_file(part); vfs::remove_file(tag_file); return ""; }
            return " " + human_bytes(n) + (total ? " of " + human_bytes(total) : "") + " are kept in " + part +
                   "; the same call resumes the download.";
        };
        if (res.cancelled && !write_failed) return ToolResult::fail("Cancelled." + kept());
        if (!res.error.empty() && res.status == 0) {
            std::string k = kept();
            return ToolResult::fail("Request failed: " + res.error + (hops.empty() ? "" : " (after " + join(hops, " -> ") + ")") + (k.empty() ? "" : "." + k));
        }
        // A part that was whole already: the server has nothing past its end.
        if (!save.empty() && res.status == 416 && have > 0 && res.header("content-range") == "bytes */" + std::to_string(have)) {
            vfs::remove_file(save);
            if (!vfs::rename(part, save, &err)) return ToolResult::fail(err);
            vfs::remove_file(tag_file);
            ToolResult done;
            done.title = "416 GET " + url;
            done.output = "Saved " + human_bytes(have) + " to " + save + " (the earlier download was already complete)\n";
            done.metadata["saved"] = save;
            done.metadata["status"] = (double)416;
            return done;
        }

        ToolResult r;
        std::string ctype = to_lower(res.header("content-type"));
        r.title = std::to_string(res.status) + " " + method + " " + url;
        std::string text = res.status_line.empty() ? "HTTP " + std::to_string(res.status) : res.status_line;
        text += "\n";
        if (!hops.empty()) text += "Redirects: " + join(hops, " -> ") + "\n";
        for (const auto& h : res.headers) text += h.first + ": " + utf8_truncate(h.second, 600) + "\n";
        text += "\n";
        if (!save.empty() && res.status >= 200 && res.status < 300 && res.error.empty()) {
            if (write_failed) { vfs::remove_file(part); vfs::remove_file(tag_file); return ToolResult::fail("Writing " + save + " failed (SD card full?)"); }
            if (!out) vfs::write_file(part, "");
            vfs::remove_file(save);
            if (!vfs::rename(part, save, &err)) return ToolResult::fail(err);
            vfs::remove_file(tag_file);
            text += "Saved " + human_bytes(saved + (appending ? have : 0)) + " to " + save +
                    (appending ? " (resumed after " + human_bytes(have) + ")" : "") + "\n";
            r.metadata["saved"] = save;
        } else {
            if (!save.empty()) {
                std::string k = res.status >= 200 && res.status < 300 ? kept() : "";
                if (k.empty() && !(res.status >= 200 && res.status < 300)) {
                    // An error page: a part from before stays for a later try.
                    if (!have) { vfs::remove_file(part); vfs::remove_file(tag_file); }
                }
                if (res.error.empty() && res.status) text += "(Not saved: the status is " + std::to_string(res.status) + ".)\n";
                else if (!k.empty()) text += "(Not saved yet:" + k + ")\n";
            }
            if (!res.error.empty()) text += "(The transfer stopped: " + res.error + ")\n";
            const std::string& b = res.body;
            size_t n = std::min<size_t>(b.size(), 4096), bad = 0;
            bool binary = false;
            for (size_t i = 0; i < n && !binary; i++) {
                unsigned char c = (unsigned char)b[i];
                binary = c == 0;
                if (c < 8 || (c > 13 && c < 32)) bad++;
            }
            binary = binary || (n && bad * 10 > n);
            if (starts_with(ctype, "image/") && ctx.engine && ctx.engine->model_supports_images(ctx.session_id) && b.size() < (8u << 20)) {
                r.images.push_back({ctype.substr(0, ctype.find(';')), base64_encode(b)});
                text += "(An image of " + human_bytes(b.size()) + ", attached.)\n";
            } else if (binary) {
                text += "(A binary body of " + human_bytes(b.size()) + "; give save_to to keep it.)\n";
            } else {
                std::string s = utf8_sanitize(b), format = in["format"].str("raw");
                if (contains(ctype, "html") && format == "markdown") s = html_to_markdown(s, url);
                else if (contains(ctype, "html") && format == "text") s = html_to_text(s);
                text += s;
            }
        }
        if (!sess.name.empty())
            text += (ends_with(text, "\n") ? "" : "\n") + std::string("[session ") + sess.name + ": " + std::to_string(sess.cookies.size()) +
                    (sess.cookies.size() == 1 ? " cookie" : " cookies") + (save_err.empty() ? "" : "; " + save_err) + "]\n";
        size_t max_bytes = ctx.engine ? (size_t)ctx.engine->config().tool_max_bytes * 2 : 100 * 1024;
        bool cut = false;
        r.output = truncate_output(text, max_bytes, 4000, ctx.engine ? ctx.engine->tool_output_path(ctx.call_id) : "", &cut);
        r.metadata["status"] = (double)res.status;
        r.metadata["method"] = method;
        r.metadata["url"] = url;
        r.metadata["content_type"] = ctype;
        r.metadata["bytes"] = (double)(save.empty() ? res.body.size() : saved);
        r.metadata["truncated"] = cut;
        if (!sess.name.empty()) {
            r.metadata["session"] = sess.name;
            r.metadata["cookies"] = (double)sess.cookies.size();
        }
        return r;
    }
};

}  // namespace

void register_http_tool(ToolRegistry& reg) { reg.add(std::make_unique<HttpTool>()); }

}  // namespace oc
