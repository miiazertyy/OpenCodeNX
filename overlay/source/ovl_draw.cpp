// ovl_draw.cpp: the overlay's drawing: a plain pixel buffer and a PNG of it
// for tests. Text comes from oc::TtfFont (src/core/ttf.cpp).
#include "ovl.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>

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
    if (da >= 0xDD) {   // the panel's own background, near enough opaque: no divisions
        unsigned k = a + (a >> 7), n = 256 - k;   // 0..256
        auto mix = [&](unsigned sc, unsigned dn) {
            unsigned v = (sc * k + dn * 17 * n + 128) >> 8;
            return std::min(15u, (v * 15 + 127) / 255);
        };
        return (uint16_t)(mix((c >> 16) & 255, d & 0xF) | (mix((c >> 8) & 255, (d >> 4) & 0xF) << 4) |
                          (mix(c & 255, (d >> 8) & 0xF) << 8) | (std::max(da, a) / 17 << 12));
    }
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
    int x0 = std::max(0, x), y0 = std::max(std::max(0, clip_top), y), x1 = std::min(w, x + fw),
        y1 = std::min(std::min(h, clip_bottom), y + fh);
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
        if (yy < 0 || yy >= h || yy < clip_top || yy >= clip_bottom) continue;
        uint16_t* row = px + (size_t)yy * pitch;
        for (int i = 0; i < mw; i++) {
            int xx = x + i;
            if (xx < 0 || xx >= w) continue;
            unsigned a = m[j * mw + i] * ca / 255;
            if (a) row[xx] = blend(row[xx], c, a);
        }
    }
}

// ── Icons ──

namespace {
// Lines on a 16x16 grid, in halves of it; UP lifts the pen.
constexpr int8_t UP = 127, END = 126;
const int8_t kChat[] = {4, 5, 28, 5, 28, 22, 14, 22, 8, 28, 8, 22, 4, 22, 4, 5, END};
const int8_t kPlus[] = {16, 5, 16, 27, UP, 5, 16, 27, 16, END};
const int8_t kModel[] = {16, 3, 19, 13, 29, 16, 19, 19, 16, 29, 13, 19, 3, 16, 13, 13, 16, 3, END};
const int8_t kTerminal[] = {5, 7, 14, 16, 5, 25, UP, 17, 25, 27, 25, END};
const int8_t kFrozen[] = {16, 3, 16, 29, UP, 5, 9, 27, 23, UP, 5, 23, 27, 9, UP, 12, 5, 16, 9, 20, 5, UP, 12, 27, 16, 23, 20, 27, END};
const int8_t kPlay[] = {9, 5, 26, 16, 9, 27, 9, 5, END};
const int8_t kRecord[] = {12, 4, 20, 4, 28, 12, 28, 20, 20, 28, 12, 28, 4, 20, 4, 12, 12, 4, UP, 13, 13, 19, 13, UP, 13, 16, 19, 16, UP, 13, 19, 19, 19, END};
const int8_t kWarn[] = {16, 4, 29, 27, 3, 27, 16, 4, UP, 16, 12, 16, 19, UP, 16, 23, 16, 23, END};
const int8_t kAsk[] = {10, 11, 12, 6, 16, 5, 20, 6, 22, 11, 16, 17, 16, 20, UP, 16, 26, 16, 26, END};
const int8_t kBack[] = {20, 5, 9, 16, 20, 27, END};
const int8_t kRight[] = {12, 6, 22, 16, 12, 26, END};
const int8_t kDown[] = {6, 12, 16, 22, 26, 12, END};
const int8_t kCheck[] = {5, 17, 13, 25, 27, 8, END};
const int8_t kCross[] = {7, 7, 25, 25, UP, 25, 7, 7, 25, END};
const int8_t kSend[] = {16, 27, 16, 6, UP, 7, 15, 16, 6, 25, 15, END};
const int8_t kGlobe[] = {12, 4, 20, 4, 28, 12, 28, 20, 20, 28, 12, 28, 4, 20, 4, 12, 12, 4, UP, 4, 16, 28, 16, UP, 16, 4, 11, 11, 11, 21, 16, 28, 21, 21, 21, 11, 16, 4, END};
const int8_t kShift[] = {16, 5, 28, 17, 21, 17, 21, 26, 11, 26, 11, 17, 4, 17, 16, 5, END};
const int8_t kCaps[] = {16, 4, 28, 15, 21, 15, 21, 21, 11, 21, 11, 15, 4, 15, 16, 4, UP, 11, 27, 21, 27, END};
const int8_t kDelete[] = {12, 7, 29, 7, 29, 25, 12, 25, 3, 16, 12, 7, UP, 16, 12, 24, 20, UP, 24, 12, 16, 20, END};
const int8_t kEnter[] = {26, 7, 26, 18, 6, 18, UP, 13, 11, 6, 18, 13, 25, END};
const int8_t kCard[] = {7, 11, 13, 5, 25, 5, 25, 27, 7, 27, 7, 11, UP, 15, 10, 15, 14, UP, 20, 10, 20, 14, END};
const int8_t kOpen[] = {18, 5, 27, 5, 27, 14, UP, 27, 5, 15, 17, UP, 22, 19, 22, 27, 5, 27, 5, 10, 13, 10, END};
const int8_t kStop[] = {8, 8, 24, 8, 24, 24, 8, 24, 8, 8, END};
const int8_t kPower[] = {16, 4, 16, 15, UP, 10, 8, 6, 14, 7, 22, 13, 27, 19, 27, 25, 22, 26, 14, 22, 8, END};
const int8_t* const kIcons[] = {kChat, kPlus, kModel, kTerminal, kFrozen, kPlay, kRecord, kWarn, kAsk, kBack, kRight, kDown, kCheck,
                                kCross, kSend, kGlobe, kShift, kCaps, kDelete, kEnter, kCard, kOpen, kStop, kPower};
}  // namespace

