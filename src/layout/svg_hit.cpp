#include "layout/svg_hit.h"

#include "dom/element.h"
#include "dom/element_geometry.h"
#include "gfx/path.h"
#include "layout/box.h"
#include "layout/css_shape.h"
#include "layout/image_map.h"
#include "layout/layout_node_adapter.h"
#include "layout/shaped_text_metrics.h"
#include "layout/svg_common.h"
#include "layout/svg_geometry.h"
#include "layout/svg_paint_internal.h"
#include "layout/svg_text.h"

#include <algorithm>
#include <cmath>
#include <optional>
#include <string>
#include <vector>

namespace bro::layout {
namespace {

using namespace svgcommon;

// Which parts of a shape take the pointer (SVG 2 §15.6).
struct Takes { bool fill, stroke; };

bool visible(const dom::Element* el) { return styleOr(el, "visibility", "visible") == "visible"; }

Takes takes(const dom::Element* el) {
    const std::string v = styleOr(el, "pointer-events", "auto");
    if (v == "none") return {false, false};
    if (v == "all") return {true, true};
    if (v == "fill") return {true, false};
    if (v == "stroke") return {false, true};
    if (!visible(el) && v != "painted") return {false, false};
    if (v == "visible") return {true, true};
    if (v == "visibleFill" || v == "visiblefill") return {true, false};
    if (v == "visibleStroke" || v == "visiblestroke") return {false, true};
    return {styleOr(el, "fill", "black") != "none", styleOr(el, "stroke", "none") != "none"};
}

// A picture has no fill to be without.
bool pictureTakes(const dom::Element* el) {
    const std::string v = styleOr(el, "pointer-events", "auto");
    if (v == "none") return false;
    return visible(el) || v == "all" || v == "painted" || v == "fill" || v == "stroke";
}

// One question of an <svg>: what is topmost at a point. It walks as the paint
// does (svg_paint.cpp), the last drawn first.
class Hitter {
public:
    Hitter(const dom::Element* root, float w, float h, gfx::Point at, render::Renderer* renderer) : at_(at) {
        ctx_.r = renderer;
        ctx_.root = root;
        setViewport(root, w, h);
    }

    // `parent` maps the parent's user space to where the point is.
    const dom::Element* node(const dom::Element* el, const gfx::Matrix& parent) {
        const std::string tag = lower(el->tagName());
        if (isNonRendered(tag) || styleOr(el, "display", "inline") == "none" || !conditionsHold(el)) return nullptr;
        if (!ctx_.activeUse.empty() && ++ctx_.visited > SvgPaintCtx::kMaxVisits) return nullptr;
        const gfx::Matrix m = parent * ownTransform(el, tag);
        gfx::Point p;
        if (!back(m, at_, p) || !clipHas(el, p)) return nullptr;
        if (const dom::Element* hit = content(el, tag, m, p)) return hit;
        return styleOr(el, "pointer-events", "auto") == "bounding-box" && svgObjectBounds(ctx_, el).contains(p.x, p.y)
                   ? el : nullptr;
    }

private:
    SvgPaintCtx ctx_;
    gfx::Point at_;
    int clips_ = 0;   // clip paths within clip paths

    static bool back(const gfx::Matrix& m, gfx::Point at, gfx::Point& p) {
        bool ok = false;
        p = m.inverse(&ok).map(at);
        return ok;
    }
    void setViewport(const dom::Element* el, float w, float h) {
        ctx_.vpW = w;
        ctx_.vpH = h;
        const std::vector<float> vb = parseNumberList(attrOf(el, "viewBox"));
        if (vb.size() == 4 && vb[2] > 0 && vb[3] > 0) { ctx_.vpW = vb[2]; ctx_.vpH = vb[3]; }
    }
    const dom::Element* children(const dom::Element* el, const gfx::Matrix& m) {
        const auto kids = el->children();
        for (size_t i = kids.size(); i-- > 0;)
            if (const dom::Element* hit = node(kids[i], m)) return hit;
        return nullptr;
    }
    static bool cutOff(const dom::Element* el) {
        const std::string v = styleOr(el, "overflow", "hidden");
        return v != "visible" && v != "auto";
    }

