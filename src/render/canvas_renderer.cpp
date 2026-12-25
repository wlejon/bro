#include "render/canvas_renderer.h"

#include "render/filter_chain.h"
#include "render/font_request.h"
#include "render/paint_helpers.h"
#include "render/text_blob.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace bro::render {

using bromath::Color;

namespace {

gfx::RRect rounded(float x, float y, float w, float h, const Radii& r) {
    return gfx::RRect::make(gfx::Rect::xywh(x, y, w, h),
                            {{r.x[0], r.y[0]}, {r.x[1], r.y[1]}, {r.x[2], r.y[2]}, {r.x[3], r.y[3]}});
}

gfx::Paint filled(Color c, bool smooth = true) {
    gfx::Paint p;
    p.color = toGfxColor(c);
    p.smooth = smooth;
    return p;
}

// Of width 0, a line one pixel wide.
gfx::Paint stroked(Color c, float width, bool smooth = true) {
    gfx::Paint p = filled(c, smooth);
    p.stroke.emplace().width = width;
    return p;
}

// What is thinner than a pixel once it is scaled is one pixel wide, and as
// strong as it is thin: by the middle of pixels alone it would be there or not
// as its place has it. Along one axis: from `at`, `size` long, drawn at
// `scale` and moved by `shift`.
void wholePixel(float& at, float& size, float scale, float shift, float& strength) {
    const float pixels = size * std::fabs(scale);
    if (!(pixels > 0.0f && pixels < 0.999f)) return;
    const float middle = std::floor((at + size / 2) * scale + shift) + 0.5f;
    size = 1.0f / std::fabs(scale);
    at = (middle - shift) / scale - size / 2;
    strength *= pixels;
}

// A blur radius of CSS's is two of a Gaussian's deviations.
gfx::Paint blurred(Color c, float blur) {
    gfx::Paint p = filled(c);
    p.blur = std::max(0.0f, blur) / 2.0f;
    return p;
}

} // namespace

void CanvasRenderer::startCanvas(std::unique_ptr<gfx::DisplayList> list, int width, int height) {
    own_.reset();
    list_ = std::move(list);
    canvas_ = &own_.emplace(*list_, width, height);
    minSaveCount_ = 1;
}

std::unique_ptr<gfx::DisplayList> CanvasRenderer::finishCanvas() {
    if (canvas_) canvas_->restoreToCount(1);
    canvas_ = nullptr;
    own_.reset();
    return std::move(list_);
}

void CanvasRenderer::clear(Color color) {
    if (canvas_) canvas_->clear(toGfxColor(color));
}

void CanvasRenderer::drawRect(float x, float y, float w, float h, Color color) {
    if (canvas_) canvas_->drawRect(gfx::Rect::xywh(x, y, w, h), stroked(color, 0, false));
}

void CanvasRenderer::drawRoundRect(float x, float y, float w, float h, float rx, float ry, Color color) {
    if (canvas_) canvas_->drawRRect(gfx::RRect::make(gfx::Rect::xywh(x, y, w, h), rx, ry), stroked(color, 0, false));
}

void CanvasRenderer::fillRect(float x, float y, float w, float h, Color color) {
    if (!canvas_) return;
    gfx::Paint paint = filled(color, false);
    if (const gfx::Matrix& m = canvas_->matrix(); m.isScaleTranslate()) {
        float strength = 1.0f;
        wholePixel(x, w, m.a, m.e, strength);
        wholePixel(y, h, m.d, m.f, strength);
        paint.color.a *= strength;
    }
    canvas_->drawRect(gfx::Rect::xywh(x, y, w, h), paint);
}

void CanvasRenderer::fillRoundRect(float x, float y, float w, float h, float rx, float ry, Color color) {
    if (canvas_) canvas_->drawRRect(gfx::RRect::make(gfx::Rect::xywh(x, y, w, h), rx, ry), filled(color, false));
}

void CanvasRenderer::fillRoundRectRadii(float x, float y, float w, float h, const Radii& r, Color color) {
    if (canvas_) canvas_->drawRRect(rounded(x, y, w, h, r), filled(color));
}

