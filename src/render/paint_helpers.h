#pragma once

// What CSS and SVG say of colour, in gfx's terms, for whatever draws with it:
// the renderers, the canvas.

#include "render/renderer.h"
#include "render/text_blob.h"

#include <span>
#include <string_view>

namespace bro::render {

/// Rounded to the 8-bit sRGB a CSS colour is.
gfx::Color toGfxColor(bromath::Color c);
/// A gradient's, which is not.
gfx::Color toGfxStopColor(bromath::Color c);

void paintLinearGradient(gfx::Canvas& canvas, float x, float y, float w, float h,
                         float startX, float startY, float endX, float endY,
                         std::span<const ColorStop> stops, bool repeat = false);

void paintRadialGradient(gfx::Canvas& canvas, float x, float y, float w, float h,
                         float cx, float cy, float rx, float ry,
                         std::span<const ColorStop> stops, bool repeat = false);

void paintConicGradient(gfx::Canvas& canvas, float x, float y, float w, float h,
                        float cx, float cy, float angleDeg,
                        std::span<const ColorStop> stops, bool repeat = false);

void paintSvgPath(gfx::Canvas& canvas, std::string_view d, PathFillRule rule,
                  const GradientPaint& fill, std::span<const ColorStop> fillStops,
                  const GradientPaint& stroke, std::span<const ColorStop> strokeStops,
                  const StrokeStyle& ss, std::span<const float> dash);

void paintSvgTextBlob(gfx::Canvas& canvas, const TextBlob& blob, float x, float y,
                      const GradientPaint& fill, std::span<const ColorStop> fillStops,
                      const GradientPaint& stroke, std::span<const ColorStop> strokeStops,
                      const StrokeStyle& ss, std::span<const float> dash);

void applySvgPathClip(gfx::Canvas& canvas, std::string_view d, PathFillRule rule);

} // namespace bro::render
