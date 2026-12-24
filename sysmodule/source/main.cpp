// main.cpp: the OpenCodeNX sysmodule (ocnxd in the code).
#include <switch.h>

#include "ctl.hpp"
#include "../../src/core/hekate.hpp"

// The heap is always taken in full: with the buffer the screen's pictures
// are captured into (512 KB, beside it: PictureBuffer), it is the
// sysmodule's RAM, 1.78 MB. It covers the socket pool (384 KB), four
// request threads (64 KB stacks) and, while something controls the console,
// the dot on the screen (about 290 KB: the GPU's transfer memory and its
// layer's buffers); "memory:" lines in logs/sysmodule.log show how much is
// used, and a request that would run it out is answered 503.
#define INNER_HEAP_SIZE 0x148000

namespace ocnxd { Backend* switch_backend(); }

static int g_sock_kb = 0, g_sock_sessions = 0;

// The socket buffer pool a config asks for (libnx's own formula).
static int pool_kb(const SocketInitConfig& c) {
    u32 tx = c.tcp_tx_buf_max_size ? c.tcp_tx_buf_max_size : c.tcp_tx_buf_size;
    u32 rx = c.tcp_rx_buf_max_size ? c.tcp_rx_buf_max_size : c.tcp_rx_buf_size;
    u32 sum = (tx + rx + c.udp_tx_buf_size + c.udp_rx_buf_size + 0xFFF) & ~0xFFFu;
    return (int)(c.sb_efficiency * sum / 1024);
}

extern "C" {

u32 __nx_applet_type = AppletType_None;
u32 __nx_fs_num_sessions = 1;
// The GPU's transfer memory, for the dot's small layer (libnx's default is
// 8 MB); taken from the heap only while the dot's layer is open.
u32 __nx_nv_transfermem_size = 0x40000;

void __libnx_initheap(void) {
    static u8 inner_heap[INNER_HEAP_SIZE];
    extern void* fake_heap_start;
    extern void* fake_heap_end;
    fake_heap_start = inner_heap;
    fake_heap_end = inner_heap + sizeof(inner_heap);
}

void __appInit(void) {
    Result rc = smInitialize();
    if (R_FAILED(rc)) diagAbortWithResult(MAKERESULT(Module_Libnx, LibnxError_InitFail_SM));
    rc = setsysInitialize();
    if (R_SUCCEEDED(rc)) {
        SetSysFirmwareVersion fw;
        if (R_SUCCEEDED(setsysGetFirmwareVersion(&fw))) hosversionSet(MAKEHOSVERSION(fw.major, fw.minor, fw.micro));
        setsysExit();
    }
    rc = fsInitialize();
    if (R_FAILED(rc)) diagAbortWithResult(MAKERESULT(Module_Libnx, LibnxError_InitFail_FS));
    fsdevMountSdmc();
    // Socket buffers come from one pool (from this heap): sb_efficiency
    // sockets at the max sizes. Sockets start small and grow when they need
    // to, so a dozen fit: both listening ports, the app's requests and the
    // browsers'. (With fixed 64 KB buffers and 2 of them, a second
    // connection was reset before it was accepted.)
    static SocketInitConfig sock = {
        .tcp_tx_buf_size = 0x2000,        // like sys-ftpd: small, growing
        .tcp_rx_buf_size = 0x2000,
        .tcp_tx_buf_max_size = 0x10000,   // screen pictures go out in a few
        .tcp_rx_buf_max_size = 0x8000,    // requests are small
        .udp_tx_buf_size = 0,
        .udp_rx_buf_size = 0,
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
        // What worked before (room for 2 sockets).
        sock.tcp_tx_buf_size = sock.tcp_rx_buf_size = 0x10000;
        sock.tcp_tx_buf_max_size = sock.tcp_rx_buf_max_size = 0;
        sock.udp_tx_buf_size = sock.udp_rx_buf_size = 0x2400;
        sock.sb_efficiency = 2;
        ok = R_SUCCEEDED(socketInitialize(&sock));
    }
    g_sock_kb = ok ? pool_kb(sock) : 0;
    g_sock_sessions = ok ? (int)sock.num_bsd_sessions : 0;
    // sm stays open: the services are opened when first used.
}

void __appExit(void) {
    socketExit();
    fsdevUnmountAll();
    fsExit();
    smExit();
}

}  // extern "C"

int main(int, char**) {
    ocnxd::Backend* be = ocnxd::switch_backend();
    ocnxd::Server srv(*be, "/switch/OpenCodeNX", "");
    // The agent restarted the console past hekate's menu (Mariko): its ini
    // goes back to what it was.
    bool ini = oc::hekate::restore_ini();
    srv.set_note_on_start("sockets: " + std::to_string(g_sock_kb) + " KB of buffers, " + std::to_string(g_sock_sessions) + " sessions" +
                          (ini ? "; hekate_ipl.ini put back after the agent's restart" : ""));
    srv.run("/switch/OpenCodeNX/console-control.json");
    return 0;
}
