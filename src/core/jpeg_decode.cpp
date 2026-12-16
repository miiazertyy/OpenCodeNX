// jpeg_decode.cpp: baseline JPEG to pixels (see image.hpp), for the icons of
// homebrew .nro files. Huffman-coded, 8-bit, grey or YCbCr with any
// subsampling, restart markers; progressive and arithmetic-coded files are
// refused.
#include <algorithm>
#include <cmath>
#include <cstring>

#include "image.hpp"

namespace oc::img {

namespace {

const uint8_t kZigzag[64] = {0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,  12, 19, 26, 33, 40, 48,
                             41, 34, 27, 20, 13, 6,  7,  14, 21, 28, 35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23,
                             30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63};

struct Huff {
    uint8_t vals[256] = {};
    int mincode[17] = {}, maxcode[17] = {}, valptr[17] = {};
    bool ok = false;
};

struct Comp {
    int id = 0, h = 1, v = 1, tq = 0, td = 0, ta = 0;
    int stride = 0, rows = 0;   // the plane, padded to whole MCUs
    std::vector<uint8_t> px;
    int dc = 0;
};

class Decoder {
public:
    Decoder(std::string_view d) : p_((const uint8_t*)d.data()), n_(d.size()) {}

    bool run(Image& out, std::string& err) {
        if (n_ < 4 || p_[0] != 0xFF || p_[1] != 0xD8) return fail(err, "not a JPEG");
        pos_ = 2;
        while (pos_ + 4 <= n_) {
            if (p_[pos_] != 0xFF) return fail(err, "damaged (expected a marker)");
            uint8_t m = p_[pos_ + 1];
            pos_ += 2;
            if (m == 0xFF) {   // fill byte
                pos_--;
                continue;
            }
            if (m == 0xD9) break;
            if (m >= 0xD0 && m <= 0xD7) continue;
            size_t len = ((size_t)p_[pos_] << 8) | p_[pos_ + 1];
            if (len < 2 || pos_ + len > n_) return fail(err, "damaged (a segment runs past the end)");
            const uint8_t* s = p_ + pos_ + 2;
            size_t sl = len - 2;
            pos_ += len;
            switch (m) {
                case 0xDB: if (!dqt(s, sl)) return fail(err, "damaged quantization table"); break;
                case 0xC4: if (!dht(s, sl)) return fail(err, "damaged Huffman table"); break;
                case 0xDD: if (sl < 2) return fail(err, "damaged restart interval"); restart_ = (s[0] << 8) | s[1]; break;
                case 0xC0: case 0xC1: if (!sof(s, sl)) return fail(err, "unsupported frame (size or components)"); break;
                case 0xC2: case 0xC6: case 0xCA: case 0xCE: return fail(err, "progressive JPEG");
                case 0xC3: case 0xC5: case 0xC7: case 0xC9: case 0xCB: case 0xCD: case 0xCF: return fail(err, "unsupported JPEG coding");
                case 0xDA:
                    if (!sos(s, sl)) return fail(err, "damaged scan");
                    break;
                default: break;   // APPn, COM...
            }
        }
        if (comps_.empty() || !scanned_) return fail(err, "no image data");
        convert(out);
        return true;
    }

private:
    const uint8_t* p_;
    size_t n_, pos_ = 0;
    uint16_t q_[4][64] = {};
    Huff dc_[4], ac_[4];
    std::vector<Comp> comps_;
    int w_ = 0, h_ = 0, hmax_ = 1, vmax_ = 1, mcux_ = 0, mcuy_ = 0, restart_ = 0;
    bool scanned_ = false;
    uint32_t bits_ = 0;
    int nbits_ = 0;

    static bool fail(std::string& err, const char* m) {
        err = m;
        return false;
    }

    bool dqt(const uint8_t* s, size_t n) {
        size_t i = 0;
        while (i < n) {
            int pq = s[i] >> 4, tq = s[i] & 15;
            i++;
            if (tq > 3 || i + (pq ? 128 : 64) > n) return false;
            for (int k = 0; k < 64; k++) q_[tq][k] = pq ? (uint16_t)((s[i + 2 * k] << 8) | s[i + 2 * k + 1]) : s[i + k];
            i += pq ? 128 : 64;
        }
        return true;
    }

