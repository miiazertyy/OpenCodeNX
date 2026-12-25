// platform_host.cpp — the platform layer for Linux/macOS development builds.
// Console-only features are simulated so the agent can be tested end to end.
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <malloc.h>
#include <netinet/in.h>
#include <pthread.h>
#include <sys/utsname.h>
#include <unistd.h>

#include <cstdio>
#include <ctime>
#include <cstdlib>
#include <cstring>
#include <vector>
#include <algorithm>
#include <atomic>
#include <memory>
#include <thread>

#include "platform.hpp"
#include "util.hpp"
#include "vfs.hpp"

namespace oc::platform {

static std::atomic<bool> g_exit{false};

void init() {}
void shutdown() {}
bool is_switch() { return false; }

bool firmware_at_least(int major, int minor, int micro, std::string* version) {
    const char* t = getenv("OCNX_TEST_FIRMWARE");
    if (version) *version = t ? t : "";
    if (!t || !*t) return true;
    int a = 0, b = 0, c = 0;
    sscanf(t, "%d.%d.%d", &a, &b, &c);
    return a * 10000 + b * 100 + c >= major * 10000 + minor * 100 + micro;
}
std::string name() { return "Linux host (simulated SD card)"; }
std::string system_language() {
    const char* l = getenv("OC_LANGUAGE");   // for trying one
    return l ? l : "";
}

std::string storage_kind() {
    const char* s = getenv("OC_STORAGE");   // the desktop preview can pretend
    return s ? s : "";
}

Json system_info() {
    Json j = Json::object();
    struct utsname u;
    if (uname(&u) == 0) {
        j["os"] = std::string(u.sysname) + " " + u.release;
        j["machine"] = u.machine;
    }
    j["platform"] = name();
    j["note"] = "Development build: the SD card is a sandbox folder; Switch-only facts are simulated.";
    j["firmware"] = "19.0.1 (simulated)";
    j["atmosphere"] = "1.8.0 (simulated)";
    uint64_t total = 0, free_b = 0;
    if (vfs::disk_space("/", total, free_b)) {
        j["sd_total"] = human_bytes(total);
        j["sd_free"] = human_bytes(free_b);
    }
    j["ip"] = local_ip();
    j["battery"] = "n/a";
    return j;
}

std::string short_env_summary() {
    Json s = system_info();
    std::string out;
    out += "Platform: " + name() + "\n";
    out += "Firmware: " + s["firmware"].str() + ", Atmosphère: " + s["atmosphere"].str() + "\n";
    if (s.has("sd_free")) out += "SD card: " + s["sd_free"].str() + " free of " + s["sd_total"].str() + "\n";
    return out;
}

bool list_titles(std::vector<Title>& out, std::string*) {
    out.clear();
    Title a;
    a.id = 0x0100000000010000ull;
    a.name = "Super Mario Odyssey (simulated)";
    a.publisher = "Nintendo";
    a.version = "1.3.0";
    a.size = 5ull << 30;
    out.push_back(a);
    Title b;
    b.id = 0x01006A800016E000ull;
    b.name = "Super Smash Bros. Ultimate (simulated)";
    b.publisher = "Nintendo";
    b.version = "13.0.2";
    b.size = 16ull << 30;
    out.push_back(b);
    return true;
}

std::string next_nro() { return ""; }

bool launch_nro(const std::string& vpath, const std::string&, std::string* err) {
    if (!vfs::is_file(vpath)) { if (err) *err = "no such NRO: " + vpath; return false; }
    // Nothing to chainload on a PC; report success so flows can be tested.
    return true;
}

bool launch_application(uint64_t, std::string* err) {
    if (err) *err = "games are started on the console";
    return false;
}

bool start_program(uint64_t, std::string* err) {
    if (err) *err = "sysmodules run on the console";
    return false;
}
bool stop_program(uint64_t) { return false; }
bool program_running(uint64_t) { return false; }

bool system_memory(uint64_t&, uint64_t&) { return false; }
bool system_threads_left(int64_t&) { return false; }

WebPageResult show_web_page(const WebPage&) {
    WebPageResult r;
    r.ended = "error";
    r.error = "the web applet is the Nintendo Switch's own browser; on a computer, Chrome shows the page instead";
    return r;
}
void run_ui_requests() {}

bool power_action(const std::string& action, std::string* err) {
    if (action != "reboot" && action != "shutdown") { if (err) *err = "unknown action"; return false; }
    return true;   // simulated
}

bool prepare_reboot(const std::string& into, std::string* how, std::string*) {
    if (how) *how = into == "menu" ? "Simulated: it would stop at hekate's menu (host build)." : "Simulated: it would go straight back into Atmosphère (host build).";
    return true;
}

// OC_BATTERY=73 (or 73c, charging) shows a battery in screenshots of the
// host build.
int battery_percent(bool* charging) {
    const char* fake = getenv("OC_BATTERY");
    if (charging) *charging = fake ? strchr(fake, 'c') != nullptr : true;
    return fake ? atoi(fake) : -1;
}

std::vector<std::pair<std::string, std::string>> battery_info() {
    bool charging = false;
    int pct = battery_percent(&charging);
    if (pct < 0) return {};
    return {{"Charge", std::to_string(pct) + "%"},
            {"State", charging ? "charging" : "on battery"},
            {"Health", "96.4% of its first capacity"},
            {"Voltage", "4.12 V"},
            {"Temperature", "31.5 °C"},
            {"Charger", charging ? "full power · 15.0 V, 2.6 A" : "none"}};
}

std::vector<std::pair<std::string, std::string>> hardware_info() {
    if (!getenv("OC_BATTERY")) return {};
    return {{"SoC", "48.2 °C"}, {"Board", "41.0 °C"}, {"CPU", "1020 MHz"}, {"GPU", "384 MHz"}, {"Memory", "1600 MHz"}};
}

std::string local_ip() {
    // Screenshots for the README show a documentation address.
    if (const char* fixed = getenv("OC_LOCAL_IP")) return fixed;
    struct ifaddrs* ifs = nullptr;
    std::string ip;
    if (getifaddrs(&ifs) != 0) return "127.0.0.1";
    for (auto* i = ifs; i; i = i->ifa_next) {
        if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET) continue;
        char buf[INET_ADDRSTRLEN];
        inet_ntop(AF_INET, &((struct sockaddr_in*)i->ifa_addr)->sin_addr, buf, sizeof buf);
        if (std::string(buf) != "127.0.0.1") { ip = buf; break; }
    }
    freeifaddrs(ifs);
    return ip.empty() ? "127.0.0.1" : ip;
}

