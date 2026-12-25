// main.cpp: OpenCodeNX Dev Installer on the console. It downloads the newest
// build of main, puts it in place of the OpenCodeNX on the SD card and starts
// it (see devinstaller.hpp); what it's doing is on a screen in OpenCode's
// look (screen.hpp), drawn into libnx's framebuffer.
#include <switch.h>

#include <arpa/inet.h>
#include <curl/curl.h>
#include <netinet/in.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zlib.h>

#include <cstdio>
#include <cstring>
#include <string>

#include "../../overlay/source/ovl.hpp"   // its QR code encoder (ovl_qr.cpp)
#include "devinstaller.hpp"
#include "jbm_bold_bin.h"
#include "jbm_regular_bin.h"
#include "screen.hpp"

namespace {

const char* kDir = "sdmc:/switch/OpenCodeNX";
const char* kTokenFile = "sdmc:/switch/OpenCodeNX/github-token.txt";
// "Don't ask again" for a token.
const char* kNoAsk = "sdmc:/switch/OpenCodeNX-DevInstaller/no-token-question.txt";
// The token page's port: the app's WebUI and the sysmodule have 4096 and 4097.
constexpr int kPagePort = 4100;
// Where the Dev Installer was called the Dev Build.
const char* kOldDir = "sdmc:/switch/OpenCodeNX-DevBuild";
const char* kOldNro = "sdmc:/switch/OpenCodeNX-DevBuild/OpenCodeNX-DevBuild.nro";

PadState g_pad;
const char* kOwnDir = "sdmc:/switch/OpenCodeNX-DevInstaller";
const char* kOwnNro = "sdmc:/switch/OpenCodeNX-DevInstaller/OpenCodeNX-DevInstaller.nro";

// This app's own .nro (argv[0] from the Homebrew Menu), and whether it was
// started by an older copy of itself that just put it in place.
std::string g_self = kOwnNro;
bool g_updated = false;
// X on a failure: run() once more. And nightly.link's failure, when the
// Dev Installer's own update met it (the build would meet it too).
bool g_again = false;
std::string g_proxy_err;
// Where builds come from (with the token, when there is one); the newest
// build's artifact once listed, which a new token is checked against; and
// whether to go without the token on the SD card this time (GitHub refused
// it and none came instead).
devinstaller::Source g_src;
uint64_t g_artifact = 0;
bool g_token_off = false;
bool g_nifm = false;
bool ask_token(devinstaller::Source& src, uint64_t artifact, const std::string& why);

// The screen.
Framebuffer g_fb;
bool g_fb_ok = false;
oc::img::Surface* g_surface = nullptr;
devinstaller::Fonts g_fonts;
std::string g_regular, g_bold;   // the fonts' bytes, unzipped (TtfFont keeps pointers)
devinstaller::View g_view;
u64 g_drawn = 0;                 // tick of the last frame

bool exists(const std::string& p) {
    struct stat st;
    return stat(p.c_str(), &st) == 0;
}

// The fonts are gzipped as the app keeps them (romfs/fonts).
std::string gunzip(const u8* data, size_t size) {
    std::string out;
    z_stream z = {};
    if (inflateInit2(&z, 16 + MAX_WBITS) != Z_OK) return out;
    z.next_in = const_cast<Bytef*>(data);
    z.avail_in = (uInt)size;
    char buf[65536];
    int r;
    do {
        z.next_out = (Bytef*)buf;
        z.avail_out = sizeof buf;
        r = inflate(&z, Z_NO_FLUSH);
        out.append(buf, sizeof buf - z.avail_out);
    } while (r == Z_OK);
    inflateEnd(&z);
    if (r != Z_STREAM_END) out.clear();
    return out;
}

void show() {
    if (!g_fb_ok) return;
    devinstaller::draw(*g_surface, g_fonts, g_view);
    u32 stride = 0;
    u8* dst = (u8*)framebufferBegin(&g_fb, &stride);
    const u8* src = (const u8*)g_surface->pixels();
    const int w = g_surface->width(), h = g_surface->height();
    for (int y = 0; y < h; y++) memcpy(dst + (size_t)y * stride, src + (size_t)y * w * 4, (size_t)w * 4);
    framebufferEnd(&g_fb);
    g_drawn = armGetSystemTick();
}

// While a download runs: a frame at most every 100 ms.
void show_soon() {
    if (armTicksToNs(armGetSystemTick() - g_drawn) >= 100000000ull) show();
}

void status(const std::string& s) {
    g_view.status = s;
    show();
}

void note(devinstaller::View::Kind k, const std::string& s) {
    g_view.notes.push_back({k, s});
    show();
}

void keys(std::initializer_list<std::pair<std::string, std::string>> k) {
    g_view.keys.assign(k.begin(), k.end());
    show();
}

// Where OpenCodeNX is: its own folder, else /switch, else its own folder.
std::string app_path() {
    std::string own = std::string(kDir) + "/OpenCodeNX.nro";
    if (exists(own)) return own;
    if (exists("sdmc:/switch/OpenCodeNX.nro")) return "sdmc:/switch/OpenCodeNX.nro";
    return own;
}

std::string read_token() {
    FILE* f = fopen(kTokenFile, "rb");
    if (!f) return "";
    char buf[256] = {};
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    std::string t(buf, n);
    while (!t.empty() && (t.back() == '\n' || t.back() == '\r' || t.back() == ' ')) t.pop_back();
    while (!t.empty() && (t[0] == ' ' || t[0] == '\n')) t.erase(0, 1);
    return t;
}

// Buttons pressed since the last frame (B when HOME closed the app).
u64 buttons() {
    if (!appletMainLoop()) return HidNpadButton_B;
    padUpdate(&g_pad);
    return padGetButtonsDown(&g_pad);
}

u64 wait_for(u64 mask) {
    while (true) {
        u64 b = buttons() & mask;
        if (b) return b;
        svcSleepThread(16000000ull);
    }
}

void fail(const std::string& what, const std::string& why, bool retry = false) {
    g_view.task.clear();
    note(devinstaller::View::Error, what + (why.empty() ? "" : " " + why));
    status("Stopped");
    if (retry) keys({{"X", "Try again"}, {"Y", "GitHub token"}, {"B", "Leave"}});
    else keys({{"B", "Leave"}});
    u64 k = wait_for(HidNpadButton_B | (retry ? HidNpadButton_X | HidNpadButton_Y : 0));
    if (retry && (k & HidNpadButton_Y)) ask_token(g_src, g_artifact, "");
    g_again = retry && (k & (HidNpadButton_X | HidNpadButton_Y));
}

std::string mb(uint64_t n) {
    char b[32];
    snprintf(b, sizeof b, "%.1f MB", n / 1048576.0);
    return b;
}

// A download's progress callback: the bar, its speed, and B stops it.
struct Progress {
    u64 started = armGetSystemTick();
    bool operator()(uint64_t done, uint64_t total) {
        g_view.done = done;
        g_view.total = total;
        double s = armTicksToNs(armGetSystemTick() - started) / 1e9;
        g_view.rate = s > 0.3 ? done / s : 0;
        show_soon();
        return !(buttons() & HidNpadButton_B);
    }
};

// OpenCodeNX starts when this closes (the Homebrew Menu loads it next).
bool launch(const std::string& target) {
    if (!envHasNextLoad()) {
        note(devinstaller::View::Info, "Start OpenCodeNX from the Homebrew Menu; this loader starts nothing itself.");
        status("Done");
        keys({{"B", "Leave"}});
        wait_for(HidNpadButton_B);
        return false;
    }
    status("Starting OpenCodeNX...");
    keys({});
    envSetNextLoad(target.c_str(), target.c_str());
    svcSleepThread(800000000ull);
    return true;
}

// ---- a GitHub token ----

std::string console_ip() {
    u32 ip = 0;
    if (!g_nifm || R_FAILED(nifmGetCurrentIpAddress(&ip)) || ip == 0) return "";
    struct in_addr a;
    a.s_addr = ip;
    return inet_ntoa(a);
}

// The secret in the page's address: 6 letters and digits that can't be
// mistaken for each other.
std::string random_code() {
    const char* alphabet = "abcdefghjkmnpqrstuvwxyz23456789";
    u8 b[6];
    randomGet(b, sizeof b);
    std::string s;
    for (u8 x : b) s += alphabet[x % 31];
    return s;
}

bool save_token(const std::string& t) {
    mkdir(kDir, 0777);
    FILE* f = fopen(kTokenFile, "wb");
    if (!f) return false;
    bool ok = fwrite(t.data(), 1, t.size(), f) == t.size() && fwrite("\n", 1, 1, f) == 1;
    return fclose(f) == 0 && ok;
}

// The console's keyboard, for typing it.
bool type_token(std::string& out) {
    SwkbdConfig kbd;
    if (R_FAILED(swkbdCreate(&kbd, 0))) return false;
    swkbdConfigMakePresetDefault(&kbd);
    swkbdConfigSetHeaderText(&kbd, "GitHub token");
    swkbdConfigSetSubText(&kbd, "A classic token with no box ticked, from github.com/settings/tokens/new");
    swkbdConfigSetGuideText(&kbd, "ghp_...");
    swkbdConfigSetStringLenMax(&kbd, 255);
    char buf[256] = {};
    Result rc = swkbdShow(&kbd, buf, sizeof buf);
    swkbdClose(&kbd);
    show();
    if (R_FAILED(rc) || !buf[0]) return false;
    out = buf;
    return true;
}

// Asks for a GitHub token: from a page on the local network (its address and
// QR code on the screen) or typed. True when one is checked with GitHub and
// saved; src then has it. why: what led here ("" the first time).
bool ask_token(devinstaller::Source& src, uint64_t artifact, const std::string& why) {
    devinstaller::View::Ask& a = g_view.ask;
    const std::string before = g_view.status;
    a = devinstaller::View::Ask();
    a.on = true;
    a.why = why;
    devinstaller::TokenPage page;
    std::string ip = console_ip(), err;
    if (!ip.empty() && page.start(kPagePort, random_code(), err)) {
        a.url = "http://" + ip + ":" + std::to_string(page.port()) + page.path();
        a.mods = ovl::qr_modules(a.url, a.qr);
    }
    status("Asking for a GitHub token");
    keys({{"A", "Type it"}, {"B", "Not now"}, {"Y", "Don't ask again"}});
    std::string saved;
    auto try_token = [&](const std::string& raw, std::string& message) {
        std::string e, t = devinstaller::clean_token(raw, e);
        if (t.empty()) message = e;
        else {
            status("Checking the token with GitHub...");
            if (!devinstaller::check_token(src, t, artifact, e)) message = e;
            else if (!save_token(t)) message = std::string("GitHub takes it, but the SD card didn't keep it (") + (kTokenFile + 5) + ").";
            else {
                saved = t;
                message = "GitHub takes it, and it's saved on the console. The download goes on there.";
            }
            status("Asking for a GitHub token");
        }
        a.result = message;
        a.ok = !saved.empty();
        show();
        return !saved.empty();
    };
    while (saved.empty()) {
        if (page.running()) page.step(16, try_token);
        else svcSleepThread(16000000ull);
        u64 k = buttons();
        if (k & HidNpadButton_A) {
            std::string typed, message;
            if (type_token(typed)) try_token(typed, message);
        } else if (k & HidNpadButton_B) break;
        else if (k & HidNpadButton_Y) {
            mkdir(kOwnDir, 0777);
            if (FILE* f = fopen(kNoAsk, "wb")) {
                fputs("The Dev Installer doesn't ask for a GitHub token while this file is here.\n", f);
                fclose(f);
            }
            break;
        }
    }
    page.stop();
    if (!saved.empty()) svcSleepThread(900000000ull);   // its answer on the screen a moment
    a = devinstaller::View::Ask();
    if (!saved.empty()) {
        src.token = saved;
        g_token_off = false;
        note(devinstaller::View::Ok, "GitHub token saved: builds come straight from GitHub now.");
    }
    g_view.status = before;
    keys({});
    return !saved.empty();
}

// A newer Dev Installer: it takes this one's place and starts instead of it.
bool update_self(const devinstaller::Source& src, const devinstaller::Build& b) {
    status("Updating the Dev Installer to " + b.version + " first");
    g_view.task = "Dev Installer " + b.version;
    g_view.done = 0;
    g_view.total = b.size;
    keys({{"B", "Skip"}});
    devinstaller::Fetch opt;
    opt.entry = devinstaller::kSelf;
    std::string err, fresh = g_self + ".new";
    bool ok = devinstaller::fetch_nro(src, devinstaller::zip_url(src, b), b.size, b.sha256, fresh, Progress(), err, opt);
    g_view.task.clear();
    std::string got = ok ? devinstaller::nro_version(fresh) : "";
    if (ok && !got.empty() && got != b.version) { ok = false; err = "it says it is " + got + ", not " + b.version; }
    if (ok) ok = devinstaller::install(fresh, g_self, err);
    remove(fresh.c_str());
    if (!ok) {
        if (devinstaller::proxy_down(err)) {
            g_proxy_err = err;
            note(devinstaller::View::Warn, "The Dev Installer didn't update: nightly.link isn't answering.");
        } else
            note(devinstaller::View::Warn, "The Dev Installer didn't update (" + err + "). Going on with this one.");
        return false;
    }
    if (!envHasNextLoad()) {
        note(devinstaller::View::Ok, "Dev Installer " + b.version + " is in place for the next time you open it.");
        return false;
    }
    note(devinstaller::View::Ok, "Dev Installer " + b.version + " is in place.");
    status("Starting the new Dev Installer...");
    keys({});
    // --updated: the new one doesn't look for itself again.
    envSetNextLoad(g_self.c_str(), (g_self + " --updated").c_str());
    svcSleepThread(500000000ull);
    return true;
}

// When the newest build can't be had: the copy on the SD card, if there is
// one, or nothing.
// X tries again.
bool fall_back(const std::string& target, const std::string& what, const std::string& why) {
    if (!exists(target)) { fail(what, why, true); return false; }
    g_view.task.clear();
    note(devinstaller::View::Error, what + (why.empty() ? "" : " " + why));
    status("The OpenCodeNX on the SD card can start instead");
    keys({{"A", "Start the one on the SD card"}, {"X", "Try again"}, {"Y", "GitHub token"}, {"B", "Leave"}});
    u64 k = wait_for(HidNpadButton_A | HidNpadButton_X | HidNpadButton_Y | HidNpadButton_B);
    if (k & HidNpadButton_Y) ask_token(g_src, g_artifact, "");
    if (k & (HidNpadButton_X | HidNpadButton_Y)) { g_again = true; return false; }
    if (k & HidNpadButton_B) return false;
    return launch(target);
}

// The Dev Build of before is this app under its old name: it goes, so
// there's one of it. Started as it (a Dev Build updated itself to this),
// this moves to its own name and folder.
void remove_old_name() {
    if (!exists(kOldNro)) return;
    if (g_self == kOldNro) {
        mkdir(kOwnDir, 0777);
        remove(kOwnNro);
        if (rename(kOldNro, kOwnNro) != 0) return;
        rmdir(kOldDir);
        g_self = kOwnNro;
        note(devinstaller::View::Ok, std::string("The Dev Build is the Dev Installer now, in ") + (kOwnDir + 5) + ".");
        return;
    }
    remove(kOldNro);
    rmdir(kOldDir);
    note(devinstaller::View::Info, "The old Dev Build is gone from the SD card; this Dev Installer takes its place.");
}

// Downloads and installs the newest build of main, then starts OpenCodeNX.
bool run() {
    devinstaller::Source& src = g_src;
    src = devinstaller::Source();
    src.token = g_token_off ? "" : read_token();
    g_artifact = 0;
    std::string target = app_path();
    std::string have = devinstaller::nro_version(target);
    if (g_updated) note(devinstaller::View::Ok, "The Dev Installer updated itself to " + std::string(OCNX_BUILD) + ".");
    remove_old_name();
    status("Asking GitHub for the newest build of main...");
    keys({{"B", "Leave"}});

    oc::Json list, run;
    std::string err;
    std::string path = std::string("/repos/") + devinstaller::kRepo + "/actions/artifacts?per_page=100";
    if (!devinstaller::get_json(src, path, list, err)) {
        // The token on the SD card ran out or was taken back on GitHub.
        if (!src.token.empty() && err.rfind("GitHub answered 401", 0) == 0) {
            if (!ask_token(src, 0, "GitHub doesn't take the token on the SD card anymore (" + err + "). Make a new one:"))
                g_token_off = true;
            g_again = true;
            return false;
        }
        return fall_back(target, "GitHub's list of builds didn't load.", err);
    }
    {
        devinstaller::Build nb;
        std::string e;
        if (devinstaller::newest_build(list, nb, e)) g_artifact = nb.artifact;
    }
    // No token yet: ask, once a start (B), or never again (Y).
    if (src.token.empty() && !g_token_off && !exists(kNoAsk)) ask_token(src, g_artifact, "");
    // The Dev Installer itself first.
    devinstaller::Build self;
    if (!g_updated && devinstaller::newest_self(list, self) && self.version != OCNX_BUILD && update_self(src, self)) return true;
    // nightly.link failed the Dev Installer's own zip: the build's would wait
    // a minute for the same answer.
    if (!g_proxy_err.empty()) return fall_back(target, "Nothing was downloaded.", g_proxy_err + ".");
    devinstaller::Build b;
    if (!devinstaller::newest_build(list, b, err)) return fall_back(target, "There's no build to install.", err);
    std::string state = "unknown";
    if (devinstaller::get_json(src, std::string("/repos/") + devinstaller::kRepo + "/actions/runs/" + std::to_string(b.run), run, err))
        state = devinstaller::run_state(run);

    g_view.build = b.version;
    g_view.checks = state;
    std::string commit = b.commit.substr(0, 7);
    if (run["head_commit"]["message"].is_string()) {
        std::string msg = run["head_commit"]["message"].str();
        commit += "  " + msg.substr(0, msg.find('\n'));
    }
    g_view.rows = {{"commit", commit},
                   {"made", b.made},
                   {"download", mb(b.size) + (src.token.empty() ? " from nightly.link" : " from GitHub, with your token")},
                   {"on the SD card", exists(target) ? (have.empty() ? "a version it doesn't say" : have) : "nothing yet"}};
    if (b.sha256.empty()) note(devinstaller::View::Info, "GitHub gave no SHA-256 for it: the download is checked by its size and CRC-32.");
    if (have == b.version) {
        note(devinstaller::View::Ok, "That's the build on the SD card already.");
        return launch(target);
    }
    if (state == "failed") {
        note(devinstaller::View::Error, "Its checks failed on GitHub. It may not work.");
        status("Install it anyway?");
        if (exists(target)) keys({{"A", "Install anyway"}, {"X", "Start the one on the SD card"}, {"B", "Leave"}});
        else keys({{"A", "Install anyway"}, {"B", "Leave"}});
        u64 k = wait_for(HidNpadButton_A | HidNpadButton_B | (exists(target) ? HidNpadButton_X : 0));
        if (k & HidNpadButton_B) return false;
        if (k & HidNpadButton_X) return launch(target);
    }

    mkdir(kDir, 0777);
    std::string unpacked = target + ".devinstaller";
    status("Downloading over " + std::to_string(devinstaller::Fetch().connections) + " connections, unpacking as it comes");
    g_view.task = "OpenCodeNX " + b.version;
    g_view.done = 0;
    g_view.total = b.size;
    keys({{"B", "Stop"}});
    appletSetAutoSleepDisabled(true);
    appletSetCpuBoostMode(ApmCpuBoostMode_FastLoad);   // TLS is the console's bottleneck
    devinstaller::Fetch opt;
    // Each connection on a core of its own: they decrypt in parallel.
    static u64 cores = 0;
    svcGetInfo(&cores, InfoType_CoreMask, CUR_PROCESS_HANDLE, 0);
    opt.on_thread = [](int w) {
        int list[4], n = 0;
        for (int c = 0; c < 4; c++)
            if (cores & (1ull << c)) list[n++] = c;
        if (n) svcSetThreadCoreMask(CUR_THREAD_HANDLE, list[w % n], (u32)cores);
    };
    u64 started = armGetSystemTick();
    bool ok = devinstaller::fetch_nro(src, devinstaller::zip_url(src, b), b.size, b.sha256, unpacked, Progress(), err, opt);
    double secs = armTicksToNs(armGetSystemTick() - started) / 1e9;
    appletSetCpuBoostMode(ApmCpuBoostMode_Normal);
    appletSetAutoSleepDisabled(false);
    if (!ok) return fall_back(target, err == "stopped" ? "The download stopped." : "It didn't download or unpack.", err == "stopped" ? "" : err);
    g_view.task.clear();
    char took[128];
    snprintf(took, sizeof took, "Downloaded and unpacked in %.1f s (%.1f MB/s)%s.", secs, secs > 0 ? b.size / 1048576.0 / secs : 0.0,
             b.sha256.empty() ? "" : "; its SHA-256 matches GitHub's");
    note(devinstaller::View::Ok, took);
    std::string got = devinstaller::nro_version(unpacked);
    if (!got.empty() && got != b.version) {
        remove(unpacked.c_str());
        return fall_back(target, "The build isn't the one GitHub named:", "it says it is " + got + ", not " + b.version + ".");
    }
    if (!devinstaller::install(unpacked, target, err)) {
        remove(unpacked.c_str());
        return fall_back(target, "It didn't install.", err);
    }
    g_view.rows.back().second = b.version;
    note(devinstaller::View::Ok, "OpenCodeNX " + b.version + " is installed in " + target.substr(5) + ".");
    return launch(target);
}

}  // namespace

