#include "layout/svg_geometry.h"
#include "layout/svg_common.h"
#include "layout/svg_text.h"
#include "dom/element.h"

#include "gfx/path.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

namespace bro::layout {

// Shared SVG parsing helpers (transform/viewBox/attr/shape) live in svg_common.
using svgcommon::lower;
using svgcommon::attrOf;
using svgcommon::attrFloat;
using svgcommon::attrLength;
using svgcommon::parseNumberList;
using svgcommon::isNonRendered;
using svgcommon::parseTransformList;
using svgcommon::viewportMatrix;
using svgcommon::ownTransform;
using svgcommon::findById;

namespace {

// Min/max join that keeps degenerate (zero-width/height) geometry such as
// horizontal/vertical lines — Rect::join discards "empty" rects, which
// would drop them.
struct FillBounds {
    bool valid = false;
    float l = 0, t = 0, r = 0, b = 0;
    void join(float x0, float y0, float x1, float y1) {
        if (!valid) { l = x0; t = y0; r = x1; b = y1; valid = true; return; }
        l = std::min(l, x0); t = std::min(t, y0);
        r = std::max(r, x1); b = std::max(b, y1);
    }
    void joinRect(const gfx::Rect& rc) { join(rc.left, rc.top, rc.right, rc.bottom); }
};

// Fill (object) bounding box of `el` in its own user space — geometry only,
// no stroke, and NOT including el's own `transform` attribute (the caller
// applies that when mapping into the parent's space). Returns false when the
// element has no geometry (empty container, unresolved <use>, <text> without
// metrics, non-rendered element).
bool localFillBoundsImpl(const dom::Element* el, const dom::Element* idScope,
                         SvgTextMeasurer* meas, FillBounds& out, int depth,
                         std::vector<const dom::Element*>& activeUse, int& visited,
                         float vpW, float vpH) {
    constexpr int kMaxVisits = 1 << 18;   // what uses of uses may multiply to
    if (!el || depth > 12 || visited >= kMaxVisits) return false;
    if (!activeUse.empty()) ++visited;
    std::string tag = lower(el->tagName());
    if (isNonRendered(tag)) return false;

    if (tag == "text" || tag == "tspan" || tag == "textpath") {
        if (!meas) return false;   // no font backend → no measurable box
        gfx::Rect tb;
        if (!svgTextElementBounds(el, *meas, tb)) return false;
        out.joinRect(tb);
        return true;
    }
    if (tag == "rect" || tag == "image" || tag == "foreignobject") {
        float w = attrLength(el, "width", vpW), h = attrLength(el, "height", vpH);
        float x = attrLength(el, "x", vpW), y = attrLength(el, "y", vpH);
        // One with no width or height is not drawn, and has no box.
        if (!std::isfinite(w) || !std::isfinite(h) || !std::isfinite(x) || !std::isfinite(y) || w <= 0 || h <= 0)
            return false;
        out.join(x, y, x + w, y + h);
        return true;
    }
    if (tag == "circle") {
        float vpDiag = (vpW > 0.0f && vpH > 0.0f) ? (std::hypot(vpW, vpH) * 0.70710678f) : 0.0f;
        float r = attrLength(el, "r", vpDiag);
        float cx = attrLength(el, "cx", vpW), cy = attrLength(el, "cy", vpH);
        if (!std::isfinite(r) || !std::isfinite(cx) || !std::isfinite(cy) || r <= 0) return false;
        out.join(cx - r, cy - r, cx + r, cy + r);
        return true;
    }
    if (tag == "ellipse") {
        float rx = attrLength(el, "rx", vpW, -1.0f), ry = attrLength(el, "ry", vpH, -1.0f);
        if (rx < 0) rx = ry; // rx="auto" tracks ry and vice versa
        if (ry < 0) ry = rx;
        float cx = attrLength(el, "cx", vpW), cy = attrLength(el, "cy", vpH);
        if (!std::isfinite(rx) || !std::isfinite(ry) || !std::isfinite(cx) || !std::isfinite(cy) || rx <= 0 || ry <= 0)
            return false;
        out.join(cx - rx, cy - ry, cx + rx, cy + ry);
        return true;
    }
    if (tag == "line") {
        float x1 = attrLength(el, "x1", vpW), y1 = attrLength(el, "y1", vpH);
        float x2 = attrLength(el, "x2", vpW), y2 = attrLength(el, "y2", vpH);
        if (!std::isfinite(x1) || !std::isfinite(y1) || !std::isfinite(x2) || !std::isfinite(y2)) return false;
        out.join(std::min(x1, x2), std::min(y1, y2), std::max(x1, x2), std::max(y1, y2));
        return true;
    }
    if (tag == "polyline" || tag == "polygon") {
        std::vector<float> pts = parseNumberList(attrOf(el, "points"));
        if (pts.size() < 2) return false;
        for (size_t i = 0; i + 1 < pts.size(); i += 2) {
            if (!std::isfinite(pts[i]) || !std::isfinite(pts[i + 1])) continue;
            out.join(pts[i], pts[i + 1], pts[i], pts[i + 1]);
        }
        return true;
    }
    if (tag == "path") {
        const std::string d = svgcommon::shapeToPathData(el, vpW, vpH);
        if (d.empty()) return false;
        const std::optional<gfx::Path> path = gfx::parseSvgPath(d);
        if (!path || path->empty()) return false;
        out.joinRect(path->bounds());
        return true;
    }
    if (tag == "use") {
        std::string href = attrOf(el, "href");
        if (href.empty()) href = attrOf(el, "xlink:href");
        if (href.size() < 2 || href[0] != '#') return false;
        const dom::Element* target = findById(idScope, href.substr(1));
        if (!target || target == el) return false;
        if (std::find(activeUse.begin(), activeUse.end(), el) != activeUse.end() ||
            std::find(activeUse.begin(), activeUse.end(), target) != activeUse.end())
            return false;
        activeUse.push_back(el);
        struct PopGuard {
            std::vector<const dom::Element*>& s;
            ~PopGuard() { s.pop_back(); }
        } pop{activeUse};
        std::string ttag = lower(target->tagName());
        if (ttag == "symbol" || ttag == "svg") {
            FillBounds cb;
            bool any = false;
            for (const dom::Element* child : target->children()) {
                std::string ctag = lower(child->tagName());
                if (isNonRendered(ctag)) continue;
                FillBounds c1;
                if (!localFillBoundsImpl(child, idScope, meas, c1, depth + 1, activeUse, visited, vpW, vpH)) continue;
                gfx::Rect mapped = ownTransform(child, ctag)
                                    .map(gfx::Rect{c1.l, c1.t, c1.r, c1.b});
                cb.joinRect(mapped);
                any = true;
            }
            if (!any) return false;
            float uw = attrFloat(el, "width", -1.0f);
            float uh = attrFloat(el, "height", -1.0f);
            const std::string& vb = attrOf(target, "viewBox");
            gfx::Matrix m;
            if (uw > 0 && uh > 0 && !vb.empty())
                m = viewportMatrix(uw, uh, vb, attrOf(target, "preserveAspectRatio"));
            m = gfx::Matrix::translate(attrFloat(el, "x"), attrFloat(el, "y")) * m;
            out.joinRect(m.map(gfx::Rect{cb.l, cb.t, cb.r, cb.b}));
            return true;
        }
        FillBounds tb;
        if (!localFillBoundsImpl(target, idScope, meas, tb, depth + 1, activeUse, visited, vpW, vpH)) return false;
        gfx::Matrix m = ownTransform(target, ttag);
        m = gfx::Matrix::translate(attrFloat(el, "x"), attrFloat(el, "y")) * m;
        gfx::Rect mapped = m.map(gfx::Rect{tb.l, tb.t, tb.r, tb.b});
        out.joinRect(mapped);
        return true;
    }
    if (tag == "g" || tag == "a" || tag == "svg" || tag == "switch") {
        bool any = false;
        for (const dom::Element* child : el->children()) {
            std::string ctag = lower(child->tagName());
            if (isNonRendered(ctag)) continue;
            auto& cs = child->computedStyle();
            auto it = cs.find("display");
            if (it != cs.end() && it->second == "none") continue;
            FillBounds cb;
            if (!localFillBoundsImpl(child, idScope, meas, cb, depth, activeUse, visited, vpW, vpH)) continue;
            gfx::Rect mapped = ownTransform(child, ctag)
                                .map(gfx::Rect{cb.l, cb.t, cb.r, cb.b});
            out.joinRect(mapped);
            any = true;
        }
        return any;
    }
    // Unknown elements have no box.
    return false;
}

bool localFillBounds(const dom::Element* el, const dom::Element* idScope,
                     SvgTextMeasurer* meas, FillBounds& out, int depth) {
    float vpW = 0.0f, vpH = 0.0f;
    if (idScope) {
        auto& sb = idScope->layoutBox();
        vpW = sb.contentRect.width;
        vpH = sb.contentRect.height;
        std::vector<float> vb = parseNumberList(attrOf(idScope, "viewBox"));
        if (vb.size() == 4 && vb[2] > 0 && vb[3] > 0) { vpW = vb[2]; vpH = vb[3]; }
    }
    std::vector<const dom::Element*> activeUse;
    int visited = 0;
    return localFillBoundsImpl(el, idScope, meas, out, depth, activeUse, visited, vpW, vpH);
}

} // namespace

bool svgChildBoundingClientRect(const dom::Element* el, dom::AbsoluteRect& out,
                                render::Renderer* renderer) {
    if (!el) return false;

    // Outermost <svg> ancestor: the CSS-laid-out replaced element whose
    // content box is the SVG viewport. No <svg> ancestor (including when el
    // itself is that root) → not an SVG child, use the layout-box path.
    const dom::Element* svgRoot = nullptr;
    for (const dom::Element* p = el->parentElement(); p; p = p->parentElement())
        if (lower(p->tagName()) == "svg") svgRoot = p;
    if (!svgRoot) return false;

    out = {};

    // Non-rendered elements/subtrees and display:none report all-zeros.
    for (const dom::Element* p = el; p != svgRoot; p = p->parentElement()) {
        if (isNonRendered(lower(p->tagName()))) return true;
        auto& cs = p->computedStyle();
        auto it = cs.find("display");
        if (it != cs.end() && it->second == "none") return true;
    }
    {
        auto& cs = svgRoot->computedStyle();
        auto it = cs.find("display");
        if (it != cs.end() && it->second == "none") return true;
    }

    auto& box = svgRoot->layoutBox();
    const svgcommon::SvgPassScope pass(svgRoot, box.contentRect.width, box.contentRect.height, renderer);
    RendererTextMeasurer meas(renderer);
    FillBounds fb;
    if (!localFillBounds(el, svgRoot, &meas, fb, 0)) return true; // no geometry → zeros

    // CTM: viewport(viewBox) ∘ ancestor transforms ∘ el's own transform.
    gfx::Matrix ctm = viewportMatrix(box.contentRect.width, box.contentRect.height,
                                  attrOf(svgRoot, "viewBox"),
                                  attrOf(svgRoot, "preserveAspectRatio"));
    std::vector<const dom::Element*> chain;
    for (const dom::Element* p = el; p != svgRoot; p = p->parentElement())
        chain.push_back(p);
    for (auto it = chain.rbegin(); it != chain.rend(); ++it)
        ctm = ctm * ownTransform(*it, lower((*it)->tagName()));

    gfx::Rect mapped = ctm.map(gfx::Rect{fb.l, fb.t, fb.r, fb.b});

    // Offset by the svg's content-box position and project through any CSS
    // transforms on its ancestor chain.
    dom::AbsoluteFrame frame = dom::computeAbsoluteFrame(svgRoot);
    out = dom::projectRectThroughAncestors(svgRoot,
                                           frame.ox + mapped.left,
                                           frame.oy + mapped.top,
                                           mapped.width(), mapped.height());
    return true;
}

} // namespace bro::layout

