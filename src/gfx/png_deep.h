#pragma once

// PNG files that say what space their colours are in, of 8 or 16 bits a channel.

#include "gfx/color_space.h"

#include <vector>

namespace bro::gfx {

struct PngKind {
    Space space = Space::Srgb;
    bool deep = false;     // 16 bits
    bool bright = false;   // what is brighter than white is kept: the ST 2084 curve, white at 203 nits
};

/// `rgba` is in `kind.space`, not multiplied by alpha, rows packed. Without
/// `bright` what lies outside 0..1 is brought within it. Empty when it cannot be made.
std::vector<uint8_t> encodePng(const float* rgba, int width, int height, PngKind kind);

/// An ICC profile of the space.
std::vector<uint8_t> iccProfile(Space space);

} // namespace bro::gfx
