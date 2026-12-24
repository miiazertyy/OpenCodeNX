// backend_switch.cpp: ocnxd's Backend on the console, with libnx.
#include <switch.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <malloc.h>
#include <map>
#include <unistd.h>
#include <mutex>

#include "ctl.hpp"

extern "C" {
extern void* fake_heap_start;
extern void* fake_heap_end;
// libnx opens the layer with this id in viCreateLayer (the dot's).
extern u64 __nx_vi_layer_id;
}
#include "dmntcht.h"

namespace ocnxd {

namespace {

std::string rc_text(const char* what, Result rc) {
    char b[96];
    snprintf(b, sizeof b, "%s failed (%04d-%04d, 0x%x)", what, 2000 + R_MODULE(rc), R_DESCRIPTION(rc), rc);
    return b;
}

// IManagerDisplayService (vi:m) commands libnx doesn't wrap: AddToLayerStack
// (6000: a layer is shown only on the stacks it's in) and DestroyManagedLayer
// (2011) for a layer that was made but couldn't be opened.
Result layer_to_stack(u64 layer_id, u32 stack) {
    const struct {
        u32 stack;
        u32 pad;
        u64 layer_id;
    } in = {stack, 0, layer_id};
    return serviceDispatchIn(viGetSession_IManagerDisplayService(), 6000, in);
}
Result destroy_managed_layer(u64 layer_id) { return serviceDispatchIn(viGetSession_IManagerDisplayService(), 2011, layer_id); }

// What showing the dot takes from the heap: the GPU's transfer memory
// (__nx_nv_transfermem_size in main.cpp), the layer's two buffers and a
// linear copy, and 64 KB to spare. INNER_HEAP_SIZE grew by as much, so a
// screenshot still fits while it shows.
constexpr size_t kDotHeapNeeds = 0x40000 + 0x8000 + 0x10000;

class SwitchBackend : public Backend {
public:
    Json info() override {
        Json j = Json::object();
        u32 v = hosversionGet();
        char fw[32];
        snprintf(fw, sizeof fw, "%u.%u.%u", HOSVER_MAJOR(v), HOSVER_MINOR(v), HOSVER_MICRO(v));
        j["firmware"] = fw;
        j["atmosphere"] = hosversionIsAtmosphere();
        Json f = Json::object();
        f["screen"] = hosversionAtLeast(9, 0, 0);
        f["controller"] = hosversionAtLeast(7, 0, 0);
        {
            std::lock_guard<std::mutex> g(cht_mu_);
            f["memory"] = cht_open();
        }
        f["apps"] = true;
        j["features"] = f;
        return j;
    }

    bool screen_jpeg(char* buf, size_t cap, size_t& size, bool overlays, std::string& err) override {
        if (!hosversionAtLeast(9, 0, 0)) { err = "screenshots need firmware 9.0.0 or later"; return false; }
        std::lock_guard<std::mutex> g(caps_mu_);
        Result rc = 0;
        // Twice: the service's session is opened again when a capture fails.
        for (int i = 0; i < 2; i++) {
            if (!caps_) {
                rc = capsscInitialize();
                if (R_FAILED(rc)) { err = rc_text("caps:sc", rc); return false; }
                caps_ = true;
            }
            u64 n = 0;
            rc = capsscCaptureJpegScreenShot(&n, buf, cap, overlays ? ViLayerStack_Default : ViLayerStack_Screenshot, 1000000000ull);
            if (R_SUCCEEDED(rc) && n) {
                size = n > cap ? cap : (size_t)n;
                return true;
            }
            capsscExit();
            caps_ = false;
            if (!i) svcSleepThread(150000000ll);
        }
        err = R_FAILED(rc) ? rc_text("the screenshot", rc) : std::string("the console gave an empty picture");
        return false;
    }

    bool heap(size_t& size, size_t& free_bytes, size_t& peak) override {
        char* lo = (char*)fake_heap_start;
        char* hi = (char*)fake_heap_end;
        if (!lo || hi <= lo) return false;
        struct mallinfo mi = mallinfo();
        char* brk = (char*)sbrk(0);
        size = (size_t)(hi - lo);
        size_t top = (brk != (char*)-1 && brk >= lo && brk <= hi) ? (size_t)(hi - brk) : 0;
        free_bytes = (size_t)mi.fordblks + top;
        if (free_bytes > size) free_bytes = size;
        // newlib's usmblks is the most it ever took with sbrk.
        peak = (size_t)mi.usmblks > (size_t)mi.arena ? (size_t)mi.usmblks : (size_t)mi.arena;
        if (peak > size) peak = size;
        return true;
    }

    // The system's free memory: what its resource limit has left (what this
    // process could still take) and what the System pool has left, whichever
    // is less.
    bool system_memory(uint64_t& free) override {
        u64 total = 0, used = 0;
        if (R_FAILED(svcGetInfo(&total, InfoType_TotalMemorySize, CUR_PROCESS_HANDLE, 0)) ||
            R_FAILED(svcGetInfo(&used, InfoType_UsedMemorySize, CUR_PROCESS_HANDLE, 0)))
            return false;
        free = total > used ? total - used : 0;
        u64 pt = 0, pu = 0;
        if (R_SUCCEEDED(svcGetSystemInfo(&pt, 0, INVALID_HANDLE, 2)) && R_SUCCEEDED(svcGetSystemInfo(&pu, 1, INVALID_HANDLE, 2)) && pt >= pu &&
            pt - pu < free)
            free = pt - pu;
        return true;
    }

