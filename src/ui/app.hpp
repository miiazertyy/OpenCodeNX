// app.hpp — the console UI: chat, tool cards, dialogs, palettes, status bar.
// Runs on the main thread; the engine works on worker threads and the app
// redraws from its state every frame.
#pragma once
#include <algorithm>
#include <cstdlib>
#include <atomic>
#include <ctime>
#include <deque>
#include <functional>
#include <map>
#include <set>
#include <unordered_map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "buttons.hpp"
#include "core/engine.hpp"
#include "core/keyboard.hpp"
#include "gfx.hpp"
#include "layout.hpp"
#include "osk.hpp"
#include "scroll.hpp"

namespace oc {
class Server;
}

namespace oc::ui {

struct ListItem {
    std::string id, label, detail;
    uint32_t color = 0;
    bool has_color = false;
    bool header = false;   // a non-selectable section title
    bool note = false;     // a non-selectable line of explanation
    std::string badge;     // a small tag after the label ("Free")
    int indent = 0;        // levels in a tree (the explorer)
    bool dim = false;      // drawn faint (what git ignores)
    std::string icon;      // an .nro whose icon leads the row (lists with icons)
    bool fixed() const { return header || note; }
};

// Text entry: the Switch software keyboard (blocking), or an inline editor
// on the desktop / with a USB keyboard.
using TextCallback = std::function<void(const std::string&)>;
using KeyboardFn = std::function<bool(const std::string& title, const std::string& initial, bool multiline, bool secret,
                                      std::string& out)>;

class App {
public:
    App(Engine& engine, Server* server, Gfx& gfx, int width, int height);
    ~App();

    void set_keyboard(KeyboardFn fn) { keyboard_ = std::move(fn); }
    bool has_system_keyboard() const { return (bool)keyboard_; }
    // The built-in keyboard can be used (on the console; on the desktop with --osk).
    void set_osk_allowed(bool on);
    bool keyboard_up() const { return osk_on(); }
    void set_base_font_px(int px) { base_px_ = px; }

