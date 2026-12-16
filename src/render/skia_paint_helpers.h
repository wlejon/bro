#pragma once

// Shared Skia 2D paint-server helpers used by both SkiaRenderer (GPU) and
// RasterRenderer (CPU/server), keeping CSS gradient interpolation and SVG
// fill/stroke/clip behavior strictly identical across both backends.

#include "render/renderer.h"

#include <include/core/SkCanvas.h>
#include <include/core/SkColor.h>
#include <include/core/SkTextBlob.h>

#include <span>
#include <string_view>

namespace bro::render {

SkColor colorToSkColor(bromath::Color c);

void paintLinearGradient(SkCanvas* canvas, float x, float y, float w, float h,
                         float startX, float startY, float endX, float endY,
                         std::span<const ColorStop> stops, bool repeat = false);

void paintRadialGradient(SkCanvas* canvas, float x, float y, float w, float h,
                         float cx, float cy, float rx, float ry,
                         std::span<const ColorStop> stops, bool repeat = false);

void paintConicGradient(SkCanvas* canvas, float x, float y, float w, float h,
                        float cx, float cy, float angleDeg,
                        std::span<const ColorStop> stops, bool repeat = false);

void paintSvgPath(SkCanvas* canvas, std::string_view d, PathFillRule rule,
                  const GradientPaint& fill, std::span<const ColorStop> fillStops,
                  const GradientPaint& stroke, std::span<const ColorStop> strokeStops,
                  const StrokeStyle& ss, std::span<const float> dash);

void paintSvgTextBlob(SkCanvas* canvas, const SkTextBlob* blob, float x, float y,
                      const GradientPaint& fill, std::span<const ColorStop> fillStops,
                      const GradientPaint& stroke, std::span<const ColorStop> strokeStops,
                      const StrokeStyle& ss, std::span<const float> dash);

void applySvgPathClip(SkCanvas* canvas, std::string_view d, PathFillRule rule);

} // namespace bro::render
