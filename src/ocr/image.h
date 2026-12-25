#pragma once

// A picture of text made ready to be read: how much ink there is at each pixel,
// whatever the paper's colour and shade, and which way up its lines run; then
// the pieces of ink, the lines they stand in, and the ruled lines around them.

#include "gfx/geometry.h"

#include <cstdint>
#include <vector>

namespace bro::ocr {

struct Ink {
    int w = 0, h = 0;
    std::vector<float> ink;      // from 0, paper, to 1
    std::vector<uint8_t> dark;   // 1 where it counts as written on
    float skew = 0;              // degrees clockwise its lines were turned by, taken out since
    float at(int x, int y) const { return x < 0 || y < 0 || x >= w || y >= h ? 0.0f : ink[static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)]; }
    /// Where a place on it was before it was turned straight.
    gfx::Point before(gfx::Point p) const;
};

/// Light writing on dark counts as well as dark on light, each part of the
/// picture against its own ground.
Ink inkOf(const uint8_t* rgba, int w, int h);

struct Piece {                   // ink that hangs together
    gfx::IRect box;
    int pixels = 0;
    int line = -1;
};

struct TextLine {
    std::vector<int> pieces;     // from the left
    gfx::IRect box;
    float base = 0, slope = 0;   // the baseline is at base + slope * x
    float high = 0;              // the letters without ascenders, in pixels
    float other = 0;             // what that would be if all of them were capitals or digits; 0 where it is known
    float baseAt(float x) const { return base + slope * x; }
};

struct Layout {
    std::vector<Piece> pieces;
    std::vector<int32_t> piece;  // which one each pixel, or one beside it, is of; or -1
    std::vector<TextLine> lines;
    std::vector<gfx::Rect> rules;
    std::vector<gfx::Rect> pictures;
};

/// Ruled lines are taken out of `ink`.
Layout layoutOf(Ink& ink);

} // namespace bro::ocr
