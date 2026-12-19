// image.cpp: the drawing surface of the agent's homebrew apps, PNG in and out
// (JPEG: jpeg_decode.cpp and jpeg_encode.cpp).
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

Image shrink(const Image& src, int w, int h) {
    if (w <= 0 || h <= 0 || src.w <= 0 || src.h <= 0) return Image();
    if (w >= src.w || h >= src.h) return scale(src, w, h);
    Image out;
    out.w = w;
    out.h = h;
    out.px.resize((size_t)w * h);
    for (int y = 0; y < h; y++) {
        int y0 = y * src.h / h, y1 = std::max(y0 + 1, (y + 1) * src.h / h);
        for (int x = 0; x < w; x++) {
            int x0 = x * src.w / w, x1 = std::max(x0 + 1, (x + 1) * src.w / w);
            uint32_t sum[4] = {0, 0, 0, 0};
            for (int yy = y0; yy < y1; yy++)
                for (int xx = x0; xx < x1; xx++) {
                    uint32_t p = src.px[(size_t)yy * src.w + xx];
                    for (int k = 0; k < 4; k++) sum[k] += (p >> (k * 8)) & 255;
                }
            uint32_t cnt = (uint32_t)((y1 - y0) * (x1 - x0)), p = 0;
            for (int k = 0; k < 4; k++) p |= ((sum[k] + cnt / 2) / cnt) << (k * 8);
            out.px[(size_t)y * w + x] = p;
        }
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

}  // namespace oc::img