    void processes(std::vector<Proc>& out) override {
        out.clear();
        std::lock_guard<std::mutex> g(pm_mu_);
        if (!pm_) {
            Result rc = pmdmntInitialize();
            if (R_SUCCEEDED(rc)) rc = pminfoInitialize();
            if (R_FAILED(rc)) return;
            pm_ = true;
        }
        u64 pids[128];
        s32 n = 0;
        if (R_FAILED(svcGetProcessList(&n, pids, 128))) return;
        for (s32 i = 0; i < n && i < 128; i++) {
            Proc p;
            p.pid = pids[i];
            // Atmosphere's pm gives the process itself, so its memory can be
            // asked without stopping it (as a debugger would).
            struct { NcmProgramLocation loc; u64 keys, flags; } info = {};
            Handle h = INVALID_HANDLE;
            Result rc = serviceDispatchInOut(pmdmntGetServiceSession(), 65000, p.pid, info,
                .out_handle_attrs = { SfOutHandleAttr_HipcCopy },
                .out_handles = &h,
            );
            u64 v = 0;
            if (R_SUCCEEDED(rc)) {
                p.program_id = info.loc.program_id;
                if (R_SUCCEEDED(svcGetInfo(&v, InfoType_UsedMemorySize, h, 0))) p.memory = v;
                svcCloseHandle(h);
            } else if (R_SUCCEEDED(pminfoGetProgramId(&v, p.pid))) {
                p.program_id = v;
            }
            if (p.program_id) out.push_back(p);
        }
    }

    void memory_pools(std::vector<Pool>& out) override {
        out.clear();
        static const char* const kNames[] = {"games", "applets", "system", "system (unsafe)"};
        for (u64 i = 0; i < 4; i++) {
            u64 total = 0, used = 0;
            if (R_SUCCEEDED(svcGetSystemInfo(&total, SystemInfoType_TotalPhysicalMemorySize, INVALID_HANDLE, i)) &&
                R_SUCCEEDED(svcGetSystemInfo(&used, SystemInfoType_UsedPhysicalMemorySize, INVALID_HANDLE, i)))
                out.push_back({kNames[i], total, used});
        }
    }

    bool system_limits(Limits& left) override {
        // Asked without a process: the kernel refuses this one with a handle.
        u64 h = 0;
        if (R_FAILED(svcGetInfo(&h, InfoType_ResourceLimit, INVALID_HANDLE, 0)) || !h) return false;
        Handle rl = (Handle)h;
        auto one = [&](LimitableResource r) -> int64_t {
            s64 lim = 0, cur = 0;
            if (R_FAILED(svcGetResourceLimitLimitValue(&lim, rl, r)) || R_FAILED(svcGetResourceLimitCurrentValue(&cur, rl, r))) return -1;
            return lim > cur ? lim - cur : 0;
        };
        left.threads = one(LimitableResource_Threads);
        left.events = one(LimitableResource_Events);
        left.sessions = one(LimitableResource_Sessions);
        svcCloseHandle(rl);
        return true;
    }

    bool pad_set(const PadState& s, std::string& err) override {
        std::lock_guard<std::mutex> g(hid_mu_);
        if (!hdls_ready(err)) return false;
        if (!attached_) {
            HiddbgHdlsDeviceInfo info = {};
            info.deviceType = HidDeviceType_FullKey3;
            info.npadInterfaceType = HidNpadInterfaceType_Bluetooth;
            info.singleColorBody = RGBA8_MAXALPHA(0x23, 0x23, 0x23);
            info.singleColorButtons = RGBA8_MAXALPHA(0xE6, 0xE6, 0xE6);
            info.colorLeftGrip = RGBA8_MAXALPHA(0x3B, 0x6E, 0xA5);
            info.colorRightGrip = RGBA8_MAXALPHA(0x3B, 0x6E, 0xA5);
            Result rc = hiddbgAttachHdlsVirtualDevice(&handle_, &info);
            if (R_FAILED(rc)) { err = rc_text("attaching the virtual controller", rc); return false; }
            attached_ = true;
        }
        HiddbgHdlsState st = {};
        st.battery_level = 4;
        st.flags = BIT(0);
        st.buttons = s.buttons;
        st.analog_stick_l.x = s.lx;
        st.analog_stick_l.y = s.ly;
        st.analog_stick_r.x = s.rx;
        st.analog_stick_r.y = s.ry;
        Result rc = hiddbgSetHdlsState(handle_, &st);
        if (R_FAILED(rc)) { err = rc_text("setting the controller", rc); return false; }
        return true;
    }

    void pad_detach() override {
        std::lock_guard<std::mutex> g(hid_mu_);
        if (attached_) hiddbgDetachHdlsVirtualDevice(handle_);
        attached_ = false;
        // Virtual controllers go off altogether, as sys-botbase does: the
        // next press attaches the same memory again.
        if (hdls_) hiddbgReleaseHdlsWorkBuffer(session_);
        hdls_ = false;
    }

