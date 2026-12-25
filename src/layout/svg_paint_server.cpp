// SVG paint servers: solid colors, linear/radial gradients and patterns, and
// painting a path with any mix of them as fill and stroke.

#include "layout/svg_paint_internal.h"
#include "layout/svg_common.h"
#include "dom/element.h"
#include "gfx/paint.h"
#include "render/raster_renderer.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace bro::layout {

using namespace svgcommon;
using render::ColorStop;
using render::GradientPaint;

namespace {

// A gradient/objectBoundingBox coordinate: "50%" -> 0.5, "0.5"/"1" -> as-is.
float coordFrac(const std::string& v, float def) {
    if (v.empty()) return def;
    char* end = nullptr;
    float f = std::strtof(v.c_str(), &end);
    if (end == v.c_str()) return def;
    if (*end == '%') return f / 100.0f;
    return f;
}

// An attribute of a gradient or pattern, inherited through its href chain
// when the element itself does not set it.
const std::string& inheritedAttr(const dom::Element* el, const dom::Element* root, const char* name) {
    static const std::string kEmpty;
    const dom::Element* cur = el;
    for (int depth = 0; cur && depth < 8; ++depth) {
        const std::string& v = attrOf(cur, name);
        if (!v.empty()) return v;
        cur = hrefTarget(cur, root);
    }
    return kEmpty;
}

// The first element in the href chain that has element children: whose
// stops (or pattern content) apply.
const dom::Element* contentSource(const dom::Element* el, const dom::Element* root, const char* childTag) {
    const dom::Element* cur = el;
    for (int depth = 0; cur && depth < 8; ++depth) {
        for (const dom::Element* c : cur->children())
            if (!childTag || lower(c->tagName()) == childTag) return cur;
        cur = hrefTarget(cur, root);
    }
    return el;
}

void collectStops(const dom::Element* grad, std::vector<ColorStop>& out) {
    float lastOff = 0.0f;
    for (const dom::Element* c : grad->children()) {
        if (lower(c->tagName()) != "stop") continue;
        float off = std::clamp(coordFrac(attrOf(c, "offset"), 0.0f), 0.0f, 1.0f);
        if (off < lastOff) off = lastOff;   // offsets are non-decreasing
        lastOff = off;
        bromath::Color col{0, 0, 0, 1};
        // (currentColor is the stop's own, not that of what is painted)
        resolveColor(styleOr(c, "stop-color", "black"), currentColorOf(c), col);
        col.a *= std::clamp(styleFloat(c, "stop-opacity", 1.0f), 0.0f, 1.0f);
        out.push_back({off, col});
    }
}

bool buildGradient(const SvgPaintCtx& ctx, const dom::Element* grad, const gfx::Rect& bbox, SvgPaint& out) {
    const dom::Element* root = ctx.root;
    const std::string gtag = lower(grad->tagName());
    const bool radial = (gtag == "radialgradient");
    if (!radial && gtag != "lineargradient") return false;

    collectStops(contentSource(grad, root, "stop"), out.stops);
    if (out.stops.empty()) return false;
    // One stop paints its color everywhere.
    if (out.stops.size() == 1) {
        out.kind = SvgPaint::Kind::Solid;
        out.paint.kind = GradientPaint::Kind::Solid;
        out.paint.color = out.stops[0].color;
        out.stops.clear();
        return true;
    }

    auto attr = [&](const char* n) -> const std::string& { return inheritedAttr(grad, root, n); };
    const std::string& units = attr("gradientUnits");
    const bool obb = units.empty() || units == "objectBoundingBox";
    // A bounding box with no area has no objectBoundingBox space.
    if (obb && (bbox.width() <= 0 || bbox.height() <= 0)) return false;

    const std::string& spread = attr("spreadMethod");
    out.paint.spread = spread == "reflect" ? GradientPaint::Spread::Reflect
                     : spread == "repeat"  ? GradientPaint::Spread::Repeat
                                           : GradientPaint::Spread::Pad;

    // objectBoundingBox: the gradient is defined in the unit square and mapped
    // onto the box by the transform, so a radial one stretches with it.
    gfx::Matrix m;
    if (obb) m = gfx::Matrix{bbox.width(), 0, 0, bbox.height(), bbox.left, bbox.top};
    const std::string& gt = attr("gradientTransform");
    if (const std::string css = styleOr(grad, "transform", "none"); css != "none") m = m * parseTransformList(css);
    else if (!gt.empty()) m = m * parseTransformList(gt);

    // A coordinate: in objectBoundingBox units a fraction ("50%" = 0.5); in
    // userSpaceOnUse a percentage is of the viewport's width, height or
    // normalized diagonal.
    const float diag = std::sqrt((ctx.vpW * ctx.vpW + ctx.vpH * ctx.vpH) / 2.0f);
    auto len = [&](const char* n, const char* def) {
        std::string v = attr(n);
        if (v.empty()) v = def;
        const char axis = (n[0] == 'x' || n[0] == 'y') ? n[0] : n[std::strlen(n) - 1];
        return lengthOf(v, grad, obb ? 1.0f : axis == 'x' ? ctx.vpW : axis == 'y' ? ctx.vpH : diag, 0.0f);
    };

    if (!radial) {
        out.paint.kind = GradientPaint::Kind::Linear;
        out.paint.p0[0] = len("x1", "0%");
        out.paint.p0[1] = len("y1", "0%");
        out.paint.p1[0] = len("x2", "100%");
        out.paint.p1[1] = len("y2", "0%");
    } else {
        out.paint.kind = GradientPaint::Kind::Radial;
        const float cx = len("cx", "50%");
        const float cy = len("cy", "50%");
        out.paint.center[0] = cx;
        out.paint.center[1] = cy;
        out.paint.radius = len("r", "50%");
        if (!attr("fx").empty() || !attr("fy").empty()) {
            out.paint.hasFocal = true;
            out.paint.focal[0] = attr("fx").empty() ? cx : len("fx", "50%");
            out.paint.focal[1] = attr("fy").empty() ? cy : len("fy", "50%");
        }
        if (!(out.paint.radius > 0)) {   // the last stop's colour, everywhere
            out.kind = SvgPaint::Kind::Solid;
            out.paint.kind = GradientPaint::Kind::Solid;
            out.paint.color = out.stops.back().color;
            out.stops.clear();
            return true;
        }
        out.paint.focalRadius = std::max(0.0f, len("fr", "0%"));
    }
    out.paint.transform[0] = m.a; out.paint.transform[1] = m.b;
    out.paint.transform[2] = m.c;  out.paint.transform[3] = m.d;
    out.paint.transform[4] = m.e; out.paint.transform[5] = m.f;
    out.kind = SvgPaint::Kind::Gradient;
    return true;
}

std::string trim(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\n\r");
    if (a == std::string::npos) return {};
    return s.substr(a, s.find_last_not_of(" \t\n\r") - a + 1);
}

void applyMatrix(render::Renderer* r, const gfx::Matrix& m) {
    if (m.isIdentity()) return;
    r->concat(m.a, m.b, m.c, m.d, m.e, m.f);
}

std::string toD(const gfx::Path& p) { return gfx::toSvgPath(p); }

// A tile of `content`'s children, w by h in the space `ctx.ctm` is of, as a
// picture of two pixels to one of the <svg>'s. The same picture for the same
// pixels, by which a repaint knows that nothing changed.
gfx::ImageRef tilePicture(SvgPaintCtx& ctx, const dom::Element* content, const gfx::Matrix& contentM, float w, float h) {
    const gfx::Matrix& m = ctx.ctm;
    const auto side = [](float length, float scale) {
        return static_cast<int>(std::clamp(std::ceil(length * scale * 2.0f - 0.01f), 1.0f, 1024.0f));
    };
    const int pw = side(w, std::hypot(m.a, m.b)), ph = side(h, std::hypot(m.c, m.d));
    render::RasterRenderer raster;
    raster.setFontFaces(ctx.r->fontFaces());
    raster.beginFrame(pw, ph);
    raster.clear(bromath::Color{0, 0, 0, 0});
    raster.scale(static_cast<float>(pw) / w, static_cast<float>(ph) / h);
    applyMatrix(&raster, contentM);
    SvgPaintCtx tile = ctx;
    tile.r = &raster;
    tile.ctm = ctx.ctm * contentM;
    for (const dom::Element* c : content->children()) svgPaintNode(tile, c);
    ctx.visited = tile.visited;
    raster.endFrame();
    const std::vector<uint8_t> pixels = raster.capturePixels();
    if (pixels.size() != size_t(pw) * size_t(ph) * 4) return nullptr;

    constexpr size_t kKept = 32;
    thread_local std::vector<gfx::ImageRef> kept;
    for (const gfx::ImageRef& k : kept)
        if (k->width() == pw && k->height() == ph && std::memcmp(k->pixels(), pixels.data(), pixels.size()) == 0) return k;
    if (kept.size() >= kKept) kept.erase(kept.begin());
    kept.push_back(gfx::Image::copy(pixels.data(), pw, ph, size_t(pw) * 4, true));
    return kept.back();
}

} // namespace

