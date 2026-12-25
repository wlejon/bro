#pragma once

#include "css/cascade.h"

#include <cstdint>
#include <string>

namespace bro::dom {

// What the viewer asks of every page (Document::setViewerPrefs).
struct ViewerPrefs {
    bool reducedMotion = false;
    std::string contrast = "no-preference";   // more, less, custom
    bool forcedColors = false;
    bool reducedTransparency = false;
    htmlayout::css::UserStyle userStyle;
    // The viewer's own sheet, at the user origin (focus rings): a page's
    // normal rules beat it, its !important ones beat the page's.
    std::string userCss;
    // CSS transitions' and animations' durations and delays times this (0:
    // they finish at once).
    float animationScale = 1.0f;
    bool operator==(const ViewerPrefs& o) const {
        return reducedMotion == o.reducedMotion && contrast == o.contrast && forcedColors == o.forcedColors &&
               reducedTransparency == o.reducedTransparency && userStyle == o.userStyle && userCss == o.userCss &&
               animationScale == o.animationScale;
    }
};

// What the style + layout passes have cost since the last reset. Accumulates
// across passes so a caller can bracket a whole scenario (a drag, a frame, a
// hundred flushes) and read one total. Surfaced by headless `perf.stats()`.
//
// The counts matter more than the milliseconds. `nodesLaidOut` against
// `nodesReused` says whether the incremental layout is working at all, and
// `measureCalls` says whether the cost is text shaping — a pass that changes
// one element and lays out four thousand nodes has an invalidation bug, not
// a speed problem, and only the counts show that.
struct DocumentPerf {
    double styleMs = 0;        // resolveStyles(): cascade + computed-style diff
    double cascadeMs = 0;      //   of which: Cascade::resolve() per element
    double styleDiffMs = 0;    //   of which: old/new computed-style diff
    double styleManagersMs = 0;//   of which: transition/animation hooks + overrides
    double genContentMs = 0;   //   of which: ::before/::after resolution
    double buildMs = 0;        // rebuilding the whole layout tree from the DOM
    double invalidateMs = 0;   // carrying element dirt in, incl. per-element rebuilds
    double layoutMs = 0;       // htmlayout::layout::layoutTree(), which is:
    double layoutTreeMs = 0;   //   in-flow layout (the incremental part)
    double layoutAbsMs = 0;    //   positioning absolute/fixed boxes
    double layoutHitMs = 0;    //   caching per-node subtree hit bounds
    double syncMs = 0;         // writing boxes back onto elements
    uint64_t passes = 0;       // performLayout() calls
    uint64_t treeRebuilds = 0; // layout subtrees rebuilt from the DOM
    uint64_t layoutSubtreesKept = 0; // element layout subtrees those rebuilds kept (or took back from a removed element)
    uint64_t elementsStyled = 0;
    // Of elementsStyled, by how the style was arrived at (dom/style_share.h):
    uint64_t stylesKept = 0;     //   inputs unchanged: the style it had stands
    uint64_t stylesShared = 0;   //   copied from an element with equal inputs
    uint64_t stylesResolved = 0; //   resolved in full by the cascade
    uint64_t pseudoResolves = 0; // Cascade::resolvePseudo() calls (before/after)
    uint64_t nodesLaidOut = 0;
    uint64_t nodeVisits = 0;
    uint64_t nodeRevisitsSkipped = 0; // same-pass re-visits answered from the box
    uint64_t nodesReused = 0;
    uint64_t flowSteps = 0;    // children of long block lists the flow was run over
    uint64_t flowBounds = 0;   // ... and those whose hit bounds were looked at
    uint64_t boxesSynced = 0;  // boxes looked at to write layout back to elements
    uint64_t measureCalls = 0;
    uint64_t styleLookups = 0; // styleVal() map lookups inside layoutTree()
    // Why nodes were relaid rather than reused, by first failing condition:
    // real dirt vs. a changed layout input cascading down a clean subtree.
    uint64_t reuseFailDirty = 0;
    uint64_t reuseFailAvailW = 0;
    uint64_t reuseFailAvailH = 0;
    uint64_t reuseFailOverride = 0;
    double totalMs() const { return styleMs + buildMs + invalidateMs + layoutMs + syncMs; }
};

} // namespace bro::dom
