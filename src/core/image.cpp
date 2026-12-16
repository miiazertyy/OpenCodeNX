// image.cpp: the drawing surface of the agent's homebrew apps, PNG in and out, JPEG out.
#include "image.hpp"

#include <zlib.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace oc::img {

// ── Surface ──

Surface::Surface(int w, int h) {
    img_.w = w;
    img_.h = h;
    img_.px.assign((size_t)w * h, 0xFF000000u);
    unclip();
}

void Surface::clip(int x, int y, int w, int h) {
    cx0_ = std::max(0, x);
    cy0_ = std::max(0, y);
    cx1_ = std::min(img_.w, x + std::max(0, w));
    cy1_ = std::min(img_.h, y + std::max(0, h));
}

void Surface::unclip() {
    cx0_ = cy0_ = 0;
    cx1_ = img_.w;
    cy1_ = img_.h;
}

void Surface::blend(uint32_t* d, uint32_t argb, unsigned a) {
    if (a == 0) return;
    if (a >= 255) {
        *d = to_pixel(argb | 0xFF000000u);
        return;
    }
    uint32_t p = *d;
    unsigned da = p >> 24;
    unsigned keep = da * (255 - a) / 255;
    unsigned oa = a + keep;
    if (!oa) return;
    unsigned r = (((argb >> 16) & 255) * a + (p & 255) * keep) / oa;
    unsigned g = (((argb >> 8) & 255) * a + ((p >> 8) & 255) * keep) / oa;
    unsigned b = ((argb & 255) * a + ((p >> 16) & 255) * keep) / oa;
    *d = r | (g << 8) | (b << 16) | (oa << 24);
}

void Surface::clear(uint32_t argb) {
    std::fill(img_.px.begin(), img_.px.end(), to_pixel(argb | 0xFF000000u));
}

void Surface::fill(int x, int y, int w, int h, uint32_t argb) {
    int x0 = std::max(cx0_, x), y0 = std::max(cy0_, y), x1 = std::min(cx1_, x + w), y1 = std::min(cy1_, y + h);
    if (x0 >= x1 || y0 >= y1) return;
    unsigned a = argb >> 24;
    if (a == 255) {
        uint32_t v = to_pixel(argb);
        for (int yy = y0; yy < y1; yy++) std::fill(&img_.px[(size_t)yy * img_.w + x0], &img_.px[(size_t)yy * img_.w + x1], v);
        return;
    }
    for (int yy = y0; yy < y1; yy++)
        for (int xx = x0; xx < x1; xx++) blend(&img_.px[(size_t)yy * img_.w + xx], argb, a);
}

void Surface::frame(int x, int y, int w, int h, uint32_t argb, int t) {
    if (w <= 0 || h <= 0 || t <= 0) return;
    t = std::min(t, std::min(w, h) / 2 + 1);
    fill(x, y, w, t, argb);
    fill(x, y + h - t, w, t, argb);
    fill(x, y + t, t, h - 2 * t, argb);
    fill(x + w - t, y + t, t, h - 2 * t, argb);
}

void Surface::line(int x0, int y0, int x1, int y1, uint32_t argb, int t) {
    if (t < 1) t = 1;
    int dx = std::abs(x1 - x0), dy = -std::abs(y1 - y0);
    int sx = x0 < x1 ? 1 : -1, sy = y0 < y1 ? 1 : -1, e = dx + dy;
    int half = (t - 1) / 2;
    for (int guard = 0; guard < 20000; guard++) {
        fill(x0 - half, y0 - half, t, t, argb);
        if (x0 == x1 && y0 == y1) break;
        int e2 = 2 * e;
        if (e2 >= dy) { e += dy; x0 += sx; }
        if (e2 <= dx) { e += dx; y0 += sy; }
    }
}

void Surface::circle(int cx, int cy, int r, uint32_t argb, bool filled) {
    if (r <= 0) return;
    unsigned ca = argb >> 24;
    // Coverage from the distance to the edge: smooth by about one pixel.
    int y0 = std::max(cy0_, cy - r - 1), y1 = std::min(cy1_, cy + r + 2);
    int x0 = std::max(cx0_, cx - r - 1), x1 = std::min(cx1_, cx + r + 2);
    for (int y = y0; y < y1; y++)
        for (int x = x0; x < x1; x++) {
            float d = std::sqrt((float)((x - cx) * (x - cx) + (y - cy) * (y - cy)));
            float cov = filled ? (float)r + 0.5f - d : 1.0f - std::fabs(d - (float)r + 0.5f);
            if (cov <= 0) continue;
            if (cov > 1) cov = 1;
            blend(&img_.px[(size_t)y * img_.w + x], argb, (unsigned)(cov * ca));
        }
}

