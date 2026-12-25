// main.cpp: OpenCodeNX's overlay on the console.
//
// nx-ovlloader (started at boot by Atmosphère, with the Tesla menu or
// Ultrahand) loads this .ovl into its own process, which isn't an applet: no
// window of its own and a few MB of memory. So the overlay makes its own
// layer above the game, draws the panel into it, reads the controller
// itself, and while it's shown keeps the game and the system applets from
// getting the controller.
#include <switch.h>
#include <atomic>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "ovl.hpp"

extern "C" {
// Not an applet, and a small GPU transfer memory for one small layer.
u32 __nx_applet_type = AppletType_None;
u32 __nx_fs_num_sessions = 1;
u32 __nx_nv_transfermem_size = 0x40000;
// libnx opens the layer with this id in viCreateLayer.
extern u64 __nx_vi_layer_id;
void __appInit(void);
void __appExit(void);
}

static Result g_sock_rc = 0;   // socketInitialize's, for the log
static bool g_nifm = false, g_time = false;
static std::string g_language;   // the console's ("fr", "en-US")

void __appInit(void) {
    if (R_FAILED(smInitialize())) diagAbortWithResult(MAKERESULT(Module_Libnx, LibnxError_InitFail_SM));
    if (R_SUCCEEDED(setsysInitialize())) {
        SetSysFirmwareVersion fw;
        if (R_SUCCEEDED(setsysGetFirmwareVersion(&fw))) hosversionSet(MAKEHOSVERSION(fw.major, fw.minor, fw.micro));
        setsysExit();
    }
    g_time = R_SUCCEEDED(timeInitialize());
    if (R_SUCCEEDED(setInitialize())) {
        u64 code = 0;
        char text[9] = {};
        if (R_SUCCEEDED(setGetSystemLanguage(&code))) memcpy(text, &code, 8);
        g_language = text;
        setExit();
    }
    fsInitialize();
    fsdevMountSdmc();
    hidInitialize();
    hidsysInitialize();
    plInitialize(PlServiceType_User);
    pmdmntInitialize();
    g_nifm = R_SUCCEEDED(nifmInitialize(NifmServiceType_User));   // the console's address, for the WebUI's
    // Room for 4 connections' buffers (sb_efficiency): with 1, a socket
    // still closing (the agent, then the sysmodule, polled in turn) left no
    // room for the next one, and requests failed with "no socket".
    static const SocketInitConfig sock = {
        .tcp_tx_buf_size = 0x2000,
        .tcp_rx_buf_size = 0x4000,
        .tcp_tx_buf_max_size = 0,
        .tcp_rx_buf_max_size = 0,
        .udp_tx_buf_size = 0x400,
        .udp_rx_buf_size = 0x400,
        .sb_efficiency = 4,
        .num_bsd_sessions = 2,
        .bsd_service_type = BsdServiceType_Auto,
    };
    g_sock_rc = socketInitialize(&sock);
}

void __appExit(void) {
    socketExit();
    if (g_nifm) nifmExit();
    if (g_time) timeExit();
    pmdmntExit();
    plExit();
    hidsysExit();
    hidExit();
    fsdevUnmountAll();
    fsExit();
    smExit();
}

