// platform.hpp — what the core needs from the machine it runs on.
// platform_switch.cpp implements it with libnx; platform_host.cpp with POSIX
// (and harmless stand-ins for console-only features).
#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "json.hpp"

namespace oc::platform {

void init();
void shutdown();

bool is_switch();
std::string name();                    // "Nintendo Switch" / "Linux (host)"
// Whether the console's firmware is that one or later, and which it is
// ("23.0.1"). Off a console: yes, unless OCNX_TEST_FIRMWARE says another.
bool firmware_at_least(int major, int minor, int micro, std::string* version = nullptr);

// Facts for the system prompt and the `sysinfo` tool.
Json system_info();
std::string short_env_summary();       // one line per fact, for the prompt
// Where the system runs from: "sysMMC", "emuMMC", or "" (not a console).
std::string storage_kind();
// The language it's set to ("fr", "zh-Hans"); "" on a PC.
std::string system_language();

struct Title {
    uint64_t id = 0;
    std::string name;
    std::string publisher;
    std::string version;
    uint64_t size = 0;
};
bool list_titles(std::vector<Title>& out, std::string* err);

// Homebrew: chainload an NRO when the app exits (envSetNextLoad).
bool launch_nro(const std::string& vpath, const std::string& args, std::string* err);
std::string next_nro();   // what launch_nro opens once this one has closed ("": nothing)
// Starts an installed game or app (appletRequestLaunchApplication). The
// running one, OpenCodeNX included when it runs as an app, closes first.
bool launch_application(uint64_t app_id, std::string* err);
// System programs (sysmodules under /atmosphere/contents): start one now
// (pm:shell), stop it, and whether it runs.
bool start_program(uint64_t program_id, std::string* err);
bool stop_program(uint64_t program_id);
bool program_running(uint64_t program_id);
// The system's memory pool, which every sysmodule shares: what it has free
// and its size (false: unknown, as on a PC). At 0 the console crashes.
bool system_memory(uint64_t& free, uint64_t& total);
// For a system program (the chat agent): how many threads are left of the
// limit every system program shares. False where it isn't known.
bool system_threads_left(int64_t& left);
// Power: reboot / shutdown. Takes effect immediately on the Switch.
bool power_action(const std::string& action, std::string* err);
// Gets the next restart ready to go through hekate: "cfw" straight back
// into Atmosphère past hekate's menu (this once), "menu" to stop at it.
// how: what will happen, for the agent.
bool prepare_reboot(const std::string& into, std::string* how, std::string* err);

// Battery percentage, -1 when unknown; charging flag.
int battery_percent(bool* charging = nullptr);
// The battery and what powers it, for the panel behind the battery at the
// top right: label -> value, in the order to show them ({} when unknown).
std::vector<std::pair<std::string, std::string>> battery_info();
// The console's temperatures and clock speeds, the same way.
std::vector<std::pair<std::string, std::string>> hardware_info();
// The console's IPv4 address on the local network ("" when offline).
std::string local_ip();
bool online();
// The DNS servers the network gives ("8.8.8.8", "2001:db8::1"), in order, and
// the per-try timeout it asks for in ms (0 when it names none).
std::vector<std::string> dns_servers(int* timeout_ms = nullptr);

// Cryptographically strong random bytes (pairing codes, tokens, PKCE).
void random_bytes(void* out, size_t n);
// The certificates the system itself trusts for TLS (DER), when it keeps its
// own: the console's built-in roots. Empty on a computer (its bundle file is
// used instead).
std::vector<std::string> system_ca_certs();
std::string random_hex(size_t bytes);

// Memory this process uses, and what it may use (the performance overlay).
bool memory_info(uint64_t* used, uint64_t* total);

// Time since the console (or computer) started, and the CPU cores this app
// may use (uptime, nproc).
int64_t uptime_ms();
int cpu_count();

// Seconds east of UTC for the console's time zone at that moment (local
// time = UTC + this). Automations use it for "every day at 9:00".
int utc_offset(int64_t epoch_ms);

// The name of that time zone ("Europe/Paris"), as the console's settings or
// the host's TZ and /etc/localtime give it; "" when there is none.
std::string time_zone_name();

// Keeps the console awake while the agent works.
void set_busy(bool busy);
// While something works (a turn, a background task): in title override,
// the HOME menu leaves the app running instead of suspending it. The main
// loop then skips drawing while in_background().
void set_background_work(bool working);
bool in_background();
// This process's id (0 where it isn't known), and whether it stops while
// something else is on the screen: started from the album, OpenCodeNX is an
// applet, and only an application keeps running behind the HOME menu.
uint64_t process_id();
bool pauses_in_background();

// A short HD Rumble click (the keyboard's keys), and stopping it: call
// haptic_update every pass of the main loop. Nothing on other platforms.
void haptic_click();
void haptic_update(int64_t now_ms);
// A longer buzz for a notification (a task ended, a prompt waits).
void haptic_notify();

// Runs `fn` on a new thread with a large stack (detached).
void spawn_thread(std::function<void()> fn, size_t stack_size = 512 * 1024);
// The same, but false (and fn not run) when no thread could be made.
bool try_spawn_thread(std::function<void()> fn, size_t stack_size);
// The threads those two started that are still running. On the console every
// one of them must have returned before the app goes back to the homebrew
// menu: the loader then unmaps the app's code, and a thread that wakes up in it
// crashes the console's applet ("the software was closed because an error
// occurred").
int live_threads();
// Waits up to timeout_ms for live_threads() to reach 0; true when it did.
bool wait_threads(int timeout_ms);
// Where the running ones were started: "3 threads: +0x1a2b40 x2, +0x88c10"
// (offsets of the callers from spawn_thread itself, for the .elf's symbols).
std::string live_thread_report();
// malloc's heap: in use, free inside it, not reached yet, and the biggest
// block it could give now (0 where that isn't known).
struct HeapInfo {
    size_t used = 0, free = 0, untouched = 0, biggest = 0;
};
HeapInfo heap_info();
// Pauses and closes the threads still running after wait_threads gave up,
// so none of them runs once the app's code is gone; returns how many.
int stop_threads();

// The console's own web browser (the web applet), for pages the user must see
// on the screen: sign-ins, captchas. It runs on the UI thread (the caller
// waits); `until` is a URL prefix that closes it when a page reaches it.
struct WebPage {
    std::string url, until;
    int64_t timeout_ms = 0;              // 0: until the user closes it
    std::function<bool()> cancelled;     // polled while it is open
};
struct WebPageResult {
    bool shown = false;
    std::string error;
    std::string ended;      // "until", "closed", "timeout", "cancelled", "error"
    std::string last_url;   // with "until": the URL that matched
};
WebPageResult show_web_page(const WebPage& page);
// Called by the UI's main loop each pass: runs what show_web_page asked for.
void run_ui_requests();

// Set when the app must exit (e.g. after scheduling an NRO launch).
bool exit_requested();
void request_exit();

}  // namespace oc::platform