void Surface::mask(int x, int y, const uint8_t* m, int mw, int mh, uint32_t argb) {
    unsigned ca = argb >> 24;
    for (int j = 0; j < mh; j++) {
        int yy = y + j;
        if (yy < cy0_ || yy >= cy1_) continue;
        uint32_t* row = &img_.px[(size_t)yy * img_.w];
        for (int i = 0; i < mw; i++) {
            int xx = x + i;
            if (xx < cx0_ || xx >= cx1_) continue;
            unsigned a = m[j * mw + i] * ca / 255;
            if (a) blend(&row[xx], argb, a);
        }
    }
}

void Surface::blit(const Image& src, int x, int y, int w, int h, uint8_t alpha) {
    if (src.w <= 0 || src.h <= 0 || w <= 0 || h <= 0) return;
    int y0 = std::max(cy0_, y), y1 = std::min(cy1_, y + h), x0 = std::max(cx0_, x), x1 = std::min(cx1_, x + w);
    for (int yy = y0; yy < y1; yy++) {
        float fy = ((yy - y) + 0.5f) * src.h / h - 0.5f;
        int sy = (int)std::floor(fy);
        float ty = fy - sy;
        int sy0 = std::clamp(sy, 0, src.h - 1), sy1 = std::clamp(sy + 1, 0, src.h - 1);
        for (int xx = x0; xx < x1; xx++) {
            float fx = ((xx - x) + 0.5f) * src.w / w - 0.5f;
            int sx = (int)std::floor(fx);
            float tx = fx - sx;
            int sx0 = std::clamp(sx, 0, src.w - 1), sx1 = std::clamp(sx + 1, 0, src.w - 1);
            uint32_t p[4] = {src.px[(size_t)sy0 * src.w + sx0], src.px[(size_t)sy0 * src.w + sx1],
                             src.px[(size_t)sy1 * src.w + sx0], src.px[(size_t)sy1 * src.w + sx1]};
            float wgt[4] = {(1 - tx) * (1 - ty), tx * (1 - ty), (1 - tx) * ty, tx * ty};
            float c[4] = {0, 0, 0, 0}, asum = 0;
            for (int k = 0; k < 4; k++) {
                float a = (float)(p[k] >> 24) * wgt[k];
                asum += a;
                for (int ch = 0; ch < 3; ch++) c[ch] += (float)((p[k] >> (ch * 8)) & 255) * a;
            }
            if (asum <= 0) continue;
            unsigned r = (unsigned)(c[0] / asum + 0.5f), g = (unsigned)(c[1] / asum + 0.5f), b = (unsigned)(c[2] / asum + 0.5f);
            unsigned a = (unsigned)(asum + 0.5f) * alpha / 255;
            blend(&img_.px[(size_t)yy * img_.w + xx], (r << 16) | (g << 8) | b | 0xFF000000u, a);
        }
    }
}

