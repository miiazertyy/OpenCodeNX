// main.cpp: OpenCodeNX Dev Installer on the console. It downloads the newest
// build of main, puts it in place of the OpenCodeNX on the SD card and starts
// it (see devinstaller.hpp); what it's doing is on a screen in OpenCode's
// look (screen.hpp), drawn into libnx's framebuffer.
#include <switch.h>

#include <curl/curl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zlib.h>

#include <cstdio>
#include <cstring>
#include <string>

#include "devinstaller.hpp"
#include "jbm_bold_bin.h"
#include "jbm_regular_bin.h"
#include "screen.hpp"

namespace {

const char* kDir = "sdmc:/switch/OpenCodeNX";
const char* kTokenFile = "sdmc:/switch/OpenCodeNX/github-token.txt";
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
    if (retry) keys({{"X", "Try again"}, {"B", "Leave"}});
    else keys({{"B", "Leave"}});
    u64 k = wait_for(HidNpadButton_B | (retry ? HidNpadButton_X : 0));
    g_again = retry && (k & HidNpadButton_X);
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
    keys({{"A", "Start the one on the SD card"}, {"X", "Try again"}, {"B", "Leave"}});
    u64 k = wait_for(HidNpadButton_A | HidNpadButton_X | HidNpadButton_B);
    if (k & HidNpadButton_X) { g_again = true; return false; }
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
    devinstaller::Source src;
    src.token = read_token();
    std::string target = app_path();
    std::string have = devinstaller::nro_version(target);
    if (g_updated) note(devinstaller::View::Ok, "The Dev Installer updated itself to " + std::string(OCNX_BUILD) + ".");
    remove_old_name();
    status("Asking GitHub for the newest build of main...");
    keys({{"B", "Leave"}});

    oc::Json list, run;
    std::string err;
    std::string path = std::string("/repos/") + devinstaller::kRepo + "/actions/artifacts?per_page=100";
    if (!devinstaller::get_json(src, path, list, err)) return fall_back(target, "GitHub's list of builds didn't load.", err);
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
            run();
        } while (g_again);
    curl_global_cleanup();
    if (net) socketExit();
    if (g_fb_ok) framebufferClose(&g_fb);
    delete g_surface;
    return 0;
}
