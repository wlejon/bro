#pragma once
// The computed-style diff shared by the two halves of the restyle pass.
//
// resolveStylesRecursive (document_style.cpp) asks it of a real element and
// applyPseudo (document_gencontent.cpp) asks it of a ::before/::after style, so
// the classification tables and the diff itself live here rather than being
// duplicated in both translation units. Nothing outside those two files needs
// it; this header is private to src/dom.

#include "css/cascade.h"
#include "css/depth.h"
#include "css/properties.h"

#include <cstdint>
#include <string>
#include <unordered_map>

namespace bro::dom {

class Element;
// A <link> whose rel names a stylesheet that applies (not an alternate one).
bool isStylesheetLink(const Element* el);
// A <style> (HTML's or SVG's) whose type is CSS: none, empty or text/css.
bool isCssStyleElement(const Element* el);

// Per-property flags the restyle diff needs. Both questions the diff asks are
// answered from one lookup instead of two separate hash-set probes per property:
//
//   PAINT_ONLY — value affects only how a box is painted, never its size or that
//     of anything around it. A restyle (e.g. a :hover) touching ONLY these can
//     re-record without re-running layout. Anything NOT flagged is treated as
//     layout-affecting — the conservative default, so a new or unrecognised
//     property forces a layout rather than risking a stale one.
//   INHERITED — the property inherits. This is the only channel through which a
//     change to one element's style can reach a descendant that did not itself
//     change: if none of these moved, no descendant's style can differ.
//
// The two source lists are kept verbatim below (bro's own policy — deliberately
// NOT htmlayout's classification, which differs on custom properties and on the
// paint-only/layout-read distinction) and unioned once into a single flag map.
enum PropFlags : uint8_t { PROP_PAINT_ONLY = 1, PROP_INHERITED = 2 };

inline uint8_t propFlags(const std::string& p) {
    // Custom properties (--*) inherit; they are never paint-only.
    if (p.size() >= 2 && p[0] == '-' && p[1] == '-') return PROP_INHERITED;
    static const std::unordered_map<std::string, uint8_t> kFlags = [] {
        static const char* kPaintOnly[] = {
            "color", "background", "background-color", "background-image",
            "background-position", "background-position-x", "background-position-y",
            "background-size", "background-repeat", "background-origin",
            "background-clip", "background-attachment", "background-blend-mode",
            "mix-blend-mode", "isolation",
            "border-color", "border-top-color", "border-right-color",
            "border-bottom-color", "border-left-color",
            "outline", "outline-color", "outline-style", "outline-width",
            "outline-offset",
            "box-shadow", "text-shadow",
            "border-radius", "border-top-left-radius", "border-top-right-radius",
            "border-bottom-left-radius", "border-bottom-right-radius",
            "opacity", "transform", "transform-origin", "transform-style",
            "translate", "rotate", "scale",
            "offset-path", "offset-distance", "offset-rotate", "offset-anchor", "offset-position",
            "animation-timeline", "animation-range-start", "animation-range-end",
            // (What names a timeline is not: the timelines are settled with the layout.)
            "perspective", "perspective-origin", "backface-visibility",
            "transition", "transition-property", "transition-duration",
            "transition-timing-function", "transition-delay",
            "animation", "animation-name", "animation-duration",
            "animation-timing-function", "animation-delay",
            "animation-iteration-count", "animation-direction",
            "animation-fill-mode", "animation-play-state", "animation-composition",
            "cursor", "text-decoration", "text-decoration-color",
            "text-decoration-line", "text-decoration-style",
            "text-decoration-thickness", "text-underline-offset",
            "text-underline-position", "text-decoration-skip-ink",
            "filter", "backdrop-filter", "visibility", "pointer-events",
            "z-index", "user-select", "-webkit-user-select",
            "caret-color", "accent-color", "fill", "stroke", "stroke-width",
            "clip-path", "mask", "mask-image", "mask-size", "mask-position", "mask-repeat",
            "mask-origin", "mask-clip", "mask-composite", "mask-mode",
            "mask-border-source", "mask-border-slice", "mask-border-width", "mask-border-outset", "mask-border-repeat",
            "mask-border-mode",
            "corner-top-left-shape", "corner-top-right-shape", "corner-bottom-right-shape", "corner-bottom-left-shape",
            "overscroll-behavior-x", "overscroll-behavior-y",
            "scroll-behavior", "scroll-snap-type", "scroll-snap-align", "scroll-snap-stop",
            "scroll-padding-top", "scroll-padding-right", "scroll-padding-bottom", "scroll-padding-left",
            "scroll-margin-top", "scroll-margin-right", "scroll-margin-bottom", "scroll-margin-left",
            "will-change", "-webkit-text-fill-color",
            "text-emphasis-color", "scrollbar-color", "scrollbar-width", "color-scheme",
            "object-position", "image-rendering",
        };
        static const char* kInherited[] = {
            "color", "cursor", "direction", "visibility", "pointer-events",
            "font", "font-family", "font-size", "font-style", "font-variant",
            "font-weight", "font-stretch", "font-feature-settings",
            "font-variant-numeric", "font-kerning", "-webkit-font-smoothing",
            "letter-spacing", "line-height", "word-spacing", "text-align",
            "text-align-last", "text-indent", "text-justify", "text-shadow",
            "text-transform", "text-rendering", "-webkit-text-fill-color",
            "text-emphasis-color", "text-orientation", "writing-mode",
            "white-space", "word-break", "word-wrap", "overflow-wrap", "hyphens",
            "hyphenate-character", "hyphenate-limit-chars", "line-break", "hanging-punctuation",
            "text-emphasis-style", "text-emphasis-position", "text-wrap-style",
            "text-decoration-skip-ink", "text-underline-offset", "text-underline-position",
            "tab-size", "quotes", "orphans", "widows",
            "list-style", "list-style-image", "list-style-position",
            "list-style-type",
            "border-collapse", "border-spacing", "empty-cells", "caption-side",
            "caret-color", "accent-color", "color-scheme", "scrollbar-color",
            "user-select", "-webkit-user-select", "image-rendering",
            "fill", "stroke", "stroke-width", "text-anchor", "paint-order",
            "math-style", "math-shift", "math-depth",
            "-hl-zoom",  // css/zoom.h: what an element hands down of its zoom
        };
        std::unordered_map<std::string, uint8_t> m;
        for (const char* k : kPaintOnly) m[k] |= PROP_PAINT_ONLY;
        for (const char* k : kInherited) m[k] |= PROP_INHERITED;
        for (const auto& def : htmlayout::css::knownProperties())
            if (def.inherited) m[def.name] |= PROP_INHERITED;
        return m;
    }();
    auto it = kFlags.find(p);
    return it == kFlags.end() ? 0 : it->second;
}

// Two questions the caller asks of a re-resolve, answered in one walk:
//   layoutAffecting — did any layout-affecting property differ? (paint-only
//     props ignored, so a :hover that only recolours skips layout.)
//   inherited       — did any inherited property differ? i.e. can this
//     re-resolve have changed a descendant's style.
struct StyleChange {
    bool layoutAffecting = false;
    bool inherited = false;
};

// Combined single-pass diff replacing the old separate layoutAffectingChanged /
// inheritedChanged, each of which walked both maps in full (four traversals) and
// paid the property classification and the cross-map find() twice per key. Here
// each key is visited once, classified once for each question, and the expensive
// find() is skipped entirely when neither question cares about the key.
//
// `wantLayout` lets the caller drop the layout-affecting question when the whole
// tree is already queued for relayout (fullLayout_) — the diff would tell it
// nothing. When false, `.layoutAffecting` stays false and its classification is
// never run, and the walk short-circuits as soon as the inherited answer is in.
// Did where the element is hit move, without its geometry changing? The
// transform properties are paint-only, but hit testing folds them into its
// cached bounds (see Element::markHitBoundsDirty).
inline bool hitTransformChanged(const htmlayout::css::ComputedStyle& a,
                                const htmlayout::css::ComputedStyle& b) {
    // (perspective moves what is inside, which is in its bounds.)
    static const char* kProps[] = {"transform", "transform-origin", "translate", "rotate", "scale", "offset-path",
                                   "perspective", "perspective-origin"};
    for (const char* k : kProps) {
        auto ia = a.find(k), ib = b.find(k);
        const bool ha = ia != a.end(), hb = ib != b.end();
        if (ha != hb || (ha && ia->second != ib->second)) return true;
    }
    // In depth or flattened, what is inside is seen elsewhere, and
    // preserve-3d is the containing block of the fixed boxes in it.
    if (htmlayout::css::asksForDepth(a) != htmlayout::css::asksForDepth(b) ||
        htmlayout::css::preserves3D(a) != htmlayout::css::preserves3D(b))
        return true;
    // These, set or not, say whether the fixed boxes inside are placed against
    // it (establishesFixedContainingBlock): what they are set to does not matter.
    const auto isSet = [](const htmlayout::css::ComputedStyle& s, const char* k, const char* none) {
        auto it = s.find(k);
        return it != s.end() && !it->second.empty() && it->second != none;
    };
    for (const char* k : {"filter", "backdrop-filter"})
        if (isSet(a, k, "none") != isSet(b, k, "none")) return true;
    if (isSet(a, "will-change", "auto") != isSet(b, "will-change", "auto")) return true;
    // Where on its offset-path it is: read only for a box that has one.
    auto path = b.find("offset-path");
    if (path == b.end() || path->second.empty() || path->second == "none") return false;
    for (const char* k : {"offset-distance", "offset-rotate", "offset-anchor", "offset-position"}) {
        auto ia = a.find(k), ib = b.find(k);
        const bool ha = ia != a.end(), hb = ib != b.end();
        if (ha != hb || (ha && ia->second != ib->second)) return true;
    }
    return false;
}

inline StyleChange classifyStyleChange(const htmlayout::css::ComputedStyle& a,
                                       const htmlayout::css::ComputedStyle& b,
                                       bool wantLayout) {
    StyleChange c;
    bool layoutDone = !wantLayout;   // "already answered" ⇒ skip the layout half

    // Inherited custom properties are not in the maps: they are a set shared by
    // pointer down the tree (see htmlayout ComputedStyle). A different pointer
    // means an ancestor's tokens changed, and every var() below may resolve
    // differently — an inherited change, exactly like a changed `color`.
    if (a.inheritedVars != b.inheritedVars) c.inherited = true;
    // Children compute another `display` as the items of a flex or grid
    // container than they do elsewhere (blockification).
    const auto holdsItems = [](const htmlayout::css::ComputedStyle& style) {
        const auto it = style.find("display");
        return it != style.end() && (it->second.ends_with("flex") || it->second.ends_with("grid"));
    };
    if (holdsItems(a) != holdsItems(b)) c.inherited = true;

    // New or changed: every key in b, compared against a.
    for (const auto& [k, v] : b) {
        const uint8_t f = propFlags(k);                      // one lookup, both flags
        const bool inhRelevant = !c.inherited && (f & PROP_INHERITED);
        const bool layRelevant = !layoutDone && !(f & PROP_PAINT_ONLY);
        if (!inhRelevant && !layRelevant) continue;          // neither cares — no find
        auto it = a.find(k);
        if (it != a.end() && it->second == v) continue;      // unchanged
        if (inhRelevant) c.inherited = true;                 // added or changed
        if (layRelevant) { c.layoutAffecting = true; layoutDone = true; }
        if (c.inherited && layoutDone) return c;             // both answered
    }
    // Removed: keys in a that no longer appear in b.
    for (const auto& [k, v] : a) {
        const uint8_t f = propFlags(k);
        const bool inhRelevant = !c.inherited && (f & PROP_INHERITED);
        const bool layRelevant = !layoutDone && !(f & PROP_PAINT_ONLY);
        if (!inhRelevant && !layRelevant) continue;
        if (b.find(k) != b.end()) continue;                  // still present
        if (inhRelevant) c.inherited = true;
        if (layRelevant) { c.layoutAffecting = true; layoutDone = true; }
        if (c.inherited && layoutDone) return c;
    }
    return c;
}

} // namespace bro::dom
