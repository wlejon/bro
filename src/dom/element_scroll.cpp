#include "dom/element_scroll.h"

#include "dom/document.h"
#include "dom/element.h"
#include "dom/event.h"
#include "dom/event_dispatch.h"

#include <algorithm>

namespace bro::dom {

namespace {

std::string declaredOverflow(const htmlayout::css::ComputedStyle& style, const char* axisProp) {
    auto it = style.find(axisProp);
    if (it != style.end() && !it->second.empty()) return it->second;
    auto o = style.find("overflow");
    return (o != style.end() && !o->second.empty()) ? o->second : std::string("visible");
}

bool spills(const std::string& ov) {
    return ov == "visible" || ov == "clip" || ov == "initial";
}

// Overflow under half a pixel is none, as scrollWidth and scrollHeight round
// it: three 1fr columns can sum a hair past their container, and that must
// not give it a scrollbar.
float scrollRange(float overflow) {
    return overflow < 0.5f ? 0.0f : overflow;
}

}  // namespace

std::string usedOverflow(const htmlayout::css::ComputedStyle& style, bool horizontal) {
    std::string ov = declaredOverflow(style, horizontal ? "overflow-x" : "overflow-y");
    // CSS Overflow 3 §3: when one axis scrolls, the other cannot stay
    // visible/clip — visible computes to auto and clip to hidden.
    if (spills(ov)) {
        const std::string other =
            declaredOverflow(style, horizontal ? "overflow-y" : "overflow-x");
        if (!spills(other)) ov = (ov == "clip") ? "hidden" : "auto";
    }
    return ov;
}

ScrollRange scrollRangeOf(const Element* el, bool horizontal) {
    if (!el) return {};
    const auto& box = el->layoutBox();
    const float shown = horizontal ? box.contentRect.width : box.contentRect.height;
    float reach = horizontal ? box.naturalWidth : box.naturalHeight;
    if (auto* ctrl = el->replacedControl()) {
        if (horizontal && ctrl->hasCustomHorizontalScroll())
            return {0.0f, std::max(0.0f, ctrl->contentScrollWidth() - shown + 1.0f)};
        if (!horizontal) return {0.0f, scrollRange(std::max(reach, ctrl->contentScrollHeight()) - shown)};
    }
    const ScrollRange range{-scrollRange(horizontal ? box.naturalLeft : box.naturalTop), scrollRange(reach - shown)};
    // Only a scroll container scrolls. Content spilling out of an
    // overflow:visible box (or a clip box, which forbids even programmatic
    // scrolling) is not scrolled through, so its offset stays 0. The style
    // check sits behind the cheap one because paint asks every element.
    if (!range.any() || spills(usedOverflow(el->computedStyle(), horizontal))) return {};
    return range;
}

// Every painted and hit-tested element asks, and almost none has scrolled:
// answer those without looking at the box or the style.
float clampedScrollTopOf(const Element* el) {
    if (!el || el->scrollTopValue() == 0.0f) return 0.0f;
    return scrollRangeOf(el, false).clamp(el->scrollTopValue());
}

float clampedScrollLeftOf(const Element* el) {
    if (!el || el->scrollLeftValue() == 0.0f) return 0.0f;
    return scrollRangeOf(el, true).clamp(el->scrollLeftValue());
}

bool elementClipsOverflow(const Element* el) {
    if (!el) return false;
    const std::string ov = usedOverflow(el->computedStyle(), false);
    return ov != "visible" && ov != "initial";
}

bool elementClipsOverflowX(const Element* el) {
    if (!el) return false;
    const std::string ov = usedOverflow(el->computedStyle(), true);
    return ov != "visible" && ov != "initial";
}

void setElementScrollTop(Element* el, double v) {
    if (!el) return;
    const float clamped = scrollRangeOf(el, false).clamp(static_cast<float>(v));
    const float prev = el->scrollTopValue();
    el->setScrollTopValue(clamped);
    if (auto* ctrl = el->replacedControl()) ctrl->setScrollY(clamped);
    if (clamped == prev) return;

    // A scroll offset is read live by paint, hit testing and the rects (none
    // of it is baked into a layout box), so moving it only repaints, as a
    // wheel scroll does. One the compositor took (a scroll layer's picture
    // moved) not even that.
    if (Document* doc = el->document(); doc && !el->scrollAbsorbed()) doc->markPaintDirty();
    dispatchScroll(el, "scroll");
}

void setElementScrollLeft(Element* el, double v) {
    if (!el) return;
    const float requested = static_cast<float>(v);
    const float clamped = scrollRangeOf(el, true).clamp(requested);
    const float prev = el->scrollLeftValue();
    el->setScrollLeftValue(clamped);
    if (auto* ctrl = el->replacedControl()) ctrl->setScrollX(clamped);

    // Paint only, as for scrollTop above.
    if (clamped != prev && !el->scrollAbsorbed()) {
        if (Document* doc = el->document()) doc->markPaintDirty();
    }

    if (clamped != prev) dispatchScroll(el, "scroll");
}

void scrollElementBy(Element* el, double delta) {
    if (!el) return;
    setElementScrollTop(el, static_cast<double>(el->scrollTopValue()) + delta);
}

void scrollElementLeftBy(Element* el, double delta) {
    if (!el) return;
    setElementScrollLeft(el, static_cast<double>(el->scrollLeftValue()) + delta);
}

}  // namespace bro::dom