void CanvasRenderer::drawRoundRectRadii(float x, float y, float w, float h,
                                        const Radii& r, float strokeWidth, Color color) {
    if (canvas_) canvas_->drawRRect(rounded(x, y, w, h, r), stroked(color, strokeWidth));
}

void CanvasRenderer::setClipRRect(float x, float y, float w, float h, const Radii& r) {
    if (canvas_) canvas_->clipRRect(rounded(x, y, w, h, r));
}

// ---- Text ---------------------------------------------------------------------------

const ShapedRun* CanvasRenderer::shapeText(std::string_view text, FontRef font,
                                           bool disableLigatures, TextDirection direction) {
    const std::string_view request = fontRequestIn(font.features);
    const float stretch = request.empty() ? 100.0f : readFontRequest(request).stretch;
    return shaper_.shape(text, fontFor(font), font.family, {font.weight, font.italic, stretch}, fallbackCache_, direction,
                         TextShapingEngine::ligaturesFor(disableLigatures, font.ligatures), font.features);
}

void CanvasRenderer::drawText(std::string_view text, float x, float y, FontRef font, Color color,
                              TextDirection direction) {
    drawTextEx(text, x, y, font, color, 0.0f, 0.0f, 0.0f, direction);
}

void CanvasRenderer::drawTextEx(std::string_view text, float x, float y,
                                FontRef font, Color color,
                                float letterSpacing, float blur,
                                float wordSpacing, TextDirection direction) {
    if (!canvas_ || text.empty()) return;
    const ShapedRun* run = shapeText(text, font, letterSpacing != 0.0f, direction);
    if (!run) return;
    drawTextBlob(run->makeBlob(Spacing{letterSpacing, wordSpacing}).get(), x, y, color, blur);
}

bool CanvasRenderer::drawTextBlob(const TextBlob* blob, float x, float y, Color color, float blur) {
    if (canvas_ && blob) render::drawTextBlob(*canvas_, *blob, x, y, blurred(color, blur));
    return true;
}

TextMetrics CanvasRenderer::measureText(std::string_view text, FontRef font, TextDirection direction) {
    const gfx::FontMetrics fm = fontFor(font).metrics();
    TextMetrics out{0.0f, 0.0f, -fm.ascent, fm.descent, fm.leading, fm.xHeight, fm.underline, fm.underlineThickness};
    if (text.empty()) return out;
    if (const ShapedRun* run = shapeText(text, font, false, direction)) {
        out.width = run->width();
        out.height = run->bounds().height();
    }
    return out;
}

const gfx::Font& CanvasRenderer::fontFor(const FontRef& ref) {
    FontKey key{std::string(ref.family), ref.size, ref.weight, ref.italic, ref.geometric, std::string(fontRequestIn(ref.features))};
    auto it = fonts_.find(key);
    if (it != fonts_.end()) return it->second;
    if (fonts_.size() >= 1024) {
        shaper_.clear();
        fonts_.clear();
    }
    gfx::Font font = resolveFont(ref.family, ref.size, {ref.weight, ref.italic}, faces_.get(), ref.geometric,
                                 key.request);
    return fonts_.emplace(std::move(key), std::move(font)).first->second;
}

void CanvasRenderer::setFontFaces(FontFaces faces) {
    if (faces == faces_) return;
    faces_ = std::move(faces);
    // The same descriptor can now resolve to a different face, so every run
    // shaped against the old one is stale — and so is every font found.
    shaper_.clear();
    fonts_.clear();
    fallbackCache_.clear();
    noteFontFaces();
}

// ---- Pictures and shapes --------------------------------------------------------------

void CanvasRenderer::drawLine(float x1, float y1, float x2, float y2, Color color, float thickness) {
    if (canvas_) canvas_->drawLine({x1, y1}, {x2, y2}, stroked(color, thickness, false));
}