    void update();                  // engine state → layout, dialogs
    void render();                  // draw one frame (no present)
    void press(Btn b);
    void release(Btn b);            // a button came up (holding A for accents, B to delete)
    void scroll_by(float pixels);   // mouse wheel: scrolls the top area at once
    // Sticks, every frame: -1..1, y positive = up (as libnx reports them).
    void sticks(float lx, float ly, float rx, float ry);
    // One finger (or the mouse): content follows it, a flick keeps going,
    // a touch that didn't move is a tap.
    void touch_down(int x, int y);
    void touch_move(int x, int y);
    void touch_up(int x, int y);
    void tap(int x, int y);         // a tap at once (tests, shortcuts)
    bool animating() const;         // a fling or an overscroll is still moving
    // Something on screen changed since the last frame: input, the engine, an
    // animation, a blinking caret, a clock. When nothing did, the main loop
    // skips drawing (and the GPU rests); a frame still comes once a second.
    bool frame_due() const;
    void invalidate() { dirty_ = true; }   // the window was covered, focus came back...
    // The main loop reports each pass: the time spent in update and render
    // (not waiting for the screen), and whether it drew. For the overlay.
    void perf_sample(int64_t work_us, bool drew);
    void text_input(const std::string& utf8);   // USB/desktop keyboard
    void key_backspace();
    void key_enter(bool shift);
    // Arrows, Home, End and Delete on a real keyboard: 0 left, 1 right, 2 home,
    // 3 end, 4 delete, 5 undo, 6 redo, 7 select all; in the editor also 8 save,
    // 9 tab, 10 up, 11 down. False: not typing (or not for this).
    bool key_edit(int what, bool shift, bool word);
    void paste(const std::string& text);
    bool typing() const;            // an inline text field has focus
    bool quit_requested() const { return quit_; }
    const std::string& session() const { return sid_; }
    bool sessions_reading() const { return sessions_reading_; }   // the session folder, off the UI thread
    void open_session(const std::string& id);
    // open_session for a tap or a button: a chat that isn't in memory is
    // read off the UI thread, and the one on screen stays until it is there.
    void show_session(const std::string& id);
    bool opening() const { return !opening_.empty(); }
    void toast(const std::string& msg, uint32_t color = 0);
    std::atomic<int> console_gen_{0};    // bumped when console control changes (refreshes its list)
    std::atomic<bool> console_busy_{false};
    // The prompts waiting behind the running turn, read each frame, and the
    // height of their row above the prompt (OpenCode's queued-prompt dock).
    std::vector<PromptInput> queued_;
    int queue_h_ = 0;
    // Console control's state, read in the background (the sysmodule may
    // take seconds to not answer): the menu shows the last one read.
    std::mutex console_mu_;
    Json console_st_;
    bool console_have_ = false;
    std::atomic<bool> console_reading_{false};
    // The report for help: 0 none yet, 1 being made (a thread), 2 made.
    std::atomic<int> report_state_{0};
    std::mutex report_mu_;
    std::string report_error_, report_link_;
    uint64_t report_size_ = 0;
    size_t report_files_ = 0;
    // Opens a palette by name (used by the desktop preview's shortcuts and
    // the screenshot mode): palette, sessions, models, agents, settings, help.
    void open(const std::string& what);

private:
    using Lines = std::shared_ptr<const std::vector<Line>>;
    struct ListModal {
        std::string title;
        std::vector<ListItem> items;
        int sel = 0;
        Scroller sc;            // pixel scrolling of the rows
        bool reveal = true;     // bring the selection into view on next draw
        int first_vis = 0, last_vis = -1;   // rows on screen at the last draw
        int need_w = -1;        // the widest row, measured once for these items
        size_t need_key = 0;
        std::string filter;
        std::function<void(const ListItem&)> on_pick;
        std::function<void(const ListItem&)> on_y;
        std::string y_label;
        std::function<void(const ListItem&)> on_x;
        std::string x_label;
        bool close_on_pick = true;
        std::string tag;   // identifies the palette (for refreshing in place)
        std::function<std::string()> qr;   // text for a QR code beside the rows ("" = none)
        std::string qr_caption;
        std::function<std::string()> qr2;  // a second code, under the first
        std::string qr2_caption;
        std::function<void()> tick;        // runs every frame while on top
        bool side = false;                 // a full-height panel on the left (the explorer)
        std::function<void()> on_plus;     // + while it is on top
        std::string a_label;               // what A does ("Select" when empty)
        std::string plus_label;
        bool icons = false;                // tall rows: an icon, the label, the detail under it
    };
    struct QrLayout {
        std::string text, text2;
        int n = 0, n2 = 0;       // modules a side (0: no code)
        int mp = 0, px = 0;      // a module's pixels, the bigger code's side with its border
        int cap_h = 0, gap = 0;  // the caption's row, the space before the second code
        int col = 0, rows_w = 0; // the codes' column, and what it leaves for the rows
    };
    QrLayout qr_layout(const ListModal& l);
    struct TextModal {
        std::string title;
        kb::Editor ed;
        bool multiline = false;
        bool secret = false;
        TextCallback done;
        std::string reply_to;   // the permission or question it answers
    };
    struct ConfirmModal {
        std::string title, body;
        std::function<void()> yes;
    };
    // Something to read, longer than the screen maybe: Markdown, scrolled.
    struct DocModal {
        std::string title, sub, md;
        Scroller sc;
        std::vector<Line> lines;   // md laid out for width w, in the look gen
        int w = 0, gen = -1;
        // Draws something else than a text: in this width, or only says how
        // tall that is.
        std::function<int(int x, int y, int w, bool draw)> paint;
    };
    enum class Kind { List, Text, Confirm, Help, Code, Doc };   // Code: the editor, on its tabs_
    struct Modal {
        Kind kind = Kind::List;
        ListModal list;
        DocModal doc;
        TextModal text;
        ConfirmModal confirm;
    };
    struct Hit {
        SDL_Rect rc;
        std::function<void()> fn;
    };
    enum class Area { Chat, List, Perm, Code, Doc };
    struct ScrollArea {
        SDL_Rect rc;
        Area area;
        size_t modal;   // for Area::List
    };
    struct Toast {
        std::string msg;
        uint32_t color;
        int64_t until;
    };

