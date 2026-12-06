// gfx.hpp — drawing for the console UI: a glyph-atlas text renderer on top of
// SDL2_ttf (monospace font + fallbacks for CJK and symbols), rectangles and
// themes. Shared by the Switch app and the desktop preview.
#pragma once
#include <SDL.h>
#include <SDL_ttf.h>

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace oc::ui {

enum Style : uint8_t { kRegular = 0, kBold = 1, kItalic = 2, kUnderline = 4 };

struct Theme {
    const char* name;
    uint32_t bg, panel, element, border, text, muted, primary, secondary, accent, error, warning, success, info;
    uint32_t diff_add, diff_add_bg, diff_del, diff_del_bg;
    uint32_t heading, code, link, quote;
};

const std::vector<Theme>& themes();
const Theme& theme_by_name(const std::string& name);

// A font source: a file path, or a memory buffer (the Switch shared font).
struct FontSource {
    std::string path;
    const void* data = nullptr;
    size_t size = 0;
};

class Gfx {
public:
    bool init(SDL_Renderer* r, int px, const FontSource& regular, const FontSource& bold, const FontSource& italic,
              const std::vector<FontSource>& fallbacks, std::string* err);
    void shutdown();
    // Rebuild with a different size (font scale setting).
    bool set_size(int px);

    SDL_Renderer* renderer() const { return r_; }
    int line_h() const { return line_h_; }
    int char_w() const { return char_w_; }
    int px() const { return px_; }

    // Draws UTF-8 text; returns the x after the last glyph.
    int text(int x, int y, const std::string& s, uint32_t color, uint8_t style = kRegular, int max_w = -1);
    int width(const std::string& s, uint8_t style = kRegular);
    int advance(uint32_t cp, uint8_t style = kRegular);

    void fill(int x, int y, int w, int h, uint32_t color, uint8_t alpha = 255);
    void rect(int x, int y, int w, int h, uint32_t color);
    void round_fill(int x, int y, int w, int h, int radius, uint32_t color, uint8_t alpha = 255);
    void hline(int x, int y, int w, uint32_t color);
    void vline(int x, int y, int h, uint32_t color);
    void clip(int x, int y, int w, int h);
    void unclip();
    // A small rounded "button" label like [A] next to a hint.
    int button_hint(int x, int y, const char* button, const std::string& label, uint32_t fg, uint32_t key_bg, uint32_t key_fg);

private:
    struct Glyph {
        int page = -1;
        SDL_Rect src{0, 0, 0, 0};
        int advance = 0;
        int y_off = 0;
    };
    struct FontSet {
        FontSource src;
        TTF_Font* font[3] = {nullptr, nullptr, nullptr};   // regular, bold, italic
    };
    const Glyph& glyph(uint32_t cp, uint8_t style);
    TTF_Font* open(const FontSource& s, int px);
    void free_fonts();
    void clear_cache();

    SDL_Renderer* r_ = nullptr;
    int px_ = 18;
    int line_h_ = 24;
    int ascent_ = 18;
    int char_w_ = 10;
    FontSource regular_, bold_, italic_;
    std::vector<FontSource> fallback_src_;
    TTF_Font* main_[3] = {nullptr, nullptr, nullptr};
    std::vector<TTF_Font*> fallbacks_;
    std::unordered_map<uint64_t, Glyph> cache_;
    std::vector<SDL_Texture*> pages_;
    int page_w_ = 1024, page_h_ = 1024;
    int pen_x_ = 0, pen_y_ = 0, row_h_ = 0;
};

uint32_t blend(uint32_t a, uint32_t b, float t);   // mix two colours

}  // namespace oc::ui
