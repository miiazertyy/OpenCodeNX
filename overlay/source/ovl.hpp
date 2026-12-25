// ovl.hpp: OpenCodeNX's in-game overlay.
//
// An overlay for nx-ovlloader (the Tesla menu or Ultrahand loads it): a
// panel on the left of the screen, over the running game, that chats with
// the agent that controls the console (the app, the chat agent the
// sysmodule starts while the app is closed, or an OpenCodeNX on a PC): its
// sessions, its permission prompts and its questions. The game's cheats,
// frozen values, macros and the agent's tasks are in the app and the WebUI:
// the overlay stays small, as it shares the console's memory with the game.
//
// Everything here is portable C++ drawn into a plain RGBA buffer, so host
// tests can run it against a pretend console and look at the pictures. The
// Switch side (main.cpp) only puts the buffer on a layer over the game and
// reads the controller.
#pragma once

#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "../../src/core/json.hpp"
#include "../../src/core/keyboard.hpp"
#include "../../src/core/ttf.hpp"

namespace ovl {

using oc::Json;

constexpr int kWidth = 448, kHeight = 720;   // the panel, as Tesla overlays have it

// ── Drawing ──
// Pixels are RGBA4444 as the console's layer takes them (red in the low
// nibble), straight alpha; colours given to the canvas are 0xAARRGGBB.
// The canvas draws into its own buffer, or straight into the layer's.
enum class Icon { Chat, Plus, Model, Terminal, Frozen, Play, Record, Warn, Ask, Back, Right, Down, Check, Cross, Send, Globe,
                  Shift, Caps, Delete, Enter, Card, Open, Stop, Power };

struct Canvas : oc::MaskTarget {
    int w = 0, h = 0, pitch = 0;   // pitch in pixels
    uint16_t* px = nullptr;
    Canvas(int w_, int h_) : w(w_), h(h_), pitch(w_), own_((size_t)w_ * h_, 0) { px = own_.data(); }
    Canvas(uint16_t* buf, int w_, int h_, int pitch_) : w(w_), h(h_), pitch(pitch_), px(buf) {}
    // Rows outside [clip_top, clip_bottom) are left as they are (a list
    // that scrolls draws its lines cut at its edges).
    int clip_top = 0, clip_bottom = 1 << 30;
    void clear(uint32_t c);
    void fill(int x, int y, int w, int h, uint32_t c);   // blends by c's alpha
    void frame(int x, int y, int w, int h, uint32_t c, int t = 1);
    // An 8-bit coverage mask (a glyph) in colour c.
    void mask(int x, int y, const uint8_t* m, int mw, int mh, uint32_t c) override;
    // A line icon, size x size pixels.
    void icon(Icon i, int x, int y, int size, uint32_t c);
    unsigned alpha(int x, int y) const { return (px[(size_t)y * pitch + x] >> 12) * 17; }
    // A PNG of the canvas (for tests).
    std::string png() const;

private:
    std::vector<uint16_t> own_;
};

// ── Text, from TrueType fonts (the console's system fonts) ──
using Font = oc::TtfFont;

// A QR code's modules for text (n x n, 1 dark), n = 0 when it doesn't fit
// (213 bytes at most); force_mask (0-7) is for tests (ovl_qr.cpp).
std::vector<uint8_t> qr_modules(const std::string& text, int& n, int force_mask = -1);

// Next code point of UTF-8 text at i (advances i).
uint32_t utf8_next(const std::string& s, size_t& i);

// ── The controller ──
enum : uint64_t {
    K_A = 1ull << 0, K_B = 1ull << 1, K_X = 1ull << 2, K_Y = 1ull << 3,
    K_LSTICK = 1ull << 4, K_RSTICK = 1ull << 5, K_L = 1ull << 6, K_R = 1ull << 7,
    K_ZL = 1ull << 8, K_ZR = 1ull << 9, K_PLUS = 1ull << 10, K_MINUS = 1ull << 11,
    K_LEFT = 1ull << 12, K_UP = 1ull << 13, K_RIGHT = 1ull << 14, K_DOWN = 1ull << 15,
};

struct Input {
    uint64_t down = 0;   // pressed this frame (with repeats for held directions)
    uint64_t held = 0;
    int rstick_y = 0;    // -32767..32767, up is positive
    bool tap = false;    // a touch ended where it started, at tx, ty (panel pixels)
    int tx = 0, ty = 0;
    bool touching = false;   // a finger on the screen now, at touch_x, touch_y (it drags the chat)
    int touch_x = 0, touch_y = 0;
    uint32_t finger = 0;     // which finger that is (another one takes over when it lifts)
};

// ── HTTP/1.1 over plain sockets (ocnxd and the agent are on the console or
// the local network) ──
struct Reply {
    int status = 0;
    std::string body, error;
    std::string detail;   // how it failed, for the overlay's log ("connecting: refused", "got 512 bytes, then nothing")
    int ms = 0;           // how long it took
    size_t bytes = 0;     // the answer's body, as it came
    uint64_t hash = 0;    // of the body: the same again changes nothing on the screen
    Json json;
    bool ok() const { return status >= 200 && status < 300; }
};
Reply http(const std::string& method, const std::string& url, const std::string& body,
           const std::string& bearer, int timeout_ms);

// ── Where things are ──
struct Env {
    std::string sd;                  // the SD card's root ("sdmc:" on the console, a folder in tests)
    std::string ocnxd = "";          // http://127.0.0.1:PORT (read from the config when empty)
    std::string ocnxd_token;
    std::string combo = "L+DDOWN+RS";
    bool sync = false;               // tests: run requests on the calling thread
    // The console's address on the network ("" offline), for the WebUI's
    // address at the top right; main.cpp asks nifm.
    std::function<std::string()> local_ip;
    // The date and time in ms (0: unknown), for how old a session is, and
    // the console's language ("fr"), for the keyboard's first layout.
    std::function<int64_t()> wall_ms;
    std::string language;
    // Called on each of the overlay's threads as it starts (disk: the one
    // that reads the SD card): main.cpp sets their priority.
    std::function<void(bool disk)> on_thread;
    // What the overlay takes: its memory, and its threads' processor time
    // with the clock in the same unit (main.cpp; none in tests).
    std::function<bool(uint64_t& ram, uint64_t& cpu, uint64_t& clock)> usage;
    // Console control runs on firmware 23.0.1 or later: older, the overlay
    // only says so.
    bool firmware_ok = true;
    int timeout_ms = 8000;           // a request without an answer by then failed
};

// ── The overlay ──
class App {
public:
    explicit App(Env env, Font& font);
    ~App();
    // One frame: input, then results of requests that finished.
    void tick(const Input& in, uint64_t now_ms);
    void draw(Canvas& c);
    // Whether the picture changed since draw(): drawing takes time the
    // agent and the sysmodule need on the same processor core.
    bool needs_draw() const { return dirty_ || (anim_at_ && now_ >= anim_at_); }
    // Shown over the game (and taking the controller), or hidden.
    bool shown() const { return shown_; }
    void show(bool s);
    // A banner to draw while hidden (an agent asks something); "" for none.
    std::string banner() const;
    void draw_banner(Canvas& c);
    bool wants_exit() const { return exit_; }
    // The agent's input goes to the game behind the open panel (the
    // sysmodule says so, GET /v1/overlay): main.cpp lets go of the
    // controller, and the panel only shows what happens.
    bool through() const { return shown_ && through_; }
    // Tells the sysmodule the panel is gone (as the overlay closes).
    void goodbye();
    void set_timeout_ms(int ms) { env_.timeout_ms = ms; }   // tests
    // Tests: waits until no request is in flight.
    void settle(int timeout_ms = 5000);
    // Macros are played after the panel hides; main.cpp releases the game's input first.
    // Tests: what the panel shows, as text.
    std::string describe();
    // A line in the overlay's log (/switch/OpenCodeNX/logs/overlay.log), after
    // the seconds the console has been on. Requests that fail, what the
    // overlay shows because of them, and what it talks to go there, for
    // reports; never a token. The same line again only counts.
    void log(const std::string& line, const std::string& extra = "");

