// image.hpp: pictures drawn by the program itself (the agent's homebrew apps' screen),
// and the image files they need: PNG in and out, and JPEG in and out (the
// icon of a homebrew .nro is a 256x256 JPEG).
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "ttf.hpp"

namespace oc::img {

// Pixels are 32-bit with the bytes R, G, B, A in memory (SDL's RGBA32),
// straight alpha. Colours handed to the drawing functions are 0xAARRGGBB.
struct Image {
    int w = 0, h = 0;
    std::vector<uint32_t> px;
};

inline uint32_t to_pixel(uint32_t argb) {
    return ((argb >> 16) & 0xFF) | (argb & 0xFF00) | ((argb & 0xFF) << 16) | (argb & 0xFF000000u);
}
inline uint32_t to_argb(uint32_t p) {
    return ((p & 0xFF) << 16) | (p & 0xFF00) | ((p >> 16) & 0xFF) | (p & 0xFF000000u);
}

class Surface : public MaskTarget {
public:
    Surface(int w, int h);
    int width() const { return img_.w; }
    int height() const { return img_.h; }
    const uint32_t* pixels() const { return img_.px.data(); }
    const Image& image() const { return img_; }

    void clip(int x, int y, int w, int h);
    void unclip();
    void clear(uint32_t argb);
    void fill(int x, int y, int w, int h, uint32_t argb);
    void frame(int x, int y, int w, int h, uint32_t argb, int t = 1);
    void line(int x0, int y0, int x1, int y1, uint32_t argb, int t = 1);
    void circle(int cx, int cy, int r, uint32_t argb, bool filled);
    void mask(int x, int y, const uint8_t* m, int mw, int mh, uint32_t argb) override;
    // An image scaled to w x h (bilinear), over what is there.
    void blit(const Image& src, int x, int y, int w, int h, uint8_t alpha = 255);

private:
    void blend(uint32_t* d, uint32_t argb, unsigned a);
    Image img_;
    int cx0_ = 0, cy0_ = 0, cx1_ = 0, cy1_ = 0;
};

bool png_decode(std::string_view data, Image& out, std::string* err = nullptr);
std::string png_encode(const Image& img);
// Baseline JPEG (grey or YCbCr, any subsampling, restart markers); false
// for progressive ones.
bool jpeg_decode(std::string_view data, Image& out, std::string* err = nullptr);
// Baseline JPEG, no chroma subsampling; alpha is dropped over black.
std::string jpeg_encode(const Image& img, int quality = 90);
Image scale(const Image& src, int w, int h);
// Smaller, each pixel the average of the ones it covers (no aliasing).
Image shrink(const Image& src, int w, int h);

}  // namespace oc::img
