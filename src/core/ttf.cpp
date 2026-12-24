// ttf.cpp: text from TrueType fonts (stb_truetype), drawn as coverage masks.
#include "ttf.hpp"

#include <algorithm>
#include <cstring>

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#include "../third_party/stb/stb_truetype.h"
#pragma GCC diagnostic pop

namespace oc {

namespace {
uint32_t next_cp(const std::string& s, size_t& i) {
    unsigned char c = (unsigned char)s[i++];
    if (c < 0x80) return c;
    int n = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
    uint32_t cp = c & (0x3F >> n);
    for (int k = 0; k < n && i < s.size() && ((unsigned char)s[i] & 0xC0) == 0x80; k++) cp = (cp << 6) | ((unsigned char)s[i++] & 0x3F);
    return n ? cp : 0xFFFD;
}
}  // namespace

struct TtfFont::Face {
    stbtt_fontinfo info;
    int ascent = 0, descent = 0, gap = 0;
    bool chinese = false;
};

TtfFont::TtfFont() = default;
TtfFont::~TtfFont() = default;

void TtfFont::set_chinese(bool on) {
    if (on != chinese_) cache_.clear();
    chinese_ = on;
}

bool TtfFont::add(const uint8_t* ttf, size_t size, bool chinese) {
    (void)size;
    auto f = std::make_unique<Face>();
    int off = stbtt_GetFontOffsetForIndex(ttf, 0);
    if (off < 0 || !stbtt_InitFont(&f->info, ttf, off)) return false;
    stbtt_GetFontVMetrics(&f->info, &f->ascent, &f->descent, &f->gap);
    f->chinese = chinese;
    faces_.push_back(std::move(f));
    return true;
}

const TtfFont::Glyph& TtfFont::glyph(uint32_t cp, int px) {
    uint64_t key = ((uint64_t)px << 32) | cp;
    auto it = cache_.find(key);
    if (it != cache_.end()) return it->second;
    if (cache_.size() > 1500) cache_.clear();
    if (faces_.empty()) return cache_[key];
    Face* face = faces_[0].get();
    int index = 0;
    if (chinese_ && cp >= 0x2E80)
        for (auto& f : faces_)
            if (f->chinese && (index = stbtt_FindGlyphIndex(&f->info, (int)cp)) != 0) { face = f.get(); break; }
    if (!index)
        for (auto& f : faces_)
            if ((index = stbtt_FindGlyphIndex(&f->info, (int)cp)) != 0) { face = f.get(); break; }
    if (!index && cp != '?') {
        Glyph copy = glyph(cp == 0x2026 ? '.' : '?', px);
        return cache_[key] = copy;
    }
    Glyph& g = cache_[key];
    // One scale for every face: the first one's line height.
    Face* f0 = faces_[0].get();
    float scale = stbtt_ScaleForPixelHeight(&f0->info, (float)px);
    if (face != f0) scale = scale * (float)(f0->ascent - f0->descent) / (float)(face->ascent - face->descent);
    int adv = 0, lsb = 0;
    stbtt_GetGlyphHMetrics(&face->info, index, &adv, &lsb);
    g.adv = (int)(adv * scale + 0.5f);
    int x0, y0, x1, y1;
    stbtt_GetGlyphBitmapBox(&face->info, index, scale, scale, &x0, &y0, &x1, &y1);
    g.w = x1 - x0;
    g.h = y1 - y0;
    g.xoff = x0;
    g.yoff = y0;
    if (g.w > 0 && g.h > 0) {
        g.bits.assign((size_t)g.w * g.h, 0);
        stbtt_MakeGlyphBitmap(&face->info, g.bits.data(), g.w, g.h, g.w, scale, scale, index);
    }
    return g;
}

int TtfFont::width(const std::string& s, int px) {
    int w = 0;
    for (size_t i = 0; i < s.size();) w += glyph(next_cp(s, i), px).adv;
    return w;
}

int TtfFont::draw(MaskTarget& c, int x, int y, const std::string& s, int px, uint32_t color, int max_w) {
    if (faces_.empty()) return x;
    Face* f0 = faces_[0].get();
    float scale = stbtt_ScaleForPixelHeight(&f0->info, (float)px);
    int base = y + (int)(f0->ascent * scale + 0.5f) + (line(px) - px) / 2;
    int x0 = x;
    for (size_t i = 0; i < s.size();) {
        uint32_t cp = next_cp(s, i);
        if (cp == '\n') break;
        const Glyph& g = glyph(cp, px);
        if (max_w && x + g.adv - x0 > max_w) break;
        if (!g.bits.empty()) c.mask(x + g.xoff, base + g.yoff, g.bits.data(), g.w, g.h, color);
        x += g.adv;
    }
    return x;
}

std::string TtfFont::fit(const std::string& s, int px, int w) {
    if (width(s, px) <= w) return s;
    int ell = width("\xE2\x80\xA6", px);
    std::string out;
    int cw = 0;
    for (size_t i = 0; i < s.size();) {
        size_t st = i;
        uint32_t cp = next_cp(s, i);
        if (cp == '\n') break;
        int a = glyph(cp, px).adv;
        if (cw + a + ell > w) break;
        cw += a;
        out.append(s, st, i - st);
    }
    return out + "\xE2\x80\xA6";
}

std::vector<std::string> TtfFont::wrap(const std::string& s, int px, int w) {
    std::vector<std::string> lines;
    size_t start = 0;
    while (start <= s.size()) {
        size_t nl = s.find('\n', start);
        std::string para = s.substr(start, nl == std::string::npos ? std::string::npos : nl - start);
        // Words, broken inside when one is wider than the line.
        std::string cur;
        int cw = 0;
        size_t i = 0;
        while (i < para.size()) {
            size_t sp = para.find(' ', i);
            std::string word = para.substr(i, sp == std::string::npos ? std::string::npos : sp - i + 1);
            i = sp == std::string::npos ? para.size() : sp + 1;
            int ww = width(word, px);
            if (cw + ww <= w) { cur += word; cw += ww; continue; }
            if (!cur.empty()) { lines.push_back(cur); cur.clear(); cw = 0; }
            if (ww <= w) { cur = word; cw = ww; continue; }
            for (size_t k = 0; k < word.size();) {
                size_t st = k;
                int a = glyph(next_cp(word, k), px).adv;
                if (cw + a > w && !cur.empty()) { lines.push_back(cur); cur.clear(); cw = 0; }
                cur.append(word, st, k - st);
                cw += a;
            }
        }
        while (!cur.empty() && cur.back() == ' ') cur.pop_back();
        lines.push_back(cur);
        if (nl == std::string::npos) break;
        start = nl + 1;
    }
    return lines;
}

}  // namespace oc