    bool dht(const uint8_t* s, size_t n) {
        size_t i = 0;
        while (i + 17 <= n) {
            int tc = s[i] >> 4, th = s[i] & 15;
            if (tc > 1 || th > 3) return false;
            Huff& h = tc ? ac_[th] : dc_[th];
            const uint8_t* counts = s + i + 1;
            int total = 0;
            for (int l = 0; l < 16; l++) total += counts[l];
            i += 17;
            if (total > 256 || i + (size_t)total > n) return false;
            memcpy(h.vals, s + i, (size_t)total);
            i += (size_t)total;
            int code = 0, k = 0;
            for (int l = 1; l <= 16; l++) {
                h.valptr[l] = k;
                h.mincode[l] = code;
                code += counts[l - 1];
                k += counts[l - 1];
                h.maxcode[l] = counts[l - 1] ? code - 1 : -1;
                code <<= 1;
            }
            h.ok = true;
        }
        return i == n;
    }

    bool sof(const uint8_t* s, size_t n) {
        if (n < 6 || s[0] != 8) return false;
        h_ = (s[1] << 8) | s[2];
        w_ = (s[3] << 8) | s[4];
        int nc = s[5];
        if (w_ <= 0 || h_ <= 0 || w_ > 8192 || h_ > 8192 || (nc != 1 && nc != 3) || n < 6 + (size_t)nc * 3) return false;
        comps_.assign((size_t)nc, Comp());
        for (int c = 0; c < nc; c++) {
            Comp& k = comps_[(size_t)c];
            k.id = s[6 + c * 3];
            k.h = s[7 + c * 3] >> 4;
            k.v = s[7 + c * 3] & 15;
            k.tq = s[8 + c * 3] & 3;
            if (k.h < 1 || k.h > 4 || k.v < 1 || k.v > 4) return false;
            hmax_ = std::max(hmax_, k.h);
            vmax_ = std::max(vmax_, k.v);
        }
        mcux_ = (w_ + 8 * hmax_ - 1) / (8 * hmax_);
        mcuy_ = (h_ + 8 * vmax_ - 1) / (8 * vmax_);
        for (auto& k : comps_) {
            k.stride = mcux_ * k.h * 8;
            k.rows = mcuy_ * k.v * 8;
            k.px.assign((size_t)k.stride * k.rows, 128);
        }
        return true;
    }

    // ── The entropy-coded data ──
    int byte() {
        if (pos_ >= n_) return 0;
        uint8_t b = p_[pos_];
        if (b != 0xFF) {
            pos_++;
            return b;
        }
        if (pos_ + 1 < n_ && p_[pos_ + 1] == 0x00) {
            pos_ += 2;
            return 0xFF;
        }
        return 0;   // a marker: zeros from here on
    }
    int bit() {
        if (nbits_ == 0) {
            bits_ = (uint32_t)byte();
            nbits_ = 8;
        }
        nbits_--;
        return (int)((bits_ >> nbits_) & 1);
    }
    int get(int n) {
        int v = 0;
        while (n-- > 0) v = (v << 1) | bit();
        return v;
    }
    int extend(int v, int s) { return s && v < (1 << (s - 1)) ? v - (1 << s) + 1 : v; }
    int decode(const Huff& h) {
        int code = 0;
        for (int l = 1; l <= 16; l++) {
            code = (code << 1) | bit();
            if (code <= h.maxcode[l]) return h.vals[(h.valptr[l] + code - h.mincode[l]) & 255];
        }
        return -1;
    }

    bool block(Comp& c, int bx, int by) {
        const Huff& dh = dc_[c.td];
        const Huff& ah = ac_[c.ta];
        if (!dh.ok || !ah.ok) return false;
        float coef[64] = {};
        int t = decode(dh);
        if (t < 0 || t > 16) return false;
        c.dc += t ? extend(get(t), t) : 0;
        const uint16_t* q = q_[c.tq];
        coef[0] = (float)(c.dc * q[0]);
        for (int k = 1; k < 64;) {
            int rs = decode(ah);
            if (rs < 0) return false;
            int r = rs >> 4, s = rs & 15;
            if (s == 0) {
                if (r != 15) break;
                k += 16;
                continue;
            }
            k += r;
            if (k > 63) break;
            coef[kZigzag[k]] = (float)(extend(get(s), s) * q[k]);
            k++;
        }
        idct(coef, c.px.data() + (size_t)by * 8 * c.stride + (size_t)bx * 8, c.stride);
        return true;
    }

