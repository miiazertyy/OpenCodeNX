// gfx.cpp — see gfx.hpp.
#include "gfx.hpp"

#include <cstring>

#include <algorithm>
#include <cmath>
#include <cstdio>

#include "core/util.hpp"
#include "core/zip.hpp"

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

std::string theme_label(const std::string& name) {
    static const std::pair<const char*, const char*> labels[] = {
        {"opencode", "OpenCode"}, {"tokyonight", "Tokyo Night"}, {"catppuccin", "Catppuccin"},
        {"gruvbox", "Gruvbox"},   {"nord", "Nord"},              {"matrix", "Matrix"},
        {"light", "Light"},
    };
    for (const auto& l : labels)
        if (name == l.first) return l.second;
    return name;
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
    if (s.path.empty()) return nullptr;
    auto packed = [&](const char* ext) { return s.path.size() > 3 && s.path.compare(s.path.size() - 3, 3, ext) == 0; };
    bool br = packed(".br");
    if (!br && !packed(".gz")) return TTF_OpenFont(s.path.c_str(), px);
    auto it = unpacked_.find(s.path);
    if (it == unpacked_.end()) {
        std::string z, ttf;
        if (FILE* f = fopen(s.path.c_str(), "rb")) {
            char buf[64 * 1024];
            size_t n;
            while ((n = fread(buf, 1, sizeof buf, f)) > 0) z.append(buf, n);
            fclose(f);
        }
        if (z.empty() || !(br ? zip::unbrotli(z, ttf, 32u << 20) : zip::gunzip(z, ttf, 32u << 20))) return nullptr;
        it = unpacked_.emplace(s.path, std::move(ttf)).first;
    }
    return TTF_OpenFontRW(SDL_RWFromConstMem(it->second.data(), (int)it->second.size()), 1, px);
}

bool Gfx::init(SDL_Renderer* r, int px, const FontSource& regular, const FontSource& bold, const FontSource& italic,
               const std::vector<FontSource>& fallbacks, std::string* err) {
    r_ = r;
    return init_fonts(px, regular, bold, italic, fallbacks, err);
}

bool Gfx::init(const Canvas& c, int px, const FontSource& regular, const FontSource& bold, const FontSource& italic,
               const std::vector<FontSource>& fallbacks, std::string* err) {
    r_ = nullptr;
    set_canvas(c);
    return init_fonts(px, regular, bold, italic, fallbacks, err);
}

