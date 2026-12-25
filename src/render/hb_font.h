#pragma once

// A gfx::Font as HarfBuzz sees it: which glyph a character has and how far it
// moves the pen come from the system's own font, so that text is as wide as it
// is drawn. Measures are kept, as the system is slow to give them. Not shared
// between threads.

#include "gfx/font.h"

#include <cstdint>
#include <unordered_map>

namespace bro_hb { struct hb_font_t; }
using bro_hb::hb_font_t;

namespace bro::render {

class HbFont {
public:
    explicit HbFont(const gfx::Font& font);
    ~HbFont();
    HbFont(const HbFont&) = delete;
    HbFont& operator=(const HbFont&) = delete;

    hb_font_t* get() const { return hb_; }
    const gfx::Font& font() const { return font_; }

    float advance(uint16_t glyph);
    /// Where the glyph leaves a mark, about its origin.
    const gfx::Rect& ink(uint16_t glyph);

private:
    gfx::Font font_;
    hb_font_t* hb_ = nullptr;
    std::unordered_map<uint16_t, float> advances_;
    std::unordered_map<uint16_t, gfx::Rect> ink_;
};

} // namespace bro::render