Image scale(const Image& src, int w, int h) {
    Image out;
    out.w = w;
    out.h = h;
    out.px.assign((size_t)w * h, 0);
    if (src.w <= 0 || src.h <= 0) return out;
    // Box filter when shrinking (every source pixel counts), bilinear when growing.
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            double sx0 = (double)x * src.w / w, sx1 = (double)(x + 1) * src.w / w;
            double sy0 = (double)y * src.h / h, sy1 = (double)(y + 1) * src.h / h;
            if (sx1 - sx0 < 1) { double m = (sx0 + sx1) / 2; sx0 = m - 0.5; sx1 = m + 0.5; }
            if (sy1 - sy0 < 1) { double m = (sy0 + sy1) / 2; sy0 = m - 0.5; sy1 = m + 0.5; }
            double c[3] = {0, 0, 0}, asum = 0, wsum = 0;
            for (int sy = (int)std::floor(sy0); sy < (int)std::ceil(sy1); sy++)
                for (int sx = (int)std::floor(sx0); sx < (int)std::ceil(sx1); sx++) {
                    double wx = std::min<double>(sx + 1, sx1) - std::max<double>(sx, sx0);
                    double wy = std::min<double>(sy + 1, sy1) - std::max<double>(sy, sy0);
                    if (wx <= 0 || wy <= 0) continue;
                    uint32_t p = src.px[(size_t)std::clamp(sy, 0, src.h - 1) * src.w + std::clamp(sx, 0, src.w - 1)];
                    double a = (p >> 24) * wx * wy;
                    wsum += wx * wy;
                    asum += a;
                    for (int ch = 0; ch < 3; ch++) c[ch] += ((p >> (ch * 8)) & 255) * a;
                }
            if (asum <= 0 || wsum <= 0) continue;
            unsigned r = (unsigned)(c[0] / asum + 0.5), g = (unsigned)(c[1] / asum + 0.5), b = (unsigned)(c[2] / asum + 0.5);
            unsigned a = (unsigned)(asum / wsum + 0.5);
            out.px[(size_t)y * w + x] = r | (g << 8) | (b << 16) | (std::min(a, 255u) << 24);
        }
    return out;
}

// ── PNG ──

namespace {

uint32_t be32(const unsigned char* p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }

void put32(std::string& s, uint32_t v) {
    for (int i = 3; i >= 0; i--) s += (char)((v >> (i * 8)) & 255);
}

void chunk(std::string& out, const char* type, const std::string& data) {
    put32(out, (uint32_t)data.size());
    size_t at = out.size();
    out.append(type, 4);
    out += data;
    put32(out, (uint32_t)crc32(0, (const Bytef*)out.data() + at, (uInt)(out.size() - at)));
}

bool fail(std::string* err, const char* why) {
    if (err) *err = why;
    return false;
}

}  // namespace

