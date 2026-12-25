#include "render/face_dress.h"

#include "gfx/font_adjusted.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <mutex>
#include <unordered_map>
#include <utility>

namespace bro::render {

namespace css = htmlayout::css;

float aspectOf(const gfx::Face& face, css::FontSizeAdjust::Metric metric) {
    using Metric = css::FontSizeAdjust::Metric;
    constexpr float kEm = 1000;
    const auto advance = [&](char32_t c, float otherwise) {
        const uint16_t glyph = face.glyph(c);
        const float width = glyph ? face.advance(glyph, kEm, gfx::Hint::None) / kEm : 0;
        return width > 0 ? width : otherwise;
    };
    float at = 0;
    switch (metric) {
        case Metric::ExHeight: {
            const float x = std::fabs(face.metrics(kEm, gfx::Hint::None).xHeight) / kEm;
            at = x > 0 ? x : 0.5f;
            break;
        }
        case Metric::CapHeight: {
            const float cap = std::fabs(face.metrics(kEm, gfx::Hint::None).capHeight) / kEm;
            at = cap > 0 ? cap : 0.7f;
            break;
        }
        case Metric::ChWidth: at = advance(U'0', 0.5f); break;
        case Metric::IcWidth: at = advance(U'\u6C34', 1.0f); break;
        case Metric::IcHeight: at = 1; break;
    }
    return at * face.sizeAdjust();
}

gfx::FaceRef dressed(const gfx::FaceRef& face, const FaceDress& dress, std::string_view family, const FamilyRules* rules) {
    if (!face || dress.none()) return face;
    static const FamilyRules noRules;
    const FamilyRules& page = rules ? *rules : noRules;
    gfx::FaceChanges changes;
    std::string key = std::to_string(face->id());

    if (dress.adjust.value >= 0) {
        changes.size = std::max(dress.adjust.value / aspectOf(*face, dress.adjust.metric), 1e-3f);
        char text[32];
        std::snprintf(text, sizeof text, " %g", static_cast<double>(changes.size));
        key += text;
    }
    if (const std::string features = css::alternateFeatures(dress.alternates, family, page.featureValues); !features.empty()) {
        changes.features = face->features().empty() ? features : face->features() + "," + features;
        key += ' ' + features;
    }
    if (!dress.palette.empty() && face->colored()) {
        if (const auto palette = css::fontPaletteFor(dress.palette, family, page.palettes)) {
            changes.palette.base = palette->base;
            key += " p" + std::to_string(palette->base);
            for (const auto& [index, c] : palette->overrides) {
                changes.palette.colors.emplace_back(index, gfx::Color::rgba8(c.r, c.g, c.b, c.a));
                char text[32];
                std::snprintf(text, sizeof text, ",%u:%02x%02x%02x%02x", static_cast<unsigned>(index), c.r, c.g, c.b, c.a);
                key += text;
            }
        }
    }
    if (changes.none()) return face;

    static std::mutex mutex;
    static auto& made = *new std::unordered_map<std::string, gfx::FaceRef>;   // fonts are used until the process ends
    std::lock_guard lock(mutex);
    if (const auto it = made.find(key); it != made.end()) return it->second;
    if (made.size() >= 512) made.clear();
    return made[key] = gfx::changed(face, std::move(changes));
}

} // namespace bro::render