    const dom::Element* content(const dom::Element* el, const std::string& tag, const gfx::Matrix& m, gfx::Point p) {
        if (tag == "g" || tag == "a") return children(el, m);
        if (tag == "switch") {
            for (const dom::Element* c : el->children())
                if (!isNonRendered(lower(c->tagName())) && conditionsHold(c)) return node(c, m);
            return nullptr;
        }
        if (tag == "svg") return nested(el, m, p);
        if (tag == "use") return use(el, m, p) ? el : nullptr;   // what it shows is not in the document
        if (tag == "text") return text(el, p);
        if (tag == "image") return pictureTakes(el) && svgObjectBounds(ctx_, el).contains(p.x, p.y) ? el : nullptr;
        if (tag == "foreignobject") return foreign(el, p);
        return shape(el, m, p);
    }

    const dom::Element* nested(const dom::Element* el, const gfx::Matrix& m, gfx::Point p) {
        float w = 0, h = 0;
        innerViewport(el, w, h);
        if (!(w > 0) || !(h > 0)) return nullptr;
        if (cutOff(el)) {
            const gfx::Matrix view = viewportMatrix(w, h, attrOf(el, "viewBox"), attrOf(el, "preserveAspectRatio"));
            const gfx::Point q = view.map(p);
            if (!gfx::Rect{0, 0, w, h}.contains(q.x, q.y)) return nullptr;
        }
        const float wasW = ctx_.vpW, wasH = ctx_.vpH;
        setViewport(el, w, h);
        const dom::Element* hit = children(el, m);
        ctx_.vpW = wasW;
        ctx_.vpH = wasH;
        return hit;
    }

    bool use(const dom::Element* el, const gfx::Matrix& m, gfx::Point p) {
        const dom::Element* target = hrefTarget(el, ctx_.root);
        auto& active = ctx_.activeUse;
        if (!target || active.size() >= static_cast<size_t>(SvgPaintCtx::kMaxDepth) ||
            std::find(active.begin(), active.end(), el) != active.end() ||
            std::find(active.begin(), active.end(), target) != active.end())
            return false;
        const float x = attrLength(el, "x", ctx_.vpW), y = attrLength(el, "y", ctx_.vpH);
        const bool symbol = lower(target->tagName()) == "symbol";
        gfx::Matrix place = m * gfx::Matrix::translate(x, y);
        const float wasW = ctx_.vpW, wasH = ctx_.vpH;
        float w = 0, h = 0;
        if (symbol) {
            w = attrLength(el, "width", wasW, attrLength(target, "width", wasW, wasW));
            h = attrLength(el, "height", wasH, attrLength(target, "height", wasH, wasH));
            if (!(w > 0) || !(h > 0)) return false;
            if (cutOff(target) && !gfx::Rect::xywh(x, y, w, h).contains(p.x, p.y)) return false;
            place = place * viewportMatrix(w, h, attrOf(target, "viewBox"), attrOf(target, "preserveAspectRatio"));
        }
        active.push_back(el);
        const UseInstanceScope instance(target, el);
        if (symbol) setViewport(target, w, h);
        const bool hit = (symbol ? children(target, place) : node(target, place)) != nullptr;
        ctx_.vpW = wasW;
        ctx_.vpH = wasH;
        active.pop_back();
        return hit;
    }

    const dom::Element* shape(const dom::Element* el, const gfx::Matrix& m, gfx::Point p) {
        const Takes t = takes(el);
        if (!t.fill && !t.stroke) return nullptr;
        const std::string d = shapeToPathData(el, ctx_.vpW, ctx_.vpH);
        if (d.empty()) return nullptr;
        std::optional<gfx::Path> path = gfx::parseSvgPath(d);
        if (!path) return nullptr;
        if (styleOr(el, "fill-rule", "nonzero") == "evenodd") path->rule = gfx::FillRule::EvenOdd;
        if (t.fill && path->contains(p)) return el;
        if (!t.stroke) return nullptr;
        const gfx::Stroke s = strokeOf(el, ctx_.diag(), &*path);
        if (!(s.width > 0)) return nullptr;
        if (styleOr(el, "vector-effect", "none") == "non-scaling-stroke")   // its width is in the page's px
            return gfx::strokeOutline(path->transformed(m), s).contains(at_) ? el : nullptr;
        const float reach = s.width * 0.5f * std::max(1.5f, s.miterLimit);
        if (!path->controlBounds().outset(reach, reach).contains(p.x, p.y)) return nullptr;
        return gfx::strokeOutline(*path, s).contains(p) ? el : nullptr;
    }

