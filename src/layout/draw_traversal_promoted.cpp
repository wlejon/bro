// A promoted element the compositor places (DrawTraversal::setPromotedComposite):
// whether its own transform and opacity can be left out of what it paints.

#include "layout/draw_traversal_internal.h"
#include "render/recording_renderer.h"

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

bool DrawTraversal::placeChild(const StackingContext* c) {
    // (With a save open, what was painted before it would be cut off from
    // what is painted after: painted in.)
    if (!placedOut_ || !recorder_ || !recorder_->buffer() || recorder_->openDepth() != 0 || inPlaced_ ||
        paintMode_ != PaintMode::PromotedOnly || !promotedElements_ || !c || !c->root ||
        !promotedElements_->count(c->root))
        return false;
    // Its ancestors' clips, cut at the compositor: rects only.
    float cx0 = 0.0f, cy0 = 0.0f, cx1 = 0.0f, cy1 = 0.0f;
    bool clipped = false;
    for (const ClipRect& clip : c->ancestorClips) {
        if (!clipInPiece(clip)) continue;
        if (!clip.radii.isZero()) return false;
        float x = clip.bx, y = clip.by, w = clip.bw, h = clip.bh;
        snapClip(x, y, w, h);
        if (!clipped) {
            cx0 = x, cy0 = y, cx1 = x + w, cy1 = y + h;
            clipped = true;
        } else {
            cx0 = std::max(cx0, x), cy0 = std::max(cy0, y);
            cx1 = std::min(cx1, x + w), cy1 = std::min(cy1, y + h);
        }
    }
    const auto& box = c->root->layoutBox();
    const float rbx = box.contentRect.x + c->offsetX - box.padding.left - box.border.left;
    const float rby = box.contentRect.y + c->offsetY - box.padding.top - box.border.top;
    render::LayerPlacement p;
    if (!placeablePromoted(c->root, rbx, rby, box.fullWidth(), box.fullHeight(), p)) return false;
    if (clipped) {
        p.clipX = cx0;
        p.clipY = cy0;
        p.clipW = std::max(0.0f, cx1 - cx0);
        p.clipH = std::max(0.0f, cy1 - cy0);
    }
    placeNext_ = c;
    placeNextPlacement_ = p;
    return true;
}

bool DrawTraversal::placeablePromoted(dom::Element* root, float rbx, float rby, float rbw, float rbh,
                                      render::LayerPlacement& out) const {
    const Style& style = root->computedStyle();
    // What the compositor cannot do: blend with what is under it, filter it,
    // filter what is under it, or mask it.
    if (!styleIs(style, "mix-blend-mode", {"normal"}) || !styleIs(style, "filter", {"none"}) ||
        !styleIs(style, "backdrop-filter", {"none"}) || hasMaskImage(style))
        return false;
    // Nor place each plane of a 3D rendering context by it.
    if (htmlayout::css::asksForDepth(style)) return false;
    // Painted untransformed into a surface the viewport's size: all of it has
    // to be on that surface.
    if (rbx < 0.0f || rby < 0.0f || rbx + rbw > static_cast<float>(viewportW_) ||
        rby + rbh > static_cast<float>(viewportH_))
        return false;
    if (parentPerspective(root) > 0.0f) return false;

    out = render::LayerPlacement{};
    const std::string trStr = boxTransform(root, style, rbw, rbh);
    if (!trStr.empty()) {
        if (transformHas3D(trStr)) return false;
        const auto m = htmlayout::css::parseTransform(trStr, rbw, rbh);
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
