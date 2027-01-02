#include "engine/engine.h"
#include "render/surface_renderer.h"
#include "engine/engine_impl.h"
#include "a11y/a11y_bridge.h"
#include "engine/audio_timeline.h"
#include "engine/audio_emitter_manager.h"
#include "engine/app_runtime.h"
#include "engine/control.h"
#include "engine/frame_trace.h"
#include "util/frame_phase.h"
#include "util/time.h"
#include "engine/capture_path.h"
#include "engine/overflow.h"
#include "engine/navmesh_subsystem.h"
#include "engine/scene_audio_sync.h"
#include "engine/terminal_layers.h"
#include "engine/host_runtime_bridge.h"
#include "audio_inference/audio_inference.h"

#include "render/renderer.h"
#include "render/raster_renderer.h"
#include "render/command_buffer.h"
#include "render/vulkan_context.h"
#include "render/vulkan_presenter.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/event.h"
#include "dom/event_dispatch.h"
#include "layout/draw_traversal.h"
#include "layout/element_ref_adapter.h"
#include "layout/image_loading.h"
#include "layout/shaped_text_metrics.h"
#include "canvas/canvas_scene.h"
#include "scene/scene_graph.h"
#include "webgl/webgl2_context.h"

#include <broaudio/engine.h>
#include "broimage/encode.h"


#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace bro::engine {