    enum Screen { S_HOME, S_SESSION, S_KEYBOARD, S_MODELS };

private:
    // kind: "app", "chat" (the sysmodule's chat agent) or "" (an older
    // build didn't say); pid: its process, when it said; pauses: started
    // from the album, so it stops behind the HOME menu (only an application
    // keeps running there).
    struct Agent { std::string url, token, name, kind; int age = 0; uint64_t pid = 0; bool pauses = false; };
    struct Row {
        std::string text, sub, id;
        int kind = 0;
        bool on = false;
        std::string side;                 // small, at the right ("2 h")
        int h = 0;                        // how tall it is
        std::vector<std::string> lines;   // sub, over several lines
    };
    // A list that scrolls: the row picked, how far it's scrolled and where
    // it's going (pixels), a finger's drag and its fling.
    struct List {
        int sel = 0;
        float at = 0, to = 0, vel = 0, from = 0;
        bool drag = false;
        int y0 = 0, last = 0;
        uint64_t t = 0;
    };
    // Something a tap presses: a key's button, or an act of its own.
    struct Hit { int x, y, w, h; uint64_t key; int act; };
    enum Act { ACT_NONE, ACT_MODEL, ACT_OPTION = 100 };
    struct Hint { uint64_t key; const char* cap; std::string label; };

