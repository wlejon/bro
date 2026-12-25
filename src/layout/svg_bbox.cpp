// getBBox() with its options (SVG 2 §4.6.4): the box of what is filled, what is
// stroked and the markers of an element and all it contains, within its clip
// paths when asked. getBBox() without them is svg_geometry.cpp's.

#include "layout/svg_geometry.h"

#include "dom/element.h"
#include "gfx/path.h"
#include "layout/css_shape.h"
#include "layout/svg_common.h"
#include "layout/svg_paint_internal.h"
#include "layout/svg_text.h"

#include <algorithm>
#include <optional>
#include <string>
#include <vector>

namespace bro::layout {
namespace {

using namespace svgcommon;

// Joins keep boxes with no width or height, which a level line has.
struct Extent {
    bool any = false;
    gfx::Rect r;
    void add(const gfx::Rect& o) {
        if (!o.finite()) return;
        r = any ? gfx::Rect{std::min(r.left, o.left), std::min(r.top, o.top), std::max(r.right, o.right),
                            std::max(r.bottom, o.bottom)}
                : o;
        any = true;
    }
    void add(const Extent& o) { if (o.any) add(o.r); }
    void cut(const Extent& o) {
        if (!any) return;
        if (o.any)
            r = {std::max(r.left, o.r.left), std::max(r.top, o.r.top), std::min(r.right, o.r.right), std::min(r.bottom, o.r.bottom)};
        any = o.any && r.right >= r.left && r.bottom >= r.top;
        if (!any) r = {};
    }
};

class Measure {
public:
    // `screen` maps the space of the answer to the screen.
    Measure(const dom::Element* root, const SvgBoxParts& parts, render::Renderer* renderer, const gfx::Matrix& screen)
        : parts_(parts) {
        ctx_.ctm = screen;
        ctx_.r = renderer;
        ctx_.root = root;
    }
    explicit Measure(const SvgPaintCtx& ctx) : ctx_(ctx) {}

    // Whether anything measured, but `top`, has a filter, which draws where the
    // shapes do not.
    bool filteredWithin(const dom::Element* top) const { return filtered_ && filtered_ != top; }

    // `m` maps el's user space to that of the answer.
    Extent of(const dom::Element* el, const gfx::Matrix& m, const SvgBoxParts& parts) {
        Extent out;
        if (ctx_.depth > SvgPaintCtx::kMaxDepth || ++ctx_.visited > SvgPaintCtx::kMaxVisits) return out;
        viewportOf(el, ctx_.vpW, ctx_.vpH);
        if (styleOr(el, "filter", "none") != "none") filtered_ = el;
        const std::string tag = lower(el->tagName());
        if (tag == "g" || tag == "a" || tag == "svg" || tag == "switch") out = children(el, m, parts, tag == "switch");
        else if (tag == "use") out = use(el, m, parts);
        else if (tag == "text" || tag == "tspan" || tag == "textpath") out = text(el, m, parts);
        else if (tag == "image" || tag == "foreignobject") {
            const gfx::Rect box = svgObjectBounds(ctx_, el);
            if (parts.fill && !box.empty()) out.add(m.map(box));
        } else out = shape(el, m, parts);
        if (parts_.clipped && out.any) {
            viewportOf(el, ctx_.vpW, ctx_.vpH);
            clip(el, m, out);
        }
        return out;
    }

private:
    SvgPaintCtx ctx_;
    SvgBoxParts parts_;
    const dom::Element* filtered_ = nullptr;   // the last met; the top one is met first

    static bool shown(const dom::Element* el) {
        return !isNonRendered(lower(el->tagName())) && styleOr(el, "display", "inline") != "none" && conditionsHold(el);
    }

    Extent children(const dom::Element* el, const gfx::Matrix& m, const SvgBoxParts& parts, bool first = false) {
        Extent out;
        for (const dom::Element* c : el->children()) {
            if (!shown(c)) continue;
            out.add(of(c, m * ownTransform(c, lower(c->tagName())), parts));
            if (first) break;
        }
        return out;
    }

