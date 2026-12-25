#pragma once
#include "css/transform.h"
#include "css/cascade.h"
#include <string>

namespace bro::dom { class Element; }

namespace bro::dom {

/// True when any of CSS `transform`, `translate`, `rotate`, `scale`, or
/// `offset-path` is set.
bool hasAnyTransform(const htmlayout::css::ComputedStyle& style);

/// Composes CSS Transforms Level 2 individual properties (`translate`, `rotate`,
/// `scale`) with `transform` into a single CSS transform list string. An
/// offset-path's part needs the box: elementTransformString (motion_path.h).
std::string combinedTransformString(const htmlayout::css::ComputedStyle& style);

/// A single absolute (document/screen-space) point.
struct AbsolutePoint {
    float x = 0, y = 0;
};

/// A single absolute (document/screen-space) axis-aligned rect.
struct AbsoluteRect {
    float x = 0, y = 0, width = 0, height = 0;
};

/// Composed CSS transform/perspective for an element's ancestor chain, plus
/// the untransformed accumulated content-box origin. This is the shared
/// building block behind getBoundingClientRect()'s CSSOM-correct math —
/// callers that only need a point or an axis-aligned rect should use the
/// wrappers below instead of consuming this directly.
///
/// `hasTransform` is false whenever no ancestor (including `el` itself) has
/// a CSS `transform` or `perspective` — the overwhelmingly common case —
/// letting callers skip matrix work entirely.
struct AbsoluteFrame {
    float ox = 0, oy = 0;
    htmlayout::css::Matrix3D transform;
    bool hasTransform = false;
};

/// Does `elem` become the containing block for fixed-position descendants?
/// CSS Transforms §3 and CSS Containment: a transform (or an individual
/// transform property), a filter, a backdrop-filter, a perspective, a
/// will-change naming one of those, or layout/paint containment all take the
/// job away from the viewport.
bool establishesFixedContainingBlock(const Element* elem);

/// Walks `el`'s layoutParent() (composed-tree) ancestor chain, accumulating
/// each ancestor's content-box origin (matching layoutBox().contentRect,
/// which is expressed in the parent's content-area coordinates) and
/// composing every ancestor's CSS transform + perspective into one 4x4
/// matrix. Returns an all-zero, untransformed frame for a null element.
///
/// The frame is in document space, the page unscrolled: every scrolling
/// ancestor's offset comes off, and a fixed box whose containing block is
/// the viewport (and all inside it) sits at its layout position plus the
/// document's viewport scroll (Document::viewportScrollX/Y), since it stays
/// put in the viewport while the page moves under it.
AbsoluteFrame computeAbsoluteFrame(const Element* el);

/// How far a `position: sticky` box's scroll-time clamp moves it from where
/// layout put it (layout leaves it in flow; its top/right/bottom/left are
/// thresholds, not shifts). Each axis has its own scroller, the nearest that
/// scrolls that way (the viewport when none does); the box is held in its
/// content box, inset by those thresholds, and never out of its containing
/// block. (0, 0) for any other box. Paint and geometry both add it, so a
/// sticky header is drawn and hit where it is seen.
AbsolutePoint stickyOffset(const Element* el);
/// What that offset would be on one axis were `scroller` (null: the viewport)
/// scrolled to `scroll` on it.
float stickyOffsetAt(const Element* el, bool horizontal, const Element* scroller, float scroll);
bool isStickyPosition(const Element* el);
/// The size of that scroller on the axis, which the thresholds' percentages are of.
float stickyScrollportSize(const Element* el, bool horizontal);

/// Absolute, transform-correct top-left of `el`'s content box. This is the
/// point most engine-side callers actually need (gizmo/highlight/mouse
/// placement) — cheaper than the full AABB wrappers below when width/height
/// aren't required.
AbsolutePoint absoluteContentOrigin(const Element* el);

/// Absolute, transform-correct axis-aligned bounding box of `el`'s border
/// box. Matches CSSOM `getBoundingClientRect()` semantics: projects all four
/// border-box corners through the composed ancestor transform and returns
/// their AABB (exact for translate/scale, an approximation under
/// rotation/skew — same tradeoff browsers make). Returns {0,0,0,0} for a
/// null element or one with `display: none`.
AbsoluteRect absoluteBorderBox(const Element* el);

/// Same AABB projection as absoluteBorderBox(), but for the content box
/// (no padding/border) — for canvas/webgl element layout callbacks and
/// gizmo placement, which need content-box width/height rather than
/// border-box.
AbsoluteRect absoluteContentBox(const Element* el);

/// Projects a rect already expressed in the same accumulated document-space
/// coordinate system as computeAbsoluteFrame(el)'s ox/oy — e.g. htmlayout's
/// transform-unaware selection-highlight/caret geometry, which walks the
/// layout tree summing content-box offsets exactly like computeAbsoluteFrame
/// does, but has no notion of CSS `transform` — through `el`'s composed
/// ancestor transform chain. Identity (returns the input rect unchanged)
/// when no ancestor has a transform.
AbsoluteRect projectRectThroughAncestors(const Element* el, float x, float y, float w, float h);

} // namespace bro::dom
