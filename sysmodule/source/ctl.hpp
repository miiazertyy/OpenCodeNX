// ctl.hpp: the OpenCodeNX sysmodule (ocnxd in the code), console control.
//
// It is an Atmosphere sysmodule that gives the agent the console itself:
// screenshots, a virtual controller (buttons, sticks, touch, a keyboard),
// the running game's memory and cheats (through Atmosphere's dmnt:cht), and
// the installed apps. It serves a small JSON API over HTTP on 127.0.0.1 (and
// on the local network when asked), behind a token from
// /switch/OpenCodeNX/console-control.json.
//
// Everything here is portable C++: the Switch side is one Backend
// (backend_switch.cpp), and the host build runs the same server over a fake
// backend for tests (backend_fake.cpp).
#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <deque>
#include <functional>
#include <mutex>
#include <pthread.h>
#include <sys/socket.h>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "../../src/core/accept_health.hpp"
#include "../../src/core/json.hpp"
#include "frame_tap.hpp"

namespace ocnxd {

using oc::Json;

constexpr const char* kVersion = "1.0.0";
// The app build this sysmodule came with.
#if defined(OCNX_BUILD)
constexpr const char* kBuild = OCNX_BUILD;
#elif defined(APP_VERSION)
constexpr const char* kBuild = APP_VERSION;
#else
constexpr const char* kBuild = "";
#endif
constexpr int kDefaultPort = 4097;

// HID button bits, as the console numbers them.
enum : uint64_t {
    BTN_A = 1ull << 0, BTN_B = 1ull << 1, BTN_X = 1ull << 2, BTN_Y = 1ull << 3,
    BTN_LSTICK = 1ull << 4, BTN_RSTICK = 1ull << 5, BTN_L = 1ull << 6, BTN_R = 1ull << 7,
    BTN_ZL = 1ull << 8, BTN_ZR = 1ull << 9, BTN_PLUS = 1ull << 10, BTN_MINUS = 1ull << 11,
    BTN_LEFT = 1ull << 12, BTN_UP = 1ull << 13, BTN_RIGHT = 1ull << 14, BTN_DOWN = 1ull << 15,
    BTN_HOME = 1ull << 18, BTN_CAPTURE = 1ull << 19,
};

struct PadState {
    uint64_t buttons = 0;
    int32_t lx = 0, ly = 0, rx = 0, ry = 0;  // -32767..32767
    bool operator==(const PadState& o) const {
        return buttons == o.buttons && lx == o.lx && ly == o.ly && rx == o.rx && ry == o.ry;
    }
    bool operator!=(const PadState& o) const { return !(*this == o); }
};

struct TouchPoint { int32_t x = 0, y = 0; };  // 0..1279, 0..719

struct MemRegion {
    uint64_t base = 0, size = 0;
    uint32_t type = 0, perm = 0;  // perm: 1 read, 2 write, 4 execute
};

struct ProcInfo {
    uint64_t pid = 0, program_id = 0;
    uint8_t build_id[32] = {};
    uint64_t main_base = 0, main_size = 0, heap_base = 0, heap_size = 0;
    uint64_t alias_base = 0, alias_size = 0, aslr_base = 0, aslr_size = 0;
};

struct Cheat {
    uint32_t id = 0;
    bool enabled = false;
    std::string name;
    std::vector<uint32_t> opcodes;
};

struct Frozen { uint64_t address = 0, value = 0; int width = 0; };

struct AppInfo {
    uint64_t id = 0;
    std::string name, publisher, version;
};

struct UserInfo {
    std::string uid;    // 32 hex digits
    std::string name;   // the nickname
};

// The system's user picker ("Who will use this software?").
constexpr uint64_t kPlayerSelect = 0x0100000000001007ull;
// OpenCodeNX's chat agent: a program of its own (agentd/), started while the
// app is closed so the WebUI keeps working.
constexpr uint64_t kChatAgent = 0x420000000000C0DFull;

// The dot at the top right of the console's screen, as an iPhone shows one
// while its camera or microphone is on: orange while something controls the
// console (a browser's live controller, the agent's input steps), green
// while something only watches it (the live picture, screenshots).
enum class Dot { off = 0, watched = 1, controlled = 2 };
const char* dot_name(Dot d);   // "off", "watched", "controlled"
// Its picture: size x size pixels, RGBA4444 as the console's layers take
// them (red in the low nibble, straight alpha); transparent for off.
void dot_picture(Dot d, int size, std::vector<uint16_t>& px);
constexpr int kDotPx = 24;           // the dot's layer, in the screen's 1920x1080 units
constexpr int kDotMargin = 28;       // from the top and right edges
constexpr uint64_t kDotHoldMs = 3000;      // screenshots and a live session count this long after
constexpr uint64_t kDotInputMs = 10000;    // input steps: the agent looks and thinks between them
constexpr uint64_t kDotReleaseMs = 60000;  // off this long: its layer and memory go back
constexpr uint64_t kDotRetryMs = 10000;    // after it failed to show
constexpr uint64_t kDotAgainMs = 2000;     // while it's on, it's drawn again this often
constexpr uint64_t kDotBootMs = 90000;     // a layer made while the console starts is made again...
constexpr uint64_t kDotRemakeMs = 5000;    // ...this often, until one is made after that

// The screen's pictures are captured into one buffer, set aside for good.
// Taken from the heap for each picture, 512 KB in one piece soon couldn't
// be found (requests, the dot and the browsers cut the heap up, and the live
// view held a second one), and screenshots failed until a restart. One
// picture at a time; a screenshot goes ahead of the live view's next one.
class PictureBuffer {
public:
    static constexpr size_t kSize = 0x80000;
    PictureBuffer(bool live, int ms);   // waits up to ms for it
    ~PictureBuffer();
    PictureBuffer(const PictureBuffer&) = delete;
    PictureBuffer& operator=(const PictureBuffer&) = delete;
    explicit operator bool() const { return mine_; }
    char* data() const;
    static bool wanted();   // a screenshot waits for it

private:
    bool mine_ = false;
};

// What the console does. Every call returns false and sets err on failure.
class Backend {
public:
    virtual ~Backend() {}
    virtual Json info() = 0;  // firmware, Atmosphere, what works
    // The screen as a JPEG picture, into the caller's buffer (cap bytes:
    // the console's capture needs 512 KB, PictureBuffer).
    virtual bool screen_jpeg(char* buf, size_t cap, size_t& size, bool overlays, std::string& err) = 0;

