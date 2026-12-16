// updater.cpp — see updater.hpp.
#include "updater.hpp"

#include <atomic>
#include <chrono>
#include <thread>
#include <cstdio>
#include <cstring>
#include <functional>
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
std::string api_base = "https://api.github.com";
TestReport test;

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

// The latest release, from GitHub.
bool fetch_release(Release& r, std::string& why) {
    http::Request req;
    req.url = api_base + "/repos/" + kRepo + "/releases/latest";
    req.headers = {{"Accept", "application/vnd.github+json"}};
    req.timeout_sec = 15;
    req.max_body = 512 * 1024;
    req.cancel = &cancel_flag;
    http::Response res = http::perform(req);
    if (!res.error.empty()) why = "Network error: " + res.error;
    else if (res.status == 404) why = "No release has been published yet";
    else if (res.status != 200) why = "GitHub answered HTTP " + std::to_string(res.status);   // 403/429: the hourly limit
    else if (!parse_release(Json::parse_or(res.body, Json()), r)) why = "Could not read the release";
    else return true;
    return false;
}

// Downloads the release's NRO to dest, as TomoToolNX does: into dest.part,
// hashing as it arrives; a connection that stalls part way (Wi-Fi, or a
// server that keeps the socket open after the last byte) is picked up where
// it stopped with a range request, a few times. The size and the hash decide
// whether the file is whole, not how the connection ended. Then the NRO
// header is checked and the file takes dest's name.
bool fetch_asset(const Release& r, const std::string& dest, const std::function<void(float)>& on_prog, std::string& why) {
    std::string part = dest + ".part";
    vfs::remove_file(part);
    vfs::mkdirs(vfs::dirname(dest));
    FILE* f = fopen(vfs::real(part).c_str(), "wb");
    if (!f) {
        why = "Could not write to the SD card";
        return false;
    }
    Sha256 sha;
    uint64_t got = 0;
    bool write_failed = false;
    http::Response res;
    for (int attempt = 0; attempt < 5 && !cancel_flag; attempt++) {
        if (r.size && got == r.size) break;
        const uint64_t from = got;
        http::Request req;
        req.url = r.url;
        req.low_speed_time_sec = 20;   // no limit on the whole: 38 MB on slow Wi-Fi takes a while
        req.cancel = &cancel_flag;
        if (from) req.headers.push_back({"Range", "bytes=" + std::to_string(from) + "-"});
        req.on_headers = [&](long status, const std::vector<std::pair<std::string, std::string>>&) {
            if (from && status == 200) {
                // The server ignored the range and sends the file again from the start.
                fclose(f);
                f = fopen(vfs::real(part).c_str(), "wb");
                if (!f) {
                    write_failed = true;
                    return false;
                }
                got = 0;
                sha = Sha256();
            }
            return true;
        };
        req.on_data = [&](const char* d, size_t n) {
            if (got + n > (256ull << 20)) return false;   // no NRO is that big
            if (fwrite(d, 1, n, f) != n) {
                write_failed = true;
                return false;
            }
            sha.update(d, n);
            got += n;
            if (r.size && on_prog) on_prog((float)((double)got / (double)r.size));
            return true;
        };
        res = http::perform(req);
        if (write_failed || res.ok()) break;
        if (res.status >= 400) break;   // the server said no: not worth another try
    }
    bool closed = f && fclose(f) == 0;
    auto fail = [&](const std::string& w) {
        vfs::remove_file(part);
        why = w;
        return false;
    };
    if (cancel_flag) return fail("");
    if (write_failed) return fail("Could not write to the SD card (is it full?)");
    bool whole = r.size ? got == r.size : (res.ok() && got > 0);
    if (!whole) {
        if (res.status >= 400) return fail("GitHub answered HTTP " + std::to_string(res.status));
        if (!res.error.empty()) return fail("Network error: " + res.error);
        return fail("The download is incomplete");
    }
    if (!closed) return fail("Could not write to the SD card");
    if (!r.sha256.empty() && sha.hex() != r.sha256) return fail("The download does not match the release");
    {
        char head[0x14] = {0};
        FILE* h = fopen(vfs::real(part).c_str(), "rb");
        bool nro = h && fread(head, 1, sizeof head, h) == sizeof head && memcmp(head + 0x10, "NRO0", 4) == 0;
        if (h) fclose(h);
        if (!nro) return fail("The download is not an NRO");
    }
    vfs::remove_file(dest);
    if (!vfs::rename(part, dest)) return fail("Could not write to the SD card");
    return true;
}