void Engine::flush() {
    util::FramePhaseScope phase(util::FramePhase::Misc);
    // A shell host's compositor (BRO_HEADLESS_COMPOSITOR): client events and
    // the window frames, before the layout below places them.
    if (impl_->drmCtx_ && impl_->pollShellCompositor()) impl_->uiDirty_ = true;
    pumpAppInstances();
    impl_->pumpVideoEvents();
    impl_->pumpTerminals();
    impl_->pumpRemoteViews();
    impl_->gpuCanvases_->pumpContextEvents();
    // The image loads whose decodes finished settle here, as a window's
    // frame settles them (natural size, `complete`, the load / error event
    // queued as a task); one still decoding settles at a later flush, and a
    // frame paints the gap meanwhile. perf.settle() waits for them (the
    // settle state's `images`), and a capture's paint waits for the
    // pictures it shows.
    layout::pumpImageLoads();

    phase.set(util::FramePhase::Style);
    if (impl_->document_) {
        impl_->document_->setTransitionManager(&impl_->transitionManager_, impl_->clock_.now());
        impl_->animationManager_.setKeyframes(&impl_->document_->cascade().keyframes());
        impl_->document_->setAnimationManager(&impl_->animationManager_);
        impl_->document_->setWebAnimationManager(&impl_->webAnimationManager_);
        impl_->webAnimationManager_.updateTimelines();
        bool animActive = impl_->transitionManager_.tick(impl_->clock_.now()) |
                          impl_->animationManager_.tick(impl_->clock_.now()) |
                          impl_->webAnimationManager_.tick(impl_->clock_.now());
        impl_->trace_.frameTrace->current().animating |= animActive;
        if (animActive) {
            impl_->document_->markPaintDirty();
            impl_->uiDirty_ = true;
        }
    }

    if (impl_->document_ && (impl_->document_->isDirty() || !impl_->document_->layoutRoot())) {
        if (impl_->document_->isStructureDirty()) {
            impl_->ensureReplacedElements(impl_->document_->documentElement());
            impl_->iframes_->markStructureChanged();
        }
        impl_->noteHoverRecheck();  // laid out again: what is under a still pointer

        dom::Element* previousHover = impl_->input_.hoveredElement.get();
        layout::ElementRefAdapter::setHoveredElement(previousHover);
        const double tStyle = util::currentTimeMs();
        impl_->document_->resolveStyles();
        impl_->syncPageFonts();
        const double tLayout = util::currentTimeMs();
        phase.set(util::FramePhase::Layout);
        impl_->trace_.frameTrace->current().styleMs += tLayout - tStyle;

        if (impl_->document_->isLayoutDirty() || impl_->document_->isStructureDirty() || !impl_->document_->layoutRoot()) {
            impl_->document_->performLayout(static_cast<float>(contentWidth()),
                                     static_cast<float>(contentHeight()),
                                     *impl_->textMetrics_);
            if (impl_->webAnimationManager_.hasTimelines())
                dom::settleTimelines(*impl_->document_, impl_->webAnimationManager_, static_cast<float>(contentWidth()),
                                     static_cast<float>(contentHeight()), *impl_->textMetrics_);
            impl_->updateDocumentHeight();
            if (impl_->a11yBridge_) impl_->a11yBridge_->markStale();
            impl_->trace_.frameTrace->current().layoutRan = impl_->trace_.frameTrace->current().layoutPerformed = true;
            impl_->trace_.frameTrace->current().layoutPassMs += util::currentTimeMs() - tLayout;
        }

        impl_->document_->clearDirty();
        impl_->document_->markPaintDirty();
        impl_->document_->noteLayoutCurrent();

        if (impl_->document_->documentElement()) {
            std::vector<dom::Element*> reclamped;
            if (clampScrollOffsets(impl_->document_->documentElement(), &reclamped)) {
                std::vector<dom::ElementHandle> handles;
                handles.reserve(reclamped.size());
                for (auto* elem : reclamped) handles.emplace_back(impl_->document_.get(), elem);
                for (const auto& h : handles) {
                    if (dom::Element* elem = h.get()) impl_->dispatchScrollEvent(elem);
                }
                impl_->markAppBaseDirty();
            }
        }
    }

    phase.set(util::FramePhase::Events);
    impl_->iframes_->processPendingReloads();
    impl_->windowHosts_->processPending();
    hostBridge().drainHostWindowMessages();

    impl_->iframes_->syncIfNeeded();

    impl_->iframes_->syncAllBoxes();
    deliverMediaQueryChangesAllRealms();

    impl_->dispatchPendingCssEvents();
    phase.set(util::FramePhase::Record);
    if (impl_->viewTransitions_) impl_->viewTransitions_->frame();

    impl_->drainDocumentFrees();

    impl_->recordIframeLayers();
    impl_->recordWindowHostLayers();

    if (impl_->systemPanels_->anyVisible()) {
        impl_->systemPanels_->layout(*impl_->textMetrics_);
    }

    // Every layout of the step is in: the hover of a still pointer follows
    // what changed under it (the windowed loop does it at its next frame).
    if (impl_->hoverRecheckDue()) impl_->recheckHover();

    impl_->materializeSceneHtml();
    impl_->tickAccessibility();
    for (auto& sg : impl_->sceneGraphs_) {
        if (sg.element) {
            auto& box = sg.element->layoutBox();
            int ew = static_cast<int>(box.contentRect.width);
            int eh = static_cast<int>(box.contentRect.height);
            if (ew > 0 && eh > 0 &&
                (ew != sg.graph->canvasWidth() || eh != sg.graph->canvasHeight())) {
                sg.graph->setCanvasSize(ew, eh);
            }
        }
        if (sg.graph) sg.graph->setDeviceScale(impl_->deviceScale_.render);
        if (sg.graph) impl_->sceneRenderPending_ = true;
    }
    impl_->sceneDrawnForRead_ = false;
    // An advanceTime step's flush leaves the scenes pending: the next step,
    // a capture or a read of what a render drew draws them
    // (renderPendingScenes), so the steps between two looks at the frame
    // are not drawn. Any other flush draws them now.
    if (!impl_->inTimeStep_) {
        if (impl_->sceneRenderPending_) beginReadFrame();
        renderPendingScenes();
    }

    impl_->pruneDetachedSceneGraphs();

    impl_->gpuCanvases_->prune();

    // As in a windowed frame, a canvas drawing a texture whose upload is not
    // in yet keeps what it showed rather than wait for the copy
    // (gfx::Gpu::preload); capturePixels and readbacks never defer.
    for (auto& cs : impl_->canvasScenes_.all()) cs->rasterize(/*mayDefer=*/true);
    impl_->canvasScenes_.dropGone(impl_->document_.get());
    if (impl_->gpu_) impl_->gpu_->collect();

    // Headless has no present: the first flush after the page loaded is its
    // first frame (the page laid out and its canvases drawn), for startup
    // timing. Free after the first.
    if (impl_->displayMode_ == DisplayMode::Headless) noteFramePresented();
}

