// platform_switch.cpp — the platform layer on the Nintendo Switch (libnx).
#include <arpa/inet.h>
#include <malloc.h>
#include <pthread.h>
#include <switch.h>
#include <unistd.h>

#include <atomic>
#include <condition_variable>
#include <cstring>
#include <algorithm>
#include <map>
#include <memory>
#include <mutex>

#include "core/i18n.hpp"
#include "core/hekate.hpp"
#include "core/util.hpp"
#include "core/vfs.hpp"
#include "platform/platform.hpp"

// libnx's heap (switch_init): where it ends.
extern "C" char* fake_heap_end;

namespace oc::platform {

std::shared_ptr<vfs::Provider> make_places();   // places_switch.cpp

namespace {

std::atomic<bool> g_exit{false};
bool g_nifm = false, g_set = false, g_setsys = false, g_spl = false, g_psm = false, g_ns = false;
std::atomic<int> g_busy{0};

std::string atmosphere_version(bool* emummc = nullptr) {
    if (!g_spl) return "";
    u64 v = 0;
    if (R_FAILED(splGetConfig((SplConfigItem)65000, &v))) return "";   // ExosphereApiVersion
    char b[32];
    snprintf(b, sizeof b, "%u.%u.%u", (unsigned)((v >> 56) & 0xff), (unsigned)((v >> 48) & 0xff), (unsigned)((v >> 40) & 0xff));
    if (emummc) {
        u64 t = 0;
        *emummc = R_SUCCEEDED(splGetConfig((SplConfigItem)65007, &t)) && t != 0;   // ExosphereEmummcType
    }
    return b;
}

std::string firmware_version() {
    if (!g_setsys) return "";
    SetSysFirmwareVersion fw;
    if (R_FAILED(setsysGetFirmwareVersion(&fw))) return "";
    return fw.display_version;
}

const char* model_name() {
    if (!g_spl) return "unknown";
    u64 hw = 0;
    if (R_FAILED(splGetConfig(SplConfigItem_HardwareType, &hw))) return "unknown";
    switch (hw) {
        case 0: return "Switch (Erista)";
        case 1: return "Switch (Copper)";
        case 2: return "Switch Lite";
        case 3: return "Switch (Mariko)";
        case 4: return "Switch (Calcio)";
        case 5: return "Switch OLED";
        default: return "Switch";
    }
}

bool fs_space(FsFileSystem* fs, uint64_t& total, uint64_t& free_b) {
    s64 t = 0, f = 0;
    if (!fs || R_FAILED(fsFsGetTotalSpace(fs, "/", &t)) || R_FAILED(fsFsGetFreeSpace(fs, "/", &f))) return false;
    total = (uint64_t)t;
    free_b = (uint64_t)f;
    return true;
}

}  // namespace

// Cores: the UI keeps the core the app started on; background threads (the
// agent, requests, the server, saving) go to the others the process may use,
// so a long answer streaming in never takes time from drawing. libnx starts
// every new thread on the process's default core otherwise, which is the
// UI's.
static uint64_t g_worker_cores = 0;
static std::atomic<unsigned> g_next_core{0};

void init() {
    {
        uint64_t mask = 0;
        int ui = (int)svcGetCurrentProcessorNumber();
        if (R_SUCCEEDED(svcGetInfo(&mask, InfoType_CoreMask, CUR_PROCESS_HANDLE, 0)) && ui >= 0 && ui < 64)
            g_worker_cores = mask & ~(1ull << ui);
    }
#ifndef OCNX_AGENTD
    // libnx opens 3 sessions to the network service by default, and every
    // socket call that waits (poll, accept, recv) holds one meanwhile: the
    // WebUI's idle connections and a model's stream were enough to keep the
    // app's other calls waiting. More when the console allows them. (The
    // agent, agentd/source/main.cpp, opens its own with small buffers.)
    {
        SocketInitConfig sc = *socketGetDefaultInitConfig();
        sc.num_bsd_sessions = 8;
        if (R_FAILED(socketInitialize(&sc))) socketInitializeDefault();
    }
#endif
    g_nifm = R_SUCCEEDED(nifmInitialize(NifmServiceType_User));
    g_set = R_SUCCEEDED(setInitialize());
    g_setsys = R_SUCCEEDED(setsysInitialize());
    g_spl = R_SUCCEEDED(splInitialize());
    g_psm = R_SUCCEEDED(psmInitialize());
    g_ns = R_SUCCEEDED(nsInitialize());
#ifndef OCNX_AGENTD
    vfs::set_provider(make_places());   // /@nand, /@saves, /@system-saves, /@romfs
#endif
}

void shutdown() {
    vfs::set_provider(nullptr);   // unmounts them
    if (g_ns) nsExit();
    if (g_psm) psmExit();
    if (g_spl) splExit();
    if (g_setsys) setsysExit();
    if (g_set) setExit();
    if (g_nifm) nifmExit();
#ifndef OCNX_AGENTD
    socketExit();
#endif
}

bool is_switch() { return true; }

bool firmware_at_least(int major, int minor, int micro, std::string* version) {
    if (version) *version = firmware_version();
    return hosversionAtLeast((u8)major, (u8)minor, (u8)micro);
}
std::string system_language() {
    std::string out;
    if (R_FAILED(setInitialize())) return out;
    u64 code = 0;
    if (R_SUCCEEDED(setGetSystemLanguage(&code))) out.assign((const char*)&code, strnlen((const char*)&code, 8));
    setExit();
    return out;
}

std::string storage_kind() {
    bool emummc = false;
    if (atmosphere_version(&emummc).empty()) return "sysMMC";
    return emummc ? "emuMMC" : "sysMMC";
}
std::string name() { return "Nintendo Switch"; }

Json system_info() {
    Json j = Json::object();
    j["console"] = model_name();
    j["firmware"] = firmware_version();
    bool emummc = false;
    std::string ams = atmosphere_version(&emummc);
    j["atmosphere"] = ams.empty() ? "not detected" : ams;
    j["emummc"] = emummc ? "emuMMC (emuNAND)" : "sysMMC";
    AppletType at = appletGetAppletType();
    bool full = at == AppletType_Application || at == AppletType_SystemApplication;
    j["mode"] = full ? "title override (full memory)" : "applet mode (limited memory; launch via a game with R held for more)";
    u64 total = 0, used = 0;
    svcGetInfo(&total, InfoType_TotalMemorySize, CUR_PROCESS_HANDLE, 0);
    svcGetInfo(&used, InfoType_UsedMemorySize, CUR_PROCESS_HANDLE, 0);
    j["memory"] = human_bytes(used) + " used of " + human_bytes(total);
    uint64_t t = 0, f = 0;
    if (fs_space(fsdevGetDeviceFileSystem("sdmc"), t, f)) {
        j["sd_total"] = human_bytes(t);
        j["sd_free"] = human_bytes(f);
    }
    FsFileSystem nand;
    if (R_SUCCEEDED(fsOpenBisFileSystem(&nand, FsBisPartitionId_User, ""))) {
        if (fs_space(&nand, t, f)) j["nand_user_free"] = human_bytes(f) + " of " + human_bytes(t);
        fsFsClose(&nand);
    }
    bool charging = false;
    int bat = battery_percent(&charging);
    if (bat >= 0) j["battery"] = std::to_string(bat) + "%" + (charging ? " (charging)" : "");
    j["ip"] = local_ip();
    if (g_nifm) {
        NifmInternetConnectionType type;
        u32 strength = 0;
        NifmInternetConnectionStatus status;
        if (R_SUCCEEDED(nifmGetInternetConnectionStatus(&type, &strength, &status)))
            j["network"] = std::string(type == NifmInternetConnectionType_WiFi ? "WiFi" : "Ethernet") + ", signal " + std::to_string(strength) + "/3" +
                           (status == NifmInternetConnectionStatus_Connected ? ", connected" : ", not connected");
        else j["network"] = "offline";
    }
    if (g_set) {
        u64 code = 0;
        if (R_SUCCEEDED(setGetSystemLanguage(&code))) j["language"] = std::string((const char*)&code, strnlen((const char*)&code, 8));
        SetRegion region;
        if (R_SUCCEEDED(setGetRegionCode(&region))) {
            static const char* kRegions[] = {"Japan", "USA", "Europe", "Australia", "HongKongTaiwanKorea", "China"};
            j["region"] = (unsigned)region < 6 ? kRegions[region] : "unknown";
        }
    }
    return j;
}

std::string short_env_summary() {
    Json s = system_info();
    std::string out;
    out += "Console: " + s["console"].str() + ", firmware " + s["firmware"].str() + ", Atmosphère " + s["atmosphere"].str() + " (" + s["emummc"].str() + ")\n";
    if (s.has("sd_free")) out += "SD card: " + s["sd_free"].str() + " free of " + s["sd_total"].str() + "\n";
    out += "Mode: " + s["mode"].str() + "\n";
    return out;
}

bool list_titles(std::vector<Title>& out, std::string* err) {
    out.clear();
    if (!g_ns) { if (err) *err = "ns service unavailable"; return false; }
    std::vector<NsApplicationRecord> records(64);
    int offset = 0;
    auto control = std::make_unique<NsApplicationControlData>();
    for (;;) {
        s32 count = 0;
        Result rc = nsListApplicationRecord(records.data(), (s32)records.size(), offset, &count);
        if (R_FAILED(rc)) { if (err) *err = "nsListApplicationRecord failed"; return !out.empty(); }
        if (count <= 0) break;
        for (s32 i = 0; i < count; i++) {
            Title t;
            t.id = records[(size_t)i].application_id;
            u64 size = 0;
            if (R_SUCCEEDED(nsGetApplicationControlData(NsApplicationControlSource_Storage, t.id, control.get(), sizeof(NsApplicationControlData), &size))) {
                NacpLanguageEntry* lang = nullptr;
                if (R_SUCCEEDED(nacpGetLanguageEntry(&control->nacp, &lang)) && lang) {
                    t.name = lang->name;
                    t.publisher = lang->author;
                }
                t.version = control->nacp.display_version;
            }
            NsApplicationOccupiedSize occ;
            if (R_SUCCEEDED(nsCalculateApplicationOccupiedSize(t.id, &occ))) {
                // Opaque in libnx: 4 entries of {u8 storage_id; u8 pad[7]; u64 app, patch, aoc}.
                struct Entry { u8 storage_id; u8 pad[7]; u64 app, patch, aoc; };
                static_assert(sizeof(Entry) * 4 == sizeof(occ), "occupied size layout");
                Entry e[4];
                memcpy(e, &occ, sizeof e);
                for (const auto& x : e) t.size += x.app + x.patch + x.aoc;
            }
            if (t.name.empty()) t.name = "Unknown title";
            out.push_back(t);
        }
        offset += count;
        if (count < (s32)records.size()) break;
    }
    return true;
}

static std::string g_next_nro;
std::string next_nro() { return g_next_nro; }

bool launch_nro(const std::string& vpath, const std::string& args, std::string* err) {
    if (!envHasNextLoad()) { if (err) *err = "this loader cannot chainload (start OpenCodeNX from the Homebrew Menu)"; return false; }
    if (!vfs::is_file(vpath)) { if (err) *err = "no such file: " + vpath; return false; }
    std::string real = vfs::real(vpath);
    std::string argv = real + (args.empty() ? "" : " " + args);
    if (R_FAILED(envSetNextLoad(real.c_str(), argv.c_str()))) { if (err) *err = "envSetNextLoad failed"; return false; }
    g_next_nro = vpath;
    request_exit();
    return true;
}

namespace {
constexpr uint64_t kFirstTitle = 0x0100000000010000ull;   // under it: the system's own programs
bool installed_title(uint64_t id) {
    if (id < kFirstTitle) return false;
    if (!g_ns) return true;   // can't look: the console decides
    std::vector<NsApplicationRecord> records(64);
    for (int offset = 0;;) {
        s32 count = 0;
        if (R_FAILED(nsListApplicationRecord(records.data(), (s32)records.size(), offset, &count))) return offset == 0;
        for (s32 i = 0; i < count; i++)
            if (records[(size_t)i].application_id == id) return true;
        if (count < (s32)records.size()) return false;
        offset += count;
    }
}
}  // namespace

bool launch_application(uint64_t app_id, std::string* err) {
#ifdef OCNX_AGENTD
    (void)app_id;
    if (err) *err = "games start from the OpenCodeNX app: open it on the console";
    return false;
#endif
    AppletType t = appletGetAppletType();
    if (t != AppletType_Application && t != AppletType_SystemApplication && t != AppletType_LibraryApplet) {
        if (err) *err = "this loader can't start games (start OpenCodeNX from the Homebrew Menu)";
        return false;
    }
    // Only an installed game or app. Asked for anything else (a system
    // applet's id, say), the console says yes, closes OpenCodeNX, and then
    // has nothing it can start.
    if (!installed_title(app_id)) {
        if (err) *err = app_id < kFirstTitle ? "that id is part of the console's system, not a game or app" : "no game or app with that id is installed";
        return false;
    }
    Result rc = appletRequestLaunchApplication(app_id, nullptr);
    if (R_FAILED(rc)) {
        if (err) *err = "the console said no (" + std::to_string(R_DESCRIPTION(rc)) + ")";
        return false;
    }
    return true;
}

bool start_program(uint64_t program_id, std::string* err) {
    if (program_running(program_id)) return true;
    if (R_FAILED(pmshellInitialize())) { if (err) *err = "pm:shell is unavailable"; return false; }
    NcmProgramLocation loc = {program_id, NcmStorageId_None, {}};
    u64 pid = 0;
    Result rc = pmshellLaunchProgram(0, &loc, &pid);
    pmshellExit();
    if (R_FAILED(rc)) {
        if (err) *err = "the console couldn't start it (" + std::to_string(2000 + R_MODULE(rc)) + "-" + std::to_string(R_DESCRIPTION(rc)) + ")";
        return false;
    }
    return true;
}

bool stop_program(uint64_t program_id) {
    if (R_FAILED(pmshellInitialize())) return false;
    bool ok = R_SUCCEEDED(pmshellTerminateProgram(program_id));
    pmshellExit();
    return ok;
}

bool program_running(uint64_t program_id) {
    if (R_FAILED(pmdmntInitialize())) return false;
    u64 pid = 0;
    bool ok = R_SUCCEEDED(pmdmntGetProcessId(&pid, program_id));
    pmdmntExit();
    return ok;
}

bool system_threads_left(int64_t& left) {
    if (appletGetAppletType() != AppletType_None) return false;   // the app has a limit of its own
    // Asked without a process: the kernel refuses this one with a handle.
    u64 h = 0;
    if (R_FAILED(svcGetInfo(&h, InfoType_ResourceLimit, INVALID_HANDLE, 0)) || !h) return false;
    s64 lim = 0, cur = 0;
    bool ok = R_SUCCEEDED(svcGetResourceLimitLimitValue(&lim, (Handle)h, LimitableResource_Threads)) &&
              R_SUCCEEDED(svcGetResourceLimitCurrentValue(&cur, (Handle)h, LimitableResource_Threads));
    svcCloseHandle((Handle)h);
    if (!ok) return false;
    left = lim > cur ? lim - cur : 0;
    return true;
}

bool system_memory(uint64_t& free, uint64_t& total) {
    // The System pool (2), as Status Monitor reads it; a system program also
    // has its resource limit, which can be the tighter of the two.
    if (!envIsSyscallHinted(0x6F)) return false;
    u64 t = 0, u = 0;
    if (R_FAILED(svcGetSystemInfo(&t, 0, INVALID_HANDLE, 2)) || R_FAILED(svcGetSystemInfo(&u, 1, INVALID_HANDLE, 2)) || t < u) return false;
    total = t;
    free = t - u;
    if (appletGetAppletType() == AppletType_None) {
        u64 lt = 0, lu = 0;
        if (R_SUCCEEDED(svcGetInfo(&lt, InfoType_TotalMemorySize, CUR_PROCESS_HANDLE, 0)) &&
            R_SUCCEEDED(svcGetInfo(&lu, InfoType_UsedMemorySize, CUR_PROCESS_HANDLE, 0)) && lt >= lu && lt - lu < free)
            free = lt - lu;
    }
    return true;
}

bool power_action(const std::string& action, std::string* err) {
    // Through spsm, as the system's own power menu does: Atmosphère then
    // restarts into the payload it was given (prepare_reboot) whoever asks.
    if (R_SUCCEEDED(spsmInitialize())) {
        Result rc = spsmShutdown(action != "shutdown");
        spsmExit();
        if (R_SUCCEEDED(rc)) return true;
    }
    if (R_FAILED(bpcInitialize())) { if (err) *err = "bpc service unavailable"; return false; }
    Result rc = action == "shutdown" ? bpcShutdownSystem() : bpcRebootSystem();
    bpcExit();
    if (R_FAILED(rc)) { if (err) *err = "the console refused the request"; return false; }
    return true;
}

namespace {

std::string slurp(const char* path, size_t max) {
    std::string s;
    if (FILE* f = fopen(path, "rb")) {
        char b[4096];
        size_t n;
        while (s.size() <= max && (n = fread(b, 1, sizeof b, f)) > 0) s.append(b, n);
        fclose(f);
    }
    return s;
}

bool spit(const char* path, const std::string& s) {
    FILE* f = fopen(path, "wb");
    if (!f) return false;
    bool ok = fwrite(s.data(), 1, s.size(), f) == s.size();
    return fclose(f) == 0 && ok;
}

}  // namespace

bool prepare_reboot(const std::string& into, std::string* how, std::string* err) {
    namespace hk = oc::hekate;
    u64 hw = 0, emu = 0;
    if (R_SUCCEEDED(splInitialize())) {
        splGetConfig(SplConfigItem_HardwareType, &hw);
        splGetConfig((SplConfigItem)65007, &emu);   // Exosphère: the emuMMC in use (0: sysMMC)
        splExit();
    }
    bool mariko = hw >= 2;   // Icosa and Copper are Erista
    std::string ini = slurp(hk::kIni, 1 << 20);
    if (ini.empty()) { *err = "there's no /bootloader/hekate_ipl.ini: this console doesn't start through hekate"; return false; }
    int autoboot = 0;
    auto list = hk::entries(ini, &autoboot);
    int entry = 0;
    std::string name;
    if (into != "menu") {
        entry = hk::pick(list, emu != 0, autoboot);
        if (!entry) {
            *err = std::string("no entry of hekate_ipl.ini boots Atmosphère on the ") + (emu ? "emuMMC" : "sysMMC") +
                   " (pkg3= or fss0=); restart to hekate's menu instead, or add one";
            return false;
        }
        name = list[entry - 1].name;
    }
    std::string where = entry ? "straight into hekate's \"" + name + "\" entry (its menu skipped this once)" : "to hekate's menu";
    if (!mariko) {
        // Erista: Atmosphère restarts into hekate's payload, set to boot the entry.
        std::string bin;
        for (const char* p : {"/bootloader/update.bin", "/atmosphere/reboot_payload.bin", "/payload.bin"}) {
            bin = slurp(p, hk::kMaxPayload);
            if (hk::is_payload(bin)) break;
            bin.clear();
        }
        if (bin.empty()) { *err = "hekate's payload isn't on the SD card (/bootloader/update.bin or /atmosphere/reboot_payload.bin)"; return false; }
        bin = hk::with_autoboot(bin, entry);
        void* buf = aligned_alloc(0x1000, hk::kMaxPayload);
        if (!buf) { *err = "out of memory"; return false; }
        memset(buf, 0, hk::kMaxPayload);
        memcpy(buf, bin.data(), bin.size());
        Service s;
        Result rc = smGetService(&s, "bpc:ams");
        if (R_SUCCEEDED(rc)) {
            rc = serviceDispatch(&s, 65001, .buffer_attrs = {SfBufferAttr_HipcMapAlias | SfBufferAttr_In}, .buffers = {{buf, hk::kMaxPayload}});
            serviceClose(&s);
        }
        free(buf);
        if (R_FAILED(rc)) {
            char b[16];
            snprintf(b, sizeof b, "0x%X", (unsigned)rc);
            *err = std::string("Atmosphère didn't take the payload (bpc:ams, ") + b + ")";
            return false;
        }
        *how = "The console restarts " + where + ".";
        return true;
    }
    // Mariko: hekate starts from the modchip and reads its ini; changed for
    // this start, put back by whoever starts first after it.
    if (autoboot != entry) {
        FILE* f = fopen(hk::kIniBackup, "rb");
        if (f) fclose(f);
        else if (!spit(hk::kIniBackup, ini)) { *err = "couldn't keep a copy of hekate_ipl.ini"; return false; }
        if (!spit(hk::kIni, hk::ini_with_autoboot(ini, entry))) { *err = "couldn't change hekate_ipl.ini"; return false; }
    }
    *how = "The console restarts " + where + "; hekate_ipl.ini is put back as it was once it's up.";
    return true;
}

int battery_percent(bool* charging) {
    if (!g_psm) return -1;
    u32 pct = 0;
    if (R_FAILED(psmGetBatteryChargePercentage(&pct))) return -1;
    if (charging) {
        PsmChargerType ct;
        *charging = R_SUCCEEDED(psmGetChargerType(&ct)) && ct != PsmChargerType_Unconnected;
    }
    return (int)pct;
}

namespace {

std::string fixed1(double v, const char* unit) {
    char b[48];
    snprintf(b, sizeof b, "%.1f%s", v, unit);
    return b;
}

}  // namespace

std::vector<std::pair<std::string, std::string>> battery_info() {
    std::vector<std::pair<std::string, std::string>> out;
    if (!g_psm) return out;
    u32 pct = 0;
    double raw = 0;
    if (R_SUCCEEDED(psmGetBatteryChargePercentage(&pct)))
        out.push_back({T("Charge"), R_SUCCEEDED(psmGetRawBatteryChargePercentage(&raw)) ? T("{0}% ({1} exactly)", {std::to_string(pct), fixed1(raw, "%")})
                                                                                         : std::to_string(pct) + "%"});
    PsmChargerType ct = PsmChargerType_Unconnected;
    bool have_ct = R_SUCCEEDED(psmGetChargerType(&ct));
    bool enabled = true, enough = false;
    psmIsBatteryChargingEnabled(&enabled);
    psmIsEnoughPowerSupplied(&enough);
    if (have_ct)
        out.push_back({T("State"), ct == PsmChargerType_Unconnected ? T("on battery")
                                : !enabled                       ? T("plugged in, charging is off")
                                : pct >= 100                     ? T("plugged in, full")
                                                                 : T("charging")});
    double age = 0;
    if (R_SUCCEEDED(psmGetBatteryAgePercentage(&age))) out.push_back({T("Health"), T("{0} of its first capacity", {fixed1(age, "%")})});
    PsmBatteryChargeInfoFields f = {};
    bool fields = R_SUCCEEDED(psmGetBatteryChargeInfoFields(&f));
    if (fields && f.battery_charge_milli_voltage) out.push_back({T("Voltage"), fixed1(f.battery_charge_milli_voltage / 1000.0, " V")});
    if (fields && f.temperature_celcius) {
        // Thousandths of a degree since 17.0.0, degrees before.
        double c = f.temperature_celcius > 1000 ? f.temperature_celcius / 1000.0 : (double)f.temperature_celcius;
        out.push_back({T("Temperature"), fixed1(c, " °C")});
    }
    if (have_ct) {
        std::string c = ct == PsmChargerType_Unconnected  ? T("none")
                        : ct == PsmChargerType_EnoughPower ? T("full power")
                        : ct == PsmChargerType_LowPower    ? T("low power (a USB port, or a weak charger)")
                                                           : T("its power isn't supported");
        if (ct != PsmChargerType_Unconnected && fields && f.charger_input_voltage_limit && f.charger_input_current_limit)
            c += " · " + fixed1(f.charger_input_voltage_limit / 1000.0, " V") + ", " + fixed1(f.charger_input_current_limit / 1000.0, " A");
        if (ct != PsmChargerType_Unconnected && !enough) c += std::string(" · ") + T("not enough to charge while playing");
        out.push_back({T("Charger"), c});
    }
    PsmBatteryVoltageState vs;
    if (R_SUCCEEDED(psmGetBatteryVoltageState(&vs)) && vs != PsmBatteryVoltageState_Normal)
        out.push_back({T("Power"), vs == PsmBatteryVoltageState_NoPerformanceBoost ? T("low: no boost modes")
                                : vs == PsmBatteryVoltageState_NeedsSleep       ? T("very low: the console will sleep")
                                                                                : T("empty: the console will turn off")});
    return out;
}

std::vector<std::pair<std::string, std::string>> hardware_info() {
    std::vector<std::pair<std::string, std::string>> out;
    if (R_SUCCEEDED(tsInitialize())) {
        auto temp = [&](const char* name, TsLocation loc, u32 code) {
            float c = 0;
            bool ok = false;
            if (hosversionAtLeast(10, 0, 0)) {
                TsSession s;
                if (R_SUCCEEDED(tsOpenSession(&s, code))) {
                    ok = R_SUCCEEDED(tsSessionGetTemperature(&s, &c));
                    tsSessionClose(&s);
                }
            } else {
                s32 mc = 0;
                ok = R_SUCCEEDED(tsGetTemperatureMilliC(loc, &mc));
                c = mc / 1000.0f;
            }
            if (ok) out.push_back({name, fixed1(c, " °C")});
        };
        temp("SoC", TsLocation_External, TsDeviceCode_LocationExternal);
        temp(T("Board"), TsLocation_Internal, TsDeviceCode_LocationInternal);
        tsExit();
    }
    if (hosversionAtLeast(8, 0, 0) && R_SUCCEEDED(clkrstInitialize())) {
        auto clock = [&](const char* name, PcvModuleId id) {
            ClkrstSession s;
            u32 hz = 0;
            if (R_SUCCEEDED(clkrstOpenSession(&s, id, 3))) {
                if (R_SUCCEEDED(clkrstGetClockRate(&s, &hz)) && hz) out.push_back({name, std::to_string(hz / 1000000) + " MHz"});
                clkrstCloseSession(&s);
            }
        };
        clock("CPU", PcvModuleId_CpuBus);
        clock("GPU", PcvModuleId_GPU);
        clock(T("Memory"), PcvModuleId_EMC);
        clkrstExit();
    }
    return out;
}

// The DNS servers of the connection the console is on (its settings, or what
// DHCP gave).
std::vector<std::string> dns_servers(int* timeout_ms) {
    std::vector<std::string> out;
    if (timeout_ms) *timeout_ms = 0;
    if (!g_nifm) return out;
    u32 addr = 0, mask = 0, gw = 0, dns1 = 0, dns2 = 0;
    if (R_FAILED(nifmGetCurrentIpConfigInfo(&addr, &mask, &gw, &dns1, &dns2))) return out;
    for (u32 d : {dns1, dns2}) {
        if (!d) continue;
        struct in_addr a;
        a.s_addr = d;
        std::string ip = inet_ntoa(a);
        bool seen = false;
        for (auto& o : out) seen = seen || o == ip;
        if (!seen) out.push_back(ip);
    }
    return out;
}

std::string local_ip() {
    if (!g_nifm) return "";
    u32 ip = 0;
    if (R_FAILED(nifmGetCurrentIpAddress(&ip)) || ip == 0) return "";
    struct in_addr a;
    a.s_addr = ip;
    return inet_ntoa(a);
}

std::string random_hex(size_t bytes) {
    std::vector<unsigned char> b(bytes);
    random_bytes(b.data(), bytes);
    static const char* d = "0123456789abcdef";
    std::string out;
    for (unsigned char c : b) { out += d[c >> 4]; out += d[c & 15]; }
    return out;
}

int64_t uptime_ms() {
    return (int64_t)(armGetSystemTick() / (armGetSystemTickFreq() / 1000));
}

// Applications get three of the four cores; the fourth is the system's.
int cpu_count() { return 3; }

int utc_offset(int64_t epoch_ms) {
    // From the console's own time zone setting (libnx starts the time service).
    TimeCalendarTime ct;
    TimeCalendarAdditionalInfo info;
    if (R_FAILED(timeToCalendarTimeWithMyRule((u64)(epoch_ms / 1000), &ct, &info))) return 0;
    return info.offset;
}

std::string time_zone_name() {
    TimeLocationName name;
    if (R_FAILED(timeGetDeviceLocationName(&name))) return "";
    return std::string(name.name, strnlen(name.name, sizeof name.name));
}

// QuickJS's Date takes its local time from here (newlib's localtime is UTC).
extern "C" int opencodenx_utc_offset(int64_t epoch_ms) { return utc_offset(epoch_ms); }

bool memory_info(uint64_t* used, uint64_t* total) {
    u64 u = 0, t = 0;
    if (R_FAILED(svcGetInfo(&u, InfoType_UsedMemorySize, CUR_PROCESS_HANDLE, 0)) ||
        R_FAILED(svcGetInfo(&t, InfoType_TotalMemorySize, CUR_PROCESS_HANDLE, 0)))
        return false;
    *used = u;
    *total = t;
    return true;
}

void random_bytes(void* out, size_t n) {
    randomGet(out, n);   // seeded from the kernel's entropy
}

// The console's built-in CA certificates that it trusts (the ssl service's
// list: the ones it marks not trusted any more are left out).
std::vector<std::string> system_ca_certs() {
    std::vector<std::string> out;
    if (R_FAILED(sslInitialize(3))) return out;
    u32 id = (u32)SslCaCertificateId_All;
    u32 size = 0;
    if (R_SUCCEEDED(sslGetCertificateBufSize(&id, 1, &size)) && size > 0) {
        std::vector<u8> buf(size);
        u32 total = 0;
        if (R_SUCCEEDED(sslGetCertificates(buf.data(), size, &id, 1, &total))) {
            const SslBuiltInCertificateInfo* info = (const SslBuiltInCertificateInfo*)buf.data();
            for (u32 i = 0; i < total; i++) {
                if (info[i].status != SslTrustedCertStatus_EnabledTrusted || !info[i].cert_data || !info[i].cert_size) continue;
                out.emplace_back((const char*)info[i].cert_data, (size_t)info[i].cert_size);
            }
        }
    }
    sslExit();
    return out;
}

bool online() {
    if (!g_nifm) return false;
    NifmInternetConnectionType type;
    u32 strength;
    NifmInternetConnectionStatus status;
    return R_SUCCEEDED(nifmGetInternetConnectionStatus(&type, &strength, &status)) && status == NifmInternetConnectionStatus_Connected;
}

namespace {
// Vibration handles by controller style: handheld, Joy-Con pair, Pro Controller.
struct VibGroup {
    HidVibrationDeviceHandle h[2];
    int n = 0;
};
VibGroup g_vib[3];
bool g_vib_ready = false, g_vib_on = false;
int64_t g_vib_until = 0;

void vib_send(float amp) {
    for (auto& grp : g_vib) {
        if (!grp.n) continue;
        HidVibrationValue v[2];
        for (int i = 0; i < grp.n; i++) {
            v[i].amp_low = amp;
            v[i].freq_low = 160.0f;
            v[i].amp_high = amp;
            v[i].freq_high = 320.0f;
        }
        hidSendVibrationValues(grp.h, v, grp.n);
    }
}
}  // namespace

void haptic_click() {
#ifdef OCNX_AGENTD
    return;
#endif
    if (!g_vib_ready) {
        g_vib_ready = true;
        if (R_SUCCEEDED(hidInitializeVibrationDevices(g_vib[0].h, 2, HidNpadIdType_Handheld, HidNpadStyleTag_NpadHandheld))) g_vib[0].n = 2;
        if (R_SUCCEEDED(hidInitializeVibrationDevices(g_vib[1].h, 2, HidNpadIdType_No1, HidNpadStyleTag_NpadJoyDual))) g_vib[1].n = 2;
        if (R_SUCCEEDED(hidInitializeVibrationDevices(g_vib[2].h, 1, HidNpadIdType_No1, HidNpadStyleTag_NpadFullKey))) g_vib[2].n = 1;
    }
    vib_send(0.22f);
    g_vib_on = true;
    g_vib_until = now_ms() + 18;
}

void haptic_notify() {
#ifdef OCNX_AGENTD
    return;
#endif
    haptic_click();   // sets the devices up
    vib_send(0.45f);
    g_vib_until = now_ms() + 140;
}

void haptic_update(int64_t now) {
#ifdef OCNX_AGENTD
    return;
#endif
    if (!g_vib_on || now < g_vib_until) return;
    vib_send(0.0f);
    g_vib_on = false;
}

void set_background_work(bool working) {
#ifdef OCNX_AGENTD
    (void)working;
    return;
#endif
    AppletType at = appletGetAppletType();
    if (at != AppletType_Application && at != AppletType_SystemApplication) return;   // an applet is always suspended
    appletSetFocusHandlingMode(working ? AppletFocusHandlingMode_NoSuspend : AppletFocusHandlingMode_SuspendHomeSleep);
}

bool in_background() {
#ifdef OCNX_AGENTD
    return false;
#else
    return appletGetFocusState() == AppletFocusState_Background;
#endif
}

uint64_t process_id() {
    u64 pid = 0;
    return R_SUCCEEDED(svcGetProcessId(&pid, CUR_PROCESS_HANDLE)) ? pid : 0;
}

bool pauses_in_background() {
#ifdef OCNX_AGENTD
    return false;
#else
    AppletType at = appletGetAppletType();
    return at != AppletType_Application && at != AppletType_SystemApplication;
#endif
}

void set_busy(bool busy) {
#ifdef OCNX_AGENTD
    (void)busy;
    return;
#endif
    // Awake while the agent works: auto-sleep off, and the media playback
    // state, which keeps the screen from dimming and the console from
    // sleeping whether the app runs as a game (title override) or as an
    // applet (from the album), where auto-sleep alone isn't enough.
    int n = busy ? ++g_busy : --g_busy;
    bool app = appletGetAppletType() == AppletType_Application || appletGetAppletType() == AppletType_SystemApplication;
    if (busy && n == 1) {
        appletSetAutoSleepDisabled(true);
        appletSetMediaPlaybackState(true);
        if (app) appletSetIdleTimeDetectionExtension(AppletIdleTimeDetectionExtension_ExtendedUnsafe);
        appletSetCpuBoostMode(ApmCpuBoostMode_FastLoad);
    } else if (!busy && n <= 0) {
        g_busy = 0;
        appletSetAutoSleepDisabled(false);
        appletSetMediaPlaybackState(false);
        if (app) appletSetIdleTimeDetectionExtension(AppletIdleTimeDetectionExtension_None);
        appletSetCpuBoostMode(ApmCpuBoostMode_Normal);
    }
}

namespace {
// Every thread spawn_thread starts, counted until it returns, by where it was
// started (see live_threads).
std::atomic<int> g_live{0};
std::mutex g_sites_mu;
std::map<uintptr_t, int> g_sites;

void started(uintptr_t site) {
    g_live++;
    std::lock_guard<std::mutex> lk(g_sites_mu);
    g_sites[site]++;
}

void ended(uintptr_t site) {
    {
        std::lock_guard<std::mutex> lk(g_sites_mu);
        auto it = g_sites.find(site);
        if (it != g_sites.end() && --it->second <= 0) g_sites.erase(it);
    }
    g_live--;
}

// libnx has no detached threads: pthread_create ignores the attribute, and a
// thread's stack stays mapped (svcMapMemory) and its handle open until
// threadClose. Left that way, each thread kept its stack for good, and on the
// way out the homebrew loader crashed loading hbmenu into memory those stacks
// still held ("the software was closed because an error occurred"). So, as
// TomoToolNX does with each of its threads, every thread is kept here and
// closed (threadWaitForExit + threadClose) once it has ended.
struct Worker {
    Thread thr;   // first: pthread_self() inside the thread is this
    std::function<void()> fn;
    uintptr_t site = 0;
    std::atomic<bool> done{false};
};
std::mutex g_workers_mu;
std::vector<Worker*> g_workers;

// Closes the threads that ended; returns how many are still running.
size_t reap() {
    std::vector<Worker*> finished;
    size_t running = 0;
    {
        std::lock_guard<std::mutex> lk(g_workers_mu);
        for (size_t i = 0; i < g_workers.size();) {
            if (g_workers[i]->done.load()) {
                finished.push_back(g_workers[i]);
                g_workers[i] = g_workers.back();
                g_workers.pop_back();
            } else {
                i++;
            }
        }
        running = g_workers.size();
    }
    for (Worker* w : finished) {
        threadWaitForExit(&w->thr);   // past its last instruction
        threadClose(&w->thr);         // unmaps the stack, closes the handle
        delete w;
    }
    return running;
}

void thread_entry(void* arg) {
    Worker* w = (Worker*)arg;
    if (g_worker_cores) {
        // Take turns on the free cores; each thread may still move between them.
        int cores[64], n = 0;
        for (int c = 0; c < 64; c++)
            if (g_worker_cores & (1ull << c)) cores[n++] = c;
        int ideal = cores[g_next_core++ % (unsigned)n];
        svcSetThreadCoreMask(CUR_THREAD_HANDLE, ideal, (u32)g_worker_cores);
    }
    try {
        w->fn();
    } catch (...) {
        // An exception leaving a thread would end the app with an error.
    }
    try {
        w->fn = nullptr;   // what the function held goes before the count drops
    } catch (...) {
    }
    ended(w->site);
    w->done = true;   // the last thing it touches: reap() may close it now
}

#ifdef OCNX_AGENTD
// The chat agent's threads come out of what every system program shares.
// It leaves the console's own services kThreadReserve of them (Atmosphère's
// error screen and crash reports need a few to start): past that, a thread
// isn't made, and the work waits or runs where it was asked for.
constexpr int64_t kThreadReserve = 8;
// And it keeps to a few of its own (its port, three requests, a turn and a
// task); past that, work waits for one to end, or runs where it was asked.
constexpr int kOwnThreads = 7;
bool system_threads_left_ok() {
    if (g_live.load() > kOwnThreads) return false;   // counts the one being made
    u64 h = 0;
    if (R_FAILED(svcGetInfo(&h, InfoType_ResourceLimit, INVALID_HANDLE, 0)) || !h) return true;
    s64 lim = 0, cur = 0;
    bool ok = true;
    if (R_SUCCEEDED(svcGetResourceLimitLimitValue(&lim, (Handle)h, LimitableResource_Threads)) &&
        R_SUCCEEDED(svcGetResourceLimitCurrentValue(&cur, (Handle)h, LimitableResource_Threads)))
        ok = lim - cur > kThreadReserve;
    svcCloseHandle((Handle)h);
    return ok;
}
#endif

bool start_thread(std::function<void()>& fn, size_t stack_size, uintptr_t site, bool inline_if_full) {
    reap();
    size_t ss = stack_size < 64 * 1024 ? 64 * 1024 : stack_size;
    ss = (ss + 0xFFF) & ~(size_t)0xFFF;
    auto* w = new Worker;
    w->fn = std::move(fn);
    w->site = site;
    started(site);
    // pthreads' priority, on the process's default core until it moves.
#ifdef OCNX_AGENTD
    bool ok = system_threads_left_ok() && R_SUCCEEDED(threadCreate(&w->thr, thread_entry, w, nullptr, ss, 0x3B, -2));
#else
    bool ok = R_SUCCEEDED(threadCreate(&w->thr, thread_entry, w, nullptr, ss, 0x3B, -2));
#endif
    if (ok) {
        {
            std::lock_guard<std::mutex> lk(g_workers_mu);
            g_workers.push_back(w);
        }
        if (R_FAILED(threadStart(&w->thr))) {
            {
                std::lock_guard<std::mutex> lk(g_workers_mu);
                g_workers.erase(std::find(g_workers.begin(), g_workers.end(), w));
            }
            threadClose(&w->thr);
            ok = false;
        }
    }
    if (ok) return true;
    if (inline_if_full) {
        // Out of threads: run inline rather than drop the work.
        try {
            w->fn();
        } catch (...) {
        }
        w->fn = nullptr;
        ended(site);
        delete w;
        return true;
    }
    fn = std::move(w->fn);
    delete w;
    ended(site);
    return false;
}
}  // namespace

__attribute__((noinline)) void spawn_thread(std::function<void()> fn, size_t stack_size) {
    start_thread(fn, stack_size, (uintptr_t)__builtin_return_address(0), true);
}

__attribute__((noinline)) bool try_spawn_thread(std::function<void()> fn, size_t stack_size) {
    return start_thread(fn, stack_size, (uintptr_t)__builtin_return_address(0), false);
}

int live_threads() { return g_live.load(); }

HeapInfo heap_info() {
    HeapInfo h;
    struct mallinfo mi = mallinfo();
    h.used = mi.uordblks;
    h.free = mi.fordblks;
    char* top = (char*)sbrk(0);
    if (top != (char*)-1 && fake_heap_end > top) h.untouched = (size_t)(fake_heap_end - top);
    // The biggest block: asked for, halving the gap, to 16 KB.
    size_t lo = 0, hi = h.free + h.untouched + 1;
    while (hi - lo > 16384) {
        size_t mid = lo + (hi - lo) / 2;
        void* p = malloc(mid);
        if (p) {
            free(p);
            lo = mid;
        } else {
            hi = mid;
        }
    }
    h.biggest = lo;
    return h;
}

bool wait_threads(int timeout_ms) {
    for (int waited = 0; g_live.load() > 0 || reap() > 0; waited += 10) {
        if (waited >= timeout_ms) return false;
        svcSleepThread(10'000'000);
    }
    return true;
}

int stop_threads() {
    reap();
    std::vector<Worker*> left;
    {
        std::lock_guard<std::mutex> lk(g_workers_mu);
        left.swap(g_workers);
    }
    for (Worker* w : left) {
        // Paused for good, then closed: it never runs again, so its stack can
        // go back. The Worker stays (the paused thread still points at it).
        svcSetThreadActivity(w->thr.handle, ThreadActivity_Paused);
        threadClose(&w->thr);
    }
    return (int)left.size();
}

std::string live_thread_report() {
    std::lock_guard<std::mutex> lk(g_sites_mu);
    std::string out = std::to_string(g_live.load()) + " threads:";
    bool first = true;
    for (const auto& kv : g_sites) {
        char b[48];
        long off = (long)(kv.first - (uintptr_t)(void (*)(std::function<void()>, size_t))&spawn_thread);
        snprintf(b, sizeof b, "%s %s0x%lx", first ? "" : ",", off < 0 ? "-" : "+", off < 0 ? -off : off);
        out += b;
        if (kv.second > 1) out += " x" + std::to_string(kv.second);
        first = false;
    }
    return out;
}

// --- The web applet -----------------------------------------------------------
// A tool thread asks; the UI thread shows it (its loop stops drawing while the
// applet is in front, as with the keyboard) and the tool thread waits, asking
// the applet to close when the call is cancelled or runs out of time.
#ifdef OCNX_AGENTD
// The agent runs with OpenCodeNX closed: the console's browser needs the app.
WebPageResult show_web_page(const WebPage&) {
    WebPageResult r;
    r.ended = "error";
    r.error = "the console's browser opens from the OpenCodeNX app: open it on the console";
    return r;
}

void run_ui_requests() {}
#else
namespace {
struct WebJob {
    WebPage page;
    WebPageResult result;
    bool done = false;
    bool abort = false;            // set before it starts: it never opens
    std::string stop;              // why the waiting thread closed it
    WebCommonConfig* cfg = nullptr;   // while the applet is open
};
std::mutex g_web_mu;
std::condition_variable g_web_cv;
WebJob* g_web_job = nullptr;
std::atomic<bool> g_ui_loop{false};

std::string hex_of(Result rc) {
    char b[16];
    snprintf(b, sizeof b, "%X", (unsigned)rc);
    return b;
}

void run_web_job(WebJob& j) {
    AppletType at = appletGetAppletType();
    bool application = at == AppletType_Application || at == AppletType_SystemApplication;
    if (!application) {
        // Started as an applet (the Album): the captive-portal browser works
        // there, without the closing URL or the last page.
        WebWifiConfig wc;
        Uuid none{};
        webWifiCreate(&wc, nullptr, j.page.url.c_str(), none, 0);
        WebWifiReturnValue rv{};
        Result rc = webWifiShow(&wc, &rv);
        if (R_FAILED(rc)) {
            j.result.ended = "error";
            j.result.error = "the console's browser did not open (error 0x" + hex_of(rc) + ")";
            return;
        }
        j.result.shown = true;
        j.result.ended = "closed";
        return;
    }
    WebCommonConfig cfg;
    Result rc = webPageCreate(&cfg, j.page.url.c_str());
    if (R_SUCCEEDED(rc)) rc = webConfigSetWhitelist(&cfg, "^http*");
    if (R_SUCCEEDED(rc) && !j.page.until.empty()) rc = webConfigSetCallbackUrl(&cfg, j.page.until.c_str());
    if (R_FAILED(rc)) {
        j.result.ended = "error";
        j.result.error = "the console's browser could not be set up (error 0x" + hex_of(rc) + ")";
        return;
    }
    {
        std::lock_guard<std::mutex> lk(g_web_mu);
        if (j.abort) { j.result.ended = "cancelled"; return; }   // the waiter names why
        j.cfg = &cfg;
    }
    WebCommonReply reply;
    memset(&reply, 0, sizeof reply);
    rc = webConfigShow(&cfg, &reply);
    {
        std::lock_guard<std::mutex> lk(g_web_mu);
        j.cfg = nullptr;
    }
    if (R_FAILED(rc)) {
        j.result.ended = "error";
        j.result.error = "the console's browser did not open (error 0x" + hex_of(rc) + ")";
        return;
    }
    j.result.shown = true;
    WebExitReason why = WebExitReason_ExitButton;
    webReplyGetExitReason(&reply, &why);
    if (why == WebExitReason_LastUrl) {
        std::string last(0x1000, '\0');
        size_t n = 0;
        if (R_SUCCEEDED(webReplyGetLastUrl(&reply, last.data(), last.size(), &n))) last.resize(strlen(last.c_str()));
        else last.clear();
        j.result.last_url = last;
        j.result.ended = "until";
    } else if (why == WebExitReason_Requested) {
        j.result.ended = "cancelled";
    } else if (why == WebExitReason_ErrorDialog) {
        j.result.ended = "error";
        j.result.error = "the console's browser showed an error and closed";
    } else
        j.result.ended = "closed";
}
}  // namespace

WebPageResult show_web_page(const WebPage& page) {
    WebJob j;
    j.page = page;
    if (!g_ui_loop.load()) {   // no UI loop (yet): this thread shows it
        run_web_job(j);
        return j.result;
    }
    std::unique_lock<std::mutex> lk(g_web_mu);
    g_web_cv.wait(lk, [] { return g_web_job == nullptr; });
    g_web_job = &j;
    int64_t end = page.timeout_ms > 0 ? now_ms() + page.timeout_ms : 0;
    bool asked = false;
    while (!j.done) {
        g_web_cv.wait_for(lk, std::chrono::milliseconds(250));
        if (j.done || asked) continue;
        bool stop = page.cancelled && page.cancelled();
        bool late = end && now_ms() > end;
        if (stop || late) {
            j.stop = late ? "timeout" : "cancelled";
            j.abort = true;
            if (j.cfg) webConfigRequestExit(j.cfg);
            asked = true;
        }
    }
    if (g_web_job == &j) g_web_job = nullptr;
    g_web_cv.notify_all();
    if (!j.stop.empty() && j.result.ended == "cancelled") j.result.ended = j.stop;
    return j.result;
}

void run_ui_requests() {
    g_ui_loop = true;
    WebJob* j;
    {
        std::lock_guard<std::mutex> lk(g_web_mu);
        j = g_web_job;
        if (!j || j->done) return;
    }
    run_web_job(*j);
    std::lock_guard<std::mutex> lk(g_web_mu);
    j->done = true;
    g_web_job = nullptr;
    g_web_cv.notify_all();
}
#endif

bool exit_requested() { return g_exit.load(); }
void request_exit() { g_exit = true; }

}  // namespace oc::platform
