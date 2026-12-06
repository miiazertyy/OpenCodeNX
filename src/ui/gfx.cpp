// gfx.cpp — see gfx.hpp.
#include "gfx.hpp"

#include <algorithm>
#include <cmath>

#include "core/util.hpp"

namespace oc::ui {

const std::vector<Theme>& themes() {
    // name, bg, panel, element, border, text, muted, primary, secondary, accent, error, warning, success, info,
    // diff_add, diff_add_bg, diff_del, diff_del_bg, heading, code, link, quote
    static const std::vector<Theme> t = {
        {"opencode", 0x0a0a0a, 0x141414, 0x1e1e1e, 0x3c3c3c, 0xeeeeee, 0x808080, 0xfab283, 0x5c9cf5, 0x9d7cd8, 0xe06c75, 0xf5a742, 0x7fd88f,
         0x56b6c2, 0x4fd6be, 0x1c2b26, 0xe06c75, 0x2c1a1d, 0x9d7cd8, 0x7fd88f, 0x5c9cf5, 0xe5c07b},
        {"tokyonight", 0x1a1b26, 0x1f2335, 0x292e42, 0x3b4261, 0xc0caf5, 0x737aa2, 0x7aa2f7, 0xbb9af7, 0xff9e64, 0xf7768e, 0xe0af68, 0x9ece6a,
         0x7dcfff, 0x9ece6a, 0x20303b, 0xf7768e, 0x37222c, 0xbb9af7, 0x9ece6a, 0x7dcfff, 0xe0af68},
        {"catppuccin", 0x1e1e2e, 0x181825, 0x313244, 0x45475a, 0xcdd6f4, 0x7f849c, 0xcba6f7, 0x89b4fa, 0xf5c2e7, 0xf38ba8, 0xfab387, 0xa6e3a1,
         0x94e2d5, 0xa6e3a1, 0x24312b, 0xf38ba8, 0x3a2430, 0xcba6f7, 0xa6e3a1, 0x89b4fa, 0xf9e2af},
        {"gruvbox", 0x282828, 0x32302f, 0x3c3836, 0x504945, 0xebdbb2, 0x928374, 0xfe8019, 0x83a598, 0xd3869b, 0xfb4934, 0xfabd2f, 0xb8bb26,
         0x8ec07c, 0xb8bb26, 0x32361a, 0xfb4934, 0x3c1f1e, 0xfabd2f, 0xb8bb26, 0x83a598, 0xd3869b},
        {"nord", 0x2e3440, 0x3b4252, 0x434c5e, 0x4c566a, 0xeceff4, 0x8a93a6, 0x88c0d0, 0x81a1c1, 0xb48ead, 0xbf616a, 0xebcb8b, 0xa3be8c,
         0x8fbcbb, 0xa3be8c, 0x354239, 0xbf616a, 0x45343a, 0x88c0d0, 0xa3be8c, 0x81a1c1, 0xebcb8b},
        {"matrix", 0x000000, 0x050f05, 0x0a1a0a, 0x145214, 0x5dff5d, 0x2e8b2e, 0x00ff41, 0x39ff14, 0x7fff00, 0xff3c3c, 0xd4ff00, 0x00ff41,
         0x5dff5d, 0x00ff41, 0x062b06, 0xff3c3c, 0x2b0606, 0x7fff00, 0x39ff14, 0x00ff41, 0x9dff9d},
        {"light", 0xfafafa, 0xf0f0f0, 0xe6e6e6, 0xcccccc, 0x1a1a1a, 0x6e6e6e, 0xd9730d, 0x3b7dd8, 0x8a5cd1, 0xd1383d, 0xb5730d, 0x2e8b3e,
         0x1c8c99, 0x2e8b3e, 0xdff3e3, 0xd1383d, 0xf8e0e1, 0x8a5cd1, 0x2e8b3e, 0x3b7dd8, 0x9a6b00},
    };
    return t;
}

const Theme& theme_by_name(const std::string& name) {
    for (const auto& t : themes())
        if (name == t.name) return t;
    return themes()[0];
}

uint32_t blend(uint32_t a, uint32_t b, float t) {
    auto ch = [&](int s) {
        int x = (int)((a >> s) & 0xff), y = (int)((b >> s) & 0xff);
        return (uint32_t)std::clamp((int)(x + (y - x) * t), 0, 255) << s;
    };
    return ch(16) | ch(8) | ch(0);
}

static void set_color(SDL_Renderer* r, uint32_t c, uint8_t a = 255) {
    SDL_SetRenderDrawColor(r, (c >> 16) & 0xff, (c >> 8) & 0xff, c & 0xff, a);
}

TTF_Font* Gfx::open(const FontSource& s, int px) {
    if (s.data) return TTF_OpenFontRW(SDL_RWFromConstMem(s.data, (int)s.size), 1, px);
    if (!s.path.empty()) return TTF_OpenFont(s.path.c_str(), px);
    return nullptr;
}

bool Gfx::init(SDL_Renderer* r, int px, const FontSource& regular, const FontSource& bold, const FontSource& italic,
               const std::vector<FontSource>& fallbacks, std::string* err) {
    r_ = r;
    regular_ = regular;
    bold_ = bold;
    italic_ = italic;
    fallback_src_ = fallbacks;
    if (!set_size(px)) {
        if (err) *err = std::string("cannot open the UI font: ") + TTF_GetError();
        return false;
    }
    return true;
}

void Gfx::free_fonts() {
    for (auto& f : main_) {
        if (f) TTF_CloseFont(f);
        f = nullptr;
    }
    for (auto* f : fallbacks_)
        if (f) TTF_CloseFont(f);
    fallbacks_.clear();
}

void Gfx::clear_cache() {
    for (auto* t : pages_) SDL_DestroyTexture(t);
    pages_.clear();
    cache_.clear();
    pen_x_ = pen_y_ = row_h_ = 0;
}

bool Gfx::set_size(int px) {
    free_fonts();
    clear_cache();
    px_ = px;
    main_[0] = open(regular_, px);
    if (!main_[0]) return false;
    main_[1] = open(bold_, px);
    main_[2] = open(italic_, px);
    if (!main_[1]) { main_[1] = open(regular_, px); if (main_[1]) TTF_SetFontStyle(main_[1], TTF_STYLE_BOLD); }
    if (!main_[2]) { main_[2] = open(regular_, px); if (main_[2]) TTF_SetFontStyle(main_[2], TTF_STYLE_ITALIC); }
    for (const auto& f : fallback_src_)
        if (TTF_Font* t = open(f, px)) fallbacks_.push_back(t);
    ascent_ = TTF_FontAscent(main_[0]);
    line_h_ = std::max(TTF_FontLineSkip(main_[0]), TTF_FontHeight(main_[0])) + 2;
    int adv = 0;
    TTF_GlyphMetrics32(main_[0], 'M', nullptr, nullptr, nullptr, nullptr, &adv);
    char_w_ = adv > 0 ? adv : px / 2;
    return true;
}

void Gfx::shutdown() {
    free_fonts();
    clear_cache();
}

const Gfx::Glyph& Gfx::glyph(uint32_t cp, uint8_t style) {
    uint8_t s = style & (kBold | kItalic);
    uint64_t key = ((uint64_t)s << 32) | cp;
    auto it = cache_.find(key);
    if (it != cache_.end()) return it->second;
    Glyph g;
    // Pick the font: the monospace face, else the first fallback that has it.
    TTF_Font* f = main_[(s & kBold) ? 1 : (s & kItalic) ? 2 : 0];
    if (!f) f = main_[0];
    if (cp >= 0x10000 || !TTF_GlyphIsProvided32(f, cp)) {
        TTF_Font* found = nullptr;
        if (TTF_GlyphIsProvided32(main_[0], cp)) found = main_[0];
        for (auto* fb : fallbacks_) {
            if (found) break;
            if (TTF_GlyphIsProvided32(fb, cp)) found = fb;
        }
        if (found) f = found;
        else if (cp != '?') {
            g = glyph('?', style);
            return cache_[key] = g;
        }
    }
    if (cp == ' ' || cp == '\t' || cp < 32) {
        TTF_GlyphMetrics32(f, ' ', nullptr, nullptr, nullptr, nullptr, &g.advance);
        if (cp == '\t') g.advance *= 4;
        return cache_[key] = g;
    }
    std::string utf8;
    utf8_append(utf8, cp);
    SDL_Color white{255, 255, 255, 255};
    SDL_Surface* surf = TTF_RenderUTF8_Blended(f, utf8.c_str(), white);
    if (!surf) return cache_[key] = g;
    int adv = 0;
    TTF_GlyphMetrics32(f, cp, nullptr, nullptr, nullptr, nullptr, &adv);
    g.advance = adv > 0 ? adv : surf->w;
    // Align baselines of fallback fonts with the main font.
    g.y_off = ascent_ - TTF_FontAscent(f);
    SDL_Surface* conv = SDL_ConvertSurfaceFormat(surf, SDL_PIXELFORMAT_ARGB8888, 0);
    SDL_FreeSurface(surf);
    if (!conv) return cache_[key] = g;
    int w = conv->w, h = conv->h;
    if (pen_x_ + w + 1 > page_w_) { pen_x_ = 0; pen_y_ += row_h_ + 1; row_h_ = 0; }
    if (pages_.empty() || pen_y_ + h + 1 > page_h_) {
        SDL_Texture* t = SDL_CreateTexture(r_, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STATIC, page_w_, page_h_);
        if (!t) { SDL_FreeSurface(conv); return cache_[key] = g; }
        SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND);
        std::vector<uint32_t> zero((size_t)page_w_ * page_h_, 0);
        SDL_UpdateTexture(t, nullptr, zero.data(), page_w_ * 4);
        pages_.push_back(t);
        pen_x_ = pen_y_ = row_h_ = 0;
    }
    SDL_Rect dst{pen_x_, pen_y_, w, h};
    SDL_UpdateTexture(pages_.back(), &dst, conv->pixels, conv->pitch);
    SDL_FreeSurface(conv);
    g.page = (int)pages_.size() - 1;
    g.src = dst;
    pen_x_ += w + 1;
    row_h_ = std::max(row_h_, h);
    return cache_[key] = g;
}