void Engine::renderPendingScenes(bool forRead) {
    if (!impl_->sceneRenderPending_ || (forRead && impl_->inTimeStep_)) return;
    impl_->sceneRenderPending_ = false;
    util::FramePhaseScope phase(util::FramePhase::Scene);
    for (auto& sg : impl_->sceneGraphs_)
        if (sg.graph) sg.graph->render();
    impl_->sceneDrawnForRead_ = forRead;
}

void Engine::beginReadFrame() {
    impl_->beginGpuFrame();
}

void Engine::redrawSkippedScenes() {
    for (auto& sg : impl_->sceneGraphs_) {
        if (sg.graph && (sg.graph->cullStats().pipelineSkips > 0 || sg.graph->renderer().lastRenderOverflowed()))
            sg.graph->renderForRead();
    }
}

void Engine::advanceTime(double ms) {
    double remaining = ms;
    const double targetVirtual = impl_->clock_.virtualNow() + ms;
    // The last frame flushed, before the clock moves past it.
    renderPendingScenes();
    // Steps of 16 ms; a last one of up to 17 is not split, so a 60 Hz frame
    // (1000 / 60) is one step: as 16 + 0.67 it ran the page and drew its
    // scenes twice.
    while (remaining > 0) {
        double step;
        if (remaining <= 17.0) {
            step = std::max(0.0, targetVirtual - impl_->clock_.virtualNow());
            impl_->clock_.setVirtual(targetVirtual);
            remaining = 0;
        } else {
            step = 16.0;
            impl_->clock_.advanceVirtual(step);
            remaining -= step;
        }
        impl_->inTimeStep_ = true;
        // A headless frame is this step, in the flight recorder too (wall
        // time, as everywhere in the trace).
        // Its phases are timed as the windowed loop's are, so `trace` says
        // where a slow step went: control (injected input and its handlers),
        // tick (timers, promises, rAF, workers' messages; js of it the frame
        // callbacks), layoutWait (style and layout, which headless runs on
        // this thread), record (the rest of the flush), misc (media, audio).
        const double tStep = util::currentTimeMs();
        util::FramePhaseScope phase(util::FramePhase::Misc);
        impl_->traceFrameBegin(tStep);
        impl_->beginGpuFrame();

        const double scaledStep = impl_->clock_.step(step);
        if (impl_->audioTimeline_) {
            impl_->audioTimeline_->beginFrame(impl_->trace_.frameNumber, impl_->clock_.virtualNow(), impl_->clock_.virtualNow(),
                                       impl_->clock_.now() * 1e-3, /*steppedHeadless=*/true, step > 0.5 ? step : 16.0);
        }

        drainWheelSmoothing(static_cast<float>(step) / 1000.0f);
        tickScrolls(static_cast<float>(step) / 1000.0f);
        impl_->tickInputAssist();

        // The step's sound, then the media, then rAF — the order the windowed
        // frame sees them in. There the device plays continuously and
        // `pumpVideoEvents` runs before rAF, so a frame callback reads a
        // <video>'s currentTime at the instant that frame is at.
        //
        // And media moves ONCE per step, here. The step's closing flush() used
        // to pump the video again, and a headless pump advances it: the picture
        // caught up with an audio-slaved clock, or a wall-clock one moved on by
        // however long the callbacks took, after rAF had read it. A script that
        // read currentTime in rAF and again after advanceTime got two answers a
        // picture apart. So the rest of the step holds media where this put it
        // (`mediaHeldForStep_`); a flush() outside advanceTime still advances.
        if (impl_->audioEngine_) {
            impl_->audioFrameCarry_ += step * impl_->audioEngine_->sampleRate() / 1000.0;
            int audioFrames = static_cast<int>(std::floor(impl_->audioFrameCarry_ + 1e-9));
            impl_->audioFrameCarry_ -= audioFrames;
            if (audioFrames > 0)
                impl_->audioEngine_->renderBlock(audioFrames);
        }
        impl_->mediaHeldForStep_ = false;
        impl_->pumpVideoEvents();
        impl_->mediaHeldForStep_ = true;
        impl_->gpuCanvases_->pumpContextEvents();

        impl_->gpuCanvases_->syncSizes();

        // Agent-control commands and the input they play out (control.h):
        // a headless frame is this step.
        const double tControl = util::currentTimeMs();
        impl_->trace_.frameTrace->current().miscMs = tControl - tStep;
        phase.set(util::FramePhase::Control);
        impl_->control_->pump();
        const double tTick = util::currentTimeMs();
        impl_->trace_.frameTrace->current().controlMs = tTick - tControl;

        phase.set(util::FramePhase::Script);
        if (!impl_->clock_.paused()) impl_->fireFrameCallbacks(scaledStep);
        phase.set(util::FramePhase::Tick);
        impl_->trace_.frameTrace->current().jsMs = util::currentTimeMs() - tTick;
        impl_->tickTitleTooltip();  // a title's wait runs on the step's clock

        if (impl_->audioInference_) impl_->audioInference_->stepInline();
        auto pumps = impl_->framePumps_;
        for (auto& pump : pumps) pump();

        impl_->systemPanels_->tick(impl_->clock_.virtualNow());
        impl_->systemPanels_->stageCanvases();

        if (!impl_->clock_.paused()) impl_->iframes_->tick(impl_->clock_.now());
        if (!impl_->clock_.paused()) impl_->windowHosts_->tick(impl_->clock_.now());

        bro::engine::pumpNavMeshObstacles(static_cast<float>(scaledStep * 0.001));

        {
            float aiDt = static_cast<float>(scaledStep * 0.001);
            for (auto& sg : impl_->sceneGraphs_) {
                sg.graph->syncAgents(aiDt);
                sg.graph->tickAnimations(aiDt);
            }
            impl_->sceneAudioSync_.sync(aiDt);
            if (impl_->worldAudio_) {
                impl_->worldAudio_->tick(audioEngine(), audioTimeline(), impl_->clock_.now() * 1e-3, aiDt);
            }
        }

        const double tFlush = util::currentTimeMs();
        impl_->trace_.frameTrace->current().tickMs = tFlush - tTick;
        flush();
        {
            FrameRecord& rec = impl_->trace_.frameTrace->current();
            const double inline_ = rec.styleMs + rec.layoutPassMs;
            rec.layoutWaitMs = inline_;
            rec.recordMs = std::max(0.0, util::currentTimeMs() - tFlush - inline_);
        }
        impl_->mediaHeldForStep_ = false;
        impl_->traceFrameEnd();
        impl_->inTimeStep_ = false;
    }
    const auto hooks = impl_->advanceEndHooks_;
    for (const auto& hook : hooks) hook();
}

