// position: sticky's clamp (CSS Positioned Layout 3 §3.4), declared in
// element_geometry.h. Each axis is on its own: its scroller is the nearest
// ancestor that scrolls that way, which need not be the other axis's.

#include "dom/document.h"
#include "dom/element.h"
#include "dom/element_geometry.h"
#include "dom/element_scroll.h"
#include "layout/formatting_context.h"

#include <algorithm>
#include <string>

namespace bro::dom {

namespace {

const std::string& styleOf(const Element* el, const char* prop) {
    static const std::string none;
    const auto& s = el->computedStyle();
    const auto it = s.find(prop);
    return it != s.end() ? it->second : none;
}

// Whether `el` is a scroll container on the axis. `clip` is none, whatever
// the other axis does.
bool scrollsAxis(const Element* el, bool horizontal) {
    const std::string& declared = styleOf(el, horizontal ? "overflow-x" : "overflow-y");
    if (declared == "clip") return false;
    const std::string used = usedOverflow(el->computedStyle(), horizontal);
    if (used == "visible" || used == "clip" || used == "initial") return false;
    // <html> that has nowhere to go leaves the scrolling to the viewport.
    const Document* doc = el->document();
    if (doc && doc->documentElement() == el)
        return scrollRangeOf(el, horizontal).any();
    return true;
}

// A threshold: false for auto, else the length (percentages of the scrollport).
bool inset(const Element* el, const char* prop, float basis, float& out) {
    const std::string& v = styleOf(el, prop);
    if (v.empty() || v == "auto") return false;
    float fontSize = 16.0f;
    if (const std::string& fs = styleOf(el, "font-size"); !fs.empty())
        fontSize = htmlayout::layout::resolveLength(fs, 16.0f, 16.0f);
    out = htmlayout::layout::resolveLength(v, basis, fontSize);
    return true;
}

// A scroller (null: the viewport) taken to be scrolled somewhere else than it is.
struct At {
    const Element* scroller;
    float scroll;
};

float offsetOnAxis(const Element* el, bool horizontal, const At* at = nullptr) {
    const auto startOf = [horizontal](const Element* e) {
        const auto& r = e->layoutBox().contentRect;
        return horizontal ? r.x : r.y;
    };
    const auto sizeOf = [horizontal](const Element* e) {
        const auto& r = e->layoutBox().contentRect;
        return horizontal ? r.width : r.height;
    };
    const auto isInlineBox = [](const Element* e) {
        const std::string& display = styleOf(e, "display");
        return display == "inline" || display == "contents";
    };

    // A part of a table is held by the table, not by the row or the group it
    // is in: a header cell stays in sight along every row.
    const auto isTablePart = [](const Element* e) {
        const std::string& display = styleOf(e, "display");
        return display == "table-cell" || display == "table-row" || display == "table-row-group" ||
               display == "table-header-group" || display == "table-footer-group";
    };
    const bool part = isTablePart(el);

    // The containing block is the nearest ancestor that is not an inline box.
    // Positions are in the scroller's content coordinates, the page's for the
    // viewport; a sticky box on the way up stands where its own clamp puts it.
    const Element* block = nullptr;
    const Element* scroller = nullptr;
    float origin = 0.0f, blockOrigin = 0.0f;
    for (const Element* p = el->layoutParent(); p; p = p->layoutParent()) {
        if (!block && !isInlineBox(p) && !(part && isTablePart(p) && styleOf(p, "display") != "table-cell")) {
            block = p;
            blockOrigin = origin;
        }
        if (scrollsAxis(p, horizontal)) {
            scroller = p;
            break;
        }
        origin += startOf(p) + (isStickyPosition(p) ? offsetOnAxis(p, horizontal, at) : 0.0f);
    }
    if (!block) return 0.0f;
    // `origin` is now el's parent's content origin; `blockOrigin` how far the
    // parent is from the block, so the block's is the difference.
    blockOrigin = origin - blockOrigin;

    float viewStart = 0.0f, viewSize = 0.0f;
    if (scroller) {
        viewStart = horizontal ? clampedScrollLeftOf(scroller) : clampedScrollTopOf(scroller);
        viewSize = sizeOf(scroller);
    } else {
        const Document* doc = el->document();
        if (!doc) return 0.0f;
        viewStart = horizontal ? doc->viewportScrollX() : doc->viewportScrollY();
        viewSize = horizontal ? doc->layoutViewportWidth() : doc->layoutViewportHeight();
    }
    if (viewSize <= 0.0f) return 0.0f;
    if (at && at->scroller == scroller) viewStart = at->scroll;

    float start = 0.0f, end = 0.0f;
    const bool hasStart = inset(el, horizontal ? "left" : "top", viewSize, start);
    const bool hasEnd = inset(el, horizontal ? "right" : "bottom", viewSize, end);
    if (!hasStart && !hasEnd) return 0.0f;

    const auto& b = el->layoutBox();
    const float size = horizontal ? b.fullWidth() : b.fullHeight();
    float pos = origin + startOf(el) - (horizontal ? b.padding.left + b.border.left : b.padding.top + b.border.top);
    const float inFlow = pos;

    float lo = viewStart + start, hi = viewStart + viewSize - end;
    // Thresholds that leave less than the box's own size give way at the end
    // side, which is the left one of a right-to-left block.
    if (hasStart && hasEnd && hi - lo < size) {
        if (horizontal && styleOf(block, "direction") == "rtl") lo = hi - size;
        else hi = lo + size;
    }

    // A block that scrolls holds all of its contents, not its visible part.
    float blockSize = sizeOf(block), before = 0.0f;
    if (block == scroller) {
        const auto& sb = block->layoutBox();
        blockSize = std::max(blockSize, horizontal ? sb.naturalWidth : sb.naturalHeight);
        before = horizontal ? sb.naturalLeft : sb.naturalTop;
    }
    const float blockStart = blockOrigin - before + (horizontal ? b.margin.left : b.margin.top);
    const float blockEnd = blockOrigin + blockSize - (horizontal ? b.margin.right : b.margin.bottom);

    if (hasEnd) pos -= std::min(std::max(0.0f, pos + size - hi), std::max(0.0f, pos - blockStart));
    if (hasStart) pos += std::min(std::max(0.0f, lo - pos), std::max(0.0f, blockEnd - (pos + size)));
    return pos - inFlow;
}

}  // namespace

bool isStickyPosition(const Element* el) {
    return el && styleOf(el, "position") == "sticky";
}

float stickyScrollportSize(const Element* el, bool horizontal) {
    if (!el) return 0.0f;
    for (const Element* p = el->layoutParent(); p; p = p->layoutParent()) {
        if (!scrollsAxis(p, horizontal)) continue;
        const auto& r = p->layoutBox().contentRect;
        return horizontal ? r.width : r.height;
    }
    const Document* doc = el->document();
    return doc ? (horizontal ? doc->layoutViewportWidth() : doc->layoutViewportHeight()) : 0.0f;
}

AbsolutePoint stickyOffset(const Element* el) {
    if (!isStickyPosition(el)) return {};
    return {offsetOnAxis(el, true), offsetOnAxis(el, false)};
}

float stickyOffsetAt(const Element* el, bool horizontal, const Element* scroller, float scroll) {
    if (!isStickyPosition(el)) return 0.0f;
    const At at{scroller, scroll};
    return offsetOnAxis(el, horizontal, &at);
}

}  // namespace bro::dom