bool png_decode(std::string_view data, Image& out, std::string* err) {
    const auto* d = (const unsigned char*)data.data();
    size_t n = data.size();
    if (n < 8 || memcmp(d, "\x89PNG\r\n\x1a\n", 8) != 0) return fail(err, "not a PNG file");
    uint32_t w = 0, h = 0;
    int depth = 0, type = 0, interlace = 0;
    std::string idat;
    uint32_t palette[256];
    int npal = 0;
    for (int i = 0; i < 256; i++) palette[i] = 0xFF000000u;
    bool trns_gray = false, trns_rgb = false;
    unsigned tg = 0, tr = 0, tgreen = 0, tb = 0;
    size_t pos = 8;
    while (pos + 12 <= n) {
        uint32_t len = be32(d + pos);
        if (len > n - pos - 12) return fail(err, "the PNG file is cut short");
        const unsigned char* t = d + pos + 4;
        const unsigned char* c = d + pos + 8;
        if (!memcmp(t, "IHDR", 4) && len >= 13) {
            w = be32(c);
            h = be32(c + 4);
            depth = c[8];
            type = c[9];
            interlace = c[12];
        } else if (!memcmp(t, "PLTE", 4)) {
            npal = (int)std::min<uint32_t>(256, len / 3);
            for (int i = 0; i < npal; i++) palette[i] = c[i * 3] | (c[i * 3 + 1] << 8) | (c[i * 3 + 2] << 16) | 0xFF000000u;
        } else if (!memcmp(t, "tRNS", 4)) {
            if (type == 3)
                for (uint32_t i = 0; i < len && i < 256; i++) palette[i] = (palette[i] & 0xFFFFFF) | ((uint32_t)c[i] << 24);
            else if (type == 0 && len >= 2) { trns_gray = true; tg = (c[0] << 8) | c[1]; }
            else if (type == 2 && len >= 6) { trns_rgb = true; tr = (c[0] << 8) | c[1]; tgreen = (c[2] << 8) | c[3]; tb = (c[4] << 8) | c[5]; }
        } else if (!memcmp(t, "IDAT", 4)) {
            idat.append((const char*)c, len);
        } else if (!memcmp(t, "IEND", 4)) {
            break;
        }
        pos += 12 + len;
    }
    if (!w || !h || w > 8192 || h > 8192) return fail(err, "the PNG's size is missing or too large");
    if (interlace) return fail(err, "interlaced PNGs are unsupported; save it without interlacing");
    int channels = type == 0 ? 1 : type == 2 ? 3 : type == 3 ? 1 : type == 4 ? 2 : type == 6 ? 4 : 0;
    if (!channels || (depth != 1 && depth != 2 && depth != 4 && depth != 8 && depth != 16)) return fail(err, "unknown PNG pixel format");
    size_t bits_pp = (size_t)channels * depth;
    size_t stride = (w * bits_pp + 7) / 8, bpp = std::max<size_t>(1, bits_pp / 8);
    std::string raw((stride + 1) * h, '\0');
    z_stream zs{};
    if (inflateInit(&zs) != Z_OK) return fail(err, "zlib failed");
    zs.next_in = (Bytef*)idat.data();
    zs.avail_in = (uInt)idat.size();
    zs.next_out = (Bytef*)&raw[0];
    zs.avail_out = (uInt)raw.size();
    int r = inflate(&zs, Z_FINISH);
    size_t got = raw.size() - zs.avail_out;
    inflateEnd(&zs);
    if ((r != Z_STREAM_END && r != Z_BUF_ERROR && r != Z_OK) || got < raw.size()) return fail(err, "the PNG's image data is damaged");
    // Undo the filters, row by row.
    std::vector<unsigned char> prev(stride, 0), cur(stride);
    out.w = (int)w;
    out.h = (int)h;
    out.px.assign((size_t)w * h, 0);
    for (uint32_t y = 0; y < h; y++) {
        const unsigned char* row = (const unsigned char*)raw.data() + y * (stride + 1);
        int f = row[0];
        for (size_t i = 0; i < stride; i++) {
            unsigned a = i >= bpp ? cur[i - bpp] : 0, b = prev[i], c = i >= bpp ? prev[i - bpp] : 0, x = row[1 + i];
            switch (f) {
                case 1: x += a; break;
                case 2: x += b; break;
                case 3: x += (a + b) / 2; break;
                case 4: {
                    int p = (int)a + (int)b - (int)c, pa = std::abs(p - (int)a), pb = std::abs(p - (int)b), pc = std::abs(p - (int)c);
                    x += pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
                    break;
                }
                default: break;
            }
            cur[i] = (unsigned char)x;
        }
        uint32_t* o = &out.px[(size_t)y * w];
        auto sample = [&](uint32_t xi, int ch) -> unsigned {   // 16 bits when depth is 16
            size_t idx = (size_t)xi * channels + ch;
            if (depth == 16) return (cur[idx * 2] << 8) | cur[idx * 2 + 1];
            if (depth == 8) return cur[idx];
            size_t bit = idx * depth;
            return (cur[bit / 8] >> (8 - depth - bit % 8)) & ((1u << depth) - 1);
        };
        auto to8 = [&](unsigned v) -> unsigned { return depth == 16 ? v >> 8 : depth == 8 ? v : v * 255 / ((1u << depth) - 1); };
        for (uint32_t x = 0; x < w; x++) {
            uint32_t p;
            if (type == 3) {
                p = palette[sample(x, 0) & 255];
            } else if (type == 0 || type == 4) {
                unsigned g = sample(x, 0), v = to8(g);
                unsigned a = type == 4 ? to8(sample(x, 1)) : trns_gray && g == tg ? 0 : 255;
                p = v | (v << 8) | (v << 16) | (a << 24);
            } else {
                unsigned R = sample(x, 0), G = sample(x, 1), B = sample(x, 2);
                unsigned a = type == 6 ? to8(sample(x, 3)) : trns_rgb && R == tr && G == tgreen && B == tb ? 0 : 255;
                p = to8(R) | (to8(G) << 8) | (to8(B) << 16) | (a << 24);
            }
            o[x] = p;
        }
        prev.swap(cur);
    }
    return true;
}