std::string Engine::eval(const std::string& code) {
    bool ok = hostBridge().evalScript(*this, code);
    flush();
    if (!ok) {
        setTestFailure(true);
        return "error";
    }
    return "";
}

// The composited frame in device px (RGBA8): the same layer pipeline a
// windowed frame takes — record, replay into layer surfaces (on the GPU, or
// in memory without one), composite — rendered on demand.
std::vector<uint8_t> Engine::capturePixels() { return impl_->capturePixelsImpl(nullptr); }

std::vector<uint8_t> Engine::captureHeld(uint64_t& held, bool video) {
    held = 0;
    // (A transparent frame's alpha has to be undone first: RGBA it is.)
    if (video && impl_->vulkanPresenter_ && !impl_->transparentFrames()) impl_->vulkanPresenter_->requestVideoReadback();
    auto pixels = impl_->capturePixelsImpl(&held);
    // A frame of CPU layers alone presents nothing: the request is not left
    // for a later capture.
    if (impl_->vulkanPresenter_) impl_->vulkanPresenter_->requestVideoReadback(false);
    return pixels;
}

bool Engine::takeHeldCapture(uint64_t held, std::vector<uint8_t>& out, render::ReadbackFormat& format) {
    format = render::ReadbackFormat::Rgba;
    if (!held || !impl_->vulkanPresenter_) return false;
    uint32_t w = 0, h = 0;
    if (!impl_->vulkanPresenter_->takeHeldReadback(held, out, w, h, &format)) return false;
    if (format == render::ReadbackFormat::Rgba && impl_->transparentFrames()) impl_->unpremultiplyRgba(out);
    return true;
}

void Engine::setHdrOutput(bool on) {
    impl_->hdrOutput_ = on;
    if (impl_->vulkanPresenter_) impl_->vulkanPresenter_->setHdr(on);
    for (auto& sg : impl_->sceneGraphs_)
        if (sg.graph) sg.graph->renderer().setHdrOutput(on);
    if (impl_->document_) impl_->document_->markDirty();
}

