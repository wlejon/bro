// The SVG paint traversal: walks an <svg> subtree and emits Renderer
// primitives. Paint servers live in svg_paint_server.cpp, filters in
// svg_filter.cpp, text layout in svg_text.cpp.

#include "layout/svg_paint.h"
#include "layout/svg_paint_internal.h"
#include "layout/svg_common.h"
#include "layout/svg_image.h"
#include "layout/svg_text.h"
#include "layout/css_shadow.h"
#include "layout/css_shape.h"
#include "layout/draw_traversal_internal.h"   // parseCSSFilter
#include "layout/layout_node_adapter.h"
#include "layout/shaped_text_metrics.h"
#include "dom/document.h"
#include "dom/element.h"
#include "render/image_store.h"
#include "render/renderer.h"
#include "render/shaped_run.h"


#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <string>
#include <vector>

namespace bro::layout {

using namespace svgcommon;
using render::PathFillRule;
using render::StrokeStyle;

namespace {

void applyMatrix(render::Renderer* r, const gfx::Matrix& m) {
    if (m.isIdentity()) return;
    r->concat(m.a, m.b, m.c,
              m.d, m.e, m.f);
}

uint8_t toByte(float a) {
    if (!std::isfinite(a)) a = 0.0f;
    return static_cast<uint8_t>(std::lround(std::clamp(a, 0.0f, 1.0f) * 255.0f));
}

std::string toD(const gfx::Path& p) { return gfx::toSvgPath(p); }

StrokeStyle::Cap parseCap(const std::string& s) {
    if (s == "round") return StrokeStyle::Cap::Round;
    if (s == "square") return StrokeStyle::Cap::Square;
    return StrokeStyle::Cap::Butt;
}

StrokeStyle::Join parseJoin(const std::string& s) {
    if (s == "round") return StrokeStyle::Join::Round;
    if (s == "bevel") return StrokeStyle::Join::Bevel;
    return StrokeStyle::Join::Miter;
}

// stroke-dasharray -> even-length interval list (empty for "none"/invalid).
std::vector<float> dashOf(const SvgPaintCtx& ctx, const dom::Element* el) {
    return strokeOf(el, ctx.diag()).dash;
}

StrokeStyle strokeStyleOf(const SvgPaintCtx& ctx, const dom::Element* el) {
    StrokeStyle ss;
    ss.width = styleLength(el, "stroke-width", ctx.diag(), 1.0f);
    ss.cap = parseCap(styleOr(el, "stroke-linecap", "butt"));
    ss.join = parseJoin(styleOr(el, "stroke-linejoin", "miter"));
    ss.miterLimit = styleFloat(el, "stroke-miterlimit", 4.0f);
    ss.dashOffset = styleLength(el, "stroke-dashoffset", ctx.diag(), 0.0f);
    return ss;
}

// paint-order as the order of 'f'ill, 's'troke and 'm'arkers.
std::string paintOrder(const dom::Element* el) {
    const std::string v = styleOr(el, "paint-order", "normal");
    std::string out;
    if (v != "normal") {
        for (size_t i = 0; (i = v.find_first_not_of(' ', i)) != std::string::npos;) {
            if (out.find(v[i]) == std::string::npos) out += v[i];
            i = v.find(' ', i);
            if (i == std::string::npos) break;
        }
    }
    for (char c : {'f', 's', 'm'})
        if (out.find(c) == std::string::npos) out += c;
    return out;
}

// Follows the user space into a transformed part of the walk and back.
struct CtmScope {
    SvgPaintCtx& ctx;
    gfx::Matrix was;
    explicit CtmScope(SvgPaintCtx& c) : ctx(c), was(c.ctm) {}
    ~CtmScope() { ctx.ctm = was; }
    CtmScope(const CtmScope&) = delete;
    CtmScope& operator=(const CtmScope&) = delete;
};

// While alive, context-fill and context-stroke are `el`'s.
struct ContextScope {
    SvgPaintCtx& ctx;
    const dom::Element* el;
    gfx::Matrix ctm;
    ContextScope(SvgPaintCtx& c, const dom::Element* e) : ctx(c), el(c.contextEl), ctm(c.contextCtm) {
        c.contextEl = e;
        c.contextCtm = c.ctm;
    }
    ~ContextScope() { ctx.contextEl = el; ctx.contextCtm = ctm; }
    ContextScope(const ContextScope&) = delete;
    ContextScope& operator=(const ContextScope&) = delete;
};

bool clipsOverflow(const dom::Element* el) {
    const std::string v = styleOr(el, "overflow", "hidden");
    return v != "visible" && v != "auto";
}

bool isHidden(const dom::Element* el) {
    const std::string v = styleOr(el, "visibility", "visible");
    return v == "hidden" || v == "collapse";
}

bool isGroupTag(const std::string& tag) {
    return tag == "g" || tag == "a" || tag == "svg" || tag == "switch";
}

bool displayNone(const dom::Element* el) {
    const auto& cs = el->computedStyle();
    auto it = cs.find("display");
    return it != cs.end() && it->second == "none";
}

// Where a <use> puts its target. A symbol becomes a viewport of the use's
// width and height, 100% of the one it is used in by default (`w`, `h`; an
// <svg> sizes itself by its use, innerViewport).
gfx::Matrix useTransform(const SvgPaintCtx& ctx, const dom::Element* use, const dom::Element* target, float& w,
                         float& h) {
    const gfx::Matrix at = gfx::Matrix::translate(attrLength(use, "x", ctx.vpW), attrLength(use, "y", ctx.vpH));
    w = h = 0;
    if (lower(target->tagName()) != "symbol") return at;
    w = attrLength(use, "width", ctx.vpW, attrLength(target, "width", ctx.vpW, ctx.vpW));
    h = attrLength(use, "height", ctx.vpH, attrLength(target, "height", ctx.vpH, ctx.vpH));
    return at * viewportMatrix(w, h, attrOf(target, "viewBox"), attrOf(target, "preserveAspectRatio"));
}

// ---- text -------------------------------------------------------------------

render::FontRef fontRefOf(const SvgTextRun& run) { return svgFontRef(run.font); }

// The glyph outlines of a run, in the <text> element's user space: along the
// baseline, or each cluster placed and rotated onto the run's textPath.
gfx::Path runOutline(render::Renderer* r, const SvgTextRun& run) {
    gfx::Path b;
    const render::ShapedRun* shaped = r->shapeText(run.text, fontRefOf(run), false, run.direction);
    if (!shaped) return b;
    const auto clusters = shaped->clusterOutlines();
    if (run.pathD.empty()) {
        const gfx::Matrix turn = svgRunMatrix(run);
        for (const auto& c : clusters) b.addPath(c.path, turn * gfx::Matrix::translate(run.x + c.x, run.baseline));
        return b;
    }
    SvgPathMeasure pm(run.pathD);
    for (const auto& c : clusters) {
        const float mid = run.x + c.x + c.advance * 0.5f;
        gfx::Point pos;
        gfx::Point tan;
        if (!pm.place(mid, pos, tan)) continue;
        gfx::Matrix m = gfx::Matrix::translate(pos.x, pos.y);
        m = m * gfx::Matrix::rotate(std::atan2(tan.y, tan.x));
        m = m * gfx::Matrix::translate(-c.advance * 0.5f, run.baseline);
        if (run.rotate != 0) m = m * gfx::Matrix::rotate(run.rotate * 0.017453292519943295f);
        b.addPath(c.path, m);
    }
    return b;
}

// The bounds of what `parent` holds, in its space. A level line counts, though
// its own box has no height.
gfx::Rect childBounds(SvgPaintCtx& ctx, const dom::Element* parent) {
    gfx::Rect all;
    bool any = false;
    for (const dom::Element* c : parent->children()) {
        const std::string tag = lower(c->tagName());
        if (isNonRendered(tag) || displayNone(c) || !conditionsHold(c)) continue;
        gfx::Rect b = svgObjectBounds(ctx, c);
        if (!(b.width() > 0) && !(b.height() > 0)) continue;
        b = ownTransform(c, tag).map(b);
        all = any ? gfx::Rect{std::min(all.left, b.left), std::min(all.top, b.top), std::max(all.right, b.right),
                              std::max(all.bottom, b.bottom)}
                  : b;
        any = true;
    }
    return all;
}

// The box an <image> is drawn in: a side it does not give is the picture's own,
// or follows from the other by the picture's shape.
gfx::Rect imageBox(const SvgPaintCtx& ctx, const dom::Element* el, const render::DecodedImage* img) {
    float w = attrLength(el, "width", ctx.vpW, -1.0f), h = attrLength(el, "height", ctx.vpH, -1.0f);
    const float iw = img ? static_cast<float>(img->width) : 0, ih = img ? static_cast<float>(img->height) : 0;
    if (w < 0) w = h >= 0 && ih > 0 ? h * iw / ih : iw;
    if (h < 0) h = iw > 0 ? w * ih / iw : ih;
    return gfx::Rect::xywh(attrLength(el, "x", ctx.vpW), attrLength(el, "y", ctx.vpH), w, h);
}

std::shared_ptr<const render::DecodedImage> pictureOf(const SvgPaintCtx& ctx, const dom::Element* el) {
    const std::string& href = hrefOf(el);
    return href.empty() || !ctx.images || !*ctx.images ? nullptr : (*ctx.images)(href);
}

} // namespace

gfx::Rect svgObjectBounds(SvgPaintCtx& ctx, const dom::Element* el) {
    if (!el || ctx.depth > SvgPaintCtx::kMaxDepth || ctx.visited >= SvgPaintCtx::kMaxVisits)
        return gfx::Rect{};
    if (!ctx.activeUse.empty()) ++ctx.visited;
    const std::string tag = lower(el->tagName());
    if (isGroupTag(tag)) {
        return childBounds(ctx, el);
    }
    if (tag == "use") {
        const dom::Element* target = hrefTarget(el, ctx.root);
        if (!target) return gfx::Rect{};
        if (std::find(ctx.activeUse.begin(), ctx.activeUse.end(), el) != ctx.activeUse.end() ||
            std::find(ctx.activeUse.begin(), ctx.activeUse.end(), target) != ctx.activeUse.end()) {
            return gfx::Rect{};
        }
        ctx.activeUse.push_back(el);
        struct PopGuard {
            std::vector<const dom::Element*>& s;
            ~PopGuard() { s.pop_back(); }
        } pop{ctx.activeUse};
        ++ctx.depth;
        const UseInstanceScope instance(target, el);
        gfx::Rect tb;
        const std::string ttag = lower(target->tagName());
        if (ttag == "symbol") {
            tb = childBounds(ctx, target);
        } else {
            tb = svgObjectBounds(ctx, target);
            tb = ownTransform(target, ttag).map(tb);
        }
        --ctx.depth;
        float w = 0, h = 0;
        return useTransform(ctx, el, target, w, h).map(tb);
    }
    if (tag == "text") {
        RendererTextMeasurer meas(ctx.r);
        gfx::Rect tb;
        return svgTextElementBounds(el, meas, tb) ? tb : gfx::Rect{};
    }
    if (tag == "image") return imageBox(ctx, el, pictureOf(ctx, el).get());
    if (tag == "foreignobject") {
        return gfx::Rect::xywh(attrLength(el, "x", ctx.vpW), attrLength(el, "y", ctx.vpH),
                               attrLength(el, "width", ctx.vpW), attrLength(el, "height", ctx.vpH));
    }
    gfx::Rect b;
    pathBounds(shapeToPathData(el, ctx.vpW, ctx.vpH), b);
    return b;
}

namespace {

// ---- clip-path ----------------------------------------------------------------

// Add a clipPath child's geometry (a shape, text, or a <use> of either) to
// `out` under `m`.
void addClipGeometry(SvgPaintCtx& ctx, const dom::Element* c, const gfx::Matrix& m, gfx::Path& out,
                     int depth) {
    if (depth > 4 || displayNone(c) || isHidden(c)) return;
    const std::string tag = lower(c->tagName());
    gfx::Matrix cm = m;
    cm = cm * ownTransform(c, tag);
    if (tag == "use") {
        const dom::Element* target = hrefTarget(c, ctx.root);
        if (!target) return;
        const UseInstanceScope instance(target, c);
        cm = cm * gfx::Matrix::translate(attrLength(c, "x", ctx.vpW), attrLength(c, "y", ctx.vpH));
        addClipGeometry(ctx, target, cm, out, depth + 1);
        return;
    }
    if (tag == "text") {
        RendererTextMeasurer meas(ctx.r);
        for (const SvgTextRun& run : layoutSvgText(c, meas))
            out.addPath(runOutline(ctx.r, run), cm);
        return;
    }
    const std::string d = shapeToPathData(c, ctx.vpW, ctx.vpH);
    if (d.empty()) return;
    std::optional<gfx::Path> p = gfx::parseSvgPath(d);
    if (!p) return;
    // Union of the children: each simplified to its own fill rule first so
    // the combined path can be filled nonzero.
    if (styleOr(c, "clip-rule", "nonzero") == "evenodd") {
        p->rule = gfx::FillRule::EvenOdd;
        *p = gfx::simplified(*p);
    }
    out.addPath(*p, cm);
}

const dom::Element* clipElementOf(const SvgPaintCtx& ctx, const dom::Element* el) {
    const std::string ref = urlRef(styleOr(el, "clip-path", "none"));
    if (ref.empty()) return nullptr;
    const dom::Element* clipEl = findById(ctx.root, ref);
    return clipEl && lower(clipEl->tagName()) == "clippath" ? clipEl : nullptr;
}

// A CSS basic shape, or a box by itself, as `el`'s clip.
bool shapeClip(SvgPaintCtx& ctx, const dom::Element* el, const std::string& value, CssShape& out, gfx::Rect& box) {
    if (value.empty() || value == "none" || value.rfind("url(", 0) == 0) return false;
    auto names = [&](const char* k) { return value.find(k) != std::string::npos; };
    if (names("view-box")) {
        box = gfx::Rect{0, 0, ctx.vpW, ctx.vpH};
    } else {
        box = svgObjectBounds(ctx, el);
        if (!names("fill-box") && !names("content-box") && !names("padding-box") &&
            styleOr(el, "stroke", "none") != "none") {
            const float half = styleLength(el, "stroke-width", ctx.diag(), 1.0f) * 0.5f;
            box = box.outset(half, half);
        }
    }
    return parseCssShape(value, box.width(), box.height(), styleFloat(el, "font-size", 16.0f), out);
}

// Resolve a computed clip-path into a path in the clipped element's local
// frame. False when there is no (resolvable) clip. `outD` is the clip as path
// data: the one child's own when the clip is a single untransformed shape
// (kept as written, arcs included), else `out` serialized. `el` is what is
// clipped (objectBoundingBox units), `clipEl` the clip.
bool resolveClip(SvgPaintCtx& ctx, const dom::Element* el, const dom::Element* clipEl, gfx::Path& out,
                 std::string& outD, PathFillRule& outRule) {
    gfx::Matrix base = ownTransform(clipEl, "clippath");
    outRule = PathFillRule::NonZero;
    const bool obbUnits = attrOf(clipEl, "clipPathUnits") == "objectBoundingBox";
    if (!obbUnits && base.isIdentity()) {
        const dom::Element* only = nullptr;
        int count = 0;
        for (const dom::Element* c : clipEl->children()) {
            if (displayNone(c) || isHidden(c)) continue;
            only = c;
            ++count;
        }
        if (count == 1 && ownTransform(only, lower(only->tagName())).isIdentity()) {
            const std::string tag = lower(only->tagName());
            if (tag != "use" && tag != "text") {
                outD = shapeToPathData(only, ctx.vpW, ctx.vpH);
                // No geometry: everything is clipped away.
                out = gfx::parseSvgPath(outD).value_or(gfx::Path{});
                if (out.empty()) return true;
                if (styleOr(only, "clip-rule", "nonzero") == "evenodd") outRule = PathFillRule::EvenOdd;
                return true;
            }
        }
    }
    if (obbUnits) {
        gfx::Rect bb = svgObjectBounds(ctx, el);
        if (bb.empty()) { out = {}; return true; }   // clips everything away
        base = base * gfx::Matrix{bb.width(), 0, 0, bb.height(), bb.left, bb.top};
    }
    out = {};
    for (const dom::Element* c : clipEl->children()) addClipGeometry(ctx, c, base, out, 0);
    outD = toD(out);
    return true;
}

// Whether something in the clip is itself clipped: what is left is then drawn
// (paintClipMask) rather than gathered into one path.
bool clippedWithin(const dom::Element* clipEl) {
    for (const dom::Element* c : clipEl->children())
        if (styleOr(c, "clip-path", "none") != "none") return true;
    return false;
}

// Clip to `el`'s clip-path, and to that clip's own. False when nothing is left
// of `el`. `mask` receives a clip that has to be drawn.
bool applyClips(SvgPaintCtx& ctx, const dom::Element* el, const dom::Element*& mask) {
    mask = nullptr;
    const std::string value = styleOr(el, "clip-path", "none");
    if (value == "none") return true;
    CssShape shape;
    gfx::Rect box;
    if (shapeClip(ctx, el, value, shape, box)) {
        clipToShape(*ctx.r, shape, box.left, box.top);
        return true;
    }
    const dom::Element* clipEl = clipElementOf(ctx, el);
    for (int depth = 0; clipEl && depth < 8; ++depth) {
        if (!mask && clippedWithin(clipEl)) {
            mask = clipEl;
        } else {
            gfx::Path clip;
            std::string d;
            PathFillRule rule = PathFillRule::NonZero;
            resolveClip(ctx, el, clipEl, clip, d, rule);
            if (clip.empty()) return false;   // clipped away entirely
            ctx.r->clipSvgPath(d, rule);
        }
        const dom::Element* next = clipElementOf(ctx, clipEl);
        clipEl = next == clipEl ? nullptr : next;
    }
    return true;
}

// Inside `el`'s group layer, after its content: the clip's children, each
// under its own clip, in a mask layer.
void paintClipMask(SvgPaintCtx& ctx, const dom::Element* el, const dom::Element* clipEl) {
    render::Renderer* r = ctx.r;
    r->saveLayerMask(render::MaskMode::Alpha);
    gfx::Matrix base = ownTransform(clipEl, "clippath");
    if (attrOf(clipEl, "clipPathUnits") == "objectBoundingBox") {
        const gfx::Rect bb = svgObjectBounds(ctx, el);
        base = base * gfx::Matrix{bb.width(), 0, 0, bb.height(), bb.left, bb.top};
    }
    applyMatrix(r, base);
    render::GradientPaint black, none;
    none.kind = render::GradientPaint::Kind::None;
    for (const dom::Element* c : clipEl->children()) {
        gfx::Path area;
        addClipGeometry(ctx, c, {}, area, 0);
        if (area.empty()) continue;
        bool ok = false;
        const gfx::Matrix own = ownTransform(c, lower(c->tagName()));
        const gfx::Matrix back = own.inverse(&ok);
        if (!ok) continue;
        r->save();
        applyMatrix(r, own);
        const dom::Element* deeper = nullptr;
        if (applyClips(ctx, c, deeper)) {
            applyMatrix(r, back);
            r->drawSvgPath(toD(area), PathFillRule::NonZero, black, {}, none, {}, StrokeStyle{}, {});
        }
        r->restore();
    }
    r->restore();
}

// ---- shapes and text --------------------------------------------------------------

void paintMarkers(SvgPaintCtx& ctx, const dom::Element* el, const std::string& d);

void paintShape(SvgPaintCtx& ctx, const dom::Element* el, const std::string& d, bool marked) {
    if (isHidden(el)) return;
    const std::string fillV = styleOr(el, "fill", "black");
    const std::string strokeV = styleOr(el, "stroke", "none");
    const bool screenStroke = strokeV != "none" && styleOr(el, "vector-effect", "none") == "non-scaling-stroke";
    const float authored = attrFloat(el, "pathLength", 0.0f);
    std::vector<float> dash = dashOf(ctx, el);
    StrokeStyle ss = strokeStyleOf(ctx, el);
    // The geometry is parsed only for what needs it: a paint server's
    // bounding box or a pattern's area. Solid paint records the data as is.
    gfx::Path path;
    gfx::Rect bbox;
    if (fillV.find("url(") != std::string::npos || strokeV.find("url(") != std::string::npos || screenStroke ||
        (authored > 0 && !dash.empty())) {
        std::optional<gfx::Path> parsed = gfx::parseSvgPath(d);
        if (!parsed) return;
        path = std::move(*parsed);
        bbox = path.bounds();
    }
    if (authored > 0 && !dash.empty()) {   // dashes are in the author's units of length
        const float k = gfx::PathMeasure(path, 0.01f, true).length() / authored;
        for (float& v : dash) v *= k;
        ss.dashOffset *= k;
    }
    const bromath::Color cur = currentColorOf(el);
    SvgPaint fill = resolveSvgPaint(ctx, fillV, styleFloat(el, "fill-opacity", 1.0f), bbox, cur);
    SvgPaint stroke = resolveSvgPaint(ctx, strokeV, styleFloat(el, "stroke-opacity", 1.0f), bbox, cur);
    const PathFillRule rule = styleOr(el, "fill-rule", "nonzero") == "evenodd" ? PathFillRule::EvenOdd
                                                                                : PathFillRule::NonZero;
    const SvgPaint none;
    const std::string order = paintOrder(el);
    if (order[0] == 'f' && order[1] == 's' && !screenStroke) {
        paintSvgGeometry(ctx, path, rule, fill, stroke, ss, dash, bbox, &d);
        if (marked) paintMarkers(ctx, el, d);
        return;
    }
    for (char part : order) {
        if (part == 'f') {
            paintSvgGeometry(ctx, path, rule, fill, none, ss, dash, bbox, &d);
        } else if (part == 'm') {
            if (marked) paintMarkers(ctx, el, d);
        } else if (!screenStroke) {
            paintSvgGeometry(ctx, path, rule, none, stroke, ss, dash, bbox, &d);
        } else {
            // The stroke as it is in the outermost <svg>'s px, brought back.
            bool ok = false;
            const gfx::Matrix back = ctx.ctm.inverse(&ok);
            if (!ok) continue;
            const gfx::Path outline =
                gfx::strokeOutline(path.transformed(ctx.ctm), gfxStroke(ss, dash)).transformed(back);
            paintSvgGeometry(ctx, outline, PathFillRule::NonZero, stroke, none, ss, {}, bbox);
        }
    }
}

// The lines text-decoration draws with a run.
void paintDecoration(SvgPaintCtx& ctx, const SvgTextRun& run, const SvgPaint& fill, const gfx::Rect& textBox) {
    std::string lines;
    for (const dom::Element* p = run.styleEl; p; p = p->parentElement()) {
        lines += styleOr(p, "text-decoration-line", "") + ' ' + styleOr(p, "text-decoration", "") + ' ';
        if (lower(p->tagName()) == "text") break;
    }
    if (!run.pathD.empty() || fill.kind == SvgPaint::Kind::None) return;
    const float thick = run.font.size / 16.0f;
    gfx::Path area;
    auto line = [&](const char* name, float y) {
        if (lines.find(name) != std::string::npos)
            area.addRect(gfx::Rect::xywh(run.x, run.baseline + y - thick * 0.5f, run.width, thick));
    };
    line("underline", run.font.size * 0.11f);
    line("overline", -run.ascent * 0.95f);
    line("line-through", -run.font.size * 0.28f);
    if (area.empty()) return;
    SvgTextRun turned = run;
    turned.scaleX = 1;
    paintSvgGeometry(ctx, area.transformed(svgRunMatrix(turned)), PathFillRule::NonZero, fill, SvgPaint{}, StrokeStyle{},
                     {}, textBox);
}

// Paint a <text> subtree. The shared pen-walk (svg_text) positions every run.
// A plain color fill draws as text, whatever its stroke; anything else (a turned
// or stroke-first gradient, a pattern, a textPath) paints its glyph outlines as
// geometry.
void paintText(SvgPaintCtx& ctx, const dom::Element* textEl) {
    RendererTextMeasurer meas(ctx.r);
    std::vector<SvgTextRun> runs = layoutSvgText(textEl, meas);
    gfx::Rect textBox;
    bool haveBox = false;
    for (const auto& run : runs) {
        if (run.text.empty() || isHidden(run.styleEl)) continue;
        const dom::Element* s = run.styleEl;
        const bromath::Color cur = currentColorOf(s);
        const std::string fillV = styleOr(s, "fill", "black");
        const std::string strokeV = styleOr(s, "stroke", "none");
        const bool plain = run.pathD.empty() && strokeV == "none" && fillV.rfind("url(", 0) != 0 &&
                           fillV.rfind("context-", 0) != 0;
        if (!haveBox && !plain) {
            svgTextElementBounds(textEl, meas, textBox);
            haveBox = true;
        }
        SvgPaint fill = resolveSvgPaint(ctx, fillV, styleFloat(s, "fill-opacity", 1.0f), textBox, cur);
        const gfx::Matrix turn = run.pathD.empty() ? svgRunMatrix(run) : gfx::Matrix{};
        const bool turned = !turn.isIdentity();
        if (plain) {
            if (fill.kind == SvgPaint::Kind::Solid) {
                if (turned) { ctx.r->save(); applyMatrix(ctx.r, turn); }
                ctx.r->drawText(run.text, run.x, run.baseline, fontRefOf(run), fill.paint.color, run.direction);
                if (turned) ctx.r->restore();
            }
            paintDecoration(ctx, run, fill, textBox);
            continue;
        }
        SvgPaint stroke = resolveSvgPaint(ctx, strokeV, styleFloat(s, "stroke-opacity", 1.0f), textBox, cur);
        paintDecoration(ctx, run, fill, textBox);
        const std::string order = paintOrder(s);
        const bool strokeFirst = order.find('s') < order.find('f');
        const auto direct = [](const SvgPaint& p) { return p.kind != SvgPaint::Kind::Pattern; };
        if (run.pathD.empty() && !turned && !strokeFirst && direct(fill) && direct(stroke)) {
            // Glyphs drawn as text with the paint: gradients and strokes keep
            // the glyph caches.
            static const std::vector<render::ColorStop> kNoStops;
            render::GradientPaint none;
            none.kind = render::GradientPaint::Kind::None;
            const bool f = fill.kind != SvgPaint::Kind::None, st = stroke.kind != SvgPaint::Kind::None;
            ctx.r->drawSvgText(run.text, run.x, run.baseline, fontRefOf(run), run.direction,
                               f ? fill.paint : none, f ? fill.stops : kNoStops,
                               st ? stroke.paint : none, st ? stroke.stops : kNoStops, strokeStyleOf(ctx, s),
                               dashOf(ctx, s));
            continue;
        }
        const SvgPaint none;
        const auto paintStroke = [&](const gfx::Path& outline) {
            paintSvgGeometry(ctx, outline, PathFillRule::NonZero, none, stroke, strokeStyleOf(ctx, s), dashOf(ctx, s),
                             textBox);
        };
        if (run.pathD.empty() && fill.kind == SvgPaint::Kind::Solid) {
            // The fill stays text, which a printed page can be searched for and
            // copied from; only the stroke before or after it is an outline.
            if (strokeFirst) paintStroke(runOutline(ctx.r, run));
            if (turned) { ctx.r->save(); applyMatrix(ctx.r, turn); }
            ctx.r->drawText(run.text, run.x, run.baseline, fontRefOf(run), fill.paint.color, run.direction);
            if (turned) ctx.r->restore();
            if (!strokeFirst) paintStroke(runOutline(ctx.r, run));
            continue;
        }
        const gfx::Path outline = runOutline(ctx.r, run);
        if (strokeFirst) paintStroke(outline);
        paintSvgGeometry(ctx, outline, PathFillRule::NonZero, fill, strokeFirst ? none : stroke,
                         strokeStyleOf(ctx, s), dashOf(ctx, s), textBox);
    }
}

// ---- markers -------------------------------------------------------------------

std::string trimStr(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\n\r");
    if (a == std::string::npos) return {};
    return s.substr(a, s.find_last_not_of(" \t\n\r") - a + 1);
}

// Resolve marker-start/-mid/-end (or the `marker` shorthand attribute) → element.
const dom::Element* resolveMarkerRef(SvgPaintCtx& ctx, const dom::Element* el, const char* prop) {
    std::string v = styleOr(el, prop, "none");
    if (v == "none" || v.empty()) v = attrOf(el, "marker");  // shorthand fallback
    std::string ref = urlRef(trimStr(v));
    if (ref.empty()) return nullptr;
    const dom::Element* m = findById(ctx.root, ref);
    return (m && lower(m->tagName()) == "marker") ? m : nullptr;
}

// Paint one marker instance at vertex v (role selects start/mid/end semantics).
void paintMarker(SvgPaintCtx& ctx, const dom::Element* mk, const MarkerPt& v, int role, float strokeW) {
    float mw = attrFloat(mk, "markerWidth", 3.0f);
    float mh = attrFloat(mk, "markerHeight", 3.0f);
    if (mw <= 0 || mh <= 0) return;

    std::string orient = trimStr(attrOf(mk, "orient"));
    float angleDeg;
    if (orient == "auto" || orient == "auto-start-reverse") {
        angleDeg = autoAngleDeg(v);
        if (role == 0 && orient == "auto-start-reverse") angleDeg += 180.0f;
    } else {
        angleDeg = parseAngleDeg(orient);
    }

    // viewBox → marker viewport (markerWidth × markerHeight); identity when absent
    // (refX/refY then in marker units directly).
    gfx::Matrix content = viewportMatrix(mw, mh, attrOf(mk, "viewBox"), attrOf(mk, "preserveAspectRatio"));
    gfx::Point refVp = content.map(gfx::Point{attrFloat(mk, "refX", 0.0f), attrFloat(mk, "refY", 0.0f)});

    std::string units = attrOf(mk, "markerUnits");
    bool strokeUnits = units.empty() || units == "strokeWidth";

    // Place the marker viewport at the vertex: translate → rotate → (strokeWidth
    // scale) → align refX/refY onto the vertex.
    gfx::Matrix place = gfx::Matrix::translate(v.p.x, v.p.y);
    place = place * gfx::Matrix::rotate(angleDeg * 0.017453292519943295f);
    if (strokeUnits) place = place * gfx::Matrix::scale(strokeW, strokeW);
    place = place * gfx::Matrix::translate(-refVp.x, -refVp.y);

    render::Renderer* r = ctx.r;
    r->save();
    applyMatrix(r, place);
    // overflow:hidden (UA default) clips content to the marker viewport rect,
    // which lives in this pre-content space.
    if (clipsOverflow(mk)) r->setClip(0, 0, mw, mh);
    applyMatrix(r, content);
    const CtmScope space(ctx);
    ctx.ctm = ctx.ctm * place * content;
    ++ctx.depth;
    for (const dom::Element* c : mk->children()) svgPaintNode(ctx, c);
    --ctx.depth;
    r->restore();
}

// Draw markers at every vertex of a path/line/polyline/polygon.
void paintMarkers(SvgPaintCtx& ctx, const dom::Element* el, const std::string& d) {
    if (ctx.depth >= SvgPaintCtx::kMaxDepth) return;
    const dom::Element* mStart = resolveMarkerRef(ctx, el, "marker-start");
    const dom::Element* mMid   = resolveMarkerRef(ctx, el, "marker-mid");
    const dom::Element* mEnd   = resolveMarkerRef(ctx, el, "marker-end");
    if (!mStart && !mMid && !mEnd) return;

    std::vector<MarkerPt> verts = markerVertices(d);
    if (verts.empty()) return;
    const float strokeW = userStrokeWidth(el, ctx.diag(), ctx.ctm);
    const ContextScope context(ctx, el);

    for (size_t i = 0; i < verts.size(); ++i) {
        int role = (i == 0) ? 0 : (i + 1 == verts.size()) ? 2 : 1;
        const dom::Element* mk = role == 0 ? mStart : role == 2 ? mEnd : mMid;
        if (mk) paintMarker(ctx, mk, verts[i], role, strokeW);
    }
}

// ---- mask ------------------------------------------------------------------------

const dom::Element* resolveMask(SvgPaintCtx& ctx, const dom::Element* el) {
    std::string ref = urlRef(styleOr(el, "mask", "none"));
    if (ref.empty()) ref = urlRef(styleOr(el, "mask-image", "none"));
    if (ref.empty()) return nullptr;
    const dom::Element* m = findById(ctx.root, ref);
    return (m && lower(m->tagName()) == "mask") ? m : nullptr;
}

// Inside the element's group layer, after its content: the mask's content
// drawn into a mask layer, which keeps the content where the mask is.
void paintMaskLayer(SvgPaintCtx& ctx, const dom::Element* mask, const gfx::Rect& bbox) {
    render::Renderer* r = ctx.r;
    r->saveLayerMask(styleOr(mask, "mask-type", "luminance") == "alpha" ? render::MaskMode::Alpha : render::MaskMode::Luminance);

    // The mask region: objectBoundingBox fractions (default -10% / 120%) or
    // user-space lengths. Outside it the mask is empty.
    const bool obb = attrOf(mask, "maskUnits") != "userSpaceOnUse";
    auto len = [&](const char* n, const char* def, float bbStart, float bbSize, float vp, bool size) {
        std::string v = attrOf(mask, n);
        if (v.empty()) v = def;
        const float f = lengthOf(v, mask, obb ? 1.0f : vp);
        return obb ? (size ? 0.0f : bbStart) + f * bbSize : f;
    };
    const float mx = len("x", "-10%", bbox.left, bbox.width(), ctx.vpW, false);
    const float my = len("y", "-10%", bbox.top, bbox.height(), ctx.vpH, false);
    const float mw = len("width", "120%", 0, bbox.width(), ctx.vpW, true);
    const float mh = len("height", "120%", 0, bbox.height(), ctx.vpH, true);
    const bool empty = !(mw > 0) || !(mh > 0) || (obb && bbox.empty());
    if (!empty && ctx.depth < SvgPaintCtx::kMaxDepth) {
        // A mask can be clipped and masked itself.
        const dom::Element* drawnClip = nullptr;
        if (applyClips(ctx, mask, drawnClip)) {
            const dom::Element* own = resolveMask(ctx, mask);
            if (own == mask) own = nullptr;
            ++ctx.depth;
            if (own) r->saveLayerAlpha(255);
            r->save();
            r->setClip(mx, my, mw, mh);
            const CtmScope space(ctx);
            if (attrOf(mask, "maskContentUnits") == "objectBoundingBox") {
                const gfx::Matrix unit{bbox.width(), 0, 0, bbox.height(), bbox.left, bbox.top};
                applyMatrix(r, unit);
                ctx.ctm = ctx.ctm * unit;
            }
            for (const dom::Element* c : mask->children()) svgPaintNode(ctx, c);
            r->restore();
            if (own) {
                paintMaskLayer(ctx, own, bbox);
                r->restore();
            }
            --ctx.depth;
        }
    }
    r->restore();
}

// ---- <image> -------------------------------------------------------------------------

void paintImage(SvgPaintCtx& ctx, const dom::Element* el) {
    if (isHidden(el)) return;
    const std::shared_ptr<const render::DecodedImage> img = pictureOf(ctx, el);
    if (!img) return;
    const gfx::Rect box = imageBox(ctx, el, img.get());
    if (box.empty()) return;
    const float x = box.left, y = box.top, w = box.width(), h = box.height();
    const float iw = static_cast<float>(img->width), ih = static_cast<float>(img->height);

    render::Renderer* r = ctx.r;
    r->save();
    r->setClip(x, y, w, h);
    if (img->isSvg) {
        if (paintSvgImageFitted(r, *img, x, y, w, h, attrOf(el, "preserveAspectRatio"))) noteReadOutside();   // it moves
    } else if (iw > 0 && ih > 0 && !img->rgba.empty()) {
        // preserveAspectRatio fits the picture into the viewport like a viewBox.
        char vb[96];
        std::snprintf(vb, sizeof vb, "0 0 %g %g", iw, ih);
        gfx::Matrix m = viewportMatrix(w, h, vb, attrOf(el, "preserveAspectRatio"));
        const gfx::Rect dst = m.map(gfx::Rect{0, 0, iw, ih}).offset(x, y);
        r->drawPicture(render::pictureOf(img), 0, 0, iw, ih, dst.left, dst.top, dst.width(),
                            dst.height(), styleImageSampling(el->computedStyle()));
    }
    r->restore();
}

void paintForeignObject(SvgPaintCtx& ctx, const dom::Element* el) {
    if (isHidden(el) || !ctx.r || ctx.depth >= SvgPaintCtx::kMaxDepth) return;
    const float x = attrLength(el, "x", ctx.vpW), y = attrLength(el, "y", ctx.vpH);
    const float w = attrLength(el, "width", ctx.vpW), h = attrLength(el, "height", ctx.vpH);
    if (!std::isfinite(w) || !std::isfinite(h) || w <= 0.0f || h <= 0.0f) return;

    dom::Element* fo = const_cast<dom::Element*>(el);
    ShapedTextMetrics metrics(ctx.r);
    auto layoutRoot = LayoutNodeAdapter::buildTree(fo);
    htmlayout::layout::Viewport vp{w, h};
    htmlayout::layout::layoutTree(layoutRoot.get(), vp, metrics);
    layoutRoot->syncBoxToElementQuiet();
    auto rootBox = fo->layoutBox();
    rootBox.contentRect.x = rootBox.padding.left + rootBox.border.left;
    rootBox.contentRect.y = rootBox.padding.top + rootBox.border.top;
    rootBox.contentRect.width = std::max(0.0f, w - (rootBox.padding.left + rootBox.padding.right) - (rootBox.border.left + rootBox.border.right));
    rootBox.contentRect.height = std::max(0.0f, h - (rootBox.padding.top + rootBox.padding.bottom) - (rootBox.border.top + rootBox.border.bottom));
    fo->setLayoutBoxQuiet(rootBox);

    render::Renderer* r = ctx.r;
    r->save();
    const std::string ov = styleOr(el, "overflow", "hidden");
    if (ov != "visible") r->setClip(x, y, w, h);
    r->translate(x, y);
    DrawTraversal dt(r);
    dt.setViewport(static_cast<int>(std::clamp(std::ceil(w), 1.0f, 16384.0f)),
                   static_cast<int>(std::clamp(std::ceil(h), 1.0f, 16384.0f)), 0);
    if (fo->document()) dt.setBasePath(fo->document()->basePath());
    ++ctx.depth;
    dt.drawSubtree(fo, 0.0f, 0.0f);
    --ctx.depth;
    r->restore();
}

// ---- the node walk ---------------------------------------------------------------

// The first direct child of a <switch> whose conditions hold.
const dom::Element* switchChoice(const dom::Element* sw) {
    for (const dom::Element* c : sw->children())
        if (!isNonRendered(lower(c->tagName())) && conditionsHold(c)) return c;
    return nullptr;
}

void paintContent(SvgPaintCtx& ctx, const dom::Element* el, const std::string& tag) {
    if (tag == "switch") {
        if (const dom::Element* c = switchChoice(el)) svgPaintNode(ctx, c);
    } else if (isGroupTag(tag)) {
        // A nested <svg> is a new viewport for percentages.
        const float saveW = ctx.vpW, saveH = ctx.vpH;
        if (tag == "svg") {
            float w = 0, h = 0;
            innerViewport(el, w, h);
            if (!(w > 0) || !(h > 0)) return;
            const std::string& box = attrOf(el, "viewBox");
            if (clipsOverflow(el)) {
                const gfx::Rect c =
                    viewportMatrix(w, h, box, attrOf(el, "preserveAspectRatio")).inverse().map(gfx::Rect{0, 0, w, h});
                ctx.r->setClip(c.left, c.top, c.width(), c.height());
            }
            ctx.vpW = w;
            ctx.vpH = h;
            const std::vector<float> vb = parseNumberList(box);
            if (vb.size() == 4 && vb[2] > 0 && vb[3] > 0) { ctx.vpW = vb[2]; ctx.vpH = vb[3]; }
        }
        for (const dom::Element* c : el->children()) svgPaintNode(ctx, c);
        ctx.vpW = saveW;
        ctx.vpH = saveH;
    } else if (tag == "text") {
        paintText(ctx, el);   // walks its own tspans; do not recurse
    } else if (tag == "use") {
        const dom::Element* target = hrefTarget(el, ctx.root);
        if (!target || ctx.depth >= SvgPaintCtx::kMaxDepth || ctx.visited >= SvgPaintCtx::kMaxVisits) return;
        if (std::find(ctx.activeUse.begin(), ctx.activeUse.end(), el) != ctx.activeUse.end() ||
            std::find(ctx.activeUse.begin(), ctx.activeUse.end(), target) != ctx.activeUse.end())
            return;
        ctx.activeUse.push_back(el);
        struct PopGuard {
            std::vector<const dom::Element*>& s;
            ~PopGuard() { s.pop_back(); }
        } pop{ctx.activeUse};
        float w = 0, h = 0;
        const gfx::Matrix place = useTransform(ctx, el, target, w, h);
        const bool symbol = lower(target->tagName()) == "symbol";
        if (symbol && (!(w > 0) || !(h > 0))) return;
        const ContextScope context(ctx, el);
        ctx.r->save();
        if (symbol && clipsOverflow(target))
            ctx.r->setClip(attrLength(el, "x", ctx.vpW), attrLength(el, "y", ctx.vpH), w, h);
        applyMatrix(ctx.r, place);
        const CtmScope space(ctx);
        ctx.ctm = ctx.ctm * place;
        ++ctx.depth;
        const float saveW = ctx.vpW, saveH = ctx.vpH;
        UseInstanceScope instance(target, el);
        if (symbol) {
            ctx.vpW = w;
            ctx.vpH = h;
            const std::vector<float> vb = parseNumberList(attrOf(target, "viewBox"));
            if (vb.size() == 4 && vb[2] > 0 && vb[3] > 0) { ctx.vpW = vb[2]; ctx.vpH = vb[3]; }
            for (const dom::Element* c : target->children()) svgPaintNode(ctx, c);
        } else {
            svgPaintNode(ctx, target);
        }
        ctx.vpW = saveW;
        ctx.vpH = saveH;
        --ctx.depth;
        ctx.r->restore();
    } else if (tag == "image") {
        paintImage(ctx, el);
    } else if (tag == "foreignobject") {
        paintForeignObject(ctx, el);
    } else {
        std::string d = shapeToPathData(el, ctx.vpW, ctx.vpH);
        if (!d.empty())
            paintShape(ctx, el, d, tag == "path" || tag == "line" || tag == "polyline" || tag == "polygon");
    }
}

} // namespace

void svgPaintNode(SvgPaintCtx& ctx, const dom::Element* el) {
    if (!el || ctx.visited >= SvgPaintCtx::kMaxVisits) return;
    if (ctx.depth > 0) ++ctx.visited;
    const std::string tag = lower(el->tagName());
    if (isNonRendered(tag) || displayNone(el) || !conditionsHold(el)) return;
    render::Renderer* r = ctx.r;

    const float op = std::clamp(styleFloat(el, "opacity", 1.0f), 0.0f, 1.0f);
    if (op <= 0.0f) return;
    const dom::Element* mask = ctx.depth < SvgPaintCtx::kMaxDepth ? resolveMask(ctx, el) : nullptr;

    const std::string filterV = styleOr(el, "filter", "none");
    gfx::Rect bbox;
    bool haveBox = false;
    auto box = [&]() -> const gfx::Rect& {
        if (!haveBox) { bbox = svgObjectBounds(ctx, el); haveBox = true; }
        return bbox;
    };

    r->save();
    const gfx::Matrix own = ownTransform(el, tag);
    applyMatrix(r, own);
    const CtmScope space(ctx);
    ctx.ctm = ctx.ctm * own;

    const dom::Element* drawnClip = nullptr;
    if (!applyClips(ctx, el, drawnClip)) { r->restore(); return; }

    const std::string blendV = styleOr(el, "mix-blend-mode", "normal");
    const bool blended = blendV != "normal";
    if (blended) r->saveLayerWithBlend(parseBlendMode(blendV));

    // The group: opacity, and the layer a mask keeps part of.
    const bool group = op < 0.999f || mask || drawnClip;
    if (group) r->saveLayerAlpha(toByte(op));
    int filters = 0;
    if (filterV != "none") {
        CssLengthContext lengths;
        lengths.fontSize = styleFloat(el, "font-size", 16.0f);
        lengths.viewportW = ctx.vpW;
        lengths.viewportH = ctx.vpH;
        filters = pushFilterLayers(ctx, filterV, box(), svgPaintedBounds(ctx, el), currentColorOf(el), lengths);
    }

    paintContent(ctx, el, tag);

    while (filters-- > 0) r->restore();
    if (mask) paintMaskLayer(ctx, mask, box());
    if (drawnClip) paintClipMask(ctx, el, drawnClip);
    if (group) r->restore();
    if (blended) r->restore();
    r->restore();
}

void paintSvgSubtree(render::Renderer* r, const dom::Element* svgRoot,
                     float x, float y, float w, float h, const SvgImageResolver& images, bool stretch) {
    if (!r || !svgRoot || w <= 0 || h <= 0) return;
    SvgPaintCtx ctx;
    ctx.r = r;
    ctx.root = svgRoot;
    ctx.images = &images;
    ctx.vpW = w;
    ctx.vpH = h;
    std::vector<float> vb = parseNumberList(attrOf(svgRoot, "viewBox"));
    if (vb.size() == 4 && vb[2] > 0 && vb[3] > 0) { ctx.vpW = vb[2]; ctx.vpH = vb[3]; }

    r->save();
    r->translate(x, y);
    // The viewBox maps user units into the content rect; identity (user==px)
    // when absent, which matches the CSS-sized replaced box.
    const SvgPassScope pass(svgRoot, w, h, r);
    ctx.ctm = viewportMatrix(w, h, attrOf(svgRoot, "viewBox"), stretch ? "none" : attrOf(svgRoot, "preserveAspectRatio"));
    applyMatrix(r, ctx.ctm);
    for (const dom::Element* c : svgRoot->children()) svgPaintNode(ctx, c);
    r->restore();
}

} // namespace bro::layout