    // The virtual controller. pad_set attaches it on first use.
    virtual bool pad_set(const PadState& s, std::string& err) = 0;
    virtual void pad_detach() = 0;
    virtual bool pad_attached() = 0;
    // The player's own controller (handheld or player 1), for recording.
    virtual bool pad_read(PadState& out, std::string& err) = 0;
    virtual bool touch_set(const std::vector<TouchPoint>& pts, std::string& err) = 0;  // empty: lift
    // The touch screen as the player touches it now (empty: not touched), for recording.
    virtual bool touch_read(std::vector<TouchPoint>& out, std::string& err) = 0;
    virtual bool keys_set(uint64_t modifiers, const std::vector<uint8_t>& keys, std::string& err) = 0;
    virtual void sleep_ms(int ms) = 0;
    virtual uint64_t now_ms() = 0;

    // The running game, through dmnt:cht.
    virtual bool process(ProcInfo& out, std::string& err) = 0;
    virtual bool regions(std::vector<MemRegion>& out, std::string& err) = 0;
    virtual bool read(uint64_t addr, void* buf, size_t n, std::string& err) = 0;
    virtual bool write(uint64_t addr, const void* buf, size_t n, std::string& err) = 0;
    virtual bool pause(bool paused, std::string& err) = 0;
    virtual bool freeze(uint64_t addr, int width, uint64_t& value, std::string& err) = 0;
    virtual bool unfreeze(uint64_t addr, std::string& err) = 0;
    virtual bool frozen(std::vector<Frozen>& out, std::string& err) = 0;
    virtual bool cheats(std::vector<Cheat>& out, std::string& err) = 0;
    virtual bool cheat_add(const Cheat& c, bool master, uint32_t& id, std::string& err) = 0;
    virtual bool cheat_toggle(uint32_t id, std::string& err) = 0;
    virtual bool cheat_remove(uint32_t id, std::string& err) = 0;

