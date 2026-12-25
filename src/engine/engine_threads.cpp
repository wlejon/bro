#include "engine/engine.h"
#include "engine/engine_impl.h"
#include "a11y/a11y_bridge.h"
#include "css/depth.h"
#include "engine/frame_presenter.h"
#include "engine/layout_pipeline.h"
#include "engine/terminal_layers.h"

#include "dom/document.h"
#include "dom/element.h"
#include "dom/element_geometry.h"
#include "dom/shadow_root.h"
#include "dom/svg_animation.h"
#include "dom/text_node.h"
#include "layout/draw_traversal.h"
#include "layout/element_ref_adapter.h"
#include "layout/shaped_text_metrics.h"
#include "platform/window.h"
#include "util/frame_phase.h"
#include "util/log.h"
#include "util/time.h"

#include <algorithm>
#include <bit>
#include <unordered_set>

namespace bro::engine {

namespace {

// Whether `elem` or anything under it (shadow trees included) has a
// backdrop-filter. A compositor layer is painted into a surface of its own,
// where the backdrop such an element filters is an empty layer, so a subtree
// holding one is never promoted: it re-records over its real backdrop.
bool subtreeHasBackdropFilter(const dom::Node* node) {
    if (!node) return false;
    if (node->nodeType() == dom::NodeType::Element) {
        const auto* el = static_cast<const dom::Element*>(node);
        const auto& cs = el->computedStyle();
        auto it = cs.find("backdrop-filter");
        if (it != cs.end() && !it->second.empty() && it->second != "none") return true;
        if (subtreeHasBackdropFilter(el->shadowRoot())) return true;
    }
    for (const dom::Node* child : node->childNodes())
        if (subtreeHasBackdropFilter(child)) return true;
    return false;
}

// Whether `elem` is in a 3D rendering context of an ancestor's: its place in
// front of or behind the other planes is found as they are painted together.
bool insideDepth(const dom::Element* elem) {
    for (const dom::Element* p = elem->layoutParent(); p; p = p->layoutParent())
        if (htmlayout::css::preserves3D(p->computedStyle())) return true;
    return false;
}

// Whether something after `elem` in the page, which may paint over it and is
// not `promoted` itself, overlaps it: a label over a bar whose fill animates.
// A compositor layer composites over all the page's paint, so that would go
// under it; such an element is not promoted. (After it in the tree, by the
// boxes of the later siblings of it and of its ancestors, the overflow of
// what is in them not counted: what a page lays over an element is commonly
// beside it.)
// Whether `el` paints anything of its own box: a background, a border, a
// shadow, an outline, text directly in it, or replaced content.
bool paintsOwnBox(const dom::Element* el) {
    const auto& cs = el->computedStyle();
    auto has = [&](const char* prop, std::initializer_list<const char*> none) {
        auto it = cs.find(prop);
        if (it == cs.end() || it->second.empty()) return false;
        for (const char* n : none)
            if (it->second == n) return false;
        return true;
    };
    if (auto bg = cs.find("background-color"); bg != cs.end() && !bg->second.empty()) {
        bromath::Color c;
        if (layout::DrawTraversal::tryParseColor(bg->second, c) && c.a > 0) return true;
    }
    if (has("background-image", {"none"}) || has("box-shadow", {"none"}) || has("outline-style", {"none"}))
        return true;
    for (const char* side : {"border-top-style", "border-right-style", "border-bottom-style", "border-left-style"})
        if (has(side, {"none", "hidden"})) return true;
    const std::string& tag = el->tagName();
    if (tag == "CANVAS" || tag == "IMG" || tag == "VIDEO" || tag == "SVG" || tag == "INPUT" || tag == "TEXTAREA" ||
        tag == "SELECT" || tag == "IFRAME" || el->shadowRoot())
        return true;
    for (const dom::Node* c : el->childNodes())
        if (c->nodeType() == dom::NodeType::Text) {
            for (char ch : static_cast<const dom::TextNode*>(c)->data())
                if (!std::isspace(static_cast<unsigned char>(ch))) return true;
        }
    return false;
}

// Whether `el`, or what is in it, paints over the rect (by boxes).
bool paintsOver(const dom::Element* el, float x0, float y0, float x1, float y1,
                const std::unordered_set<dom::Element*>& promoted) {
    if (promoted.count(const_cast<dom::Element*>(el))) return false;
    const dom::AbsoluteRect s = dom::absoluteBorderBox(el);
    if (s.width <= 0.0f || s.height <= 0.0f) return false;
    if (!(s.x < x1 && s.x + s.width > x0 && s.y < y1 && s.y + s.height > y0)) return false;
    // A box that paints nothing of its own (a full-window overlay holding a
    // HUD) paints over only by what is in it.
    if (paintsOwnBox(el)) return true;
    for (const dom::Node* c : el->childNodes())
        if (c->nodeType() == dom::NodeType::Element &&
            paintsOver(static_cast<const dom::Element*>(c), x0, y0, x1, y1, promoted))
            return true;
    return false;
}

bool laterContentOverlaps(const dom::Element* elem, const std::unordered_set<dom::Element*>& promoted) {
    const dom::AbsoluteRect r = dom::absoluteBorderBox(elem);
    if (r.width <= 0.0f || r.height <= 0.0f) return false;
    // An animated scale can reach a little past the box at rest.
    const float padX = r.width * 0.1f + 4.0f, padY = r.height * 0.1f + 4.0f;
    const float x0 = r.x - padX, y0 = r.y - padY, x1 = r.x + r.width + padX, y1 = r.y + r.height + padY;
    for (const dom::Node* n = elem; n && n->parentNode(); n = n->parentNode()) {
        const auto& kids = n->parentNode()->childNodes();
        auto it = std::find(kids.begin(), kids.end(), n);
        if (it == kids.end()) continue;
        for (++it; it != kids.end(); ++it)
            if ((*it)->nodeType() == dom::NodeType::Element &&
                paintsOver(static_cast<const dom::Element*>(*it), x0, y0, x1, y1, promoted))
                return true;
    }
    return false;
}

} // namespace

// ---------------------------------------------------------------------------
// The app document's layout pass: style resolution, the animation tick and
// layout, on the main thread at the point the frame needs it (after the
// frame's script, before its record). It measures text with the engine's
// textMetrics_, as the forced layout of a geometry read and every
// sub-document do.
// ---------------------------------------------------------------------------

void Engine::Impl::runLayoutPass(const LayoutPassSnapshot& snap) {
    if (!textMetrics_) return;
    {
        if (document_) {
            layout::ElementRefAdapter::setHoveredElement(snap.hoveredElement);
            // The frame's bro.time scaled timestamp, not the wall clock, so
            // CSS transitions and animations obey global pause/timescale.
            double now = snap.timeMs;
            document_->setTransitionManager(&transitionManager_, now);
            auto& kfs = document_->cascade().keyframes();
            animationManager_.setKeyframes(&kfs);
            document_->setAnimationManager(&animationManager_);
            document_->setWebAnimationManager(&webAnimationManager_);
            int contentW = snap.vpWidth - snap.insetRight;
            int contentH = snap.vpHeight - snap.insetTop - snap.insetBottom;

            // resolveStyles() must run BEFORE tick(): animations and transitions
            // are *registered* inside the cascade (onStyleChange), so a tick
            // that runs first wouldn't see the entry an event-driven frame just
            // created — animActive would publish as false, the main loop would
            // skip signalling layout the following frame, and the animation
            // would freeze on its first applied value (e.g. 2048's tile-pop-in
            // stuck at scale(0), tiles invisible). Re-trigger after completion
            // is prevented by AnimationManager's longhand signature memo.
            const double tStyle = util::currentTimeMs();
            util::FramePhaseScope phase(util::FramePhase::Style);
            document_->resolveStyles();
            syncPageFonts();
            const double tTick = util::currentTimeMs();
            raster_.layoutPassTimes = PassTimes{};
            raster_.layoutPassTimes.styleMs = tTick - tStyle;

            // Decided AFTER resolveStyles so it sees layoutDirty_ promotions:
            // a paint-only (hover) frame whose re-resolve turned up a real
            // geometry change is promoted inside resolveStyles and lands here as
            // isLayoutDirty(). A frame whose only change is a promoted
            // (transform/opacity) animation, or a hover that touched only
            // paint properties, leaves layoutDirty_ false and skips the full
            // 4k-element layoutTree() pass that otherwise caps fps. A
            // viewport/inset resize is picked up by the content-dimension compare.
            bool layoutAffecting = document_->isLayoutDirty() ||
                                   document_->isStructureDirty() ||
                                   !document_->layoutRoot() ||
                                   contentW != raster_.lastLayoutContentW ||
                                   contentH != raster_.lastLayoutContentH;

            bool animActive = transitionManager_.tick(now) | animationManager_.tick(now) |
                              webAnimationManager_.tick(now);

            // Route this tick's active animations. An element whose active
            // animations/transitions are confined to transform/opacity becomes
            // a compositor layer: it does NOT mark the document dirty (so the
            // expensive base record is skipped), only re-composited with its
            // fresh transform. Anything else marks the element dirty so the
            // base re-records exactly as before. The ticks deferred markDirty
            // to here so this decision — which needs both managers — is made in
            // one place, after both have advanced.
            raster_.promotedElements.clear();
            // No compositor layers while the top layer is in use: a promoted
            // layer composites over the whole base, and the top layer has to
            // stay above everything. Those animations re-record instead.
            const bool topLayerActive = !document_->topLayerPainted().empty();
            bool baseAnimated = false;
            auto paintIn = [&](dom::Element* e) {
                // A non-promoted animation (width/left/color/…) can change
                // layout, so it dirties the element and forces the pass.
                e->markDirty();
                layoutAffecting = true;
                baseAnimated = true;
            };
            // CSS animations and transitions are Web Animations records: the
            // web manager's active list covers them.
            // (What is inside an <svg> has no box of its own to composite. SVG's
            // own animations marked what they moved as they were sampled.)
            if (auto* svg = document_->svgAnimations(); svg && svg->takeChanged()) baseAnimated = true;
            const auto insideSvg = [](const dom::Element* e) {
                const dom::Element* p = e->parentElement();
                return e->ns() == dom::Element::Namespace::SVG && p && p->ns() == dom::Element::Namespace::SVG;
            };
            for (auto* e : webAnimationManager_.activeThisTick()) {
                if (!topLayerActive && dom::isTransformOpacityOnly(e, webAnimationManager_) &&
                    !insideSvg(e) && !insideDepth(e) && !subtreeHasBackdropFilter(e))
                    raster_.promotedElements.insert(e);
                else
                    paintIn(e);
            }
            // Then those the page paints over (what is promoted with them
            // composites over them anyway), until none is.
            for (bool demoted = true; demoted;) {
                demoted = false;
                for (auto it = raster_.promotedElements.begin(); it != raster_.promotedElements.end();) {
                    if (laterContentOverlaps(*it, raster_.promotedElements)) {
                        paintIn(*it);
                        it = raster_.promotedElements.erase(it);
                        demoted = true;
                    } else {
                        ++it;
                    }
                }
            }

            layoutPipeline_->setAnimationsActive(animActive);
            layoutPipeline_->setPromotedActive(!raster_.promotedElements.empty());
            layoutPipeline_->setBaseAnimated(baseAnimated);
            const double tLayout = util::currentTimeMs();
            phase.set(util::FramePhase::Layout);
            raster_.layoutPassTimes.animTickMs = tLayout - tTick;
            raster_.layoutPassTimes.activeAnimations =
                static_cast<uint32_t>(webAnimationManager_.activeThisTick().size());
            raster_.layoutPassTimes.promoted = static_cast<uint32_t>(raster_.promotedElements.size());
            raster_.layoutPassTimes.layoutPerformed = layoutAffecting;

            // Skip the full layoutTree() pass on a promoted-only frame — the
            // layout is identical to last frame, only paint-time transforms
            // changed. performLayout() rebuilds the persistent layout tree when
            // structureDirty_ is set and clears the flag itself.
            if (layoutAffecting) {
                document_->performLayout(static_cast<float>(contentW),
                                         static_cast<float>(contentH),
                                         *textMetrics_);
                raster_.lastLayoutContentW = contentW;
                raster_.lastLayoutContentH = contentH;
                if (a11yBridge_) a11yBridge_->markStale();
                if (webAnimationManager_.hasTimelines() &&
                    dom::settleTimelines(*document_, webAnimationManager_, static_cast<float>(contentW),
                                         static_cast<float>(contentH), *textMetrics_))
                    animationManager_.tick(now);  // the events of what that moved
            }
            raster_.layoutPassTimes.layoutMs = util::currentTimeMs() - tLayout;
            document_->clearDirty();
            // An animation that finished on this pass's tick marked its
            // element for the pass that settles its value; the clear above
            // dropped that, and an idle page never ran it (a background
            // animation's last colour stayed on screen until input).
            for (auto* e : webAnimationManager_.finishedThisTick()) e->markDirty();
            // A scroll-driven animation that laid its own timeline out anew.
            webAnimationManager_.updateTimelines();
        }

        layoutPipeline_->publishDone();
    }
}

// ---------------------------------------------------------------------------
// Raster thread — owns the layer surface pools and replays into them the
// command buffers the main thread recorded; never reads the DOM. With a
// GPU the surfaces are GPU images the main thread composites in place.
// Signals the main thread via FramePresenter.
// ---------------------------------------------------------------------------

void Engine::Impl::rasterThreadFunc() {
    raster_.ready.store(true, std::memory_order_release);
    raster_.ready.notify_one();

    // This thread's renderer, on the shared GPU where there is one.
    auto rasterRenderer = makeSurfaceRenderer();
    // The page's own fonts, taken when they change (loadedFontsEpoch_), the
    // first pass included.
    uint64_t syncedFontsEpoch = ~uint64_t{0};
    auto syncFonts = [&] {
        if (loadedFontsEpoch_.load(std::memory_order_acquire) == syncedFontsEpoch) return;
        std::lock_guard<std::mutex> flk(loadedFontsMu_);
        syncedFontsEpoch = loadedFontsEpoch_.load(std::memory_order_acquire);
        rasterRenderer->setFontFaces(fontFaces_);
    };
    syncFonts();

    LOG_INFO("Raster thread started");

    while (framePresenter_->waitForRequest()) {
        framePresenter_->markBusy();
        syncFonts();
        const double tRaster = util::currentTimeMs();
        auto snap = framePresenter_->loadSnapshot();

        // Same slot the main thread wrote command buffers into (1 - front_).
        // The state machine guarantees main's writes happened-before this read.
        // The back index also selects which surface-pool copy we draw into, so
        // the compositor (reading the front pool) never samples surfaces we are
        // clearing+redrawing here. front_ is stable for the whole request — main
        // only flips it in consumeIfReady, which runs after we publish — so the
        // two 1-front_ reads (here and in backBuffer()) always agree.
        int back = framePresenter_->backIndex();
        auto& backBuf = framePresenter_->backBuffer();
        backBuf.appLayers.clear();
        backBuf.systemLayers.clear();

        if (gpu_) gpu_->collect();
        rasterRenderer->beginFrame(snap.vpWidth, snap.vpHeight);

        // App layer surfaces are content-sized (viewport minus engine
        // insets); the main thread's compositor places them at (0, insetTop).
        // Every surface is allocated in device px (CSS size × scale) and the
        // renderer's base matrix maps the CSS-space commands onto it.
        DeviceScale ds;
        ds.render = snap.scale;
        rasterRenderer->setDeviceScale(snap.scale);
        int contentW = ds.toDevice(std::max(1, snap.vpWidth - snap.insetRight));
        int contentH = ds.toDevice(
            std::max(1, snap.vpHeight - snap.insetTop - snap.insetBottom));
        // Base commands come from the engine's single cross-frame cache
        // (rebuilt by main only on a real base change, always while we're idle);
        // the promoted subtree commands are this slot's fresh per-frame buffer,
        // replayed on top. Both reads are ordered after main's writes by the
        // FrameWorker request handshake.
        replayAppLayers(rasterRenderer.get(), raster_.baseCommands,
                        raster_.htmlSurfacePool[back], raster_.htmlSurfacePoolW[back],
                        raster_.htmlSurfacePoolH[back],
                        contentW, contentH,
                        backBuf.appLayers,
                        &backBuf.promotedCommands,
                        &raster_.htmlPoolState[back], raster_.baseGeneration, snap.scale, &raster_.baseDamage);
        replayPlacedPromoted(rasterRenderer.get(), backBuf, raster_.htmlPoolState[back], contentW, contentH, snap.scale);
        // The base's scroll layers, each window recorded since it was drawn.
        raster_.baseScrollLayers.replay(rasterRenderer.get());
        replaySystemPanelLayers(rasterRenderer.get(), backBuf.systemCommands,
                                raster_.systemSurfacePool[back], raster_.systemSurfacePoolW[back],
                                raster_.systemSurfacePoolH[back],
                                ds.toDevice(snap.vpWidth), ds.toDevice(snap.vpHeight),
                                backBuf.systemLayers);

        // Replay each iframe sub-document into its box-sized surface (raster
        // thread) → IframeDoc::published, which the compositor draws for the
        // iframe layers recorded during the app pass.
        replayIframeLayers(rasterRenderer.get());
        // Each <terminal> recorded since its last replay → its published image.
        if (terminalLayers_) terminalLayers_->replay(rasterRenderer.get());

        // And each secondary window's document into its window-sized surface →
        // WindowHost::published, which the main thread presents on that
        // host's window.
        replayWindowHostLayers(rasterRenderer.get());

        // Finishes the GPU surfaces drawn above — ready to sample, submitted
        // — before the main thread can composite them.
        rasterRenderer->setDeviceScale(1.0f);
        rasterRenderer->endFrame();

        raster_.rasterPassTimes.rasterMs = util::currentTimeMs() - tRaster;
        raster_.passes.fetch_add(1, std::memory_order_relaxed);
        raster_.us.fetch_add(static_cast<uint64_t>(raster_.rasterPassTimes.rasterMs * 1000.0), std::memory_order_relaxed);
        framePresenter_->publishResult();
    }

    // Cleanup — both double-buffered pool copies, and the sub-document
    // surfaces this thread drew. Reading the iframes and window hosts here is
    // race-free: the main thread is blocked in rasterThread_.join().
    for (int i = 0; i < 2; ++i) {
        raster_.htmlSurfacePool[i].clear();
        raster_.htmlPoolState[i] = {};
        raster_.systemSurfacePool[i].clear();
    }
    raster_.baseScrollLayers.clear();
    for (auto& d : iframes_->docs()) {
        if (!d) continue;
        d->surface.reset();
        d->spare.reset();
        d->surfW = d->surfH = 0;
        d->published.clear();
    }
    for (auto& h : windowHosts_->all()) {
        if (!h) continue;
        h->surface.reset();
        h->spare.reset();
        h->surfW = h->surfH = 0;
        h->published.clear();
    }
    if (terminalLayers_) terminalLayers_->releaseAll();

    rasterRenderer.reset();
    LOG_INFO("Raster thread stopped");
}

} // namespace bro::engine