int main(int argc, char** argv) {
    if (argc > 0 && argv[0] && strncmp(argv[0], "sdmc:/", 6) == 0 && strstr(argv[0], ".nro")) g_self = argv[0];
    for (int i = 1; i < argc; i++)
        if (argv[i] && strcmp(argv[i], "--updated") == 0) g_updated = true;
    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    padInitializeDefault(&g_pad);

    g_regular = gunzip(jbm_regular_bin, jbm_regular_bin_size);
    g_bold = gunzip(jbm_bold_bin, jbm_bold_bin_size);
    g_fonts.regular.add((const uint8_t*)g_regular.data(), g_regular.size());
    g_fonts.bold.add((const uint8_t*)g_bold.data(), g_bold.size());
    g_surface = new oc::img::Surface(1280, 720);
    g_fb_ok = R_SUCCEEDED(framebufferCreate(&g_fb, nwindowGetDefault(), 1280, 720, PIXEL_FORMAT_RGBA_8888, 2)) &&
              R_SUCCEEDED(framebufferMakeLinear(&g_fb));
    g_view.version = OCNX_BUILD;
    status("Starting the network...");

    // Bigger socket buffers than libnx's: a download over Wi-Fi keeps more
    // in flight.
    SocketInitConfig sc = *socketGetDefaultInitConfig();
    sc.tcp_rx_buf_size = 0x40000;
    sc.tcp_rx_buf_max_size = 0x100000;
    sc.sb_efficiency = 8;
    sc.num_bsd_sessions = 8;
    bool net = R_SUCCEEDED(socketInitialize(&sc)) || R_SUCCEEDED(socketInitializeDefault());
    g_nifm = R_SUCCEEDED(nifmInitialize(NifmServiceType_User));   // the console's address, for the token page
    curl_global_init(CURL_GLOBAL_DEFAULT);
    if (!net) fail("The network didn't start.", "Check the console's internet connection and try again.");
    else
        do {
            // Again: a fresh screen, and nightly.link asked again.
            g_again = false;
            g_proxy_err.clear();
            g_view.notes.clear();
            g_view.rows.clear();
            g_view.build.clear();
            g_view.checks.clear();
            g_view.ask = devinstaller::View::Ask();
            run();
        } while (g_again);
    curl_global_cleanup();
    if (g_nifm) nifmExit();
    if (net) socketExit();
    if (g_fb_ok) framebufferClose(&g_fb);
    delete g_surface;
    return 0;
}