namespace {

// IManagerDisplayService's AddToLayerStack (command 6000: the stack, then
// the layer id), which libnx doesn't wrap. A layer is shown only on the
// stacks it's in: the TV and the handheld screen, screenshots and videos.
Result add_to_layer_stack(ViLayer* layer, u32 stack) {
    const struct {
        u32 stack;
        u32 pad;
        u64 layer_id;
    } in = {stack, 0, layer->layer_id};
    return serviceDispatchIn(viGetSession_IManagerDisplayService(), 6000, in);
}

// hid:sys EnableAppletToGetInput (command 503) for another process: whether
// the applet with that resource user id (a process id) gets the controller.
// libnx's own wrapper only names its own process.
Result applet_input(bool enable, u64 aruid) {
    const struct {
        u8 enable;
        u8 pad[7];
        u64 aruid;
    } in = {enable, {0}, aruid};
    return serviceDispatchIn(hidsysGetServiceSession(), 503, in);
}

// While the panel is shown, the game and the system's applets (program ids
// 0100000000001000 to 010000000000101F) don't get the controller.
void take_controller(bool take) {
    for (u64 id = 0x0100000000001000ull; id <= 0x010000000000101Full; id++) {
        u64 pid = 0;
        if (R_SUCCEEDED(pmdmntGetProcessId(&pid, id)) && pid) applet_input(!take, pid);
    }
    u64 app = 0;
    if (R_SUCCEEDED(pmdmntGetApplicationProcessId(&app)) && app) applet_input(!take, app);
    applet_input(true, 0);
}

// The Tesla menu's and Ultrahand's key combo, "L+DDOWN+RS" by default.
std::string read_combo() {
    for (const char* path : {"sdmc:/config/ultrahand/config.ini", "sdmc:/config/tesla/config.ini"}) {
        FILE* f = fopen(path, "r");
        if (!f) continue;
        char line[256];
        std::string combo;
        while (fgets(line, sizeof line, f)) {
            std::string s = line;
            size_t eq = s.find('=');
            if (eq == std::string::npos) continue;
            std::string k = s.substr(0, eq), v = s.substr(eq + 1);
            auto trim = [](std::string& t) {
                while (!t.empty() && (t.back() == '\n' || t.back() == '\r' || t.back() == ' ')) t.pop_back();
                while (!t.empty() && t[0] == ' ') t.erase(0, 1);
            };
            trim(k);
            trim(v);
            if (k == "key_combo" && !v.empty()) combo = v;
        }
        fclose(f);
        if (!combo.empty()) return combo;
    }
    return "L+DDOWN+RS";
}

u64 combo_mask(const std::string& combo) {
    static const struct { const char* name; u64 bit; } keys[] = {
        {"A", HidNpadButton_A}, {"B", HidNpadButton_B}, {"X", HidNpadButton_X}, {"Y", HidNpadButton_Y},
        {"LS", HidNpadButton_StickL}, {"RS", HidNpadButton_StickR}, {"LSTICK", HidNpadButton_StickL},
        {"RSTICK", HidNpadButton_StickR}, {"L", HidNpadButton_L}, {"R", HidNpadButton_R}, {"ZL", HidNpadButton_ZL},
        {"ZR", HidNpadButton_ZR}, {"PLUS", HidNpadButton_Plus}, {"MINUS", HidNpadButton_Minus},
        {"DLEFT", HidNpadButton_Left}, {"DUP", HidNpadButton_Up}, {"DRIGHT", HidNpadButton_Right},
        {"DDOWN", HidNpadButton_Down},
    };
    u64 m = 0;
    size_t i = 0;
    while (i <= combo.size()) {
        size_t p = combo.find('+', i);
        std::string k = combo.substr(i, p == std::string::npos ? std::string::npos : p - i);
        for (auto& c : k) c = (char)toupper((unsigned char)c);
        for (auto& e : keys)
            if (k == e.name) m |= e.bit;
        if (p == std::string::npos) break;
        i = p + 1;
    }
    return m ? m : (HidNpadButton_L | HidNpadButton_Down | HidNpadButton_StickR);
}

u64 now_ms() { return armTicksToNs(armGetSystemTick()) / 1000000; }

}  // namespace