bool Gfx::init_fonts(int px, const FontSource& regular, const FontSource& bold, const FontSource& italic,
                     const std::vector<FontSource>& fallbacks, std::string* err) {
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

void Gfx::set_canvas(const Canvas& c) {
    cv_ = c;
    if (!clipped_) clip_ = SDL_Rect{0, 0, c.w, c.h};
    else {
        int x1 = std::min(clip_.x + clip_.w, c.w), y1 = std::min(clip_.y + clip_.h, c.h);
        clip_.w = std::max(0, x1 - clip_.x);
        clip_.h = std::max(0, y1 - clip_.y);
    }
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
    flush();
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
    for (bool chinese : {chinese_, !chinese_})
        for (const auto& f : fallback_src_)
            if (f.chinese == chinese)
                if (TTF_Font* t = open(f, px)) fallbacks_.push_back(t);
    ascent_ = TTF_FontAscent(main_[0]);
    line_h_ = std::max(TTF_FontLineSkip(main_[0]), TTF_FontHeight(main_[0])) + 2;
    int adv = 0;
    TTF_GlyphMetrics32(main_[0], 'M', nullptr, nullptr, nullptr, nullptr, &adv);
    char_w_ = adv > 0 ? adv : px / 2;
    return true;
}

void Gfx::shutdown() {
    snap_drop();
    free_fonts();
    clear_cache();
    for (size_t i = 0; i < pics_.size(); i++) drop_image((int)i);
    pics_.clear();
    unpacked_.clear();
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
    if (soft()) {   // the coverage alone, drawn by soft_glyph
        g.mask.resize((size_t)w * h);
        for (int y = 0; y < h; y++) {
            const uint32_t* row = (const uint32_t*)((const uint8_t*)conv->pixels + (size_t)y * conv->pitch);
            for (int x = 0; x < w; x++) g.mask[(size_t)y * w + x] = (uint8_t)(row[x] >> 24);
        }
        SDL_FreeSurface(conv);
        g.page = 0;
        g.src = SDL_Rect{0, 0, w, h};
        return cache_[key] = std::move(g);
    }
    if (pen_x_ + w + 1 > page_w_) { pen_x_ = 0; pen_y_ += row_h_ + 1; row_h_ = 0; }
    if (pages_.empty() || pen_y_ + h + 1 > page_h_) {
        if (new_page() < 0) { SDL_FreeSurface(conv); return cache_[key] = g; }
        if (pen_x_ + w + 1 > page_w_) { pen_x_ = 0; pen_y_ += row_h_ + 1; row_h_ = 0; }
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

// A glyph page starts with a white 4x4 square, which rectangles sample, so
// they join the same batch as the text around them.
int Gfx::new_page() {
    SDL_Texture* t = SDL_CreateTexture(r_, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STATIC, page_w_, page_h_);
    if (!t) return -1;
    SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND);
    std::vector<uint32_t> px((size_t)page_w_ * page_h_, 0);
    for (int y = 0; y < 4; y++)
        for (int x = 0; x < 4; x++) px[(size_t)y * page_w_ + x] = 0xffffffffu;
    SDL_UpdateTexture(t, nullptr, px.data(), page_w_ * 4);
    pages_.push_back(t);
    pen_x_ = 5;
    pen_y_ = 0;
    row_h_ = 4;
    return (int)pages_.size() - 1;
}

void Gfx::quad(int page, const SDL_Rect& src, float x, float y, float w, float h, uint32_t color, uint8_t alpha) {
    if (page != batch_page_) {
        flush();
        batch_page_ = page;
    }
    float iw = 1.0f / (float)page_w_, ih = 1.0f / (float)page_h_;
    float u0 = src.x * iw, v0 = src.y * ih, u1 = (src.x + src.w) * iw, v1 = (src.y + src.h) * ih;
    SDL_Color c{(Uint8)((color >> 16) & 0xff), (Uint8)((color >> 8) & 0xff), (Uint8)(color & 0xff), alpha};
    int base = (int)verts_.size();
    verts_.push_back(SDL_Vertex{{x, y}, c, {u0, v0}});
    verts_.push_back(SDL_Vertex{{x + w, y}, c, {u1, v0}});
    verts_.push_back(SDL_Vertex{{x + w, y + h}, c, {u1, v1}});
    verts_.push_back(SDL_Vertex{{x, y + h}, c, {u0, v1}});
    const int q[6] = {0, 1, 2, 0, 2, 3};
    for (int i : q) idx_.push_back(base + i);
}

void Gfx::flush() {
    if (soft()) return;
    if (!verts_.empty() && batch_page_ >= 0 && batch_page_ < (int)pages_.size()) {
        SDL_RenderGeometry(r_, pages_[(size_t)batch_page_], verts_.data(), (int)verts_.size(), idx_.data(), (int)idx_.size());
        calls_++;
    }
    verts_.clear();
    idx_.clear();
    batch_page_ = -1;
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
    while (i < s.size()) {
        uint32_t cp = utf8_next(s, i);
        if (cp == '\n') continue;
        const Glyph& g = glyph(cp, style);
        if (max_w >= 0 && x + g.advance - start > max_w) break;
        if (g.page >= 0) {
            if (soft()) soft_glyph(x, y + g.y_off, g, color);
            else quad(g.page, g.src, (float)x, (float)(y + g.y_off), (float)g.src.w, (float)g.src.h, color, 255);
        }
        x += g.advance;
    }
    if (style & kUnderline) fill(start, y + ascent_ + 2, x - start, 1, color);
    return x;
}

void Gfx::fill(int x, int y, int w, int h, uint32_t color, uint8_t alpha) {
    if (w <= 0 || h <= 0) return;
    if (soft()) {
        soft_fill(x, y, w, h, color, alpha);
        return;
    }
    if (pages_.empty() && new_page() < 0) {
        SDL_SetRenderDrawBlendMode(r_, alpha == 255 ? SDL_BLENDMODE_NONE : SDL_BLENDMODE_BLEND);
        set_color(r_, color, alpha);
        SDL_Rect rc{x, y, w, h};
        SDL_RenderFillRect(r_, &rc);
        calls_++;
        return;
    }
    // The white square's middle: every texel around it is white too.
    static const SDL_Rect white{2, 2, 0, 0};
    quad(batch_page_ >= 0 ? batch_page_ : (int)pages_.size() - 1, white, (float)x, (float)y, (float)w, (float)h, color, alpha);
}

void Gfx::fill_round(int x, int y, int w, int h, int r, uint32_t color, uint8_t alpha) {
    if (w <= 0 || h <= 0) return;
    r = std::min({r, w / 2, h / 2});
    if (r <= 0) {
        fill(x, y, w, h, color, alpha);
        return;
    }
    // Each corner row is inset by where the circle crosses it; the pixel the
    // edge cuts gets the part of it that is covered.
    for (int i = 0; i < r; i++) {
        float dy = (float)r - (float)i - 0.5f;
        float in = (float)r - std::sqrt(std::max(0.0f, (float)(r * r) - dy * dy));
        int full = (int)std::ceil(in);
        float part = (float)full - in;
        int span = w - 2 * full;
        for (int yy : {y + i, y + h - 1 - i}) {
            if (span > 0) fill(x + full, yy, span, 1, color, alpha);
            if (full > 0 && part > 0.08f) {
                uint8_t pa = (uint8_t)std::lround((float)alpha * part);
                fill(x + full - 1, yy, 1, 1, color, pa);
                fill(x + w - full, yy, 1, 1, color, pa);
            }
        }
    }
    fill(x, y + r, w, h - 2 * r, color, alpha);
}

void Gfx::rect(int x, int y, int w, int h, uint32_t color) {
    if (w <= 0 || h <= 0) return;
    fill(x, y, w, 1, color);
    if (h > 1) fill(x, y + h - 1, w, 1, color);
    if (h > 2) {
        fill(x, y + 1, 1, h - 2, color);
        if (w > 1) fill(x + w - 1, y + 1, 1, h - 2, color);
    }
}

void Gfx::hline(int x, int y, int w, uint32_t color) { fill(x, y, w, 1, color); }
void Gfx::vline(int x, int y, int h, uint32_t color) { fill(x, y, 1, h, color); }

static inline uint32_t mix(uint32_t d, uint32_t s, unsigned a);

int Gfx::add_image(const uint32_t* rgba, int w, int h) {
    if (!rgba || w <= 0 || h <= 0) return -1;
    size_t id = 0;
    while (id < pics_.size() && pics_[id].used) id++;
    if (id == pics_.size()) pics_.emplace_back();
    Pic& p = pics_[id];
    p = Pic();
    p.w = w;
    p.h = h;
    if (soft()) {
        p.px.assign(rgba, rgba + (size_t)w * h);
    } else {
        p.tex = SDL_CreateTexture(r_, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, w, h);
        if (!p.tex) return -1;
        SDL_UpdateTexture(p.tex, nullptr, rgba, w * 4);
    }
    p.used = true;
    return (int)id;
}

void Gfx::drop_image(int id) {
    if (id < 0 || id >= (int)pics_.size() || !pics_[(size_t)id].used) return;
    Pic& p = pics_[(size_t)id];
    if (p.tex) SDL_DestroyTexture(p.tex);
    p = Pic();
}

void Gfx::image(int id, int x, int y) {
    if (id < 0 || id >= (int)pics_.size() || !pics_[(size_t)id].used) return;
    const Pic& p = pics_[(size_t)id];
    if (!soft()) {
        flush();
        SDL_Rect dst{x, y, p.w, p.h};
        SDL_RenderCopy(r_, p.tex, nullptr, &dst);
        calls_++;
        return;
    }
    if (!cv_.px) return;
    int x0 = std::max(x, clip_.x), y0 = std::max(y, clip_.y);
    int x1 = std::min(x + p.w, clip_.x + clip_.w), y1 = std::min(y + p.h, clip_.y + clip_.h);
    if (x0 >= x1 || y0 >= y1) return;
    calls_++;
    for (int yy = y0; yy < y1; yy++) {
        uint32_t* row = cv_.px + (size_t)yy * cv_.pitch;
        const uint32_t* src = p.px.data() + (size_t)(yy - y) * p.w - x;
        for (int xx = x0; xx < x1; xx++) {
            uint32_t s = src[xx];
            unsigned a = s >> 24;
            if (a == 255) row[xx] = s;
            else if (a) row[xx] = mix(row[xx], s, a);
        }
    }
}

bool Gfx::snap_begin(int w, int h) {
    if (w <= 0 || h <= 0 || snapping_) return false;
    flush();
    snap_ok_ = false;
    if (!soft()) {
        if (!SDL_RenderTargetSupported(r_)) return false;
        if (snap_tex_ && (snap_w_ != w || snap_h_ != h)) {
            SDL_DestroyTexture(snap_tex_);
            snap_tex_ = nullptr;
        }
        if (!snap_tex_) {
            snap_tex_ = SDL_CreateTexture(r_, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_TARGET, w, h);
            if (!snap_tex_) return false;
            SDL_SetTextureBlendMode(snap_tex_, SDL_BLENDMODE_NONE);
        }
        if (SDL_SetRenderTarget(r_, snap_tex_) != 0) return false;
        SDL_RenderSetClipRect(r_, nullptr);
    } else {
        if (!cv_.px) return false;
        snap_px_.resize((size_t)w * h);
        snap_saved_ = cv_;
        bool was_clipped = clipped_;
        clipped_ = false;
        set_canvas(Canvas{snap_px_.data(), w, h, w});
        clipped_ = was_clipped;
        clip_ = SDL_Rect{0, 0, w, h};
    }
    snap_w_ = w;
    snap_h_ = h;
    snapping_ = true;
    return true;
}

void Gfx::snap_end() {
    if (!snapping_) return;
    flush();
    snapping_ = false;
    snap_ok_ = true;
    if (!soft()) {
        SDL_SetRenderTarget(r_, nullptr);
        SDL_RenderSetClipRect(r_, nullptr);
    } else {
        clipped_ = false;
        set_canvas(snap_saved_);
    }
}

void Gfx::snap_draw() {
    if (!snap_ok_) return;
    if (!soft()) {
        flush();
        SDL_Rect dst{0, 0, snap_w_, snap_h_};
        SDL_RenderCopy(r_, snap_tex_, nullptr, &dst);
        calls_++;
        return;
    }
    if (!cv_.px) return;
    int w = std::min(snap_w_, cv_.w), h = std::min(snap_h_, cv_.h);
    for (int y = 0; y < h; y++)
        memcpy(cv_.px + (size_t)y * cv_.pitch, snap_px_.data() + (size_t)y * snap_w_, (size_t)w * 4);
    calls_++;
}

void Gfx::snap_drop() {
    if (snapping_) snap_end();
    if (snap_tex_) SDL_DestroyTexture(snap_tex_);
    snap_tex_ = nullptr;
    std::vector<uint32_t>().swap(snap_px_);
    snap_ok_ = false;
    snap_w_ = snap_h_ = 0;
}

void Gfx::clip(int x, int y, int w, int h) {
    if (soft()) {
        int x0 = std::max(x, 0), y0 = std::max(y, 0);
        int x1 = std::min(x + w, cv_.w), y1 = std::min(y + h, cv_.h);
        clip_ = SDL_Rect{x0, y0, std::max(0, x1 - x0), std::max(0, y1 - y0)};
        clipped_ = true;
        return;
    }
    flush();
    SDL_Rect rc{x, y, w, h};
    SDL_RenderSetClipRect(r_, &rc);
}

void Gfx::unclip() {
    if (soft()) {
        clip_ = SDL_Rect{0, 0, cv_.w, cv_.h};
        clipped_ = false;
        return;
    }
    flush();
    SDL_RenderSetClipRect(r_, nullptr);
}

// ─── Drawing into a Canvas ───────────────────────────────────────────────────

// 0xRRGGBB as the canvas's bytes R, G, B, A.
static inline uint32_t canvas_color(uint32_t c) {
    return ((c >> 16) & 0xffu) | (c & 0xff00u) | ((c & 0xffu) << 16) | 0xff000000u;
}

// d moved towards s by a/255, two channels at a time.
static inline uint32_t mix(uint32_t d, uint32_t s, unsigned a) {
    a += a >> 7;   // 0..256
    unsigned na = 256 - a;
    uint32_t rb = (((s & 0x00ff00ffu) * a + (d & 0x00ff00ffu) * na) >> 8) & 0x00ff00ffu;
    uint32_t g = (((s & 0x0000ff00u) * a + (d & 0x0000ff00u) * na) >> 8) & 0x0000ff00u;
    return rb | g | 0xff000000u;
}

void Gfx::soft_fill(int x, int y, int w, int h, uint32_t color, uint8_t alpha) {
    if (!cv_.px || alpha == 0) return;
    int x0 = std::max(x, clip_.x), y0 = std::max(y, clip_.y);
    int x1 = std::min(x + w, clip_.x + clip_.w), y1 = std::min(y + h, clip_.y + clip_.h);
    if (x0 >= x1 || y0 >= y1) return;
    calls_++;
    uint32_t c = canvas_color(color);
    for (int yy = y0; yy < y1; yy++) {
        uint32_t* row = cv_.px + (size_t)yy * cv_.pitch;
        if (alpha == 255) std::fill(row + x0, row + x1, c);
        else
            for (int xx = x0; xx < x1; xx++) row[xx] = mix(row[xx], c, alpha);
    }
}

void Gfx::soft_glyph(int x, int y, const Glyph& g, uint32_t color) {
    if (!cv_.px || g.mask.empty()) return;
    int w = g.src.w, h = g.src.h;
    int x0 = std::max(x, clip_.x), y0 = std::max(y, clip_.y);
    int x1 = std::min(x + w, clip_.x + clip_.w), y1 = std::min(y + h, clip_.y + clip_.h);
    if (x0 >= x1 || y0 >= y1) return;
    uint32_t c = canvas_color(color);
    for (int yy = y0; yy < y1; yy++) {
        uint32_t* row = cv_.px + (size_t)yy * cv_.pitch;
        const uint8_t* m = g.mask.data() + (size_t)(yy - y) * w - x;
        for (int xx = x0; xx < x1; xx++) {
            unsigned a = m[xx];
            if (a == 255) row[xx] = c;
            else if (a) row[xx] = mix(row[xx], c, a);
        }
    }
}

}  // namespace oc::ui