int Gfx::advance(uint32_t cp, uint8_t style) { return glyph(cp, style).advance; }

int Gfx::width(const std::string& s, uint8_t style) {
    int w = 0;
    size_t i = 0;
    while (i < s.size()) w += glyph(utf8_next(s, i), style).advance;
    return w;
}

int Gfx::text(int x, int y, const std::string& s, uint32_t color, uint8_t style, int max_w) {
    size_t i = 0;
    int start = x;
    uint8_t cr = (color >> 16) & 0xff, cg = (color >> 8) & 0xff, cb = color & 0xff;
    while (i < s.size()) {
        uint32_t cp = utf8_next(s, i);
        if (cp == '\n') continue;
        const Glyph& g = glyph(cp, style);
        if (max_w >= 0 && x + g.advance - start > max_w) break;
        if (g.page >= 0) {
            SDL_Texture* t = pages_[(size_t)g.page];
            SDL_SetTextureColorMod(t, cr, cg, cb);
            SDL_Rect dst{x, y + g.y_off, g.src.w, g.src.h};
            SDL_RenderCopy(r_, t, &g.src, &dst);
        }
        x += g.advance;
    }
    if (style & kUnderline) fill(start, y + ascent_ + 2, x - start, 1, color);
    return x;
}

void Gfx::fill(int x, int y, int w, int h, uint32_t color, uint8_t alpha) {
    if (w <= 0 || h <= 0) return;
    SDL_SetRenderDrawBlendMode(r_, alpha == 255 ? SDL_BLENDMODE_NONE : SDL_BLENDMODE_BLEND);
    set_color(r_, color, alpha);
    SDL_Rect rc{x, y, w, h};
    SDL_RenderFillRect(r_, &rc);
}

