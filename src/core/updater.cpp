// updater.cpp — see updater.hpp.
#include "updater.hpp"

#include <atomic>
#include <chrono>
#include <thread>
#include <cstring>
#include <mutex>
#include <vector>

#include "http.hpp"
#include "util.hpp"
#include "vfs.hpp"
#include "../platform/platform.hpp"

#ifndef APP_VERSION
#define APP_VERSION "0.0.0-dev"
#endif

namespace oc::updater {

namespace {
std::mutex mu;
State st = State::Idle;
Release rel;
std::string err;
float prog = 0;
std::atomic<bool> cancel_flag{false};
std::atomic<bool> worker{false};
bool then_download = false;   // "Update now" while the release had no file yet
bool restart = false;
std::string self = "/switch/OpenCodeNX/OpenCodeNX.nro";

using Lock = std::lock_guard<std::mutex>;

std::vector<int> parts(const std::string& v) {
    std::vector<int> out;
    size_t i = 0;
    while (i < v.size() && (v[i] == 'v' || v[i] == 'V' || v[i] == ' ')) i++;
    while (i < v.size() && out.size() < 4) {
        if (v[i] < '0' || v[i] > '9') break;
        int n = 0;
        while (i < v.size() && v[i] >= '0' && v[i] <= '9') n = n * 10 + (v[i++] - '0');
        out.push_back(n);
        if (i < v.size() && v[i] == '.') i++;
        else break;
    }
    return out;
}

void finish(State s, const std::string& e = "") {
    Lock lk(mu);
    st = s;
    err = e;
}

void download_now();

void check_now() {
    http::Request req;
    req.url = std::string("https://api.github.com/repos/") + kRepo + "/releases/latest";
    req.headers = {{"Accept", "application/vnd.github+json"}};
    req.timeout_sec = 15;
    req.max_body = 512 * 1024;
    req.cancel = &cancel_flag;
    http::Response res = http::perform(req);
    auto failed = [](const std::string& why) {
        Lock lk(mu);
        bool from_update = then_download && !rel.version.empty();
        then_download = false;
        st = from_update ? State::UpdateAvailable : State::Error;
        err = why;
    };
    if (!res.error.empty()) return failed("Network error: " + res.error);
    if (res.status == 404) return failed("No release has been published yet");
    if (res.status != 200) return failed("GitHub answered HTTP " + std::to_string(res.status));
    Release r;
    if (!parse_release(Json::parse_or(res.body, Json()), r)) return failed("Could not read the release");
    bool go;
    {
        Lock lk(mu);
        rel = r;
        st = version_greater(r.version, APP_VERSION) ? State::UpdateAvailable : State::NoUpdate;
        err.clear();
        go = then_download && st == State::UpdateAvailable && !r.url.empty() && r.size > 0 && !cancel_flag;
        then_download = false;
        if (go) {
            prog = 0;
            st = State::Downloading;
        }
    }
    if (go) download_now();
}

void download_now() {
    Release r;
    {
        Lock lk(mu);
        r = rel;
    }
    std::string next = self + ".new";
    auto fail = [&](const std::string& why) {
        vfs::remove_file(next);
        finish(State::UpdateAvailable, why);
    };
    http::Response res = http::download(r.url, next, [&](uint64_t now, uint64_t total) {
        uint64_t want = r.size ? r.size : total;
        if (want) {
            Lock lk(mu);
            prog = (float)((double)now / (double)want);
        }
        return !cancel_flag.load();
    }, &cancel_flag);
    if (cancel_flag) {
        vfs::remove_file(next);
        finish(State::UpdateAvailable);
        return;
    }
    if (!res.ok()) return fail(res.error.empty() ? "GitHub answered HTTP " + std::to_string(res.status) : "Network error: " + res.error);
    std::string why;
    if (!verify_download(next, r, &why)) return fail(why);
    {
        Lock lk(mu);
        prog = 1;
    }
    finish(State::Ready);
}

bool run_worker(void (*fn)()) {
    bool expected = false;
    if (!worker.compare_exchange_strong(expected, true)) return false;
    platform::spawn_thread([fn] {
        fn();
        worker = false;
    }, 256 * 1024);
    return true;
}
}  // namespace

const char* current_version() { return APP_VERSION; }

bool is_dev_build() {
    std::string v = APP_VERSION;
    auto p = parts(v);
    return v.find("dev") != std::string::npos || p.empty() || (p[0] == 0 && (p.size() < 2 || p[1] == 0) && (p.size() < 3 || p[2] == 0));
}

bool version_greater(const std::string& a, const std::string& b) {
    auto pa = parts(a), pb = parts(b);
    while (pa.size() < pb.size()) pa.push_back(0);
    while (pb.size() < pa.size()) pb.push_back(0);
    return pa > pb;
}

bool parse_release(const Json& j, Release& out) {
    if (!j.is_object()) return false;
    std::string tag = j["tag_name"].str();
    std::string v = !tag.empty() && (tag[0] == 'v' || tag[0] == 'V') ? tag.substr(1) : tag;
    if (v.empty() || v.size() > 24 || parts(v).size() < 2) return false;
    if (j["draft"].boolean(false) || j["prerelease"].boolean(false)) return false;
    Release r;
    r.version = v;
    r.notes = j["body"].str();
    if (r.notes.size() > 12000) r.notes = utf8_truncate(r.notes, 12000);
    for (const auto& a : j["assets"].elements()) {
        if (a["name"].str() != kAsset) continue;
        r.url = a["browser_download_url"].str();
        r.size = (uint64_t)std::max<int64_t>(0, a["size"].integer());
        std::string d = a["digest"].str();
        if (d.rfind("sha256:", 0) == 0) r.sha256 = to_lower(d.substr(7));
        break;
    }
    out = r;
    return true;
}

bool verify_download(const std::string& vpath, const Release& r, std::string* why) {
    std::string data;
    if (!vfs::read_file(vpath, data, 128u << 20)) {
        if (why) *why = "Could not read the download";
        return false;
    }
    if (r.size && data.size() != r.size) {
        if (why) *why = "The download is incomplete";
        return false;
    }
    if (!r.sha256.empty() && sha256_hex(data) != r.sha256) {
        if (why) *why = "The download does not match the release";
        return false;
    }
    if (data.size() < 0x14 || memcmp(data.data() + 0x10, "NRO0", 4) != 0) {
        if (why) *why = "The download is not an NRO";
        return false;
    }
    return true;
}

void start_check() {
    {
        Lock lk(mu);
        if (st == State::Checking || st == State::Downloading || st == State::Ready) return;
        st = State::Checking;
        err.clear();
        cancel_flag = false;
    }
    if (!run_worker(check_now)) finish(State::Error, "An update check is already running");
}

void start_download() {
    bool has_file;
    {
        Lock lk(mu);
        if (st == State::Checking || st == State::Downloading || st == State::Ready) return;
        has_file = !rel.url.empty() && rel.size > 0;
        cancel_flag = false;
        if (!has_file) {
            then_download = true;
            st = State::Checking;
        } else {
            prog = 0;
            st = State::Downloading;
        }
        err.clear();
    }
    if (!run_worker(has_file ? download_now : check_now)) finish(State::UpdateAvailable, "Busy, try again in a moment");
}

void cancel() {
    Lock lk(mu);
    cancel_flag = true;
    then_download = false;
}

bool shutdown(int timeout_ms) {
    cancel();
    for (int waited = 0; worker.load() && waited < timeout_ms; waited += 20)
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    return !worker.load();
}

State state() {
    Lock lk(mu);
    return st;
}

Release latest() {
    Lock lk(mu);
    return rel;
}

std::string error() {
    Lock lk(mu);
    return err;
}

float progress() {
    Lock lk(mu);
    return prog;
}

Json status_json() {
    Lock lk(mu);
    static const char* names[] = {"idle", "checking", "available", "none", "error", "downloading", "ready"};
    Json j = Json::object();
    j["state"] = names[(int)st];
    j["current"] = APP_VERSION;
    j["dev"] = is_dev_build();
    j["latest"] = rel.version;
    j["notes"] = rel.notes;
    j["size"] = (double)rel.size;
    j["has_file"] = !rel.url.empty();
    j["progress"] = prog;
    j["error"] = err;
    return j;
}

void set_self_path(const std::string& argv0) {
    std::string p = argv0;
    if (p.size() > 1 && p.front() == '"' && p.back() == '"') p = p.substr(1, p.size() - 2);
    if (p.rfind("sdmc:/", 0) == 0 && p.size() > 10) self = p.substr(5);
}

std::string self_path() { return self; }

void clean_leftovers() {
    vfs::remove_file(self + ".part");
    vfs::remove_file(self + ".new.part");
    vfs::remove_file(self + ".old");
    if (state() != State::Ready) vfs::remove_file(self + ".new");
}

void request_restart() { restart = true; }
bool restart_requested() { return restart; }

bool finish_install() {
    if (state() != State::Ready) return false;
    std::string next = self + ".new", old = self + ".old";
    if (!vfs::is_file(next)) return false;
    vfs::remove_file(old);
    if (!vfs::rename(self, old)) return false;   // this copy stays as it is
    if (!vfs::rename(next, self)) {
        vfs::rename(old, self);
        return false;
    }
    return true;
}

}  // namespace oc::updater