void Engine::dropHeldCapture(uint64_t held) {
    if (held && impl_->vulkanPresenter_) impl_->vulkanPresenter_->dropHeldReadback(held);
}

std::vector<uint8_t> Engine::Impl::capturePixelsImpl(uint64_t* held) {
    if (!document_) return {};
    auto* surfaces = dynamic_cast<render::SurfaceRenderer*>(renderer_.get());
    if (!surfaces) return {};
    util::FramePhaseScope phase(util::FramePhase::Capture);
    // The frame read back holds the pictures it paints: where a frame paints
    // the gap for an image still decoding, this paint waits for it. (The
    // load itself settles at a frame, as it does in a window.)
    layout::PaintWaitsHold paintWaits;

    beginGpuFrame();

    // The frame is read back in device px: viewport × render scale.
    int w = viewportWidth_, h = viewportHeight_;
    const int fw = deviceScale_.drawableW, fh = deviceScale_.drawableH;

    gpuCanvases_->syncSizes();

    materializeSceneHtml();
    // This render is the frame a flush left pending, unless a read of it
    // (perf.gpuFrameMs, pendingWork, ...) already drew it: then the capture
    // is of that render, not a second one of the same frame (which gave the
    // world's services two frames for it and doubled a flight capture's GPU
    // time).
    const bool drawn = !sceneRenderPending_ && sceneDrawnForRead_;
    sceneRenderPending_ = false;
    sceneDrawnForRead_ = false;
    for (auto& sg : sceneGraphs_) {
        if (!sg.graph || drawn) continue;
        sg.graph->setDeviceScale(deviceScale_.render);
        sg.graph->render();
    }
    // That render is a window's frame, which may have skipped a draw whose
    // pipeline was still building: the capture is that frame's picture once
    // its work is in, the frame after the skip as a window draws it (a cache
    // the skipping frame left, the shadow pages, redrawn by the window's own
    // rule).
    engine_.redrawSkippedScenes();

    for (auto& cs : canvasScenes_.all()) {
        cs->setViewportScroll(scrollY_);
        cs->rasterize();
    }
    canvasScenes_.dropGone(document_.get());
    if (gpu_) gpu_->collect();

    if (systemPanels_->anyVisible()) {
        systemPanels_->tick(clock_.virtualNow());
        systemPanels_->stageCanvases();
    }

    std::vector<UILayer> appLayers, systemLayers;
    render::CommandBuffer scratchCmds, sysCmds;
    int insetTop = engine_.contentTop();
    int cw = std::max(1, w - engine_.contentRight());
    int ch = std::max(1, h - insetTop - engine_.contentBottom());

    // With the paint cache on (always, but for a test's A/B) a capture is a
    // windowed frame's pass: it records against the last capture and redraws
    // only the damage since the recording the pool it lands in holds, the
    // two pools alternating as the raster thread's do. Off, it records and
    // rasters everything into a pool of its own and leaves those as they were.
    const bool incremental = layout::DrawTraversal::paintCacheEnabled();
    render::CommandBuffer& appCmds = incremental ? raster_.captureCommands : scratchCmds;
    if (incremental) std::swap(raster_.captureCommands, raster_.capturePrevCommands);

    // A window's frame lays out a dirty document before it paints; so does
    // the capture. Without it, a screenshot taken right after a mutation
    // painted the new nodes with no boxes: a <select> refilled since the
    // last layout drew every new option's text stacked over its own label.
    engine_.flushLayoutForRead(document_.get());
    syncDatalist();
    tickTitleTooltip();
    updateSelectionPaint();
    surfaces->beginFrame(w, h);
    recordAppLayers(appCmds, w, h,
                    insetTop, engine_.contentRight(), engine_.contentBottom(), scrollY_, nullptr, false,
                    incremental ? &raster_.captureScrollLayers : nullptr);
    if (incremental) {
        ++raster_.captureGeneration;
        raster_.captureDamage.push(raster_.captureGeneration, recordDamage(raster_.capturePrevCommands, raster_.captureCommands));
    }
    recordSystemPanelLayers(sysCmds, w, h);
    recordIframeLayers();
    if (terminalLayers_) terminalLayers_->record(deviceScale_.render);
    surfaces->setDeviceScale(deviceScale_.render);
    if (incremental) {
        const int k = raster_.captureNext;
        raster_.captureNext ^= 1;
        replayAppLayers(surfaces, appCmds, raster_.capturePool[k], raster_.capturePoolW[k], raster_.capturePoolH[k],
                        deviceScale_.toDevice(cw), deviceScale_.toDevice(ch), appLayers, nullptr,
                        &raster_.capturePoolState[k], raster_.captureGeneration, deviceScale_.render, &raster_.captureDamage);
        raster_.captureScrollLayers.replay(surfaces);
    } else {
        replayAppLayers(surfaces, appCmds,
                        raster_.screenshotHtmlPool, raster_.screenshotHtmlPoolW, raster_.screenshotHtmlPoolH,
                        deviceScale_.toDevice(cw), deviceScale_.toDevice(ch), appLayers);
    }
    replaySystemPanelLayers(surfaces, sysCmds,
                            raster_.screenshotSystemPool, raster_.screenshotSystemPoolW,
                            raster_.screenshotSystemPoolH,
                            fw, fh, systemLayers);
    replayIframeLayers(surfaces);
    if (terminalLayers_) terminalLayers_->replay(surfaces);
    surfaces->setDeviceScale(1.0f);
    surfaces->endFrame();

    beginFrameComposite();
    if (drmCtx_) drmCtx_->clientLayersComposited = false;
    compositeLayers(appLayers, insetTop);
    compositeRemainingClientWindows();
    compositeLayers(systemLayers);
    // The shell host's pointer pictures: a drag's icon, a client's cursor.
    compositeDragIcon();
    drawClientCursorIntoFrame();
    auto pixels = readCompositedFrame(held);
    releaseClientWindowFrames();
    return pixels;
}

