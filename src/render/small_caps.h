#pragma once

// Small capitals made of a font's capitals, for a font that has none of its own
// (CSS Fonts 4 §6.6): seven tenths of the size.

#include "gfx/font.h"

#include <cstdint>
#include <string_view>
#include <unordered_map>

namespace bro::render {

/// Which letters are to be small capitals, and the OpenType features by which a
/// font with its own has them.
struct SmallCapsWanted {
    bool small = false, capitals = false;
    uint32_t smallFeature = 0, capitalsFeature = 0;
    explicit operator bool() const { return small || capitals; }
};
/// As a feature list asks for it (htmlayout's css/font_variants.h, "cap=").
SmallCapsWanted smallCapsWanted(std::string_view cssFeatures);

class SmallCaps {
public:
    /// The face to draw `c` with where `face` would: one that gives its capital,
    /// smaller, or `face` itself.
    gfx::FaceRef faceFor(const gfx::FaceRef& face, char32_t c, const SmallCapsWanted& wanted);
    void clear() {
        made_.clear();
        has_.clear();
    }

private:
    bool has(const gfx::Face& face, uint32_t feature);

    std::unordered_map<uint32_t, gfx::FaceRef> made_;   // by the id of the face it is made of
    std::unordered_map<uint64_t, bool> has_;            // by face and feature
};

} // namespace bro::render