int main(int argc, char** argv) {
    (void)argc;
    (void)argv;
    // The console's own fonts: the standard one, then the others for what it lacks.
    ovl::Font font;
    for (PlSharedFontType t : {PlSharedFontType_Standard, PlSharedFontType_NintendoExt, PlSharedFontType_ChineseSimplified,
                               PlSharedFontType_ExtChineseSimplified, PlSharedFontType_ChineseTraditional, PlSharedFontType_KO}) {
        PlFontData fd;
        if (R_SUCCEEDED(plGetSharedFontByType(&fd, t))) 
            font.add((const uint8_t*)fd.address, fd.size,
                     t == PlSharedFontType_ChineseSimplified || t == PlSharedFontType_ExtChineseSimplified || t == PlSharedFontType_ChineseTraditional);
    }

    // A layer over everything, on the left: 448x720 pixels scaled to the
    // display's 1920x1080 coordinates.
    ViDisplay display;
    ViLayer layer;
    NWindow win;
    Framebuffer fb;
    bool video = R_SUCCEEDED(viInitialize(ViServiceType_Manager)) && R_SUCCEEDED(viOpenDefaultDisplay(&display)) &&
                 R_SUCCEEDED(viCreateManagedLayer(&display, (ViLayerFlags)0, 0, &__nx_vi_layer_id)) &&
                 R_SUCCEEDED(viCreateLayer(&display, &layer));
    if (video) {
        viSetLayerScalingMode(&layer, ViScalingMode_FitToLayer);
        s32 z = 0;
        viSetLayerZ(&layer, R_SUCCEEDED(viGetZOrderCountMax(&display, &z)) && z > 0 ? z : 255);
        for (u32 st : {ViLayerStack_Default, ViLayerStack_Lcd, ViLayerStack_Screenshot, ViLayerStack_Recording,
                       ViLayerStack_Arbitrary, ViLayerStack_LastFrame, ViLayerStack_Null, ViLayerStack_ApplicationForDebug})
            add_to_layer_stack(&layer, st);
        viSetLayerSize(&layer, ovl::kWidth * 1920 / 1280, ovl::kHeight * 1080 / 720);
        viSetLayerPosition(&layer, 0.0f, 0.0f);
        video = R_SUCCEEDED(nwindowCreateFromLayer(&win, &layer)) &&
                R_SUCCEEDED(framebufferCreate(&fb, &win, ovl::kWidth, ovl::kHeight, PIXEL_FORMAT_RGBA_4444, 2)) &&
                R_SUCCEEDED(framebufferMakeLinear(&fb));
    }
    if (!video) {
        __appExit();
        return 1;
    }

    ovl::Env env;
    env.sd = "sdmc:";
    env.combo = read_combo();
    env.local_ip = [] {
        u32 ip = 0;
        if (!g_nifm || R_FAILED(nifmGetCurrentIpAddress(&ip)) || ip == 0) return std::string();
        char b[16];
        snprintf(b, sizeof b, "%u.%u.%u.%u", ip & 0xFF, (ip >> 8) & 0xFF, (ip >> 16) & 0xFF, ip >> 24);
        return std::string(b);
    };
    env.wall_ms = [] {
        u64 t = 0;
        return g_time && R_SUCCEEDED(timeGetCurrentTime(TimeType_Default, &t)) ? (int64_t)t * 1000 : 0;
    };
    env.language = g_language;
    // A thread starts at the lowest priority there is, and on the core every
    // system program shares, whatever draws or works then keeps it waiting:
    // the overlay's get this one's, the SD card's just under it.
    s32 prio = 0x2C;
    svcGetThreadPriority(&prio, CUR_THREAD_HANDLE);
    // Its threads (this one and the two it starts), for the processor time
    // shown at the top.
    static Handle threads[4];
    static std::atomic<int> n_threads{0};
    threads[n_threads++] = threadGetCurHandle();
    env.on_thread = [prio](bool disk) {
        svcSetThreadPriority(CUR_THREAD_HANDLE, (u32)(disk ? std::min(prio + 1, 0x3B) : prio));
        int i = n_threads.fetch_add(1);
        if (i < 4) threads[i] = threadGetCurHandle();
    };
    env.usage = [](uint64_t& ram, uint64_t& cpu, uint64_t& clock) {
        u64 used = 0;
        if (R_FAILED(svcGetInfo(&used, InfoType_UsedMemorySize, CUR_PROCESS_HANDLE, 0))) return false;
        ram = used;
        cpu = 0;
        for (int i = 0; i < n_threads.load() && i < 4; i++) {
            u64 t = 0;
            if (R_SUCCEEDED(svcGetInfo(&t, InfoType_ThreadTickCount, threads[i], ~0ull))) cpu += t;
        }
        clock = armGetSystemTick();
        return true;
    };
    env.firmware_ok = hosversionAtLeast(23, 0, 1);
    u64 combo = combo_mask(env.combo);
    ovl::App app(env, font);
    if (R_FAILED(g_sock_rc)) {
        char rc[64];
        snprintf(rc, sizeof rc, "the network didn't start (socketInitialize: 0x%X)", (unsigned)g_sock_rc);
        app.log(rc);
    }

    padConfigureInput(8, HidNpadStyleSet_NpadStandard);
    PadState pad;
    padInitializeAny(&pad);
    hidInitializeTouchScreen();

    bool shown = true, drawn_hidden = false, holding = true;
    std::string last_banner;
    take_controller(true);
    u64 dirs = HidNpadButton_Up | HidNpadButton_Down | HidNpadButton_Left | HidNpadButton_Right;
    u64 held_since = 0, last_repeat = 0;
    // The finger followed is the newest: typing with two thumbs, one goes
    // down before the other is up. Where it started, and where it is.
    struct { bool on = false; u32 id = 0, serial = 0; int x0 = 0, y0 = 0, x = 0, y = 0; } finger;
    u32 seen[16];
    int n_seen = 0;

    while (!app.wants_exit()) {
        padUpdate(&pad);
        u64 held = padGetButtons(&pad), down = padGetButtonsDown(&pad);
        // The left stick moves like the d-pad.
        auto stick = [](u64 b, u64 s, u64 d) { return (b & s) ? d : 0; };
        u64 sdir = stick(held, HidNpadButton_StickLUp, HidNpadButton_Up) | stick(held, HidNpadButton_StickLDown, HidNpadButton_Down) |
                   stick(held, HidNpadButton_StickLLeft, HidNpadButton_Left) | stick(held, HidNpadButton_StickLRight, HidNpadButton_Right);
        u64 sdown = stick(down, HidNpadButton_StickLUp, HidNpadButton_Up) | stick(down, HidNpadButton_StickLDown, HidNpadButton_Down) |
                    stick(down, HidNpadButton_StickLLeft, HidNpadButton_Left) | stick(down, HidNpadButton_StickLRight, HidNpadButton_Right);
        held |= sdir;
        down |= sdown;
        u64 now = now_ms();
        // A held direction repeats after 400 ms, every 80 ms.
        if (down & dirs) held_since = last_repeat = now;
        else if ((held & dirs) && now - held_since > 400 && now - last_repeat > 80) {
            down |= held & dirs;
            last_repeat = now;
        }
        bool combo_now = (held & combo) == combo && (down & combo);

        ovl::Input in;
        in.down = down & 0xFFFF;
        in.held = held & 0xFFFF;
        in.rstick_y = padGetStickPos(&pad, 1).y;
        HidTouchScreenState ts = {};
        int touches = hidGetTouchScreenStates(&ts, 1) ? std::min((int)ts.count, 16) : 0;
        const HidTouchState *mine = nullptr, *fresh = nullptr;
        for (int i = 0; i < touches; i++) {
            const HidTouchState& t = ts.touches[i];
            if (std::find(seen, seen + n_seen, t.finger_id) == seen + n_seen) fresh = &t;
            else if (finger.on && t.finger_id == finger.id) mine = &t;
        }
        if (mine) finger.x = (int)mine->x, finger.y = (int)mine->y;
        if (finger.on && (fresh || !mine)) {   // it lifted, or a newer one takes over
            finger.on = false;
            if (abs(finger.x - finger.x0) < 24 && abs(finger.y - finger.y0) < 24 && finger.x0 < ovl::kWidth) {
                in.tap = true;
                in.tx = finger.x0;
                in.ty = finger.y0;
            }
        }
        if (fresh) {
            finger.on = true;
            finger.id = fresh->finger_id;
            finger.serial++;
            finger.x0 = finger.x = (int)fresh->x;
            finger.y0 = finger.y = (int)fresh->y;
        }
        // One that started on the panel drags what's under it.
        if (finger.on && finger.x0 < ovl::kWidth) {
            in.touching = true;
            in.touch_x = finger.x;
            in.touch_y = finger.y;
            in.finger = finger.serial;
        }
        n_seen = touches;
        for (int i = 0; i < touches; i++) seen[i] = ts.touches[i].finger_id;

        if (combo_now) {
            app.show(!app.shown());
            in = ovl::Input();   // the combo's own buttons do nothing else
        }
        if (!app.shown() || app.through()) in = ovl::Input();
        app.tick(in, now);

        if (app.shown() != shown) {
            shown = app.shown();
            drawn_hidden = false;
        }
        // The panel holds the controller, unless it's hidden or the agent's
        // input goes to the game behind it (then the panel only shows it).
        bool hold = app.shown() && !app.through();
        if (hold != holding) {
            holding = hold;
            take_controller(hold);
        }
        if (shown) {
            // Drawn when something changed only: drawing every frame took
            // the time the agent and the sysmodule need on the same core.
            bool changed = app.needs_draw();
            if (changed) {
                u32 stride = 0;
                uint16_t* buf = (uint16_t*)framebufferBegin(&fb, &stride);
                ovl::Canvas c(buf, ovl::kWidth, ovl::kHeight, (int)(stride / sizeof(uint16_t)));
                app.draw(c);
                framebufferEnd(&fb);
            }
            svcSleepThread((changed ? 5 : 16) * 1000000ull);
        } else {
            // Hidden: a clear layer, or the banner when the agent asks something.
            std::string b = app.banner();
            if (!drawn_hidden || b != last_banner) {
                for (int i = 0; i < 2; i++) {   // both buffers
                    u32 stride = 0;
                    uint16_t* buf = (uint16_t*)framebufferBegin(&fb, &stride);
                    ovl::Canvas c(buf, ovl::kWidth, ovl::kHeight, (int)(stride / sizeof(uint16_t)));
                    app.draw(c);
                    framebufferEnd(&fb);
                }
                drawn_hidden = true;
                last_banner = b;
            }
            svcSleepThread(30 * 1000000ull);
        }
    }

    app.goodbye();
    take_controller(false);
    framebufferClose(&fb);
    nwindowClose(&win);
    viDestroyManagedLayer(&layer);
    viCloseDisplay(&display);
    viExit();
    // Back to the menu that started us.
    if (envHasNextLoad()) envSetNextLoad("sdmc:/switch/.overlays/ovlmenu.ovl", "sdmc:/switch/.overlays/ovlmenu.ovl --skipCombo");
    return 0;
}