    // Layout.
    void rebuild_layout();
    void layout_message(const SessionInfo& s, size_t index, const LayoutCtx& ctx);
    void layout_tool(const Part& p, std::vector<Line>& out, const LayoutCtx& ctx);
    void markdown_chunks(const Part& p, const std::string& key, const std::string& gen, uint32_t fg, const Line& proto,
                         const LayoutCtx& ctx, const Line* head);
    Lines add_block(const std::string& key, const std::function<void(std::vector<Line>&)>& build, bool push = true);
    void push_lines(const std::string& key, const Lines& lines);
    void add_spacer();
    LayoutCtx layout_ctx(int width);
    void refresh_status(const SessionInfo& s);
    // OpenCode's TUI in the console's cells: 2 columns of margin on each
    // side, panels from there, text 3 columns further in.
    int chat_x() const { return 3 * g_.char_w(); }
    int chat_w() const { return main_w() - 6 * g_.char_w(); }
    // OpenCode's side panel (the title, the context used, the price, the MCP
    // servers, the to-do list): beside the chat when there is room for both,
    // else over it while it is open. main_w() is what the chat has.
    int cols() const { return w_ / std::max(1, g_.char_w()); }
    int side_w() const { return std::min(cols() > 120 ? 42 : cols() >= 100 ? 32 : 42, cols() - 8) * g_.char_w(); }
    bool side_visible() const;
    bool side_beside() const { return side_visible() && cols() >= 100; }
    int main_w() const { return w_ - (side_beside() ? side_w() : 0); }
    void toggle_side();
    void refresh_side(bool turn_ended);
    void draw_side();
    std::string usage_text() const;   // "8.2K (1%) · $0.02"
    // The status row under the prompt and the blank row below it.
    int status_h() const { return 2 * g_.line_h(); }
    // Dialogs as OpenCode's: a blank row, the title row and a blank row
    // above the content, 3 columns at the sides, and a blank row, the
    // hints and a blank row at the bottom.
    int dlg_head() const { return 3 * g_.line_h(); }
    int dlg_pad() const { return 3 * g_.char_w(); }
    int dlg_foot() const { return 3 * g_.line_h(); }
    // The caret's blink; screenshots (OC_CLOCK set) always show it.
    static bool blink_on(int64_t ms) {
        static const bool fixed = getenv("OC_CLOCK") != nullptr;
        return fixed || (ms / 500) % 2 == 0;
    }
    // The prompt box for n rows of text: a blank row above and below them,
    // the agent and model, and half a row at the bottom, as in OpenCode.
    // OpenCode's prompt box: a row of padding above the text (a little less
    // here, since a row of ours is taller than a terminal's), the text, a
    // blank row, the agent and model, and half a row under them.
    int prompt_pad() const { return g_.line_h() - g_.line_h() / 4; }
    int prompt_h(int n) const { return prompt_pad() + n * g_.line_h() + 2 * g_.line_h() + g_.line_h() / 2; }
    // The width of OpenCode's "┃" in its terminal font: about 4/9 of a column.
    int bar_w() const { return std::max(3, (g_.char_w() * 4 + 4) / 9); }
    int max_scroll() const;