    // Text is hit on the cells of its characters, and is the element whose
    // characters they are.
    const dom::Element* text(const dom::Element* el, gfx::Point p, bool forClip = false) {
        if (!ctx_.r) return nullptr;
        RendererTextMeasurer meas(ctx_.r);
        const std::vector<SvgTextRun> runs = layoutSvgText(el, meas);
        std::vector<SvgCharBox> chars;
        for (size_t i = runs.size(); i-- > 0;) {
            const SvgTextRun& run = runs[i];
            if (!run.styleEl) continue;
            if (!forClip) {
                const Takes t = takes(run.styleEl);
                if (!t.fill && !t.stroke) continue;
            }
            if (run.pathD.empty()) {
                gfx::Point q;
                if (!back(svgRunMatrix(run), p, q)) continue;
                const float width = run.scaleX != 0 ? run.width / run.scaleX : run.width;
                if (gfx::Rect{run.x, run.baseline - run.ascent, run.x + width, run.baseline + run.descent}.contains(q.x, q.y))
                    return run.styleEl;
                continue;
            }
            if (chars.empty()) chars = svgTextChars(el, meas);
            for (size_t k = run.firstChar; k < std::min(run.firstChar + run.chars, chars.size()); ++k)
                if (chars[k].extent.contains(p.x, p.y)) return run.styleEl;
        }
        return nullptr;
    }

    // The HTML in it, laid out as it is painted.
    const dom::Element* foreign(const dom::Element* el, gfx::Point p) {
        const gfx::Rect box = svgObjectBounds(ctx_, el);
        if (!box.contains(p.x, p.y)) return nullptr;
        if (ctx_.r && !el->children().empty()) {
            ShapedTextMetrics metrics(ctx_.r);
            const auto tree = LayoutNodeAdapter::buildTree(const_cast<dom::Element*>(el));
            htmlayout::layout::Viewport vp{box.width(), box.height()};
            htmlayout::layout::layoutTree(tree.get(), vp, metrics);
            const dom::Element* hit =
                LayoutNodeAdapter::elementFor(htmlayout::layout::hitTestSubtree(tree.get(), p.x - box.left, p.y - box.top));
            if (hit && hit != el) return hit;
        }
        return pictureTakes(el) ? el : nullptr;
    }

    // ---- clip paths ----

    const dom::Element* clipOf(const dom::Element* el) const {
        const std::string ref = urlRef(styleOr(el, "clip-path", "none"));
        const dom::Element* clip = ref.empty() ? nullptr : findById(ctx_.root, ref);
        return clip && lower(clip->tagName()) == "clippath" ? clip : nullptr;
    }