    // Apps.
    virtual bool apps(std::vector<AppInfo>& out, std::string& err) = 0;
    virtual bool running(uint64_t& program_id, uint64_t& pid, std::string& err) = 0;  // 0: none
    // Ends the running game or app at once (Server::close_app closes it the
    // normal way): it can't save, and the console says an error occurred.
    virtual bool app_kill(std::string& err) = 0;
    // Whether that game or app is the one on the screen: 1, 0 (it waits
    // behind the HOME menu), or -1 when the console doesn't say.
    virtual int app_front(uint64_t program_id) { (void)program_id; return -1; }
    virtual bool app_remove(uint64_t id, std::string& err) = 0;
    // The console's users, in the order the user picker shows them; last:
    // the one who played last (-1 when unknown).
    virtual bool users(std::vector<UserInfo>& out, int& last, std::string& err) = 0;
    // Whether a program (a system applet, a game) is running now.
    virtual bool program_running(uint64_t program_id) = 0;
    // Starting and stopping a program of the console (the chat agent).
    virtual bool program_start(uint64_t program_id, std::string& err) = 0;
    virtual bool program_stop(uint64_t program_id) = 0;
    // Ends one process (OpenCodeNX paused behind the HOME menu, which holds
    // its port and answers nothing).
    virtual bool process_stop(uint64_t pid, std::string& err) { (void)pid; err = "closing a program isn't possible here"; return false; }
    // Whether that process runs (true where it isn't known).
    virtual bool process_alive(uint64_t pid) { (void)pid; return true; }
    // The sysmodule's own heap, so a request that would run it out is turned
    // away instead of crashing the console. False where it isn't known.
    // peak is the most of it ever taken from the system (what INNER_HEAP_SIZE
    // has to cover).
    virtual bool heap(size_t& size, size_t& free, size_t& peak) { (void)size; (void)free; (void)peak; return false; }
    // What the system's memory pool has free, which every sysmodule shares
    // (false: unknown). At 0, system services and Atmosphere's own fatal
    // handler fail, and the console crashes.
    virtual bool system_memory(uint64_t& free) { (void)free; return false; }
    // The processes that run now, with the RAM each takes (0: not known).
    struct Proc { uint64_t program_id = 0, pid = 0, memory = 0; };
    virtual void processes(std::vector<Proc>& out) { out.clear(); }
    // The console's memory, as its system shares it out: games, applets, the
    // system and its sysmodules.
    struct Pool { const char* name; uint64_t total, used; };
    virtual void memory_pools(std::vector<Pool>& out) { out.clear(); }
    // What is left of the limits every system program shares besides memory
    // (-1: unknown). When threads run out, Atmosphere's fatal handler can't
    // start its own and the console crashes ("limit reached").
    struct Limits { int64_t threads = -1, events = -1, sessions = -1; };
    virtual bool system_limits(Limits& left) { (void)left; return false; }
    // How long the console has been on (on the Switch, its clock).
    virtual uint64_t uptime_ms() { return now_ms(); }

    // The running game's video as the console records it (grc:d): H.264 in
    // Annex B form. video_open starts the stream; begun_path is where to
    // remember having started it (the system allows that once per boot).
    // video_read waits for the next piece, without end while no game
    // records video, so only the video thread calls it.
    virtual bool video_open(const std::string& begun_path, std::string& err) {
        (void)begun_path;
        err = "this console has no game video stream";
        return false;
    }
    virtual bool video_read(char* buf, size_t cap, size_t& size, uint64_t& ts, std::string& err) {
        (void)buf; (void)cap; (void)size; (void)ts;
        err = "this console has no game video stream";
        return false;
    }

    // The dot on the screen (Dot): shows it in that colour, or clears it
    // (off). dot_close lets go of what showing it took (its layer and memory).
    virtual bool dot(Dot d, std::string& err) { (void)d; (void)err; return true; }
    virtual void dot_close() {}
    // How its layer was made (the display's size, what didn't work), for the log.
    virtual std::string dot_info() { return ""; }

    // The calling thread answers a request (true) or works on something long
    // (false). libnx starts threads at the lowest priority there is, and on
    // the one core the system's programs share, anything busier (an overlay
    // drawing, the chat agent) then kept requests waiting for seconds.
    virtual void prompt_thread(bool on) { (void)on; }