void Gfx::rect(int x, int y, int w, int h, uint32_t color) {
    set_color(r_, color);
    SDL_Rect rc{x, y, w, h};
    SDL_RenderDrawRect(r_, &rc);
}

void Gfx::hline(int x, int y, int w, uint32_t color) { fill(x, y, w, 1, color); }
void Gfx::vline(int x, int y, int h, uint32_t color) { fill(x, y, 1, h, color); }

void Gfx::round_fill(int x, int y, int w, int h, int radius, uint32_t color, uint8_t alpha) {
    radius = std::min({radius, w / 2, h / 2});
    if (radius <= 0) { fill(x, y, w, h, color, alpha); return; }
    fill(x, y + radius, w, h - 2 * radius, color, alpha);
    for (int i = 0; i < radius; i++) {
        float dy = (float)(radius - i) - 0.5f;
        int dx = radius - (int)std::lround(std::sqrt((float)(radius * radius) - dy * dy));
        fill(x + dx, y + i, w - 2 * dx, 1, color, alpha);
        fill(x + dx, y + h - 1 - i, w - 2 * dx, 1, color, alpha);
    }
}

void Gfx::clip(int x, int y, int w, int h) {
    SDL_Rect rc{x, y, w, h};
    SDL_RenderSetClipRect(r_, &rc);
}

void Gfx::unclip() { SDL_RenderSetClipRect(r_, nullptr); }

int Gfx::button_hint(int x, int y, const char* button, const std::string& label, uint32_t fg, uint32_t key_bg, uint32_t key_fg) {
    int bw = width(button, kBold) + 10;
    round_fill(x, y + 2, bw, line_h_ - 4, (line_h_ - 4) / 2, key_bg);
    text(x + 5, y, button, key_fg, kBold);
    x += bw + 6;
    x = text(x, y, label, fg);
    return x + 16;
}

}  // namespace oc::ui
