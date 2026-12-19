// jpeg_encode.cpp: pixels to a baseline JPEG (see image.hpp), for the icons of
// homebrew .nro files. Apart from image.cpp so a tool on the build machine
// (tools/dev_icon.cpp) can use it without zlib.
#include <algorithm>
#include <cmath>
#include <cstring>

#include "image.hpp"

namespace oc::img {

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
