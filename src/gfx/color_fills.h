#pragma once

// What a drawing is given names colours in sRGB, whatever it is drawn on; a
// Canvas whose list is not plain puts them into its format as it writes them
// (canvas.cpp). Images say their own format, and are converted as they are
// read (Shading, shaders/draw.bk).

#include "gfx/filter.h"

namespace bro::gfx {

/// Within 0..1 too, where the format is not wide.
Color inFormat(const Color& c, PixelFormat to, Space from = Space::Srgb);
/// A gradient with its stops so; anything else as it is.
ShaderRef inFormat(const ShaderRef& shader, PixelFormat to);
/// A filter with its colours so, and the filters it reads. Where the space is
/// linear already, ToLinear and ToSrgb have nothing to do.
FilterRef inFormat(const FilterRef& filter, PixelFormat to);

} // namespace bro::gfx
