// 3D rendering contexts (CSS Transforms 2 §4): transform-style: preserve-3d and
// backface-visibility. htmlayout's hit test (hit_3d.h) finds the same planes in
// the same order.

#include "layout/depth_order.h"
#include "layout/draw_traversal_internal.h"
#include "css/depth.h"
#include "dom/anchor_follow.h"

#include <algorithm>
#include <functional>
#include <utility>

namespace bro::layout {

using htmlayout::css::Matrix3D;

struct DrawTraversal::DepthItem {
    DepthPlane plane;
    const StackingContext* bars = nullptr;  // whose scrollbars this paints the scrollers of...
    const dom::Element* anchor = nullptr;   // ...those anchored here
    std::function<void()> paint;
};

namespace {

// Beyond this, bounds are of something partly behind the eye.
constexpr float kEverywhere = 1e6f;

struct Border {
    float x, y, w, h;
};
Border borderOf(const dom::Element* elem, float offsetX, float offsetY) {
    const auto& box = elem->layoutBox();
    return {box.contentRect.x + offsetX - box.padding.left - box.border.left,
            box.contentRect.y + offsetY - box.padding.top - box.border.top, box.fullWidth(), box.fullHeight()};
}

void concatMatrix(render::Renderer& renderer, const Matrix3D& m) {
    if (!m.is2D()) return renderer.concat4x4(m.m);
    const auto a = m.to2D();
    renderer.concat(a.a, a.b, a.c, a.d, a.e, a.f);
}

}  // namespace

void DrawTraversal::pushClips(const std::vector<ClipRect>& clips) {
    // Inside a piece of a scroll layer, the clips of its scroller and those
    // above it are the compositor's (clipInPiece).
    for (const ClipRect& c : clips) {
        if (!clipInPiece(c)) continue;
        renderer_->save();
        float x = c.bx, y = c.by, w = c.bw, h = c.bh;
        if (!c.radii.isZero()) {
            renderer_->setClipRRect(x, y, w, h, c.radii);
        } else {
            snapClip(x, y, w, h);  // as the element's own clip is (paintElement)
            renderer_->setClip(x, y, w, h);
        }
        // Mirror onto the layer-break clip stack so a canvas/WebGL break in
        // an out-of-line (positioned / nested-SC) subtree still scissors to
        // the ancestor overflow clip the compositor would otherwise ignore.
        pushClipRect(x, y, w, h, c.radii);
    }
}

void DrawTraversal::popClips(const std::vector<ClipRect>& clips) {
    for (const ClipRect& c : clips)
        if (clipInPiece(c)) {
            renderer_->restore();
            popClipRect();
        }
}

Matrix3D DrawTraversal::ownMatrix(const StackingContext* sc) const {
    const auto& style = sc->root->computedStyle();
    const Border b = borderOf(sc->root, sc->offsetX, sc->offsetY);
    const std::string transform = boxTransform(sc->root, style, b.w, b.h);
    const float perspective = parentPerspective(sc->root);
    if (transform.empty() && perspective <= 0) return {};
    Border p{};
    const htmlayout::css::ComputedStyle* perspStyle = nullptr;
    if (const dom::Element* parent = sc->root->layoutParent()) {
        // (The context's offset is its parent's content origin.)
        const auto& pb = parent->layoutBox();
        p = {sc->offsetX - pb.padding.left - pb.border.left, sc->offsetY - pb.padding.top - pb.border.top,
             pb.fullWidth(), pb.fullHeight()};
        perspStyle = &parent->computedStyle();
    }
    bool has3D = false;
    return buildElementTransform4x4(style, transform, b.x, b.y, b.w, b.h, perspective, p.x, p.y, p.w, p.h, perspStyle,
                                    has3D);
}

DrawTraversal::PseudoPlace DrawTraversal::placeOfPseudo(dom::Element* host, const std::string& which, float offsetX,
                                                        float offsetY) const {
    PseudoPlace p;
    const auto& style = host->pseudoStyle(which);
    const auto& box = host->pseudoBox(which);
    const dom::AbsolutePoint drawn = dom::anchorOffset(box);
    p.x = offsetX + drawn.x + box.contentRect.x - box.padding.left - box.border.left;
    p.y = offsetY + drawn.y + box.contentRect.y - box.padding.top - box.border.top;
    p.w = box.fullWidth();
    p.h = box.fullHeight();
    const std::string transform =
        boxTransform(host, style, p.w, p.h, which == "before" ? dom::PseudoId::Before : dom::PseudoId::After);
    p.own = !transform.empty() || htmlayout::css::hidesBackface(style);
    if (!p.own) return p;
    const auto& around = host->computedStyle();
    const auto it = around.find("perspective");
    const float perspective = it == around.end() ? 0.0f : htmlayout::css::parsePerspective(it->second);
    if (transform.empty() && perspective <= 0) return p;
    const auto& hb = host->layoutBox();
    bool has3D = false;
    p.at = buildElementTransform4x4(style, transform, p.x, p.y, p.w, p.h, perspective,
                                    offsetX - hb.padding.left - hb.border.left, offsetY - hb.padding.top - hb.border.top,
                                    hb.fullWidth(), hb.fullHeight(), &around, has3D);
    return p;
}

bool DrawTraversal::backHidden(const StackingContext* sc, const Matrix3D& m) {
    return htmlayout::css::hidesBackface(sc->root->computedStyle()) && htmlayout::css::facesAway(m);
}

void DrawTraversal::collectDepth(StackingContext* sc, const Matrix3D& through, bool withinPromoted,
                                 std::vector<DepthItem>& out) {
    // What is in the element's own plane goes with its box, back and all.
    const bool shown = !backHidden(sc, through);
    const auto add = [&](const dom::Element* elem, float offsetX, float offsetY, std::function<void()> paint) {
        const Border b = borderOf(elem, offsetX, offsetY);
        out.push_back({{through, b.x, b.y, b.w, b.h}, sc, elem == sc->root ? nullptr : elem, std::move(paint)});
    };
    const auto child = [&](StackingContext* c) {
        if (c->root->layoutParent() != sc->root) {
            if (shown)
                add(c->root, c->offsetX, c->offsetY, [this, c, withinPromoted] {
                    pushClips(c->ancestorClips);
                    paintStackingContext(c, withinPromoted);
                    popClips(c->ancestorClips);
                });
            return;
        }
        const Matrix3D m = through * ownMatrix(c);
        const auto& style = c->root->computedStyle();
        if (!c->captured && htmlayout::css::preserves3D(style)) return collectDepth(c, m, withinPromoted, out);
        if (backHidden(c, m) || opacityHidesAll(style)) return;
        // Its reach, before its own transform (LayoutBox::hitBounds of a plane).
        Border b = borderOf(c->root, c->offsetX, c->offsetY);
        if (const auto& r = c->root->layoutBox().hitBounds; r.width > 0 && r.width < kEverywhere) {
            const float right = std::max(b.x + b.w, r.x + c->offsetX + r.width);
            const float bottom = std::max(b.y + b.h, r.y + c->offsetY + r.height);
            b.x = std::min(b.x, r.x + c->offsetX);
            b.y = std::min(b.y, r.y + c->offsetY);
            b.w = right - b.x;
            b.h = bottom - b.y;
        }
        out.push_back({{m, b.x, b.y, b.w, b.h}, nullptr, nullptr, [this, c, withinPromoted] {
                           depthPlaced_ = c;
                           paintStackingContext(c, withinPromoted);
                       }});
    };

    // The steps of paintStackingContext, for the planes that are the same.
    std::vector<StackingContext*> contexts;
    for (auto& c : sc->children) contexts.push_back(c.get());
    std::sort(contexts.begin(), contexts.end(), [](const StackingContext* a, const StackingContext* b) {
        return a->zIndex != b->zIndex ? a->zIndex < b->zIndex : a->treeOrder < b->treeOrder;
    });
    if (shown)
        add(sc->root, sc->offsetX, sc->offsetY, [this, sc] {
            const bool wrapped = scRootSkipWrap_.insert(sc->root).second;
            const dom::Element* outer = std::exchange(depthHost_, sc->root);
            drawElementContent(sc->root, sc->offsetX, sc->offsetY);
            depthHost_ = outer;
            if (wrapped) scRootSkipWrap_.erase(sc->root);
        });
    const auto pseudo = [&](const char* which) {
        dom::Element* host = sc->root;
        if (!host->hasPseudo(which)) return;
        const auto& hostStyle = host->computedStyle();
        if (const auto it = hostStyle.find("visibility"); it != hostStyle.end() && it->second == "hidden") return;
        const auto& box = host->layoutBox();
        const float x = box.contentRect.x + sc->offsetX, y = box.contentRect.y + sc->offsetY;
        const PseudoPlace place = placeOfPseudo(host, which, x, y);
        if (!place.own) return;   // painted with the element
        const Matrix3D m = through * place.at;
        if (htmlayout::css::hidesBackface(host->pseudoStyle(which)) && htmlayout::css::facesAway(m)) return;
        out.push_back({{m, place.x, place.y, place.w, place.h}, nullptr, nullptr, [this, host, which, x, y] {
                           const bool was = std::exchange(depthPseudo_, true);
                           drawPseudo(host, which, x, y);
                           depthPseudo_ = was;
                       }});
    };
    size_t next = 0;
    for (; next < contexts.size() && contexts[next]->zIndex < 0; ++next) child(contexts[next]);
    const auto entry = [&](const StackingContext::PositionedEntry& e) {
        if (!shown) return;
        add(e.elem, e.offsetX, e.offsetY, [this, &e] {
            pushClips(e.ancestorClips);
            drawElementContent(e.elem, e.offsetX, e.offsetY);
            popClips(e.ancestorClips);
        });
    };
    for (const auto& e : sc->floatsNonSC) entry(e);
    pseudo("before");   // the first child, and the last
    size_t placed = 0;
    for (; next < contexts.size() && contexts[next]->zIndex == 0; ++next) {
        for (; placed < sc->positionedNonSC.size() &&
               sc->positionedNonSC[placed].tieBreaker < contexts[next]->treeOrder; ++placed)
            entry(sc->positionedNonSC[placed]);
        child(contexts[next]);
    }
    for (; placed < sc->positionedNonSC.size(); ++placed) entry(sc->positionedNonSC[placed]);
    pseudo("after");
    for (; next < contexts.size(); ++next) child(contexts[next]);
}

void DrawTraversal::paintDepth(StackingContext* sc, bool withinPromoted, bool bare) {
    std::vector<DepthItem> items;
    collectDepth(sc, bare ? Matrix3D{} : ownMatrix(sc), withinPromoted, items);
    std::vector<DepthPlane> planes;
    planes.reserve(items.size());
    for (const DepthItem& item : items) planes.push_back(item.plane);

    const auto under = [this](const Matrix3D& m, const std::vector<render::PointF>& clip, const auto& paint) {
        const bool still = m.isIdentity() && clip.empty();
        if (!still) {
            renderer_->save();
            if (!m.isIdentity()) concatMatrix(*renderer_, m);
            if (!clip.empty()) renderer_->setClipPolygon(clip);
        }
        {
            const TransformScope scope(transformDepth_, !still);
            paint();
        }
        if (!still) renderer_->restore();
    };
    for (const DepthPiece& piece : orderByDepth(planes)) {
        const DepthItem& item = items[piece.plane];
        under(item.plane.at, piece.clip, item.paint);
        if (item.bars) markBarsPainted(item.bars, item.anchor);
    }
    // The scrollbars of each context in it, in that context's own plane.
    for (const DepthItem& item : items)
        if (item.bars && ownedBars_.count(item.bars))
            under(item.plane.at, {}, [&] { flushBars(item.bars, nullptr); });
}

}  // namespace bro::layout