std::string png_encode(const Image& img) {
    std::string raw;
    raw.reserve((size_t)img.h * (img.w * 4 + 1));
    for (int y = 0; y < img.h; y++) {
        raw += '\0';
        raw.append((const char*)&img.px[(size_t)y * img.w], (size_t)img.w * 4);
    }
    uLongf zn = compressBound((uLong)raw.size());
    std::string z(zn, '\0');
    if (compress2((Bytef*)&z[0], &zn, (const Bytef*)raw.data(), (uLong)raw.size(), 6) != Z_OK) return "";
    z.resize(zn);
    std::string out = "\x89PNG\r\n\x1a\n";
    std::string ihdr;
    put32(ihdr, (uint32_t)img.w);
    put32(ihdr, (uint32_t)img.h);
    ihdr += std::string("\x08\x06\x00\x00\x00", 5);
    chunk(out, "IHDR", ihdr);
    chunk(out, "IDAT", z);
    chunk(out, "IEND", "");
    return out;
}

// ── JPEG (baseline, the tables of the standard's annex K) ──

namespace {

const uint8_t kZigzag[64] = {0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,  12, 19, 26, 33, 40, 48,
                             41, 34, 27, 20, 13, 6,  7,  14, 21, 28, 35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23,
                             30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63};
const uint8_t kLumaQ[64] = {16, 11, 10, 16, 24,  40,  51,  61,  12, 12, 14, 19, 26,  58,  60,  55,
                            14, 13, 16, 24, 40,  57,  69,  56,  14, 17, 22, 29, 51,  87,  80,  62,
                            18, 22, 37, 56, 68,  109, 103, 77,  24, 35, 55, 64, 81,  104, 113, 92,
                            49, 64, 78, 87, 103, 121, 120, 101, 72, 92, 95, 98, 112, 100, 103, 99};
const uint8_t kChromaQ[64] = {17, 18, 24, 47, 99, 99, 99, 99, 18, 21, 26, 66, 99, 99, 99, 99,
                              24, 26, 56, 99, 99, 99, 99, 99, 47, 66, 99, 99, 99, 99, 99, 99,
                              99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99,
                              99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99};
const uint8_t kDcLumaBits[16] = {0, 1, 5, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0};
const uint8_t kDcChromaBits[16] = {0, 3, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0};
const uint8_t kDcVals[12] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};
const uint8_t kAcLumaBits[16] = {0, 2, 1, 3, 3, 2, 4, 3, 5, 5, 4, 4, 0, 0, 1, 0x7d};
const uint8_t kAcLumaVals[162] = {
    0x01, 0x02, 0x03, 0x00, 0x04, 0x11, 0x05, 0x12, 0x21, 0x31, 0x41, 0x06, 0x13, 0x51, 0x61, 0x07, 0x22, 0x71, 0x14,
    0x32, 0x81, 0x91, 0xa1, 0x08, 0x23, 0x42, 0xb1, 0xc1, 0x15, 0x52, 0xd1, 0xf0, 0x24, 0x33, 0x62, 0x72, 0x82, 0x09,
    0x0a, 0x16, 0x17, 0x18, 0x19, 0x1a, 0x25, 0x26, 0x27, 0x28, 0x29, 0x2a, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3a,
    0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4a, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5a, 0x63, 0x64, 0x65,
    0x66, 0x67, 0x68, 0x69, 0x6a, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7a, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88,
    0x89, 0x8a, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9a, 0xa2, 0xa3, 0xa4, 0xa5, 0xa6, 0xa7, 0xa8, 0xa9,
    0xaa, 0xb2, 0xb3, 0xb4, 0xb5, 0xb6, 0xb7, 0xb8, 0xb9, 0xba, 0xc2, 0xc3, 0xc4, 0xc5, 0xc6, 0xc7, 0xc8, 0xc9, 0xca,
    0xd2, 0xd3, 0xd4, 0xd5, 0xd6, 0xd7, 0xd8, 0xd9, 0xda, 0xe1, 0xe2, 0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8, 0xe9, 0xea,
    0xf1, 0xf2, 0xf3, 0xf4, 0xf5, 0xf6, 0xf7, 0xf8, 0xf9, 0xfa};
