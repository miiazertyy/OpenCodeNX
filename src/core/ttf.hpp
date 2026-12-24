// ttf.hpp: text from TrueType fonts, drawn by the program itself
// (stb_truetype), for pictures made without a GPU: the in-game overlay and
// the agent's homebrew apps. Stands alone (no other OpenCodeNX code), so the overlay's
// own build can take it.
#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace oc {

// Something glyphs are drawn on: an 8-bit coverage mask in colour c
// (0xAARRGGBB).
struct MaskTarget {
    virtual void mask(int x, int y, const uint8_t* m, int mw, int mh, uint32_t c) = 0;
    virtual ~MaskTarget() = default;
};

class TtfFont {
public:
    TtfFont();
    ~TtfFont();
    TtfFont(const TtfFont&) = delete;
    TtfFont& operator=(const TtfFont&) = delete;
    // Adds a face (the bytes stay the caller's); a character comes from the
    // first face that has it.
    bool add(const uint8_t* ttf, size_t size, bool chinese = false);
    // The characters Chinese and Japanese share come from the faces added as
    // Chinese (or not), as each writes some of them its own way.
    void set_chinese(bool on);
    bool ok() const { return !faces_.empty(); }
    int width(const std::string& s, int px);
    int line(int px) const { return px + px / 3; }   // line height
    // Draws s with its top at y; returns the x after it.
    int draw(MaskTarget& c, int x, int y, const std::string& s, int px, uint32_t color, int max_w = 0);
    // Splits s into lines of at most w pixels (at spaces when it can).
    std::vector<std::string> wrap(const std::string& s, int px, int w);
    // s cut to w pixels with "…".
    std::string fit(const std::string& s, int px, int w);

private:
    struct Glyph { int w = 0, h = 0, xoff = 0, yoff = 0, adv = 0; std::vector<uint8_t> bits; };
    struct Face;
    const Glyph& glyph(uint32_t cp, int px);
    std::vector<std::unique_ptr<Face>> faces_;
    std::map<uint64_t, Glyph> cache_;
    bool chinese_ = false;
};

}  // namespace oc