    // Drawing.
    void draw_top();
    int draw_clock(int right, int y);              // returns its left edge
    int draw_battery(int right, int y);
    void draw_open_icon(int x, int y, int s, uint32_t color);   // a box with an arrow out of it
    void draw_hand(int cx, int cy, float turns, int len, int thick, uint32_t color);
    void draw_chat();
    void draw_home();
    void draw_input();
    // The prompt box at (x, y), w by h: at the bottom in a session, under
    // the logo on the home screen, as in OpenCode's TUI.
    void draw_prompt(int x, int y, int w, int h);
    int prompt_w() const;
    void toggle_thinking();
    // The session tabs along the top, like OpenCode's: the sessions opened
    // since the app started, the current one highlighted.
    void note_tab(const std::string& id, const std::string& title);
    void close_tab(const std::string& id);
    void draw_status();
    void draw_line(const Line& l, int x, int y, int w);
    void draw_permission();
    void draw_question();
    void draw_modal(Modal& m, bool dim = true);
    // The screen behind the top dialog, kept as a picture while it is open
    // (Gfx::snap_*): what it was drawn from, and when.
    bool draw_backdrop(size_t from, size_t top, bool home);
    uint64_t snap_hard_ = 0, snap_soft_ = 0;
    int64_t snap_ms_ = 0;
    void draw_list(ListModal& l);
    void draw_text_modal(TextModal& t);
    void draw_confirm(ConfirmModal& c);
    void draw_help();
    void draw_toasts();
    void draw_perf();
    // Text being edited, wrapped, with the cursor and the selection.
    // Returns the lines' height; draws only the `max_lines` around the cursor.
    int draw_editor(const kb::Editor& ed, int x, int y, int w, int max_lines, bool caret, bool secret, uint32_t fg);
    uint64_t visual_key() const;
    void draw_spinner(int x, int y, uint32_t color, uint32_t bg = 0);
    // A logo "pixel" is pw by ph (a column by half a row, as OpenCode's
    // half-block logo); returns the right edge.
    int draw_wordmark(int x, int y, int pw, int ph, bool nx);
    void draw_mark(int x, int y, int cell);
    // A centred panel; returns the content rect through x/y/w.
    void panel(int w, int h, const std::string& title, int& x, int& y);
    void add_hit(int x, int y, int w, int h, std::function<void()> fn);
    void add_scroll(int x, int y, int w, int h, Area area, size_t modal = 0);
    Scroller* scroller(Area area, size_t modal);
    void after_chat_scroll();   // keeps "follow the output" in step
    int hint(int x, int y, const char* btn, const std::string& label, std::function<void()> fn = nullptr);

