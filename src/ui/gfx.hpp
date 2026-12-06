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
// The name shown to people ("OpenCode", "Tokyo Night"); the id stays lowercase.
std::string theme_label(const std::string& name);
const Theme& theme_by_name(const std::string& name);

// A font source: a file path (".ttf", or ".ttf.gz", unpacked into memory
// once), or a memory buffer (the Switch shared font).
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
    void hline(int x, int y, int w, uint32_t color);
    void vline(int x, int y, int h, uint32_t color);
    void clip(int x, int y, int w, int h);
    void unclip();

    // Text and rectangles are collected and drawn together: one draw call for
    // everything in a row that uses the same glyph page (rectangles sample a
    // white square in the page). Call flush() before presenting.
    void flush();

    // Draw calls handed to SDL since the last reset (the performance overlay).
    int draw_calls() const { return calls_; }
    void reset_stats() { calls_ = 0; }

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
    int new_page();
    void quad(int page, const SDL_Rect& src, float x, float y, float w, float h, uint32_t color, uint8_t alpha);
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
    // Unpacked .ttf.gz files by path: SDL_ttf reads from them while a font is open.
    std::unordered_map<std::string, std::string> unpacked_;
    std::unordered_map<uint64_t, Glyph> cache_;
    std::vector<SDL_Texture*> pages_;
    int page_w_ = 1024, page_h_ = 1024;
    int pen_x_ = 0, pen_y_ = 0, row_h_ = 0;
    int calls_ = 0;
    int batch_page_ = -1;
    std::vector<SDL_Vertex> verts_;
    std::vector<int> idx_;
};

uint32_t blend(uint32_t a, uint32_t b, float t);   // mix two colours

}  // namespace oc::ui
