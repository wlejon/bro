#include "render/skia_paint_helpers.h"

#include <include/core/SkMatrix.h>
#include <include/core/SkPaint.h>
#include <include/core/SkPath.h>
#include <include/core/SkRect.h>
#include <include/effects/SkDashPathEffect.h>
#include <include/effects/SkGradient.h>
#include <include/utils/SkParsePath.h>

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

namespace bro::render {

namespace {

// CSS spec: gradient color interpolation is in premultiplied sRGB by default.
// Without premul, fading from an opaque color to `transparent` (rgba(0,0,0,0))
// interpolates RGB channels toward 0 through dark gray instead of preserving hue.
const SkGradient::Interpolation kCSSGradInterp = {
    SkGradient::Interpolation::InPremul::kYes,
    SkGradient::Interpolation::ColorSpace::kDestination,
    SkGradient::Interpolation::HueMethod::kShorter,
};

SkGradient::Colors buildGradColors(std::span<const ColorStop> stops, SkTileMode tm = SkTileMode::kClamp) {
    thread_local std::vector<SkColor4f> colors;
    thread_local std::vector<float> pos;
    colors.resize(stops.size());
    pos.resize(stops.size());
    for (size_t i = 0; i < stops.size(); i++) {
        const auto& c = stops[i].color;
        colors[i] = SkColor4f{bromath::clinearToSrgb(c.r),
                              bromath::clinearToSrgb(c.g),
                              bromath::clinearToSrgb(c.b),
                              c.a};
        pos[i] = stops[i].offset;
    }
    return SkGradient::Colors(SkSpan(colors), SkSpan(pos), tm);
}

SkTileMode toTileMode(GradientPaint::Spread s) {
    switch (s) {
        case GradientPaint::Spread::Reflect: return SkTileMode::kMirror;
        case GradientPaint::Spread::Repeat:  return SkTileMode::kRepeat;
        default:                             return SkTileMode::kClamp;
    }
}

sk_sp<SkShader> makeSvgShader(const GradientPaint& gp, std::span<const ColorStop> stops) {
    if (stops.empty()) return nullptr;
    SkMatrix lm = SkMatrix::MakeAll(gp.transform[0], gp.transform[2], gp.transform[4],
                                    gp.transform[1], gp.transform[3], gp.transform[5],
                                    0, 0, 1);
    SkTileMode tm = toTileMode(gp.spread);
    if (gp.kind == GradientPaint::Kind::Linear) {
        SkPoint pts[2] = {{gp.p0[0], gp.p0[1]}, {gp.p1[0], gp.p1[1]}};
        return SkShaders::LinearGradient(pts, SkGradient(buildGradColors(stops, tm), kCSSGradInterp), &lm);
    }
    if (gp.kind == GradientPaint::Kind::Radial) {
        float r = gp.radius > 0.0001f ? gp.radius : 0.0001f;
        SkPoint center{gp.center[0], gp.center[1]};
        if (gp.hasFocal) {
            SkPoint focal{gp.focal[0], gp.focal[1]};
            return SkShaders::TwoPointConicalGradient(focal, 0.0f, center, r,
                                                      SkGradient(buildGradColors(stops, tm), kCSSGradInterp), &lm);
        }
        return SkShaders::RadialGradient(center, r, SkGradient(buildGradColors(stops, tm), kCSSGradInterp), &lm);
    }
    return nullptr;
}

template <typename Draw>
void paintSvgPasses(const GradientPaint& fill, std::span<const ColorStop> fillStops,
                    const GradientPaint& stroke, std::span<const ColorStop> strokeStops,
                    const StrokeStyle& ss, std::span<const float> dash, Draw&& draw) {
    if (fill.kind != GradientPaint::Kind::None) {
        SkPaint paint;
        paint.setStyle(SkPaint::kFill_Style);
        paint.setAntiAlias(true);
        if (fill.kind == GradientPaint::Kind::Solid) {
            if (fill.color.a > 0) {
                paint.setColor(colorToSkColor(fill.color));
                draw(paint);
            }
        } else if (auto sh = makeSvgShader(fill, fillStops)) {
            paint.setShader(sh);
            draw(paint);
        }
    }
    if (stroke.kind != GradientPaint::Kind::None && ss.width > 0) {
        SkPaint paint;
        paint.setStyle(SkPaint::kStroke_Style);
        paint.setAntiAlias(true);
        paint.setStrokeWidth(ss.width);
        paint.setStrokeCap(ss.cap == StrokeStyle::Cap::Round  ? SkPaint::kRound_Cap
                         : ss.cap == StrokeStyle::Cap::Square ? SkPaint::kSquare_Cap
                                                              : SkPaint::kButt_Cap);
        paint.setStrokeJoin(ss.join == StrokeStyle::Join::Round ? SkPaint::kRound_Join
                          : ss.join == StrokeStyle::Join::Bevel ? SkPaint::kBevel_Join
                                                                : SkPaint::kMiter_Join);
        paint.setStrokeMiter(ss.miterLimit);
        if (dash.size() >= 2) {
            paint.setPathEffect(SkDashPathEffect::Make(SkSpan(dash.data(), dash.size()), ss.dashOffset));
        }
        if (stroke.kind == GradientPaint::Kind::Solid) {
            if (stroke.color.a > 0) {
                paint.setColor(colorToSkColor(stroke.color));
                draw(paint);
            }
        } else if (auto sh = makeSvgShader(stroke, strokeStops)) {
            paint.setShader(sh);
            draw(paint);
        }
    }
}

} // namespace

SkColor colorToSkColor(bromath::Color c) {
    const bromath::Color8 p = bromath::ctoColor8(c);
    return SkColorSetARGB(p.a, p.r, p.g, p.b);
}

void paintLinearGradient(SkCanvas* canvas, float x, float y, float w, float h,
                         float startX, float startY, float endX, float endY,
                         std::span<const ColorStop> stops, bool repeat) {
    if (!canvas || stops.empty()) return;
    SkPoint pts[2] = {{startX, startY}, {endX, endY}};
    SkTileMode tm = SkTileMode::kClamp;
    std::vector<ColorStop> remapped;
    std::span<const ColorStop> useStops = stops;
    if (repeat && stops.size() >= 2) {
        const float first = stops.front().offset;
        const float last = stops.back().offset;
        const float period = last - first;
        if (period > 1e-5f) {
            const float dx = endX - startX;
            const float dy = endY - startY;
            pts[0] = {startX + first * dx, startY + first * dy};
            pts[1] = {startX + last * dx, startY + last * dy};
            remapped.reserve(stops.size());
            for (const auto& s : stops) {
                remapped.push_back({std::clamp((s.offset - first) / period, 0.0f, 1.0f), s.color});
            }
            useStops = remapped;
            tm = SkTileMode::kRepeat;
        }
    }
    auto shader = SkShaders::LinearGradient(pts, SkGradient(buildGradColors(useStops, tm), kCSSGradInterp));
    SkPaint paint;
    paint.setShader(shader);
    paint.setStyle(SkPaint::kFill_Style);
    canvas->save();
    canvas->clipRect(SkRect::MakeXYWH(x, y, w, h));
    canvas->drawRect(SkRect::MakeXYWH(x, y, w, h), paint);
    canvas->restore();
}

void paintRadialGradient(SkCanvas* canvas, float x, float y, float w, float h,
                         float cx, float cy, float rx, float ry,
                         std::span<const ColorStop> stops, bool repeat) {
    if (!canvas || stops.empty()) return;
    SkTileMode tm = SkTileMode::kClamp;
    std::vector<ColorStop> remapped;
    std::span<const ColorStop> useStops = stops;
    float firstFrac = 0.0f;
    float lastFrac = 1.0f;
    bool useConical = false;
    if (repeat && stops.size() >= 2) {
        const float first = stops.front().offset;
        const float last = stops.back().offset;
        const float period = last - first;
        if (period > 1e-5f) {
            remapped.reserve(stops.size());
            for (const auto& s : stops) {
                remapped.push_back({std::clamp((s.offset - first) / period, 0.0f, 1.0f), s.color});
            }
            useStops = remapped;
            tm = SkTileMode::kRepeat;
            firstFrac = std::max(0.0f, first);
            lastFrac = std::max(firstFrac + 1e-5f, last);
            useConical = firstFrac > 1e-5f;
        }
    }
    auto makeShader = [&](float radius) {
        float rEnd = std::max(0.001f, radius * lastFrac);
        if (useConical) {
            float rStart = std::max(0.0f, radius * firstFrac);
            return SkShaders::TwoPointConicalGradient(
                {cx, cy}, rStart, {cx, cy}, rEnd,
                SkGradient(buildGradColors(useStops, tm), kCSSGradInterp));
        }
        return SkShaders::RadialGradient({cx, cy}, rEnd,
                                         SkGradient(buildGradColors(useStops, tm), kCSSGradInterp));
    };
    float r = std::max(rx, ry);
    if (r < 0.001f) r = 0.001f;
    SkPaint paint;
    paint.setStyle(SkPaint::kFill_Style);
    canvas->save();
    canvas->clipRect(SkRect::MakeXYWH(x, y, w, h));
    if (std::abs(rx - ry) > 0.001f && rx > 0 && ry > 0) {
        // Ellipse gradient: scale vertically around the center so a circle of
        // radius rx draws as an ellipse of vertical radius ry, expanding the
        // draw rect by the inverse scale so corners remain covered.
        canvas->translate(cx, cy);
        canvas->scale(1.0f, ry / rx);
        canvas->translate(-cx, -cy);
        paint.setShader(makeShader(rx));
        const float invS = rx / ry;
        const float pyTop = cy + (y - cy) * invS;
        const float pyBottom = cy + ((y + h) - cy) * invS;
        canvas->drawRect(SkRect::MakeLTRB(x, pyTop, x + w, pyBottom), paint);
    } else {
        paint.setShader(makeShader(r));
        canvas->drawRect(SkRect::MakeXYWH(x, y, w, h), paint);
    }
    canvas->restore();
}

void paintConicGradient(SkCanvas* canvas, float x, float y, float w, float h,
                        float cx, float cy, float angleDeg,
                        std::span<const ColorStop> stops, bool repeat) {
    if (!canvas || stops.empty()) return;
    // Full [0, 360] sweep rotated by -90 deg (12 o'clock) + CSS "from" angle
    // so the [270, 360) arc isn't clamped to the last stop.
    float startDeg = 0.0f;
    float endDeg = 360.0f;
    SkTileMode tm = SkTileMode::kClamp;
    std::vector<ColorStop> remapped;
    std::span<const ColorStop> useStops = stops;
    if (repeat && stops.size() >= 2) {
        const float first = stops.front().offset;
        const float last = stops.back().offset;
        const float period = last - first;
        if (period > 1e-5f) {
            startDeg = first * 360.0f;
            endDeg = last * 360.0f;
            remapped.reserve(stops.size());
            for (const auto& s : stops) {
                remapped.push_back({std::clamp((s.offset - first) / period, 0.0f, 1.0f), s.color});
            }
            useStops = remapped;
            tm = SkTileMode::kRepeat;
        }
    }
    SkMatrix lm = SkMatrix::RotateDeg(angleDeg - 90.0f, {cx, cy});
    auto shader = SkShaders::SweepGradient({cx, cy}, startDeg, endDeg,
                                           SkGradient(buildGradColors(useStops, tm), kCSSGradInterp), &lm);
    SkPaint paint;
    paint.setShader(shader);
    paint.setStyle(SkPaint::kFill_Style);
    canvas->save();
    canvas->clipRect(SkRect::MakeXYWH(x, y, w, h));
    canvas->drawRect(SkRect::MakeXYWH(x, y, w, h), paint);
    canvas->restore();
}

void paintSvgPath(SkCanvas* canvas, std::string_view d, PathFillRule rule,
                  const GradientPaint& fill, std::span<const ColorStop> fillStops,
                  const GradientPaint& stroke, std::span<const ColorStop> strokeStops,
                  const StrokeStyle& ss, std::span<const float> dash) {
    if (!canvas || d.empty()) return;
    auto pathOpt = SkParsePath::FromSVGString(std::string(d).c_str());
    if (!pathOpt) return;
    SkPath path = *pathOpt;
    path.setFillType(rule == PathFillRule::EvenOdd ? SkPathFillType::kEvenOdd : SkPathFillType::kWinding);
    paintSvgPasses(fill, fillStops, stroke, strokeStops, ss, dash,
                   [&](const SkPaint& p) { canvas->drawPath(path, p); });
}

void paintSvgTextBlob(SkCanvas* canvas, const SkTextBlob* blob, float x, float y,
                      const GradientPaint& fill, std::span<const ColorStop> fillStops,
                      const GradientPaint& stroke, std::span<const ColorStop> strokeStops,
                      const StrokeStyle& ss, std::span<const float> dash) {
    if (!canvas || !blob) return;
    paintSvgPasses(fill, fillStops, stroke, strokeStops, ss, dash,
                   [&](const SkPaint& p) { canvas->drawTextBlob(blob, x, y, p); });
}

void applySvgPathClip(SkCanvas* canvas, std::string_view d, PathFillRule rule) {
    if (!canvas || d.empty()) return;
    auto pathOpt = SkParsePath::FromSVGString(std::string(d).c_str());
    if (!pathOpt) return;
    SkPath path = *pathOpt;
    path.setFillType(rule == PathFillRule::EvenOdd ? SkPathFillType::kEvenOdd : SkPathFillType::kWinding);
    canvas->clipPath(path, SkClipOp::kIntersect, /*doAntiAlias=*/true);
}

} // namespace bro::render