    void load_config();
    void load_language();
    void request(const std::string& method, const std::string& url, const std::string& body,
                 const std::string& bearer, std::function<void(Reply&)> done);
    void refresh(uint64_t now);
    void poll_through(uint64_t now);
    void refresh_agent_lists();
    void refresh_session();
    // The sessions on the SD card (ovl_disk.hpp): the list, or the open
    // session's last messages, read on a thread of their own, whatever the
    // agent and the sysmodule do.
    void refresh_disk(uint64_t now);
    std::string sessions_dir() const { return env_.sd + "/switch/OpenCodeNX/sessions"; }
    void rows_for_tab();
    void activate(const Row& r);
    void open_keyboard(const std::string& purpose);
    void keyboard_input(const Input& in);
    void send_text(const std::string& text);
    void session_input(const Input& in);
    void home_input(const Input& in);
    void toast(const std::string& s, uint64_t ms = 3000);
    void answer_permission(const std::string& reply);
    void answer_question(const std::string& answer);
    const Agent* agent() const;
    std::string agent_url(const std::string& path) const;
    void draw_home(Canvas& c);
    void draw_session(Canvas& c);
    void draw_messages(Canvas& c, int top, int bottom);
    // The open chat is on the screen: also above the keyboard.
    bool in_chat() const { return screen_ == S_SESSION || (screen_ == S_KEYBOARD && kb_purpose_ != "new"); }
    void draw_keyboard(Canvas& c);
    void draw_footer(Canvas& c, const std::vector<Hint>& hints);
    int draw_cap(Canvas& c, int x, int y, const char* cap, uint32_t col);   // a button's name in a box; its width
    void draw_button(Canvas& c, int x, int y, int w, int h, const char* cap, const std::string& label, uint64_t key, bool main);
    void draw_working(Canvas& c, int x, int y, uint32_t col);
    uint32_t pulse(uint32_t col);
    void animate(uint64_t ms) { if (!anim_at_ || now_ + ms < anim_at_) anim_at_ = now_ + ms; }
    void note_lines(Canvas& c, int top, Icon icon, const std::string& text);
    bool dirty_ = true;
    uint64_t anim_at_ = 0;       // when what's shown moves next (0: it doesn't)
    bool toast_on_ = false;
    std::vector<Hit> hits_;
    std::map<std::string, uint64_t> bodies_;   // each answer's hash: the same again changes nothing
    uint64_t at_ = ~0ull;                      // the screen, tab... those answers were for
    void run(const Input& in, uint64_t now_ms);
    // The WebUI's address at the top right (as in the app): a tap on it, or
    // ZR on the home screen, shows it as a QR code to open on a phone.
    std::string webui_url() const;
    void draw_webui_chip(Canvas& c);
    void draw_qr(Canvas& c);
    std::string ip_;
    uint64_t ip_at_ = 0;
    int web_port_ = 0;     // console-control.json's WebUI port (when it's on)
    int chip_x_ = 0;       // where the chip starts, for taps
    bool qr_open_ = false;
    // What OpenCodeNX takes of the console, shown at the top: the overlay's
    // and the sysmodule's memory (and the chat agent's), and their share of
    // the processor, updated with each status (4 s).
    void update_usage();
    std::string usage_text_;
    uint64_t own_cpu_ = 0, own_clock_ = 0;
    double own_share_ = -1;
    std::string qr_text_;  // the QR code drawn, and its modules
    std::vector<uint8_t> qr_mods_;
    int qr_n_ = 0;
    void draw_list(Canvas& c, List& l, const std::vector<Row>& rows, int top, int bottom);
    void draw_row(Canvas& c, const Row& r, int y, bool sel);
    // Moves the list with the buttons, the right stick or a finger; the row
    // to act on (A, or a tap), or -1.
    int list_input(List& l, const std::vector<Row>& rows, const Input& in, int top, int bottom);
    void list_show(List& l, const std::vector<Row>& rows, int room);   // the row picked comes into view
    void size_rows(std::vector<Row>& rows);
    int home_top() const;
    // The line under the tabs: what the agent does.
    std::vector<std::string> strip_;
    uint32_t strip_dot_ = 0;
    bool strip_pulse_ = false;
    // The model picker (S_MODELS): the agent's GET /model/choices, for the
    // open session (sid) or for new sessions (""); a provider with many
    // models opens on its own (provider).
    void open_models(const std::string& sid, const std::string& provider = "");
    void models_input(const Input& in);
    void draw_models(Canvas& c);
    void pick_model(const Row& r);
    // The model of the open session (sid) or of new sessions (""), asked of
    // the agent (GET /variant).
    void refresh_model(const std::string& sid);
    void close_paused();