    // accept() on a listening socket (the tests make it fail).
    virtual int accept_conn(int fd, sockaddr* peer, socklen_t* len) { return ::accept(fd, peer, len); }
};

// The screen into buf. A capture that fails (the console refuses some
// screens, 2206-0112) or, with look, shows one flat colour is tried on the
// other stack of layers, with or without the overlays.
bool take_picture(Backend& be, char* buf, size_t cap, size_t& n, bool overlays, bool look, std::string& err);
bool jpeg_is_flat(const char* p, size_t n);

// The NAL units of H.264 in Annex B form: each(type, start, end), the unit
// without its start code.
void nal_units(const char* p, size_t n, const std::function<void(int, size_t, size_t)>& each);

// The system memory the sysmodule leaves (Server::memory_step): under
// kChatStopBelow free, the chat agent is stopped. The sysmodule doesn't
// start under kQuitBelow. Once running, its own memory is fixed (a static
// heap), so it never takes more: it ends only in an emergency, under
// kEmergencyBelow for kEmergencyChecks checks in a row, giving its ~2 MB
// back. Only the chat agent grows.
constexpr uint64_t kChatStopBelow = 6ull << 20, kQuitBelow = 3ull << 20, kEmergencyBelow = 1ull << 20;
constexpr int kEmergencyChecks = 5;
// The other shared limits: the chat agent starts only with kStartLeft of
// each left (threads, events, IPC sessions), and is stopped under kStopLeft.
// It needs about 4 threads at rest, and makes no thread of its own that
// would leave fewer than 8 (platform_switch.cpp): a console with many
// sysmodules has only 25 or so left at the HOME menu.
constexpr int64_t kStartLeft = 12, kStopLeft = 4;
// Started at boot (the console on for under kBootMs) kBootTries times in a
// row without then running kHealthyMs: it turns itself off (no boot2.flag),
// so a console that crashes as it starts doesn't crash at every start.
constexpr uint64_t kBootMs = 120000, kHealthyMs = 180000;
constexpr int kBootTries = 3;

// ---- input sequences (ctl_input.cpp) ----

bool button_bit(const std::string& name, uint64_t& bit);
std::string button_names(uint64_t buttons);  // "A+ZR"
// HID keyboard usage for a character, and whether it needs Shift.
bool key_for_char(uint32_t ch, uint8_t& key, bool& shift);
bool key_for_name(const std::string& name, uint8_t& key);

// The text of one member of a JSON object (empty when it has none), and the
// text of each element of a JSON list, found without building them. False
// when the text isn't an object or a list.
bool json_member(std::string_view obj, std::string_view key, std::string_view& value);
bool json_items(std::string_view list, std::string& err, const std::function<bool(std::string_view, size_t)>& each);
// How deeply the text nests lists and objects.
int json_depth(std::string_view text);

// The virtual controller is plugged in only while someone uses it: from the
// first button or stick move (touches and typing don't need it) until
// everyone who used it is done. Who that is, and how long it waits for their
// next input:
constexpr const char* kLiveUser = "live";   // the browser at the live controller
constexpr const char* kPickUser = "pick";   // the user picker being answered
constexpr const char* kMacroUser = "macro"; // a macro played from the overlay
constexpr const char* kCloseUser = "close"; // a game or app being closed
constexpr int kKeepSessionMs = 180000;      // an agent's session, thinking between its moves (its turn's end unplugs it at once)
constexpr int kKeepLiveMs = 60000;          // the browser, while its page is open
constexpr int kKeepOtherMs = 10000;         // a request that doesn't say who it is
constexpr int kKeepLeavingMs = 3000;        // the browser's page closed (or its connection blinked)
constexpr int kKeepElsewhereMs = 30000;     // the session does something else, or waits for the user
constexpr int kKeepAskedMs = 600000;        // it asked for it to stay between turns

class Input {
public:
    explicit Input(Backend& be) : be_(be) {}
    // Who asks: a session's id, kLiveUser, kPickUser, or "" (nobody said).
    // keep_ms: how long the controller stays after this (-1: as above).
    struct By {
        std::string who;
        int keep_ms = -1;
    };
    // Runs steps (see the README for the step forms). Fails on a bad step
    // before anything is pressed.
    bool run(const Json& steps, Json& report, std::string& err, const By& by);
    // The same from the text of the steps list, one step built at a time, so
    // a long recording stays text instead of a tree many times its size.
    bool run_text(std::string_view steps, Json& report, std::string& err, const By& by);
    bool check(const Json& steps, std::string& err, int depth = 0);
    void release();  // everything up, and the controller unplugged, whoever used it
    void cancel() { cancel_ = true; }
    // Plugs it in now, and keeps it in between turns, until done(who, true)
    // or ms after who's last input.
    bool plug(const std::string& who, int ms, std::string& err);
    // who does something else: it stays ms more at most.
    void leave(const std::string& who, int ms);
    // who is done with it: its steps stop, what it held is let go, and the
    // controller is unplugged unless someone else uses it (or, without off,
    // who asked for it to stay).
    void done(const std::string& who, bool off);
    // The game or app on the screen changed: it stays only for who used it
    // just now (starting that app, say).
    void app_changed();
    // Lets go of what nobody holds any more, and unplugs it once nobody
    // uses it. serve() calls it all the time.
    void settle();
    std::string users();   // "the agent, the browser"; "" when nobody
    std::function<void(const std::string&)> note;   // plugged in, unplugged: for the log
    // Records the player's controller for ms milliseconds, as "set"/"wait"
    // steps, appended to out as the text of a JSON list.
    bool record(int ms, std::string& out, std::string& err);
    // The live controller: a browser's buttons, sticks, finger and keys as
    // they change. It takes over from steps that are running (they stop).
    bool live_pad(const PadState& p, std::string& err);
    bool live_touch(bool down, TouchPoint t, std::string& err);
    bool live_keys(uint64_t modifiers, const std::vector<uint8_t>& keys, std::string& err);
    void live_up();   // everything the live controller holds is let go
    bool live_held();  // something is down
    bool busy() const { return busy_; }   // steps are running

private:
    struct Use {
        std::string who;
        uint64_t until = 0, seen = 0;   // seen: its last input
        bool asked = false;             // plug(): stays between turns
    };
    std::unique_lock<std::mutex> take();   // run_mu_, stopping running steps
    bool keys_down_ = false;
    bool check_one(const Json& s, size_t i, std::string& err, int depth);
    bool play(const std::function<bool(const std::function<bool(const Json&, size_t)>&)>& items, Json& report,
              std::string& err, const By& by);
    bool step(const Json& s, std::string& err, int depth);
    bool wait(int ms);
    bool apply(std::string& err);
    bool pad_send(std::string& err);   // pad_ to the console, on a new controller when it dropped the last one
    void use(const std::string& who, int ms);
    bool down() const { return pad_ != PadState() || touching_; }
    void let_go();                   // run_mu_ held: buttons, sticks and finger up
    bool holds(const Use& u) const;  // run_mu_ held: a button it holds keeps it in use
    Backend& be_;
    std::mutex run_mu_;
    std::atomic<bool> cancel_{false};
    PadState pad_;
    bool touching_ = false;   // a "set" step's touch is down
    std::string by_;          // who pressed last (run_mu_)
    std::mutex use_mu_;       // after run_mu_
    std::vector<Use> uses_;
    std::string running_;     // whose steps run, while busy_
    std::string why_;         // why the last one stopped using it
    int64_t elapsed_ = 0;
    int pressed_ = 0;
    std::atomic<bool> busy_{false};
};

// ---- memory (ctl_memory.cpp) ----

enum class VType { U8, S8, U16, S16, U32, S32, U64, S64, F32, F64 };
bool vtype_parse(const std::string& s, VType& t);
const char* vtype_name(VType t);
int vtype_size(VType t);
bool value_encode(VType t, const Json& v, uint64_t& raw, std::string& err);
Json value_decode(VType t, uint64_t raw);

// "main+0x1234", "[heap+0x10]+0x8", "0x80000000": resolved against the
// process's regions; [x] reads a pointer at x.
bool address_eval(Backend& be, const ProcInfo& p, const std::string& expr, uint64_t& out, std::string& err);

class Search {
public:
    Search(Backend& be, std::string dir) : be_(be), dir_(std::move(dir)) {}
    // cmp: eq ne gt lt ge le (with value), changed unchanged increased
    // decreased (against the previous values), unknown (a first search that
    // keeps every value).
    bool start(VType t, const std::string& cmp, const Json& value, const std::string& where, Json& out, std::string& err);
    bool next(const std::string& cmp, const Json& value, Json& out, std::string& err);
    bool results(size_t offset, size_t limit, Json& out, std::string& err);
    void clear();
    Json state();

private:
    bool scan_ranges(const std::string& where, std::vector<MemRegion>& out, std::string& err);
    Backend& be_;
    std::string dir_;
    std::mutex mu_;
    bool active_ = false, snapshot_ = false;
    VType type_ = VType::U32;
    uint64_t count_ = 0, pid_ = 0;
    std::vector<MemRegion> snap_ranges_;
};

// Atmosphere's cheat text: "[Name]" or "{Master}" then 8-digit hex words.
bool cheats_parse(const std::string& text, std::vector<Cheat>& out, std::vector<bool>& master, std::string& err);
std::string cheats_format(const std::vector<Cheat>& cs);
std::string build_id_hex(const ProcInfo& p);  // first 8 bytes, as Atmosphere names cheat files

// ---- the server (ctl_server.cpp) ----

struct Config {
    std::string token;
    int port = kDefaultPort;
    bool lan = false;
    // The app's Web UI port: while the app is closed the sysmodule answers
    // there (ctl_web.cpp), so a browser keeps one address. 0: off.
    int web_port = 0;
    bool web_open = false;   // the app signs no one in (no password, no pairing)
    bool web_agent = true;   // the chat agent answers there while the app is closed
    std::string frame_tap = kFrameTapAddress;   // Switch Frame Tap's stream (frame_tap.hpp)
};
bool config_load(const std::string& path, Config& out);

class Server {
public:
    // data_dir: /switch/OpenCodeNX (console-control.json, sysmodule/ for search files).
    Server(Backend& be, std::string data_dir, std::string sd_root = "");
    ~Server();
    // Listens on cfg.port (127.0.0.1, or every address with lan) and serves
    // until stop(). Returns false if it can't listen.
    bool listen(const Config& cfg, std::string& err);
    void serve();  // runs until stop()
    void stop();
    // The sysmodule's whole life: waits until config_path has a token,
    // listens, follows changes to it (port, lan, token, "enabled": false),
    // and serves until stop().
    void run(const std::string& config_path);
    // A line logged after "started" (main.cpp: the socket buffers it got).
    void set_note_on_start(const std::string& line) { start_note_ = line; }
    int port() const { return port_; }
    // One request, for tests and for the app's own proxy.
    void handle(const std::string& method, const std::string& path, const std::string& query,
                std::string_view body, int& status, std::string& type, std::string& out);
    bool authorized(const std::string& auth_header, const std::string& query);
    void set_token(const std::string& t) { std::lock_guard<std::mutex> g(cfg_mu_); cfg_.token = t; }