    Extent use(const dom::Element* el, const gfx::Matrix& m, const SvgBoxParts& parts) {
        const dom::Element* target = hrefTarget(el, ctx_.root);
        auto& active = ctx_.activeUse;
        if (!target || std::find(active.begin(), active.end(), target) != active.end()) return {};
        gfx::Matrix place = m * gfx::Matrix::translate(attrLength(el, "x", ctx_.vpW), attrLength(el, "y", ctx_.vpH));
        const std::string tag = lower(target->tagName());
        if (tag == "symbol") {
            const float w = attrLength(el, "width", ctx_.vpW, attrLength(target, "width", ctx_.vpW, ctx_.vpW));
            const float h = attrLength(el, "height", ctx_.vpH, attrLength(target, "height", ctx_.vpH, ctx_.vpH));
            if (!(w > 0) || !(h > 0)) return {};
            place = place * viewportMatrix(w, h, attrOf(target, "viewBox"), attrOf(target, "preserveAspectRatio"));
        }
        active.push_back(target);
        ++ctx_.depth;
        Extent out;
        {
            const UseInstanceScope instance(target, el);
            if (tag == "symbol") out = children(target, place, parts);
            else if (shown(target)) out = of(target, place * ownTransform(target, tag), parts);
        }
        --ctx_.depth;
        active.pop_back();
        return out;
    }

    Extent text(const dom::Element* el, const gfx::Matrix& m, const SvgBoxParts& parts) {
        Extent out;
        if (!ctx_.r) return out;
        RendererTextMeasurer meas(ctx_.r);
        gfx::Rect box;
        if (!svgTextElementBounds(el, meas, box)) return out;
        if (parts.fill) out.add(m.map(box));
        if (parts.stroke && styleOr(el, "stroke", "none") != "none") {
            const float half = std::max(0.0f, styleLength(el, "stroke-width", ctx_.diag(), 1.0f)) * 0.5f;
            out.add(m.map(box.outset(half, half)));
        }
        return out;
    }

    Extent shape(const dom::Element* el, const gfx::Matrix& m, const SvgBoxParts& parts) {
        Extent out;
        const std::string d = shapeToPathData(el, ctx_.vpW, ctx_.vpH);
        if (d.empty()) return out;
        const std::optional<gfx::Path> path = gfx::parseSvgPath(d);
        if (!path || path->empty()) return out;
        if (parts.fill) out.add(path->transformed(m).bounds());
        if (parts.stroke && styleOr(el, "stroke", "none") != "none") {
            const gfx::Stroke s = strokeOf(el, ctx_.diag(), &*path);
            bool ok = false;
            const gfx::Matrix back = ctx_.ctm.inverse(&ok);
            if (s.width > 0 && ok && styleOr(el, "vector-effect", "none") == "non-scaling-stroke") {
                const gfx::Path line = gfx::strokeOutline(path->transformed(ctx_.ctm * m), s);   // so wide on the screen
                if (!line.empty()) out.add(line.transformed(back).bounds());
            } else if (s.width > 0) {
                const gfx::Path line = gfx::strokeOutline(*path, s);
                if (!line.empty()) out.add(line.transformed(m).bounds());
            }
        }
        const std::string tag = lower(el->tagName());
        if (parts.markers && (tag == "path" || tag == "line" || tag == "polyline" || tag == "polygon")) markers(el, m, d, out);
        return out;
    }

    const dom::Element* markerOf(const dom::Element* el, const char* property) const {
        const std::string ref = urlRef(styleOr(el, property, "none"));
        const dom::Element* marker = ref.empty() ? nullptr : findById(ctx_.root, ref);
        return marker && lower(marker->tagName()) == "marker" ? marker : nullptr;
    }