    Env env_;
    Font& font_;
    bool shown_ = true, exit_ = false;
    // What the sysmodule last heard (0 hidden, 1 holding the controller, 2
    // let go), whether the agent's input goes through, the next time it's
    // asked, and an older sysmodule that doesn't know the question.
    int through_said_ = 0;
    bool through_ = false, through_asking_ = false, through_unknown_ = false;
    uint64_t through_at_ = 0;
    Screen screen_ = S_HOME;
    List list_;
    uint64_t now_ = 0, next_poll_ = 0, next_status_ = 0, toast_until_ = 0;
    std::string toast_;
    int toast_above_ = kHeight;   // where a toast's bottom goes (above a card at the bottom)

    // What the console and the agent said last.
    std::vector<Agent> agents_;
    int agent_ix_ = 0;
    bool agents_known_ = false;
    Json status_, sessions_, perms_, questions_;
    std::string sessions_err_;   // why the session list didn't load
    Json disk_list_;             // the same list, from the SD card
    std::string disk_list_err_;
    uint64_t disk_next_ = 0;     // when the SD card is read again
    std::string disk_stamp_, disk_sid_;   // the open session as last read from the SD card
    uint64_t agent_brief_at_ = 0;         // when the agent last gave the open session's messages
    // Messages on their way to the agent, in the order they were typed. Each
    // is shown in its chat at once, and stays here until the agent's copy of
    // the chat has it: one that doesn't get there is kept, and goes again.
    struct Msg {
        int n = 0;                 // which one an answer is for
        std::string text, sid;     // sid "new:1": a new session, which isn't made yet
        std::string after;         // the chat's last message as it went: only a later one can be it
        std::string err;           // why it didn't go
        uint64_t failed_at = 0, retry_at = 0;
        uint64_t ok_at = 0;        // when the agent took it
        int tries = 0;             // at kTries it waits for Y (an agent that ends each time isn't sent it for ever)
        bool going = false;        // its request is on its way
    };
    std::vector<Msg> msgs_;
    int msg_n_ = 0;
    static constexpr int kTries = 3;
    Msg* msg(int n);
    const Msg* msg_here(bool failed) const;   // the open chat's first one that isn't in it yet
    bool arrived(const Msg& m) const;         // the open chat has it
    void pump();                              // sends what can go
    void go(int n);
    void post(int n);
    void msg_failed(int n, const Reply& r);
    std::string stage(const Msg& m) const;    // what it waits for, in a few words
    void open_draft(const std::string& id = "");   // the chat of a new session that isn't made yet
    int draft_n_ = 0;
    void reset_chat();
    // The sysmodule's chat agent, started when it's stopped and a message
    // is being written or waits.
    void start_chat();
    bool chat_asked_ = false;
    uint64_t chat_next_ = 0;
    bool agent_down_ = false;    // the agent's last request failed on the way (no answer, the connection broke)
    void note_agent(const Reply& r);
    // A message is kept for the open chat and the agent, OpenCodeNX on this
    // console, doesn't answer: closing it lets the chat agent send it.
    bool stuck_app() const;
    bool waits_for_y() const;   // it won't go again by itself
    bool paused_ = false;        // the agent on this console holds its port and answers nothing
    uint64_t list_retry_at_ = 0; // the session list didn't answer: asked again from then
    uint64_t close_armed_ = 0;   // A once on "Close OpenCodeNX": until then, A again closes it
    std::string agent_err_;
    int status_fails_ = 0;  // failed status polls in a row
    int agent_fails_ = 0;   // failed /v1/agent polls in a row
    int perm_fails_ = 0;    // failed permission polls in a row
    std::string sys_off_;   // why the sysmodule ended (its stopped.txt or disabled.txt), when it doesn't answer
    std::string chat_;   // the sysmodule's chat agent: "stopped", "starting", "running", "off" or why not
    std::vector<Row> rows_;