    bool pad_attached() override { std::lock_guard<std::mutex> g(hid_mu_); return attached_; }

    bool hid_init(std::string& err) {
        if (hid_) return true;
        Result rc = hidInitialize();
        if (R_FAILED(rc)) { err = rc_text("hid", rc); return false; }
        padConfigureInput(8, HidNpadStyleSet_NpadStandard);
        padInitialize(&player_, HidNpadIdType_No1, HidNpadIdType_Handheld);
        hidInitializeTouchScreen();
        hid_ = true;
        return true;
    }

    bool touch_read(std::vector<TouchPoint>& out, std::string& err) override {
        std::lock_guard<std::mutex> g(hid_mu_);
        if (!hid_init(err)) return false;
        out.clear();
        HidTouchScreenState st = {};
        if (hidGetTouchScreenStates(&st, 1))
            for (s32 i = 0; i < st.count && i < 4; i++) out.push_back({(int32_t)st.touches[i].x, (int32_t)st.touches[i].y});
        return true;
    }

    bool pad_read(PadState& out, std::string& err) override {
        std::lock_guard<std::mutex> g(hid_mu_);
        if (!hid_init(err)) return false;
        padUpdate(&player_);
        out = PadState();
        out.buttons = padGetButtons(&player_) & 0xFFFF;
        HidAnalogStickState l = padGetStickPos(&player_, 0), r = padGetStickPos(&player_, 1);
        out.lx = l.x; out.ly = l.y; out.rx = r.x; out.ry = r.y;
        return true;
    }

    bool touch_set(const std::vector<TouchPoint>& pts, std::string& err) override {
        std::lock_guard<std::mutex> g(hid_mu_);
        if (!hiddbg_init(err)) return false;
        if (pts.empty()) {
            // As sys-botbase lets go: no fingers for a frame, so games and
            // the HOME menu see the finger lift, then the real panel again.
            hiddbgSetTouchScreenAutoPilotState(nullptr, 0);
            svcSleepThread(17000000ll);
            hiddbgUnsetTouchScreenAutoPilotState();
            return true;
        }
        HidTouchState st[4] = {};
        int n = pts.size() > 4 ? 4 : (int)pts.size();
        for (int i = 0; i < n; i++) {
            st[i].finger_id = i;
            st[i].x = pts[i].x;
            st[i].y = pts[i].y;
            st[i].diameter_x = 15;
            st[i].diameter_y = 15;
        }
        Result rc = hiddbgSetTouchScreenAutoPilotState(st, n);
        if (R_FAILED(rc)) { err = rc_text("touching the screen", rc); return false; }
        return true;
    }

    bool keys_set(uint64_t mods, const std::vector<uint8_t>& keys, std::string& err) override {
        std::lock_guard<std::mutex> g(hid_mu_);
        if (!hiddbg_init(err)) return false;
        if (!mods && keys.empty()) { hiddbgUnsetKeyboardAutoPilotState(); return true; }
        HiddbgKeyboardAutoPilotState st = {};
        st.modifiers = mods;
        for (uint8_t k : keys) st.keys[k / 64] |= 1ull << (k % 64);
        Result rc = hiddbgSetKeyboardAutoPilotState(&st);
        if (R_FAILED(rc)) { err = rc_text("typing", rc); return false; }
        return true;
    }

    // As the main thread's (OpenCodeNX.json); 0x3B is libnx's for threads.
    void prompt_thread(bool on) override { svcSetThreadPriority(CUR_THREAD_HANDLE, on ? 0x2C : 0x3B); }
    void sleep_ms(int ms) override { svcSleepThread((s64)ms * 1000000ll); }
    uint64_t now_ms() override { return armTicksToNs(armGetSystemTick()) / 1000000ull; }

    bool process(ProcInfo& p, std::string& err) override {
        std::lock_guard<std::mutex> g(cht_mu_);
        if (!cht_open()) { err = "Atmosphere's cheat service (dmnt:cht) isn't there"; return false; }
        bool has = false;
        dmntchtHasCheatProcess(&has);
        if (!has && R_FAILED(dmntchtForceOpenCheatProcess())) { err = "no game is running"; return false; }
        DmntCheatProcessMetadata md;
        Result rc = dmntchtGetCheatProcessMetadata(&md);
        if (R_FAILED(rc)) { err = "no game is running"; return false; }
        p = ProcInfo();
        p.pid = md.process_id;
        p.program_id = md.program_id;
        memcpy(p.build_id, md.main_nso_build_id, 32);
        p.main_base = md.main_nso_extents.base; p.main_size = md.main_nso_extents.size;
        p.heap_base = md.heap_extents.base; p.heap_size = md.heap_extents.size;
        p.alias_base = md.alias_extents.base; p.alias_size = md.alias_extents.size;
        p.aslr_base = md.address_space_extents.base; p.aslr_size = md.address_space_extents.size;
        return true;
    }