    // A marker's box is of all it draws, whatever was asked of the shape.
    void markers(const dom::Element* el, const gfx::Matrix& m, const std::string& d, Extent& out) {
        const dom::Element* at[3] = {markerOf(el, "marker-start"), markerOf(el, "marker-mid"), markerOf(el, "marker-end")};
        if ((!at[0] && !at[1] && !at[2]) || ctx_.depth >= SvgPaintCtx::kMaxDepth) return;
        const float strokeW = userStrokeWidth(el, ctx_.diag(), ctx_.ctm * m);
        const std::vector<MarkerPt> points = markerVertices(d);
        ++ctx_.depth;
        for (size_t i = 0; i < points.size(); ++i) {
            const int role = i == 0 ? 0 : i + 1 == points.size() ? 2 : 1;
            const dom::Element* marker = at[role];
            const float w = marker ? attrFloat(marker, "markerWidth", 3.0f) : 0, h = marker ? attrFloat(marker, "markerHeight", 3.0f) : 0;
            if (!(w > 0) || !(h > 0)) continue;
            const std::string& orient = attrOf(marker, "orient");
            const bool reverse = orient.find("auto-start-reverse") != std::string::npos;
            float angle = orient.find("auto") != std::string::npos ? autoAngleDeg(points[i]) : parseAngleDeg(orient);
            if (reverse && role == 0) angle += 180.0f;
            const gfx::Matrix content = viewportMatrix(w, h, attrOf(marker, "viewBox"), attrOf(marker, "preserveAspectRatio"));
            const gfx::Point ref = content.map(gfx::Point{attrFloat(marker, "refX"), attrFloat(marker, "refY")});
            gfx::Matrix place = m * gfx::Matrix::translate(points[i].p.x, points[i].p.y) *
                                gfx::Matrix::rotate(angle * 0.017453292519943295f);
            if (attrOf(marker, "markerUnits") != "userSpaceOnUse") place = place * gfx::Matrix::scale(strokeW, strokeW);
            place = place * gfx::Matrix::translate(-ref.x, -ref.y);
            Extent drawn = children(marker, place * content, {true, true, true, parts_.clipped});
            const std::string overflow = styleOr(marker, "overflow", "hidden");
            if (overflow != "visible" && overflow != "auto") {
                Extent window;
                window.add(place.map(gfx::Rect{0, 0, w, h}));
                drawn.cut(window);
            }
            out.add(drawn);
        }
        --ctx_.depth;
    }

    // Cut `box`, of el under `m`, to the box of el's clip path.
    void clip(const dom::Element* el, const gfx::Matrix& m, Extent& box) {
        const std::string value = styleOr(el, "clip-path", "none");
        if (value.empty() || value == "none") return;
        Extent left;
        if (value.rfind("url(", 0) != 0) {
            const gfx::Rect area = svgObjectBounds(ctx_, el);
            CssShape shape;
            if (!parseCssShape(value, area.width(), area.height(), styleFloat(el, "font-size", 16.0f), shape)) return;
            const std::optional<gfx::Path> path = gfx::parseSvgPath(shape.path);
            if (path && !path->empty()) left.add(path->transformed(m * gfx::Matrix::translate(area.left, area.top)).bounds());
            box.cut(left);
            return;
        }
        const dom::Element* clip = findById(ctx_.root, urlRef(value));
        if (!clip || lower(clip->tagName()) != "clippath" || ctx_.depth >= SvgPaintCtx::kMaxDepth) return;
        gfx::Matrix at = m * ownTransform(clip, "clippath");
        if (attrOf(clip, "clipPathUnits") == "objectBoundingBox") {
            const gfx::Rect area = svgObjectBounds(ctx_, el);
            at = at * gfx::Matrix{area.width(), 0, 0, area.height(), area.left, area.top};
        }
        ++ctx_.depth;
        left = children(clip, at, {true, false, false, true});
        --ctx_.depth;
        box.cut(left);
    }
};

}  // namespace

gfx::Rect svgPaintedBounds(const SvgPaintCtx& ctx, const dom::Element* el) {
    Measure measure(ctx);
    const Extent all = measure.of(el, gfx::Matrix{}, {true, true, true, false});
    if (!all.any) return {};
    const float hang = measure.filteredWithin(el) ? std::max(ctx.vpW, ctx.vpH)
                                                  : std::max(styleFloat(el, "font-size", 16.0f), all.r.height() * 0.25f);
    return all.r.outset(hang, hang);
}

bool svgElementBBox(const dom::Element* el, const SvgBoxParts& parts, float out[4], render::Renderer* renderer) {
    if (!el) return false;
    const dom::Element* root = nullptr;
    for (const dom::Element* p = el; p; p = p->parentElement())
        if (p->ns() == dom::Element::Namespace::SVG && lower(p->tagName()) == "svg") root = p;
    if (!root) return false;
    out[0] = out[1] = out[2] = out[3] = 0;
    if (styleOr(el, "display", "inline") == "none") return true;
    const auto& box = root->layoutBox().contentRect;
    const SvgPassScope pass(root, box.width, box.height, renderer);
    gfx::Matrix screen;   // for strokes that do not scale
    if (double c[6]; (parts.stroke || parts.markers) && svgElementCTM(el, true, c))
        screen = {float(c[0]), float(c[1]), float(c[2]), float(c[3]), float(c[4]), float(c[5])};
    const Extent all = Measure(root, parts, renderer, screen).of(el, gfx::Matrix{}, parts);
    if (!all.any) return true;
    out[0] = all.r.left;
    out[1] = all.r.top;
    out[2] = all.r.width();
    out[3] = all.r.height();
    return true;
}

}  // namespace bro::layout
