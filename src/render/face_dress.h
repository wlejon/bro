#pragma once

// What text asks of a face by the name of its family: a palette, the features a
// page's names stand for, and the size that makes it look as large as another
// (font-palette, font-variant-alternates, font-size-adjust).

#include "gfx/font.h"

#include "css/font_rules.h"

#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace bro::render {

/// A page's @font-palette-values and @font-feature-values.
struct FamilyRules {
    std::vector<htmlayout::css::FontPaletteRule> palettes;
    std::vector<htmlayout::css::FontFeatureValuesRule> featureValues;
    bool operator==(const FamilyRules&) const = default;
};
using FamilyRulesRef = std::shared_ptr<const FamilyRules>;

struct FaceDress {
    std::string palette;      // font-palette; empty for normal
    std::string alternates;   // css::alternateNames()
    htmlayout::css::FontSizeAdjust adjust;

    bool none() const {
        return palette.empty() && alternates.empty() && adjust.value == htmlayout::css::FontSizeAdjust::kNone;
    }
};

/// The face as text wants it, `family` being the name it was found by; the same
/// one each time. `rules` may be null. Any thread.
gfx::FaceRef dressed(const gfx::FaceRef& face, const FaceDress& dress, std::string_view family, const FamilyRules* rules);

/// How large one of a face's metrics is in text of size 1.
float aspectOf(const gfx::Face& face, htmlayout::css::FontSizeAdjust::Metric metric);

} // namespace bro::render