    // Actions.
    void send(const std::string& text);
    void run_slash(const std::string& line);
    void open_palette();
    void open_sessions(bool refresh = true, bool archived = false);
    void put_away(const std::string& id, bool on);   // archive a session, or take it back
    // OpenCode's session commands (app_session.cpp).
    void open_doc(const std::string& title, const std::string& sub, const std::string& md);
    void draw_doc(DocModal& d);
    // + in the models or the sessions: a favorite, a pinned chat, or not any more.
    void toggle_mark(std::vector<std::string>& list, bool sessions);
    void run_custom(const CommandInfo& c, const std::string& args);   // a command of the config's, or an MCP prompt
    void open_timeline();                // your messages: jump to one, undo back to it, fork from it
    void open_stats();
    void open_status();
    void open_skills();
    void open_message(const std::string& id, const std::string& text);
    void open_fork();
    void fork_from(const std::string& message_id, const std::string& prompt);
    void undo_to(const std::string& message_id);
    void jump_to(const std::string& message_id);
    void ask_aside(const std::string& question);
    void open_find(const std::string& query = "");
    void close_find();
    void find_again();                   // the matches in the chat as it is laid out now
    void find_move(int delta);
    bool find_press(Btn b);
    void draw_find(int x, int y, int w, int h);
    void draw_found(size_t line, int x, int y);
    // Reads the session folder off the UI thread (a stat per file on the SD
    // card, and every file changed elsewhere, such as by the chat agent);
    // an open session list comes back when it is done.
    void refresh_sessions();
    std::atomic<bool> sessions_reading_{false};
    std::atomic<int> sessions_gen_{0};
    int sessions_seen_ = 0;
    std::string opening_;                 // the chat being read for show_session (the last one picked)
    std::mutex chats_read_mu_;
    std::vector<std::string> chats_read_; // read; the UI thread shows it
    void open_models();
    void open_provider_browser();
    void open_provider_models(const std::string& provider_id);
    void open_agents();
    void open_variants();                       // /effort: the model's reasoning efforts
    void set_variant(const std::string& id);    // "" = the model's default
    void cycle_variant();
    const Engine::VariantState& footer_variants();
    std::atomic<int> variants_gen_{0};
    std::atomic<int> runners_gen_{0};
    int runners_seen_ = 0;
    std::atomic<int> tasks_gen_{0};      // a background task started, moved on or ended
    int tasks_seen_ = 0;
    int64_t tasks_drawn_ = 0;            // the Tasks list's times, redrawn each second
    std::atomic<bool> buzz_{false};      // rumble for a notification (on the UI thread)
    bool working_ = false;               // any session or background task at work
    bool serving_ = false;               // the Web UI server is up (it answers behind the HOME menu)
    int64_t work_checked_ = 0;
    int64_t asks_checked_ = 0;   // browsers asking to be allowed (Server::next_ask)
    void show_ask();
    int running_tasks_ = 0;
    void open_tasks();                   // background tasks: their state, open one, stop one
    void open_queue();                   // the prompts queued behind the running turn: steer, edit, remove
    void open_console_control(bool refresh = true);   // ocnxd, the console control sysmodule: on/off, local network, token
    std::atomic<int> mcp_gen_{0};   // an MCP server's state changed
    int mcp_seen_ = 0;
    int lang_seen_ = 0;            // lang::changes, as last followed
    std::string variants_key_;
    Engine::VariantState variants_;
    void open_settings();
    void open_themes();
    void open_languages();
    void open_menu_languages();
    void apply_language();
    void open_connect(const std::string& provider = "", const std::string& then_model = "");
    void start_claude_login(const std::string& provider_id);
    void open_commands();
    void open_help();
    void open_phone();                                  // Phone & PC: server, QR, paired devices
    void open_console_info();                           // battery, console, memory, storage, network
    void open_ftp();                                    // FTP server for the SD card: on/off, port, sign-in
    bool start_ftp();                                   // with the settings, a toast when it fails
    void open_mtp();                                    // MTP over USB for the SD card: on/off, status
    void open_mcp();                                    // MCP servers: their state, on and off
    void open_homebrew();                               // every .nro on the SD card: open one
    void open_update();                                 // check, download and install a release
    void open_report(bool make);                        // the report for help: logs and crash reports in one zip
    void open_phone_connect(const std::string& provider, bool openrouter_signin = false);
    int qr_modules(const std::string& text);            // QR side in modules (0 = too long)
    int draw_qr(int x, int y, int module_px, const std::string& text);   // returns the side in px
    void ask_text(const std::string& title, const std::string& initial, bool multiline, TextCallback done, bool secret = false);
    void confirm(const std::string& title, const std::string& body, std::function<void()> yes);
    void ask_reply(const std::string& id, const std::string& title, TextCallback done);   // typed for a prompt of the agent
    void close_reply(const std::string& id);
    bool replying(const std::string& id) const;
    bool perm_up() const;       // the permission prompt takes the buttons
    bool question_up() const;   // and the question's
    void cycle_agent(int dir);
    void new_session();
    void ensure_session();
    void edit_prompt();
    void push_list(ListModal l);
    void pick_model(const std::string& ref);
    void set_theme(const std::string& name);
    void apply_font_scale();
    void do_undo();
    void do_redo();
    void do_compact();
    void do_export();
    void rename_session();
    void handle_permission(Btn b);
    void handle_question(Btn b);
    void list_move(ListModal& l, int delta, bool wrap = true);
    std::vector<int> visible_items(const ListModal& l) const;
    int update_seen_ = 0;   // updater state last noticed (for the "update available" toast)
    struct QrCache { std::vector<uint8_t> mods; int n = 0; int64_t used = 0; };
    std::map<std::string, QrCache> qr_cache_;
    uint32_t agent_color(const std::string& name) const;
    std::string model_label(const std::string& ref) const;
    void save_state();