    static void idct(const float* in, uint8_t* out, int stride) {
        static float cs[8][8];
        static bool ready = false;
        if (!ready) {
            for (int x = 0; x < 8; x++)
                for (int u = 0; u < 8; u++)
                    cs[x][u] = (u == 0 ? std::sqrt(0.125f) : 0.5f) * std::cos((2 * x + 1) * u * 3.14159265f / 16);
            ready = true;
        }
        float tmp[64];
        for (int v = 0; v < 8; v++)       // rows: along u
            for (int x = 0; x < 8; x++) {
                float s = 0;
                for (int u = 0; u < 8; u++) s += cs[x][u] * in[v * 8 + u];
                tmp[v * 8 + x] = s;
            }
        for (int x = 0; x < 8; x++)       // columns: along v
            for (int y = 0; y < 8; y++) {
                float s = 0;
                for (int v = 0; v < 8; v++) s += cs[y][v] * tmp[v * 8 + x];
                int p = (int)std::lround(s + 128);
                out[(size_t)y * stride + x] = (uint8_t)(p < 0 ? 0 : p > 255 ? 255 : p);
            }
    }

    void reset() {
        nbits_ = 0;
        for (auto& c : comps_) c.dc = 0;
        // Past the restart marker.
        while (pos_ + 1 < n_ && !(p_[pos_] == 0xFF && p_[pos_ + 1] >= 0xD0 && p_[pos_ + 1] <= 0xD7)) pos_++;
        if (pos_ + 1 < n_) pos_ += 2;
    }

    bool sos(const uint8_t* s, size_t n) {
        if (comps_.empty() || n < 1) return false;
        int ns = s[0];
        if (ns < 1 || ns > (int)comps_.size() || n < 1 + (size_t)ns * 2 + 3) return false;
        std::vector<Comp*> sc;
        for (int i = 0; i < ns; i++) {
            Comp* c = nullptr;
            for (auto& k : comps_)
                if (k.id == s[1 + i * 2]) c = &k;
            if (!c) return false;
            c->td = (s[2 + i * 2] >> 4) & 3;
            c->ta = s[2 + i * 2] & 3;
            c->dc = 0;
            sc.push_back(c);
        }
        nbits_ = 0;
        int todo = restart_;
        auto next = [&] {
            if (restart_ && todo-- == 0) {
                reset();
                todo = restart_ - 1;
            }
        };
        if (ns == 1) {   // one component: its own grid of blocks
            Comp& c = *sc[0];
            int bw = ((w_ * c.h + hmax_ - 1) / hmax_ + 7) / 8, bh = ((h_ * c.v + vmax_ - 1) / vmax_ + 7) / 8;
            for (int by = 0; by < bh; by++)
                for (int bx = 0; bx < bw; bx++) {
                    next();
                    if (!block(c, bx, by)) return false;
                }
        } else {
            for (int my = 0; my < mcuy_; my++)
                for (int mx = 0; mx < mcux_; mx++) {
                    next();
                    for (Comp* c : sc)
                        for (int v = 0; v < c->v; v++)
                            for (int h = 0; h < c->h; h++)
                                if (!block(*c, mx * c->h + h, my * c->v + v)) return false;
                }
        }
        // On to the next marker.
        while (pos_ + 1 < n_ && !(p_[pos_] == 0xFF && p_[pos_ + 1] != 0x00 && !(p_[pos_ + 1] >= 0xD0 && p_[pos_ + 1] <= 0xD7))) pos_++;
        scanned_ = true;
        return true;
    }

    void convert(Image& out) {
        out.w = w_;
        out.h = h_;
        out.px.assign((size_t)w_ * h_, 0);
        const Comp& y0 = comps_[0];
        for (int y = 0; y < h_; y++)
            for (int x = 0; x < w_; x++) {
                auto at = [&](const Comp& c) { return c.px[(size_t)(y * c.v / vmax_) * c.stride + (size_t)(x * c.h / hmax_)]; };
                int Y = at(y0), r, g, b;
                if (comps_.size() == 3) {
                    float cb = (float)at(comps_[1]) - 128, cr = (float)at(comps_[2]) - 128;
                    r = (int)std::lround(Y + 1.402f * cr);
                    g = (int)std::lround(Y - 0.344136f * cb - 0.714136f * cr);
                    b = (int)std::lround(Y + 1.772f * cb);
                } else {
                    r = g = b = Y;
                }
                auto c8 = [](int v) { return (uint32_t)(v < 0 ? 0 : v > 255 ? 255 : v); };
                out.px[(size_t)y * w_ + x] = c8(r) | (c8(g) << 8) | (c8(b) << 16) | 0xFF000000u;
            }
    }
};

}  // namespace

bool jpeg_decode(std::string_view data, Image& out, std::string* err) {
    std::string e;
    Decoder d(data);
    if (d.run(out, e)) return true;
    out = Image();
    if (err) *err = e;
    return false;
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

}  // namespace oc::img