    bool regions(std::vector<MemRegion>& out, std::string& err) override {
        std::lock_guard<std::mutex> g(cht_mu_);
        out.clear();
        u64 count = 0;
        Result rc = dmntchtGetCheatProcessMappingCount(&count);
        if (R_FAILED(rc)) { err = rc_text("listing memory", rc); return false; }
        MemoryInfo mi[32];
        for (u64 off = 0; off < count;) {
            u64 got = 0;
            rc = dmntchtGetCheatProcessMappings(mi, 32, off, &got);
            if (R_FAILED(rc) || got == 0) break;
            for (u64 i = 0; i < got; i++)
                if (mi[i].type != MemType_Unmapped && mi[i].perm)
                    out.push_back({mi[i].addr, mi[i].size, mi[i].type, mi[i].perm & 7});
            off += got;
        }
        return true;
    }

    bool read(uint64_t addr, void* buf, size_t n, std::string& err) override {
        std::lock_guard<std::mutex> g(cht_mu_);
        Result rc = dmntchtReadCheatProcessMemory(addr, buf, n);
        if (R_FAILED(rc)) {
            char b[64];
            snprintf(b, sizeof b, "reading 0x%llx", (unsigned long long)addr);
            err = rc_text(b, rc);
            return false;
        }
        return true;
    }

    bool write(uint64_t addr, const void* buf, size_t n, std::string& err) override {
        std::lock_guard<std::mutex> g(cht_mu_);
        Result rc = dmntchtWriteCheatProcessMemory(addr, buf, n);
        if (R_FAILED(rc)) {
            char b[64];
            snprintf(b, sizeof b, "writing 0x%llx", (unsigned long long)addr);
            err = rc_text(b, rc);
            return false;
        }
        return true;
    }

    bool pause(bool on, std::string& err) override {
        std::lock_guard<std::mutex> g(cht_mu_);
        Result rc = on ? dmntchtPauseCheatProcess() : dmntchtResumeCheatProcess();
        if (R_FAILED(rc)) { err = rc_text(on ? "pausing the game" : "resuming the game", rc); return false; }
        return true;
    }

    bool freeze(uint64_t addr, int width, uint64_t& value, std::string& err) override {
        if (width != 1 && width != 2 && width != 4 && width != 8) { err = "width is 1, 2, 4 or 8"; return false; }
        std::lock_guard<std::mutex> g(cht_mu_);
        Result rc = dmntchtEnableFrozenAddress(addr, (u64)width, &value);
        if (R_FAILED(rc)) { err = rc_text("freezing", rc); return false; }
        return true;
    }

    bool unfreeze(uint64_t addr, std::string& err) override {
        std::lock_guard<std::mutex> g(cht_mu_);
        Result rc = dmntchtDisableFrozenAddress(addr);
        if (R_FAILED(rc)) { err = rc_text("unfreezing", rc); return false; }
        return true;
    }

    bool frozen(std::vector<Frozen>& out, std::string& err) override {
        std::lock_guard<std::mutex> g(cht_mu_);
        out.clear();
        u64 count = 0;
        Result rc = dmntchtGetFrozenAddressCount(&count);
        if (R_FAILED(rc)) { err = rc_text("listing frozen addresses", rc); return false; }
        DmntFrozenAddressEntry e[32];
        for (u64 off = 0; off < count;) {
            u64 got = 0;
            if (R_FAILED(dmntchtGetFrozenAddresses(e, 32, off, &got)) || !got) break;
            for (u64 i = 0; i < got; i++) out.push_back({e[i].address, e[i].value.value, e[i].value.width});
            off += got;
        }
        return true;
    }

    bool cheats(std::vector<Cheat>& out, std::string& err) override {
        std::lock_guard<std::mutex> g(cht_mu_);
        out.clear();
        u64 count = 0;
        Result rc = dmntchtGetCheatCount(&count);
        if (R_FAILED(rc)) { err = rc_text("listing cheats", rc); return false; }
        auto* e = (DmntCheatEntry*)malloc(sizeof(DmntCheatEntry) * 8);
        if (!e) { err = "out of memory"; return false; }
        for (u64 off = 0; off < count;) {
            u64 got = 0;
            if (R_FAILED(dmntchtGetCheats(e, 8, off, &got)) || !got) break;
            for (u64 i = 0; i < got; i++) {
                Cheat c;
                c.id = e[i].cheat_id;
                c.enabled = e[i].enabled;
                c.name.assign(e[i].definition.readable_name, strnlen(e[i].definition.readable_name, 0x40));
                u32 n = e[i].definition.num_opcodes > 0x100 ? 0x100 : e[i].definition.num_opcodes;
                c.opcodes.assign(e[i].definition.opcodes, e[i].definition.opcodes + n);
                out.push_back(c);
            }
            off += got;
        }
        free(e);
        return true;
    }

    bool cheat_add(const Cheat& c, bool master, uint32_t& id, std::string& err) override {
        std::lock_guard<std::mutex> g(cht_mu_);
        auto* d = (DmntCheatDefinition*)calloc(1, sizeof(DmntCheatDefinition));
        if (!d) { err = "out of memory"; return false; }
        strncpy(d->readable_name, c.name.c_str(), 0x3F);
        d->num_opcodes = (u32)(c.opcodes.size() > 0x100 ? 0x100 : c.opcodes.size());
        memcpy(d->opcodes, c.opcodes.data(), d->num_opcodes * 4);
        Result rc = master ? dmntchtSetMasterCheat(d) : dmntchtAddCheat(d, true, &id);
        free(d);
        if (master) id = 0;
        if (R_FAILED(rc)) { err = rc_text("adding the cheat", rc); return false; }
        return true;
    }

