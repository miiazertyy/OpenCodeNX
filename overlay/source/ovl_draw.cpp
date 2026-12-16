// ovl_draw.cpp: the overlay's drawing: a plain pixel buffer, text from
// TrueType fonts (stb_truetype), and a PNG of it for tests.
#include "ovl.hpp"

#include <algorithm>
#include <cstring>

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#include "../../src/third_party/stb/stb_truetype.h"
#pragma GCC diagnostic pop

namespace ovl {

// ── Canvas ──

namespace {
inline uint16_t pack(uint32_t c) {
    return (uint16_t)(((c >> 20) & 0xF) | (((c >> 12) & 0xF) << 4) | (((c >> 4) & 0xF) << 8) | ((c >> 28) << 12));
}
// Colour c over pixel d with coverage a (0..255); alphas add up.
inline uint16_t blend(uint16_t d, uint32_t c, unsigned a) {
    if (a == 0) return d;
    if (a >= 255) return pack(c | 0xFF000000u);
    unsigned da = (d >> 12) * 17;
    unsigned oa = a + da * (255 - a) / 255;
    if (oa == 0) return 0;
    auto ch = [&](unsigned sc, unsigned dn) {
        unsigned dc = dn * 17;
        unsigned v = (sc * a + dc * da * (255 - a) / 255) / oa;
        return (v + 8) / 17 > 15 ? 15u : (v + 8) / 17;
    };
    unsigned r = ch((c >> 16) & 255, d & 0xF), g = ch((c >> 8) & 255, (d >> 4) & 0xF), b = ch(c & 255, (d >> 8) & 0xF);
    unsigned na = (oa + 8) / 17 > 15 ? 15u : (oa + 8) / 17;
    return (uint16_t)(r | (g << 4) | (b << 8) | (na << 12));
}
}  // namespace

void Canvas::clear(uint32_t c) {
    uint16_t v = pack(c);
    for (int y = 0; y < h; y++) std::fill(px + (size_t)y * pitch, px + (size_t)y * pitch + w, v);
}

void Canvas::fill(int x, int y, int fw, int fh, uint32_t c) {
    int x0 = std::max(0, x), y0 = std::max(0, y), x1 = std::min(w, x + fw), y1 = std::min(h, y + fh);
    unsigned a = c >> 24;
    uint16_t solid = pack(c);
    for (int yy = y0; yy < y1; yy++) {
        uint16_t* row = px + (size_t)yy * pitch;
        for (int xx = x0; xx < x1; xx++) row[xx] = a == 255 ? solid : blend(row[xx], c, a);
    }
}

void Canvas::frame(int x, int y, int fw, int fh, uint32_t c, int t) {
    fill(x, y, fw, t, c);
    fill(x, y + fh - t, fw, t, c);
    fill(x, y + t, t, fh - 2 * t, c);
    fill(x + fw - t, y + t, t, fh - 2 * t, c);
}

void Canvas::mask(int x, int y, const uint8_t* m, int mw, int mh, uint32_t c) {
    unsigned ca = c >> 24;
    for (int j = 0; j < mh; j++) {
        int yy = y + j;
        if (yy < 0 || yy >= h) continue;
        uint16_t* row = px + (size_t)yy * pitch;
        for (int i = 0; i < mw; i++) {
            int xx = x + i;
            if (xx < 0 || xx >= w) continue;
            unsigned a = m[j * mw + i] * ca / 255;
            if (a) row[xx] = blend(row[xx], c, a);
        }
    }
}

namespace {
uint32_t crc32(const uint8_t* p, size_t n, uint32_t c = 0) {
    static uint32_t table[256];
    if (!table[1])
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t v = i;
            for (int k = 0; k < 8; k++) v = v & 1 ? 0xEDB88320u ^ (v >> 1) : v >> 1;
            table[i] = v;
        }
    c = ~c;
    for (size_t i = 0; i < n; i++) c = table[(c ^ p[i]) & 255] ^ (c >> 8);
    return ~c;
}
void put32(std::string& s, uint32_t v) {
    for (int i = 3; i >= 0; i--) s += (char)((v >> (i * 8)) & 255);
}
void chunk(std::string& out, const char* type, const std::string& data) {
    put32(out, (uint32_t)data.size());
    std::string td = std::string(type, 4) + data;
    out += td;
    put32(out, crc32((const uint8_t*)td.data(), td.size()));
}
}  // namespace