    // Keyboards.
    bool system_kb() const;     // the Nintendo keyboard
    bool physical_kb() const;   // typing on a real keyboard (desktop), no on-screen one
    bool osk_on() const;        // the built-in keyboard is up and types into target()
    kb::Editor& target();       // what typing edits: the text dialog on top, or the prompt
    void show_osk();
    void osk_event(OskEvent e);
    void apply_osk_settings();
    std::vector<Suggestion> suggestions(const kb::Editor& ed);
    void open_keyboard_settings();
    void open_keyboard_layouts();
    void tap_editor(int x, int y);   // a tap in the prompt moves the cursor there

    // Files (app_files.cpp): workspaces, the explorer, the editor and the changes.
    struct CodeTab {
        std::string path;            // the file; "" for a view (a diff)
        std::string title;           // on the tab
        std::string lang;
        kb::Editor ed;
        uint64_t saved_rev = 0;      // ed.rev when it last matched the disk
        bool readonly = false;
        int64_t disk_mtime = 0;
        uint64_t disk_size = 0;
        bool disk_changed = false;   // changed on disk under unsaved edits
        Scroller sc;                 // vertical, in pixels
        int left = 0;                // columns scrolled off to the left
        bool reveal = true;          // bring the cursor into view at the next draw
        std::string indent = "    "; // what Tab and a new block insert
        uint64_t lines_rev = ~0ull;
        std::vector<uint32_t> starts;   // where each line starts
        std::vector<uint8_t> states;    // the colouring state at each line's start
        size_t states_ok = 0;           // how many of them are up to date
        uint64_t find_rev = ~0ull;
        std::string find_key;
        std::vector<uint32_t> matches;  // where find_ occurs
        bool dirty() const { return !readonly && ed.rev != saved_rev; }
    };
    std::vector<CodeTab> tabs_;
    size_t tab_ = 0;
    std::string find_;                   // what the editor highlights and jumps to
    std::set<std::string> expanded_;     // folders open in the explorer
    std::string explorer_root_;
    std::map<std::string, char> explorer_changed_;   // path → A, M or D (this session, then git)
    std::set<std::string> explorer_git_;              // the work trees whose status is in it
    void explorer_git(const std::string& dir);
    int64_t files_checked_ = 0;          // the last look at open files on disk
    bool check_files_now_ = false;       // look now, contents too (a turn ended)
    int changed_files_ = 0;              // files the session changed (status bar)
    StickStepper rstep_;                 // the right stick moves the editor's cursor
    int code_x_ = 0, code_y_ = 0, code_h_ = 0, gutter_w_ = 0;   // where the code was drawn

    void open_folder_picker();
    void browse_folder(const std::string& dir);
    void set_workspace(const std::string& dir);
    void open_explorer(const std::string& select = "");
    void explorer_items(ListModal& l);
    void explorer_actions(const ListItem& it);
    void attach_path(const std::string& vpath);
    void open_changes();
    void open_diff(const std::string& path);
    bool open_file(const std::string& path, int line = 0);
    void open_editor();                  // back to the open tabs
    void close_tab(size_t i, bool force = false);
    void save_tab(size_t i, std::function<void()> then = nullptr);
    void reload_tab(CodeTab& t);
    void check_open_files();
    void code_lines(CodeTab& t);         // line starts and colouring states
    void code_press(Btn b);
    void code_menu();
    void code_find(int dir);             // jump to the next (1) or previous (-1) match
    void code_newline();
    void code_tap(int x, int y);
    void draw_code();
    std::string rel_path(const std::string& vpath) const;   // from the workspace

