#include "engine/engine.h"
#include "gfx/canvas.h"
#include "engine/engine_impl.h"
#include "engine/frame_composite.h"
#include "engine/frame_trace.h"
#include "engine/frame_presenter.h"
#include "engine/layout_pipeline.h"
#include "engine/overflow.h"
#include "engine/terminal_layers.h"
#include "canvas/canvas_scene.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/event.h"
#include "webgl/webgl2_context.h"
#include "platform/window.h"
#include "util/frame_phase.h"
#include "util/time.h"
#include "engine/host_runtime_bridge.h"
#include "engine/engine_drm.h"
#include "render/software_cursor.h"
#include "render/vulkan_presenter.h"
#ifdef __linux__
#include "render/kms_direct_presenter.h"
#endif
#include "compositor/wayland_compositor.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <functional>
#include <thread>
#include <unordered_set>
#include <vector>

namespace bro::engine {

// The transitionend/animationend (and start/iteration/cancel) events the app
// document's last layout pass queued, dispatched once the pass is claimed.
void Engine::Impl::dispatchPendingCssEvents() {
    for (auto& ev : transitionManager_.takePendingEvents()) {
        dom::TransitionEvent tevt(ev.type, true, false);
        tevt.setPropertyName(ev.name);
        tevt.setElapsedTime(ev.elapsedTime);
        tevt.setPseudoElement(dom::pseudoName(ev.pseudo));
        tevt.setIsTrusted(true);
        dispatchEvent(ev.element, tevt);
    }
    for (auto& ev : animationManager_.takePendingEvents()) {
        dom::AnimationEvent aevt(ev.type, true, false);
        aevt.setAnimationName(ev.name);
        aevt.setElapsedTime(ev.elapsedTime);
        aevt.setPseudoElement(dom::pseudoName(ev.pseudo));
        aevt.setIsTrusted(true);
        dispatchEvent(ev.element, aevt);
    }
}

FramePresenter::Snapshot Engine::Impl::buildRasterSnapshot() const {
    FramePresenter::Snapshot s;
    s.vpWidth     = viewportWidth_;
    s.vpHeight    = viewportHeight_;
    s.insetTop    = engine_.contentTop();
    s.insetRight  = engine_.contentRight();
    s.insetBottom = engine_.contentBottom();
    s.scrollY     = scrollY_;
    s.scale       = deviceScale_.render;
    return s;
}

void Engine::Impl::renderAndPresentFrame(double frameStart, double now, double wallFrameDtMs,
                                   bool layoutSignaled, bool baseWasDirty) {
    util::FramePhaseScope phase(util::FramePhase::Events);
    double tRaster = util::currentTimeMs();

    // The layout pass this frame ran (runLayoutPass, before this), for the
    // frame stats: style, the animation tick and layout.
    double layoutPassMs = 0.0;
    if (layoutSignaled) {
        if (layoutPipeline_->claimDone()) {
            traceLayoutClaimed();
            layoutPassMs = trace_.frameTrace->current().layoutWaitMs;
            updateDocumentHeight();

            if (document_ && !document_->scrollToBottomElements().empty()) {
                auto pending = document_->scrollToBottomElements();
                for (auto* elem : pending) {
                    if (!document_->ownsNode(elem)) {
                        document_->removeScrollToBottomElement(elem);
                        continue;
                    }
                    std::string ov = getOverflowY(elem->computedStyle());
                    if (overflowClips(ov)) {
                        elem->setScrollTopValue(dom::maxScrollTopOf(elem));
                    }
                    elem->setScrollToBottom(false);
                }
            }

            if (document_ && document_->documentElement()) {
                std::vector<dom::Element*> reclamped;
                if (clampScrollOffsets(document_->documentElement(), &reclamped)) {
                    for (auto* elem : reclamped) dispatchScrollEvent(elem);
                    markAppBaseDirty();
                }
            }

            dispatchPendingCssEvents();

            iframes_->syncAllBoxes();
            engine_.deliverMediaQueryChangesAllRealms();

            bool promotedSetChanged = (raster_.promotedElements != raster_.basePromotedSet);
            // An animation the compositor cannot carry changed the base this
            // pass; the pass cleared the document's dirty flag behind it.
            if (baseWasDirty || promotedSetChanged || !raster_.baseValid || layoutPipeline_->baseAnimated()) {
                uiDirty_ = true;
                raster_.appBaseDirty = true;
            }
        }
    }

    phase.set(util::FramePhase::Record);
    if (viewTransitions_) viewTransitions_->frame();
    tickTitleTooltip();  // a title due to show (or gone) redraws the base
    const double tRecord = util::currentTimeMs();
    if (framePresenter_->isRasterIdle()) {
        bool uiThrottled = (now - lastUIRenderMs_ < uiFrameIntervalMs_);
        bool promotedActive = layoutPipeline_->promotedActive();
        if ((uiDirty_ || !hasRenderedOnce_ || promotedActive) && !uiThrottled) {
            systemPanels_->stageCanvases();
            syncDatalist();
            updateSelectionSnapshot();

            auto& backBuf = framePresenter_->backBuffer();
            auto rsnap = buildRasterSnapshot();

            const std::unordered_set<dom::Element*>* pset =
                raster_.promotedElements.empty() ? nullptr : &raster_.promotedElements;

            bool scrollOrInsetChanged =
                rsnap.scrollY != raster_.baseScrollY ||
                rsnap.insetTop != raster_.baseInsetTop ||
                rsnap.insetRight != raster_.baseInsetRight ||
                rsnap.insetBottom != raster_.baseInsetBottom;
            bool baseNeedsRecord = raster_.appBaseDirty || scrollOrInsetChanged ||
                                   !raster_.baseValid || !hasRenderedOnce_;

            if (baseNeedsRecord) {
                // The last recording becomes the one this is diffed against
                // (the raster thread is idle: nothing replays either).
                const double tBase = util::currentTimeMs();
                std::swap(raster_.baseCommands, raster_.prevBaseCommands);
                recordAppLayers(raster_.baseCommands,
                                rsnap.vpWidth, rsnap.vpHeight,
                                rsnap.insetTop, rsnap.insetRight, rsnap.insetBottom,
                                rsnap.scrollY, pset, /*promotedOnly=*/false, &raster_.baseScrollLayers);
                ++raster_.baseGeneration;
                raster_.baseDamage.push(raster_.baseGeneration, recordDamage(raster_.prevBaseCommands, raster_.baseCommands));
                trace_.frameStats.baseRecordMs += util::currentTimeMs() - tBase;
                raster_.basePromotedSet = raster_.promotedElements;
                raster_.baseScrollY = rsnap.scrollY;
                raster_.baseInsetTop = rsnap.insetTop;
                raster_.baseInsetRight = rsnap.insetRight;
                raster_.baseInsetBottom = rsnap.insetBottom;
                raster_.baseValid = true;
                raster_.appBaseDirty = false;
                ++trace_.frameStats.baseRecords;
                trace_.frameTrace->current().recorded = true;
            }

            backBuf.placed.clear();
            if (pset) {
                // Each promoted element is painted as it is at rest when it
                // can be, and placed by the compositor: rastered once.
                drawTraversal_->setPromotedPlaced(&backBuf.placed);
                recordAppLayers(backBuf.promotedCommands,
                                rsnap.vpWidth, rsnap.vpHeight,
                                rsnap.insetTop, rsnap.insetRight, rsnap.insetBottom,
                                rsnap.scrollY, pset, /*promotedOnly=*/true);
                drawTraversal_->setPromotedPlaced(nullptr);
            } else {
                backBuf.promotedCommands.clear();
            }

            backBuf.appInsetTop = rsnap.insetTop;
            backBuf.appContentW = rsnap.vpWidth - rsnap.insetRight;
            backBuf.appContentH = rsnap.vpHeight - rsnap.insetTop
                                  - rsnap.insetBottom;
            backBuf.vpWidth = rsnap.vpWidth;
            backBuf.vpHeight = rsnap.vpHeight;
            recordSystemPanelLayers(backBuf.systemCommands,
                                    rsnap.vpWidth, rsnap.vpHeight);

            iframes_->processPendingReloads();
            windowHosts_->processPending();
            hostBridge().drainHostWindowMessages();

            iframes_->syncIfNeeded();
            recordIframeLayers();
            recordWindowHostLayers();
            // Each <terminal> whose paint changed, into its own layer.
            if (terminalLayers_) terminalLayers_->record(rsnap.scale);

            framePresenter_->signalRender(rsnap);
            traceRasterSignalled();
            // The page laid out or painted anew: where a click-through
            // window takes input may have moved with it.
            updateInputRegion();
            uiDirty_ = false;
            hasRenderedOnce_ = true;
            lastUIRenderMs_ = now;

            // Windowed, the raster just asked for is shown in this frame when
            // it is done in the first half of the refresh: the present is
            // paced by the window system anyway, so waiting costs nothing,
            // and otherwise what was recorded now (a key's echo) shows a
            // refresh later. A raster that takes longer is shown next frame,
            // as before.
            if (windowedPipeline()) {
                const double period = trace_.frameTrace->refreshPeriodMs() > 0.0 ? trace_.frameTrace->refreshPeriodMs() : 1000.0 / 60.0;
                const double waitMs = frameStart + period * 0.5 - util::currentTimeMs();
                if (waitMs > 0.0 && framePresenter_->waitForRaster(waitMs) && framePresenter_->consumeIfReady())
                    traceRasterConsumed();
            }
        }
    }

    // A click-through region held back by its budget catches up.
    if (clickThrough_.inputRegionStale) updateInputRegion();

    auto layers = framePresenter_->currentLayers();

    trace_.frameTrace->current().recordMs = util::currentTimeMs() - tRecord;
    trace_.frameStats.accumRasterMs += util::currentTimeMs() - tRaster;
    trace_.frameStats.accumLayoutMs += layoutPassMs;

    double tGpu = util::currentTimeMs();
    phase.set(util::FramePhase::Composite);

    for (auto& cs : canvasScenes_.all()) {
        cs->setViewportScroll(scrollY_);
        cs->checkElement();
    }
    canvasScenes_.parkGone();

    // A window is shown at a new size only once a frame drawn at that size is
    // ready. The raster runs behind the main thread, so for the first frames
    // after a resize (a maximize, a restore) the newest layer set is still
    // the one recorded at the old viewport, while the swapchain follows the
    // window's new size: presented, that would put the old frame in a corner
    // of a black one. Until the set catches up nothing is presented, so the
    // window keeps its last buffer and its compositor keeps showing it at the
    // old size (and scales it, if it animates the change). A raster that
    // never catches up (the size changing every frame) is presented anyway
    // after kResizeHoldMaxMs.
    bool holdForResize = false;
    if (windowedPipeline() && layers.vpWidth > 0 &&
        (layers.vpWidth != viewportWidth_ || layers.vpHeight != viewportHeight_)) {
        if (resizeHoldSinceMs_ <= 0.0) resizeHoldSinceMs_ = now;
        holdForResize = now - resizeHoldSinceMs_ < kResizeHoldMaxMs;
    } else {
        resizeHoldSinceMs_ = 0.0;
    }

    FrameRecord& rec = trace_.frameTrace->current();
    if (!holdForResize) {
        // Bring each composited canvas up to date: replay what its script drew
        // since the last frame (on the GPU, leaving its image ready to sample).
        // A canvas drawing a texture still being staged waits for a later
        // frame rather than stall this one (CanvasScene::rasterize).
        for (const auto& layer : layers.appLayers) {
            if (const auto* canvas = std::get_if<render::CanvasLayerSource>(&layer.content))
                if (auto* cs = canvasScenes_.byId(canvas->sceneId)) cs->rasterize(/*mayDefer=*/true);
        }

        beginFrameComposite();
        if (drmCtx_) drmCtx_->clientLayersComposited = false;
        // The live loop's frame: a WebGL canvas's script runs its next frame
        // while the WebGL thread replays this one. A headless step is not
        // live: what it composites is what its script drew.
        gpuCanvases_->setFramesMayLag(displayMode_ != DisplayMode::Headless || headless_.pipeline);
        compositeLayers(layers.appLayers, layers.appInsetTop);
        compositeRemainingClientWindows();

        compositeLayers(layers.systemLayers);
        gpuCanvases_->setFramesMayLag(false);

        windowHosts_->present();
        compositeDragIcon();

        // Under DRM the pointer goes on the cursor plane where it can, else
        // into the frame (and into its key: a moved cursor is a new frame).
        // A client's own picture first, then the shape. The headless shell
        // host has no cursor of its own, but draws a client's (tests read it).
        if (displayMode_ == DisplayMode::Headless) {
            drawClientCursorIntoFrame();
        } else if (displayMode_ == DisplayMode::Drm && !drmPlaceHardwareCursor() && input_.cursorVisible &&
                   !input_.lockedElement.get() && !drawClientCursorIntoFrame()) {
            const std::string shape = engine_.screenCursorShape();
            if (shape != "none") {
                if (gfx::Canvas* canvas = composite_->segmentCanvas()) {
                    const float sx = composite_->scaleX(viewportWidth_);
                    const float sy = composite_->scaleY(viewportHeight_);
                    render::drawSoftwareCursor(*canvas, input_.lastMouseX * sx, input_.lastMouseY * sy, shape, deviceScale_.render);
                    composite_->addKey(std::hash<std::string>{}(shape));
                    composite_->addKey(static_cast<uint64_t>(std::lround(input_.lastMouseX * sx)) << 32 ^
                                static_cast<uint32_t>(std::lround(input_.lastMouseY * sy)));
                }
            }
        }

        trace_.frameStats.accumGpuMs += util::currentTimeMs() - tGpu;

        const double tPresent = util::currentTimeMs();
        phase.set(util::FramePhase::Present);
        rec.compositeMs = tPresent - tGpu;
        rec.presentAtMs = tPresent;
        // An unchanged frame is held: nothing presented, no GPU work.
        const bool presented = presentCurrentFrame(/*mayHold=*/true);
        rec.presentMs = presented ? util::currentTimeMs() - tPresent : 0.0;
        if (!presented) rec.presentAtMs = 0.0;
#ifdef __linux__
        if (auto* kms = vulkanPresenter_ ? vulkanPresenter_->kmsDirectPresenter() : nullptr) {
            rec.gpuWaitMs = presented ? kms->lastPresentTiming().gpuWaitMs : 0.0;
            rec.flipWaitMs = presented ? kms->lastPresentTiming().flipWaitMs : 0.0;
        }
#endif

        releaseClientWindowFrames();
    } else {
        // No present to pace the loop on: wait a little for the raster.
        phase.set(util::FramePhase::Pacing);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    // The frame is out: what the JS heap needs collecting is collected here,
    // in the time left before the next frame, rather than inside one.
    {
        const double tGc = util::currentTimeMs();
        phase.set(util::FramePhase::Gc);
        rec.gcWork = static_cast<uint8_t>(hostBridge().hostCollectBetweenFrames());
        rec.gcMs = util::currentTimeMs() - tGc;
    }

    phase.set(util::FramePhase::Pacing);
    engine_.updatePowerSaver(false);   // (reads the battery every few seconds)
    {
        double capMs = frameCapIntervalMs_;
        // Unfocused, a window slows down; one showing a remote screen does
        // not (it is watched while the user works elsewhere, and every
        // picture it holds back is latency).
        if (!windowFocused_ && !windowHosts_->anyFocused() && remote_.frameViews.empty() && unfocusedFps_ > 0.0)
            capMs = std::max(capMs, 1000.0 / unfocusedFps_);
        // The battery saver holds every app to its rate.
        if (power_.saverFps > 0.0) capMs = std::max(capMs, 1000.0 / power_.saverFps);
        if (capMs > 0.0 && !(headless_.pipeline && headless_.pipelineStepMs > 0.0)) {
            double elapsed = util::currentTimeMs() - frameStart;
            double sleepMs = capMs - elapsed;
            if (sleepMs > 0.5) {
                std::this_thread::sleep_for(std::chrono::microseconds(
                    static_cast<int64_t>(sleepMs * 1000.0)));
                rec.pacingWaitMs += sleepMs;
            }
        }
    }

    if (trace_.frameStats.addFrame(util::currentTimeMs() - frameStart)) {
        if (systemPanels_->perfVisible()) uiDirty_ = true;
    }
}

} // namespace bro::engine