std::string Canvas::png() const {
    // Uncompressed (stored) deflate blocks: no zlib needed, tests only.
    std::string raw;
    raw.reserve((size_t)h * (w * 4 + 1));
    for (int y = 0; y < h; y++) {
        raw += '\0';
        for (int x = 0; x < w; x++) {
            uint16_t c = px[(size_t)y * pitch + x];
            raw += (char)((c & 0xF) * 17);
            raw += (char)(((c >> 4) & 0xF) * 17);
            raw += (char)(((c >> 8) & 0xF) * 17);
            raw += (char)((c >> 12) * 17);
        }
    }
    std::string z = "\x78\x01";
    uint32_t a = 1, b = 0;
    for (unsigned char ch : raw) { a = (a + ch) % 65521; b = (b + a) % 65521; }
    for (size_t i = 0; i < raw.size(); i += 65535) {
        size_t n = std::min<size_t>(65535, raw.size() - i);
        z += (char)(i + n == raw.size() ? 1 : 0);
        z += (char)(n & 255);
        z += (char)(n >> 8);
        z += (char)(~n & 255);
        z += (char)((~n >> 8) & 255);
        z.append(raw, i, n);
    }
    put32(z, (b << 16) | a);
    std::string out = "\x89PNG\r\n\x1a\n";
    std::string ihdr;
    put32(ihdr, (uint32_t)w);
    put32(ihdr, (uint32_t)h);
    ihdr += std::string("\x08\x06\x00\x00\x00", 5);
    chunk(out, "IHDR", ihdr);
    chunk(out, "IDAT", z);
    chunk(out, "IEND", "");
    return out;
}

// ── Text ──

uint32_t utf8_next(const std::string& s, size_t& i) {
    unsigned char c = (unsigned char)s[i++];
    if (c < 0x80) return c;
    int n = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
    uint32_t cp = c & (0x3F >> n);
    for (int k = 0; k < n && i < s.size() && ((unsigned char)s[i] & 0xC0) == 0x80; k++) cp = (cp << 6) | ((unsigned char)s[i++] & 0x3F);
    return n ? cp : 0xFFFD;
}

struct Font::Face {
    stbtt_fontinfo info;
    int ascent = 0, descent = 0, gap = 0;
};

Font::Font() = default;
Font::~Font() = default;

bool Font::add(const uint8_t* ttf, size_t size) {
    (void)size;
    auto f = std::make_unique<Face>();
    int off = stbtt_GetFontOffsetForIndex(ttf, 0);
    if (off < 0 || !stbtt_InitFont(&f->info, ttf, off)) return false;
    stbtt_GetFontVMetrics(&f->info, &f->ascent, &f->descent, &f->gap);
    faces_.push_back(std::move(f));
    return true;
}

const Font::Glyph& Font::glyph(uint32_t cp, int px) {
    uint64_t key = ((uint64_t)px << 32) | cp;
    auto it = cache_.find(key);
    if (it != cache_.end()) return it->second;
    if (cache_.size() > 1500) cache_.clear();
    if (faces_.empty()) return cache_[key];
    Face* face = faces_[0].get();
    int index = 0;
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

int Font::width(const std::string& s, int px) {
    int w = 0;
    for (size_t i = 0; i < s.size();) w += glyph(utf8_next(s, i), px).adv;
    return w;
}

int Font::draw(Canvas& c, int x, int y, const std::string& s, int px, uint32_t color, int max_w) {
    if (faces_.empty()) return x;
    Face* f0 = faces_[0].get();
    float scale = stbtt_ScaleForPixelHeight(&f0->info, (float)px);
    int base = y + (int)(f0->ascent * scale + 0.5f) + (line(px) - px) / 2;
    int x0 = x;
    for (size_t i = 0; i < s.size();) {
        uint32_t cp = utf8_next(s, i);
        if (cp == '\n') break;
        const Glyph& g = glyph(cp, px);
        if (max_w && x + g.adv - x0 > max_w) break;
        if (!g.bits.empty()) c.mask(x + g.xoff, base + g.yoff, g.bits.data(), g.w, g.h, color);
        x += g.adv;
    }
    return x;
}

std::string Font::fit(const std::string& s, int px, int w) {
    if (width(s, px) <= w) return s;
    int ell = width("\xE2\x80\xA6", px);
    std::string out;
    int cw = 0;
    for (size_t i = 0; i < s.size();) {
        size_t st = i;
        uint32_t cp = utf8_next(s, i);
        if (cp == '\n') break;
        int a = glyph(cp, px).adv;
        if (cw + a + ell > w) break;
        cw += a;
        out.append(s, st, i - st);
    }
    return out + "\xE2\x80\xA6";
}

std::vector<std::string> Font::wrap(const std::string& s, int px, int w) {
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
                int a = glyph(utf8_next(word, k), px).adv;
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

}  // namespace ovl
