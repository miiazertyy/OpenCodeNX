// backend_fake.hpp: a pretend console for ocnxd's host tests and the
// desktop preview. A "game" with a main module and a heap, a controller log,
// cheats, frozen addresses and two installed apps. Its clock is virtual:
// sleep_ms moves it on at once.
#pragma once

#include "ctl.hpp"

#include <atomic>
#include <cerrno>
#include <functional>
#include <map>

namespace ocnxd {

class FakeBackend : public Backend {
public:
    FakeBackend();
    Json info() override;
    bool screen_jpeg(char* buf, size_t cap, size_t& size, bool overlays, std::string& err) override;
    bool pad_set(const PadState& s, std::string& err) override;
    void pad_detach() override;
    bool pad_attached() override;
    bool pad_read(PadState& out, std::string& err) override;
    bool touch_set(const std::vector<TouchPoint>& pts, std::string& err) override;
    bool touch_read(std::vector<TouchPoint>& out, std::string& err) override;
    bool keys_set(uint64_t modifiers, const std::vector<uint8_t>& keys, std::string& err) override;
    void sleep_ms(int ms) override;
    uint64_t now_ms() override;
    bool process(ProcInfo& out, std::string& err) override;
    bool regions(std::vector<MemRegion>& out, std::string& err) override;
    bool read(uint64_t addr, void* buf, size_t n, std::string& err) override;
    bool write(uint64_t addr, const void* buf, size_t n, std::string& err) override;
    bool pause(bool paused, std::string& err) override;
    bool freeze(uint64_t addr, int width, uint64_t& value, std::string& err) override;
    bool unfreeze(uint64_t addr, std::string& err) override;
    bool frozen(std::vector<Frozen>& out, std::string& err) override;
    bool cheats(std::vector<Cheat>& out, std::string& err) override;
    bool cheat_add(const Cheat& c, bool master, uint32_t& id, std::string& err) override;
    bool cheat_toggle(uint32_t id, std::string& err) override;
    bool cheat_remove(uint32_t id, std::string& err) override;
    bool apps(std::vector<AppInfo>& out, std::string& err) override;
    bool running(uint64_t& program_id, uint64_t& pid, std::string& err) override;
    bool app_kill(std::string& err) override;
    // The HOME menu, as far as closing an app goes: HOME leaves the game
    // (the cursor on its icon) or goes back to it, X on the icon asks "Close
    // the software?" and A closes it. menu_says: the console tells what's on
    // the screen. app_stays: the app won't close. game_presses: what the
    // game itself was sent (X and A meant for the menu are a mistake).
    std::atomic<bool> menu_says{true}, app_stays{false}, game_front{true}, menu_elsewhere{false};
    std::atomic<bool> menu_stale{false};   // the console says "on the screen" whatever happens
    std::atomic<int> game_presses{0};
    int app_front(uint64_t) override { return !menu_says ? -1 : game_front || menu_stale ? 1 : 0; }
    // sleep_ms also takes real time: a millisecond for each of these.
    std::atomic<int> real_per_ms{0};
    std::atomic<uint64_t> alive_pid{0};   // the one that runs
    bool process_alive(uint64_t pid) override { return pid == alive_pid.load(); }
    // Processes /v1/agent/close ended.
    std::vector<uint64_t> stopped_pids;
    bool process_stop(uint64_t pid, std::string& err) override {
        (void)err;
        std::lock_guard<std::mutex> g(mu_);
        stopped_pids.push_back(pid);
        return true;
    }
    bool app_remove(uint64_t id, std::string& err) override;
    bool users(std::vector<UserInfo>& out, int& last, std::string& err) override;
    bool program_running(uint64_t program_id) override;
    bool program_start(uint64_t program_id, std::string& err) override;
    bool program_stop(uint64_t program_id) override;
    // Tests: what starting, stopping and asking about other programs does.
    std::function<bool(uint64_t, std::string&)> on_start;
    std::function<void(uint64_t)> on_stop;
    std::function<bool(uint64_t)> is_running;
    std::vector<Proc> procs;   // what runs, for the sysmodules' tests
    void processes(std::vector<Proc>& out) override { out = procs; }
    void memory_pools(std::vector<Pool>& out) override {
        out = {{"games", 3285ull << 20, 0}, {"applets", 507ull << 20, 131ull << 20}, {"system", 264ull << 20, 241ull << 20}};
    }