void CanvasRenderer::drawPicture(const gfx::ImageRef& picture, float sx, float sy, float sw, float sh,
                                 float x, float y, float w, float h, ImageSampling sampling) {
    if (!canvas_ || !picture || sw <= 0 || sh <= 0 || w <= 0 || h <= 0) return;
    // Never a texel from outside a source rect that is part of the picture: the
    // kitty placeholder cells of one image are drawn as abutting pieces.
    const bool whole = sx <= 0 && sy <= 0 && sx + sw >= float(picture->width()) && sy + sh >= float(picture->height());
    gfx::Sampling how;
    if (sampling == ImageSampling::Pixelated) how.filter = gfx::Sampling::Filter::Nearest;
    else how.mipmaps = whole;
    gfx::Paint paint;
    paint.smooth = false;
    canvas_->drawImage(picture, gfx::Rect::xywh(sx, sy, sw, sh), gfx::Rect::xywh(x, y, w, h), how, paint, !whole);
}

void CanvasRenderer::drawPicturePattern(const gfx::ImageRef& tile, float tileW, float tileH, float x, float y, float w,
                                        float h) {
    if (!canvas_ || !tile || !(tileW > 0) || !(tileH > 0) || !(w > 0) || !(h > 0)) return;
    gfx::Paint paint;
    paint.smooth = false;
    paint.shader = gfx::Shader::picture(
        tile, gfx::Tile::Repeat, gfx::Tile::Repeat, {},
        gfx::Matrix::scale(tileW / static_cast<float>(tile->width()), tileH / static_cast<float>(tile->height())));
    canvas_->drawRect(gfx::Rect::xywh(x, y, w, h), paint);
}

void CanvasRenderer::drawCircle(float cx, float cy, float r, Color fill, Color stroke, float strokeWidth) {
    drawEllipse(cx, cy, r, r, fill, stroke, strokeWidth);
}

void CanvasRenderer::drawEllipse(float cx, float cy, float rx, float ry,
                                 Color fill, Color stroke, float strokeWidth) {
    if (!canvas_) return;
    const gfx::Rect oval{cx - rx, cy - ry, cx + rx, cy + ry};
    if (fill.a > 0) canvas_->drawOval(oval, filled(fill));
    if (stroke.a > 0 && strokeWidth > 0) canvas_->drawOval(oval, stroked(stroke, strokeWidth));
}

void CanvasRenderer::fillAndStroke(const gfx::Path& path, Color fill, Color stroke, float strokeWidth) {
    if (fill.a > 0) canvas_->drawPath(path, filled(fill));
    if (stroke.a > 0 && strokeWidth > 0) canvas_->drawPath(path, stroked(stroke, strokeWidth));
}

void CanvasRenderer::drawPath(std::string_view svgPathData, Color fill, Color stroke, float strokeWidth) {
    if (!canvas_ || svgPathData.empty()) return;
    if (const auto path = gfx::parseSvgPath(svgPathData)) fillAndStroke(*path, fill, stroke, strokeWidth);
}

namespace {
gfx::Path pathOf(std::span<const PointF> points, bool closed) {
    gfx::Path path;
    path.moveTo({points[0].x, points[0].y});
    for (size_t i = 1; i < points.size(); ++i) path.lineTo({points[i].x, points[i].y});
    if (closed) path.close();
    return path;
}
} // namespace

void CanvasRenderer::drawPolygon(std::span<const PointF> points, Color fill, Color stroke, float strokeWidth) {
    if (canvas_ && points.size() >= 2) fillAndStroke(pathOf(points, true), fill, stroke, strokeWidth);
}

void CanvasRenderer::drawPolyline(std::span<const PointF> points, Color stroke, float strokeWidth) {
    if (canvas_ && points.size() >= 2) fillAndStroke(pathOf(points, false), {0, 0, 0, 0}, stroke, strokeWidth);
}

void CanvasRenderer::drawBoxShadowRadii(float x, float y, float w, float h, const Radii& r,
                                        float offsetX, float offsetY, float blur, float spread,
                                        Color color, bool inset) {
    boxShadow(rounded(x, y, w, h, r), offsetX, offsetY, blur, spread, color, inset);
}