    // Whether el's clip-path leaves `p`, in el's user space.
    bool clipHas(const dom::Element* el, gfx::Point p) {
        const std::string value = styleOr(el, "clip-path", "none");
        if (value.empty() || value == "none" || clips_ > 8) return true;
        ++clips_;
        const bool has = value.rfind("url(", 0) == 0 ? clipPathHas(el, clipOf(el), p) : clipShapeHas(el, value, p);
        --clips_;
        return has;
    }
    bool clipShapeHas(const dom::Element* el, const std::string& value, gfx::Point p) {
        const auto names = [&](const char* k) { return value.find(k) != std::string::npos; };
        gfx::Rect box{0, 0, ctx_.vpW, ctx_.vpH};
        if (!names("view-box")) {
            box = svgObjectBounds(ctx_, el);
            if (!names("fill-box") && !names("content-box") && !names("padding-box") && styleOr(el, "stroke", "none") != "none") {
                const float half = styleLength(el, "stroke-width", ctx_.diag(), 1.0f) * 0.5f;
                box = box.outset(half, half);
            }
        }
        CssShape shape;
        if (!parseCssShape(value, box.width(), box.height(), styleFloat(el, "font-size", 16.0f), shape)) return true;
        std::optional<gfx::Path> path = gfx::parseSvgPath(shape.path);
        if (!path) return false;
        if (shape.rule == render::PathFillRule::EvenOdd) path->rule = gfx::FillRule::EvenOdd;
        return path->contains({p.x - box.left, p.y - box.top});
    }
    bool clipPathHas(const dom::Element* el, const dom::Element* clip, gfx::Point p) {
        if (!clip) return true;
        const dom::Element* own = clipOf(clip);   // a clip can be clipped itself
        if (own && own != clip && clips_ <= 8) {
            ++clips_;
            const bool has = clipPathHas(el, own, p);
            --clips_;
            if (!has) return false;
        }
        gfx::Matrix m = ownTransform(clip, "clippath");
        if (attrOf(clip, "clipPathUnits") == "objectBoundingBox") {
            const gfx::Rect b = svgObjectBounds(ctx_, el);
            m = m * gfx::Matrix{b.width(), 0, 0, b.height(), b.left, b.top};
        }
        gfx::Point q;
        if (!back(m, p, q)) return false;
        for (const dom::Element* c : clip->children())
            if (clipChildHas(c, q, 0)) return true;
        return false;
    }
    bool clipChildHas(const dom::Element* c, gfx::Point outer, int depth) {
        if (depth > 4 || styleOr(c, "display", "inline") == "none" || !visible(c)) return false;
        const std::string tag = lower(c->tagName());
        gfx::Point p;
        if (!back(ownTransform(c, tag), outer, p) || !clipHas(c, p)) return false;
        if (tag == "use") {
            const dom::Element* target = hrefTarget(c, ctx_.root);
            if (!target) return false;
            const UseInstanceScope instance(target, c);
            return clipChildHas(target, p - gfx::Point{attrLength(c, "x", ctx_.vpW), attrLength(c, "y", ctx_.vpH)}, depth + 1);
        }
        if (tag == "text") return text(c, p, /*forClip=*/true) != nullptr;
        std::optional<gfx::Path> path = gfx::parseSvgPath(shapeToPathData(c, ctx_.vpW, ctx_.vpH));
        if (!path) return false;
        if (styleOr(c, "clip-rule", "nonzero") == "evenodd") path->rule = gfx::FillRule::EvenOdd;
        return path->contains(p);
    }
};

// Whether some of the line from a to b is within `r`, more than on its edge.
bool lineMeets(gfx::Point a, gfx::Point b, const gfx::Rect& r) {
    float from = 0, to = 1;
    const auto side = [&](float p, float d, float lo, float hi) {
        if (d == 0) return p > lo && p < hi;
        const float t0 = (lo - p) / d, t1 = (hi - p) / d;
        from = std::max(from, std::min(t0, t1));
        to = std::min(to, std::max(t0, t1));
        return from < to;
    };
    return side(a.x, b.x - a.x, r.left, r.right) && side(a.y, b.y - a.y, r.top, r.bottom);
}

// Whether what `path` fills, mapped by `m`, is anywhere within `r`: an edge of
// it is, or all of `r` is inside.
bool fillMeets(const gfx::Path& path, const gfx::Matrix& m, const gfx::Rect& r) {
    for (const gfx::Polyline& line : gfx::flatten(path, m, 0.1f))
        for (size_t i = 0, n = line.points.size(); i < n; ++i)
            if (lineMeets(line.points[i], line.points[(i + 1) % n], r)) return true;
    return path.transformed(m).contains({(r.left + r.right) * 0.5f, (r.top + r.bottom) * 0.5f});
}

bool isShape(const std::string& tag) {
    return tag == "path" || tag == "rect" || tag == "circle" || tag == "ellipse" || tag == "line" || tag == "polyline" ||
           tag == "polygon";
}
bool isGraphic(const std::string& tag) { return isShape(tag) || tag == "text" || tag == "image" || tag == "use"; }

// Which graphics elements a rectangle meets, or has all of within it.
class Overlap {
public:
    Overlap(const dom::Element* root, const gfx::Rect& area, bool enclosed, render::Renderer* renderer)
        : area_(area), enclosed_(enclosed) {
        ctx_.r = renderer;
        ctx_.root = root;
    }

    // `m` is changed from the parent's user space to el's. False when nothing
    // of el is drawn, or its clip path leaves nothing in the area.
    bool enter(const dom::Element* el, gfx::Matrix& m) {
        const std::string tag = lower(el->tagName());
        if (isNonRendered(tag) || styleOr(el, "display", "inline") == "none" || !conditionsHold(el)) return false;
        m = m * ownTransform(el, tag);
        return enclosed_ || clipMeets(el, m);
    }

    void list(const dom::Element* parent, const gfx::Matrix& at, std::vector<dom::Element*>& out) {
        const bool first = lower(parent->tagName()) == "switch";
        for (const dom::Element* c : parent->children()) {
            gfx::Matrix m = at;
            if (!enter(c, m)) continue;
            if (!isGraphic(lower(c->tagName()))) list(c, m, out);
            else if (graphic(c, m)) out.push_back(const_cast<dom::Element*>(c));
            if (first) break;
        }
    }

