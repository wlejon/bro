#include "dom/timeline_geometry.h"

#include "dom/animation_timeline.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/element_geometry.h"
#include "dom/element_scroll.h"
#include "layout/box.h"

#include <algorithm>
#include <cmath>
#include <string>

namespace bro::dom {

namespace {

const std::string& styleValue(const Element* el, const char* prop) {
    static const std::string none;
    const auto& s = el->computedStyle();
    const auto it = s.find(prop);
    return it != s.end() ? it->second : none;
}

// Whether an absolutely (or, `fixed`, fixed) positioned box in `el` is placed
// against it.
bool holdsPositioned(const Element* el, bool fixed) {
    if (establishesFixedContainingBlock(el)) return true;
    if (fixed) return false;
    const std::string& position = styleValue(el, "position");
    return !position.empty() && position != "static";
}

}  // namespace

bool isVerticalAxis(TimelineAxis axis, const Element* scroller, const Document* doc) {
    if (axis == TimelineAxis::Y) return true;
    if (axis == TimelineAxis::X) return false;
    const Element* e = scroller ? scroller : doc ? doc->documentElement() : nullptr;
    const std::string mode = e ? styleValue(e, "writing-mode") : std::string();
    const bool blockIsHorizontal = mode.rfind("vertical", 0) == 0 || mode.rfind("sideways", 0) == 0;
    return (axis == TimelineAxis::Block) != blockIsHorizontal;
}

bool scrollsOnAxis(const Element* el, bool vertical) {
    if (styleValue(el, vertical ? "overflow-y" : "overflow-x") == "clip") return false;
    const std::string used = usedOverflow(el->computedStyle(), !vertical);
    return used != "visible" && used != "clip" && used != "initial";
}

bool scrollsViewport(const Element* el) {
    const Document* doc = el->document();
    if (!doc || el == doc->documentElement()) return true;
    const std::string& tag = el->tagName();
    return el->parentElement() == doc->documentElement() && (tag == "BODY" || tag == "body") &&
           !scrollRangeOf(el, false).any() && !scrollRangeOf(el, true).any();
}

Element* nearestScrollerOf(const Element* el, TimelineAxis axis) {
    const std::string* position = &styleValue(el, "position");
    for (Element* p = el->layoutParent(); p; p = p->layoutParent()) {
        const bool fixed = *position == "fixed";
        if ((fixed || *position == "absolute") && !holdsPositioned(p, fixed)) continue;
        if (scrollsOnAxis(p, isVerticalAxis(axis, p, p->document()))) return scrollsViewport(p) ? nullptr : p;
        position = &styleValue(p, "position");
    }
    return nullptr;
}

SubjectTrack::SubjectTrack(const Element* subject, const Element* scroller, bool vertical)
    : subject_(subject), scroller_(scroller), vertical_(vertical) {
    const htmlayout::layout::LayoutBox& b = subject->layoutBox();
    size_ = vertical ? b.fullHeight() : b.fullWidth();
    start_ = vertical ? b.contentRect.y - b.padding.top - b.border.top : b.contentRect.x - b.padding.left - b.border.left;
    sticky_ = isStickyPosition(subject);
    reach_ = size_;
    for (const Element* p = subject->layoutParent(); p && p != scroller; p = p->layoutParent()) {
        const htmlayout::layout::LayoutBox& in = p->layoutBox();
        start_ += vertical ? in.contentRect.y : in.contentRect.x;
        sticky_ = sticky_ || isStickyPosition(p);
        reach_ += vertical ? std::max(in.fullHeight(), in.naturalHeight) + in.naturalTop
                           : std::max(in.fullWidth(), in.naturalWidth) + in.naturalLeft;
    }
    if (scroller) {
        const htmlayout::layout::LayoutBox& in = scroller->layoutBox();
        start_ += vertical ? in.padding.top : in.padding.left;
        reach_ += vertical ? in.naturalHeight + in.naturalTop + in.contentRect.height
                           : in.naturalWidth + in.naturalLeft + in.contentRect.width;
    }
}

double SubjectTrack::startAt(double scroll) const {
    double at = start_;
    for (const Element* e = subject_; e && e != scroller_; e = e->layoutParent())
        if (isStickyPosition(e)) at += stickyOffsetAt(e, !vertical_, scroller_, static_cast<float>(scroll));
    return at;
}

SubjectTrack::Meeting SubjectTrack::meets(double along, double place) const {
    const double plain = start_ + along - place;
    if (!sticky_) return {plain, plain};
    // As the page scrolls the point goes up the scrollport, or stands still:
    // never back. So the offsets where it is at `place` are one stretch, whose
    // ends halving finds. What the search leaves is less than the 1/64 px the
    // ends are then rounded to.
    constexpr double kSlack = 0.005;
    const auto at = [&](double scroll) { return startAt(scroll) + along - scroll; };
    const auto search = [&](auto before) {
        double lo = plain - reach_ - 1.0, hi = plain + reach_ + 1.0;
        for (int i = 0; i < 48 && hi - lo > 1e-3; ++i) {
            const double mid = (lo + hi) / 2;
            (before(at(mid)) ? lo : hi) = mid;
        }
        return std::round((lo + hi) / 2 * 64.0) / 64.0;
    };
    Meeting m;
    m.earliest = search([&](double p) { return p > place + kSlack; });
    m.latest = search([&](double p) { return p >= place - kSlack; });
    return m;
}

} // namespace bro::dom