void CanvasRenderer::drawBoxShadow(float x, float y, float w, float h, float rx, float ry,
                                   float offsetX, float offsetY, float blur, float spread,
                                   Color color, bool inset) {
    boxShadow(gfx::RRect::make(gfx::Rect::xywh(x, y, w, h), rx, ry), offsetX, offsetY, blur, spread, color, inset);
}

void CanvasRenderer::boxShadow(const gfx::RRect& box, float offsetX, float offsetY, float blur, float spread,
                               Color color, bool inset) {
    if (!canvas_) return;
    // The box moved, and made larger by the spread — or, of an inset shadow,
    // smaller — its corners' radii with it. Sharp corners stay so.
    const float grow = inset ? -spread : spread;
    gfx::Point radii[4];
    for (int k = 0; k < 4; ++k) {
        const gfx::Point r = box.radii[k];
        if (r.x > 0 && r.y > 0) radii[k] = {std::max(0.0f, r.x + grow), std::max(0.0f, r.y + grow)};
    }
    const gfx::RRect shape = gfx::RRect::make(box.rect.offset(offsetX, offsetY).outset(grow, grow), radii);
    const gfx::Paint paint = blurred(color, blur);
    canvas_->save();
    if (inset) {
        canvas_->clipRRect(box);
        if (shape.rect.empty()) canvas_->drawRect(box.rect, filled(color));
        else canvas_->drawAround(shape, paint);
    } else {
        // Only outside the box: a shadow never shows through a transparent background.
        canvas_->clipRRect(box, true);
        canvas_->drawRRect(shape, paint);
    }
    canvas_->restore();
}

// ---- Layers, transforms, clips ----------------------------------------------------------

void CanvasRenderer::save() {
    if (canvas_) canvas_->save();
}

void CanvasRenderer::restore() {
    // Never below the level a partial raster's damage clip is held at.
    if (canvas_ && canvas_->saveCount() > minSaveCount_) canvas_->restore();
}

void CanvasRenderer::saveLayerAlpha(uint8_t alpha) {
    if (canvas_) canvas_->saveLayer(alpha / 255.0f);
}

void CanvasRenderer::translate(float dx, float dy) {
    if (canvas_) canvas_->translate(dx, dy);
}

void CanvasRenderer::scale(float sx, float sy) {
    if (canvas_) canvas_->scale(sx, sy);
}

void CanvasRenderer::rotate(float degrees) {
    if (canvas_) canvas_->rotateDegrees(degrees);
}

void CanvasRenderer::concat(float a, float b, float c, float d, float e, float f) {
    if (canvas_) canvas_->concat({a, b, c, d, e, f});
}

void CanvasRenderer::concat4x4(const float m[16]) {
    if (canvas_) canvas_->concat(gfx::Matrix::from4x4(m));
}

void CanvasRenderer::saveLayerWithFilter(std::span<const CssFilterParams> filters,
                                         float x, float y, float w, float h) {
    if (!canvas_) return;
    gfx::Layer layer;
    layer.filter = cssFilter(filters);
    const gfx::Rect box = gfx::Rect::xywh(x, y, w, h);
    layer.bounds = layer.filter ? layer.filter->reach(box) : box;
    canvas_->saveLayer(layer);
}

void CanvasRenderer::saveLayerWithBlend(BlendMode mode) {
    if (canvas_) canvas_->saveLayer(gfx::Layer{.blend = toGfxBlend(mode)});
}

void CanvasRenderer::saveLayerMask(MaskMode mode) {
    if (canvas_) canvas_->saveLayer(gfx::Layer{.blend = gfx::Blend::DstIn, .luminance = mode == MaskMode::Luminance});
}

void CanvasRenderer::saveLayerWithSvgFilter(std::span<const SvgFilterPrimitive> prims,
                                            std::span<const float> data,
                                            float x, float y, float w, float h) {
    if (!canvas_) return;
    const gfx::Rect region = gfx::Rect::xywh(x, y, w, h);
    gfx::Layer layer;
    layer.filter = svgFilter(prims, data, region);
    layer.bounds = region;
    canvas_->saveLayer(layer);
}