    // The open session.
    std::string sid_, stitle_;
    Json brief_;
    bool sbusy_ = false;
    std::string sactivity_;    // what it's doing ("writing")
    int qopt_ = 0;             // the option picked in a question
    // Its messages, laid out once for each change (lay_out_session): a
    // line of text, or a gap, with the card it's in (bg, the bar on its
    // left) and a mark before it (a tool's status, a bullet).
    struct SLine {
        std::string t, pre;
        int px = 15, h = 0, x = 0, pre_x = 0;
        uint32_t col = 0, pre_col = 0, bg = 0, bar = 0;
    };
    std::vector<SLine> slines_;
    uint64_t slayout_key_ = 0;
    int stotal_ = 0, sroom_ = 1;   // the messages' height, and the room they're shown in
    // Scrolling, in pixels up from the newest: where it's going (starget_)
    // and where it is (spos_, eased towards it), a fling's speed (pixels a
    // millisecond) after a drag, the drag itself, and newer messages that
    // came in below while it was scrolled up.
    float starget_ = 0, spos_ = 0, svel_ = 0;
    bool sdrag_ = false, snewer_ = false;
    uint32_t finger_ = 0;      // the finger that drags: another one starts its own
    int sdrag_y_ = 0, sdrag_last_y_ = 0;
    float sdrag_from_ = 0;
    uint64_t stick_at_ = 0, sheld_prev_ = 0, sheld_since_ = 0;
    void lay_out_session();
    void scroll_session(const Input& in, bool lists_options);
    void open_session(const std::string& id, const std::string& title);

