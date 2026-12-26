// CSS 2.1 Appendix E stacking-context classification and tree construction
// for DrawTraversal.

#include "layout/draw_traversal_internal.h"
#include "dom/anchor_follow.h"
#include "dom/document.h"
#include "dom/element_geometry.h"
#include "dom/element_scroll.h"
#include "dom/node.h"

#include <algorithm>
#include <cstdlib>
#include <functional>
#include <string_view>
#include <unordered_set>

namespace bro::layout {

namespace {

const std::string& styleProp(const htmlayout::css::ComputedStyle& s,
                             const char* name, const std::string& fallback) {
    auto it = s.find(name);
    return (it != s.end()) ? it->second : fallback;
}

bool isPositioned(const htmlayout::css::ComputedStyle& s) {
    auto it = s.find("position");
    if (it == s.end()) return false;
    const std::string& p = it->second;
    return p == "relative" || p == "absolute" || p == "fixed" || p == "sticky";
}

using dom::establishesFixedContainingBlock;

// Whether z-index is for this box: a positioned one, or an item of a flex or
// grid container.
bool takesZIndex(const dom::Element* elem) {
    if (isPositioned(elem->computedStyle())) return true;
    const dom::Element* parent = elem->layoutParent();
    if (!parent) return false;
    const auto& s = parent->computedStyle();
    const auto it = s.find("display");
    return it != s.end() && (it->second.ends_with("flex") || it->second.ends_with("grid"));
}

// Whether will-change names a property that makes a stacking context when set.
bool willStack(const htmlayout::css::ComputedStyle& s) {
    const auto it = s.find("will-change");
    if (it == s.end()) return false;
    const std::string_view names = it->second;
    for (size_t at = 0; at < names.size();) {
        const size_t end = std::min(names.find_first_of(", ", at), names.size());
        const std::string_view name = names.substr(at, end - at);
        for (const std::string_view later :
             {"opacity", "isolation", "clip-path", "mask", "mask-image", "mix-blend-mode", "z-index", "position"})
            if (name == later) return true;
        at = end + 1;
    }
    return false;
}

} // namespace

// The containing block an absolutely positioned box is laid out and clipped
// against: its nearest positioned ancestor. Null means the initial containing
// block, i.e. nothing between it and the document clips it.
dom::Element* absoluteContainingBlock(dom::Element* elem) {
    for (auto* e = elem ? elem->layoutParent() : nullptr; e; e = e->layoutParent()) {
        if (isPositioned(e->computedStyle())) return e;
        // A transform (and friends) makes an element the containing block for
        // *all* positioned descendants, not just fixed ones.
        if (establishesFixedContainingBlock(e)) return e;
    }
    return nullptr;
}

// The containing block a fixed box is laid out and clipped against: the
// viewport, unless an ancestor took the job with a transform, a filter, a
// perspective, or a containment that implies one. Null means the viewport,
// which is the ordinary case and the reason a fixed box escapes every
// scrolling ancestor above it.
dom::Element* fixedContainingBlock(dom::Element* elem) {
    for (auto* e = elem ? elem->layoutParent() : nullptr; e; e = e->layoutParent())
        if (establishesFixedContainingBlock(e)) return e;
    return nullptr;
}

// Returns true if z-index is the literal keyword 'auto' (or absent).
// Out-parameter outZ holds the parsed integer (0 when auto/absent/invalid).
bool getZIndex(const htmlayout::css::ComputedStyle& s, int& outZ) {
    auto it = s.find("z-index");
    if (it == s.end() || it->second.empty() || it->second == "auto") {
        outZ = 0;
        return true; // is auto
    }
    char* end = nullptr;
    long v = std::strtol(it->second.c_str(), &end, 10);
    if (end == it->second.c_str()) {
        outZ = 0;
        return true;
    }
    outZ = static_cast<int>(v);
    return false;
}

// An element inside an <svg>, which the SVG painter draws in document order
// with its opacity, transform, clip and filter. Not an outermost <svg>, which
// is a box, nor what a foreignObject holds, which are boxes again.
static bool paintedBySvg(const dom::Element* elem) {
    if (elem->ns() != dom::Element::Namespace::SVG) return false;
    const dom::Element* parent = elem->parentElement();
    return parent && parent->ns() == dom::Element::Namespace::SVG && parent->tagName() != "FOREIGNOBJECT" &&
           parent->tagName() != "foreignObject";
}

// Returns true if this element creates a new stacking context.
bool createsStackingContext(dom::Element* elem, bool isRoot) {
    if (isRoot) return true; // root element always creates SC
    if (paintedBySvg(elem)) return false;
    auto& s = elem->computedStyle();

    // position: fixed / sticky → always SC
    auto posIt = s.find("position");
    std::string pos = (posIt != s.end()) ? posIt->second : "static";
    if (pos == "fixed" || pos == "sticky") return true;

    // position: relative/absolute, or a flex or grid item, with z-index != auto → SC
    if (int z = 0; !getZIndex(s, z) && takesZIndex(elem)) return true;

    // What holds fixed boxes does: a filter, a perspective, layout or paint
    // containment, and will-change naming what would.
    if (establishesFixedContainingBlock(elem) || willStack(s)) return true;

    // opacity < 1
    auto opIt = s.find("opacity");
    if (opIt != s.end() && !opIt->second.empty()) {
        float op = std::strtof(opIt->second.c_str(), nullptr);
        if (op < 1.0f) return true;
    }

    // transform / translate / rotate / scale != none
    if (hasAnyTransform(s))
        return true;

    // transform-style: preserve-3d, and a box that hides its back in one that
    // keeps depth: it shows or not on its own.
    if (htmlayout::css::asksForDepth(s)) return true;
    if (htmlayout::css::hidesBackface(s)) {
        const dom::Element* parent = elem->layoutParent();
        if (parent && htmlayout::css::preserves3D(parent->computedStyle())) return true;
    }

    // filter != none
    auto fIt = s.find("filter");
    if (fIt != s.end() && !fIt->second.empty() && fIt->second != "none")
        return true;

    // backdrop-filter != none (CSS Filter Effects 2): its backdrop is drawn
    // as the root's first paint, so the element has to be one.
    auto bfIt = s.find("backdrop-filter");
    if (bfIt != s.end() && !bfIt->second.empty() && bfIt->second != "none")
        return true;

    // mask-image != none
    if (hasMaskImage(s)) return true;

    // clip-path != none (CSS Masking §5): its shape clips the whole subtree,
    // positioned descendants too, so the element is one.
    auto cpIt = s.find("clip-path");
    if (cpIt != s.end() && !cpIt->second.empty() && cpIt->second != "none") return true;

    // isolation: isolate
    auto isoIt = s.find("isolation");
    if (isoIt != s.end() && isoIt->second == "isolate") return true;

    // mix-blend-mode != normal
    auto mbIt = s.find("mix-blend-mode");
    if (mbIt != s.end() && !mbIt->second.empty() && mbIt->second != "normal")
        return true;

    return false;
}

std::unique_ptr<StackingContext> DrawTraversal::buildStackingContextTree(
    dom::Element* root, float scrollX, float scrollY) {
    auto rootSC = std::make_unique<StackingContext>();
    rootSC->root = root;
    rootSC->offsetX = scrollX;
    rootSC->offsetY = scrollY;
    rootSC->zIndex = 0;
    rootSC->zIsAuto = true;
    rootSC->treeOrder = 0;

    int dfsCounter = 1;

    // The document's top layer, when this pass paints the whole document.
    std::unordered_set<const dom::Element*> topLayerSet;
    topLayerSCs_.clear();
    if (dom::Document* doc = root->document(); doc && doc->documentElement() == root) {
        for (const dom::Element* e : doc->topLayerPainted()) topLayerSet.insert(e);
    }
    // The shell's window frames, painted with their windows instead.
    std::unordered_set<const dom::Element*> frameSet;
    frameSCs_.clear();
    frameOverlaySCs_.clear();
    if (shellClientWindows_ && clientSlots_)
        for (const auto& s : *clientSlots_)
            if (s.frame) frameSet.insert(s.frame);

    // Compute the border-box clip rect contributed by `elem` if it has overflow
    // clipping on either axis. Mirrors the overflow clip drawElementContent
    // applies in the in-flow walk.
    auto elementClipRect = [](dom::Element* elem, float offX, float offY,
                              ClipRect& out) -> bool {
        auto& style = elem->computedStyle();
        std::string ox = getOverflowX(style);
        std::string oy = getOverflowY(style);
        if (!overflowAxisClips(ox) && !overflowAxisClips(oy)) return false;
        // Same viewport-propagation rule as the in-flow walker: the donor's
        // clip is the viewport's, so it contributes no rect here either.
        if (overflowBelongsToViewport(elem)) return false;
        auto& box = elem->layoutBox();
        out.bx = box.contentRect.x + offX - box.padding.left - box.border.left;
        out.by = box.contentRect.y + offY - box.padding.top - box.border.top;
        out.bw = box.fullWidth();
        out.bh = box.fullHeight();
        out.radii = getRadii(style, out.bw, out.bh);
        out.owner = elem;
        return true;
    };

    // Drop the ancestor clips an out-of-flow box escapes.
    auto clipsFor = [](dom::Element* elem, const std::string& position,
                       const std::vector<ClipRect>& chain) -> std::vector<ClipRect> {
        if (position != "absolute" && position != "fixed") return chain;
        if (chain.empty()) return chain;

        dom::Element* cb = (position == "fixed") ? fixedContainingBlock(elem)
                                                 : absoluteContainingBlock(elem);
        if (!cb) return {};

        std::unordered_set<const dom::Element*> allowed;
        for (auto* e = cb; e; e = e->layoutParent()) allowed.insert(e);

        std::vector<ClipRect> kept;
        kept.reserve(chain.size());
        for (const auto& c : chain)
            if (c.owner && allowed.count(c.owner)) kept.push_back(c);
        return kept;
    };

    const uint64_t scanEpoch = dom::Element::paintEpoch();
    const bool canSkipScanned = topLayerSet.empty() && frameSet.empty() && !capturedSet_;

    std::function<bool(dom::Element*, StackingContext*, float, float,
                       const std::vector<ClipRect>&, bool)> visit;
    visit = [&](dom::Element* elem, StackingContext* currentSC,
                float offX, float offY,
                const std::vector<ClipRect>& ancestorClips,
                bool inPositionedNonSC) -> bool {
        if (!elem) return false;
        // Neither it nor anything in it is lifted out of the flow, as it was.
        if (canSkipScanned && elem->stackScanClear()) return false;
        auto& style = elem->computedStyle();

        // display:none → don't paint, don't descend. Flow-collapsed content
        // (closed <details> body) and what a line clamp cut never paint either.
        auto dispIt = style.find("display");
        auto fcIt = style.find("-x-flow-collapse");
        if ((dispIt != style.end() && dispIt->second == "none") ||
            (fcIt != style.end() && fcIt->second == "collapse") || elem->layoutBox().clampHidden) {
            elem->setStackScan(scanEpoch, false, true);
            return false;
        }

        static const std::vector<ClipRect> kNoClips;
        StackingContext topHolder;
        const bool inTopLayer = elem != root && topLayerSet.count(elem) != 0;
        StackingContext frameHolder;
        const bool isFrame = elem != root && !inTopLayer && frameSet.count(elem) != 0;
        if (isFrame) currentSC = &frameHolder;
        const dom::Element* overlayFrame = nullptr;
        if (!isFrame && !inTopLayer && !frameSet.empty() && elem != root &&
            elem->hasAttribute("data-window-overlay")) {
            for (dom::Element* p = elem->parentElement(); p; p = p->parentElement())
                if (frameSet.count(p)) {
                    overlayFrame = p;
                    break;
                }
        }
        const bool isOverlay = overlayFrame != nullptr;
        StackingContext overlayHolder;
        if (isOverlay) currentSC = &overlayHolder;
        if (inTopLayer) {
            topLayerOffset(elem, offX, offY);
            currentSC = &topHolder;
        } else if (elem != root) {
            auto posIt = style.find("position");
            if (posIt != style.end() && posIt->second == "fixed" &&
                !fixedContainingBlock(elem))
                topLayerOffset(elem, offX, offY);
            if (posIt != style.end() && posIt->second == "sticky") {
                const dom::AbsolutePoint d = dom::stickyOffset(elem);
                offX += d.x;
                offY += d.y;
            }
        }
        if (elem->layoutBox().anchor) {
            if (dom::anchorHides(elem->layoutBox())) {
                skipSet_.insert(elem);
                return true;
            }
            const dom::AbsolutePoint d = dom::anchorOffset(elem->layoutBox());
            offX += d.x;
            offY += d.y;
        }
        // One recorded into a picture of its own (drawCaptured).
        const bool captured = capturedSet_ && elem != root && capturedSet_->count(elem) != 0;
        const std::vector<ClipRect>& inClips = (inTopLayer || isFrame || isOverlay || captured) ? kNoClips : ancestorClips;

        auto& box = elem->layoutBox();
        float x = box.contentRect.x + offX;
        float y = box.contentRect.y + offY;
        float childOffX = x - dom::clampedScrollLeftOf(elem);
        float childOffY = y - dom::clampedScrollTopOf(elem);

        bool isThisRoot = (elem == root);
        bool isSC = inTopLayer || isFrame || isOverlay || captured || createsStackingContext(elem, isThisRoot);
        const bool inSvg = paintedBySvg(elem);
        bool positioned = !inSvg && isPositioned(style);
        auto floatIt = style.find("float");
        bool isFloat = (!inSvg && floatIt != style.end() && !floatIt->second.empty() && floatIt->second != "none");

        static const std::string kStatic = "static";
        const std::string& elemPosition = styleProp(style, "position", kStatic);
        std::vector<ClipRect> ownClips = clipsFor(elem, elemPosition, inClips);

        StackingContext* descendantSC = currentSC;
        bool childInPositionedNonSC = inPositionedNonSC;

        if (isSC && !isThisRoot) {
            auto sc = std::make_unique<StackingContext>();
            sc->root = elem;
            sc->offsetX = offX;
            sc->offsetY = offY;
            sc->zIsAuto = getZIndex(style, sc->zIndex);
            if (!sc->zIsAuto && !takesZIndex(elem)) {
                sc->zIsAuto = true;
                sc->zIndex = 0;
            }
            sc->treeOrder = dfsCounter++;
            sc->ancestorClips = ownClips;
            sc->captured = captured;
            descendantSC = sc.get();
            currentSC->children.push_back(std::move(sc));
            skipSet_.insert(elem);
            childInPositionedNonSC = false;
        } else if (positioned && !isThisRoot) {
            StackingContext::PositionedEntry pe;
            pe.elem = elem;
            pe.offsetX = offX;
            pe.offsetY = offY;
            pe.tieBreaker = dfsCounter++;
            pe.ancestorClips = ownClips;
            currentSC->positionedNonSC.push_back(std::move(pe));
            skipSet_.insert(elem);
            childInPositionedNonSC = true;
        } else if (isFloat && !isThisRoot && !inPositionedNonSC) {
            StackingContext::PositionedEntry fe;
            fe.elem = elem;
            fe.offsetX = offX;
            fe.offsetY = offY;
            fe.tieBreaker = dfsCounter++;
            fe.ancestorClips = ownClips;
            currentSC->floatsNonSC.push_back(std::move(fe));
            skipSet_.insert(elem);
        }
        const bool selfEntry = !isThisRoot && (isSC || positioned || (isFloat && !inPositionedNonSC));

        if (canSkipScanned && elem->stackScanEpoch() != 0 && !elem->stackScanFoundAny() &&
            elem->paintStamp() < elem->stackScanEpoch())
            return selfEntry;

        std::vector<ClipRect> childClips;
        ClipRect selfClip;
        bool selfClips = elementClipRect(elem, offX, offY, selfClip);
        if (isSC && !isThisRoot) {
            if (selfClips) childClips.push_back(selfClip);
        } else {
            childClips = ownClips;
            if (selfClips) childClips.push_back(selfClip);
        }

        bool foundAny = false;
        elem->forEachComposedChild([&](dom::Element* child) {
            if (visit(child, descendantSC, childOffX, childOffY, childClips, childInPositionedNonSC)) foundAny = true;
        });
        // (Whether one that hides its back is lifted out is its parent's to say.)
        elem->setStackScan(scanEpoch, foundAny, !isSC && !positioned && !isFloat && !box.anchor &&
                                                    !htmlayout::css::hidesBackface(style));

        if (inTopLayer && !topHolder.children.empty()) {
            topLayerSCs_[elem] = std::move(topHolder.children.back());
        }
        if (isFrame && !frameHolder.children.empty()) {
            frameSCs_[elem] = std::move(frameHolder.children.back());
        }
        if (isOverlay && !overlayHolder.children.empty()) {
            frameOverlaySCs_[overlayFrame].push_back(std::move(overlayHolder.children.back()));
        }
        return selfEntry || foundAny;
    };

    auto& rootStyle = root->computedStyle();
    auto rDisp = rootStyle.find("display");
    if (rDisp != rootStyle.end() && rDisp->second == "none") return nullptr;

    auto& rbox = root->layoutBox();
    float rx = rbox.contentRect.x + scrollX;
    float ry = rbox.contentRect.y + scrollY;
    float rChildOffX = rx - dom::clampedScrollLeftOf(root);
    float rChildOffY = ry - dom::clampedScrollTopOf(root);
    std::vector<ClipRect> rootClips;
    {
        ClipRect cr;
        if (elementClipRect(root, scrollX, scrollY, cr)) rootClips.push_back(cr);
    }
    for (auto* child : root->composedChildNodes()) {
        if (child && child->nodeType() == dom::NodeType::Element) {
            visit(static_cast<dom::Element*>(child),
                  rootSC.get(), rChildOffX, rChildOffY, rootClips, false);
        }
    }

    return rootSC;
}

} // namespace bro::layout
