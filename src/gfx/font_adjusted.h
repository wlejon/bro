#pragma once

// A face with something about it changed: an @font-face rule's metrics and
// characters, or capitals drawn for small letters.

#include "gfx/font.h"

#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace bro::gfx {

struct FaceChanges {
    /// The characters it is for, in order, both ends included. Empty: all it has.
    std::vector<std::pair<char32_t, char32_t>> characters;
    /// What to draw a character as.
    char32_t (*as)(char32_t) = nullptr;
    /// Times the size text is set in; on top of the face's own (Face::sizeAdjust).
    float size = 1;
    /// Parts of the size; below 0 the face's own.
    float ascent = -1, descent = -1, lineGap = -1;
    /// OpenType features it is shaped with unless the text asks otherwise ("liga=0,ss01=1").
    std::string features;
    /// What its colour glyphs are drawn in.
    Palette palette;
    /// What it counts as, whatever its file says.
    std::optional<FontStyle> style;

    bool none() const {
        return characters.empty() && !as && size == 1 && ascent < 0 && descent < 0 && lineGap < 0 && features.empty() &&
               palette.plain() && !style;
    }
};

/// `face` itself when nothing changes.
FaceRef changed(FaceRef face, FaceChanges how);

} // namespace bro::gfx