bool Engine::screenshot(const std::string& path) {
    if (!impl_->document_) return false;
    auto pixels = capturePixels();
    if (pixels.empty()) return false;
    return writeCapture(path, pixels.data(), impl_->deviceScale_.drawableW, impl_->deviceScale_.drawableH);
}

bool Engine::screenshot(const std::string& path, int cx, int cy, int cw, int ch) {
    auto pixels = capturePixels();
    if (pixels.empty()) return false;

    // The rect is in CSS px; the frame is in device px.
    int fw = impl_->deviceScale_.drawableW, fh = impl_->deviceScale_.drawableH;
    if (fw != impl_->viewportWidth_ || fh != impl_->viewportHeight_) {
        const float sx = static_cast<float>(fw) / static_cast<float>(impl_->viewportWidth_);
        const float sy = static_cast<float>(fh) / static_cast<float>(impl_->viewportHeight_);
        int x1 = static_cast<int>(std::lround((cx + cw) * sx));
        int y1 = static_cast<int>(std::lround((cy + ch) * sy));
        cx = static_cast<int>(std::lround(cx * sx));
        cy = static_cast<int>(std::lround(cy * sy));
        cw = x1 - cx;
        ch = y1 - cy;
    }

    // Cut the rect to the frame: what hangs off an edge is dropped, not
    // shifted back in.
    if (cx < 0) { cw += cx; cx = 0; }
    if (cy < 0) { ch += cy; cy = 0; }
    if (cx + cw > fw) cw = fw - cx;
    if (cy + ch > fh) ch = fh - cy;
    if (cw <= 0 || ch <= 0) return false;

    std::vector<uint8_t> cropped(static_cast<size_t>(cw) * ch * 4);
    for (int y = 0; y < ch; ++y) {
        const uint8_t* src = pixels.data() + (static_cast<size_t>(cy + y) * fw + cx) * 4;
        uint8_t* dst = cropped.data() + y * cw * 4;
        memcpy(dst, src, cw * 4);
    }

    return writeCapture(path, cropped.data(), cw, ch);
}