    // A graphics element, or every one in a container and at least one.
    bool all(const dom::Element* el, const gfx::Matrix& m, bool& any) {
        if (isGraphic(lower(el->tagName()))) {
            any = true;
            return graphic(el, m);
        }
        for (const dom::Element* c : el->children()) {
            gfx::Matrix own = m;
            const std::string tag = lower(c->tagName());
            if (isNonRendered(tag) || (!isGraphic(tag) && c->children().empty())) continue;
            if (!enter(c, own) || !all(c, own, any)) return false;
        }
        return any;
    }

private:
    SvgPaintCtx ctx_;
    gfx::Rect area_;
    bool enclosed_;

    bool boxMeets(const gfx::Rect& box, const gfx::Matrix& m) const {
        gfx::Path path;
        path.addRect(box);
        return !box.empty() && fillMeets(path, m, area_);
    }

    bool graphic(const dom::Element* el, const gfx::Matrix& m) {
        viewportOf(el, ctx_.vpW, ctx_.vpH);
        const std::string tag = lower(el->tagName());
        if (styleOr(el, "pointer-events", "auto") == "none") return false;
        if (enclosed_) {
            if (tag != "use" && !pictureTakes(el)) return false;
            const gfx::Rect b = m.map(svgObjectBounds(ctx_, el));
            return (b.right > b.left || b.bottom > b.top) && b.left >= area_.left && b.top >= area_.top &&
                   b.right <= area_.right && b.bottom <= area_.bottom;
        }
        if (tag == "use") return use(el, m);
        if (tag == "image") return pictureTakes(el) && boxMeets(svgObjectBounds(ctx_, el), m);
        if (tag == "text") return text(el, m);
        const Takes t = takes(el);
        if (!t.fill && !t.stroke) return false;
        std::optional<gfx::Path> path = gfx::parseSvgPath(shapeToPathData(el, ctx_.vpW, ctx_.vpH));
        if (!path || path->empty()) return false;
        if (styleOr(el, "fill-rule", "nonzero") == "evenodd") path->rule = gfx::FillRule::EvenOdd;
        if (t.fill && fillMeets(*path, m, area_)) return true;
        if (!t.stroke) return false;
        const gfx::Stroke s = strokeOf(el, ctx_.diag(), &*path);
        return s.width > 0 && fillMeets(gfx::strokeOutline(*path, s), m, area_);
    }

    bool text(const dom::Element* el, const gfx::Matrix& m) {
        if (!ctx_.r || !pictureTakes(el)) return false;
        RendererTextMeasurer meas(ctx_.r);
        for (const SvgCharBox& c : svgTextChars(el, meas))
            if (boxMeets(c.extent, m)) return true;
        return false;
    }

    bool use(const dom::Element* el, const gfx::Matrix& m) {
        const dom::Element* target = hrefTarget(el, ctx_.root);
        auto& active = ctx_.activeUse;
        if (!target || active.size() >= static_cast<size_t>(SvgPaintCtx::kMaxDepth) ||
            std::find(active.begin(), active.end(), target) != active.end())
            return false;
        gfx::Matrix place = m * gfx::Matrix::translate(attrLength(el, "x", ctx_.vpW), attrLength(el, "y", ctx_.vpH));
        const bool symbol = lower(target->tagName()) == "symbol";
        if (symbol) {
            const float w = attrLength(el, "width", ctx_.vpW, attrLength(target, "width", ctx_.vpW, ctx_.vpW));
            const float h = attrLength(el, "height", ctx_.vpH, attrLength(target, "height", ctx_.vpH, ctx_.vpH));
            if (!(w > 0) || !(h > 0)) return false;
            place = place * viewportMatrix(w, h, attrOf(target, "viewBox"), attrOf(target, "preserveAspectRatio"));
        }
        active.push_back(target);
        const UseInstanceScope instance(target, el);
        const bool meets = symbol ? anyOf(target, place) : any(target, place);
        active.pop_back();
        return meets;
    }
    bool any(const dom::Element* el, gfx::Matrix m) {
        if (++ctx_.visited > SvgPaintCtx::kMaxVisits || !enter(el, m)) return false;
        return isGraphic(lower(el->tagName())) ? graphic(el, m) : anyOf(el, m);
    }
    bool anyOf(const dom::Element* el, const gfx::Matrix& m) {
        for (const dom::Element* c : el->children())
            if (any(c, m)) return true;
        return false;
    }