void Canvas::icon(Icon i, int x, int y, int size, uint32_t c) {
    // Drawn once for each size, as a mask.
    static std::map<int, std::vector<uint8_t>> cache;
    std::vector<uint8_t>& m = cache[(int)i * 256 + size];
    if (m.empty()) {
        struct Seg { float x, y, dx, dy, len2; } segs[40];
        int n = 0;
        const int8_t* p = kIcons[(int)i];
        bool pen = false;
        float lx = 0, ly = 0;
        while (*p != END) {
            if (*p == UP) { pen = false; p++; continue; }
            float px_ = (float)p[0] / 2, py = (float)p[1] / 2;
            p += 2;
            if (pen && n < 40) {
                float dx = px_ - lx, dy = py - ly;
                segs[n++] = {lx, ly, dx, dy, dx * dx + dy * dy};
            }
            lx = px_;
            ly = py;
            pen = true;
        }
        m.assign((size_t)size * size, 0);
        float k = 16.f / (float)size, half = std::max(0.62f, 0.62f * k);   // half a line's width, on the grid
        for (int yy = 0; yy < size; yy++)
            for (int xx = 0; xx < size; xx++) {
                float gx = ((float)xx + 0.5f) * k, gy = ((float)yy + 0.5f) * k, best = 1e9f;
                for (int s = 0; s < n; s++) {
                    const Seg& g = segs[s];
                    float t = g.len2 > 0 ? ((gx - g.x) * g.dx + (gy - g.y) * g.dy) / g.len2 : 0;
                    t = std::max(0.f, std::min(1.f, t));
                    float ex = gx - g.x - t * g.dx, ey = gy - g.y - t * g.dy;
                    best = std::min(best, ex * ex + ey * ey);
                }
                float cov = 0.5f + (half - std::sqrt(best)) / k;
                m[(size_t)yy * size + xx] = (uint8_t)(255.f * std::max(0.f, std::min(1.f, cov)));
            }
    }
    mask(x, y, m.data(), size, size, c);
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

}  // namespace ovl