void CanvasRenderer::drawBackdropFilter(std::span<const CssFilterParams> filters,
                                        float x, float y, float w, float h, const Radii& r, float opacity) {
    if (!canvas_ || w <= 0 || h <= 0 || !(opacity > 0.0f)) return;
    gfx::Layer layer;
    layer.backdrop = cssFilter(filters);
    if (!layer.backdrop) return;
    layer.alpha = std::min(opacity, 1.0f);
    layer.bounds = gfx::Rect::xywh(x, y, w, h);
    // A layer that starts as what lies under it, filtered, and gets nothing
    // more. A blur reads past the box's edge, as CSS asks; the clip keeps what
    // comes of it inside.
    canvas_->save();
    canvas_->clipRRect(rounded(x, y, w, h, r));
    canvas_->saveLayer(layer);
    canvas_->restore();
    canvas_->restore();
}

void CanvasRenderer::setClip(float x, float y, float w, float h) {
    if (canvas_) canvas_->clipRect(gfx::Rect::xywh(x, y, w, h), false);
}

void CanvasRenderer::resetClip() {
    if (!canvas_) return;
    if (canvas_->saveCount() > minSaveCount_) canvas_->restore();
    canvas_->save();
}

void CanvasRenderer::setClipPolygon(std::span<const render::PointF> points) {
    if (canvas_ && !points.empty()) canvas_->clipPath(pathOf(points, true));
}

void CanvasRenderer::clipSvgPath(std::string_view d, PathFillRule rule) {
    if (canvas_) applySvgPathClip(*canvas_, d, rule);
}

// ---- Gradients and SVG --------------------------------------------------------------------

void CanvasRenderer::fillLinearGradient(float x, float y, float w, float h,
                                        float startX, float startY, float endX, float endY,
                                        std::span<const ColorStop> stops, bool repeat) {
    if (canvas_) paintLinearGradient(*canvas_, x, y, w, h, startX, startY, endX, endY, stops, repeat);
}

void CanvasRenderer::fillRadialGradient(float x, float y, float w, float h,
                                        float cx, float cy, float rx, float ry,
                                        std::span<const ColorStop> stops, bool repeat) {
    if (canvas_) paintRadialGradient(*canvas_, x, y, w, h, cx, cy, rx, ry, stops, repeat);
}

void CanvasRenderer::fillConicGradient(float x, float y, float w, float h,
                                       float cx, float cy, float angleDeg,
                                       std::span<const ColorStop> stops, bool repeat) {
    if (canvas_) paintConicGradient(*canvas_, x, y, w, h, cx, cy, angleDeg, stops, repeat);
}

void CanvasRenderer::drawSvgPath(std::string_view d, PathFillRule rule,
                                 const GradientPaint& fill, std::span<const ColorStop> fillStops,
                                 const GradientPaint& stroke, std::span<const ColorStop> strokeStops,
                                 const StrokeStyle& ss, std::span<const float> dash) {
    if (canvas_) paintSvgPath(*canvas_, d, rule, fill, fillStops, stroke, strokeStops, ss, dash);
}

void CanvasRenderer::drawSvgText(std::string_view text, float x, float y, FontRef font,
                                 TextDirection direction,
                                 const GradientPaint& fill, std::span<const ColorStop> fillStops,
                                 const GradientPaint& stroke, std::span<const ColorStop> strokeStops,
                                 const StrokeStyle& ss, std::span<const float> dash) {
    if (!canvas_ || text.empty()) return;
    const ShapedRun* run = shapeText(text, font, false, direction);
    if (run) drawSvgTextBlob(run->makeBlob().get(), x, y, fill, fillStops, stroke, strokeStops, ss, dash);
}

void CanvasRenderer::drawSvgTextBlob(const TextBlob* blob, float x, float y,
                                     const GradientPaint& fill, std::span<const ColorStop> fillStops,
                                     const GradientPaint& stroke, std::span<const ColorStop> strokeStops,
                                     const StrokeStyle& ss, std::span<const float> dash) {
    if (canvas_ && blob) paintSvgTextBlob(*canvas_, *blob, x, y, fill, fillStops, stroke, strokeStops, ss, dash);
}

} // namespace bro::render