// Sum of the scene graphs' last renders, each from its own timestamp pair;
// reading one waits for that render's ticket (`wait`), or takes the oldest
// render finished and not read yet. Without one, the previous answer stands.
double Engine::gpuFrameMs(bool wait) {
    renderPendingScenes(true);
    double sum = 0.0;
    bool timed = false;
    for (auto& sg : impl_->sceneGraphs_) {
        if (!sg.graph) continue;
        const double ms = sg.graph->renderer().takeGpuMs(wait);
        if (ms >= 0.0) { sum += ms; timed = true; }
    }
    if (timed) impl_->lastGpuFrameMs_ = sum;
    return impl_->lastGpuFrameMs_;
}

double Engine::refineBudgetMs() {
    double budget = -1.0;
    if (!impl_->vulkanContext_) return budget;
    // What the GPU must keep free of it: the present, the swapchain's
    // handoff and a frame's CPU-side jitter.
    constexpr double kMarginMs = 0.25;
    constexpr double kLeastShare = 1.0 / 7.0;
    for (auto& sg : impl_->sceneGraphs_) {
        if (!sg.graph) continue;
        const double ms = sg.graph->renderer().latestGpuMs();
        const double target = sg.graph->renderer().frameTargetMs();
        if (ms < 0.0 || target <= 0.0) continue;
        const double b = std::max(kLeastShare * target, target - ms - kMarginMs);
        budget = budget < 0.0 ? b : std::min(budget, b);
    }
    return budget;
}

bool Engine::cpuPasses(std::vector<std::pair<std::string, double>>& frame,
                       std::vector<std::pair<std::string, double>>& scene) {
    frame.clear();
    const auto& trace = impl_->trace_.frameTrace;
    const double now = util::currentTimeMs();
    const std::vector<FrameRecord> all = trace ? trace->range(impl_->cpuPassesFrom_, now) : std::vector<FrameRecord>{};
    impl_->cpuPassesFrom_ = now;
    static constexpr std::pair<const char*, double FrameRecord::*> kPhases[] = {
        {"events", &FrameRecord::eventsMs},   {"control", &FrameRecord::controlMs},  {"misc", &FrameRecord::miscMs},
        {"input", &FrameRecord::inputMs},     {"tick", &FrameRecord::tickMs},        {"script", &FrameRecord::jsMs},
        {"layout", &FrameRecord::layoutWaitMs}, {"record", &FrameRecord::recordMs},  {"composite", &FrameRecord::compositeMs},
        {"present", &FrameRecord::presentMs}, {"pacing", &FrameRecord::pacingWaitMs}, {"gc", &FrameRecord::gcMs}};
    if (!all.empty()) {
        const double n = static_cast<double>(all.size());
        double whole = 0.0;
        for (const FrameRecord& r : all) whole += r.endMs - r.startMs;
        frame.emplace_back("whole", whole / n);
        for (const auto& [name, field] : kPhases) {
            double sum = 0.0;
            for (const FrameRecord& r : all) sum += r.*field;
            frame.emplace_back(name, sum / n);
        }
    }
    const bool drawn = scene::SceneRenderer::cpuPasses(scene);
    return drawn || !all.empty();
}

bool Engine::gpuPasses(std::vector<std::pair<std::string, double>>& passes,
                       std::vector<std::pair<std::string, double>>& compute, bool& computed) {
    passes.clear();
    compute.clear();
    computed = false;
    scene::SceneRenderer::timeGpuPasses();
    renderPendingScenes(true);
    bool any = false;
    for (auto& sg : impl_->sceneGraphs_)
        if (sg.graph && sg.graph->renderer().gpuPasses(passes, compute, computed)) any = true;
    return any;
}

std::vector<Engine::SceneDrawCount> Engine::sceneDrawCounts() {
    scene::SceneRenderer::countDraws();
    renderPendingScenes(true);
    std::vector<SceneDrawCount> out;
    for (auto& sg : impl_->sceneGraphs_) {
        std::vector<scene::SceneRenderer::DrawCount> draws;
        if (!sg.graph || !sg.graph->renderer().drawCounts(draws)) continue;
        for (const auto& d : draws) {
            const scene::SceneNode* n = sg.graph->findById(d.nodeId);
            out.push_back({n && !n->name().empty() ? n->name() : "node " + std::to_string(d.nodeId), d.level, d.triangles,
                           d.instances, d.translucent});
        }
    }
    return out;
}