    // The model picker: its rows (headers, models, providers to open),
    // which is picked and where the list is, the main list kept while a
    // provider's is open, and where B goes back to.
    std::vector<Row> mrows_, mrows_main_;
    List mlist_, mlist_main_;
    std::string msid_, mprovider_, mtitle_, merr_;
    bool mloading_ = false;
    // Asked for with no agent answering: the chat agent is started, and the
    // models load once it answers.
    bool mwait_agent_ = false;
    Screen mback_ = S_HOME;
    // The open session's model and new sessions' ("name · provider"), and
    // when the latter was asked.
    std::string smodel_, new_model_;
    uint64_t new_model_at_ = 0;

    // The keyboard (ovl_kb.cpp), on the engine of the app's: its layouts,
    // accents, composing and words.
    struct Key { std::string out, label; int act = 0, row = 0, x = 0, y = 0, w = 0, h = 0; };
    struct EditLine { size_t start, end; };
    oc::kb::Editor ed_;
    oc::kb::WordBank words_;
    std::string kb_purpose_;               // "new", "ask", or "answer" (a question's)
    std::vector<Key> keys_;
    std::vector<std::string> kb_layouts_;  // the ids the app uses, and which one now
    std::vector<oc::kb::Layout> kb_custom_;
    int kb_lix_ = 0, kb_layer_ = 0, kb_shift_ = 0, kb_sel_ = 0;   // shift: 2 stays on
    bool kb_ready_ = false;
    int kb_touch_ = -1;                    // the key under the finger, and which finger
    bool kb_touching_ = false;
    uint32_t kb_finger_ = 0;
    uint64_t kb_hold_at_ = 0, kb_rep_at_ = 0, kb_del_at_ = 0, kb_move_at_ = 0;
    std::string kb_held_;                  // what the key held down types
    std::vector<std::string> kb_alts_;     // a held key's other letters, and which one
    int kb_alt_ = 0, kb_alt_key_ = -1, kb_alt_home_ = 0;   // (home: the letter itself)
    int kb_alts_x() const;
    std::vector<std::string> kb_sugg_;
    uint64_t kb_sugg_rev_ = ~0ull;
    size_t kb_sugg_cur_ = 0;
    void kb_load();
    void kb_build();
    const oc::kb::Layout& kb_layout();
    void kb_press(int key);
    void kb_suggest();
    void kb_take(size_t i);
    int kb_at(int x, int y) const;
    bool kb_open_alts(int key, const std::string& ch);
    void kb_close();
    std::vector<EditLine> kb_lines(int width);
    int kb_box_top(size_t lines) const;


    // Requests run on a worker thread; their results come back to tick().
    // One thread does the requests and the SD card's reads, in turn: its
    // threads come out of what every system program shares. A job with
    // work reads the SD card; without, it's a request.
    struct Job { std::string method, url, body, bearer; std::function<void(Reply&)> done; std::function<Reply()> work; };
    struct Worker;
    std::unique_ptr<Worker> worker_;
    std::deque<std::pair<Reply, std::function<void(Reply&)>>> disk_done_;   // under done_mu_
    bool disk_busy_ = false;
    void disk_job(std::function<Reply()> work, std::function<void(Reply&)> done);
    std::mutex done_mu_;
    std::deque<std::pair<Reply, std::function<void(Reply&)>>> finished_;
    int in_flight_ = 0;
    friend struct Worker;

    // The log (log()): its file, the line written last and how many times
    // since; each request's failures in a row; what was logged last of the
    // agents, the chat agent, the session list and the sysmodule.
    void log_reply(const std::string& method, const std::string& url, const Reply& r);
    void log_flush();   // the "(N more times)" of the last line
    std::string where(const std::string& url) const;
    std::string log_path_;
    int64_t language_stamp_ = -1;
    std::mutex log_mu_, fails_mu_;
    std::string log_last_;
    int log_repeats_ = 0;
    struct Fails { int n = 0; std::string last; };
    std::map<std::string, Fails> fails_;
    std::string logged_agents_ = "?", logged_chat_ = "?", logged_list_err_;
    bool logged_status_ = false;
};

}  // namespace ovl
