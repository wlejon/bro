// A promoted element the compositor places (DrawTraversal::setPromotedComposite):
// whether its own transform and opacity can be left out of what it paints.

#include "layout/draw_traversal_internal.h"

#include <algorithm>
#include <cmath>

namespace bro::layout {

namespace {

using Style = htmlayout::css::ComputedStyle;

bool styleIs(const Style& style, const char* prop, std::initializer_list<const char*> none) {
    auto it = style.find(prop);
    if (it == style.end() || it->second.empty()) return true;
    for (const char* n : none)
        if (it->second == n) return true;
    return false;
}

}  // namespace

bool DrawTraversal::placeablePromoted(dom::Element* root, float rbx, float rby, float rbw, float rbh,
                                      render::LayerPlacement& out) const {
    const Style& style = root->computedStyle();
    // What the compositor cannot do: blend with what is under it, filter it,
    // or filter what is under it.
    if (!styleIs(style, "mix-blend-mode", {"normal"}) || !styleIs(style, "filter", {"none"}) ||
        !styleIs(style, "backdrop-filter", {"none"}))
        return false;
    // Painted untransformed into a surface the viewport's size: all of it has
    // to be on that surface.
    if (rbx < 0.0f || rby < 0.0f || rbx + rbw > static_cast<float>(viewportW_) ||
        rby + rbh > static_cast<float>(viewportH_))
        return false;
    if (parentPerspective(root) > 0.0f) return false;

    out = render::LayerPlacement{};
    auto tr = style.find("transform");
    if (tr != style.end() && !tr->second.empty() && tr->second != "none") {
        if (transformHas3D(tr->second)) return false;
        const auto m = htmlayout::css::parseTransform(tr->second, rbw, rbh);
        // A scale and a move only, the right way up.
        if (m.b != 0.0f || m.c != 0.0f || !(m.a > 0.0f) || !(m.d > 0.0f)) return false;
        float ox = 0.0f, oy = 0.0f;
        auto to = style.find("transform-origin");
        htmlayout::css::parseTransformOrigin(to != style.end() ? std::string_view(to->second) : std::string_view(),
                                             rbw, rbh, ox, oy);
        // translate(origin) · m · translate(-origin), origin at the box's.
        out.sx = m.a;
        out.sy = m.d;
        out.tx = (rbx + ox) * (1.0f - m.a) + m.e;
        out.ty = (rby + oy) * (1.0f - m.d) + m.f;
    }
    auto op = style.find("opacity");
    if (op != style.end()) out.alpha = std::clamp(std::strtof(op->second.c_str(), nullptr), 0.0f, 1.0f);
    return std::isfinite(out.tx) && std::isfinite(out.ty);
}

}  // namespace bro::layout