namespace bro::layout {

namespace {

// The outermost <svg> at or above `el`, or null.
const dom::Element* outermostSvg(const dom::Element* el) {
    const dom::Element* root = nullptr;
    for (const dom::Element* p = el; p; p = p->parentElement())
        if (p->ns() == dom::Element::Namespace::SVG && lower(p->tagName()) == "svg") root = p;
    return root;
}

}  // namespace

bool svgElementBBox(const dom::Element* el, float out[4], render::Renderer* renderer) {
    if (!el) return false;
    const dom::Element* svgRoot = outermostSvg(el);
    if (!svgRoot) return false;
    out[0] = out[1] = out[2] = out[3] = 0;
    // Not of what it is in: a shape in <defs> or an undisplayed group has one.
    const auto& style = el->computedStyle();
    if (const auto it = style.find("display"); it != style.end() && it->second == "none") return true;
    RendererTextMeasurer meas(renderer);
    FillBounds fb;
    if (!localFillBounds(el, svgRoot, &meas, fb, 0)) return true;
    out[0] = fb.l;
    out[1] = fb.t;
    out[2] = fb.r - fb.l;
    out[3] = fb.b - fb.t;
    return true;
}

bool svgElementPath(const dom::Element* el, gfx::Path& out) {
    // Percentages are of the nearest <svg>'s viewBox, or its box.
    float vpW = 0, vpH = 0;
    svgcommon::viewportOf(el, vpW, vpH);
    const std::string d = svgcommon::shapeToPathData(el, vpW, vpH);
    if (d.empty()) return false;
    std::optional<gfx::Path> p = gfx::parseSvgPath(d);
    if (!p) return false;
    out = std::move(*p);
    return true;
}

bool svgElementCTM(const dom::Element* el, bool screen, double out[6]) {
    if (!el) return false;
    const dom::Element* svgRoot = outermostSvg(el);
    if (!svgRoot) return false;
    auto& box = svgRoot->layoutBox();
    gfx::Matrix ctm = viewportMatrix(box.contentRect.width, box.contentRect.height,
                                  attrOf(svgRoot, "viewBox"), attrOf(svgRoot, "preserveAspectRatio"));
    std::vector<const dom::Element*> chain;
    for (const dom::Element* p = el; p && p != svgRoot; p = p->parentElement()) chain.push_back(p);
    for (auto it = chain.rbegin(); it != chain.rend(); ++it)
        ctm = ctm * ownTransform(*it, lower((*it)->tagName()));
    if (screen) {
        dom::AbsoluteFrame frame = dom::computeAbsoluteFrame(svgRoot);
        ctm = gfx::Matrix::translate(frame.ox, frame.oy) * ctm;
        // CSS transforms on the svg itself and on what it is in.
        if (frame.hasTransform) {
            ctm = gfx::Matrix::from4x4(frame.transform.m) * ctm;
            ctm.g = ctm.h = 0;
            ctm.i = 1;
        }
    }
    out[0] = ctm.a;
    out[1] = ctm.b;
    out[2] = ctm.c;
    out[3] = ctm.d;
    out[4] = ctm.e;
    out[5] = ctm.f;
    return true;
}

} // namespace bro::layout
