// references.cpp — what the config names from outside the project, as in
// OpenCode: folders and Git repositories the agent may look in ("references"),
// and "instructions" and "skills" that are at an address. What is on the web
// is kept in <data>/repos and <data>/cache, and asked for again once a day.
#include <algorithm>
#include <cstring>
#include <map>
#include <mutex>

#include "../platform/platform.hpp"
#include "engine.hpp"
#include "http.hpp"
#include "nxsh.hpp"
#include "vfs.hpp"

namespace oc {

using Lock = std::unique_lock<std::recursive_mutex>;

namespace {

constexpr int64_t kDay = 24 * 3600 * 1000ll, kAgain = 5 * 60 * 1000;

std::string hash_of(const std::string& s) {
    uint64_t h = 1469598103934665603ull;
    for (unsigned char c : s) h = (h ^ c) * 1099511628211ull;
    char b[17];
    snprintf(b, sizeof b, "%016llx", (unsigned long long)h);
    return b;
}

bool host_like(const std::string& s) {
    return s.find('.') != std::string::npos || s.find(':') != std::string::npos || s == "localhost";
}

// One name in a path: nothing that leaves the folder it is put in.
bool safe_segment(const std::string& s) {
    if (s.empty() || s == "." || s == ".." || s.size() > 200) return false;
    for (unsigned char c : s)
        if (c < 32 || strchr("/\\:*?\"<>|#%", c)) return false;
    return true;
}

bool safe_path(const std::string& s) {
    if (s.empty() || s[0] == '/') return false;
    for (const auto& p : split(s, '/', true))
        if (!safe_segment(p)) return false;
    return true;
}

}  // namespace

bool is_url(const std::string& s) { return starts_with(s, "https://") || starts_with(s, "http://"); }

bool parse_repository(const std::string& input, std::string& remote, std::string& folder) {
    std::string in = trim(input);
    while (!in.empty() && in.back() == '/') in.pop_back();
    if (in.empty() || in[0] == '-') return false;
    std::string host, path;
    bool given = false;   // the address is used as it was written
    if (starts_with(in, "github:")) {
        host = "github.com";
        path = in.substr(7);
    } else if (size_t s = in.find("://"); s != std::string::npos) {
        std::string scheme = in.substr(0, s), rest = in.substr(s + 3);
        if (scheme != "https" && scheme != "http" && scheme != "ssh" && scheme != "git" && scheme != "file") return false;
        size_t slash = rest.find('/');
        if (slash == std::string::npos) return false;
        host = scheme == "file" ? "file" : rest.substr(0, slash);
        path = rest.substr(slash + 1);
        given = true;
    } else {
        size_t colon = in.find(':'), slash = in.find('/');
        if (colon != std::string::npos && (slash == std::string::npos || colon < slash)) {   // git@host:owner/repo
            host = in.substr(0, colon);
            path = in.substr(colon + 1);
            given = true;
        } else if (slash != std::string::npos && host_like(in.substr(0, slash))) {
            host = in.substr(0, slash);
            path = in.substr(slash + 1);
        } else {   // owner/repo: GitHub's
            if (std::count(in.begin(), in.end(), '/') != 1) return false;
            host = "github.com";
            path = in;
        }
    }
    if (size_t at = host.rfind('@'); at != std::string::npos) host = host.substr(at + 1);
    if (ends_with(path, ".git")) path.resize(path.size() - 4);
    std::string dir = replace_all(host, ":", "_");
    if (!safe_segment(dir) || !safe_path(path)) return false;
    remote = given ? in : "https://" + host + "/" + path + ".git";
    folder = dir + "/" + path;
    return true;
}

std::string Engine::reference_path(const Reference& r) const {
    if (r.repository.empty()) return r.path;
    std::string remote, folder;
    if (!parse_repository(r.repository, remote, folder)) return "";
    return data_dir_ + "/repos/" + folder + (r.branch.empty() ? "" : "@" + replace_all(r.branch, "/", "_"));
}

std::string Engine::instructions_cache(const std::string& url) const { return data_dir_ + "/cache/instructions/" + hash_of(url) + ".md"; }
std::string Engine::skills_cache(const std::string& url) const { return data_dir_ + "/cache/skills/" + hash_of(url); }

Json Engine::reference_list() {
    std::vector<Reference> refs;
    {
        Lock lk(mu_);
        refs = config_.references;
    }
    std::lock_guard<std::mutex> g(remote_mu_);
    Json out = Json::array();
    for (const auto& r : refs) {
        std::string path = reference_path(r);
        if (path.empty()) continue;
        Json src = Json::object();
        src["type"] = r.repository.empty() ? "local" : "git";
        if (r.repository.empty()) src["path"] = path;
        else {
            src["repository"] = r.repository;
            if (!r.branch.empty()) src["branch"] = r.branch;
        }
        Json j = Json::object();
        j["name"] = r.name;
        j["path"] = path;
        if (!r.description.empty()) j["description"] = r.description;
        if (r.hidden) j["hidden"] = true;
        j["source"] = src;
        // Ours, for the status pages (the /api route leaves them out).
        auto e = remote_errors_.find("repo:" + path);
        j["status"] = vfs::is_dir(path) ? "ready" : e != remote_errors_.end() ? "failed" : r.repository.empty() ? "missing" : "waiting";
        if (e != remote_errors_.end()) j["error"] = e->second;
        out.push_back(j);
    }
    return out;
}

std::string Engine::references_text() {
    std::string out;
    for (const auto& r : config_.references) {
        std::string path = r.hidden ? "" : reference_path(r);
        if (path.empty() || !vfs::is_dir(path)) continue;
        out += "  <reference>\n    <name>" + r.name + "</name>\n    <path>" + path + "</path>\n";
        if (!r.description.empty()) out += "    <description>" + r.description + "</description>\n";
        out += "  </reference>\n";
    }
    if (out.empty()) return out;
    return "\n\nProject references provide additional directories that can be accessed when relevant.\n<available_references>\n" + out +
           "</available_references>";
}

// ── Downloads (the app's: the chat agent reads what is there) ──

#ifndef OCNX_AGENTD
namespace {

bool fetch(const std::string& url, std::string& body, const std::atomic<bool>* cancel, std::string& err) {
    http::Request q;
    q.url = url;
    q.timeout_sec = 60;
    q.max_body = 2u << 20;
    q.cancel = cancel;
    http::Response r = http::perform(q);
    if (!r.ok()) {
        err = !r.error.empty() ? r.error : url + " answered " + std::to_string(r.status);
        return false;
    }
    body = std::move(r.body);
    return true;
}

bool git(const std::string& script, const std::atomic<bool>* cancel, std::string& err) {
    nxsh::Options o;
    o.cancel = cancel;
    o.timeout_ms = 10 * 60 * 1000;
    o.env["HOME"] = vfs::home();
    nxsh::Result r = nxsh::run(script, o);
    if (r.exit_code == 0) return true;
    err = trim(r.output);
    if (size_t f = err.rfind("fatal: "); f != std::string::npos) err = err.substr(f);
    if (err.empty()) err = "git ended with code " + std::to_string(r.exit_code);
    return false;
}

bool get_repo(const std::string& remote, const std::string& branch, const std::string& path, const std::atomic<bool>* cancel, std::string& err) {
    if (vfs::is_dir(path + "/.git"))   // ours alone: whatever was changed in it goes
        return git("git -C " + shell_quote(path) + " fetch -q --depth 1 origin " + shell_quote(branch.empty() ? "HEAD" : branch) + " && git -C " +
                       shell_quote(path) + " reset -q --hard FETCH_HEAD",
                   cancel, err);
    // Made beside it and moved: what is there is whole.
    std::string tmp = path + ".part";
    if (vfs::exists(tmp)) vfs::remove_tree(tmp);
    if (!vfs::mkdirs(vfs::dirname(path), &err)) return false;
    if (!git("git clone -q --depth 1 " + (branch.empty() ? "" : "--branch " + shell_quote(branch) + " ") + "-- " + shell_quote(remote) + " " + shell_quote(tmp),
             cancel, err)) {
        if (vfs::exists(tmp)) vfs::remove_tree(tmp);
        return false;
    }
    return vfs::rename(tmp, path, &err);
}

// OpenCode's skill index: {"skills": [{"name", "version", "files"}]}, each
// file at <url>/<name>/<file>.
bool get_skills(const std::string& url, const std::string& dir, const std::atomic<bool>* cancel, std::string& err) {
    std::string base = url, text;
    while (!base.empty() && base.back() == '/') base.pop_back();
    if (!fetch(base + "/index.json", text, cancel, err)) return false;
    Json index = Json::parse_or(text);
    if (!index["skills"].is_array()) { err = base + "/index.json lists no skills"; return false; }
    size_t n = 0;
    for (const auto& s : index["skills"].elements()) {
        std::string name = s["name"].str(), own = name + ".md";
        if (!safe_segment(name) || ++n > 100) continue;
        std::vector<std::string> files;
        bool ok = false, safe = true;
        for (const auto& f : s["files"].elements()) {
            files.push_back(f.str());
            ok |= f.str() == "SKILL.md" || f.str() == own;
            safe &= safe_path(f.str());
        }
        if (!ok || !safe || files.size() > 100) continue;
        std::string root = dir + "/" + name, tmp = root + ".part";
        if (vfs::exists(tmp)) vfs::remove_tree(tmp);
        bool all = true;
        for (const auto& f : files) {
            std::string body, at = tmp + "/" + (f == own ? "SKILL.md" : f);
            std::vector<std::string> parts;
            for (const auto& p : split(name + "/" + f, '/', true)) parts.push_back(http::url_encode(p));
            all = fetch(base + "/" + join(parts, "/"), body, cancel, err) && vfs::mkdirs(vfs::dirname(at), &err) &&
                  vfs::write_file(at, body, false, &err);
            if (!all) break;
        }
        if (all) {
            if (vfs::exists(root)) vfs::remove_tree(root);
            all = vfs::rename(tmp, root, &err);
        }
        if (!all) {
            if (vfs::exists(tmp)) vfs::remove_tree(tmp);
            return false;
        }
    }
    return true;
}

}  // namespace
#endif

void Engine::refresh_remote() {
#ifdef OCNX_AGENTD
    remote_next_ = INT64_MAX;
#else
    if (shut_down_) return;
    if (remote_busy_.exchange(true)) { remote_again_ = true; return; }   // once more when it is done
    struct Job { std::string key, what, branch, path; };
    std::vector<Job> jobs;
    {
        Lock lk(mu_);
        for (const auto& r : config_.references) {
            std::string remote, folder, path = reference_path(r);
            if (r.repository.empty() || path.empty() || !parse_repository(r.repository, remote, folder)) continue;
            jobs.push_back({"repo:" + path, remote, r.branch, path});
        }
        for (const auto& u : config_.instructions)
            if (is_url(u)) jobs.push_back({"text:" + u, u, "", instructions_cache(u)});
        for (const auto& u : config_.skill_paths)
            if (is_url(u)) jobs.push_back({"skills:" + u, u, "", skills_cache(u)});
    }
    if (jobs.empty()) {
        remote_next_ = INT64_MAX;
        remote_busy_ = false;
        return;
    }
    remote_next_ = now_ms() + kAgain;
    remote_cancel_ = false;
    bool started = platform::try_spawn_thread([this, jobs] {
        const std::string stamps = data_dir_ + "/cache/remote.json";
        std::string text;
        vfs::read_file(stamps, text, 1u << 20);
        Json at = Json::parse_or(text);
        if (!at.is_object()) at = Json::object();
        bool changed = false;
        int64_t next = now_ms() + kDay;
        for (const auto& j : jobs) {
            if (remote_cancel_.load()) break;
            int64_t due = at[j.key].integer() + kDay, now = now_ms();
            if (vfs::exists(j.path) && due > now && due <= now + kDay) { next = std::min(next, due); continue; }
            std::string err, body;
            bool ok = false;
            if (starts_with(j.key, "repo:")) ok = get_repo(j.what, j.branch, j.path, &remote_cancel_, err);
            else if (starts_with(j.key, "skills:")) ok = get_skills(j.what, j.path, &remote_cancel_, err);
            else ok = fetch(j.what, body, &remote_cancel_, err) && vfs::mkdirs(vfs::dirname(j.path), &err) && vfs::write_file_atomic(j.path, body, &err);
            if (remote_cancel_.load()) break;
            if (ok) {
                at[j.key] = (double)now_ms();
                vfs::mkdirs(vfs::dirname(stamps));
                vfs::write_file_atomic(stamps, at.dump());
                changed = true;
            } else {
                next = std::min(next, now_ms() + kAgain);
            }
            std::lock_guard<std::mutex> g(remote_mu_);
            if (ok) remote_errors_.erase(j.key);
            else remote_errors_[j.key] = err;
        }
        if (changed && !remote_cancel_.load()) {
            Lock lk(mu_);
            load_skills();
        }
        remote_busy_ = false;
        remote_next_ = remote_again_.exchange(false) ? 0 : next;
        if (changed) emit("reference.updated", Json::object());
    }, 256 * 1024);
    if (!started) remote_busy_ = false;
#endif
}

}  // namespace oc