    bool cheat_toggle(uint32_t id, std::string& err) override {
        std::lock_guard<std::mutex> g(cht_mu_);
        Result rc = dmntchtToggleCheat(id);
        if (R_FAILED(rc)) { err = rc_text("toggling the cheat", rc); return false; }
        return true;
    }

    bool cheat_remove(uint32_t id, std::string& err) override {
        std::lock_guard<std::mutex> g(cht_mu_);
        Result rc = dmntchtRemoveCheat(id);
        if (R_FAILED(rc)) { err = rc_text("removing the cheat", rc); return false; }
        return true;
    }

    bool apps(std::vector<AppInfo>& out, std::string& err) override {
        std::lock_guard<std::mutex> g(ns_mu_);
        if (!ns_) {
            Result rc = nsInitialize();
            if (R_FAILED(rc)) { err = rc_text("ns", rc); return false; }
            ns_ = true;
        }
        out.clear();
        NsApplicationRecord recs[32];
        s32 off = 0, got = 0;
        NsApplicationControlData* cd = nullptr;
        while (R_SUCCEEDED(nsListApplicationRecord(recs, 32, off, &got)) && got > 0) {
            for (s32 i = 0; i < got; i++) {
                u64 id = recs[i].application_id;
                auto it = names_.find(id);
                if (it == names_.end()) {
                    AppInfo a;
                    a.id = id;
                    if (!cd) cd = (NsApplicationControlData*)malloc(sizeof(NsApplicationControlData));
                    u64 size = 0;
                    if (cd && R_SUCCEEDED(nsGetApplicationControlData(NsApplicationControlSource_Storage, id, cd, sizeof(*cd), &size))) {
                        for (int l = 0; l < 16; l++) {
                            const NacpLanguageEntry& e = cd->nacp.lang[l];
                            if (e.name[0]) {
                                a.name.assign(e.name, strnlen(e.name, sizeof e.name));
                                a.publisher.assign(e.author, strnlen(e.author, sizeof e.author));
                                break;
                            }
                        }
                        a.version.assign(cd->nacp.display_version, strnlen(cd->nacp.display_version, sizeof cd->nacp.display_version));
                    }
                    it = names_.emplace(id, a).first;
                }
                out.push_back(it->second);
            }
            off += got;
        }
        free(cd);
        return true;
    }

    bool running(uint64_t& prog, uint64_t& pid, std::string& err) override {
        std::lock_guard<std::mutex> g(pm_mu_);
        if (!pm_) {
            Result rc = pmdmntInitialize();
            if (R_SUCCEEDED(rc)) rc = pminfoInitialize();
            if (R_FAILED(rc)) { err = rc_text("pm", rc); return false; }
            pm_ = true;
        }
        prog = pid = 0;
        u64 p = 0;
        if (R_FAILED(pmdmntGetApplicationProcessId(&p))) return true;
        u64 t = 0;
        if (R_FAILED(pminfoGetProgramId(&t, p))) return true;
        pid = p;
        prog = t;
        return true;
    }

    bool app_kill(std::string& err) override {
        uint64_t prog = 0, pid = 0;
        if (!running(prog, pid, err)) return false;
        if (!prog) { err = "no game or app is running"; return false; }
        std::lock_guard<std::mutex> g(pm_mu_);
        if (!pmshell_) {
            Result rc = pmshellInitialize();
            if (R_FAILED(rc)) { err = rc_text("pm:shell", rc); return false; }
            pmshell_ = true;
        }
        Result rc = pmshellTerminateProgram(prog);
        if (R_FAILED(rc)) { err = rc_text("closing the app", rc); return false; }
        return true;
    }

    // The console's own play history (what the user page's play times come
    // from) notes each time a game comes to the screen or leaves it.
    int app_front(uint64_t program_id) override {
        if (R_FAILED(pdmqryInitialize())) return -1;
        s32 total = 0, first = 0, last = 0, n = 0;
        PdmAppletEvent ev[16];
        int front = -1;
        if (R_SUCCEEDED(pdmqryGetAvailablePlayEventRange(&total, &first, &last))) {
            // The newest events are at the end; those of other kinds
            // (accounts, sleep) are skipped, so a few more are looked at.
            for (s32 from = std::max(first, last - 15), back = 0; back < 4 && front < 0; back++, from = std::max(first, from - 16)) {
                if (R_FAILED(pdmqryQueryAppletEvent(from, false, ev, 16, &n))) break;
                for (s32 i = 0; i < n && i < 16; i++) {
                    if (ev[i].program_id != program_id) continue;
                    if (ev[i].event_type == PdmAppletEventType_InFocus) front = 1;
                    else if (ev[i].event_type == PdmAppletEventType_OutOfFocus || ev[i].event_type == PdmAppletEventType_OutOfFocus4) front = 0;
                }
                if (from == first) break;
            }
        }
        pdmqryExit();
        return front;
    }

