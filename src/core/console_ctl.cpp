// console_ctl.cpp: see console_ctl.hpp.
#include "console_ctl.hpp"

#include <chrono>
#include <cstdlib>
#include <thread>

#include "engine.hpp"
#include "http.hpp"
#include "util.hpp"
#include "vfs.hpp"
#include "zip.hpp"
#include "../platform/platform.hpp"

namespace oc {
namespace console {

namespace {

std::string conf_path(Engine& e) { return e.data_dir() + "/console-control.json"; }

Json read_conf(Engine& e) {
    std::string text;
    Json j;
    if (vfs::read_file(conf_path(e), text) && Json::parse(text, j) && j.is_object()) return j;
    return Json::object();
}

bool write_if_changed(const std::string& path, const std::string& data, bool& changed, std::string& err) {
    std::string old;
    changed = !vfs::read_file(path, old) || old != data;
    if (!changed) return true;
    vfs::mkdirs(vfs::dirname(path));
    if (!vfs::write_file(path, data)) { err = "can't write " + path; return false; }
    return true;
}

// The Web UI's settings, for the sysmodule's turn on its port.
void put_web(Engine& e, Json& c) {
    const Config& cfg = e.config();
    Json w = Json::object();
    w["on"] = cfg.server_enabled;
    w["port"] = (double)cfg.server_port;
    w["open"] = cfg.server_password.empty() && !cfg.server_pairing;
    w["agent"] = cfg.chat_when_closed;
    c["web"] = w;
}

// The chat agent, and copies of what it reads from the app's bundle (the
// WebUI's fonts and scripts, the model list): it runs without the app, so
// it reads them from the SD card. Copied again when the app changes.
void install_agent(Engine& e) {
    std::string nsp;
    if (!zip::read_bundled("romfs:/sysmodule/agentd.nsp", nsp, 16u << 20) || nsp.empty()) return;
    bool ch;
    std::string err;
    if (!write_if_changed(std::string(kAgentDir) + "/exefs.nsp", nsp, ch, err)) return;
    std::string dir = e.config().data_dir + "/agentd/romfs", stamp;
    if (vfs::read_file(dir + "/version", stamp) && stamp == APP_VERSION) return;
    vfs::mkdirs(dir + "/web");
    std::vector<vfs::Entry> files;
    vfs::list_dir("romfs:/web", files);
    for (const auto& f : files) {
        std::string data;
        if (!f.is_dir && vfs::read_file("romfs:/web/" + f.name, data, 16u << 20)) write_if_changed(dir + "/web/" + f.name, data, ch, err);
    }
    std::string tsv, gz;
    if (zip::read_bundled("romfs:/models.tsv", tsv, 16u << 20) && zip::gzip(tsv, gz)) write_if_changed(dir + "/models.tsv.gz", gz, ch, err);
    vfs::write_file(dir + "/version", APP_VERSION);
}

}  // namespace

std::string Reply::message() const {
    if (!error.empty()) return error;
    std::string m = json["error"].str();
    if (!m.empty()) return m;
    return "the OpenCodeNX sysmodule answered " + std::to_string(status);
}

bool target(Engine& e, Target& t, std::string& err) {
    t = Target();
    const char* env = getenv("OCNXD_URL");
    std::string url = env && *env ? env : e.config().raw["console"]["url"].str();
    if (!url.empty()) {
        while (!url.empty() && url.back() == '/') url.pop_back();
        if (url.find("://") == std::string::npos) url = "http://" + url;
        if (url.find(':', url.find("://") + 3) == std::string::npos) url += ":" + std::to_string(kPort);
        const char* tok = getenv("OCNXD_TOKEN");
        t.base = url;
        t.token = tok && *tok ? tok : e.config().raw["console"]["token"].str();
        return true;
    }
    Json c = read_conf(e);
    if (!c["enabled"].boolean(true) || c["token"].str().size() < 16) {
        err = platform::is_switch()
                  ? "Console control is off. Turn it on in Settings, Console control (it installs and starts the OpenCodeNX sysmodule)."
                  : "No console is set up. Turn on Console control on the console (Settings, Console control, Local network), then put "
                    "its address and token in opencodenx.json: \"console\": {\"url\": \"http://CONSOLE-IP:4097\", \"token\": \"...\"}.";
        return false;
    }
    t.base = "http://127.0.0.1:" + std::to_string((int)c["port"].integer(kPort));
    t.token = c["token"].str();
    t.local = true;
    return true;
}

Reply call(const Target& t, const std::string& method, const std::string& path, const std::string& body, long timeout) {
    http::Request rq;
    rq.method = method;
    rq.url = t.base + path;
    rq.body = body;
    rq.timeout_sec = timeout;
    rq.connect_timeout_sec = 5;
    rq.follow_redirects = false;
    rq.max_body = 8u << 20;
    if (!t.token.empty()) rq.headers.push_back({"Authorization", "Bearer " + t.token});
    if (!body.empty()) rq.headers.push_back({"Content-Type", "application/json"});
    http::Response rs = http::perform(rq);
    Reply r;
    if (!rs.error.empty()) {
        r.error = "the OpenCodeNX sysmodule isn't answering at " + t.base +
                  (t.local ? " (Settings, Console control: is it on? It needs Atmosphere.)" : " (" + rs.error + ")");
        return r;
    }
    r.status = rs.status;
    r.body = std::move(rs.body);
    r.type = rs.header("Content-Type");
    if (r.type.find("json") != std::string::npos) Json::parse(r.body, r.json);
    if (r.status == 401) r.json["error"] = "the OpenCodeNX sysmodule turned the token down (check the token in Settings, Console control)";
    return r;
}

Json state(Engine& e) {
    Json s = Json::object();
    Json c = read_conf(e);
    s["here"] = platform::is_switch();
    s["installed"] = vfs::is_file(std::string(kProgramDir) + "/exefs.nsp");
    s["boot"] = vfs::is_file(std::string(kProgramDir) + "/flags/boot2.flag");
    // The overlay, and what loads it: nx-ovlloader and a menu for overlays.
    s["overlay"] = vfs::is_file(std::string(kOverlayDir) + "/opencodenx.ovl");
    s["overlay_loader"] = vfs::is_dir("/atmosphere/contents/420000000007E51A") && vfs::is_file(std::string(kOverlayDir) + "/ovlmenu.ovl");
    s["enabled"] = c["enabled"].boolean(true) && c["token"].str().size() >= 16;
    s["lan"] = c["lan"].boolean(false);
    s["port"] = (double)c["port"].integer(kPort);
    s["token"] = c["token"].str();
    Target t;
    std::string err;
    s["running"] = false;
    if (target(e, t, err)) {
        s["url"] = t.base;
        s["remote"] = !t.local;
        Reply r = call(t, "GET", "/v1/ping", "", 3);
        if (r.ok()) {
            s["running"] = true;
            s["version"] = r.json["version"].str();
        }
    }
    if (platform::is_switch()) s["address"] = platform::local_ip();
    return s;
}

bool enable(Engine& e, bool lan, std::string& err) {
    std::string dir = kProgramDir;
    bool updated = false;
    std::string nsp;
    if (zip::read_bundled("romfs:/sysmodule/exefs.nsp", nsp, 16u << 20) && !nsp.empty()) {
        if (!write_if_changed(dir + "/exefs.nsp", nsp, updated, err)) return false;
        std::string tb;
        bool ch;
        if (zip::read_bundled("romfs:/sysmodule/toolbox.json", tb)) write_if_changed(dir + "/toolbox.json", tb, ch, err);
    } else if (platform::is_switch() && !vfs::is_file(dir + "/exefs.nsp")) {
        err = "this build of OpenCodeNX doesn't carry its sysmodule";
        return false;
    }
    install_agent(e);
    // The in-game overlay, for nx-ovlloader (the Tesla menu or Ultrahand).
    std::string ovl;
    if (zip::read_bundled("romfs:/sysmodule/opencodenx.ovl", ovl, 8u << 20) && !ovl.empty()) {
        bool ch;
        vfs::mkdirs(kOverlayDir);
        std::string e2;
        write_if_changed(std::string(kOverlayDir) + "/opencodenx.ovl", ovl, ch, e2);
    }
    vfs::mkdirs(dir + "/flags");
    if (!vfs::is_file(dir + "/flags/boot2.flag") && !vfs::write_file(dir + "/flags/boot2.flag", "")) {
        err = "can't write " + dir + "/flags/boot2.flag";
        return false;
    }
    Json c = read_conf(e);
    if (c["token"].str().size() < 16) c["token"] = platform::random_hex(16);
    c["enabled"] = true;
    c["lan"] = lan;
    if (!c["port"].is_number()) c["port"] = kPort;
    put_web(e, c);
    if (!vfs::write_file(conf_path(e), c.dump(2) + "\n")) { err = "can't write " + conf_path(e); return false; }
    if (!platform::is_switch()) return true;
    if (updated && platform::program_running(kProgramId)) {
        platform::stop_program(kProgramId);
        for (int i = 0; i < 20 && platform::program_running(kProgramId); i++) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    if (!platform::start_program(kProgramId, &err)) {
        err = "the OpenCodeNX sysmodule is installed and starts with the console; starting it now: " + err;
        return false;
    }
    // It looks at its settings every two seconds.
    Target t;
    std::string e2;
    if (target(e, t, e2))
        for (int i = 0; i < 40; i++) {
            if (call(t, "GET", "/v1/ping", "", 2).ok()) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
    return true;
}

bool disable(Engine& e, std::string& err) {
    Json c = read_conf(e);
    c["enabled"] = false;
    if (!vfs::write_file(conf_path(e), c.dump(2) + "\n")) { err = "can't write " + conf_path(e); return false; }
    vfs::remove_file(std::string(kProgramDir) + "/flags/boot2.flag");
    vfs::remove_file(std::string(kOverlayDir) + "/opencodenx.ovl");
    if (platform::is_switch()) platform::stop_program(kProgramId);
    return true;
}

void startup(Engine& e) {
    bool fresh = !vfs::is_file(conf_path(e));
    Json c = read_conf(e);
    if (!fresh && !(c["enabled"].boolean(true) && c["token"].str().size() >= 16)) return;   // turned off
    std::string err;
    enable(e, c["lan"].boolean(false), err);
}

void sync_web(Engine& e) {
    if (!vfs::is_file(conf_path(e))) return;
    Json c = read_conf(e);
    std::string before = c.dump();
    put_web(e, c);
    if (c.dump() != before) vfs::write_file(conf_path(e), c.dump(2) + "\n");
}

std::string control_token(Engine& e) {
    Json c = read_conf(e);
    std::string t = c["token"].str();
    return c["enabled"].boolean(true) && t.size() >= 16 ? t : std::string();
}

bool release_web(Engine& e, bool by_agent) {
    Target t;
    std::string err;
    if (!target(e, t, err) || !t.local) return false;
    // The sysmodule may first have to stop the headless agent (chat while the
    // app was closed), which saves its sessions before it goes.
    Reply r = call(t, "POST", "/v1/web/release", by_agent ? "{\"by\":\"agent\"}" : "", 15);
    return r.ok() && r.json["released"].boolean(false);
}

void return_web(Engine& e) {
    Target t;
    std::string err;
    if (target(e, t, err) && t.local) call(t, "POST", "/v1/web/take", "", 1);
}

}  // namespace console
}  // namespace oc