    Engine& eng_;
    Server* server_;
    int port_told_ = 0;   // the other port the Web UI was moved to, once said
    Gfx& g_;
    int w_, h_;
    const Theme* th_;
    KeyboardFn keyboard_;
    int base_px_ = 20;
    Osk osk_;
    bool osk_allowed_ = false;
    bool osk_touch_ = false;       // the finger now down started on the keyboard
    bool osk_prompt_ = false;      // the keyboard was up for the prompt before a text dialog opened
    int osk_h_ = 0;                // height it covers at the bottom
    kb::WordBank words_;
    std::vector<std::pair<std::string, std::string>> snippets_;   // snippets.json: name, text
    size_t words_msgs_ = 0;        // assistant messages already added to words_
    std::string words_sid_;
    // Where the prompt's text was drawn, for taps.
    std::vector<EditLine> in_lines_;
    int in_x_ = 0, in_y_ = 0, in_first_ = 0;
    int tap_x_ = 0, tap_y_ = 0;    // the tap being handled
    bool tapping_ = false;         // a tap's handler is running (not a button)

    std::string sid_;
    uint64_t seen_version_ = ~0ull;
    int layout_gen_ = 0, seen_gen_ = -1;
    int layout_width_ = 0;
    // Laid-out blocks by key, and each message's blocks with what they were
    // laid out from: a message that didn't change is copied, not laid out
    // again, so a long chat costs little while its last message streams.
    struct MsgBlocks {
        uint64_t sig = 0;
        int in_state = -1;            // spacer and compact-row state before it
        bool out_compact = false, visible = false;
        uint64_t stamp = 0;
        std::vector<Lines> blocks;
        std::vector<std::string> keys;   // the cached ones among them
    };
    std::unordered_map<std::string, Lines> cache_;
    std::unordered_map<std::string, MsgBlocks> msg_cache_;
    uint64_t layout_stamp_ = 0;
    int cache_gen_ = -1, cache_width_ = -1;
    uint64_t message_sig(const SessionInfo& s, size_t index) const;
    std::vector<Lines> blocks_;
    std::vector<std::string> block_keys_;   // keys pushed by the message being laid out
    std::vector<const Line*> lines_;
    std::vector<std::pair<std::string, size_t>> msg_blocks_;   // a message's first block
    std::vector<std::pair<std::string, size_t>> msg_lines_;    // and its first line
    // Find in session: what is looked for, and where it is on screen.
    struct Found { size_t line, from, to; int match; };        // bytes of a line's text
    bool find_on_ = false;
    std::string chat_find_;
    std::vector<Found> found_;
    int find_at_ = 0, find_n_ = 0;
    std::atomic<int> asides_{0};         // side questions being answered
    struct AsideAnswer { std::string question, answer, error; };
    std::mutex aside_mu_;
    std::vector<AsideAnswer> aside_done_;
    bool last_compact_ = false;   // the previous block was a one-line tool
    bool has_visible_ = false;    // the session has something to show
    struct SessionTab { std::string id, title; };
    std::vector<SessionTab> stabs_;
    // Homebrew icons drawn so far, by .nro and size: a Gfx picture, or -1.
    std::unordered_map<std::string, int> icons_;
    int nro_icon(const std::string& nro, int size);
    // Pictures in the chat (screenshots, images a tool read, the user's
    // own): decoded when they come into view, the last few kept.
    struct ChatPic { std::string blob, data; int img = -1, w = 0, h = 0; uint64_t used = 0; bool bad = false; };
    std::vector<ChatPic> pics_;
    std::unordered_map<std::string, uint16_t> pic_ids_;
    std::unordered_map<const Line*, std::string> line_files_;   // what a Read/Write/Edit line opens (act 2)
    uint64_t pic_clock_ = 0;
    bool pic_decoded_ = false;   // one decoded a frame
    static constexpr int kPicRows = 12;
    uint16_t chat_pic(const std::string& blob, const std::string& data);
    void pic_rows(uint16_t id, const Line& proto, std::vector<Line>& out);
    void draw_pic(uint16_t id, int x, int y, int w, int h);
    size_t example_ = 0;          // the example question in the empty prompt
    kb::Editor in_;   // the prompt
    std::vector<std::string> history_;
    int history_pos_ = -1;