    bool app_remove(uint64_t id, std::string& err) override {
        uint64_t prog = 0, pid = 0;
        if (running(prog, pid, err) && prog == id) { err = "close the app first"; return false; }
        std::lock_guard<std::mutex> g(ns_mu_);
        if (!ns_) {
            Result rc = nsInitialize();
            if (R_FAILED(rc)) { err = rc_text("ns", rc); return false; }
            ns_ = true;
        }
        Result rc = nsDeleteApplicationCompletely(id);
        if (R_FAILED(rc)) { err = rc_text("removing the app", rc); return false; }
        names_.erase(id);
        return true;
    }

    bool users(std::vector<UserInfo>& out, int& last, std::string& err) override {
        std::lock_guard<std::mutex> g(acc_mu_);
        if (!acc_) {
            Result rc = accountInitialize(AccountServiceType_System);
            if (R_FAILED(rc)) { err = rc_text("account", rc); return false; }
            acc_ = true;
        }
        out.clear();
        last = -1;
        AccountUid uids[ACC_USER_LIST_SIZE] = {};
        s32 total = 0;
        Result rc = accountListAllUsers(uids, ACC_USER_LIST_SIZE, &total);
        if (R_FAILED(rc)) { err = rc_text("listing the users", rc); return false; }
        AccountUid lastu = {};
        bool has_last = R_SUCCEEDED(accountGetLastOpenedUser(&lastu)) && accountUidIsValid(&lastu);
        for (s32 i = 0; i < total && i < ACC_USER_LIST_SIZE; i++) {
            UserInfo u;
            char hex[40];
            snprintf(hex, sizeof hex, "%016lx%016lx", (unsigned long)uids[i].uid[1], (unsigned long)uids[i].uid[0]);
            u.uid = hex;
            AccountProfile prof;
            if (R_SUCCEEDED(accountGetProfile(&prof, uids[i]))) {
                AccountProfileBase base = {};
                if (R_SUCCEEDED(accountProfileGet(&prof, nullptr, &base)))
                    u.name.assign(base.nickname, strnlen(base.nickname, sizeof base.nickname));
                accountProfileClose(&prof);
            }
            if (has_last && uids[i].uid[0] == lastu.uid[0] && uids[i].uid[1] == lastu.uid[1]) last = (int)out.size();
            out.push_back(u);
        }
        return true;
    }

    bool program_running(uint64_t program_id) override {
        std::lock_guard<std::mutex> g(pm_mu_);
        if (!pm_) {
            Result rc = pmdmntInitialize();
            if (R_SUCCEEDED(rc)) rc = pminfoInitialize();
            if (R_FAILED(rc)) return false;
            pm_ = true;
        }
        u64 pid = 0;
        return R_SUCCEEDED(pmdmntGetProcessId(&pid, program_id)) && pid;
    }

    // The game's video: grc:d's stream, begun at most once per boot (a
    // second Begin, from any process, makes grc stop the console). The
    // process id grc had when it was begun is kept in begun_path: after a
    // reboot grc has another one.
    bool video_open(const std::string& begun_path, std::string& err) override {
        if (!hosversionAtLeast(6, 0, 0)) { err = "the game's video needs firmware 6.0.0 or later"; return false; }
        if (program_running(0x00FF0000A53BB665ull)) { err = "SysDVR is using the game's video"; return false; }
        // Switch Frame Tap takes the game's sound from grc:d: a second user
        // crashes it (ctl_live.cpp takes Frame Tap's own stream instead).
        if (program_running(kFrameTapProgram)) { err = "Switch Frame Tap is using the console's recorder"; return false; }
        std::lock_guard<std::mutex> g(grc_mu_);
        if (grc_) return true;
        u64 grc_pid = 0;
        {
            std::lock_guard<std::mutex> g2(pm_mu_);
            if (!pm_ || R_FAILED(pmdmntGetProcessId(&grc_pid, 0x0100000000000035ull)) || !grc_pid) {
                err = "the system's recording service (grc) isn't running";
                return false;
            }
        }
        Result rc = grcdInitialize();
        if (R_FAILED(rc)) { err = rc_text("grc:d", rc); return false; }
        char mark[32] = {0};
        if (FILE* f = fopen(begun_path.c_str(), "rb")) {
            fread(mark, 1, sizeof mark - 1, f);
            fclose(f);
        }
        std::string pid = std::to_string(grc_pid);
        if (pid != mark) {
            // Written first: should anything stop between here and Begin,
            // the next try doesn't Begin a second time.
            if (FILE* f = fopen(begun_path.c_str(), "wb")) {
                fwrite(pid.data(), 1, pid.size(), f);
                fclose(f);
            }
            rc = grcdBegin();
            if (R_FAILED(rc)) {
                grcdExit();
                err = rc_text("starting the game's video", rc);
                return false;
            }
        }
        grc_ = true;
        return true;
    }

