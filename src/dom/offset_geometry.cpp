#include "dom/offset_geometry.h"

#include "dom/element.h"
#include "dom/element_scroll.h"

namespace bro::dom {

AbsolutePoint offsetWithin(const Element* el, const Element* ancestor, const AbsolutePoint* start) {
    if (!el || !ancestor) return {};
    AbsolutePoint at;
    if (start) {
        at = *start;
    } else {
        const AbsoluteFrame frame = computeAbsoluteFrame(el);
        const auto& b = el->layoutBox();
        at = {frame.ox - b.padding.left - b.border.left, frame.oy - b.padding.top - b.border.top};
    }
    // A frame has every scrolling ancestor's offset taken off; those between
    // the two, the ancestor's own among them, go back on.
    for (const Element* p = el->layoutParent(); p; p = p->layoutParent()) {
        at.x += clampedScrollLeftOf(p);
        at.y += clampedScrollTopOf(p);
        if (p == ancestor) break;
    }
    const AbsoluteFrame outer = computeAbsoluteFrame(ancestor);
    const auto& a = ancestor->layoutBox();
    return {at.x - (outer.ox - a.padding.left), at.y - (outer.oy - a.padding.top)};
}

}  // namespace bro::dom
