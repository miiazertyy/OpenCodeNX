// main.cpp — OpenCodeNX's chat agent on the console: a program of its own
// that the OpenCodeNX sysmodule starts when a browser opens the WebUI while
// the app is closed (see src/server/agentd.hpp). It runs in the system's
// memory, which every system module shares, so it takes what it needs and
// no more, and says so when there isn't enough.
#include <switch.h>

#include <atomic>
#include <string>

#include "core/http.hpp"
#include "core/vfs.hpp"
#include "platform/platform.hpp"
#include "server/agentd.hpp"

namespace {
constexpr const char* kData = "/switch/OpenCodeNX";
// Its heap: up to kHeapMax, leaving kLeave for the other system modules, the
// overlay and the games; under kHeapMin it doesn't start. Its code takes
// about 3 MB more. Leaving only 2 MB wasn't enough: a game starting needs the
// system's modules to grow (in 2 MB steps), one failed, and Atmosphere's
// fatal error screen couldn't start either. While it runs, it quits under
// 5 MB free (agentd.cpp), and the sysmodule stops it under 6 MB. 8 MB was
// too little for a long chat and a turn, and 12 for one with pictures: it
// takes 16 when 26 are free.
constexpr u64 kHeapMax = 16ull << 20, kHeapMin = 6ull << 20, kLeave = 10ull << 20;
u64 g_heap = 0, g_free = 0;

// The way out, whatever holds it up. A thread still waiting in a socket call
// (a browser's connection, say) kept socketExit waiting for the network
// service's buffers back, for good: the process stayed, with its memory and
// threads, after "quit", and the console froze when a game or app started
// next. Once it quits, this ends the process if it is still here 20 s later.
std::atomic<bool> g_quitting{false};
std::string g_log;
Thread g_watchdog;

void watchdog(void*) {
    while (!g_quitting.load()) svcSleepThread(500'000'000);
    for (int i = 0; i < 40; i++) svcSleepThread(500'000'000);
    oc::agentd::log_line(g_log, "exit: still here 20 s after quitting (something didn't end): the process ends now");
    svcExitProcess();
}
}  // namespace

extern "C" {

u32 __nx_applet_type = AppletType_None;
u32 __nx_fs_num_sessions = 2;

void __libnx_init_time(void);

void __libnx_initheap(void) {
    extern void* fake_heap_start;
    extern void* fake_heap_end;
    u64 total = 0, used = 0;
    svcGetInfo(&total, InfoType_TotalMemorySize, CUR_PROCESS_HANDLE, 0);
    svcGetInfo(&used, InfoType_UsedMemorySize, CUR_PROCESS_HANDLE, 0);
    g_free = total > used ? total - used : 0;
    u64 want = g_free > kLeave ? g_free - kLeave : 0;
    if (want > kHeapMax) want = kHeapMax;
    want &= ~(u64)0x1FFFFF;   // the heap grows in 2 MB steps
    if (want < kHeapMin) want = 0x200000;   // enough to say why it stops
    void* addr = nullptr;
    if (R_FAILED(svcSetHeapSize(&addr, want))) {
        want = 0x200000;
        if (R_FAILED(svcSetHeapSize(&addr, want))) diagAbortWithResult(MAKERESULT(Module_Libnx, LibnxError_HeapAllocFailed));
    }
    g_heap = want;
    fake_heap_start = addr;
    fake_heap_end = (char*)addr + want;
}

void __appInit(void) {
    Result rc = smInitialize();
    if (R_FAILED(rc)) diagAbortWithResult(MAKERESULT(Module_Libnx, LibnxError_InitFail_SM));
    if (R_SUCCEEDED(setsysInitialize())) {
        SetSysFirmwareVersion fw;
        if (R_SUCCEEDED(setsysGetFirmwareVersion(&fw))) hosversionSet(MAKEHOSVERSION(fw.major, fw.minor, fw.micro));
        setsysExit();
    }
    rc = fsInitialize();
    if (R_FAILED(rc)) diagAbortWithResult(MAKERESULT(Module_Libnx, LibnxError_InitFail_FS));
    fsdevMountSdmc();
    if (R_SUCCEEDED(timeInitialize())) __libnx_init_time();
    // Socket buffers sized for a WebUI and a model's stream, not for
    // downloads: this is system memory.
    // The pool holds sb_efficiency sockets at the max sizes; sockets start
    // small and grow, so the WebUI's browsers, the model's stream and the
    // requests to the sysmodule all fit (fixed buffers left room for 2).
    static SocketInitConfig sock = {
        .tcp_tx_buf_size = 0x4000,
        .tcp_rx_buf_size = 0x8000,
        .tcp_tx_buf_max_size = 0x10000,
        .tcp_rx_buf_max_size = 0x10000,
        .udp_tx_buf_size = 0x2400,
        .udp_rx_buf_size = 0x2400,
        .sb_efficiency = 4,
        .num_bsd_sessions = 6,   // each waiting socket call holds one
        .bsd_service_type = BsdServiceType_Auto,
    };
    bool ok = R_SUCCEEDED(socketInitialize(&sock));
    if (!ok) {
        sock.num_bsd_sessions = 3;   // the console's own limit was lower
        ok = R_SUCCEEDED(socketInitialize(&sock));
    }
    if (!ok) {
        // What worked before.
        sock.tcp_tx_buf_size = 0x10000;
        sock.tcp_rx_buf_size = 0x20000;
        sock.tcp_tx_buf_max_size = sock.tcp_rx_buf_max_size = 0;
        sock.sb_efficiency = 2;
        socketInitialize(&sock);
    }
}

void __appExit(void) {
    socketExit();
    timeExit();
    fsdevUnmountAll();
    fsExit();
    smExit();
}

}  // extern "C"