    // For tests.
    struct Event { uint64_t t; std::string what; };
    std::vector<Event> events();      // "pad A+B lx ly rx ry", "touch x,y", "keys mods k1,k2", "detach"
    void clear_events();
    void game_tick();                 // the game's health goes down by 7, its timer up by 1
    void set_player(std::vector<std::pair<uint64_t, PadState>> script);  // the player's pad over time
    // The player's finger over time (empty: lifted), from the same start as set_player.
    void set_player_touch(std::vector<std::pair<uint64_t, std::vector<TouchPoint>>> script);
    void set_screen(std::string jpg) { std::lock_guard<std::mutex> g(mu_); screen_ = std::move(jpg); }
    // The screen without the overlays, when it isn't the same: "" is refused,
    // as the console refuses some screens.
    void set_plain_screen(std::string jpg) { std::lock_guard<std::mutex> g(mu_); plain_ = std::move(jpg); plain_set_ = true; }
    // The console dropped the virtual controller: its handle is refused.
    std::atomic<bool> pad_dropped{false};
    // The user picker: open until A is pressed; it answers once it has been
    // up for a moment, as the console's does.
    void open_picker(bool open) { std::lock_guard<std::mutex> g(mu_); picker_ = open; picker_since_ = clock_; }
    // The heap the server sees (tests of its low-memory answer); unknown by default.
    void set_heap(size_t size, size_t free) { heap_size_ = size; heap_free_ = free; }
    bool heap(size_t& size, size_t& free, size_t& peak) override {
        if (!heap_size_) return false;
        size = heap_size_;
        free = heap_free_;
        peak = heap_size_ - heap_free_;
        return true;
    }
    // The system's free memory (-1: unknown) and the console's uptime (0:
    // the virtual clock), for the memory guard's tests.
    std::atomic<int64_t> sys_free{-1};
    std::atomic<uint64_t> uptime{0};
    bool system_memory(uint64_t& free) override {
        if (sys_free.load() < 0) return false;
        free = (uint64_t)sys_free.load();
        return true;
    }
    uint64_t uptime_ms() override { return uptime.load() ? uptime.load() : now_ms(); }
    // The console's firmware (0: any) and what this program takes (0 RAM:
    // not known), for tests.
    std::atomic<int> firmware{0};
    bool firmware_at_least(int major, int minor, int micro) override {
        return !firmware.load() || firmware.load() >= major * 10000 + minor * 100 + micro;
    }
    std::atomic<uint64_t> use_ram{0}, use_cpu{0};
    bool usage(uint64_t& ram, uint64_t& cpu, uint64_t& clock) override {
        if (!use_ram.load()) return false;
        ram = use_ram.load();
        cpu = use_cpu.load();
        clock = now_ms();
        return true;
    }
    std::atomic<uint64_t> chat_ram{0};
    uint64_t program_memory(uint64_t program_id) override { return program_running(program_id) ? chat_ram.load() : 0; }
    // The shared limits left (threads -1: unknown), for the guard's tests.
    std::atomic<int64_t> threads_left{-1};
    bool system_limits(Limits& left) override {
        if (threads_left.load() < 0) return false;
        left.threads = threads_left.load();
        left.events = 500;
        left.sessions = 500;
        return true;
    }
    // The dot on the screen: what it shows now, how often it was drawn and
    // let go of, and the error it fails with (set_dot_fail; "" shows it).
    std::atomic<int> dot_shown{0}, dot_draws{0}, dot_closes{0};
    void set_dot_fail(std::string e) { std::lock_guard<std::mutex> g(mu_); dot_fail_ = std::move(e); }
    bool dot(Dot d, std::string& err) override {
        std::lock_guard<std::mutex> g(mu_);
        if (!dot_fail_.empty() && d != Dot::off) { err = dot_fail_; return false; }
        dot_shown = (int)d;
        dot_draws++;
        return true;
    }
    void dot_close() override { dot_shown = 0; dot_closes++; }
    std::string dot_info() override { return "on"; }
    // accept(): the next fail_accepts fail with accept_errno, as on the
    // console once its network went down or came back (a listening socket
    // aborted: every accept fails); -1 fails them all until set to 0.
    std::atomic<int> fail_accepts{0}, accept_errno{ECONNABORTED}, accepts_failed{0};
    int accept_conn(int fd, sockaddr* peer, socklen_t* len) override {
        int n = fail_accepts.load();
        if (n != 0) {
            if (n > 0) fail_accepts--;
            accepts_failed++;
            errno = accept_errno.load();
            return -1;
        }
        return Backend::accept_conn(fd, peer, len);
    }
    static constexpr uint64_t kMain = 0x8000000, kHeap = 0x20000000;
    static constexpr uint64_t kHealth = kHeap + 0x1230, kTimer = kHeap + 0x2000, kSpeed = kHeap + 0x3004;

private:
    void log(const std::string& s);
    std::mutex mu_;
    uint64_t clock_ = 1000000;
    bool attached_ = false, running_ = true, paused_ = false;
    std::vector<uint8_t> main_, heap_;
    std::map<uint64_t, Frozen> frozen_;
    std::vector<Cheat> cheats_;
    uint32_t next_cheat_ = 1;
    std::vector<Event> events_;
    std::vector<std::pair<uint64_t, PadState>> player_;
    uint64_t player_t0_ = 0;
    std::vector<std::pair<uint64_t, std::vector<TouchPoint>>> player_touch_;
    std::vector<AppInfo> apps_;
    std::string plain_;
    bool plain_set_ = false;
    std::string screen_;
    bool picker_ = false;
    uint64_t picker_since_ = 0;
    uint64_t pad_was_ = 0;                  // the HOME menu's: what was down,
    bool asks_ = false, on_icon_ = true;    // whether it asks to close, and has its cursor on the game
    std::atomic<size_t> heap_size_{0}, heap_free_{0};
    std::string dot_fail_;
};

}  // namespace ocnxd
