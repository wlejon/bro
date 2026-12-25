// The DRM display mode's frame loop: bro is the display server, presenting
// through KMS and reading input from libinput. One frame drains the layout
// thread's events, polls the seat / input / compositor, ticks the world,
// signals layout and renders. Input routing lives in engine_drm_input.cpp.
#include "engine/engine.h"
#include "engine/engine_impl.h"
#include "engine/app_runtime.h"
#include "engine/audio_emitter_manager.h"
#include "engine/audio_timeline.h"
#include "engine/control.h"
#include "engine/frame_trace.h"
#include "engine/engine_drm.h"
#include "engine/frame_presenter.h"
#include "engine/layout_pipeline.h"
#include "engine/navmesh_subsystem.h"
#include "engine/replaced_elements.h"
#include "engine/scene_audio_sync.h"
#include "engine/splash_status.h"
#include "platform/desktop_hotkeys.h"
#include "render/vulkan_presenter.h"
#ifdef __linux__
#include "platform/drm_input.h"
#include "platform/drm_seat.h"
#include "render/kms_direct_presenter.h"
#endif
#include "compositor/wayland_compositor.h"
#include "canvas/canvas_scene.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/event.h"
#include "layout/box.h"
#include "scene/scene_graph.h"
#include "webgl/webgl2_context.h"
#include "util/frame_phase.h"
#include "util/interrupt.h"
#include "util/time.h"

#include <algorithm>
#include <thread>

#if defined(__linux__)
#include <cerrno>
#include <ctime>
#include <poll.h>
#endif