    bool video_read(char* buf, size_t cap, size_t& size, uint64_t& ts, std::string& err) override {
        u32 frames = 0, data = 0;
        u64 start = 0;
        Result rc = grcdTransfer(GrcStream_Video, buf, cap, &frames, &data, &start);
        if (R_FAILED(rc)) { err = rc_text("the game's video", rc); return false; }
        size = data > cap ? cap : data;
        ts = start;
        return true;
    }

    bool program_start(uint64_t program_id, std::string& err) override {
        if (program_running(program_id)) return true;
        Result rc = pmshellInitialize();
        if (R_FAILED(rc)) {
            err = "pm:shell is unavailable (" + result_code(rc) + ")";
            return false;
        }
        NcmProgramLocation loc = {program_id, NcmStorageId_None, {}};
        u64 pid = 0;
        rc = pmshellLaunchProgram(0, &loc, &pid);
        pmshellExit();
        if (R_FAILED(rc)) {
            // The kernel's "out of resource", "out of memory" and "limit
            // reached": the system's memory, shared by every system module.
            bool memory = R_MODULE(rc) == 1 && (R_DESCRIPTION(rc) == 103 || R_DESCRIPTION(rc) == 104 || R_DESCRIPTION(rc) == 132);
            err = memory ? "not enough system memory to start it (" + result_code(rc) + "): other system modules use it"
                         : "the console couldn't start it (" + result_code(rc) + ")";
            return false;
        }
        return true;
    }

    bool program_stop(uint64_t program_id) override {
        if (R_FAILED(pmshellInitialize())) return false;
        bool ok = R_SUCCEEDED(pmshellTerminateProgram(program_id));
        pmshellExit();
        return ok;
    }

    bool process_alive(uint64_t pid) override {
        u64 pids[128];
        s32 n = 0;
        if (R_FAILED(svcGetProcessList(&n, pids, 128))) return true;
        for (s32 i = 0; i < n && i < 128; i++)
            if (pids[i] == pid) return true;
        return false;
    }

    bool process_stop(uint64_t pid, std::string& err) override {
        Result rc = pmshellInitialize();
        if (R_FAILED(rc)) { err = rc_text("pm:shell", rc); return false; }
        rc = pmshellTerminateProcess(pid);
        pmshellExit();
        if (R_FAILED(rc)) { err = rc_text("closing it", rc); return false; }
        return true;
    }

    // The dot on the screen (Server::dot_step): a 24x24 layer of its own at
    // the top right, over everything, made as the overlay makes its panel
    // (a managed layer: the sysmodule isn't an applet). It's only on the
    // TV's and the handheld screen's layer stacks, so it isn't in
    // screenshots, the console's videos or the game video. Off clears it;
    // dot_close lets go of the layer and its memory (about 290 KB of the
    // heap) once it has been off for a minute.
    bool dot(Dot d, std::string& err) override {
        std::lock_guard<std::mutex> g(dot_mu_);
        if (!dot_open_) {
            if (d == Dot::off) return true;
            size_t hs = 0, hf = 0, hp = 0;
            if (heap(hs, hf, hp) && hf < kDotHeapNeeds) {
                err = "the sysmodule is short of memory for it right now (" + std::to_string(hf / 1024) + " KB free, " +
                      std::to_string(kDotHeapNeeds / 1024) + " KB needed)";
                return false;
            }
            if (!dot_open(err)) {
                dot_shut();
                return false;
            }
        }
        std::vector<uint16_t> px;
        dot_picture(d, kDotPx, px);
        for (int i = 0; i < 2; i++) {   // both buffers: either may be the one on the screen
            u32 stride = 0;
            char* buf = (char*)framebufferBegin(&dot_fb_, &stride);
            if (!buf) {
                err = "drawing the dot";
                return false;
            }
            for (int y = 0; y < kDotPx; y++) memcpy(buf + (size_t)y * stride, &px[(size_t)y * kDotPx], kDotPx * sizeof(uint16_t));
            framebufferEnd(&dot_fb_);
        }
        return true;
    }

    void dot_close() override {
        std::lock_guard<std::mutex> g(dot_mu_);
        dot_shut();
    }

    std::string dot_info() override {
        std::lock_guard<std::mutex> g(dot_mu_);
        return dot_info_;
    }