void check_now() {
    Release r;
    std::string why;
    if (!fetch_release(r, why)) {
        Lock lk(mu);
        bool from_update = then_download && !rel.version.empty();
        then_download = false;
        st = from_update ? State::UpdateAvailable : State::Error;
        err = why;
        return;
    }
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
    std::string why;
    bool ok = fetch_asset(r, self + ".new", [](float p) {
        Lock lk(mu);
        prog = p;
    }, why);
    if (!ok) {
        vfs::remove_file(self + ".new");
        finish(State::UpdateAvailable, why);   // cancelled: no reason
        return;
    }
    {
        Lock lk(mu);
        prog = 1;
    }
    finish(State::Ready);
}

void test_now() {
    auto step = [](bool ok, const std::string& text) {
        Lock lk(mu);
        test.steps.push_back({ok, text});
    };
    auto end = [](bool ok) {
        Lock lk(mu);
        test.running = false;
        test.done = true;
        test.ok = ok;
    };
    Release r;
    std::string why;
    if (!fetch_release(r, why)) {
        step(false, "Find the latest release on GitHub: " + why);
        return end(false);
    }
    step(true, "Latest release on GitHub: " + r.version +
                   (version_greater(r.version, APP_VERSION) ? " (newer than this copy)" : " (not newer than this copy)"));
    if (r.url.empty() || !r.size) {
        step(false, std::string("The release has no ") + kAsset + " attached");
        return end(false);
    }
    step(true, std::string(kAsset) + " is on it: " + human_bytes(r.size) + (r.sha256.empty() ? ", without a SHA-256 from GitHub" : ", with its SHA-256"));
    std::string copy = self + ".test";
    if (!fetch_asset(r, copy, [](float p) {
            Lock lk(mu);
            test.progress = p;
        }, why)) {
        step(false, "Download: " + (why.empty() ? std::string("stopped") : why));
        return end(false);
    }
    {
        Lock lk(mu);
        test.progress = 1;
    }
    step(true, std::string("Downloaded and checked: its size, ") + (r.sha256.empty() ? "" : "its SHA-256, ") + "its NRO header");
    // Installing renames this copy and the new one, next to each other.
    bool here = vfs::is_file(self);
    step(here, here ? "This copy is at " + self + ", where the update goes" : "This copy isn't at " + self + ", where the update goes");
    std::string moved = self + ".test.old";
    bool renamed = vfs::rename(copy, moved) && vfs::rename(moved, copy);
    step(renamed, renamed ? "Files next to this copy can be renamed, as installing does" : "Files next to this copy couldn't be renamed");
    vfs::remove_file(copy);
    vfs::remove_file(moved);
    end(here && renamed);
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
    // In pieces: the NRO is tens of megabytes.
    FILE* f = fopen(vfs::real(vpath).c_str(), "rb");
    if (!f) {
        if (why) *why = "Could not read the download";
        return false;
    }
    Sha256 sha;
    uint64_t size = 0;
    char head[0x14] = {0};
    std::vector<char> buf(1u << 20);
    size_t n;
    while ((n = fread(buf.data(), 1, buf.size(), f)) > 0) {
        if (size < sizeof head) memcpy(head + size, buf.data(), std::min(n, (size_t)(sizeof head - size)));
        sha.update(buf.data(), n);
        size += n;
    }
    fclose(f);
    if (r.size && size != r.size) {
        if (why) *why = "The download is incomplete";
        return false;
    }
    if (!r.sha256.empty() && sha.hex() != r.sha256) {
        if (why) *why = "The download does not match the release";
        return false;
    }
    if (size < sizeof head || memcmp(head + 0x10, "NRO0", 4) != 0) {
        if (why) *why = "The download is not an NRO";
        return false;
    }
    return true;
}

void set_api_base(const std::string& base) { api_base = base; }

void start_test() {
    {
        Lock lk(mu);
        if (test.running) return;
        if (st == State::Checking || st == State::Downloading) return;
        test = TestReport();
        test.running = true;
        cancel_flag = false;
    }
    if (!run_worker(test_now)) {
        Lock lk(mu);
        test.running = false;
        test.done = true;
        test.steps.push_back({false, "Busy with an update check: try again in a moment"});
    }
}

TestReport test_report() {
    Lock lk(mu);
    return test;
}

void start_check() {
    {
        Lock lk(mu);
        if (st == State::Checking || st == State::Downloading || st == State::Ready || test.running) return;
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
        if (st == State::Checking || st == State::Downloading || st == State::Ready || test.running) return;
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
    Json t = Json::object();
    t["running"] = test.running;
    t["done"] = test.done;
    t["ok"] = test.ok;
    t["progress"] = test.progress;
    Json steps = Json::array();
    for (const auto& s : test.steps) steps.push_back(Json::object().set("ok", s.ok).set("text", s.text));
    t["steps"] = steps;
    j["test"] = t;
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
    vfs::remove_file(self + ".test");
    vfs::remove_file(self + ".test.part");
    vfs::remove_file(self + ".test.old");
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
