#pragma once

// What a feature list (FontRef::features) says about which font is wanted,
// beside the OpenType features for its shaping: htmlayout's variantEntries()
// (css/font_variants.h).

#include "render/face_dress.h"

#include "css/font_design.h"

#include <string_view>

namespace bro::render {

struct FontRequest {
    int unsynthesized = 0;               // 1: no bold, 2: no slant made of a face without
    float stretch = 100;                 // font-stretch, in percent
    bool opticalSizing = true;           // font-optical-sizing
    htmlayout::css::FontAxes axes;       // font-variation-settings
    FaceDress dress;
};

/// The part of a feature list that has those entries, for a key; empty for
/// nearly all text.
std::string_view fontRequestIn(std::string_view cssFeatures);
/// Read from the whole list, or that part of it.
FontRequest readFontRequest(std::string_view cssFeatures);
/// Whether the list asks for a slanted font: how text is measured in one, whose
/// letters have widths of their own (FontRef::italic says it where text is drawn).
bool readFontSlant(std::string_view cssFeatures);

} // namespace bro::render