    static std::string result_code(Result rc) {
        char b[24];
        snprintf(b, sizeof b, "%04u-%04u", 2000 + R_MODULE(rc), R_DESCRIPTION(rc));
        return b;
    }

private:
    bool dot_open(std::string& err) {
        Result rc = viInitialize(ViServiceType_Manager);
        if (R_FAILED(rc)) { err = rc_text("the display service (vi:m)", rc); return false; }
        dot_vi_ = true;
        rc = viOpenDefaultDisplay(&dot_display_);
        if (R_FAILED(rc)) { err = rc_text("opening the display", rc); return false; }
        dot_display_open_ = true;
        u64 id = 0;
        rc = viCreateManagedLayer(&dot_display_, (ViLayerFlags)0, 0, &id);
        if (R_FAILED(rc)) { err = rc_text("making the dot's layer", rc); return false; }
        dot_layer_id_ = id;
        __nx_vi_layer_id = id;
        rc = viCreateLayer(&dot_display_, &dot_layer_);
        __nx_vi_layer_id = 0;
        if (R_FAILED(rc)) { err = rc_text("opening the dot's layer", rc); return false; }
        dot_layer_open_ = true;
        viSetLayerScalingMode(&dot_layer_, ViScalingMode_FitToLayer);
        s32 z = 0;
        viSetLayerZ(&dot_layer_, R_SUCCEEDED(viGetZOrderCountMax(&dot_display_, &z)) && z > 0 ? z : 255);
        // In the display's own units, 1920x1080 whatever the screen.
        s32 dw = 0, dh = 0;
        Result rd = viGetDisplayLogicalResolution(&dot_display_, &dw, &dh);
        if (R_FAILED(rd) || dw < 640 || dw > 7680) dw = 1920;
        int size = kDotPx * dw / 1920, margin = kDotMargin * dw / 1920;
        dot_info_ = "on (display " + std::to_string(dw) + "x" + std::to_string(dh) + ", z " + std::to_string(z) + ")";
        auto part = [&](const char* what, Result r) {
            if (R_FAILED(r)) dot_info_ += std::string(", ") + rc_text(what, r);
            return R_SUCCEEDED(r);
        };
        bool tv = part("its place on the TV", layer_to_stack(id, ViLayerStack_Default));
        bool lcd = part("its place on the console's screen", layer_to_stack(id, ViLayerStack_Lcd));
        if (!tv && !lcd) { err = "no screen takes its layer: " + dot_info_; return false; }
        part("its size", viSetLayerSize(&dot_layer_, size, size));
        part("its position", viSetLayerPosition(&dot_layer_, (float)(dw - size - margin), (float)margin));
        rc = nwindowCreateFromLayer(&dot_win_, &dot_layer_);
        if (R_FAILED(rc)) { err = rc_text("the dot's window", rc); return false; }
        dot_win_open_ = true;
        rc = framebufferCreate(&dot_fb_, &dot_win_, kDotPx, kDotPx, PIXEL_FORMAT_RGBA_4444, 2);
        if (R_FAILED(rc)) { err = rc_text("the dot's buffers", rc); return false; }
        dot_fb_open_ = true;
        rc = framebufferMakeLinear(&dot_fb_);
        if (R_FAILED(rc)) { err = rc_text("the dot's buffers", rc); return false; }
        dot_open_ = true;
        return true;
    }
    // Lets go of whatever dot_open got, in the reverse order.
    void dot_shut() {
        if (dot_fb_open_) framebufferClose(&dot_fb_);
        if (dot_win_open_) nwindowClose(&dot_win_);
        if (dot_layer_open_) viDestroyManagedLayer(&dot_layer_);
        else if (dot_layer_id_) destroy_managed_layer(dot_layer_id_);
        if (dot_display_open_) viCloseDisplay(&dot_display_);
        if (dot_vi_) viExit();
        dot_open_ = dot_fb_open_ = dot_win_open_ = dot_layer_open_ = dot_display_open_ = dot_vi_ = false;
        dot_layer_id_ = 0;
    }
    bool cht_open() {
        if (!cht_) cht_ = R_SUCCEEDED(dmntchtInitialize());
        return cht_;
    }
    bool hiddbg_init(std::string& err) {
        if (hiddbg_) return true;
        Result rc = hiddbgInitialize();
        if (R_FAILED(rc)) { err = rc_text("hid:dbg", rc); return false; }
        hiddbg_ = true;
        return true;
    }
    bool hdls_ready(std::string& err) {
        if (hdls_) return true;
        if (!hosversionAtLeast(7, 0, 0)) { err = "the virtual controller needs firmware 7.0.0 or later"; return false; }
        if (!hiddbg_init(err)) return false;
        if (!work_) work_ = aligned_alloc(0x1000, 0x1000);
        if (!work_) { err = "out of memory"; return false; }
        Result rc = hiddbgAttachHdlsWorkBuffer(&session_, work_, 0x1000);
        if (R_FAILED(rc)) { err = rc_text("the virtual controller", rc); return false; }
        hdls_ = true;
        return true;
    }

    std::mutex caps_mu_, hid_mu_, cht_mu_, ns_mu_, pm_mu_, acc_mu_;
    bool caps_ = false, hiddbg_ = false, hdls_ = false, attached_ = false, hid_ = false;
    bool cht_ = false, ns_ = false, pm_ = false, pmshell_ = false, acc_ = false, grc_ = false;
    std::mutex grc_mu_;
    HiddbgHdlsSessionId session_ = {};
    HiddbgHdlsHandle handle_ = {};
    void* work_ = nullptr;
    ::PadState player_ = {};
    std::map<uint64_t, AppInfo> names_;
    // The dot's layer (dot_open).
    std::mutex dot_mu_;
    bool dot_open_ = false, dot_vi_ = false, dot_display_open_ = false, dot_layer_open_ = false, dot_win_open_ = false,
         dot_fb_open_ = false;
    u64 dot_layer_id_ = 0;
    std::string dot_info_;
    ViDisplay dot_display_ = {};
    ViLayer dot_layer_ = {};
    NWindow dot_win_ = {};
    Framebuffer dot_fb_ = {};
};

}  // namespace

Backend* switch_backend() { return new SwitchBackend(); }

}  // namespace ocnxd
