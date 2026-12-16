// ovl.hpp: OpenCodeNX's in-game overlay.
//
// An overlay for nx-ovlloader (the Tesla menu or Ultrahand loads it): a
// panel on the left of the screen, over the running game, that shows the
// game's cheats and frozen values from ocnxd, plays recorded controller
// macros, and chats with the agent that controls the console (an OpenCodeNX
// on a PC, or the app itself): its sessions, its permission prompts and
// questions, and its tasks.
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

namespace ovl {

using oc::Json;

constexpr int kWidth = 448, kHeight = 720;   // the panel, as Tesla overlays have it

// ── Drawing ──
// Pixels are RGBA4444 as the console's layer takes them (red in the low
// nibble), straight alpha; colours given to the canvas are 0xAARRGGBB.
// The canvas draws into its own buffer, or straight into the layer's.
struct Canvas {
    int w = 0, h = 0, pitch = 0;   // pitch in pixels
    uint16_t* px = nullptr;
    Canvas(int w_, int h_) : w(w_), h(h_), pitch(w_), own_((size_t)w_ * h_, 0) { px = own_.data(); }
    Canvas(uint16_t* buf, int w_, int h_, int pitch_) : w(w_), h(h_), pitch(pitch_), px(buf) {}
    void clear(uint32_t c);
    void fill(int x, int y, int w, int h, uint32_t c);   // blends by c's alpha
    void frame(int x, int y, int w, int h, uint32_t c, int t = 1);
    // An 8-bit coverage mask (a glyph) in colour c.
    void mask(int x, int y, const uint8_t* m, int mw, int mh, uint32_t c);
    unsigned alpha(int x, int y) const { return (px[(size_t)y * pitch + x] >> 12) * 17; }
    // A PNG of the canvas (for tests).
    std::string png() const;

private:
    std::vector<uint16_t> own_;
};

// ── Text, from TrueType fonts (the console's system fonts) ──
class Font {
public:
    Font();
    ~Font();
    // Adds a face; a character comes from the first face that has it.
    bool add(const uint8_t* ttf, size_t size);
    bool ok() const { return !faces_.empty(); }
    int width(const std::string& s, int px);
    int line(int px) const { return px + px / 3; }   // line height
    // Draws s with its top at y; returns the x after it.
    int draw(Canvas& c, int x, int y, const std::string& s, int px, uint32_t color, int max_w = 0);
    // Splits s into lines of at most w pixels (at spaces when it can).
    std::vector<std::string> wrap(const std::string& s, int px, int w);
    // s cut to w pixels with "…".
    std::string fit(const std::string& s, int px, int w);

private:
    struct Glyph { int w = 0, h = 0, xoff = 0, yoff = 0, adv = 0; std::vector<uint8_t> bits; };
    struct Face;
    const Glyph& glyph(uint32_t cp, int px);
    std::vector<std::unique_ptr<Face>> faces_;
    std::map<uint64_t, Glyph> cache_;
};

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
};

// ── HTTP/1.1 over plain sockets (ocnxd and the agent are on the console or
// the local network) ──
struct Reply {
    int status = 0;
    std::string body, error;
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
};

// ── The overlay ──
class App {
public:
    explicit App(Env env, Font& font);
    ~App();
    // One frame: input, then results of requests that finished.
    void tick(const Input& in, uint64_t now_ms);
    void draw(Canvas& c);
    // Shown over the game (and taking the controller), or hidden.
    bool shown() const { return shown_; }
    void show(bool s);
    // A banner to draw while hidden (an agent asks something); "" for none.
    std::string banner() const;
    void draw_banner(Canvas& c);
    bool wants_exit() const { return exit_; }
    // Tests: waits until no request is in flight.
    void settle(int timeout_ms = 5000);
    // Macros are played after the panel hides; main.cpp releases the game's input first.
    bool hiding_for_macro() const { return macro_pending_; }
    // Tests: what the panel shows, as text.
    std::string describe();

    enum Tab { T_AGENT, T_TASKS, T_CHEATS, T_VALUES, T_MACROS, T_COUNT };
    enum Screen { S_HOME, S_SESSION, S_KEYBOARD };

private:
    struct Agent { std::string url, token, name; int age = 0; };
    struct Row { std::string text, sub, id; int kind = 0; bool on = false; };

    void load_config();
    void request(const std::string& method, const std::string& url, const std::string& body,
                 const std::string& bearer, std::function<void(Reply&)> done);
    void refresh(uint64_t now);
    void refresh_agent_lists();
    void refresh_session();
    void rows_for_tab();
    void activate(const Row& r);
    void open_keyboard(const std::string& purpose);
    void keyboard_input(const Input& in);
    void send_text(const std::string& text);
    void session_input(const Input& in);
    void home_input(const Input& in);
    void toast(const std::string& s, uint64_t ms = 3000);
    void answer_permission(const std::string& reply);
    const Agent* agent() const;
    std::string agent_url(const std::string& path) const;
    void draw_home(Canvas& c);
    void draw_session(Canvas& c);
    void draw_keyboard(Canvas& c);
    void draw_footer(Canvas& c, const std::string& hints);
    void draw_list(Canvas& c, int top, int bottom);
    void play_macro(const std::string& name);
    void record_macro();

    Env env_;
    Font& font_;
    bool shown_ = true, exit_ = false;
    Screen screen_ = S_HOME;
    int tab_ = T_AGENT;
    int sel_ = 0, scroll_ = 0;
    uint64_t now_ = 0, next_poll_ = 0, toast_until_ = 0;
    std::string toast_;

    // What the console and the agent said last.
    std::vector<Agent> agents_;
    int agent_ix_ = 0;
    bool agents_known_ = false;
    Json status_, cheats_, frozen_, sessions_, perms_, questions_, tasks_;
    std::string cheats_err_, frozen_err_, agent_err_;
    std::vector<std::string> macros_;
    std::vector<Row> rows_;

    // The open session.
    std::string sid_, stitle_;
    Json brief_;
    int sscroll_ = 0;          // pixels up from the bottom
    bool sbusy_ = false;
    int qopt_ = 0;             // the option picked in a question

    // The keyboard.
    std::string kb_text_, kb_purpose_;
    int kb_row_ = 1, kb_col_ = 0, kb_layer_ = 0;
    bool kb_shift_ = false;

    bool macro_pending_ = false;
    std::string macro_name_;

    // Requests run on a worker thread; their results come back to tick().
    struct Job { std::string method, url, body, bearer; std::function<void(Reply&)> done; };
    struct Worker;
    std::unique_ptr<Worker> worker_;
    std::mutex done_mu_;
    std::deque<std::pair<Reply, std::function<void(Reply&)>>> finished_;
    int in_flight_ = 0;
    friend struct Worker;
};

}  // namespace ovl
