// The DrawTraversal driver: draw() builds the stacking-context tree (CSS 2.1
// Appendix E) and paints it in the seven-step order, handing each box to
// drawElementContent (draw_traversal_element.cpp). The per-feature painters
// live in the sibling draw_traversal_*.cpp files.

#include "layout/draw_traversal_internal.h"
#include "layout/formatting_context.h"
#include "layout/svg_paint.h"
#include "dom/document.h"
#include "dom/element_geometry.h"
#include "dom/element_scroll.h"
#include "dom/highlight_registry.h"
#include "dom/node.h"
#include "render/recording_renderer.h"

#include <algorithm>
#include <functional>
#include <unordered_set>
#include <utility>

namespace bro::layout {

DrawTraversal::DrawTraversal(render::Renderer* renderer)
    : renderer_(renderer) {
    recorder_ = dynamic_cast<render::RecordingRenderer*>(renderer);
}

static render::RoundedClip roundedClip(float x, float y, float w, float h, const render::Radii& radii) {
    render::RoundedClip out{x, y, w, h};
    std::copy_n(radii.x, 4, out.rx);
    std::copy_n(radii.y, 4, out.ry);
    return out;
}

// Whether a corner of `r` takes anything off what is shown at `q`: one of the
// quad's own corners is outside its curve.
static bool cutsCorner(const render::RoundedClip& r, const render::LayerQuad& q) {
    for (int i = 0; i < 4; ++i) {
        if (r.rx[i] <= 0.0f || r.ry[i] <= 0.0f) continue;
        const bool right = i == 1 || i == 2, below = i >= 2;
        // How far into the corner's square the quad reaches, from its centre.
        const float dx = right ? q.x + q.w - (r.x + r.w - r.rx[i]) : r.x + r.rx[i] - q.x;
        const float dy = below ? q.y + q.h - (r.y + r.h - r.ry[i]) : r.y + r.ry[i] - q.y;
        if (dx <= 0.0f || dy <= 0.0f) continue;
        if ((dx * dx) / (r.rx[i] * r.rx[i]) + (dy * dy) / (r.ry[i] * r.ry[i]) > 1.0f) return true;
    }
    return false;
}

void DrawTraversal::snapClip(float& x, float& y, float& w, float& h) const {
    if (snapScale_ <= 0.0f || transformDepth_ > 0) return;
    const float s = snapScale_;
    const float l = std::round((x + snapOriginX_) * s), t = std::round((y + snapOriginY_) * s);
    const float r = std::round((x + w + snapOriginX_) * s), b = std::round((y + h + snapOriginY_) * s);
    x = l / s - snapOriginX_;
    y = t / s - snapOriginY_;
    w = (r - l) / s;
    h = (b - t) / s;
    spanSnapped_ = true;
}

void DrawTraversal::pushClipRect(float x, float y, float w, float h, const render::Radii& radii) {
    render::RoundedClip round;
    if (!radii.isZero()) round = roundedClip(x, y, w, h, radii);
    // Intersect with the current effective clip so the new top stays the
    // running intersection (empty intersections collapse to zero area). A clip
    // from outside a transform is in other coordinates than one inside it.
    if (!clipRectStack_.empty() && clipRectStack_.back().depth == transformDepth_) {
        const ClipBox& t = clipRectStack_.back();
        float nx = std::max(x, t.x);
        float ny = std::max(y, t.y);
        float nr = std::min(x + w, t.x + t.w);
        float nb = std::min(y + h, t.y + t.h);
        w = std::max(0.0f, nr - nx);
        h = std::max(0.0f, nb - ny);
        x = nx; y = ny;
    }
    clipRectStack_.push_back({x, y, w, h, transformDepth_, round});
}

bool DrawTraversal::currentClipRect(float& x, float& y, float& w, float& h) const {
    if (clipRectStack_.empty()) return false;
    const ClipBox& t = clipRectStack_.back();
    x = t.x; y = t.y; w = t.w; h = t.h;
    return true;
}

bool DrawTraversal::quadClipRect(const dom::Element* elem, float& x, float& y, float& w, float& h) const {
    if (transformDepth_ == 0 || !elem) return currentClipRect(x, y, w, h);
    // The clips from outside every transform (the stack holds a running
    // intersection: the last of them is all of them)...
    bool clipped = false;
    for (auto it = clipRectStack_.rbegin(); it != clipRectStack_.rend(); ++it)
        if (it->depth == 0) {
            x = it->x; y = it->y; w = it->w; h = it->h;
            clipped = true;
            break;
        }
    // ...and each clipping ancestor's padding box, projected as the quad is.
    for (const dom::Element* a = elem->layoutParent(); a; a = a->layoutParent()) {
        if (!dom::elementClipsOverflow(a) && !dom::elementClipsOverflowX(a)) continue;
        const dom::AbsoluteRect b = dom::absoluteBorderBox(a);
        const auto& lb = a->layoutBox();
        const float bx = b.x + rootOffsetX_ + lb.border.left, by = b.y + rootOffsetY_ + lb.border.top;
        const float bw = std::max(0.0f, b.width - lb.border.left - lb.border.right);
        const float bh = std::max(0.0f, b.height - lb.border.top - lb.border.bottom);
        if (!clipped) {
            x = bx; y = by; w = bw; h = bh;
            clipped = true;
            continue;
        }
        const float nx = std::max(x, bx), ny = std::max(y, by);
        w = std::max(0.0f, std::min(x + w, bx + bw) - nx);
        h = std::max(0.0f, std::min(y + h, by + bh) - ny);
        x = nx;
        y = ny;
    }
    return clipped;
}

render::LayerQuad DrawTraversal::quadOf(const dom::Element* elem) const {
    const auto box = dom::absoluteContentBox(elem);
    render::LayerQuad q;
    q.x = box.x + rootOffsetX_;
    q.y = box.y + rootOffsetY_;
    q.w = box.width;
    q.h = box.height;
    if (!quadClipRect(elem, q.clipX, q.clipY, q.clipW, q.clipH)) q.clipW = q.clipH = -1.0f;
    q.alpha = layerAlpha_;
    addRounds(elem, q);
    return q;
}

void DrawTraversal::addRounds(const dom::Element* elem, render::LayerQuad& q) const {
    const auto add = [&](const render::RoundedClip& r) {
        if (q.roundCount < render::LayerQuad::kRounds && cutsCorner(r, q) &&
            (q.roundCount == 0 || !(q.rounds[q.roundCount - 1] == r)))
            q.rounds[q.roundCount++] = r;
    };
    // A box as laid out, and where it is seen: its radii are scaled as it is.
    const auto placed = [](float x, float y, float w, float h, float laidW, float laidH, render::Radii radii) {
        const float sx = laidW > 0.0f ? w / laidW : 1.0f, sy = laidH > 0.0f ? h / laidH : 1.0f;
        for (float& v : radii.x) v *= sx;
        for (float& v : radii.y) v *= sy;
        return roundedClip(x, y, w, h, radii);
    };
    const auto& box = elem->layoutBox();
    if (const render::Radii own = contentRadii(elem->computedStyle(), box); !own.isZero())
        add(placed(q.x, q.y, q.w, q.h, box.contentRect.width, box.contentRect.height, own));
    if (transformDepth_ == 0) {
        for (auto it = clipRectStack_.rbegin(); it != clipRectStack_.rend(); ++it)
            if (it->round.w > 0.0f) add(it->round);
        return;
    }
    // (As quadClipRect finds the clips.)
    for (const dom::Element* a = elem->layoutParent(); a; a = a->layoutParent()) {
        if (!dom::elementClipsOverflow(a) && !dom::elementClipsOverflowX(a)) continue;
        const auto& lb = a->layoutBox();
        const render::Radii radii = getRadii(a->computedStyle(), lb.fullWidth(), lb.fullHeight());
        if (radii.isZero()) continue;
        const dom::AbsoluteRect b = dom::absoluteBorderBox(a);
        add(placed(b.x + rootOffsetX_, b.y + rootOffsetY_, b.width, b.height, lb.fullWidth(), lb.fullHeight(), radii));
    }
}

void DrawTraversal::breakLayer(dom::Element* elem, const htmlayout::layout::Rect& content,
                               const render::LayerSource& source) {
    if (!layerBreakCb_) return;
    LayerBreak lb;
    lb.element = elem;
    lb.source = source;
    lb.localX = content.x, lb.localY = content.y, lb.localW = content.width, lb.localH = content.height;
    lb.quad = quadOf(elem);
    const render::Radii radii = contentRadii(elem->computedStyle(), elem->layoutBox());
    if (radii.isZero()) {
        layerBreakCb_(lb);
        return;
    }
    renderer_->save();
    renderer_->setClipRRect(content.x, content.y, content.width, content.height, radii);
    layerBreakCb_(lb);
    renderer_->restore();
}

void DrawTraversal::draw(dom::Element* root, float scrollX, float scrollY,
                         int viewportW, int viewportH, int viewportTop) {
    if (!root || !renderer_) return;
    // Radii, gradients and the like are resolved as they are drawn.
    if (const dom::Document* doc = root->document()) doc->useLengthBases();
    viewportW_ = viewportW;
    viewportH_ = viewportH;
    viewportTop_ = viewportTop;
    // The root offset args double as the document→surface translation for
    // this pass. The app document draws into content-sized layer surfaces in
    // content space, so the engine passes (0, −scrollY); system panels pass
    // (0, 0) in window space. The engine-reserved inset never enters here —
    // the compositor applies it once when placing app layers.
    rootOffsetX_ = scrollX;
    rootOffsetY_ = scrollY;

    // skipSet_ is rebuilt per draw() — buildStackingContextTree inserts every
    // element that's an SC root or positioned-non-SC for the *current* frame.
    // Without clearing, entries from prior frames stick: an element that was
    // an SC last frame (e.g. .tile-inner with an active scale animation) but
    // isn't this frame (animation completed, transform fell back to none)
    // would remain in skipSet_ and be skipped by the in-flow walker even
    // though it's no longer in the SC tree — its content would vanish.
    skipSet_.clear();
    clipRectStack_.clear();
    passScrollLayers_.clear();
    pieceScroller_ = nullptr;

    // Build the stacking-context tree (CSS 2.1 Appendix E), then paint in the
    // seven-step order. Each SC root paints its own box first, then recurses
    // into negative-z children, then in-flow descendants (via the normal
    // walker, with positioned/SC descendants skipped via skipSet_), then
    // positioned-non-SC descendants and z:auto SC children in tree order,
    // then positive-z child SCs.
    dom::HighlightRegistry::refresh(root->document());
    // A pass's paint epoch: the stacking-context walk and the span cache
    // (paint_cache.h) keep what they saw in it, and anything stamped from now
    // on is newer than that.
    dom::Element::advancePaintEpoch();
    ++drawCount_;
    std::erase_if(childIndexes_, [this](const auto& e) { return e.second->lastDraw + 120 < drawCount_; });
    auto rootSC = buildStackingContextTree(root, scrollX, scrollY);
    // Each box through the span cache, when it is on.
    activeCache_ = beginPaintCache(root);
    spanVolatile_ = SpanMiss::Count;
    spanPinned_ = false;
    spanSnapped_ = false;
    snapOriginX_ = snapOriginY_ = 0.0f;
    transformDepth_ = 0;
    ownedBars_.clear();
    if (rootSC && scrollbarPaint_) assignScrollbars(rootSC.get());
    if (rootSC) paintStackingContext(rootSC.get(), false, true);
    ownedBars_.clear();
    // Then the top layer, above everything, each entry over its ::backdrop.
    if (rootSC) paintTopLayer(root);
    if (activeCache_) prunePaintCache(*activeCache_);
    activeCache_ = nullptr;
    topLayerSCs_.clear();
    frameSCs_.clear();
    frameOverlaySCs_.clear();
}

void DrawTraversal::drawElement(dom::Element* elem, float offsetX, float offsetY) {
    if (!elem) return;
    drawElementContent(elem, offsetX, offsetY);
}

void DrawTraversal::drawSubtree(dom::Element* root, float offsetX, float offsetY) {
    if (!root || !renderer_) return;
    rootOffsetX_ = offsetX;
    rootOffsetY_ = offsetY;
    skipSet_.clear();
    clipRectStack_.clear();
    passScrollLayers_.clear();
    pieceScroller_ = nullptr;
    activeCache_ = nullptr;
    auto rootSC = buildStackingContextTree(root, offsetX, offsetY);
    if (rootSC) {
        scRootSkipWrap_.insert(root);
        paintStackingContext(rootSC.get(), false, false);
        scRootSkipWrap_.erase(root);
    }
}

void DrawTraversal::drawNode(dom::Node* node, float offsetX, float offsetY) {
    if (!node) return;

    if (node->nodeType() == dom::NodeType::Element) {
        // CSS 2.1 Appendix E: subtrees rooted at a child stacking context or at
        // a positioned non-SC descendant are painted out-of-order by the SC
        // walker — skip them when reached via the normal in-flow walk so they
        // don't paint twice (or at the wrong z order).
        auto* el = static_cast<dom::Element*>(node);
        if (skipSet_.count(el)) return;
        drawElementContent(el, offsetX, offsetY);
    } else if (node->nodeType() == dom::NodeType::Text) {
        // Painted in the element it is laid out in: its parent, or the host
        // of the shadow root it is a direct child of (such text was laid out
        // and never painted).
        auto* parent = node->parentNode();
        if (parent && parent->nodeType() == dom::NodeType::DocumentFragment) {
            auto* sr = dynamic_cast<dom::ShadowRoot*>(parent);
            parent = sr ? static_cast<dom::Node*>(sr->host()) : nullptr;
        }
        if (parent && parent->nodeType() == dom::NodeType::Element) {
            drawText(node, static_cast<dom::Element*>(parent), offsetX, offsetY);
        }
    }
}

// ---------------------------------------------------------------------------
// CSS 2.1 Appendix E painting: paint walk (tree builder lives in
// draw_traversal_stacking.cpp)
// ---------------------------------------------------------------------------

void DrawTraversal::paintStackingContext(StackingContext* sc, bool withinPromoted, bool isRoot) {
    if (!sc || !sc->root) return;
    // Recorded apart (drawCaptured), without what places it on the page: its
    // transform, blend mode and backdrop filter.
    const bool captured = sc->captured;
    // A plane of a 3D rendering context: its transform is applied (paintDepth).
    const bool inDepth = std::exchange(depthPlaced_, nullptr) == sc;
    if (captured && sc != capturedRoot_) {
        capturedFound_.push_back(sc);
        return;
    }

    // Paint-mode filter. In the default PaintMode::All (or with no promoted set
    // registered) none of this runs and the remainder is the original single-pass
    // walk, byte-for-byte. Promoted elements are always SC roots, so the only
    // subtree that can be a promoted target is one reached through here.
    if (paintMode_ != PaintMode::All && promotedElements_) {
        bool isPromoted = promotedElements_->count(sc->root) != 0;
        if (paintMode_ == PaintMode::BaseSkipPromoted && isPromoted) {
            // Skip this SC and its ENTIRE subtree (like the canvas early-return),
            // leaving a transparent hole; keep painting siblings / other SCs.
            return;
        }
        if (paintMode_ == PaintMode::PromotedOnly && isPromoted) {
            // Entered a promoted SC root: paint everything from here down (its
            // own transform/opacity wrappers included, so the promoted subtree
            // renders with its current animated transform baked in).
            withinPromoted = true;
        }
    }
    // PromotedOnly, not yet inside a promoted subtree: suppress THIS SC's own
    // painting (wrappers, box/background/borders/text, positioned-non-SC
    // content) but still recurse into child/positioned SCs to reach deeper
    // promoted roots. In All / BaseSkipPromoted this is always false.
    const bool suppressSelf =
        (paintMode_ == PaintMode::PromotedOnly && promotedElements_ && !withinPromoted);
    // Above a promoted root, its transform, opacity, filter and blend still
    // wrap what is painted of it (a bar's fill animating in a panel centred
    // by a transform), though nothing of its own is painted.
    bool wrapsPromoted = false;
    if (suppressSelf)
        for (dom::Element* e : *promotedElements_) {
            for (dom::Element* p = e->layoutParent(); p && !wrapsPromoted; p = p->layoutParent())
                wrapsPromoted = p == sc->root;
            if (wrapsPromoted) break;
        }

    auto& rootStyle = sc->root->computedStyle();
    auto& rootBox = sc->root->layoutBox();
    float rbx = rootBox.contentRect.x + sc->offsetX -
                rootBox.padding.left - rootBox.border.left;
    float rby = rootBox.contentRect.y + sc->offsetY -
                rootBox.padding.top - rootBox.border.top;
    float rbw = rootBox.fullWidth();
    float rbh = rootBox.fullHeight();

    const bool bare = captured || inDepth || scRootSkipWrap_.count(sc->root) != 0;
    // Turned away with its back hidden: nothing of it shows. (One that keeps
    // depth may still show what is in it.)
    const bool depth = !suppressSelf && !(isRoot && shellClientWindows_) && htmlayout::css::preserves3D(rootStyle);
    if (!bare && !depth && htmlayout::css::hidesBackface(rootStyle) && backHidden(sc, ownMatrix(sc))) {
        if (placeNext_ == sc) placeNext_ = nullptr;
        return;
    }
    if (depth && placeNext_ != sc) return paintDepth(sc, withinPromoted, bare);

    // A promoted root painted as it is untransformed and opaque, into a
    // recording of its own, for the compositor to place (setPromotedPlaced):
    // what it paints stays the same while it animates, so it is rastered
    // once. Its parent's walk chose it (placeChild), its clips unpushed.
    const bool placed = placeNext_ == sc;
    if (placed) {
        placeNext_ = nullptr;
        // (Nothing else is added to placedOut_ until this one is painted: the
        // ones inside it are painted in. A deque keeps the recordings put.)
        render::PlacedRecording& rec = placedOut_->emplace_back();
        rec.nodeId = sc->root->nodeId();
        rec.place = placeNextPlacement_;
        recorder_->setBuffer(&rec.commands);
        inPlaced_ = true;
    }
    // Fully transparent: nothing in this stacking context can show.
    if ((!suppressSelf || wrapsPromoted) && !placed && opacityHidesAll(rootStyle)) return;

    // The SC root's transform/opacity/filter must wrap ALL of its descendants'
    // painting — not just step 1 (the in-flow walk). Positioned descendants
    // and nested stacking contexts are part of the same SC subtree and must
    // inherit the SC root's transform. drawElementContent applies these on its
    // own around step 1 only; we need them active for steps 2–7 as well.
    //
    // Strategy: pre-apply the SC root's transform/opacity/filter here, tell
    // drawElementContent to skip its own application, and tear them down after
    // all steps complete. (A placed root's are the compositor's.)

    // mix-blend-mode composites the ENTIRE stacking context against the
    // backdrop. Push it as the outermost layer (before transform/opacity/
    // filter) so the blended group includes all of the SC's painting, and tear
    // it down last.
    bool wrappedBlend = false;
    bool wrappedTransform = false;
    float rootAlpha = 1.0f;
    int filterLayers = 0;
    bool wrappedMask = false;
    bool wrappedClip = false;
    // suppressSelf (PromotedOnly, above a promoted root) skips every wrapper +
    // the SC's own content paint; recursion into children still happens below.
    if (!scRootSkipWrap_.count(sc->root))
    if ((!suppressSelf || wrapsPromoted) && !placed) {
    {
        auto mbIt = rootStyle.find("mix-blend-mode");
        if (!captured && mbIt != rootStyle.end() && !mbIt->second.empty() && mbIt->second != "normal") {
            render::BlendMode bm = parseBlendMode(mbIt->second);
            if (bm != render::BlendMode::Normal) {
                wrappedBlend = true;
                renderer_->saveLayerWithBlend(bm);
            }
        }
    }

    {
        const std::string trStr = bare ? std::string() : boxTransform(sc->root, rootStyle, rbw, rbh);
        const bool hasT = !trStr.empty();
        float persp = bare ? 0.0f : parentPerspective(sc->root);
        bool wants3D = (persp > 0) || (hasT && transformHas3D(trStr));

        if (wants3D) {
            float pbx = 0, pby = 0, pbw = 0, pbh = 0;
            const htmlayout::css::ComputedStyle* perspStyle = nullptr;
            if (auto* parent = sc->root->layoutParent()) {
                auto& pb = parent->layoutBox();
                // sc->offsetX/Y is the parent's content-area absolute origin.
                pbx = sc->offsetX - pb.padding.left - pb.border.left;
                pby = sc->offsetY - pb.padding.top - pb.border.top;
                pbw = pb.fullWidth();
                pbh = pb.fullHeight();
                perspStyle = &parent->computedStyle();
            }
            bool is3D = false;
            auto m4 = buildElementTransform4x4(rootStyle, trStr, rbx, rby, rbw, rbh,
                                               persp, pbx, pby, pbw, pbh,
                                               perspStyle, is3D);
            if (!m4.isIdentity()) {
                wrappedTransform = true;
                renderer_->save();
                if (is3D)
                    renderer_->concat4x4(m4.m);
                else {
                    auto m2 = m4.to2D();
                    renderer_->concat(m2.a, m2.b, m2.c, m2.d, m2.e, m2.f);
                }
            }
        } else if (hasT) {
            auto mat = htmlayout::css::parseTransform(trStr, rbw, rbh);
            if (!mat.isIdentity()) {
                wrappedTransform = true;
                float ox, oy;
                auto toIt = rootStyle.find("transform-origin");
                std::string_view originVal = (toIt != rootStyle.end())
                    ? std::string_view(toIt->second) : std::string_view();
                htmlayout::css::parseTransformOrigin(originVal, rbw, rbh, ox, oy);
                renderer_->save();
                renderer_->translate(rbx + ox, rby + oy);
                renderer_->concat(mat.a, mat.b, mat.c, mat.d, mat.e, mat.f);
                renderer_->translate(-(rbx + ox), -(rby + oy));
            }
        }
    }
    // backdrop-filter: the root's backdrop is what is on the surface under
    // it now, inside its transform but before its opacity/filter layers open
    // (inside them the surface would be an empty layer). Opacity mixes the
    // filtered backdrop over the plain one, as it would the whole element.
    {
        // An invisible element's backdrop is not filtered either.
        auto visIt = rootStyle.find("visibility");
        const bool rootVisible = visIt == rootStyle.end() || visIt->second != "hidden";
        auto bfIt = rootStyle.find("backdrop-filter");
        if (!suppressSelf && !captured && rootVisible && bfIt != rootStyle.end() && !bfIt->second.empty() &&
            bfIt->second != "none") {
            auto filters = parseCSSFilter(bfIt->second, styleCurrentColor(rootStyle),
                shadowLengthContext(sc->root, rootStyle, viewportW_, viewportH_));
            if (!filters.empty()) {
                float opacity = 1.0f;
                auto opIt = rootStyle.find("opacity");
                if (opIt != rootStyle.end())
                    opacity = std::clamp(std::strtof(opIt->second.c_str(), nullptr), 0.0f, 1.0f);
                renderer_->drawBackdropFilter(filters, rbx, rby, rbw, rbh,
                                              getRadii(rootStyle, rbw, rbh), opacity);
            }
        }
    }
    {
        auto opIt = rootStyle.find("opacity");
        if (opIt != rootStyle.end()) rootAlpha = std::clamp(std::strtof(opIt->second.c_str(), nullptr), 0.0f, 1.0f);
        if (rootAlpha < 1.0f) renderer_->saveLayerAlpha(static_cast<uint8_t>(rootAlpha * 255));
    }
    // mask-image: the group its image masks on teardown (filter, then the
    // mask, then opacity: the mask inside the opacity's layer, outside the filter's).
    if (hasMaskImage(rootStyle)) {
        wrappedMask = true;
        renderer_->saveLayerAlpha(255);
    }
    // clip-path: inside the mask and opacity, outside the filter (the filtered
    // group is what is clipped, a drop shadow's spill too), around every step.
    wrappedClip = pushClipPath(*renderer_, rootStyle, rbx, rby, rbw, rbh);
    {
        auto fIt = rootStyle.find("filter");
        if (fIt != rootStyle.end() && !fIt->second.empty() && fIt->second != "none") {
            filterLayers = pushFilterLayers(
                renderer_, sc->root, fIt->second, gfx::Rect::xywh(rbx, rby, rbw, rbh), styleCurrentColor(rootStyle),
                shadowLengthContext(sc->root, rootStyle, viewportW_, viewportH_),
                [this, root = sc->root](const std::string& href) { return paintImage(href, true, root); });
            if (fIt->second.find("url(") != std::string::npos) noteVolatile(SpanMiss::SvgReference);
        }
    }
    } // if (!suppressSelf)
    // No clip under its transform is snapped to device pixels (snapClip).
    const TransformScope transformScope(transformDepth_, wrappedTransform);
    const AlphaScope alphaScope(layerAlpha_, rootAlpha);
    const bool wrappedOpacity = rootAlpha < 1.0f;
    bool didWrap = wrappedBlend || wrappedTransform || wrappedOpacity || filterLayers > 0 || wrappedMask || wrappedClip || placed || captured || inDepth;
    if (didWrap) scRootSkipWrap_.insert(sc->root);
    if (wrappedClip) scRootClipped_.insert(sc->root);

    // Step 1: paint the SC root itself — its background, borders, and in-flow
    // non-positioned non-SC descendants — via the normal walker. The walker
    // consults skipSet_ to avoid descending into SC roots and positioned
    // non-SC descendants (they paint separately below).
    // In PromotedOnly above a promoted root this is suppressed (recursion into
    // children below still runs to reach deeper promoted subtrees).
    if (!suppressSelf) {
        drawElementContent(sc->root, sc->offsetX, sc->offsetY);
        markBarsPainted(sc, nullptr);
    }

    // Step 2: child SCs with z-index < 0, sorted by zIndex then tree order.
    std::vector<StackingContext*> negSCs, autoSCs, posSCs;
    for (auto& c : sc->children) {
        if (!c->zIsAuto && c->zIndex < 0) negSCs.push_back(c.get());
        else if (c->zIsAuto || c->zIndex == 0) autoSCs.push_back(c.get());
        else posSCs.push_back(c.get());
    }
    std::sort(negSCs.begin(), negSCs.end(), [](auto* a, auto* b) {
        if (a->zIndex != b->zIndex) return a->zIndex < b->zIndex;
        return a->treeOrder < b->treeOrder;
    });
    // A child context under its ancestors' clips, or placed by the
    // compositor with those clips its own (placeChild).
    auto paintChild = [this](StackingContext* c, bool within) {
        if (placeChild(c)) {
            paintStackingContext(c, within);
            return;
        }
        pushClips(c->ancestorClips);
        paintStackingContext(c, within);
        popClips(c->ancestorClips);
    };
    {
        std::vector<WalkItem> items;
        for (auto* c : negSCs)
            items.push_back({c->root, [c, withinPromoted, &paintChild]() { paintChild(c, withinPromoted); }});
        paintWalkItems(items);
    }

    // Step 4: non-positioned, non-SC floated descendants in tree order
    // (CSS 2.1 Appendix E layer 5: painted after in-flow block backgrounds
    // and borders in this stacking context, even when a float overflows its
    // parent block onto a following sibling block).
    if (!suppressSelf && !sc->floatsNonSC.empty()) {
        std::vector<WalkItem> floatItems;
        floatItems.reserve(sc->floatsNonSC.size());
        for (auto& fe : sc->floatsNonSC) {
            floatItems.push_back({fe.elem, [this, &fe]() {
                pushClips(fe.ancestorClips);
                drawElementContent(fe.elem, fe.offsetX, fe.offsetY);
                popClips(fe.ancestorClips);
            }});
        }
        paintWalkItems(floatItems, sc);
    }

    // Step 6: positioned non-SC descendants AND child SCs with z-index:auto/0,
    // interleaved in tree order.
    struct Step6Item {
        int tieBreaker;
        dom::Element* elem;
        std::function<void()> paint;
    };
    std::vector<Step6Item> step6;
    // positioned-non-SC entries are never promoted (promoted elements are SC
    // roots), so PromotedOnly above a promoted root suppresses them; any nested
    // promoted SC inside such an entry's subtree is a child SC of THIS sc and is
    // reached via the autoSCs/posSCs recursion below regardless.
    if (!suppressSelf) {
        for (auto& pe : sc->positionedNonSC) {
            step6.push_back({pe.tieBreaker, pe.elem, [this, &pe]() {
                pushClips(pe.ancestorClips);
                drawElementContent(pe.elem, pe.offsetX, pe.offsetY);
                popClips(pe.ancestorClips);
            }});
        }
    }
    for (auto* c : autoSCs) {
        step6.push_back({c->treeOrder, c->root, [c, withinPromoted, &paintChild]() { paintChild(c, withinPromoted); }});
    }
    std::sort(step6.begin(), step6.end(), [](const Step6Item& a, const Step6Item& b) {
        return a.tieBreaker < b.tieBreaker;
    });
    {
        std::vector<WalkItem> items;
        items.reserve(step6.size());
        for (auto& item : step6) items.push_back({item.elem, std::move(item.paint)});
        // This context's scrollbars go among these, each after what is inside its scroller.
        paintWalkItems(items, sc);
    }
    flushBars(sc, nullptr);

    // Step 7: child SCs with positive z-index.
    std::sort(posSCs.begin(), posSCs.end(), [](auto* a, auto* b) {
        if (a->zIndex != b->zIndex) return a->zIndex < b->zIndex;
        return a->treeOrder < b->treeOrder;
    });
    bool emittedWindows = false;
    {
        std::vector<WalkItem> items;
        for (auto* c : posSCs) {
            if (isRoot && shellClientWindows_ && !emittedWindows && c->zIndex >= 1000) {
                // The shell's client windows go here, below this one.
                emittedWindows = true;
                paintWalkItems(items);
                items.clear();
                emitClientWindows();
            }
            items.push_back({c->root, [c, withinPromoted, &paintChild]() { paintChild(c, withinPromoted); }});
        }
        paintWalkItems(items);
    }
    if (isRoot && shellClientWindows_ && !emittedWindows) emitClientWindows();

    if (didWrap) {
        scRootSkipWrap_.erase(sc->root);
        scRootClipped_.erase(sc->root);
        while (filterLayers-- > 0) renderer_->restore();
        if (wrappedClip) renderer_->restore();
        if (wrappedMask) paintMaskImage(rootStyle, sc->root->layoutBox(), rbx, rby, rbw, rbh);
        if (wrappedOpacity) renderer_->restore();
        if (wrappedTransform) renderer_->restore();
        if (wrappedBlend) renderer_->restore();
    }
    if (placed) {
        // What is painted in after it, a piece of its own above it.
        render::PlacedRecording& rest = placedOut_->emplace_back();
        rest.placed = false;
        recorder_->setBuffer(&rest.commands);
        inPlaced_ = false;
    }
}

} // namespace bro::layout