SvgPaint resolveSvgPaint(const SvgPaintCtx& ctx, const std::string& value, float opacity,
                         const gfx::Rect& bbox, const bromath::Color& cur) {
    SvgPaint res;
    const std::string v = trim(value);
    const float op = std::clamp(opacity, 0.0f, 1.0f);
    if (v.empty() || v == "none") return res;

    if (v.rfind("context-fill", 0) == 0 || v.rfind("context-stroke", 0) == 0) {
        if (!ctx.contextEl) return res;
        const bool fills = v.rfind("context-fill", 0) == 0;
        SvgPaintCtx own = ctx;   // (a context's own value names no further one)
        own.contextEl = nullptr;
        const std::string named = styleOr(ctx.contextEl, fills ? "fill" : "stroke", fills ? "black" : "none");
        const gfx::Rect box = named.find("url(") != std::string::npos ? svgObjectBounds(own, ctx.contextEl) : gfx::Rect{};
        res = resolveSvgPaint(own, named,
                              op * styleFloat(ctx.contextEl, fills ? "fill-opacity" : "stroke-opacity", 1.0f), box,
                              currentColorOf(ctx.contextEl));
        if (res.kind == SvgPaint::Kind::Gradient) {   // which stays in the context's space
            float (&t)[6] = res.paint.transform;
            const gfx::Matrix m = ctx.ctm.inverse() * ctx.contextCtm * gfx::Matrix{t[0], t[1], t[2], t[3], t[4], t[5]};
            t[0] = m.a; t[1] = m.b; t[2] = m.c; t[3] = m.d; t[4] = m.e; t[5] = m.f;
        }
        return res;
    }

    auto solid = [&](const std::string& s) {
        bromath::Color c{0, 0, 0, 1};
        if (!resolveColor(s, cur, c)) return false;
        c.a *= op;
        res.kind = SvgPaint::Kind::Solid;
        res.paint.kind = GradientPaint::Kind::Solid;
        res.paint.color = c;
        return true;
    };

    std::string rest;
    const std::string ref = urlRef(v, &rest);
    if (!ref.empty() || v.rfind("url(", 0) == 0) {
        const dom::Element* server = ref.empty() ? nullptr : findById(ctx.root, ref);
        if (server) {
            const std::string tag = lower(server->tagName());
            if (tag == "pattern") {
                res.kind = SvgPaint::Kind::Pattern;
                res.pattern = server;
                res.opacity = op;
                return res;
            }
            SvgPaint g;
            if (buildGradient(ctx, server, bbox, g)) {
                if (g.kind == SvgPaint::Kind::Solid) g.paint.color.a *= op;
                for (auto& s : g.stops) s.color.a *= op;
                return g;
            }
            return res;   // a server that paints nothing (no stops, empty box)
        }
        // An unresolvable reference falls back to the color after it, or none.
        const std::string fb = trim(rest);
        if (!fb.empty()) solid(fb);
        return res;
    }
    solid(v);
    return res;
}