int main(int, char**) {
    using namespace oc;
    vfs::set_root("sdmc:");
    vfs::set_home(kData);
    // What it reads from the app's bundle (the WebUI's fonts and scripts, the
    // model list), the app copies here.
    vfs::set_romfs(std::string("sdmc:") + kData + "/agentd/romfs");
    std::string log = std::string(kData) + "/logs/agentd.log";
    g_log = log;
    std::string err_file = std::string(kData) + "/agentd/error.txt";
    vfs::remove_file(err_file);
    if (g_heap < kHeapMin) {
        std::string why = "not enough system memory for the chat: " + std::to_string(g_free >> 20) + " MB free, and it needs " +
                          std::to_string((kHeapMin + kLeave) >> 20) + " MB (" + std::to_string(kHeapMin >> 20) + " MB for itself, " +
                          std::to_string(kLeave >> 20) + " MB left for games and the system)";
        agentd::log_line(log, why);
        vfs::write_file(err_file, why);
        return 2;
    }
    platform::init();
    http::global_init();
    http::set_user_agent(std::string("OpenCodeNX/") + APP_VERSION);
    agentd::Options o;
    o.data_dir = kData;
    o.root = "/";
    o.log_path = log;
    o.chat_budget = g_heap / 6;   // a turn takes about three times the chat, and its pictures
    // Above the agent's own threads (59) and its main thread (44).
    bool guarded = R_SUCCEEDED(threadCreate(&g_watchdog, watchdog, nullptr, nullptr, 0x4000, 0x2A, -2)) &&
                   R_SUCCEEDED(threadStart(&g_watchdog));
    o.on_quit = [] { g_quitting = true; };
    agentd::log_line(log, "started with " + std::to_string(g_heap >> 20) + " MB (" + std::to_string(g_free >> 20) + " MB were free)");
    int rc = agentd::run(o);
    g_quitting = true;
    // A thread that hasn't ended by now waits in a socket call: closing the
    // services under it would wait for good, so the kernel closes them.
    if (!platform::wait_threads(3000)) {
        agentd::log_line(log, "exit: " + std::to_string(platform::live_threads()) + " threads still waiting: the process ends without them");
        svcExitProcess();
    }
    if (!guarded) agentd::log_line(log, "exit: (no watchdog thread)");
    platform::shutdown();
    return rc;
}
