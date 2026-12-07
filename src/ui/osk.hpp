// osk.hpp — OpenCodeNX's own on-screen keyboard: drawn in the app, typed with
// the touch screen or the controller, with layouts for many languages, long
// press for accents, a suggestion bar and a cursor you can move. What the keys
// type lives in core/keyboard.hpp; this file is how it looks and feels.
#pragma once
#include <SDL.h>

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "buttons.hpp"
#include "core/keyboard.hpp"
#include "gfx.hpp"

namespace oc::ui {

struct Suggestion {
    std::string label;    // shown
    std::string detail;   // shown after it, muted
    std::string text;     // replaces the word before the cursor
    std::string extra;    // characters that belong to that word ("/@._-" for paths)
};

struct OskSettings {
    std::vector<std::string> layouts{"en-us"};
    std::string place = "docked";   // docked | floating | split | left | right (one-handed)
    float scale = 1.0f;             // key size
    float opacity = 1.0f;
    bool code_row = false;
    bool suggest = true;
    bool dual = false;              // each stick points at a key on its half; L and R type them
    int float_x = -1, float_y = -1;
};

enum class OskEvent { Enter, Hide, Tab, Moved };

// A wrapped line of text being edited: [start, end) in bytes, without the
// newline that may end it.
struct EditLine {
    size_t start = 0, end = 0;
};
std::vector<EditLine> wrap_edit(Gfx& g, const std::string& s, int width, uint8_t style = kRegular);
int edit_line_of(const std::vector<EditLine>& lines, size_t offset);
size_t edit_offset_at(Gfx& g, const std::string& s, const EditLine& l, int x, uint8_t style = kRegular);
int edit_x_of(Gfx& g, const std::string& s, const EditLine& l, size_t offset, uint8_t style = kRegular);

class Osk {
public:
    void configure(const OskSettings& s, std::vector<kb::Layout> custom);
    const OskSettings& settings() const { return set_; }
    const kb::Layout& layout() const;
    void show(bool focus = false);   // focus: show the controller's highlight at once
    void hide();
    bool shown() const { return shown_; }

    // The field being edited.
    std::string enter_label = "send";
    bool autocap = false;    // capitals at the start of sentences
    bool multiline = true;   // shift + enter types a new line

    // The height covered at the bottom of an sw×sh screen, for what is above
    // to make room (docked and split); 0 when floating or hidden.
    int reserved(Gfx& g, int sw, int sh);
    bool contains(int x, int y) const;   // on the keyboard, as last drawn

    void draw(Gfx& g, const Theme& th, int sw, int sh, const kb::Editor& ed, int64_t now);

    bool press(Btn b, kb::Editor& ed, int64_t now);   // true: the keyboard used it
    void release(Btn b, kb::Editor& ed, int64_t now);
    bool touch_down(int x, int y, kb::Editor& ed, int64_t now);   // true: on the keyboard; it follows this finger
    void touch_move(int x, int y, kb::Editor& ed, int64_t now);
    void touch_up(int x, int y, kb::Editor& ed, int64_t now);
    bool touching() const { return touch_ != Touch::None; }
    void tick(kb::Editor& ed, int64_t now);   // long presses and repeats
    // Dual-stick typing: the sticks' positions, every frame (up is positive).
    void sticks(float lx, float ly, float rx, float ry);
    bool dual() const { return set_.dual; }
    // ZL held on a floating keyboard: the right stick moves it.
    bool moving() const { return zl_down_ && set_.place == "floating"; }
    void nudge(float dx, float dy);
    bool animating(int64_t now) const;       // a timer runs: draw again soon
    uint64_t state_key() const;              // changes when the keyboard looks different

    std::function<std::vector<Suggestion>(const kb::Editor&)> suggest;
    std::function<void(OskEvent)> on_event;
    std::function<void()> on_click;   // a key was typed (for the rumble)
    std::string clipboard;

private:
    struct Placed {
        kb::Key key;
        SDL_Rect rc{0, 0, 0, 0};
        int row = 0;
    };
    enum class Touch { None, Key, Popup, Cursor, Handle, Suggestion };

    void build(Gfx& g, int sw, int sh);
    void sync(const kb::Editor& ed);
    std::vector<std::vector<kb::Key>> rows() const;
    std::vector<std::string> alternatives(const kb::Key& k) const;
    int key_at(int x, int y) const;
    void activate(const kb::Key& k, kb::Editor& ed, int64_t now);
    void type(const std::string& s, kb::Editor& ed, int64_t now);
    void backspace(kb::Editor& ed, bool word);
    void shift_key(int64_t now);
    void ctrl_combo(const std::string& s, kb::Editor& ed);
    void apply(const Suggestion& s, kb::Editor& ed);
    void open_popup(int idx);
    void move_focus(int dx, int dy);
    void emit(OskEvent e) { if (on_event) on_event(e); }
    bool shifted() const { return shift_ > 0; }

    OskSettings set_;
    std::vector<kb::Layout> custom_;
    std::vector<const kb::Layout*> lays_;
    size_t lay_ = 0;
    bool shown_ = false;
    int page_ = 0;       // 0 letters, 1 and 2 symbols
    int shift_ = 0;      // 0 off, 1 once, 2 caps lock
    bool shift_auto_ = false;   // shift came from a capital at the start of a sentence
    int64_t shift_ms_ = 0;
    bool ctrl_ = false;
    bool katakana_ = false;
    int64_t space_ms_ = 0;

    // Geometry from the last draw.
    std::vector<Placed> keys_;
    std::vector<SDL_Rect> panels_, sug_rc_;
    SDL_Rect handle_{0, 0, 0, 0};
    int sug_h_ = 0, kh_ = 0, gap_ = 0;
    int built_w_ = 0, built_h_ = 0;
    uint64_t built_sig_ = 0;

    // Suggestions, for the text they were made for.
    std::vector<Suggestion> sugs_;
    std::string sync_text_;
    size_t sync_cur_ = (size_t)-1;
    bool synced_ = false;

    // Controller.
    int focus_ = -1, focus_sug_ = -1;
    bool show_focus_ = false;
    bool releases_ = false;   // the platform reports released buttons (for holding A and B)
    bool a_down_ = false, b_down_ = false;
    bool zl_down_ = false, zl_used_ = false;
    float nudge_x_ = 0, nudge_y_ = 0;
    int dual_l_ = -1, dual_r_ = -1;
    int a_key_ = -1;
    int64_t a_since_ = 0, b_next_ = 0, b_since_ = 0;

    // Touch.
    Touch touch_ = Touch::None;
    int pressed_ = -1, sug_pressed_ = -1;
    int64_t press_ms_ = 0, rep_next_ = 0;
    int tx0_ = 0, ty0_ = 0, drag_x_ = 0, char_w_ = 10;
    int hx0_ = 0, hy0_ = 0;   // the floating keyboard's corner when the drag started

    // Long-press alternatives.
    bool popup_ = false;
    int pop_key_ = -1, pop_sel_ = 0;
    std::vector<std::string> pop_;
    std::vector<SDL_Rect> pop_rc_;
};

}  // namespace oc::ui