const uint8_t kAcChromaBits[16] = {0, 2, 1, 2, 4, 4, 3, 4, 7, 5, 4, 4, 0, 1, 2, 0x77};
const uint8_t kAcChromaVals[162] = {
    0x00, 0x01, 0x02, 0x03, 0x11, 0x04, 0x05, 0x21, 0x31, 0x06, 0x12, 0x41, 0x51, 0x07, 0x61, 0x71, 0x13, 0x22, 0x32,
    0x81, 0x08, 0x14, 0x42, 0x91, 0xa1, 0xb1, 0xc1, 0x09, 0x23, 0x33, 0x52, 0xf0, 0x15, 0x62, 0x72, 0xd1, 0x0a, 0x16,
    0x24, 0x34, 0xe1, 0x25, 0xf1, 0x17, 0x18, 0x19, 0x1a, 0x26, 0x27, 0x28, 0x29, 0x2a, 0x35, 0x36, 0x37, 0x38, 0x39,
    0x3a, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4a, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5a, 0x63, 0x64,
    0x65, 0x66, 0x67, 0x68, 0x69, 0x6a, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7a, 0x82, 0x83, 0x84, 0x85, 0x86,
    0x87, 0x88, 0x89, 0x8a, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9a, 0xa2, 0xa3, 0xa4, 0xa5, 0xa6, 0xa7,
    0xa8, 0xa9, 0xaa, 0xb2, 0xb3, 0xb4, 0xb5, 0xb6, 0xb7, 0xb8, 0xb9, 0xba, 0xc2, 0xc3, 0xc4, 0xc5, 0xc6, 0xc7, 0xc8,
    0xc9, 0xca, 0xd2, 0xd3, 0xd4, 0xd5, 0xd6, 0xd7, 0xd8, 0xd9, 0xda, 0xe2, 0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8, 0xe9,
    0xea, 0xf2, 0xf3, 0xf4, 0xf5, 0xf6, 0xf7, 0xf8, 0xf9, 0xfa};

struct Huff {
    uint16_t code[256];
    uint8_t len[256];
    void build(const uint8_t* bits, const uint8_t* vals) {
        memset(len, 0, sizeof len);
        int k = 0;
        unsigned c = 0;
        for (int l = 1; l <= 16; l++) {
            for (int i = 0; i < bits[l - 1]; i++, k++) {
                code[vals[k]] = (uint16_t)c++;
                len[vals[k]] = (uint8_t)l;
            }
            c <<= 1;
        }
    }
};

struct BitWriter {
    std::string& out;
    uint32_t acc = 0;
    int n = 0;
    void put(uint32_t v, int bits) {
        for (int i = bits - 1; i >= 0; i--) {
            acc = (acc << 1) | ((v >> i) & 1);
            if (++n == 8) {
                out += (char)acc;
                if (acc == 0xFF) out += '\0';   // byte stuffing
                acc = 0;
                n = 0;
            }
        }
    }
    void flush() {
        while (n) put(1, 1);   // pad with ones
    }
};

void marker(std::string& o, uint8_t m, const std::string& body) {
    o += (char)0xFF;
    o += (char)m;
    size_t len = body.size() + 2;
    o += (char)(len >> 8);
    o += (char)(len & 255);
    o += body;
}

}  // namespace

