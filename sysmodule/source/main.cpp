// main.cpp: the OpenCodeNX sysmodule (ocnxd in the code).
#include <switch.h>

#include "ctl.hpp"

#define INNER_HEAP_SIZE 0x300000

namespace ocnxd { Backend* switch_backend(); }

extern "C" {

u32 __nx_applet_type = AppletType_None;
u32 __nx_fs_num_sessions = 1;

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
    // Small socket buffers: this lives in the system's memory pool.
    static SocketInitConfig sock = {
        .tcp_tx_buf_size = 0x10000,
        .tcp_rx_buf_size = 0x10000,
        .tcp_tx_buf_max_size = 0,
        .tcp_rx_buf_max_size = 0,
        .udp_tx_buf_size = 0x2400,
        .udp_rx_buf_size = 0x2400,
        .sb_efficiency = 2,
        .num_bsd_sessions = 6,   // each waiting socket call holds one
        .bsd_service_type = BsdServiceType_Auto,
    };
    if (R_FAILED(socketInitialize(&sock))) {
        sock.num_bsd_sessions = 3;   // the console's own limit was lower
        socketInitialize(&sock);
    }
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
    srv.run("/switch/OpenCodeNX/console-control.json");
    return 0;
}
