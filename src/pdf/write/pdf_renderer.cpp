#include "pdf/write/pdf_renderer.h"

#include "render/filter_chain.h"
#include "render/paint_helpers.h"

#include <algorithm>
#include <cmath>

namespace bro::pdf::write {

using bromath::Color;
using render::ColorStop;
using render::GradientPaint;
using render::PointF;
using render::Radii;

namespace {

gfx::RRect rounded(float x, float y, float w, float h, const Radii& r) {
    return gfx::RRect::make(gfx::Rect::xywh(x, y, w, h),
                            {{r.x[0], r.y[0]}, {r.x[1], r.y[1]}, {r.x[2], r.y[2]}, {r.x[3], r.y[3]}});
}

gfx::Paint filled(Color c) {
    gfx::Paint p;
    p.color = render::toGfxColor(c);
    return p;
}

gfx::Paint stroked(Color c, float width) {
    gfx::Paint p = filled(c);
    p.stroke.emplace().width = width;
    return p;
}

gfx::Path pathOf(std::span<const PointF> points, bool closed) {
    gfx::Path path;
    path.moveTo(points[0].x, points[0].y);
    for (size_t k = 1; k < points.size(); ++k) path.lineTo(points[k].x, points[k].y);
    if (closed) path.close();
    return path;
}

std::vector<gfx::GradientStop> stopsOf(std::span<const ColorStop> stops, float first = 0, float last = 1) {
    std::vector<gfx::GradientStop> out;
    out.reserve(stops.size());
    for (const ColorStop& s : stops) out.push_back({(s.offset - first) / (last - first), render::toGfxStopColor(s.color)});
    return out;
}

// A repeating gradient repeats from its first stop to its last.
struct Period {
    float first = 0, last = 1;
    gfx::Tile tile = gfx::Tile::Clamp;
};
Period periodOf(std::span<const ColorStop> stops, bool repeat) {
    if (!repeat || stops.size() < 2) return {};
    const float first = stops.front().offset, last = stops.back().offset;
    if (last - first <= 1e-5f) return {};
    return {first, last, gfx::Tile::Repeat};
}

gfx::ShaderRef svgShader(const GradientPaint& g, std::span<const ColorStop> stops) {
    if (stops.empty()) return nullptr;
    const float* t = g.transform;
    const gfx::Matrix local{t[0], t[1], t[2], t[3], t[4], t[5]};
    const gfx::Tile tile = g.spread == GradientPaint::Spread::Reflect  ? gfx::Tile::Mirror
                           : g.spread == GradientPaint::Spread::Repeat ? gfx::Tile::Repeat
                                                                       : gfx::Tile::Clamp;
    if (g.kind == GradientPaint::Kind::Linear)
        return gfx::Shader::linear({g.p0[0], g.p0[1]}, {g.p1[0], g.p1[1]}, stopsOf(stops), tile, local);
    if (g.kind != GradientPaint::Kind::Radial) return nullptr;
    const gfx::Point centre{g.center[0], g.center[1]};
    const gfx::Point focal = g.hasFocal ? gfx::Point{g.focal[0], g.focal[1]} : centre;
    return gfx::Shader::radial(focal, std::max(g.focalRadius, 0.0f), centre, std::max(g.radius, 0.0001f), stopsOf(stops), tile, local);
}

// Fill, then stroke, each as `draw(paint)`.
template <typename Draw>
void svgPasses(const GradientPaint& fill, std::span<const ColorStop> fillStops, const GradientPaint& stroke,
               std::span<const ColorStop> strokeStops, const render::StrokeStyle& ss, std::span<const float> dash,
               Draw&& draw) {
    const auto pass = [&](const GradientPaint& g, std::span<const ColorStop> stops, gfx::Paint paint) {
        if (g.kind == GradientPaint::Kind::Solid) {
            if (g.color.a <= 0) return;
            paint.color = render::toGfxColor(g.color);
        } else {
            paint.shader = svgShader(g, stops);
            if (!paint.shader) return;
        }
        draw(paint);
    };
    if (fill.kind != GradientPaint::Kind::None) pass(fill, fillStops, {});
    if (stroke.kind == GradientPaint::Kind::None || ss.width <= 0) return;
    gfx::Paint paint;
    gfx::Stroke& s = paint.stroke.emplace();
    s.width = ss.width;
    s.miterLimit = ss.miterLimit;
    s.cap = ss.cap == render::StrokeStyle::Cap::Round    ? gfx::Stroke::Cap::Round
            : ss.cap == render::StrokeStyle::Cap::Square ? gfx::Stroke::Cap::Square
                                                         : gfx::Stroke::Cap::Butt;
    s.join = ss.join == render::StrokeStyle::Join::Round   ? gfx::Stroke::Join::Round
             : ss.join == render::StrokeStyle::Join::Bevel ? gfx::Stroke::Join::Bevel
                                                           : gfx::Stroke::Join::Miter;
    if (dash.size() >= 2) {
        s.dash.assign(dash.begin(), dash.end());
        s.dashOffset = ss.dashOffset;
    }
    pass(stroke, strokeStops, paint);
}

std::optional<gfx::Path> svgPath(std::string_view d, render::PathFillRule rule) {
    if (d.empty()) return std::nullopt;
    std::optional<gfx::Path> path = gfx::parseSvgPath(d);
    if (path) path->rule = rule == render::PathFillRule::EvenOdd ? gfx::FillRule::EvenOdd : gfx::FillRule::NonZero;
    return path;
}

gfx::Paint shaded(gfx::ShaderRef shader) {
    gfx::Paint p;
    p.shader = std::move(shader);
    return p;
}

} // namespace

std::vector<GlyphText> textsOf(std::string_view text, const std::vector<render::ShapedRun::ClusterInfo>& clusters) {
    std::vector<GlyphText> out;
    out.reserve(clusters.size());
    size_t glyph = 0;
    for (const auto& c : clusters) {
        const size_t from = std::min(c.byteStart, text.size()), to = std::clamp(c.byteEnd, from, text.size());
        if (c.glyphCount > 0) out.push_back({glyph, c.glyphCount, std::string(text.substr(from, to - from))});
        glyph += c.glyphCount;
    }
    return out;
}

void PdfRenderer::clear(Color color) {
    if (color.a <= 0) return;
    p_.save();
    p_.setMatrix({});
    p_.drawRect(p_.clipBounds(), filled(color));
    p_.restore();
}

// ---- Boxes ------------------------------------------------------------------------

void PdfRenderer::drawRect(float x, float y, float w, float h, Color color) {
    p_.drawRect(gfx::Rect::xywh(x, y, w, h), stroked(color, 0));
}
void PdfRenderer::drawRoundRect(float x, float y, float w, float h, float rx, float ry, Color color) {
    p_.drawRRect(gfx::RRect::make(gfx::Rect::xywh(x, y, w, h), rx, ry), stroked(color, 0));
}
void PdfRenderer::fillRect(float x, float y, float w, float h, Color color) {
    p_.drawRect(gfx::Rect::xywh(x, y, w, h), filled(color));
}
void PdfRenderer::fillRoundRect(float x, float y, float w, float h, float rx, float ry, Color color) {
    p_.drawRRect(gfx::RRect::make(gfx::Rect::xywh(x, y, w, h), rx, ry), filled(color));
}
void PdfRenderer::fillRoundRectRadii(float x, float y, float w, float h, const Radii& r, Color color) {
    p_.drawRRect(rounded(x, y, w, h, r), filled(color));
}
void PdfRenderer::drawRoundRectRadii(float x, float y, float w, float h, const Radii& r, float strokeWidth, Color color) {
    p_.drawRRect(rounded(x, y, w, h, r), stroked(color, strokeWidth));
}
void PdfRenderer::drawBoxShadow(float x, float y, float w, float h, float rx, float ry, float offsetX, float offsetY,
                                float blur, float spread, Color color, bool inset) {
    boxShadow(gfx::RRect::make(gfx::Rect::xywh(x, y, w, h), rx, ry), offsetX, offsetY, blur, spread, color, inset);
}
void PdfRenderer::drawBoxShadowRadii(float x, float y, float w, float h, const Radii& r, float offsetX, float offsetY,
                                     float blur, float spread, Color color, bool inset) {
    boxShadow(rounded(x, y, w, h, r), offsetX, offsetY, blur, spread, color, inset);
}

void PdfRenderer::boxShadow(const gfx::RRect& box, float offsetX, float offsetY, float blur, float spread, Color color,
                            bool inset) {
    // As CanvasRenderer has it: the box moved and made larger by the spread, an
    // inset one's hole smaller; sharp corners stay so.
    const float grow = inset ? -spread : spread;
    gfx::Point radii[4];
    for (int k = 0; k < 4; ++k) {
        const gfx::Point r = box.radii[k];
        if (r.x > 0 && r.y > 0) radii[k] = {std::max(0.0f, r.x + grow), std::max(0.0f, r.y + grow)};
    }
    const gfx::RRect shape = gfx::RRect::make(box.rect.offset(offsetX, offsetY).outset(grow, grow), radii);
    gfx::Paint paint = filled(color);
    paint.blur = std::max(0.0f, blur) / 2;
    p_.save();
    if (inset) {
        p_.clipRRect(box);
        if (shape.rect.empty()) p_.drawRect(box.rect, filled(color));
        else p_.drawAround(shape, paint);
    } else {
        p_.clipRRect(box, true);
        p_.drawRRect(shape, paint);
    }
    p_.restore();
}

// ---- Text -------------------------------------------------------------------------

void PdfRenderer::drawText(std::string_view text, float x, float y, render::FontRef font, Color color,
                           render::TextDirection direction) {
    drawTextEx(text, x, y, font, color, 0, 0, 0, direction);
}

void PdfRenderer::drawTextEx(std::string_view text, float x, float y, render::FontRef font, Color color, float letterSpacing,
                             float blur, float wordSpacing, render::TextDirection direction) {
    if (text.empty()) return;
    const render::ShapedRun* run = shaper_.shapeText(text, font, letterSpacing != 0, direction);
    if (!run) return;
    const render::Spacing spacing{letterSpacing, wordSpacing};
    const render::TextBlobRef blob = run->makeBlob(spacing);
    if (!blob) return;
    gfx::Paint paint = filled(color);
    paint.blur = std::max(0.0f, blur) / 2;
    p_.drawText(*blob, textsOf(text, run->clusterList(spacing)), x, y, paint);
}

bool PdfRenderer::drawTextBlob(const render::TextBlob* blob, float x, float y, Color color, float blur) {
    if (blob) {
        gfx::Paint paint = filled(color);
        paint.blur = std::max(0.0f, blur) / 2;
        p_.drawText(*blob, {}, x, y, paint);
    }
    return true;
}

void PdfRenderer::svgText(const render::TextBlob& blob, std::span<const GlyphText> texts, float x, float y,
                          const GradientPaint& fill, std::span<const ColorStop> fillStops, const GradientPaint& stroke,
                          std::span<const ColorStop> strokeStops, const render::StrokeStyle& style,
                          std::span<const float> dash) {
    bool selectable = true;   // once, not for the fill and the stroke both
    svgPasses(fill, fillStops, stroke, strokeStops, style, dash, [&](const gfx::Paint& paint) {
        p_.drawText(blob, texts, x, y, paint, selectable);
        selectable = false;
    });
}

void PdfRenderer::drawSvgText(std::string_view text, float x, float y, render::FontRef font, render::TextDirection direction,
                              const GradientPaint& fill, std::span<const ColorStop> fillStops, const GradientPaint& stroke,
                              std::span<const ColorStop> strokeStops, const render::StrokeStyle& style,
                              std::span<const float> dash) {
    if (text.empty()) return;
    const render::ShapedRun* run = shaper_.shapeText(text, font, false, direction);
    if (!run) return;
    if (const render::TextBlobRef blob = run->makeBlob())
        svgText(*blob, textsOf(text, run->clusterList()), x, y, fill, fillStops, stroke, strokeStops, style, dash);
}

void PdfRenderer::drawSvgTextBlob(const render::TextBlob* blob, float x, float y, const GradientPaint& fill,
                                  std::span<const ColorStop> fillStops, const GradientPaint& stroke,
                                  std::span<const ColorStop> strokeStops, const render::StrokeStyle& style,
                                  std::span<const float> dash) {
    if (blob) svgText(*blob, {}, x, y, fill, fillStops, stroke, strokeStops, style, dash);
}

// ---- Shapes and pictures ------------------------------------------------------------

void PdfRenderer::drawLine(float x1, float y1, float x2, float y2, Color color, float thickness) {
    gfx::Path p;
    p.moveTo(x1, y1).lineTo(x2, y2);
    p_.drawPath(p, stroked(color, thickness));
}

void PdfRenderer::drawPicture(const gfx::ImageRef& picture, float sx, float sy, float sw, float sh, float x, float y, float w,
                              float h, render::ImageSampling sampling) {
    if (!picture || sw <= 0 || sh <= 0 || w <= 0 || h <= 0) return;
    gfx::Sampling how;
    if (sampling == render::ImageSampling::Pixelated) how.filter = gfx::Sampling::Filter::Nearest;
    p_.drawImage(picture, gfx::Rect::xywh(sx, sy, sw, sh), gfx::Rect::xywh(x, y, w, h), how, {});
}

// One tile after another: they are all the one image in the file.
void PdfRenderer::drawPicturePattern(const gfx::ImageRef& tile, float tileW, float tileH, float x, float y, float w,
                                     float h) {
    if (!tile || !(tileW > 0) || !(tileH > 0)) return;
    const float iw = static_cast<float>(tile->width()), ih = static_cast<float>(tile->height());
    const double left = std::floor(static_cast<double>(x) / tileW), top = std::floor(static_cast<double>(y) / tileH);
    const double right = std::min<double>(std::ceil((x + w) / tileW), left + 1024), bottom = std::min<double>(std::ceil((y + h) / tileH), top + 1024);
    for (double j = top; j < bottom; ++j)
        for (double i = left; i < right; ++i)
            drawPicture(tile, 0, 0, iw, ih, static_cast<float>(i * tileW), static_cast<float>(j * tileH), tileW, tileH);
}

void PdfRenderer::shapes(const gfx::Path& path, Color fill, Color stroke, float strokeWidth) {
    if (fill.a > 0) p_.drawPath(path, filled(fill));
    if (stroke.a > 0 && strokeWidth > 0) p_.drawPath(path, stroked(stroke, strokeWidth));
}

void PdfRenderer::drawCircle(float cx, float cy, float r, Color fill, Color stroke, float strokeWidth) {
    drawEllipse(cx, cy, r, r, fill, stroke, strokeWidth);
}
void PdfRenderer::drawEllipse(float cx, float cy, float rx, float ry, Color fill, Color stroke, float strokeWidth) {
    gfx::Path p;
    p.addOval({cx - rx, cy - ry, cx + rx, cy + ry});
    shapes(p, fill, stroke, strokeWidth);
}
void PdfRenderer::drawPath(std::string_view d, Color fill, Color stroke, float strokeWidth) {
    if (d.empty()) return;
    if (const auto p = gfx::parseSvgPath(d)) shapes(*p, fill, stroke, strokeWidth);
}
void PdfRenderer::drawPolygon(std::span<const PointF> points, Color fill, Color stroke, float strokeWidth) {
    if (points.size() >= 2) shapes(pathOf(points, true), fill, stroke, strokeWidth);
}
void PdfRenderer::drawPolyline(std::span<const PointF> points, Color stroke, float strokeWidth) {
    if (points.size() >= 2) shapes(pathOf(points, false), {0, 0, 0, 0}, stroke, strokeWidth);
}

void PdfRenderer::drawSvgPath(std::string_view d, render::PathFillRule rule, const GradientPaint& fill,
                              std::span<const ColorStop> fillStops, const GradientPaint& stroke,
                              std::span<const ColorStop> strokeStops, const render::StrokeStyle& style,
                              std::span<const float> dash) {
    if (const auto p = svgPath(d, rule))
        svgPasses(fill, fillStops, stroke, strokeStops, style, dash, [&](const gfx::Paint& paint) { p_.drawPath(*p, paint); });
}

// ---- Layers and clips ---------------------------------------------------------------

void PdfRenderer::restore() {
    if (p_.saveCount() > floor_) p_.restore();
}
void PdfRenderer::saveLayerAlpha(uint8_t alpha) {
    gfx::Layer layer;
    layer.alpha = alpha / 255.0f;
    p_.saveLayer(layer);
}
void PdfRenderer::concat4x4(const float m[16]) { p_.concat(gfx::Matrix::from4x4(m)); }

void PdfRenderer::saveLayerWithFilter(std::span<const render::CssFilterParams> filters, float x, float y, float w, float h) {
    gfx::Layer layer;
    layer.filter = render::cssFilter(filters);
    if (layer.filter) layer.bounds = layer.filter->reach(gfx::Rect::xywh(x, y, w, h));
    p_.saveLayer(layer);
}
void PdfRenderer::saveLayerWithBlend(render::BlendMode mode) {
    gfx::Layer layer;
    layer.blend = render::toGfxBlend(mode);
    p_.saveLayer(layer);
}
void PdfRenderer::saveLayerMask(render::MaskMode mode) {
    gfx::Layer layer;
    layer.blend = gfx::Blend::DstIn;
    layer.luminance = mode == render::MaskMode::Luminance;
    p_.saveLayer(layer);
}
void PdfRenderer::saveLayerWithSvgFilter(std::span<const render::SvgFilterPrimitive> prims, std::span<const float> data,
                                         float x, float y, float w, float h) {
    const gfx::Rect region = gfx::Rect::xywh(x, y, w, h);
    gfx::Layer layer;
    layer.filter = render::svgFilter(prims, data, region);
    layer.bounds = region;
    p_.saveLayer(layer);
}
void PdfRenderer::drawBackdropFilter(std::span<const render::CssFilterParams> filters, float x, float y, float w, float h,
                                     const Radii& r, float opacity) {
    if (w <= 0 || h <= 0 || !(opacity > 0)) return;
    gfx::Layer layer;
    layer.backdrop = render::cssFilter(filters);
    if (!layer.backdrop) return;
    layer.alpha = std::min(opacity, 1.0f);
    layer.bounds = gfx::Rect::xywh(x, y, w, h);
    p_.drawBackdrop(layer, rounded(x, y, w, h, r));
}

void PdfRenderer::setClip(float x, float y, float w, float h) { p_.clipRect(gfx::Rect::xywh(x, y, w, h)); }
void PdfRenderer::setClipRRect(float x, float y, float w, float h, const Radii& r) { p_.clipRRect(rounded(x, y, w, h, r)); }
void PdfRenderer::resetClip() {
    restore();
    p_.save();
}
void PdfRenderer::setClipPolygon(std::span<const PointF> points) {
    if (!points.empty()) p_.clipPath(pathOf(points, true));
}
void PdfRenderer::clipSvgPath(std::string_view d, render::PathFillRule rule) {
    if (const auto p = svgPath(d, rule)) p_.clipPath(*p);
}

// ---- Gradients ----------------------------------------------------------------------

void PdfRenderer::fillLinearGradient(float x, float y, float w, float h, float startX, float startY, float endX, float endY,
                                     std::span<const ColorStop> stops, bool repeat) {
    if (stops.empty()) return;
    const Period p = periodOf(stops, repeat);
    const float dx = endX - startX, dy = endY - startY;
    p_.drawRect(gfx::Rect::xywh(x, y, w, h),
                shaded(gfx::Shader::linear({startX + p.first * dx, startY + p.first * dy},
                                           {startX + p.last * dx, startY + p.last * dy}, stopsOf(stops, p.first, p.last),
                                           p.tile)));
}

void PdfRenderer::fillRadialGradient(float x, float y, float w, float h, float cx, float cy, float rx, float ry,
                                     std::span<const ColorStop> stops, bool repeat) {
    if (stops.empty()) return;
    const Period p = periodOf(stops, repeat);
    // An ellipse is the circle of its width, squeezed about the centre.
    const bool ellipse = std::abs(rx - ry) > 0.001f && rx > 0 && ry > 0;
    const float r = ellipse ? rx : std::max({rx, ry, 0.001f});
    gfx::Matrix local;
    if (ellipse)
        local = gfx::Matrix::translate(cx, cy) * gfx::Matrix::scale(1, ry / rx) * gfx::Matrix::translate(-cx, -cy);
    const float inner = std::max(0.0f, p.first), outer = std::max(inner + 1e-5f, p.last);
    p_.drawRect(gfx::Rect::xywh(x, y, w, h),
                shaded(gfx::Shader::radial({cx, cy}, r * inner, {cx, cy}, std::max(0.001f, r * outer),
                                           stopsOf(stops, p.first, p.last), p.tile, local)));
}

void PdfRenderer::fillConicGradient(float x, float y, float w, float h, float cx, float cy, float angleDeg,
                                    std::span<const ColorStop> stops, bool repeat) {
    if (stops.empty()) return;
    const Period p = periodOf(stops, repeat);
    // CSS turns from the top, gfx from the right.
    const gfx::Matrix local = gfx::Matrix::translate(cx, cy) * gfx::Matrix::rotate((angleDeg - 90) * 0.017453292519943295f) *
                              gfx::Matrix::translate(-cx, -cy);
    p_.drawRect(gfx::Rect::xywh(x, y, w, h),
                shaded(gfx::Shader::sweep({cx, cy}, p.first, p.last, stopsOf(stops, p.first, p.last), p.tile, local)));
}

} // namespace bro::pdf::write
