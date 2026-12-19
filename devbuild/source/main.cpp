// main.cpp: OpenCodeNX Dev Build's screen on the console (libnx's text
// console). It downloads the newest build of main, puts it in place of the
// OpenCodeNX on the SD card and starts it (see devbuild.hpp).
#include <switch.h>

#include <curl/curl.h>
#include <sys/stat.h>

#include <cstdio>
#include <cstring>
#include <string>

#include "devbuild.hpp"

namespace {

const char* kDir = "sdmc:/switch/OpenCodeNX";
const char* kTokenFile = "sdmc:/switch/OpenCodeNX/github-token.txt";

PadState g_pad;
// This app's own .nro (argv[0] from the Homebrew Menu), and whether it was
// started by an older copy of itself that just put it in place.
std::string g_self = "sdmc:/switch/OpenCodeNX-DevBuild/OpenCodeNX-DevBuild.nro";
bool g_updated = false;

bool exists(const std::string& p) {
    struct stat st;
    return stat(p.c_str(), &st) == 0;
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

// Buttons pressed since the last frame (0 when HOME closed the app).
u64 buttons() {
    if (!appletMainLoop()) return HidNpadButton_B;
    padUpdate(&g_pad);
    return padGetButtonsDown(&g_pad);
}

u64 wait_for(u64 mask) {
    while (true) {
        u64 b = buttons() & mask;
        if (b) return b;
        consoleUpdate(nullptr);
    }
}

void heading() {
    consoleClear();
    printf("\x1b[1;1H\x1b[36mOpenCodeNX Dev Build\x1b[0m  %s\n", OCNX_BUILD);
    printf("Downloads the newest build of main from GitHub Actions, installs it and starts it.\n");
    printf("Releases come through OpenCodeNX's own updater; this is for the builds in between.\n\n");
}

void fail(const std::string& what, const std::string& why) {
    printf("\n\x1b[31m%s\x1b[0m\n%s\n\nPress B to leave.\n", what.c_str(), why.c_str());
    consoleUpdate(nullptr);
    wait_for(HidNpadButton_B);
}

void bar(uint64_t done, uint64_t total) {
    int width = 50;
    int fill = total ? (int)(done * width / total) : 0;
    if (fill > width) fill = width;
    printf("\r[");
    for (int i = 0; i < width; i++) putchar(i < fill ? '#' : '.');
    printf("] %5.1f / %.1f MB ", done / 1048576.0, total / 1048576.0);
    consoleUpdate(nullptr);
}

// OpenCodeNX starts when this closes (the Homebrew Menu loads it next).
bool launch(const std::string& target) {
    if (!envHasNextLoad()) {
        printf("\nStart OpenCodeNX from the Homebrew Menu (this loader can't start it from here).\nPress B to leave.\n");
        consoleUpdate(nullptr);
        wait_for(HidNpadButton_B);
        return false;
    }
    printf("\nStarting OpenCodeNX...\n");
    consoleUpdate(nullptr);
    envSetNextLoad(target.c_str(), target.c_str());
    svcSleepThread(800000000ull);
    return true;
}

// A newer Dev Build: it takes this one's place and starts instead of it.
bool update_self(const devbuild::Source& src, const devbuild::Build& b) {
    printf("A newer Dev Build is out: \x1b[33m%s\x1b[0m (this is %s). Updating it first (B skips)...\n", b.version.c_str(), OCNX_BUILD);
    consoleUpdate(nullptr);
    devbuild::Fetch opt;
    opt.entry = devbuild::kSelf;
    std::string err, fresh = g_self + ".new";
    bool ok = devbuild::fetch_nro(src, devbuild::zip_url(src, b), b.size, b.sha256, fresh, [](uint64_t done, uint64_t total) {
        bar(done, total);
        return !(buttons() & HidNpadButton_B);
    }, err, opt);
    printf("\n");
    std::string got = ok ? devbuild::nro_version(fresh) : "";
    if (ok && !got.empty() && got != b.version) { ok = false; err = "it says it is " + got + ", not " + b.version; }
    if (ok) ok = devbuild::install(fresh, g_self, err);
    remove(fresh.c_str());
    if (!ok) {
        printf("\x1b[31mThe Dev Build didn't update\x1b[0m (%s). Going on with this one.\n\n", err.c_str());
        return false;
    }
    if (!envHasNextLoad()) {
        printf("Dev Build %s is in place for the next time you open it. Going on with this one.\n\n", b.version.c_str());
        return false;
    }
    printf("\x1b[32mDev Build %s is in place.\x1b[0m Starting it...\n", b.version.c_str());
    consoleUpdate(nullptr);
    // --updated: the new one doesn't look for itself again.
    envSetNextLoad(g_self.c_str(), (g_self + " --updated").c_str());
    svcSleepThread(500000000ull);
    return true;
}

// When the newest build can't be had: the copy on the SD card, if there is
// one, or nothing.
bool fall_back(const std::string& target, const std::string& what, const std::string& why) {
    if (!exists(target)) { fail(what, why); return false; }
    printf("\n\x1b[31m%s\x1b[0m\n%s\n\nA: start the OpenCodeNX on the SD card    B: leave\n", what.c_str(), why.c_str());
    consoleUpdate(nullptr);
    if (wait_for(HidNpadButton_A | HidNpadButton_B) & HidNpadButton_B) return false;
    return launch(target);
}

// Downloads and installs the newest build of main, then starts OpenCodeNX.
bool run() {
    heading();
    devbuild::Source src;
    src.token = read_token();
    std::string target = app_path();
    std::string have = devbuild::nro_version(target);
    printf("On the SD card: %s\n", exists(target) ? (target + "  (" + (have.empty() ? "version unknown" : have) + ")").c_str()
                                                  : (target + "  (not there yet)").c_str());
    printf("Asking GitHub for the newest build...\n");
    consoleUpdate(nullptr);

    oc::Json list, run;
    std::string err;
    std::string path = std::string("/repos/") + devbuild::kRepo + "/actions/artifacts?per_page=100";
    if (!devbuild::get_json(src, path, list, err)) return fall_back(target, "GitHub's list of builds didn't load.", err);
    // The Dev Build itself first.
    devbuild::Build self;
    if (g_updated) printf("The Dev Build updated itself to %s.\n", OCNX_BUILD);
    else if (devbuild::newest_self(list, self) && self.version != OCNX_BUILD && update_self(src, self)) return true;
    devbuild::Build b;
    if (!devbuild::newest_build(list, b, err)) return fall_back(target, "There's no build to install.", err);
    std::string state = "unknown";
    if (devbuild::get_json(src, std::string("/repos/") + devbuild::kRepo + "/actions/runs/" + std::to_string(b.run), run, err))
        state = devbuild::run_state(run);

    printf("\nNewest build:   \x1b[33m%s\x1b[0m\n", b.version.c_str());
    printf("  commit        %s\n", b.commit.substr(0, 12).c_str());
    if (run["head_commit"]["message"].is_string()) {
        std::string msg = run["head_commit"]["message"].str();
        msg = msg.substr(0, msg.find('\n'));
        if (msg.size() > 70) msg = msg.substr(0, 67) + "...";
        printf("                %s\n", msg.c_str());
    }
    printf("  made          %s\n", b.made.c_str());
    printf("  download      %.1f MB, from %s\n", b.size / 1048576.0, src.token.empty() ? "nightly.link" : "GitHub (with your token)");
    printf("  its checks    %s%s\x1b[0m\n", state == "passed" ? "\x1b[32m" : state == "failed" ? "\x1b[31m" : "\x1b[33m", state.c_str());
    if (b.sha256.empty()) printf("  (GitHub gave no SHA-256 for it, so the download is checked by its size and CRC-32 only)\n");
    if (have == b.version) {
        printf("\nThat's the build on the SD card already.\n");
        return launch(target);
    }
    if (state == "failed") {
        printf("\n\x1b[31mIts checks failed on GitHub.\x1b[0m It may not work.\nA: install it anyway    %sB: leave\n",
               exists(target) ? "X: start the one on the SD card    " : "");
        consoleUpdate(nullptr);
        u64 k = wait_for(HidNpadButton_A | HidNpadButton_B | (exists(target) ? HidNpadButton_X : 0));
        if (k & HidNpadButton_B) return false;
        if (k & HidNpadButton_X) return launch(target);
    }

    mkdir(kDir, 0777);
    std::string unpacked = target + ".devbuild";
    printf("\nDownloading over %d connections and unpacking as it comes (B stops)...\n", devbuild::Fetch().connections);
    appletSetAutoSleepDisabled(true);
    appletSetCpuBoostMode(ApmCpuBoostMode_FastLoad);   // TLS is the console's bottleneck
    devbuild::Fetch opt;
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
    bool ok = devbuild::fetch_nro(src, devbuild::zip_url(src, b), b.size, b.sha256, unpacked, [](uint64_t done, uint64_t total) {
        bar(done, total);
        return !(buttons() & HidNpadButton_B);
    }, err, opt);
    double secs = armTicksToNs(armGetSystemTick() - started) / 1e9;
    appletSetCpuBoostMode(ApmCpuBoostMode_Normal);
    appletSetAutoSleepDisabled(false);
    printf("\n");
    if (!ok) return fall_back(target, err == "stopped" ? "The download stopped." : "It didn't download or unpack.", err);
    printf("Downloaded and unpacked in %.1f s (%.1f MB/s)%s.\n", secs, secs > 0 ? b.size / 1048576.0 / secs : 0.0,
           b.sha256.empty() ? "" : "; its SHA-256 matches GitHub's");
    std::string got = devbuild::nro_version(unpacked);
    if (!got.empty() && got != b.version) {
        remove(unpacked.c_str());
        return fall_back(target, "The build isn't the one GitHub named.", "it says it is " + got + ", not " + b.version);
    }
    if (!devbuild::install(unpacked, target, err)) {
        remove(unpacked.c_str());
        return fall_back(target, "It didn't install.", err);
    }
    printf("\n\x1b[32mOpenCodeNX %s is installed\x1b[0m in %s.\n", b.version.c_str(), target.c_str());
    return launch(target);
}

}  // namespace

int main(int argc, char** argv) {
    if (argc > 0 && argv[0] && strncmp(argv[0], "sdmc:/", 6) == 0 && strstr(argv[0], ".nro")) g_self = argv[0];
    for (int i = 1; i < argc; i++)
        if (argv[i] && strcmp(argv[i], "--updated") == 0) g_updated = true;
    consoleInit(nullptr);
    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    padInitializeDefault(&g_pad);
    // Bigger socket buffers than libnx's: a download over Wi-Fi keeps more
    // in flight.
    SocketInitConfig sc = *socketGetDefaultInitConfig();
    sc.tcp_rx_buf_size = 0x40000;
    sc.tcp_rx_buf_max_size = 0x100000;
    sc.sb_efficiency = 8;
    sc.num_bsd_sessions = 8;
    bool net = R_SUCCEEDED(socketInitialize(&sc)) || R_SUCCEEDED(socketInitializeDefault());
    curl_global_init(CURL_GLOBAL_DEFAULT);
    if (!net) {
        heading();
        fail("The network didn't start.", "Check the console's internet connection and try again.");
    } else {
        run();
    }
    curl_global_cleanup();
    if (net) socketExit();
    consoleExit(nullptr);
    return 0;
}