namespace bro::engine {

void Engine::Impl::runDrm() {
#ifdef __linux__
    running_ = true;
    windowFocused_ = true;
    splash_->restartSplashClock(util::currentTimeMs());
    platform::desktop::resetHotkeyKeyState();

    raster_.ready.store(false, std::memory_order_relaxed);
    framePresenter_ = std::make_unique<FramePresenter>();
    layoutPipeline_ = std::make_unique<LayoutPipeline>();
    raster_.thread = std::thread(&Engine::Impl::rasterThreadFunc, this);
    raster_.ready.wait(false, std::memory_order_acquire);
    engine_.startControl();

    auto* kms = vulkanPresenter_ ? vulkanPresenter_->kmsDirectPresenter() : nullptr;
    if (kms) {
        kms->setFlipListener([this](const render::KmsDirectPresenter::FlipInfo& flip) {
            drmFlipLanded(flip.vblankMs, flip.sequence);
        });
    }

    while (running_) {
        if (bro::util::interrupted()) {
            running_ = false;
            break;
        }
        drmFrame();
    }

    if (kms) {
        kms->waitForFlip(100);
        kms->setFlipListener(nullptr);
    }
    if (drmCtx_ && drmCtx_->compositor) {
        drmCtx_->compositor->returnClientLayers(drmCtx_->onScreenLeases);
        drmCtx_->compositor->releaseClientLayers(drmCtx_->flipLeases, nullptr);
        drmCtx_->onScreenLeases.clear();
        drmCtx_->flipLeases.clear();
    }

    engine_.shutdown();
#endif
}

void Engine::Impl::drmFrame() {
#ifdef __linux__
    util::FramePhaseScope phase(util::FramePhase::Events);
    const double frameStart = util::currentTimeMs();
    // The clock advances to the vblank this frame will be shown at, not to
    // when the frame happened to start: frame starts move about within the
    // refresh period (pacing, input handlers), and an animation sampled at
    // the start time would step unevenly on a screen that steps evenly.
    const double clockAt = drmPresentTargetMs(frameStart);
    const double wallFrameDtMs = clock_.wallSince(clockAt);
    const double scaledFrameDtMs = clock_.step(wallFrameDtMs);
    traceFrameBegin(frameStart);
    if (audioTimeline_) {
        auto* kms = vulkanPresenter_ ? vulkanPresenter_->kmsDirectPresenter() : nullptr;
        const double period = (kms && kms->refreshPeriodMs() > 0.5) ? kms->refreshPeriodMs() : (1000.0 / 60.0);
        audioTimeline_->beginFrame(trace_.frameNumber, frameStart, clockAt, clock_.now() * 1e-3,
                                   /*steppedHeadless=*/false, period);
    }
    FrameRecord& rec = trace_.frameTrace->current();

    double t = util::currentTimeMs();
    rec.eventsMs = t - frameStart;

    // Agent control commands, between layout passes (docs/agent-control.md).
    phase.set(util::FramePhase::Control);
    control_->pump();
    double t1 = util::currentTimeMs();
    rec.controlMs = t1 - t;
    phase.set(util::FramePhase::Misc);

    pollAppWatcher(util::currentTimeMs());
    if (pendingAppReload_) {
        framePresenter_->waitUntilIdle();
        engine_.processPendingAppReload();
    }
    drainDocumentFrees();

    pumpAppInstances();
    pumpVideoEvents();
    pumpTerminals();
    pumpRemoteViews();
    gpuCanvases_->pumpContextEvents();

    if (framePresenter_->consumeIfReady()) traceRasterConsumed();
    if (canvasScenes_.hasParked() && framePresenter_->isRasterIdle()) {
        canvasScenes_.releaseParked();
        if (gpu_) gpu_->collect();
    }

    t = util::currentTimeMs();
    rec.miscMs = t - t1;
    phase.set(util::FramePhase::Input);
    drmPollPlatform();
    beginGpuFrame();
    double t2 = util::currentTimeMs();
    rec.inputMs = t2 - t;
    phase.set(util::FramePhase::Tick);

    const double now = drmTickWorld(scaledFrameDtMs);
    rec.tickMs = util::currentTimeMs() - t2;
    if (document_) webAnimationManager_.updateTimelines();
    const bool baseWasDirty = document_ && document_->isDirty();
    const bool layoutSignaled = drmSignalLayout(baseWasDirty);

    renderAndPresentFrame(frameStart, now, wallFrameDtMs, layoutSignaled, baseWasDirty);
    engine_.pollScreenCaptureTriggers();

    phase.set(util::FramePhase::Pacing);
    drmPaceNextFrame(frameStart);
    traceFrameEnd();
#endif
}

// The vblank a frame starting at `frameStart` will flip on: the first one
// after the last flip that is still ahead of now. Without a flip yet (or off
// KMS), the start time itself.
double Engine::Impl::drmPresentTargetMs(double frameStart) const {
#ifdef __linux__
    auto* kms = vulkanPresenter_ ? vulkanPresenter_->kmsDirectPresenter() : nullptr;
    if (!kms) return frameStart;
    const double period = kms->refreshPeriodMs();
    const double last = kms->lastFlip().vblankMs;
    if (period <= 0.0 || last <= 0.0 || frameStart - last > 1000.0) return frameStart;
    // A flip still in flight takes the next vblank.
    double target = last + period * (kms->flipPending() ? 2.0 : 1.0);
    while (target < frameStart + 1.0) target += period;
    return target;
#else
    return frameStart;
#endif
}

// When the next frame starts. A composited present returns once its flip is
// committed; the flip lands at vblank V, and the next frame's commit has to be
// in before V + one refresh period. Starting it at once would leave the most
// slack but sample input and the animation clock most of a period before they
// reach the screen; starting it late leaves the frame only what is left. So
// the next frame starts as late as recent frames' work allows: a decaying peak
// of the work before the commit, with headroom, decides how early.
//
// Input and agent commands are handled as they arrive, flip wait included,
// not at the next frame's start: a key for a client window reaches it at
// once, and its answer is in time for the next frame. Input that changed the
// shell document starts the next frame at once instead, so its handlers get
// the whole period to make the next vblank rather than the budget.
void Engine::Impl::drmPaceNextFrame(double frameStart) {
#ifdef __linux__
    auto* kms = vulkanPresenter_ ? vulkanPresenter_->kmsDirectPresenter() : nullptr;
    if (!kms) return;
    FrameRecord& rec = trace_.frameTrace->current();
    const double t0 = util::currentTimeMs();

    struct pollfd fds[3];
    nfds_t nInput = 0;
    if (drmCtx_ && drmCtx_->input && drmCtx_->input->pollFd() >= 0) fds[nInput++] = {drmCtx_->input->pollFd(), POLLIN, 0};
    if (control_ && control_->pollFd() >= 0) fds[nInput++] = {control_->pollFd(), POLLIN, 0};
    const int drmFd = kms->pollFd();
    int dispatches = 0;
    // Waits until `untilMs` (with `forFlip`, or until the flip lands),
    // handling input as it comes; false when it changed the shell.
    auto waitHandlingInput = [&](double untilMs, bool forFlip) -> bool {
        for (;;) {
            if (forFlip && !kms->flipPending()) return true;
            const double waitMs = untilMs - util::currentTimeMs();
            if (waitMs <= 0.25) return true;
            nfds_t n = nInput;
            if (forFlip && drmFd >= 0) fds[n++] = {drmFd, POLLIN, 0};
            struct timespec ts;
            ts.tv_sec = static_cast<time_t>(waitMs / 1000.0);
            ts.tv_nsec = static_cast<long>((waitMs - ts.tv_sec * 1000.0) * 1e6);
            const int rc = ::ppoll(fds, n, &ts, nullptr);
            if (rc < 0 && errno != EINTR) return true;
            if (rc <= 0) continue;
            if (n > nInput && (fds[nInput].revents & POLLIN)) kms->handlePageFlipEvent(0);
            bool input = false;
            for (nfds_t i = 0; i < nInput; ++i) input = input || (fds[i].revents & (POLLIN | POLLERR | POLLHUP));
            // (A source that stays readable however often it is read ends
            // the wait rather than spinning it.)
            if (input && (++dispatches > 64 || drmDispatchBetweenFrames())) return false;
        }
    };

    // This frame's flip.
    const bool committed = drmCtx_ && drmCtx_->flipFrame == trace_.frameNumber;
    if (!waitHandlingInput(t0 + 50.0, true)) {
        rec.pacingWaitMs += util::currentTimeMs() - t0;
        return;
    }
    // Leases held for a flip that will not land (a VT switch dropped it).
    if (!kms->flipPending() && drmCtx_ && drmCtx_->compositor && !drmCtx_->flipLeases.empty()) {
        drmCtx_->compositor->releaseClientLayers(drmCtx_->flipLeases, nullptr);
        drmCtx_->flipLeases.clear();
    }
    const double period = kms->refreshPeriodMs();
    const double lastVblank = kms->lastFlip().vblankMs;
    const bool held = heldFrame_ == trace_.frameNumber;
    if (kms->flipPending() || period <= 0.0 || (!committed && (!held || lastVblank <= 0.0))) {
        // Nothing went to the screen (a VT switch, a failed commit): keep the
        // loop from spinning.
        waitHandlingInput(util::currentTimeMs() + 10.0, false);
        rec.pacingWaitMs += util::currentTimeMs() - t0;
        return;
    }
    // Never less than ~10 ms at 60 Hz: an input frame's handlers are not in
    // the peak until they have run, and a clicked animation's first frame
    // that misses its vblank shows as a hitch.
    if (committed && drmCtx_) {
        const double work = std::max(0.0, t0 - frameStart - rec.flipWaitMs - rec.pacingWaitMs);
        drmCtx_->workPeakMs = std::max(work, drmCtx_->workPeakMs * 0.97);
    }
    const double peak = drmCtx_ ? drmCtx_->workPeakMs : 0.0;
    const double budget = std::clamp(peak * 1.5 + 3.0, period * 0.6, period);
    // A held frame (nothing changed, nothing committed) keeps the beat: the
    // next frame starts where it would have after a flip at the next vblank,
    // and the screen goes on showing what it shows.
    double next = lastVblank + period - budget;
    if (!committed) {
        const double now = util::currentTimeMs();
        if (next < now + 1.0) next += std::ceil((now + 1.0 - next) / period) * period;
    }
    waitHandlingInput(next, false);
    rec.pacingWaitMs += util::currentTimeMs() - t0;
#else
    (void)frameStart;
#endif
}

bool Engine::Impl::drmDispatchBetweenFrames() {
#ifdef __linux__
    const bool wasDirty = document_ && document_->isDirty();
    util::FramePhaseScope phase(util::FramePhase::Control);
    control_->pump();
    phase.set(util::FramePhase::Input);
    drmPollPlatform();
    return !running_ || (!wasDirty && document_ && document_->isDirty());
#else
    return true;
#endif
}

void Engine::Impl::drmFlipLanded(double vblankMs, uint32_t sequence) {
#ifdef __linux__
    auto* kms = vulkanPresenter_ ? vulkanPresenter_->kmsDirectPresenter() : nullptr;
    const double period = kms ? kms->refreshPeriodMs() : 0.0;
    const uint64_t flipFrame = drmCtx_ ? drmCtx_->flipFrame : 0;
    trace_.frameTrace->notePresentation(flipFrame, vblankMs, sequence, period);
    if (audioTimeline_) {
        audioTimeline_->notePresentation(flipFrame, vblankMs);
    }
    if (drmCtx_ && drmCtx_->compositor) {
        auto* comp = drmCtx_->compositor.get();
        // Whatever was scanned out directly has left the screen now — unless
        // the flip moved only the cursor, over it.
        const bool cursorOnly = kms && kms->cursorOnlyFlip();
        if (!drmCtx_->onScreenLeases.empty() && !cursorOnly) {
            comp->returnClientLayers(drmCtx_->onScreenLeases);
            drmCtx_->onScreenLeases.clear();
        }
        if (!drmCtx_->flipLeases.empty()) {
            compositor::WaylandCompositor::FramePresentation shown;
            shown.timestampNs = static_cast<int64_t>(vblankMs * 1e6);
            shown.sequence = sequence;
            shown.refreshNs = static_cast<uint32_t>(period * 1e6);
            comp->notifyClientLayersShown(drmCtx_->flipLeases, vblankMs > 0.0 ? &shown : nullptr);
            if (drmCtx_->flipIsDirect) drmCtx_->onScreenLeases.swap(drmCtx_->flipLeases);
            else comp->returnClientLayers(drmCtx_->flipLeases);
            drmCtx_->flipLeases.clear();
        }
    }
    if (drmCtx_) drmCtx_->flipIsDirect = false;
#else
    (void)vblankMs;
    (void)sequence;
#endif
}

// Seat (VT switches), libinput, then the compositor's client events.
void Engine::Impl::drmPollPlatform() {
#ifdef __linux__
    if (!drmCtx_) return;
    if (drmCtx_->seat) drmCtx_->seat->pollEvents();
    if (drmCtx_->input)
        drmCtx_->input->pollEvents([this](const platform::DrmInputEvent& ev) {
            ++trace_.frameTrace->current().inputEvents;
            dispatchDrmInput(ev);
        });
    // Client events, then the shell's window frames moved with them.
    if (pollShellCompositor()) uiDirty_ = true;
#endif
}

// Scenes, panels, iframes, frame callbacks: everything that advances
// with the clock before layout is signalled.
double Engine::Impl::drmTickWorld(double scaledFrameDtMs) {
    pruneDetachedSceneGraphs();
    gpuCanvases_->prune();

    float worldFrameDt = 1.0f / 60.0f;
    {
        double nowMs = clock_.now();
        float frameDt = (lastFrameTimeMs_ > 0.0) ? static_cast<float>((nowMs - lastFrameTimeMs_) / 1000.0)
                                                 : 1.0f / 60.0f;
        frameDt = std::clamp(frameDt, 0.0f, 0.1f);
        lastFrameTimeMs_ = nowMs;
        worldFrameDt = frameDt;
        bro::engine::pumpNavMeshObstacles(frameDt);
        for (auto& sg : sceneGraphs_) {
            sg.graph->syncAgents(frameDt);
            sg.graph->tickAnimations(frameDt);
        }
        engine_.drainWheelSmoothing(frameDt);
        engine_.tickScrolls(frameDt);
        tickInputAssist();
    }

    const double now = util::currentTimeMs();
    systemPanels_->tick(now);
    if (!clock_.paused() && iframes_->tick(clock_.now())) uiDirty_ = true;
    if (!clock_.paused() && windowHosts_->tick(clock_.now())) uiDirty_ = true;
    if (systemPanels_->dirty()) uiDirty_ = true;

    gpuCanvases_->syncSizes();
    const double tJs = util::currentTimeMs();
    {
        util::FramePhaseScope phase(util::FramePhase::Script);
        if (!clock_.paused()) fireFrameCallbacks(scaledFrameDtMs);
    }
    {
        auto pumps = framePumps_;
        for (auto& pump : pumps) pump();
    }
    trace_.frameTrace->current().jsMs = util::currentTimeMs() - tJs;

    sceneAudioSync_.sync(worldFrameDt);
    if (worldAudio_) {
        worldAudio_->tick(engine_.audioEngine(), engine_.audioTimeline(), clock_.now() * 1e-3, worldFrameDt);
    }

    awaitTerminalEcho(now);
    if (layoutPipeline_ && layoutPipeline_->isIdle() && hoverRecheckDue()) recheckHover();

    materializeSceneHtml();
    tickAccessibility();
    for (auto& sg : sceneGraphs_) {
        if (sg.element) {
            auto& box = sg.element->layoutBox();
            int ew = static_cast<int>(box.contentRect.width);
            int eh = static_cast<int>(box.contentRect.height);
            if (ew > 0 && eh > 0 && (ew != sg.graph->canvasWidth() || eh != sg.graph->canvasHeight()))
                sg.graph->setCanvasSize(ew, eh);
        }
        sg.graph->setDeviceScale(deviceScale_.render);
        util::FramePhaseScope phase(util::FramePhase::Scene);
        sg.graph->render();
    }
    if (!uiDirty_ && framePresenter_->isRasterIdle() && subDocLayersChanged()) uiDirty_ = true;

    return now;
}

// Runs the layout pass when the document (or an animation, or a scene's HTML
// nodes) needs one and the raster thread is idle.
bool Engine::Impl::drmSignalLayout(bool baseWasDirty) {
    const bool animActive = layoutPipeline_->animationsActive();
    bool sceneHtmlDirty = false;
    for (auto& sg : sceneGraphs_) {
        if (sg.graph && sg.graph->hasPendingHtmlWork()) {
            sceneHtmlDirty = true;
            break;
        }
    }
    if (!layoutPipeline_->isIdle() || !framePresenter_->isRasterIdle() || !document_) return false;
    if (!(baseWasDirty || animActive || sceneHtmlDirty || !hasRenderedOnce_)) return false;

    if (document_->isStructureDirty()) {
        ensureReplacedElements(document_->documentElement());
        iframes_->markStructureChanged();
    }
    LayoutPipeline::Snapshot ls;
    ls.vpWidth = viewportWidth_;
    ls.vpHeight = viewportHeight_;
    ls.insetTop = engine_.contentTop();
    ls.insetRight = engine_.contentRight();
    ls.insetBottom = engine_.contentBottom();
    ls.animationsActive = animActive;
    ls.hoveredElement = input_.hoveredElement.get();
    ls.timeMs = clock_.now();
    runLayoutPass(ls);
    noteHoverRecheck();
    traceLayoutSignalled();
    return true;
}

}  // namespace bro::engine
