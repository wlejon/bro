#include "render/paint_helpers.h"

#include <algorithm>
#include <cmath>
#include <optional>
#include <vector>

namespace bro::render {

namespace {

// Stops at the offsets their colours lie at, from 0 to 1 between `first` and
// `last`. gfx mixes them with their alpha multiplied in, as CSS asks: going to
// `transparent` a colour fades, and does not darken on the way.
std::vector<gfx::GradientStop> stopsOf(std::span<const ColorStop> stops, float first = 0.0f, float last = 1.0f) {
    std::vector<gfx::GradientStop> out;
    out.reserve(stops.size());
    for (const ColorStop& s : stops) out.push_back({(s.offset - first) / (last - first), toGfxStopColor(s.color)});
    return out;
}

// A repeating gradient repeats from its first stop to its last.
struct Period {
    float first = 0.0f, last = 1.0f;
    gfx::Tile tile = gfx::Tile::Clamp;
};
Period periodOf(std::span<const ColorStop> stops, bool repeat) {
    if (!repeat || stops.size() < 2) return {};
    const float first = stops.front().offset, last = stops.back().offset;
    if (last - first <= 1e-5f) return {};
    return {first, last, gfx::Tile::Repeat};
}

// The box, its edges on whole pixels.
void fillBox(gfx::Canvas& canvas, float x, float y, float w, float h, gfx::ShaderRef shader) {
    gfx::Paint paint;
    paint.shader = std::move(shader);
    paint.smooth = false;
    canvas.drawRect(gfx::Rect::xywh(x, y, w, h), paint);
}

gfx::ShaderRef svgShader(const GradientPaint& gp, std::span<const ColorStop> stops) {
    if (stops.empty()) return nullptr;
    const float* t = gp.transform;
    const gfx::Matrix local{t[0], t[1], t[2], t[3], t[4], t[5]};
    const gfx::Tile tile = gp.spread == GradientPaint::Spread::Reflect  ? gfx::Tile::Mirror
                           : gp.spread == GradientPaint::Spread::Repeat ? gfx::Tile::Repeat
                                                                        : gfx::Tile::Clamp;
    if (gp.kind == GradientPaint::Kind::Linear) {
        return gfx::Shader::linear({gp.p0[0], gp.p0[1]}, {gp.p1[0], gp.p1[1]}, stopsOf(stops), tile, local);
    }
    if (gp.kind == GradientPaint::Kind::Radial) {
        const gfx::Point center{gp.center[0], gp.center[1]};
        const gfx::Point focal = gp.hasFocal ? gfx::Point{gp.focal[0], gp.focal[1]} : center;
        return gfx::Shader::radial(focal, std::max(gp.focalRadius, 0.0f), center, std::max(gp.radius, 0.0001f), stopsOf(stops), tile, local);
    }
    return nullptr;
}

template <typename Draw>
void paintSvgPasses(const GradientPaint& fill, std::span<const ColorStop> fillStops,
                    const GradientPaint& stroke, std::span<const ColorStop> strokeStops,
                    const StrokeStyle& ss, std::span<const float> dash, Draw&& draw) {
    auto pass = [&](const GradientPaint& gp, std::span<const ColorStop> stops, gfx::Paint paint) {
        if (gp.kind == GradientPaint::Kind::Solid) {
            if (gp.color.a <= 0) return;
            paint.color = toGfxColor(gp.color);
        } else {
            paint.shader = svgShader(gp, stops);
            if (!paint.shader) return;
        }
        draw(paint);
    };
    if (fill.kind != GradientPaint::Kind::None) pass(fill, fillStops, {});
    if (stroke.kind != GradientPaint::Kind::None && ss.width > 0) {
        gfx::Paint paint;
        gfx::Stroke& s = paint.stroke.emplace();
        s.width = ss.width;
        s.miterLimit = ss.miterLimit;
        s.cap = ss.cap == StrokeStyle::Cap::Round    ? gfx::Stroke::Cap::Round
                : ss.cap == StrokeStyle::Cap::Square ? gfx::Stroke::Cap::Square
                                                     : gfx::Stroke::Cap::Butt;
        s.join = ss.join == StrokeStyle::Join::Round   ? gfx::Stroke::Join::Round
                 : ss.join == StrokeStyle::Join::Bevel ? gfx::Stroke::Join::Bevel
                                                       : gfx::Stroke::Join::Miter;
        if (dash.size() >= 2) {
            s.dash.assign(dash.begin(), dash.end());
            s.dashOffset = ss.dashOffset;
        }
        pass(stroke, strokeStops, std::move(paint));
    }
}

std::optional<gfx::Path> svgPath(std::string_view d, PathFillRule rule) {
    if (d.empty()) return std::nullopt;
    std::optional<gfx::Path> path = gfx::parseSvgPath(d);
    if (path) path->rule = rule == PathFillRule::EvenOdd ? gfx::FillRule::EvenOdd : gfx::FillRule::NonZero;
    return path;
}

} // namespace

gfx::Color toGfxColor(bromath::Color c) {
    const bromath::Color8 p = bromath::ctoColor8(c);
    return gfx::Color::rgba8(p.r, p.g, p.b, p.a);
}

gfx::Color toGfxStopColor(bromath::Color c) {
    return {bromath::clinearToSrgb(c.r), bromath::clinearToSrgb(c.g), bromath::clinearToSrgb(c.b), c.a};
}

void paintLinearGradient(gfx::Canvas& canvas, float x, float y, float w, float h,
                         float startX, float startY, float endX, float endY,
                         std::span<const ColorStop> stops, bool repeat) {
    if (stops.empty()) return;
    const Period p = periodOf(stops, repeat);
    const float dx = endX - startX, dy = endY - startY;
    fillBox(canvas, x, y, w, h,
            gfx::Shader::linear({startX + p.first * dx, startY + p.first * dy},
                                {startX + p.last * dx, startY + p.last * dy}, stopsOf(stops, p.first, p.last), p.tile));
}

void paintRadialGradient(gfx::Canvas& canvas, float x, float y, float w, float h,
                         float cx, float cy, float rx, float ry,
                         std::span<const ColorStop> stops, bool repeat) {
    if (stops.empty()) return;
    const Period p = periodOf(stops, repeat);
    // An ellipse is the circle of its width, squeezed about the centre.
    const bool ellipse = std::abs(rx - ry) > 0.001f && rx > 0 && ry > 0;
    const float r = ellipse ? rx : std::max({rx, ry, 0.001f});
    gfx::Matrix local;
    if (ellipse)
        local = gfx::Matrix::translate(cx, cy) * gfx::Matrix::scale(1.0f, ry / rx) * gfx::Matrix::translate(-cx, -cy);
    const float inner = std::max(0.0f, p.first), outer = std::max(inner + 1e-5f, p.last);
    fillBox(canvas, x, y, w, h,
            gfx::Shader::radial({cx, cy}, r * inner, {cx, cy}, std::max(0.001f, r * outer),
                                stopsOf(stops, p.first, p.last), p.tile, local));
}

void paintConicGradient(gfx::Canvas& canvas, float x, float y, float w, float h,
                        float cx, float cy, float angleDeg,
                        std::span<const ColorStop> stops, bool repeat) {
    if (stops.empty()) return;
    const Period p = periodOf(stops, repeat);
    // CSS turns from the top, gfx from the right.
    const gfx::Matrix local = gfx::Matrix::translate(cx, cy) *
                              gfx::Matrix::rotate((angleDeg - 90.0f) * 0.017453292519943295f) *
                              gfx::Matrix::translate(-cx, -cy);
    fillBox(canvas, x, y, w, h,
            gfx::Shader::sweep({cx, cy}, p.first, p.last, stopsOf(stops, p.first, p.last), p.tile, local));
}

void paintSvgPath(gfx::Canvas& canvas, std::string_view d, PathFillRule rule,
                  const GradientPaint& fill, std::span<const ColorStop> fillStops,
                  const GradientPaint& stroke, std::span<const ColorStop> strokeStops,
                  const StrokeStyle& ss, std::span<const float> dash) {
    const std::optional<gfx::Path> path = svgPath(d, rule);
    if (!path) return;
    paintSvgPasses(fill, fillStops, stroke, strokeStops, ss, dash,
                   [&](const gfx::Paint& p) { canvas.drawPath(*path, p); });
}

void paintSvgTextBlob(gfx::Canvas& canvas, const TextBlob& blob, float x, float y,
                      const GradientPaint& fill, std::span<const ColorStop> fillStops,
                      const GradientPaint& stroke, std::span<const ColorStop> strokeStops,
                      const StrokeStyle& ss, std::span<const float> dash) {
    paintSvgPasses(fill, fillStops, stroke, strokeStops, ss, dash,
                   [&](const gfx::Paint& p) { drawTextBlob(canvas, blob, x, y, p); });
}

void applySvgPathClip(gfx::Canvas& canvas, std::string_view d, PathFillRule rule) {
    if (const std::optional<gfx::Path> path = svgPath(d, rule)) canvas.clipPath(*path);
}

} // namespace bro::render