void paintPatternArea(SvgPaintCtx& ctx, const dom::Element* pattern, const gfx::Path& area,
                      const gfx::Rect& bbox, float opacity) {
    if (!pattern || area.empty() || opacity <= 0.0f || ctx.depth >= SvgPaintCtx::kMaxDepth) return;
    const dom::Element* root = ctx.root;
    auto attr = [&](const char* n) -> const std::string& { return inheritedAttr(pattern, root, n); };
    const std::string& units = attr("patternUnits");
    const bool obb = units.empty() || units == "objectBoundingBox";
    auto num = [&](const char* n, float viewport) {
        return lengthOf(attr(n), pattern, obb ? 1.0f : viewport, 0.0f);
    };
    float px = num("x", ctx.vpW), py = num("y", ctx.vpH), pw = num("width", ctx.vpW), ph = num("height", ctx.vpH);
    if (obb) {
        px = bbox.left + px * bbox.width();
        py = bbox.top + py * bbox.height();
        pw *= bbox.width();
        ph *= bbox.height();
    }
    if (!(pw > 0) || !(ph > 0)) return;

    const dom::Element* content = contentSource(pattern, root, nullptr);
    const std::string& vb = attr("viewBox");
    gfx::Matrix contentM;
    if (!vb.empty()) {
        contentM = viewportMatrix(pw, ph, vb, attr("preserveAspectRatio"));
    } else if (attr("patternContentUnits") == "objectBoundingBox") {
        contentM = gfx::Matrix{bbox.width(), 0, 0, bbox.height(), 0, 0};
    }
    const std::string& ptStr = attr("patternTransform");
    const std::string css = styleOr(pattern, "transform", "none");
    const gfx::Matrix pt = parseTransformList(css != "none" ? css : ptStr);

    // The tiles that can reach the area: its bounds in pattern space.
    bool invertible = false;
    const gfx::Matrix inv = pt.inverse(&invertible);
    if (!invertible) return;
    const gfx::Rect cover = inv.map(area.controlBounds());
    if (!std::isfinite(px) || !std::isfinite(py) || !std::isfinite(pw) || !std::isfinite(ph) ||
        pw <= 0.0f || ph <= 0.0f || !cover.finite())
        return;
    const double dI0 = std::floor((cover.left - px) / pw);
    const double dI1 = std::ceil((cover.right - px) / pw);
    const double dJ0 = std::floor((cover.top - py) / ph);
    const double dJ1 = std::ceil((cover.bottom - py) / ph);
    if (!std::isfinite(dI0) || !std::isfinite(dI1) || !std::isfinite(dJ0) || !std::isfinite(dJ1)) return;
    constexpr double kMaxIndexSpan = 1e6;
    const double clampedI1 = std::min(dI1, dI0 + kMaxIndexSpan);
    const double clampedJ1 = std::min(dJ1, dJ0 + kMaxIndexSpan);
    if (dI0 < -1e15 || dI0 > 1e15 || dJ0 < -1e15 || dJ0 > 1e15) return;
    const int64_t i0 = static_cast<int64_t>(dI0);
    const int64_t i1 = static_cast<int64_t>(clampedI1);
    const int64_t j0 = static_cast<int64_t>(dJ0);
    const int64_t j1 = static_cast<int64_t>(clampedJ1);
    constexpr long kMaxTiles = 4096;
    if (i1 <= i0 || j1 <= j0) return;

    render::Renderer* r = ctx.r;
    r->save();
    r->clipSvgPath(toD(area), area.rule == gfx::FillRule::EvenOdd ? render::PathFillRule::EvenOdd
                                                                  : render::PathFillRule::NonZero);
    const float safeOp = std::isfinite(opacity) ? std::clamp(opacity, 0.0f, 1.0f) : 1.0f;
    const bool layer = safeOp < 0.999f;
    if (layer) r->saveLayerAlpha(static_cast<uint8_t>(std::lround(safeOp * 255.0f)));
    applyMatrix(r, pt);
    const std::string overflow = styleOr(pattern, "overflow", "hidden");
    const bool clipTile = overflow != "visible" && overflow != "auto";
    const gfx::Matrix outer = ctx.ctm;
    ++ctx.depth;
    // Many tiles are drawn once, as a picture that repeats.
    constexpr double kPictured = 256;
    gfx::ImageRef tile;
    if (clipTile && (dI1 - dI0) * (dJ1 - dJ0) > kPictured) {
        ctx.ctm = outer * pt * gfx::Matrix::translate(px, py);
        tile = tilePicture(ctx, content, contentM, pw, ph);
    }
    if (tile) {
        r->translate(px, py);
        r->drawPicturePattern(tile, pw, ph, cover.left - px, cover.top - py, cover.width(), cover.height());
    } else {
        long drawn = 0;
        for (int64_t j = j0; j < j1 && drawn < kMaxTiles && ctx.visited < SvgPaintCtx::kMaxVisits; ++j) {
            for (int64_t i = i0; i < i1 && drawn < kMaxTiles && ctx.visited < SvgPaintCtx::kMaxVisits; ++i, ++drawn) {
                const float x = px + static_cast<float>(i) * pw, y = py + static_cast<float>(j) * ph;
                r->save();
                r->translate(x, y);
                if (clipTile) r->setClip(0, 0, pw, ph);
                applyMatrix(r, contentM);
                ctx.ctm = outer * pt * gfx::Matrix::translate(x, y) * contentM;
                for (const dom::Element* c : content->children()) svgPaintNode(ctx, c);
                r->restore();
            }
        }
    }
    ctx.ctm = outer;
    --ctx.depth;
    if (layer) r->restore();
    r->restore();
}

