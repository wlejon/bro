#include "render/hb_font.h"

#include <hb-ot.h>
#include <hb.h>

#include <algorithm>
#include <cmath>
#include <vector>

namespace bro::render {

namespace {

hb_position_t toHb(float v) {
    return static_cast<hb_position_t>(std::clamp(std::round(v * 65536.0f), -2147483520.0f, 2147483520.0f));
}

HbFont& self(void* data) { return *static_cast<HbFont*>(data); }

hb_font_funcs_t* functions() {
    static hb_font_funcs_t* const funcs = [] {
        hb_font_funcs_t* f = hb_font_funcs_create();
        hb_font_funcs_set_nominal_glyph_func(
            f,
            [](hb_font_t*, void* data, hb_codepoint_t c, hb_codepoint_t* glyph, void*) -> hb_bool_t {
                *glyph = self(data).font().glyph(static_cast<char32_t>(c));
                return *glyph != 0;
            },
            nullptr, nullptr);
        hb_font_funcs_set_glyph_h_advance_func(
            f,
            [](hb_font_t*, void* data, hb_codepoint_t glyph, void*) {
                return toHb(self(data).advance(static_cast<uint16_t>(glyph)));
            },
            nullptr, nullptr);
        hb_font_funcs_set_glyph_extents_func(
            f,
            [](hb_font_t*, void* data, hb_codepoint_t glyph, hb_glyph_extents_t* out, void*) -> hb_bool_t {
                const gfx::Rect& r = self(data).ink(static_cast<uint16_t>(glyph));
                *out = {toHb(r.left), toHb(-r.top), toHb(r.width()), toHb(-r.height())};
                return true;
            },
            nullptr, nullptr);
        hb_font_funcs_make_immutable(f);
        return f;
    }();
    return funcs;
}

} // namespace

HbFont::HbFont(const gfx::Font& font) : font_(font) {
    if (!font_.face) return;
    // What the functions leave out (variation selectors, vertical metrics)
    // comes from the font's own tables, through the parent.
    hb_font_t* tables = hb_font_create(font_.face->harfbuzz());
    std::vector<hb_variation_t> axes;
    for (const auto& [tag, value] : font_.face->axes()) axes.push_back({tag, value});
    if (!axes.empty()) hb_font_set_variations(tables, axes.data(), static_cast<unsigned>(axes.size()));
    hb_ = hb_font_create_sub_font(tables);
    hb_font_destroy(tables);
    hb_font_set_funcs(hb_, functions(), this, nullptr);
    const int scale = toHb(font_.size);
    hb_font_set_scale(hb_, scale, scale);
}

HbFont::~HbFont() {
    if (hb_) hb_font_destroy(hb_);
}

float HbFont::advance(uint16_t glyph) {
    const auto [it, fresh] = advances_.try_emplace(glyph, 0.0f);
    if (fresh) it->second = font_.advance(glyph);
    return it->second;
}

const gfx::Rect& HbFont::ink(uint16_t glyph) {
    const auto [it, fresh] = ink_.try_emplace(glyph);
    if (fresh) it->second = font_.inkBounds(glyph);
    return it->second;
}

} // namespace bro::render
