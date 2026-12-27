#pragma once

#include "layout/anchor.h"
#include "layout/box.h"

namespace bro::dom {

// Whether a new layout box paints differently from the one it replaces:
// what the draw traversal reads of a box (its rects and edges, the placed
// text runs, truncation and clamping, the scroll extent the clamped scroll
// offset depends on). A box laid out again to the same geometry keeps the
// paint caches above it (Element::notePaintChanged).
inline bool paintGeometryDiffers(const htmlayout::layout::LayoutBox& a,
                                 const htmlayout::layout::LayoutBox& b) {
    auto rectNe = [](const htmlayout::layout::Rect& p, const htmlayout::layout::Rect& q) {
        return p.x != q.x || p.y != q.y || p.width != q.width || p.height != q.height;
    };
    auto edgesNe = [](const htmlayout::layout::Edges& p, const htmlayout::layout::Edges& q) {
        return p.top != q.top || p.right != q.right || p.bottom != q.bottom || p.left != q.left;
    };
    if (rectNe(a.contentRect, b.contentRect) || edgesNe(a.padding, b.padding) ||
        edgesNe(a.border, b.border) || edgesNe(a.margin, b.margin))
        return true;
    if (a.naturalWidth != b.naturalWidth || a.naturalHeight != b.naturalHeight ||
        a.naturalLeft != b.naturalLeft || a.naturalTop != b.naturalTop ||
        a.textTruncated != b.textTruncated || a.clampHidden != b.clampHidden ||
        a.baselineOffset != b.baselineOffset)
        return true;
    if (a.anchor != b.anchor) {
        const auto drawn = [](const htmlayout::layout::LayoutBox& x) {
            return x.anchor ? *x.anchor : htmlayout::layout::AnchorPlacement{};
        };
        const auto p = drawn(a), q = drawn(b);
        if (p.dx != q.dx || p.dy != q.dy || p.hidden != q.hidden) return true;
    }
    if (a.math != b.math) return true;
    if (a.textRuns.size() != b.textRuns.size()) return true;
    for (size_t i = 0; i < a.textRuns.size(); ++i) {
        const auto& p = a.textRuns[i];
        const auto& q = b.textRuns[i];
        if (p.x != q.x || p.y != q.y || p.width != q.width || p.height != q.height ||
            p.srcStart != q.srcStart || p.srcEnd != q.srcEnd || p.text != q.text ||
            p.part != q.part || p.fontSize != q.fontSize)
            return true;
    }
    if (a.fragments.size() != b.fragments.size()) return true;
    for (size_t i = 0; i < a.fragments.size(); ++i)
        if (rectNe(a.fragments[i], b.fragments[i])) return true;
    if (a.partBoxes.size() != b.partBoxes.size()) return true;
    for (size_t i = 0; i < a.partBoxes.size(); ++i) {
        const auto& p = a.partBoxes[i];
        const auto& q = b.partBoxes[i];
        if (p.part != q.part || rectNe(p.contentRect, q.contentRect) ||
            edgesNe(p.padding, q.padding) || edgesNe(p.border, q.border))
            return true;
    }
    return false;
}

}  // namespace bro::dom