void paintSvgGeometry(SvgPaintCtx& ctx, const gfx::Path& path, render::PathFillRule rule,
                      const SvgPaint& fill, const SvgPaint& stroke,
                      const render::StrokeStyle& ss, const std::vector<float>& dash,
                      const gfx::Rect& bbox, const std::string* d) {
    if (!d && path.empty()) return;
    auto direct = [](const SvgPaint& p) {
        return p.kind == SvgPaint::Kind::Solid || p.kind == SvgPaint::Kind::Gradient;
    };
    const bool hasStroke = stroke.kind != SvgPaint::Kind::None && ss.width > 0;

    if (fill.kind == SvgPaint::Kind::Pattern) {
        gfx::Path area = path;
        area.rule = rule == render::PathFillRule::EvenOdd ? gfx::FillRule::EvenOdd : gfx::FillRule::NonZero;
        paintPatternArea(ctx, fill.pattern, area, bbox, fill.opacity);
    }
    const bool fillD = direct(fill);
    const bool strokeD = hasStroke && direct(stroke);
    if (fillD || strokeD) {
        GradientPaint none;
        none.kind = GradientPaint::Kind::None;
        static const std::vector<ColorStop> kNoStops;
        ctx.r->drawSvgPath(d ? *d : toD(path), rule,
                           fillD ? fill.paint : none, fillD ? fill.stops : kNoStops,
                           strokeD ? stroke.paint : none, strokeD ? stroke.stops : kNoStops,
                           ss, dash);
    }
    if (hasStroke && stroke.kind == SvgPaint::Kind::Pattern) {
        // The stroke's outline as an area.
        const gfx::Path outline = gfx::strokeOutline(path, gfxStroke(ss, dash));
        paintPatternArea(ctx, stroke.pattern, outline, bbox, stroke.opacity);
    }
}

gfx::Stroke gfxStroke(const render::StrokeStyle& ss, const std::vector<float>& dash) {
    gfx::Stroke s;
    s.width = ss.width;
    s.miterLimit = ss.miterLimit;
    s.cap = ss.cap == render::StrokeStyle::Cap::Round    ? gfx::Stroke::Cap::Round
            : ss.cap == render::StrokeStyle::Cap::Square ? gfx::Stroke::Cap::Square
                                                         : gfx::Stroke::Cap::Butt;
    s.join = ss.join == render::StrokeStyle::Join::Round   ? gfx::Stroke::Join::Round
             : ss.join == render::StrokeStyle::Join::Bevel ? gfx::Stroke::Join::Bevel
                                                           : gfx::Stroke::Join::Miter;
    if (dash.size() >= 2) {
        s.dash = dash;
        s.dashOffset = ss.dashOffset;
    }
    return s;
}

} // namespace bro::layout