std::vector<std::string> Engine::scenePendingWork() {
    std::vector<std::string> out;
    renderPendingScenes(true);
    for (auto& sg : impl_->sceneGraphs_)
        if (sg.graph) sg.graph->renderer().pendingWork(out);
    // (Wall-clock work, as pipelines are: perf.settle waits for it in time.)
    if (const size_t images = layout::imageLoadsPending(); images > 0)
        out.push_back("images: " + std::to_string(images) + " decoding");
    for (auto& [id, source] : impl_->pendingWorkSources_) source(out);
    return out;
}

std::vector<dom::Element*> Engine::sceneElements() const {
    std::vector<dom::Element*> out;
    for (const auto& sg : impl_->sceneGraphs_)
        if (sg.graph && sg.element && sg.document == impl_->document_.get()) out.push_back(sg.element);
    return out;
}

uint64_t Engine::addPendingWorkSource(PendingWorkSource source) {
    const uint64_t id = impl_->nextPendingWorkSource_++;
    impl_->pendingWorkSources_.emplace_back(id, std::move(source));
    return id;
}

void Engine::removePendingWorkSource(uint64_t id) {
    std::erase_if(impl_->pendingWorkSources_, [id](const auto& s) { return s.first == id; });
}

void Engine::advanceSceneExposure(float seconds) {
    for (auto& sg : impl_->sceneGraphs_)
        if (sg.graph) sg.graph->renderer().advanceExposureTime(seconds);
}

dom::Element* Engine::querySelector(const std::string& selector) const {
    if (!impl_->document_) return nullptr;

    if (!selector.empty() && selector[0] == '#') {
        return impl_->document_->getElementById(selector.substr(1));
    }

    return impl_->document_->querySelector(selector);
}

void Engine::dispatchClickOn(dom::Element* target) {
    if (!target) return;
    if (impl_->document_) impl_->document_->setActiveElement(target);
    dom::MouseEvent event("click");
    event.setIsTrusted(true);
    impl_->dispatchEvent(target, event);
}

scene::CullStats Engine::sceneCullStats() const {
    scene::CullStats sum;
    for (const auto& sg : impl_->sceneGraphs_) {
        if (!sg.graph) continue;
        const scene::CullStats& s = sg.graph->cullStats();
        sum.meshDrawn        += s.meshDrawn;
        sum.meshCulled       += s.meshCulled;
        sum.instancedDrawn   += s.instancedDrawn;
        sum.instancedCulled  += s.instancedCulled;
        sum.splatDrawn       += s.splatDrawn;
        sum.splatCulled      += s.splatCulled;
        sum.particlesDrawn   += s.particlesDrawn;
        sum.particlesCulled  += s.particlesCulled;
        sum.billboardsDrawn  += s.billboardsDrawn;
        sum.billboardsCulled += s.billboardsCulled;
        sum.shadowDrawn         += s.shadowDrawn;
        sum.shadowCulled        += s.shadowCulled;
        sum.shadowPagesNeeded   += s.shadowPagesNeeded;
        sum.shadowPagesResident += s.shadowPagesResident;
        sum.shadowPagesDrawn    += s.shadowPagesDrawn;
        sum.shadowPagesWanted   += s.shadowPagesWanted;
        sum.shadowPagesEvicted  += s.shadowPagesEvicted;
        sum.shadowPagesBuilding += s.shadowPagesBuilding;
        sum.shadowViews         += s.shadowViews;
        sum.worldBudgetMs       += s.worldBudgetMs;
        sum.worldSpentMs        += s.worldSpentMs;
        sum.worldJobs           += s.worldJobs;
        sum.worldQueued         += s.worldQueued;
        sum.worldWorstError      = std::max(sum.worldWorstError, s.worldWorstError);
    }
    return sum;
}

std::vector<scene::SceneGraph*> Engine::activeSceneGraphs() const {
    std::vector<scene::SceneGraph*> out;
    out.reserve(impl_->sceneGraphs_.size());
    for (const auto& sg : impl_->sceneGraphs_) {
        if (!sg.graph) continue;
        dom::Element* el = impl_->liveElementOf(sg);
        if (!el) continue;
        const auto& style = el->computedStyle();
        auto dit = style.find("display");
        if (dit != style.end() && dit->second == "none") continue;
        out.push_back(sg.graph.get());
    }
    return out;
}

} // namespace bro::engine
