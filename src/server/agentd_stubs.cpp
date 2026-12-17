// agentd_stubs.cpp — what the headless agent leaves to the app (only the
// agent's build has this file): the paired PC, git's colours in the Files
// tab, and a short MIME table for the http tool's uploads.
#include <string>
#include <vector>

#include "core/json.hpp"
#include "core/nxsh.hpp"
#include "core/nxsh_git.hpp"
#include "core/runner.hpp"

namespace oc::runner {

void Hub::init(const std::string&) {}
std::string Hub::console_id() { return ""; }
Json Hub::pair(const Json&, const std::string&, std::string* err) {
    if (err) *err = "OpenCodeNX is closed on the console: open it there to pair a PC";
    return Json::object();
}
std::vector<Pc> Hub::list() { return {}; }
bool Hub::remove(const std::string&) { return false; }
std::string Hub::key_of(const std::string&) { return ""; }
void Hub::serve(int, const std::string&, const std::string&) {}
void Hub::drop() {}
void Hub::listen(const void*, std::function<void()>) {}
void Hub::unlisten(const void*) {}
Hub& hub() {
    static Hub h;
    return h;
}
std::string session_key(const std::string&, const std::string&, const std::string&) { return ""; }

}  // namespace oc::runner

namespace oc::nxsh::git {

bool work_status(const std::string&, std::vector<WorkFile>&, std::string*, bool) { return false; }
std::vector<bool> ignored_paths(const std::vector<std::string>& vpaths) { return std::vector<bool>(vpaths.size(), false); }

}  // namespace oc::nxsh::git

namespace oc::nxsh {

std::string mime_type(const std::string& path) {
    static const std::pair<const char*, const char*> k[] = {
        {".txt", "text/plain"}, {".html", "text/html"}, {".htm", "text/html"}, {".css", "text/css"},
        {".js", "text/javascript"}, {".json", "application/json"}, {".xml", "application/xml"},
        {".png", "image/png"}, {".jpg", "image/jpeg"}, {".jpeg", "image/jpeg"}, {".gif", "image/gif"},
        {".webp", "image/webp"}, {".svg", "image/svg+xml"}, {".pdf", "application/pdf"},
        {".zip", "application/zip"}, {".gz", "application/gzip"}, {".mp3", "audio/mpeg"},
        {".mp4", "video/mp4"}, {".csv", "text/csv"}, {".md", "text/markdown"}};
    size_t dot = path.rfind('.');
    std::string ext = dot == std::string::npos ? "" : path.substr(dot);
    for (auto& c : ext) c = (char)tolower((unsigned char)c);
    for (auto& e : k)
        if (ext == e.first) return e.second;
    return "application/octet-stream";
}

}  // namespace oc::nxsh
