#pragma once

#include "layout/anchor.h"
#include "layout/box.h"

namespace bro::dom {

// How a layout box differs from the copy its element has. Of a box the last
// layout did not derive again, so what is in it (text runs, line boxes) is
// compared by count.
enum class BoxDelta {
    Same,
    Moved,     // its place, and its bounds with it
    Changed,
};

inline BoxDelta boxDelta(const htmlayout::layout::LayoutBox& a, const htmlayout::layout::LayoutBox& b) {
    const auto edgesNe = [](const htmlayout::layout::Edges& p, const htmlayout::layout::Edges& q) {
        return p.top != q.top || p.right != q.right || p.bottom != q.bottom || p.left != q.left;
    };
    const auto rectNe = [](const htmlayout::layout::Rect& p, const htmlayout::layout::Rect& q) {
        return p.x != q.x || p.y != q.y || p.width != q.width || p.height != q.height;
    };
    if (a.contentRect.width != b.contentRect.width || a.contentRect.height != b.contentRect.height ||
        edgesNe(a.margin, b.margin) || edgesNe(a.padding, b.padding) || edgesNe(a.border, b.border) ||
        a.naturalWidth != b.naturalWidth || a.naturalHeight != b.naturalHeight || a.naturalLeft != b.naturalLeft ||
        a.naturalTop != b.naturalTop || a.flowHeight != b.flowHeight ||
        a.textTruncated != b.textTruncated || a.clampHidden != b.clampHidden ||
        a.baselineOffset != b.baselineOffset || a.firstBaselineOffset != b.firstBaselineOffset ||
        a.inlineExtentAbove != b.inlineExtentAbove || a.inlineExtentBelow != b.inlineExtentBelow ||
        a.lineBoxes.size() != b.lineBoxes.size() || a.partBoxes.size() != b.partBoxes.size() ||
        a.textRuns.size() != b.textRuns.size() || a.fragments.size() != b.fragments.size() || a.anchor != b.anchor)
        return BoxDelta::Changed;
    return rectNe(a.contentRect, b.contentRect) || rectNe(a.hitBounds, b.hitBounds) ||
                   rectNe(a.scrollBounds, b.scrollBounds) || rectNe(a.placed, b.placed)
               ? BoxDelta::Moved
               : BoxDelta::Same;
}

}  // namespace bro::dom
