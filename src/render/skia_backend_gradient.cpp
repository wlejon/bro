// SkiaRenderer's paint servers: CSS linear / radial / conic gradient fills,
// and SVG paths/text filled, stroked, or clipped via shared Skia paint helpers.

#include "render/skia_backend.h"
#include "render/shaped_run.h"
#include "render/skia_paint_helpers.h"

#include <include/core/SkTextBlob.h>

namespace bro::render {

void SkiaRenderer::fillLinearGradient(float x, float y, float w, float h,
                                      float startX, float startY, float endX, float endY,
                                      std::span<const ColorStop> stops, bool repeat) {
    paintLinearGradient(canvas_, x, y, w, h, startX, startY, endX, endY, stops, repeat);
}

void SkiaRenderer::fillRadialGradient(float x, float y, float w, float h,
                                      float cx, float cy, float rx, float ry,
                                      std::span<const ColorStop> stops, bool repeat) {
    paintRadialGradient(canvas_, x, y, w, h, cx, cy, rx, ry, stops, repeat);
}

void SkiaRenderer::fillConicGradient(float x, float y, float w, float h,
                                     float cx, float cy, float angleDeg,
                                     std::span<const ColorStop> stops, bool repeat) {
    paintConicGradient(canvas_, x, y, w, h, cx, cy, angleDeg, stops, repeat);
}

void SkiaRenderer::drawSvgPath(std::string_view d, PathFillRule rule,
                               const GradientPaint& fill, std::span<const ColorStop> fillStops,
                               const GradientPaint& stroke, std::span<const ColorStop> strokeStops,
                               const StrokeStyle& ss, std::span<const float> dash) {
    paintSvgPath(canvas_, d, rule, fill, fillStops, stroke, strokeStops, ss, dash);
}

void SkiaRenderer::drawSvgText(std::string_view text, float x, float y, FontRef font,
                               TextDirection direction,
                               const GradientPaint& fill, std::span<const ColorStop> fillStops,
                               const GradientPaint& stroke, std::span<const ColorStop> strokeStops,
                               const StrokeStyle& ss, std::span<const float> dash) {
    if (!canvas_ || text.empty()) return;
    const ShapedRun* run = shapeText(text, font, false, direction);
    if (!run) return;
    sk_sp<SkTextBlob> blob = run->makeBlob(Spacing{});
    drawSvgTextBlob(blob.get(), x, y, fill, fillStops, stroke, strokeStops, ss, dash);
}

void SkiaRenderer::drawSvgTextBlob(const SkTextBlob* blob, float x, float y,
                                   const GradientPaint& fill, std::span<const ColorStop> fillStops,
                                   const GradientPaint& stroke, std::span<const ColorStop> strokeStops,
                                   const StrokeStyle& ss, std::span<const float> dash) {
    paintSvgTextBlob(canvas_, blob, x, y, fill, fillStops, stroke, strokeStops, ss, dash);
}

void SkiaRenderer::clipSvgPath(std::string_view d, PathFillRule rule) {
    applySvgPathClip(canvas_, d, rule);
}

} // namespace bro::render
