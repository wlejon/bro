#pragma once

// A font as mathematical layout asks about it (htmlayout's math::MathFont):
// the OpenType MATH table, read through HarfBuzz, and the marks of the glyphs.
// Everything is in px at the font's size. Not shared between threads, as the
// HbFont it holds is not.

#include "layout/math/math_font.h"
#include "render/hb_font.h"

#include <cstdint>
#include <map>
#include <tuple>

namespace bro::render {

class MathFont final : public htmlayout::layout::math::MathFont {
public:
    explicit MathFont(const gfx::Font& font);

    const gfx::Font& font() const { return hb_.font(); }

    bool hasMath() const override { return hasMath_; }
    float constant(htmlayout::layout::math::Constant c) const override;
    uint32_t glyph(char32_t c) const override { return hb_.font().glyph(c); }
    uint32_t alternate(char32_t c, const char* feature, uint32_t value) const override;
    htmlayout::layout::math::GlyphInk ink(uint32_t glyph) const override;
    float italicCorrection(uint32_t glyph) const override;
    float topAccent(uint32_t glyph) const override;
    float kern(uint32_t glyph, htmlayout::layout::math::Corner corner, float height) const override;
    std::vector<htmlayout::layout::math::Variant> variants(uint32_t glyph, bool vertical) const override;
    htmlayout::layout::math::Assembly assembly(uint32_t glyph, bool vertical) const override;

private:
    mutable HbFont hb_;   // keeps what it measures
    bool hasMath_ = false;
    float xHeight_ = 0, ruleThickness_ = 0;
    // By character, feature tag and value.
    mutable std::map<std::tuple<char32_t, uint32_t, uint32_t>, uint32_t> alternates_;
};

} // namespace bro::render