    // Chat scrolling (pixels from the top of the content).
    Scroller chat_sc_;
    bool follow_ = true;
    int chat_y_ = 0, chat_h_ = 0;
    int content_h_ = 0;
    int input_h_ = 0;

    std::vector<Modal> modals_;
    std::vector<Hit> hits_;
    std::vector<ScrollArea> scroll_areas_;

    // Touch.
    bool touch_on_ = false, touch_drag_ = false, touch_caught_ = false;
    int touch_x0_ = 0, touch_y0_ = 0, touch_ly_ = 0;
    bool touch_has_area_ = false;
    Area touch_area_ = Area::Chat;
    size_t touch_modal_ = 0;
    VelocityTracker touch_vt_;

    // Sticks.
    StickStepper lstep_;
    int64_t stick_ms_ = 0, tick_ms_ = 0;
    std::deque<Toast> toasts_;
    std::mutex toast_mu_;

    // Dialog state for the engine's requests.
    std::string perm_id_;
    PermissionRequest perm_;
    Scroller perm_sc_;
    std::vector<Line> perm_lines_;
    std::string perm_lines_id_;
    std::string question_id_;
    std::set<std::string> waiting_;    // top-level sessions with a prompt not on screen
    std::set<std::string> notified_;   // requests already toasted
    QuestionRequest question_;
    size_t q_index_ = 0;
    int q_sel_ = 0;
    std::vector<std::string> q_selected_;   // for multiple-choice questions
    Json q_answers_;

    // Cached status values.
    std::string agent_ = "build", model_ref_, title_, cwd_ = "/";
    int64_t ctx_tokens_ = 0, ctx_limit_ = 0;
    double cost_ = 0;
    // What the side panel shows beside them.
    bool side_open_ = false;          // opened over the chat, on a narrow screen
    bool child_ = false;              // a sub-agent's session: no panel, as in OpenCode
    double child_cost_ = 0;           // what its sub-agents' sessions cost
    std::vector<mcp::Status> side_mcp_;
    std::string branch_, side_sid_, side_cwd_;
    int64_t side_ms_ = 0;
    bool side_shown_ = false;
    bool busy_ = false;
    bool was_busy_ = false;
    int64_t busy_since_ = 0;
    int64_t turn_start_ = 0;
    int64_t last_b_ = 0;
    std::string retry_msg_;   // guarded by toast_mu_
    std::vector<Todo> todos_;
    int64_t frame_ms_ = 0;
    int64_t last_info_ = 0;
    std::string clock_;        // 14:05
    std::string clock_secs_;   // 14:05:09
    std::string open_for_;     // how long OpenCodeNX has been open: 0:12:34
    time_t clock_now_ = 0;
    time_t opened_ = time(nullptr);
    int clock_h_ = 0, clock_m_ = 0, clock_s_ = 0;
    int battery_ = -1;
    bool charging_ = false;

    // Redrawing only on change.
    uint64_t drawn_key_ = 0;
    int64_t drawn_ms_ = 0;
    size_t toasts_seen_ = 0;
    // The performance overlay: one-second windows.
    struct Perf {
        int64_t start_us = 0, work_us = 0, frame_us = 0, worst_us = 0;
        int frames = 0;
        // Shown: the last complete window.
        int fps = 0, calls = 0;
        float cpu = 0, frame_ms = 0, worst_ms = 0;
        uint64_t mem_used = 0, mem_total = 0;
        int64_t window = 0;   // counts windows, so the overlay redraws once each
    } perf_;

    int sub_ = 0;
    std::atomic<bool> dirty_{true};
    std::atomic<bool> claude_busy_{false};   // a claude.ai login exchange is running
    bool quit_ = false;
};

}  // namespace oc::ui
