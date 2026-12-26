#pragma once

// Element scrolling as an engine operation rather than as binding code.
//
// `el.scrollTop = v` is not a field write. It clamps to the scrollable range,
// it dirties the document so the new offset is painted, and it fires a trusted
// `scroll` event. The range is the last layout's: who scrolls to content made
// in the same turn lays out first (the host's setters do).
//
// They live here, in the DOM layer, because they are properties of scrolling
// and not of who asked for it: scrollIntoView, a compiled program calling
// through the host, and engine C++ all owe the same behaviour.

#include "css/cascade.h"

#include <string>

namespace bro::dom {

class Element;

/// The used `overflow` on one axis: the longhand (falling back to the
/// shorthand, then `visible`), with CSS Overflow 3's pairing rule applied — if
/// the other axis scrolls, `visible` here computes to `auto` and `clip` to
/// `hidden`. So `overflow-y: auto` alone makes a box scroll horizontally too,
/// as it does in every browser.
std::string usedOverflow(const htmlayout::css::ComputedStyle& style, bool horizontal);

/// The scrollLeft (or scrollTop) `el` can hold: from 0 to what overflows its
/// end, or down to minus that where its content runs the other way (right to
/// left, a reversed flex container). Nothing for one that does not scroll.
struct ScrollRange {
    float min = 0.0f, max = 0.0f;
    bool any() const { return max > min; }
    float length() const { return max - min; }
    float clamp(float v) const { return v < min ? min : v > max ? max : v; }
};
ScrollRange scrollRangeOf(const Element* el, bool horizontal);

/// The scrollTop / scrollLeft `el` actually applies: the stored offset clamped
/// into its range. The stored value can briefly run past it (script wrote
/// it before layout caught up, or the content shrank); paint, geometry and hit
/// testing all read it through these so they agree on where the content is.
float clampedScrollTopOf(const Element* el);
float clampedScrollLeftOf(const Element* el);

/// Is `el` a scroll container at all — does its resolved overflow clip?
/// `visible` and `initial` spill rather than scroll, so moving them moves
/// nothing. elementClipsOverflow reads the vertical axis (overflow-y),
/// elementClipsOverflowX the horizontal one (overflow-x).
bool elementClipsOverflow(const Element* el);
bool elementClipsOverflowX(const Element* el);

/// `el.scrollTop = v`, with the whole operation: clamp, the document dirty
/// mark, and the `scroll` event when the offset actually moved.
void setElementScrollTop(Element* el, double v);

/// `el.scrollLeft = v`: clamp, mark document dirty, and fire `scroll` event if moved.
void setElementScrollLeft(Element* el, double v);

/// `el.scrollBy({top: delta})` — the same operation, relative.
void scrollElementBy(Element* el, double delta);

/// `el.scrollBy({left: delta})` — the horizontal relative scroll operation.
void scrollElementLeftBy(Element* el, double delta);

}  // namespace bro::dom