    // The Web UI's port, when the sysmodule holds it (tests).
    bool web_listening() const { return web_fd_ >= 0; }

private:
    void connection(int fd, bool web);
    // The live controller and picture (ctl_live.cpp): a WebSocket each,
    // /v1/live (buttons, sticks, touches and keys as they change) and
    // /v1/live/video (the screen as it changes). One of each at a time: a
    // new one takes over and the old one is closed.
    void live(int fd, const std::string& ws_key, bool video, const std::string& query);
    // The report for help (src/core/report.hpp): written to
    // <data>/logs/report.zip and sent from there a piece at a time, never
    // whole in memory (GET /v1/report.zip, /console/v1/report.zip on the Web
    // UI's port).
    void send_report(int fd);
    void send_screen(int fd, const std::string& query);   // GET /v1/screen.jpg
    bool web_taken(int port, uint64_t now);
    std::string report_info();
    std::mutex report_mu_;
    void live_input(int fd);
    void live_video(int fd, const std::string& query);
    struct LiveOut;   // what live_video sends (ctl_live.cpp)
    struct Open;      // a live session, for the dot (ctl_live.cpp)
    void video_from_recorder(LiveOut& o, uint32_t gen, bool h264);
    void video_from_tap(LiveOut& o, uint32_t gen);
    std::atomic<uint32_t> live_gen_{0}, video_gen_{0};
    // The dot on the console's screen (Dot): what holds it on now (live
    // sessions open), and until when what happened last keeps it on.
    std::atomic<int> live_video_open_{0};
    std::atomic<uint64_t> ctl_until_{0}, look_until_{0};
    std::atomic<int> dot_{0};
    uint64_t dot_off_since_ = 0, dot_retry_ = 0;
    bool dot_layer_ = false;   // the backend holds the dot's layer
    // When that layer was made, whether the console was still starting then,
    // and whether what the screen shows changed since (another app, a wake
    // from sleep): the display may not show such a layer any more, though
    // nothing fails, so it's made again.
    uint64_t dot_made_ = 0, dot_drawn_ = 0;
    bool dot_early_ = false, dot_stale_ = false;
    std::string dot_info_;
    std::mutex dot_mu_;
    std::string dot_err_;
    void controlled() { ctl_until_ = be_.now_ms() + kDotInputMs; }
    void looked() { look_until_ = be_.now_ms() + kDotHoldMs; }
    // The game's video (grc:d), read by a thread of its own while someone
    // watches it: frames wait in vid_q_ for the live picture to send them.
    struct VFrame { std::string data; uint64_t ts = 0; bool key = false, params = false; };
    void video_reader();
    bool video_watch(bool on);   // false: the thread couldn't start
    std::mutex vid_mu_;
    std::condition_variable vid_cv_;
    pthread_t vid_thread_{};
    bool vid_started_ = false, vid_quit_ = false, vid_live_ = false, vid_need_key_ = true;
    std::atomic<bool> vid_exited_{false};
    int vid_watchers_ = 0;
    std::deque<VFrame> vid_q_;
    size_t vid_q_bytes_ = 0;
    uint64_t vid_last_ms_ = 0;
    std::string vid_err_, vid_params_;   // the last error; SPS and PPS, in Annex B form
    void note_heap(bool start);   // logs the heap's high-water mark when it rises
    std::atomic<size_t> heap_logged_{0};
    // A request on the Web UI's port, while the app is closed.
    void web(const std::string& method, const std::string& path, const std::string& query, std::string_view body,
             const std::string& auth, int& status, std::string& type, std::string& out);
    bool device_allowed(const std::string& token);
    void web_step();   // binds, keeps or lets go of the Web UI's port
    // After the app starts a game for the agent, the app itself is gone, so
    // the user picker the game opens would wait for someone. Armed by POST
    // /v1/apps/pick_user, this picks the user with the virtual controller.
public:
    void pick_step();   // serve() calls it; public for tests
    void dot_step();    // the same, for the dot on the screen
    void through_step();   // the same: the overlay takes the controller back 2 s after the last input
private:
    // OpenCodeNX's overlay takes the controller from the game while its
    // panel is open. The agent's presses, sticks, touches and keys still go
    // to the game behind it: the overlay lets go of the controller while
    // they come (and only shows what happens), then takes it back. It says
    // how it is every half second (GET /v1/overlay?state=: 0 hidden, 1 it
    // holds the controller, 2 it let go) and hears whether to let go.
    // through() comes before input: it waits (2 s at most) for the overlay
    // to let go, or, for input meant for the overlay, to take it back.
    void through(bool to_overlay);
    // Closes the running game or app as a person does (HOME, X, Close), so
    // it gets to save and quit by itself.
    bool close_app(std::string& err);
    std::mutex close_mu_;
    // The other sysmodules (ctl_sysmods.cpp).
    bool sysmodules(bool all, Json& res, std::string& err);
    std::string sysmodules_text();   // the ones that run, the most RAM first
    bool sysmodule_set(uint64_t id, bool on, Json& res, std::string& err);
    // The same for an OpenCodeNX that answers nothing, on a thread of its
    // own (the overlay that asked goes on polling); its process is ended if
    // that doesn't work.
    void close_stuck(uint64_t pid);
    pthread_t close_th_{};
    bool close_th_on_ = false;
    std::atomic<bool> close_busy_{false};
    std::mutex ovl_mu_;
    std::condition_variable ovl_cv_;
    int ovl_state_ = 0;
    uint64_t ovl_seen_ = 0, through_last_ = 0;
    bool through_ = false;
    struct Pick {
        uint64_t until = 0, seen = 0, next = 0;
        int target = 0, count = 1, tries = 0;
        std::string name;
    };
    std::mutex pick_mu_;
    Pick pick_;
    std::atomic<int> web_fd_{-1};
    int web_bound_port_ = 0;
    std::atomic<bool> web_release_{false};
    std::atomic<uint64_t> web_held_until_{0};
    std::atomic<uint64_t> web_tried_{0};
    // Listening sockets that stopped working (src/core/accept_health.hpp):
    // [0] the control port, [1] the Web UI's. One closed after accept()
    // kept failing is opened again at *_reopen_at_ (real_ms()).
    oc::AcceptHealth accept_health_[2];
    uint64_t ctl_reopen_at_ = 0, web_reopen_at_ = 0;
    int ctl_reopen_errno_ = 0;
    bool web_reopening_ = false;
    // A listening socket on the port (on every address, or 127.0.0.1 only),
    // or -1 with err.
    static int open_listener(int port, bool any, int backlog, std::string& err);
    std::mutex dev_mu_;
    int64_t dev_mtime_ = -3;
    std::vector<std::string> dev_hashes_;
    // A fixed set of threads serves the connections. A thread per connection
    // leaked on the console (libnx frees a thread only when it is joined), and
    // each leaked thread counted against the system's thread limit, which
    // every system module shares: past it, the system's own fatal handler
    // couldn't start and the console stopped with an Atmosphere error.
    void start_workers();
    void worker();
    // The serving loop keeps a connection until its request starts, so a
    // browser's spare connections (opened ahead, often never used) hold no
    // thread; and after the answer it reads what the browser still sends
    // until it closes, since closing a socket with unread data resets the
    // connection and the browser drops the answer ("connection reset").
    struct Held { int fd; bool web, closing; uint64_t since; };
    std::vector<Held> held_;           // the serving loop's own
    std::mutex closing_mu_;
    std::vector<int> closing_in_;      // answered by a worker, to be drained
    void done_with(int fd);            // a worker hands an answered connection back
    void reject(int fd, int status);
    // A short log (logs/sysmodule.log), for reports.
    void note(const std::string& line);
    std::mutex note_mu_;
    std::string note_last_;
    int note_repeats_ = 0;
    int web_bind_errno_ = -1;
    // After it takes the port: whether whoever had it was ended without a
    // word in the middle of a task (resume-live.json), looked at every 2 s
    // for a minute.
    bool take_live_note();
    uint64_t live_until_ = 0, live_checked_ = 0;
    std::mutex q_mu_;
    std::condition_variable q_cv_;
    std::deque<std::pair<int, bool>> queue_;   // fd, on the Web UI's port
    std::vector<pthread_t> workers_;
    bool quit_ = false;
    bool proc(ProcInfo& p, std::string& err);
    Backend& be_;
    std::string data_dir_, sd_root_;
    Input input_;
    Search search_;
    std::mutex cfg_mu_;
    Config cfg_;
    int listen_fd_ = -1, port_ = 0;
    std::atomic<bool> stop_{false}, relisten_{false};
    std::string config_path_;
    int64_t config_mtime_ = -1;
    bool reload_config();
    // OpenCodeNX servers that control this console (an agent on a PC, or the
    // app itself) and tell it where they are, for the in-game overlay.
    // kind: "app" or "chat"; pid: its process, when it said; pauses: it
    // stops behind the HOME menu (OpenCodeNX started from the album).
    struct Agent { std::string url, token, name, kind; uint64_t seen = 0, pid = 0; bool pauses = false; };
    // Set when /v1/agent/close ended OpenCodeNX: the chat agent starts once
    // the sysmodule has the WebUI's port again (web_step).
    std::atomic<bool> wake_after_close_{false};
    std::mutex agents_mu_;
    std::vector<Agent> agents_;
    // OpenCodeNX (or its chat agent) running on another port than the Web
    // UI's, because that one was taken: its port, or 0. Checked by
    // connecting, at most every 2 s.
    int moved_port();
    // The chat agent: started when a browser asks for the WebUI while the
    // app is closed, stopped when the app opens (it has the port then).
    void wake_agent();
    bool stop_agent();                 // true: it isn't running (any more)
    std::string agent_state();         // "", "starting", or why it didn't start
    Json status_json();                // GET /v1/status
    std::mutex agent_mu_;
    uint64_t agent_started_ = 0, agent_retry_ = 0;
    uint64_t agent_orphan_since_ = 0;   // the agent alive with the port back here: since when
    std::string agent_error_;
    std::mutex moved_mu_;
    uint64_t moved_at_ = 0;
    int moved_ = 0;
    std::string start_note_;
    // The memory guard (see kChatStopBelow).
public:
    bool memory_step(bool force = false);   // false: the sysmodule ends; serve() calls it once a second (force: now, for tests)
private:
    bool boot_guard();    // false: it turned itself off
    void reason_file(const std::string& name, const std::string& text);
    uint64_t mem_checked_ = 0, guard_since_ = 0;
    bool guard_armed_ = false, mem_started_ = false;
    int mem_low_checks_ = 0;
    uint64_t limits_logged_ = 0;
    int low_logged_ = 0;         // how low the free memory was in the log's last line (memory_low)
    bool mods_logged_ = false;   // the sysmodules' RAM is in the log
    uint64_t app_pid_ = 0;
    bool app_seen_ = false;
    std::string limits_short_;   // which limit is short, or empty
    std::string limits_text(const Backend::Limits& l);
    std::atomic<bool> low_memory_{false};
    std::atomic<int> conns_{0};
    std::atomic<int> ctl_logged_{0}, ctl_answered_{0};   // the control port's connections logged so far
    uint64_t started_ = 0;
};

// ctl_web.cpp
std::string sha256_hex(const std::string& s);
// ctl_live.cpp: a WebSocket's Sec-WebSocket-Accept for its key (RFC 6455).
std::string ws_accept(const std::string& key);
// ctl_server.cpp: a query string's value for key ("" when it has none).
std::string query_param(const std::string& query, const std::string& key);
const char* web_page();
std::string moved_page(int port);   // sends the browser to OpenCodeNX on that port

// The fake console for host tests (backend_fake.cpp).
Backend* fake_backend();

}  // namespace ocnxd