bool online() { return true; }

// resolv.conf's nameserver lines and its "options timeout:N", as c-ares reads
// them.
std::vector<std::string> dns_servers(int* timeout_ms) {
    std::vector<std::string> out;
    if (timeout_ms) *timeout_ms = 0;
    FILE* f = fopen("/etc/resolv.conf", "r");
    if (!f) return out;
    char line[512];
    while (fgets(line, sizeof line, f)) {
        char* p = line;
        while (*p == ' ' || *p == '\t') p++;
        if (*p == '#' || *p == ';') continue;
        auto word = [&](const char* w) {
            size_t n = strlen(w);
            if (strncmp(p, w, n) != 0 || (p[n] != ' ' && p[n] != '\t')) return false;
            p += n;
            while (*p == ' ' || *p == '\t') p++;
            return true;
        };
        if (word("nameserver")) {
            std::string ip;
            while (*p && *p != ' ' && *p != '\t' && *p != '\n' && *p != '\r' && *p != '#' && *p != ';') ip += *p++;
            unsigned char buf[16];
            std::string bare = ip.substr(0, ip.find('%'));
            if (inet_pton(AF_INET, bare.c_str(), buf) == 1 || inet_pton(AF_INET6, bare.c_str(), buf) == 1) out.push_back(bare);
        } else if (word("options")) {
            const char* t = strstr(p, "timeout:");
            if (t && timeout_ms) {
                int v = atoi(t + 8);
                if (v > 0) *timeout_ms = v * 1000;
            }
        }
    }
    fclose(f);
    return out;
}