    // Whether a shape of el's <clipPath> is in the area too. Text and uses in
    // one, and CSS shapes, count as if they were.
    bool clipMeets(const dom::Element* el, const gfx::Matrix& m) {
        const std::string ref = urlRef(styleOr(el, "clip-path", "none"));
        const dom::Element* clip = ref.empty() ? nullptr : findById(ctx_.root, ref);
        if (!clip || lower(clip->tagName()) != "clippath") return true;
        viewportOf(el, ctx_.vpW, ctx_.vpH);
        gfx::Matrix at = m * ownTransform(clip, "clippath");
        if (attrOf(clip, "clipPathUnits") == "objectBoundingBox") {
            const gfx::Rect b = svgObjectBounds(ctx_, el);
            at = at * gfx::Matrix{b.width(), 0, 0, b.height(), b.left, b.top};
        }
        for (const dom::Element* c : clip->children()) {
            const std::string tag = lower(c->tagName());
            if (tag == "text" || tag == "use") return true;
            if (!isShape(tag) || styleOr(c, "display", "inline") == "none" || !visible(c)) continue;
            std::optional<gfx::Path> path = gfx::parseSvgPath(shapeToPathData(c, ctx_.vpW, ctx_.vpH));
            if (!path) continue;
            if (styleOr(c, "clip-rule", "nonzero") == "evenodd") path->rule = gfx::FillRule::EvenOdd;
            if (fillMeets(*path, at * ownTransform(c, tag), area_)) return true;
        }
        return false;
    }
};

const dom::Element* outermost(const dom::Element* svg) {
    const dom::Element* root = svg;
    for (const dom::Element* p = svg; p; p = p->parentElement())
        if (p->ns() == dom::Element::Namespace::SVG && lower(p->tagName()) == "svg") root = p;
    return root;
}

}  // namespace

std::vector<dom::Element*> svgElementsIn(const dom::Element* svg, const gfx::Rect& area, bool enclosed,
                                         const dom::Element* within, render::Renderer* renderer) {
    std::vector<dom::Element*> out;
    if (!svg || area.empty()) return out;
    const dom::Element* root = outermost(svg);
    const auto& box = root->layoutBox().contentRect;
    const SvgPassScope pass(root, box.width, box.height, renderer);
    Overlap(root, area, enclosed, renderer).list(svg, gfx::Matrix{}, out);
    if (within) {
        std::erase_if(out, [&](const dom::Element* el) {
            const dom::Element* p = el->parentElement();
            while (p && p != within) p = p->parentElement();
            return !p;
        });
    }
    return out;
}

bool svgElementIn(const dom::Element* svg, const dom::Element* el, const gfx::Rect& area, bool enclosed,
                  render::Renderer* renderer) {
    if (!svg || !el || area.empty()) return false;
    std::vector<const dom::Element*> chain;   // el, and up to what is in the svg
    const dom::Element* p = el;
    for (; p && p != svg; p = p->parentElement()) chain.push_back(p);
    if (!p) return false;
    const dom::Element* root = outermost(svg);
    const auto& box = root->layoutBox().contentRect;
    const SvgPassScope pass(root, box.width, box.height, renderer);
    Overlap overlap(root, area, enclosed, renderer);
    gfx::Matrix m;
    for (size_t i = chain.size(); i-- > 0;)
        if (!overlap.enter(chain[i], m)) return false;
    bool any = false;
    return overlap.all(el, m, any);
}

dom::Element* hitElement(htmlayout::layout::LayoutNode* node, float x, float y, float scrollY, render::Renderer* renderer) {
    dom::Element* el = dom::LayoutNodeAdapter::elementFor(node);
    if (el && (el->tagName() == "IMG" || el->tagName() == "img") && el->hasAttribute("usemap")) {
        const dom::AbsoluteRect box = dom::absoluteContentBox(el);
        dom::Element* area = imageMapArea(el, x - box.x, y + scrollY - box.y, box.width, box.height);
        return area ? area : el;
    }
    if (!el || (el->tagName() != "svg" && el->tagName() != "SVG")) return el;
    double m[6];
    if (!svgElementCTM(el, /*screen=*/true, m)) return el;
    const gfx::Matrix view{static_cast<float>(m[0]), static_cast<float>(m[1]), static_cast<float>(m[2]),
                           static_cast<float>(m[3]), static_cast<float>(m[4]), static_cast<float>(m[5])};
    const auto& box = el->layoutBox().contentRect;
    const SvgPassScope pass(el, box.width, box.height, renderer);
    Hitter hitter(el, box.width, box.height, {x, y}, renderer);
    const auto kids = el->children();
    for (size_t i = kids.size(); i-- > 0;)
        if (const dom::Element* hit = hitter.node(kids[i], view)) return const_cast<dom::Element*>(hit);
    return el;
}

} // namespace bro::layout
