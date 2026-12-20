// ovl_qr.cpp: a small QR code encoder for the WebUI's address (ISO/IEC
// 18004): byte mode, error correction level M, versions 1 to 10 (up to 213
// bytes), the mask with the lowest penalty. The app's qrcodegen does every
// kind of code but took 10 KB of the overlay's packed size; tests check this
// one against it.
#include "ovl.hpp"

#include <algorithm>
#include <cstdlib>

namespace ovl {

namespace {

// Level M: error correction codewords per block, and blocks, versions 1-10.
const uint8_t kEcc[10] = {10, 16, 26, 18, 24, 16, 18, 22, 22, 26};
const uint8_t kBlocks[10] = {1, 1, 1, 2, 2, 4, 4, 4, 5, 5};
// The second alignment pattern coordinate (the first is 6), versions 2-10;
// versions 7-10 have a third, halfway.
const uint8_t kAlign[10] = {0, 18, 22, 26, 30, 34, 22, 24, 26, 28};

uint8_t gf_mul(uint8_t a, uint8_t b) {
    unsigned r = 0;
    for (int i = 7; i >= 0; i--) {
        r = (r << 1) ^ ((r >> 7) * 0x11D);
        r ^= ((b >> i) & 1) * a;
    }
    return (uint8_t)r;
}

struct Grid {
    int n = 0;
    std::vector<uint8_t> dark, fixed;   // fixed: a function pattern's module
    void set(int x, int y, bool d) {
        if (x < 0 || y < 0 || x >= n || y >= n) return;
        dark[(size_t)y * n + x] = d;
        fixed[(size_t)y * n + x] = 1;
    }
    bool at(int x, int y) const { return dark[(size_t)y * n + x] != 0; }
};

void finder(Grid& g, int cx, int cy) {
    for (int dy = -4; dy <= 4; dy++)
        for (int dx = -4; dx <= 4; dx++) {
            int d = std::max(std::abs(dx), std::abs(dy));
            g.set(cx + dx, cy + dy, d != 2 && d != 4);
        }
}

void format_bits(Grid& g, int mask) {
    int data = mask;   // level M is 00
    int rem = data;
    for (int i = 0; i < 10; i++) rem = (rem << 1) ^ ((rem >> 9) * 0x537);
    int bits = ((data << 10) | rem) ^ 0x5412;
    auto bit = [&](int i) { return ((bits >> i) & 1) != 0; };
    for (int i = 0; i <= 5; i++) g.set(8, i, bit(i));
    g.set(8, 7, bit(6));
    g.set(8, 8, bit(7));
    g.set(7, 8, bit(8));
    for (int i = 9; i < 15; i++) g.set(14 - i, 8, bit(i));
    for (int i = 0; i < 8; i++) g.set(g.n - 1 - i, 8, bit(i));
    for (int i = 8; i < 15; i++) g.set(8, g.n - 15 + i, bit(i));
    g.set(8, g.n - 8, true);   // the dark module
}

bool masked(int m, int x, int y) {
    switch (m) {
        case 0: return (x + y) % 2 == 0;
        case 1: return y % 2 == 0;
        case 2: return x % 3 == 0;
        case 3: return (x + y) % 3 == 0;
        case 4: return (x / 3 + y / 2) % 2 == 0;
        case 5: return x * y % 2 + x * y % 3 == 0;
        case 6: return (x * y % 2 + x * y % 3) % 2 == 0;
        default: return ((x + y) % 2 + x * y % 3) % 2 == 0;
    }
}

// The spec's penalty: runs of five or more, 2x2 blocks, finder-like
// patterns (dark 1:1:3:1:1 with four light on a side), and dark modules
// far from half.
long penalty(const Grid& g) {
    long p = 0;
    int n = g.n;
    for (int pass = 0; pass < 2; pass++)
        for (int a = 0; a < n; a++) {
            auto at = [&](int b) { return b >= 0 && b < n && (pass == 0 ? g.at(b, a) : g.at(a, b)); };
            int run = 1;
            for (int b = 1; b < n; b++) {
                if (at(b) != at(b - 1)) { run = 1; continue; }
                run++;
                p += run == 5 ? 3 : run > 5 ? 1 : 0;
            }
            static const bool kFinder[7] = {true, false, true, true, true, false, true};
            for (int b = 0; b + 7 <= n; b++) {
                bool same = true;
                for (int k = 0; k < 7 && same; k++) same = at(b + k) == kFinder[k];
                if (!same) continue;
                bool before = !at(b - 1) && !at(b - 2) && !at(b - 3) && !at(b - 4);
                bool after = !at(b + 7) && !at(b + 8) && !at(b + 9) && !at(b + 10);
                if (before || after) p += 40;
            }
        }
    for (int y = 0; y + 1 < n; y++)
        for (int x = 0; x + 1 < n; x++) {
            bool d = g.at(x, y);
            if (d == g.at(x + 1, y) && d == g.at(x, y + 1) && d == g.at(x + 1, y + 1)) p += 3;
        }
    long dark = 0;
    for (uint8_t v : g.dark) dark += v;
    long total = (long)n * n;
    return p + std::abs(dark * 20 - total * 10) / total * 10;
}

}  // namespace

std::vector<uint8_t> qr_modules(const std::string& text, int& n, int force_mask) {
    n = 0;
    // The smallest version the text fits (4 bits of mode, 8 or 16 of length).
    int ver = 0;
    Grid g;
    size_t total = 0;
    for (int v = 1; v <= 10 && !ver; v++) {
        g = Grid();
        g.n = 17 + 4 * v;
        g.dark.assign((size_t)g.n * g.n, 0);
        g.fixed.assign((size_t)g.n * g.n, 0);
        for (int i = 0; i < g.n; i++) {
            g.set(6, i, i % 2 == 0);
            g.set(i, 6, i % 2 == 0);
        }
        finder(g, 3, 3);
        finder(g, g.n - 4, 3);
        finder(g, 3, g.n - 4);
        if (v >= 2) {
            std::vector<int> pos = {6, kAlign[v - 1]};
            if (v >= 7) pos.push_back(2 * kAlign[v - 1] - 6);
            for (int ay : pos)
                for (int ax : pos) {
                    if ((ax == 6 && ay == 6) || (ax == 6 && ay == pos.back()) || (ax == pos.back() && ay == 6)) continue;
                    for (int dy = -2; dy <= 2; dy++)
                        for (int dx = -2; dx <= 2; dx++) g.set(ax + dx, ay + dy, std::max(std::abs(dx), std::abs(dy)) != 1);
                }
        }
        format_bits(g, 0);   // reserves the format areas
        if (v >= 7) {
            int rem = v;
            for (int i = 0; i < 12; i++) rem = (rem << 1) ^ ((rem >> 11) * 0x1F25);
            long bits = ((long)v << 12) | rem;
            for (int i = 0; i < 18; i++) {
                bool b = ((bits >> i) & 1) != 0;
                g.set(g.n - 11 + i % 3, i / 3, b);
                g.set(i / 3, g.n - 11 + i % 3, b);
            }
        }
        size_t free_modules = 0;
        for (uint8_t f : g.fixed) free_modules += !f;
        total = free_modules / 8;
        size_t data = total - (size_t)kEcc[v - 1] * kBlocks[v - 1];
        size_t need = (4 + (v < 10 ? 8 : 16) + 8 * text.size() + 7) / 8;
        if (need <= data) ver = v;
    }
    if (!ver || text.empty()) return {};
    int ecc = kEcc[ver - 1], blocks = kBlocks[ver - 1];
    size_t data_len = total - (size_t)ecc * blocks;

    // The data: mode, length, the bytes, a terminator, then 0xEC 0x11 pads.
    std::vector<uint8_t> data;
    uint32_t acc = 0;
    int nbits = 0;
    auto put = [&](uint32_t v, int bits) {
        for (int i = bits - 1; i >= 0; i--) {
            acc = (acc << 1) | ((v >> i) & 1);
            if (++nbits == 8) {
                data.push_back((uint8_t)acc);
                acc = 0;
                nbits = 0;
            }
        }
    };
    put(4, 4);
    put((uint32_t)text.size(), ver < 10 ? 8 : 16);
    for (unsigned char c : text) put(c, 8);
    int term = (int)std::min<size_t>(4, data_len * 8 - (data.size() * 8 + nbits));
    put(0, term);
    if (nbits) put(0, 8 - nbits);
    for (uint8_t pad = 0xEC; data.size() < data_len; pad ^= 0xEC ^ 0x11) data.push_back(pad);

    // Reed-Solomon: the generator's coefficients (roots 2^0 .. 2^(ecc-1)).
    std::vector<uint8_t> gen((size_t)ecc, 0);
    gen[(size_t)ecc - 1] = 1;
    uint8_t root = 1;
    for (int i = 0; i < ecc; i++) {
        for (int j = 0; j < ecc; j++) {
            gen[(size_t)j] = gf_mul(gen[(size_t)j], root);
            if (j + 1 < ecc) gen[(size_t)j] ^= gen[(size_t)j + 1];
        }
        root = gf_mul(root, 2);
    }
    // Blocks: the short ones first, the long ones a data codeword more.
    int short_blocks = blocks - (int)(total % (size_t)blocks);
    int short_len = (int)(total / (size_t)blocks) - ecc;
    std::vector<std::vector<uint8_t>> dblk, eblk;
    size_t at = 0;
    for (int b = 0; b < blocks; b++) {
        int len = short_len + (b >= short_blocks ? 1 : 0);
        std::vector<uint8_t> d(data.begin() + (long)at, data.begin() + (long)at + len);
        at += (size_t)len;
        std::vector<uint8_t> r((size_t)ecc, 0);
        for (uint8_t c : d) {
            uint8_t f = c ^ r[0];
            r.erase(r.begin());
            r.push_back(0);
            for (int j = 0; j < ecc; j++) r[(size_t)j] ^= gf_mul(gen[(size_t)j], f);
        }
        dblk.push_back(d);
        eblk.push_back(r);
    }
    std::vector<uint8_t> words;
    for (int i = 0; i <= short_len; i++)
        for (int b = 0; b < blocks; b++)
            if (i < (int)dblk[(size_t)b].size()) words.push_back(dblk[(size_t)b][(size_t)i]);
    for (int i = 0; i < ecc; i++)
        for (int b = 0; b < blocks; b++) words.push_back(eblk[(size_t)b][(size_t)i]);

    // Placed in two-module columns from the right, up then down, round
    // the vertical timing pattern.
    size_t bit = 0;
    for (int right = g.n - 1; right >= 1; right -= 2) {
        if (right == 6) right = 5;
        for (int k = 0; k < g.n; k++) {
            bool up = ((right + 1) & 2) == 0;
            int y = up ? g.n - 1 - k : k;
            for (int j = 0; j < 2; j++) {
                int x = right - j;
                if (g.fixed[(size_t)y * g.n + x]) continue;
                bool d = bit < words.size() * 8 && ((words[bit / 8] >> (7 - bit % 8)) & 1);
                g.dark[(size_t)y * g.n + x] = d;
                bit++;
            }
        }
    }
    // The mask with the lowest penalty (or the one asked for, in tests).
    int best = force_mask;
    if (best < 0 || best > 7) {
        long low = 0;
        for (int m = 0; m < 8; m++) {
            Grid t = g;
            for (int y = 0; y < t.n; y++)
                for (int x = 0; x < t.n; x++)
                    if (!t.fixed[(size_t)y * t.n + x] && masked(m, x, y)) t.dark[(size_t)y * t.n + x] ^= 1;
            format_bits(t, m);
            long p = penalty(t);
            if (m == 0 || p < low) {
                low = p;
                best = m;
            }
        }
    }
    for (int y = 0; y < g.n; y++)
        for (int x = 0; x < g.n; x++)
            if (!g.fixed[(size_t)y * g.n + x] && masked(best, x, y)) g.dark[(size_t)y * g.n + x] ^= 1;
    format_bits(g, best);
    n = g.n;
    return g.dark;
}

}  // namespace ovl
