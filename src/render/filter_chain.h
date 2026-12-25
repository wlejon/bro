#pragma once

// CSS filters, blend modes and SVG <filter> graphs as gfx has them.

#include "render/renderer.h"

#include "gfx/filter.h"

#include <span>

namespace bro::render {

gfx::Blend toGfxBlend(BlendMode mode);

/// A CSS filter chain, of what `in` makes (null: of the layer itself); an empty
/// one is `in`.
gfx::FilterRef cssFilter(std::span<const CssFilterParams> filters, gfx::FilterRef in = nullptr);

// The Filter Effects color matrices CSS and SVG share, row-major 4x5 with
// offsets in 0..1: saturate(s) (CSS saturate(), feColorMatrix type=saturate),
// a hue rotation by `degrees` (CSS hue-rotate(), type=hueRotate), and
// luminanceToAlpha.
void SaturateMatrix(float s, float out[20]);
void HueRotateMatrix(float degrees, float out[20]);
void LuminanceToAlphaMatrix(float out[20]);

/// An SVG <filter> (Renderer::saveLayerWithSvgFilter): primitives in document
/// order, inputs by index, each in its color-interpolation-filters space,
/// cropped to its subregion, the result in sRGB cropped to `region`. The source
/// graphic is what `source` makes (null: the layer itself).
gfx::FilterRef svgFilter(std::span<const SvgFilterPrimitive> prims, std::span<const float> data,
                         const gfx::Rect& region, gfx::FilterRef source = nullptr);

} // namespace bro::render
