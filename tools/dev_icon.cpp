// dev_icon.cpp: the Dev Installer's icon, made from the app's (icon.jpg)
// while the Dev Installer builds, so the repository keeps one picture. The
// app's orange turns OpenCode's blue, and a "DEV" tag in the same blocky
// letters goes in the top right corner.
//
// It runs on the build machine: dev_icon <icon.jpg> <out.jpg>
// (devinstaller/Makefile builds it with the machine's own C++ compiler).
#include <cstdio>
#include <string>

#include "core/image.hpp"

namespace {

using oc::img::Image;

constexpr int kOrangeMax = 250;              // the orange's red (0xFAB283)
constexpr int kBlueR = 0x5C, kBlueG = 0x9C, kBlueB = 0xF5;
constexpr int kDarkR = 0x0A, kDarkG = 0x0A, kDarkB = 0x0A;

bool read_file(const char* path, std::string& out) {
    FILE* f = fopen(path, "rb");
    if (!f) return false;
    char buf[8192];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) out.append(buf, n);
    fclose(f);
    return true;
}

void put(Image& im, int x, int y, int r, int g, int b) {
    if (x < 0 || y < 0 || x >= im.w || y >= im.h) return;
    im.px[(size_t)y * im.w + x] = 0xFF000000u | ((uint32_t)b << 16) | ((uint32_t)g << 8) | (uint32_t)r;
}

void fill(Image& im, int x0, int y0, int w, int h, int r, int g, int b) {
    for (int y = y0; y < y0 + h; y++)
        for (int x = x0; x < x0 + w; x++) put(im, x, y, r, g, b);
}

// The letters, 3 by 5 blocks, as the icon's own "NX" is drawn.
const char* const kLetters[3][5] = {
    {"XX.", "X.X", "X.X", "X.X", "XX."},   // D
    {"XXX", "X..", "XX.", "X..", "XXX"},   // E
    {"X.X", "X.X", "X.X", "X.X", ".X."},   // V
};

}  // namespace

int main(int argc, char** argv) {
    if (argc != 3) {
        fprintf(stderr, "usage: dev_icon <icon.jpg> <out.jpg>\n");
        return 2;
    }
    std::string data, err;
    Image im;
    if (!read_file(argv[1], data) || !oc::img::jpeg_decode(data, im, &err)) {
        fprintf(stderr, "dev_icon: can't read %s %s\n", argv[1], err.c_str());
        return 1;
    }
    // The orange and its shade (red over green over blue, well apart) turn
    // blue, as bright as they were.
    for (auto& p : im.px) {
        int r = (int)(p & 0xFF), g = (int)((p >> 8) & 0xFF), b = (int)((p >> 16) & 0xFF);
        if (!(r > g && g > b && r - b > 40)) continue;
        float v = (float)r / kOrangeMax;
        if (v > 1) v = 1;
        int nr = (int)(kBlueR * v + 0.5f), ng = (int)(kBlueG * v + 0.5f), nb = (int)(kBlueB * v + 0.5f);
        p = 0xFF000000u | ((uint32_t)nb << 16) | ((uint32_t)ng << 8) | (uint32_t)nr;
    }
    // The tag: blue, the letters dark, its top level with the white block's.
    const int s = im.w * 4 / 256, pad = s + s / 2;
    const int tw = 3 * 3 * s + 2 * s + 2 * pad, th = 5 * s + 2 * pad;
    const int tx = im.w - tw - im.w * 8 / 256, ty = im.h * 21 / 256;
    fill(im, tx, ty, tw, th, kBlueR, kBlueG, kBlueB);
    for (int l = 0; l < 3; l++)
        for (int row = 0; row < 5; row++)
            for (int col = 0; col < 3; col++)
                if (kLetters[l][row][col] == 'X')
                    fill(im, tx + pad + l * 4 * s + col * s, ty + pad + row * s, s, s, kDarkR, kDarkG, kDarkB);
    std::string out = oc::img::jpeg_encode(im, 92);
    FILE* f = fopen(argv[2], "wb");
    if (!f || fwrite(out.data(), 1, out.size(), f) != out.size()) {
        fprintf(stderr, "dev_icon: can't write %s\n", argv[2]);
        if (f) fclose(f);
        return 1;
    }
    fclose(f);
    return 0;
}
