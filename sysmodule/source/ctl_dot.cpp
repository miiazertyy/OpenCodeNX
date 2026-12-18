// ctl_dot.cpp: the dot at the top right of the console's screen while
// something controls or watches the console (Server::dot_step decides; the
// backend puts it on the screen). Its picture is made here, in portable
// code, so host tests can look at it.
#include "ctl.hpp"

#include <cmath>

namespace ocnxd {

const char* dot_name(Dot d) {
    switch (d) {
    case Dot::watched: return "watched";
    case Dot::controlled: return "controlled";
    default: return "off";
    }
}

// A disc in the dot's colour with a thin dark ring around it, so it shows
// on a bright game as well as a dark one; its edges are smoothed (4x4
// samples a pixel).
void dot_picture(Dot d, int size, std::vector<uint16_t>& px) {
    px.assign((size_t)size * size, 0);
    if (d == Dot::off || size <= 0) return;
    // iPhone's orange and green.
    float r = d == Dot::controlled ? 1.0f : 0x34 / 255.0f;
    float g = d == Dot::controlled ? 0x95 / 255.0f : 0xC7 / 255.0f;
    float b = d == Dot::controlled ? 0.0f : 0x59 / 255.0f;
    const float c = size / 2.0f, disc = size / 3.0f, ring = disc + size / 12.0f, ring_alpha = 0.45f;
    for (int y = 0; y < size; y++)
        for (int x = 0; x < size; x++) {
            int in_disc = 0, in_ring = 0;
            for (int sy = 0; sy < 4; sy++)
                for (int sx = 0; sx < 4; sx++) {
                    float dx = x + (sx + 0.5f) / 4 - c, dy = y + (sy + 0.5f) / 4 - c;
                    float dist = std::sqrt(dx * dx + dy * dy);
                    if (dist <= disc) in_disc++;
                    else if (dist <= ring) in_ring++;
                }
            float ad = in_disc / 16.0f, ar = in_ring / 16.0f * ring_alpha;
            float a = ad + ar;   // the disc and the ring don't overlap
            if (a <= 0) continue;
            // Straight alpha: the colour is the disc's, darkened by the ring's share.
            float k = ad / a;
            auto nib = [](float v) { return (uint16_t)std::lround(std::fmin(1.0f, std::fmax(0.0f, v)) * 15); };
            px[(size_t)y * size + x] = (uint16_t)(nib(r * k) | nib(g * k) << 4 | nib(b * k) << 8 | nib(a) << 12);
        }
}

}  // namespace ocnxd
