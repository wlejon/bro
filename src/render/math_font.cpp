#include "render/math_font.h"

#include <hb-ot.h>
#include <hb.h>

#include <algorithm>
#include <cmath>
#include <limits>

namespace bro::render {

namespace math = htmlayout::layout::math;

namespace {

float fromHb(hb_position_t v) { return static_cast<float>(v) / 65536.0f; }

hb_position_t toHb(float v) {
    return static_cast<hb_position_t>(std::clamp(std::round(v * 65536.0f), -2147483520.0f, 2147483520.0f));
}

hb_direction_t along(bool vertical) { return vertical ? HB_DIRECTION_BTT : HB_DIRECTION_LTR; }

hb_ot_math_constant_t constantOf(math::Constant c) {
    using C = math::Constant;
    switch (c) {
    case C::DisplayOperatorMinHeight: return HB_OT_MATH_CONSTANT_DISPLAY_OPERATOR_MIN_HEIGHT;
    case C::AxisHeight: return HB_OT_MATH_CONSTANT_AXIS_HEIGHT;
    case C::AccentBaseHeight: return HB_OT_MATH_CONSTANT_ACCENT_BASE_HEIGHT;
    case C::FlattenedAccentBaseHeight: return HB_OT_MATH_CONSTANT_FLATTENED_ACCENT_BASE_HEIGHT;
    case C::SubscriptShiftDown: return HB_OT_MATH_CONSTANT_SUBSCRIPT_SHIFT_DOWN;
    case C::SubscriptTopMax: return HB_OT_MATH_CONSTANT_SUBSCRIPT_TOP_MAX;
    case C::SubscriptBaselineDropMin: return HB_OT_MATH_CONSTANT_SUBSCRIPT_BASELINE_DROP_MIN;
    case C::SuperscriptShiftUp: return HB_OT_MATH_CONSTANT_SUPERSCRIPT_SHIFT_UP;
    case C::SuperscriptShiftUpCramped: return HB_OT_MATH_CONSTANT_SUPERSCRIPT_SHIFT_UP_CRAMPED;
    case C::SuperscriptBottomMin: return HB_OT_MATH_CONSTANT_SUPERSCRIPT_BOTTOM_MIN;
    case C::SuperscriptBaselineDropMax: return HB_OT_MATH_CONSTANT_SUPERSCRIPT_BASELINE_DROP_MAX;
    case C::SubSuperscriptGapMin: return HB_OT_MATH_CONSTANT_SUB_SUPERSCRIPT_GAP_MIN;
    case C::SuperscriptBottomMaxWithSubscript: return HB_OT_MATH_CONSTANT_SUPERSCRIPT_BOTTOM_MAX_WITH_SUBSCRIPT;
    case C::SpaceAfterScript: return HB_OT_MATH_CONSTANT_SPACE_AFTER_SCRIPT;
    case C::UpperLimitGapMin: return HB_OT_MATH_CONSTANT_UPPER_LIMIT_GAP_MIN;
    case C::UpperLimitBaselineRiseMin: return HB_OT_MATH_CONSTANT_UPPER_LIMIT_BASELINE_RISE_MIN;
    case C::LowerLimitGapMin: return HB_OT_MATH_CONSTANT_LOWER_LIMIT_GAP_MIN;
    case C::LowerLimitBaselineDropMin: return HB_OT_MATH_CONSTANT_LOWER_LIMIT_BASELINE_DROP_MIN;
    case C::StackTopShiftUp: return HB_OT_MATH_CONSTANT_STACK_TOP_SHIFT_UP;
    case C::StackTopDisplayStyleShiftUp: return HB_OT_MATH_CONSTANT_STACK_TOP_DISPLAY_STYLE_SHIFT_UP;
    case C::StackBottomShiftDown: return HB_OT_MATH_CONSTANT_STACK_BOTTOM_SHIFT_DOWN;
    case C::StackBottomDisplayStyleShiftDown: return HB_OT_MATH_CONSTANT_STACK_BOTTOM_DISPLAY_STYLE_SHIFT_DOWN;
    case C::StackGapMin: return HB_OT_MATH_CONSTANT_STACK_GAP_MIN;
    case C::StackDisplayStyleGapMin: return HB_OT_MATH_CONSTANT_STACK_DISPLAY_STYLE_GAP_MIN;
    case C::StretchStackTopShiftUp: return HB_OT_MATH_CONSTANT_STRETCH_STACK_TOP_SHIFT_UP;
    case C::StretchStackBottomShiftDown: return HB_OT_MATH_CONSTANT_STRETCH_STACK_BOTTOM_SHIFT_DOWN;
    case C::StretchStackGapAboveMin: return HB_OT_MATH_CONSTANT_STRETCH_STACK_GAP_ABOVE_MIN;
    case C::StretchStackGapBelowMin: return HB_OT_MATH_CONSTANT_STRETCH_STACK_GAP_BELOW_MIN;
    case C::FractionNumeratorShiftUp: return HB_OT_MATH_CONSTANT_FRACTION_NUMERATOR_SHIFT_UP;
    case C::FractionNumeratorDisplayStyleShiftUp:
        return HB_OT_MATH_CONSTANT_FRACTION_NUMERATOR_DISPLAY_STYLE_SHIFT_UP;
    case C::FractionDenominatorShiftDown: return HB_OT_MATH_CONSTANT_FRACTION_DENOMINATOR_SHIFT_DOWN;
    case C::FractionDenominatorDisplayStyleShiftDown:
        return HB_OT_MATH_CONSTANT_FRACTION_DENOMINATOR_DISPLAY_STYLE_SHIFT_DOWN;
    case C::FractionNumeratorGapMin: return HB_OT_MATH_CONSTANT_FRACTION_NUMERATOR_GAP_MIN;
    case C::FractionNumDisplayStyleGapMin: return HB_OT_MATH_CONSTANT_FRACTION_NUM_DISPLAY_STYLE_GAP_MIN;
    case C::FractionRuleThickness: return HB_OT_MATH_CONSTANT_FRACTION_RULE_THICKNESS;
    case C::FractionDenominatorGapMin: return HB_OT_MATH_CONSTANT_FRACTION_DENOMINATOR_GAP_MIN;
    case C::FractionDenomDisplayStyleGapMin: return HB_OT_MATH_CONSTANT_FRACTION_DENOM_DISPLAY_STYLE_GAP_MIN;
    case C::OverbarVerticalGap: return HB_OT_MATH_CONSTANT_OVERBAR_VERTICAL_GAP;
    case C::OverbarExtraAscender: return HB_OT_MATH_CONSTANT_OVERBAR_EXTRA_ASCENDER;
    case C::UnderbarVerticalGap: return HB_OT_MATH_CONSTANT_UNDERBAR_VERTICAL_GAP;
    case C::UnderbarExtraDescender: return HB_OT_MATH_CONSTANT_UNDERBAR_EXTRA_DESCENDER;
    case C::RadicalVerticalGap: return HB_OT_MATH_CONSTANT_RADICAL_VERTICAL_GAP;
    case C::RadicalDisplayStyleVerticalGap: return HB_OT_MATH_CONSTANT_RADICAL_DISPLAY_STYLE_VERTICAL_GAP;
    case C::RadicalRuleThickness: return HB_OT_MATH_CONSTANT_RADICAL_RULE_THICKNESS;
    case C::RadicalExtraAscender: return HB_OT_MATH_CONSTANT_RADICAL_EXTRA_ASCENDER;
    case C::RadicalKernBeforeDegree: return HB_OT_MATH_CONSTANT_RADICAL_KERN_BEFORE_DEGREE;
    case C::RadicalKernAfterDegree: return HB_OT_MATH_CONSTANT_RADICAL_KERN_AFTER_DEGREE;
    case C::RadicalDegreeBottomRaisePercent: return HB_OT_MATH_CONSTANT_RADICAL_DEGREE_BOTTOM_RAISE_PERCENT;
    }
    return HB_OT_MATH_CONSTANT_AXIS_HEIGHT;
}

} // namespace

MathFont::MathFont(const gfx::Font& font) : hb_(font) {
    if (!hb_.get()) return;
    hasMath_ = hb_ot_math_has_data(hb_font_get_face(hb_.get()));
    const gfx::FontMetrics m = font.metrics();
    xHeight_ = m.xHeight > 0 ? m.xHeight : 0.5f * font.size;
    ruleThickness_ = m.underlineThickness > 0 ? m.underlineThickness : 0.05f * font.size;
}

float MathFont::constant(math::Constant c) const {
    if (!hasMath_) return math::fallbackConstant(c, hb_.font().size, xHeight_, ruleThickness_);
    const hb_position_t v = hb_ot_math_get_constant(hb_.get(), constantOf(c));
    return c == math::Constant::RadicalDegreeBottomRaisePercent ? static_cast<float>(v) : fromHb(v);
}

uint32_t MathFont::alternate(char32_t c, const char* feature, uint32_t value) const {
    if (!hasMath_ || value == 0) return glyph(c);
    const hb_feature_t wanted{hb_tag_from_string(feature, -1), value, HB_FEATURE_GLOBAL_START, HB_FEATURE_GLOBAL_END};
    const std::tuple<char32_t, uint32_t, uint32_t> key{c, wanted.tag, value};
    const auto [it, fresh] = alternates_.try_emplace(key, 0u);
    if (!fresh) return it->second;
    // Shaped alone, as the text around it is (shaped_run.cpp).
    hb_buffer_t* const buffer = hb_buffer_create();
    const auto code = static_cast<uint32_t>(c);
    hb_buffer_add_utf32(buffer, &code, 1, 0, 1);
    hb_buffer_set_direction(buffer, HB_DIRECTION_LTR);
    hb_buffer_set_script(buffer, HB_SCRIPT_MATH);
    hb_buffer_guess_segment_properties(buffer);
    hb_shape(hb_.get(), buffer, &wanted, 1);
    unsigned count = 0;
    const hb_glyph_info_t* const info = hb_buffer_get_glyph_infos(buffer, &count);
    it->second = count == 1 && info[0].codepoint ? info[0].codepoint : glyph(c);
    hb_buffer_destroy(buffer);
    return it->second;
}

math::GlyphInk MathFont::ink(uint32_t glyph) const {
    const auto id = static_cast<uint16_t>(glyph);
    const gfx::Rect& r = hb_.ink(id);
    return {hb_.advance(id), r.left, r.right, -r.top, r.bottom};
}

float MathFont::italicCorrection(uint32_t glyph) const {
    return hasMath_ ? fromHb(hb_ot_math_get_glyph_italics_correction(hb_.get(), glyph)) : 0.0f;
}

float MathFont::topAccent(uint32_t glyph) const {
    // Without a table the middle of the advance is no better than the middle
    // of the mark, which layout works out itself.
    if (!hasMath_) return std::numeric_limits<float>::quiet_NaN();
    return fromHb(hb_ot_math_get_glyph_top_accent_attachment(hb_.get(), glyph));
}

float MathFont::kern(uint32_t glyph, math::Corner corner, float height) const {
    if (!hasMath_) return 0;
    const hb_ot_math_kern_t at = corner == math::Corner::TopRight      ? HB_OT_MATH_KERN_TOP_RIGHT
                                 : corner == math::Corner::TopLeft     ? HB_OT_MATH_KERN_TOP_LEFT
                                 : corner == math::Corner::BottomRight ? HB_OT_MATH_KERN_BOTTOM_RIGHT
                                                                       : HB_OT_MATH_KERN_BOTTOM_LEFT;
    return fromHb(hb_ot_math_get_glyph_kerning(hb_.get(), glyph, at, toHb(height)));
}

std::vector<math::Variant> MathFont::variants(uint32_t glyph, bool vertical) const {
    std::vector<math::Variant> out;
    if (!hasMath_) return out;
    hb_ot_math_glyph_variant_t some[16];
    for (unsigned start = 0;;) {
        unsigned count = 16;
        const unsigned total = hb_ot_math_get_glyph_variants(hb_.get(), glyph, along(vertical), start, &count, some);
        for (unsigned i = 0; i < count; ++i) out.push_back({some[i].glyph, fromHb(some[i].advance)});
        start += count;
        if (count == 0 || start >= total) return out;
    }
}

math::Assembly MathFont::assembly(uint32_t glyph, bool vertical) const {
    math::Assembly out;
    if (!hasMath_) return out;
    out.minOverlap = fromHb(hb_ot_math_get_min_connector_overlap(hb_.get(), along(vertical)));
    hb_ot_math_glyph_part_t some[16];
    for (unsigned start = 0;;) {
        unsigned count = 16;
        hb_position_t italic = 0;
        const unsigned total =
            hb_ot_math_get_glyph_assembly(hb_.get(), glyph, along(vertical), start, &count, some, &italic);
        out.italic = fromHb(italic);
        for (unsigned i = 0; i < count; ++i)
            out.parts.push_back({some[i].glyph, fromHb(some[i].start_connector_length),
                                 fromHb(some[i].end_connector_length), fromHb(some[i].full_advance),
                                 (some[i].flags & HB_OT_MATH_GLYPH_PART_FLAG_EXTENDER) != 0});
        start += count;
        if (count == 0 || start >= total) return out;
    }
}

} // namespace bro::render
