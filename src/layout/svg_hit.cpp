#include "layout/svg_hit.h"

#include "dom/element.h"
#include "gfx/path.h"
#include "dom/layout_node_adapter.h"
#include "layout/svg_common.h"
#include "layout/svg_geometry.h"

#include <string>

namespace bro::layout {
namespace {

using namespace svgcommon;

// Which parts of a shape take the pointer (SVG 2 §15.6).
struct Takes { bool fill, stroke; };

Takes takes(const dom::Element* el) {
    const std::string v = styleOr(el, "pointer-events", "auto");
    if (v == "none") return {false, false};
    const bool visible = styleOr(el, "visibility", "visible") == "visible";
    if (v == "all") return {true, true};
    if (v == "fill") return {true, false};
    if (v == "stroke") return {false, true};
    if (!visible && v != "painted") return {false, false};
    if (v == "visible") return {true, true};
    if (v == "visibleFill" || v == "visiblefill") return {true, false};
    if (v == "visibleStroke" || v == "visiblestroke") return {false, true};
    return {styleOr(el, "fill", "black") != "none", styleOr(el, "stroke", "none") != "none"};
}

// `m` maps the parent's user space to where the point is.
const dom::Element* hitNode(const dom::Element* el, const gfx::Matrix& parent, gfx::Point at, int depth) {
    if (depth > 64) return nullptr;
    const std::string tag = lower(el->tagName());
    if (isNonRendered(tag) || styleOr(el, "display", "inline") == "none") return nullptr;
    const gfx::Matrix m = parent * ownTransform(el, tag);
    if (tag == "g" || tag == "a" || tag == "svg" || tag == "switch") {
        const auto kids = el->children();
        for (size_t i = kids.size(); i-- > 0;)
            if (const dom::Element* hit = hitNode(kids[i], m, at, depth + 1)) return hit;
        return nullptr;
    }
    const Takes t = takes(el);
    if (!t.fill && !t.stroke) return nullptr;
    bool ok = false;
    const gfx::Point p = m.inverse(&ok).map(at);
    if (!ok) return nullptr;
    gfx::Path path;
    if (svgElementPath(el, path)) {
        if (styleOr(el, "fill-rule", "nonzero") == "evenodd") path.rule = gfx::FillRule::EvenOdd;
        if (t.fill && path.contains(p)) return el;
        if (!t.stroke) return nullptr;
        gfx::Stroke stroke;
        stroke.width = styleFloat(el, "stroke-width", 1.0f);
        return stroke.width > 0 && gfx::strokeOutline(path, stroke).contains(p) ? el : nullptr;
    }
    // Text, a picture, a <use>: where it shows, its box.
    float b[4];
    const bool boxed = svgElementBBox(el, b) && b[2] > 0 && b[3] > 0;
    return boxed && p.x >= b[0] && p.y >= b[1] && p.x < b[0] + b[2] && p.y < b[1] + b[3] ? el : nullptr;
}

}  // namespace

dom::Element* hitElement(htmlayout::layout::LayoutNode* node, float x, float y) {
    dom::Element* el = dom::LayoutNodeAdapter::elementFor(node);
    if (!el || (el->tagName() != "svg" && el->tagName() != "SVG")) return el;
    double m[6];
    if (!svgElementCTM(el, /*screen=*/true, m)) return el;
    const gfx::Matrix view{static_cast<float>(m[0]), static_cast<float>(m[1]), static_cast<float>(m[2]),
                           static_cast<float>(m[3]), static_cast<float>(m[4]), static_cast<float>(m[5])};
    const auto kids = el->children();
    for (size_t i = kids.size(); i-- > 0;)
        if (const dom::Element* hit = hitNode(kids[i], view, {x, y}, 0)) return const_cast<dom::Element*>(hit);
    return el;
}

} // namespace bro::layout
