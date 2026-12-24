#pragma once

// Draws a DisplayList into memory: bro without a GPU, and what the GPU's own
// drawing (gfx/gpu.h) is held against.

#include "gfx/display_list.h"

#include <cstddef>
#include <cstdint>

namespace bro::gfx {

/// RGBA8, its colours multiplied by alpha. `rgba` is the first of them, the
/// pixel at `at`'s top left.
struct Pixels {
    uint8_t* rgba = nullptr;
    size_t stride = 0;
    IRect at;
    uint8_t* row(int y) const { return rgba + size_t(y - at.top) * stride; }
    uint8_t* pixel(int x, int y) const { return row(y) + size_t(x - at.left) * 4; }
};

/// On top of what `to` holds.
void draw(const DisplayList& list, const Pixels& to);

} // namespace bro::gfx