int64_t uptime_ms() {
    struct timespec ts;
#ifdef CLOCK_BOOTTIME
    if (clock_gettime(CLOCK_BOOTTIME, &ts) == 0) return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
#endif
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

int cpu_count() {
    unsigned n = std::thread::hardware_concurrency();
    return n ? (int)n : 1;
}

int utc_offset(int64_t epoch_ms) {
    time_t t = (time_t)(epoch_ms / 1000);
    struct tm tmv;
    if (!localtime_r(&t, &tmv)) return 0;
    return (int)tmv.tm_gmtoff;
}

std::string time_zone_name() {
    const char* tz = getenv("TZ");
    if (tz) return tz[0] == ':' ? tz + 1 : tz;
    char buf[512];
    ssize_t n = readlink("/etc/localtime", buf, sizeof buf - 1);
    if (n > 0) {
        buf[n] = 0;
        if (const char* p = strstr(buf, "zoneinfo/")) return p + 9;
    }
    return "UTC";
}

bool memory_info(uint64_t* used, uint64_t* total) {
    FILE* f = fopen("/proc/self/status", "r");
    if (!f) return false;
    char line[256];
    uint64_t rss = 0;
    while (fgets(line, sizeof line, f))
        if (strncmp(line, "VmRSS:", 6) == 0) rss = strtoull(line + 6, nullptr, 10) * 1024;
    fclose(f);
    long pages = sysconf(_SC_PHYS_PAGES), page = sysconf(_SC_PAGESIZE);
    *used = rss;
    *total = pages > 0 && page > 0 ? (uint64_t)pages * (uint64_t)page : 0;
    return rss > 0;
}

std::string random_hex(size_t bytes) {
    std::vector<unsigned char> b(bytes);
    random_bytes(b.data(), bytes);
    static const char* d = "0123456789abcdef";
    std::string out;
    for (unsigned char c : b) { out += d[c >> 4]; out += d[c & 15]; }
    return out;
}

void random_bytes(void* out, size_t n) {
    FILE* f = fopen("/dev/urandom", "rb");
    size_t got = f ? fread(out, 1, n, f) : 0;
    if (f) fclose(f);
    for (size_t i = got; i < n; i++) ((unsigned char*)out)[i] = (unsigned char)random_u64();
}
std::vector<std::string> system_ca_certs() { return {}; }
void set_busy(bool) {}
void set_background_work(bool) {}
bool in_background() { return false; }
uint64_t process_id() { return 0; }
bool pauses_in_background() { return false; }
void haptic_click() {}
void haptic_update(int64_t) {}
void haptic_notify() {}

// Threads spawn_thread started that are still running.
namespace {
std::atomic<int> g_live{0};

void* run_job(void* p) {
    {
        std::unique_ptr<std::function<void()>> f((std::function<void()>*)p);
        (*f)();
    }
    g_live--;
    return nullptr;
}

bool start_thread(std::function<void()>& fn, size_t stack_size, bool inline_if_full) {
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, stack_size);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    pthread_t t;
    auto* heap = new std::function<void()>(std::move(fn));
    g_live++;
    bool ok = pthread_create(&t, &attr, run_job, heap) == 0;
    pthread_attr_destroy(&attr);
    if (ok) return true;
    if (inline_if_full) {
        run_job(heap);
        return true;
    }
    fn = std::move(*heap);
    delete heap;
    g_live--;
    return false;
}
}  // namespace

// The size asked for, when it is more than the 8 MB threads get anyway.
void spawn_thread(std::function<void()> fn, size_t stack_size) { start_thread(fn, std::max<size_t>(stack_size, 8u << 20), true); }

bool try_spawn_thread(std::function<void()> fn, size_t stack_size) {
    return start_thread(fn, std::max<size_t>(stack_size, 1u << 20), false);
}

int live_threads() { return g_live.load(); }

HeapInfo heap_info() {
    HeapInfo h;
#if defined(__GLIBC__) && (__GLIBC__ > 2 || __GLIBC_MINOR__ >= 33)
    struct mallinfo2 mi = mallinfo2();
    h.used = mi.uordblks + mi.hblkhd;
    h.free = mi.fordblks;
#endif
    return h;
}

bool wait_threads(int timeout_ms) {
    for (int waited = 0; g_live.load() > 0; waited += 10) {
        if (waited >= timeout_ms) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return true;
}

std::string live_thread_report() { return std::to_string(g_live.load()) + " threads"; }

// The PC's threads end with the process.
int stop_threads() { return 0; }

bool exit_requested() { return g_exit.load(); }
void request_exit() { g_exit = true; }

}  // namespace oc::platform