std::string jpeg_encode(const Image& img, int quality) {
    if (img.w <= 0 || img.h <= 0) return "";
    quality = std::clamp(quality, 1, 100);
    int scalef = quality < 50 ? 5000 / quality : 200 - quality * 2;
    uint8_t q[2][64];
    for (int i = 0; i < 64; i++) {
        q[0][i] = (uint8_t)std::clamp((kLumaQ[i] * scalef + 50) / 100, 1, 255);
        q[1][i] = (uint8_t)std::clamp((kChromaQ[i] * scalef + 50) / 100, 1, 255);
    }
    Huff dc[2], ac[2];
    dc[0].build(kDcLumaBits, kDcVals);
    dc[1].build(kDcChromaBits, kDcVals);
    ac[0].build(kAcLumaBits, kAcLumaVals);
    ac[1].build(kAcChromaBits, kAcChromaVals);

    std::string o = "\xFF\xD8";
    marker(o, 0xE0, std::string("JFIF\0\x01\x01\0\0\x01\0\x01\0\0", 14));
    std::string dqt;
    for (int t = 0; t < 2; t++) {
        dqt += (char)t;
        for (int i = 0; i < 64; i++) dqt += (char)q[t][kZigzag[i]];
    }
    marker(o, 0xDB, dqt);
    std::string sof = std::string("\x08", 1);
    sof += (char)(img.h >> 8);
    sof += (char)(img.h & 255);
    sof += (char)(img.w >> 8);
    sof += (char)(img.w & 255);
    sof += std::string("\x03\x01\x11\x00\x02\x11\x01\x03\x11\x01", 10);
    marker(o, 0xC0, sof);
    std::string dht;
    auto table = [&](int cls_id, const uint8_t* bits, const uint8_t* vals, int nvals) {
        dht += (char)cls_id;
        dht.append((const char*)bits, 16);
        dht.append((const char*)vals, nvals);
    };
    table(0x00, kDcLumaBits, kDcVals, 12);
    table(0x10, kAcLumaBits, kAcLumaVals, 162);
    table(0x01, kDcChromaBits, kDcVals, 12);
    table(0x11, kAcChromaBits, kAcChromaVals, 162);
    marker(o, 0xC4, dht);
    marker(o, 0xDA, std::string("\x03\x01\x00\x02\x11\x03\x11\x00\x3f\x00", 10));

    static float cosv[8][8];
    static bool cos_ready = false;
    if (!cos_ready) {
        for (int x = 0; x < 8; x++)
            for (int u = 0; u < 8; u++) cosv[x][u] = (float)std::cos((2 * x + 1) * u * M_PI / 16);
        cos_ready = true;
    }
    BitWriter bw{o};
    int pred[3] = {0, 0, 0};
    auto category = [](int v) {
        int a = std::abs(v), n = 0;
        while (a) { n++; a >>= 1; }
        return n;
    };
    auto bits_of = [](int v, int n) { return (uint32_t)(v < 0 ? v + (1 << n) - 1 : v); };
    for (int by = 0; by < img.h; by += 8)
        for (int bx = 0; bx < img.w; bx += 8) {
            float blk[3][64];
            for (int y = 0; y < 8; y++)
                for (int x = 0; x < 8; x++) {
                    int sx = std::min(bx + x, img.w - 1), sy = std::min(by + y, img.h - 1);
                    uint32_t p = img.px[(size_t)sy * img.w + sx];
                    float a = (p >> 24) / 255.0f;
                    float r = (p & 255) * a, g = ((p >> 8) & 255) * a, b = ((p >> 16) & 255) * a;
                    blk[0][y * 8 + x] = 0.299f * r + 0.587f * g + 0.114f * b - 128;
                    blk[1][y * 8 + x] = -0.168736f * r - 0.331264f * g + 0.5f * b;
                    blk[2][y * 8 + x] = 0.5f * r - 0.418688f * g - 0.081312f * b;
                }
            for (int c = 0; c < 3; c++) {
                int t = c ? 1 : 0;
                float tmp[64];
                for (int y = 0; y < 8; y++)   // rows
                    for (int u = 0; u < 8; u++) {
                        float s = 0;
                        for (int x = 0; x < 8; x++) s += blk[c][y * 8 + x] * cosv[x][u];
                        tmp[y * 8 + u] = s * (u ? 0.5f : 0.35355339f);
                    }
                int coef[64];
                for (int u = 0; u < 8; u++)   // columns
                    for (int v = 0; v < 8; v++) {
                        float s = 0;
                        for (int y = 0; y < 8; y++) s += tmp[y * 8 + u] * cosv[y][v];
                        s *= v ? 0.5f : 0.35355339f;
                        coef[v * 8 + u] = (int)std::lround(s / q[t][v * 8 + u]);
                    }
                int diff = coef[0] - pred[c];
                pred[c] = coef[0];
                int n = category(diff);
                bw.put(dc[t].code[n], dc[t].len[n]);
                if (n) bw.put(bits_of(diff, n), n);
                int run = 0;
                for (int k = 1; k < 64; k++) {
                    int v = coef[kZigzag[k]];
                    if (!v) { run++; continue; }
                    while (run >= 16) {
                        bw.put(ac[t].code[0xF0], ac[t].len[0xF0]);
                        run -= 16;
                    }
                    int m = category(v);
                    int sym = (run << 4) | m;
                    bw.put(ac[t].code[sym], ac[t].len[sym]);
                    bw.put(bits_of(v, m), m);
                    run = 0;
                }
                if (run) bw.put(ac[t].code[0], ac[t].len[0]);
            }
        }
    bw.flush();
    o += "\xFF\xD9";
    return o;
}

}  // namespace oc::img
