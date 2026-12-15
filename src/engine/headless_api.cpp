#include "engine/engine.h"
#include "a11y/a11y_bridge.h"
#include "engine/audio_timeline.h"
#include "engine/audio_emitter_manager.h"
#include "engine/app_runtime.h"
#include "engine/control.h"
#include "engine/frame_trace.h"
#include "util/time.h"
#include "engine/capture_path.h"
#include "engine/overflow.h"
#include "engine/navmesh_subsystem.h"
#include "engine/scene_audio_sync.h"
#include "engine/terminal_layers.h"
#include "bronze_host/eval.h"
#include "bronze_host/host_window_open.h"
#include "audio_inference/audio_inference.h"

#include "render/renderer.h"
#include "render/raster_renderer.h"
#include "render/skia_backend.h"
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
#include "layout/skia_text_metrics.h"
#include "canvas/canvas_scene.h"
#include "scene/scene_graph.h"
#include "webgl/webgl2_context.h"

#include <broaudio/engine.h>
#include "broimage/encode.h"

#include <include/core/SkCanvas.h>
#include <include/core/SkImage.h>
#include <include/core/SkPaint.h>
#include <include/core/SkSurface.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace bro::engine {

void Engine::flush() {
    // A shell host's compositor (BRO_HEADLESS_COMPOSITOR): client events and
    // the window frames, before the layout below places them.
    if (drmCtx_ && pollShellCompositor()) uiDirty_ = true;
    pumpAppInstances();
    pumpVideoEvents();
    pumpTerminals();
    pumpRemoteViews();
    gpuCanvases_->pumpContextEvents();
    // The image loads whose decodes finished settle here, as a window's
    // frame settles them (natural size, `complete`, the load / error event
    // queued as a task); one still decoding settles at a later flush, and a
    // frame paints the gap meanwhile. perf.settle() waits for them (the
    // settle state's `images`), and a capture's paint waits for the
    // pictures it shows.
    layout::pumpImageLoads();

    if (document_) {
        document_->setTransitionManager(&transitionManager_, clock_.now());
        animationManager_.setKeyframes(&document_->cascade().keyframes());
        document_->setAnimationManager(&animationManager_);
        document_->setWebAnimationManager(&webAnimationManager_);
        bool animActive = transitionManager_.tick(clock_.now()) |
                          animationManager_.tick(clock_.now()) |
                          webAnimationManager_.tick(clock_.now());
        frameTrace_->current().animating |= animActive;
        if (animActive) {
            document_->markPaintDirty();
            uiDirty_ = true;
        }
    }

    if (document_ && (document_->isDirty() || !document_->layoutRoot())) {
        if (document_->isStructureDirty()) {
            ensureReplacedElements(document_->documentElement());
            iframes_->markStructureChanged();
        }
        noteHoverRecheck();  // laid out again: what is under a still pointer

        dom::Element* previousHover = hoveredElement_.get();
        layout::ElementRefAdapter::setHoveredElement(previousHover);
        const double tStyle = util::currentTimeMs();
        document_->resolveStyles();
        const double tLayout = util::currentTimeMs();
        frameTrace_->current().styleMs += tLayout - tStyle;

        if (document_->isLayoutDirty() || document_->isStructureDirty() || !document_->layoutRoot()) {
            document_->performLayout(static_cast<float>(contentWidth()),
                                     static_cast<float>(contentHeight()),
                                     *textMetrics_);
            updateDocumentHeight();
            if (a11yBridge_) a11yBridge_->updateTree();
            frameTrace_->current().layoutRan = frameTrace_->current().layoutPerformed = true;
            frameTrace_->current().layoutPassMs += util::currentTimeMs() - tLayout;
        }

        document_->clearDirty();
        document_->markPaintDirty();
        document_->noteLayoutCurrent();

        // Deferred scroll-to-bottom, now that layout is fresh — the same pass
        // the windowed loop runs after every layout drain
        // (engine_frame_render.cpp). Script that appended into a log and then
        // wrote `el.scrollTop = el.scrollHeight` in the same turn registered
        // the element here, because the append had not been laid out yet and
        // the clamp would have landed short; this is where it snaps to the
        // true bottom. Without it a headless test of a transcript view sees
        // the container frozen at the top.
        if (!document_->scrollToBottomElements().empty()) {
            auto pending = document_->scrollToBottomElements();
            for (auto* elem : pending) {
                if (!document_->ownsNode(elem)) {
                    document_->removeScrollToBottomElement(elem);
                    continue;
                }
                if (overflowClips(getOverflowY(elem->computedStyle())))
                    elem->setScrollTopValue(dom::maxScrollTopOf(elem));
                elem->setScrollToBottom(false);
            }
        }

        if (document_->documentElement()) {
            std::vector<dom::Element*> reclamped;
            if (clampScrollOffsets(document_->documentElement(), &reclamped)) {
                for (auto* elem : reclamped) dispatchScrollEvent(elem);
                markAppBaseDirty();
            }
        }
    }

    iframes_->processPendingReloads();
    windowHosts_->processPending();
    bro::bronze_host::drainHostWindowMessages();

    iframes_->syncIfNeeded();

    iframes_->syncAllBoxes();
    deliverMediaQueryChangesAllRealms();

    dispatchPendingCssEvents();

    drainDocumentFrees();

    recordIframeLayers();
    recordWindowHostLayers();

    if (systemPanels_->anyVisible()) {
        systemPanels_->layout(*textMetrics_);
    }

    // Every layout of the step is in: the hover of a still pointer follows
    // what changed under it (the windowed loop does it at its next frame).
    if (hoverRecheckDue()) recheckHover();

    if (auto* skia = dynamic_cast<render::SkiaRenderer*>(renderer_.get())) {
        for (auto& sg : sceneGraphs_) {
            if (sg.graph) sg.graph->materializeHtmlNodes(skia);
        }
    }
    for (auto& sg : sceneGraphs_) {
        if (sg.element) {
            auto& box = sg.element->layoutBox();
            int ew = static_cast<int>(box.contentRect.width);
            int eh = static_cast<int>(box.contentRect.height);
            if (ew > 0 && eh > 0 &&
                (ew != sg.graph->canvasWidth() || eh != sg.graph->canvasHeight())) {
                sg.graph->setCanvasSize(ew, eh);
            }
        }
        if (sg.graph) sg.graph->setDeviceScale(deviceScale_.render);
        if (sg.graph) sceneRenderPending_ = true;
    }
    sceneDrawnForRead_ = false;
    // An advanceTime step's flush leaves the scenes pending: the next step,
    // a capture or a read of what a render drew draws them
    // (renderPendingScenes), so the steps between two looks at the frame
    // are not drawn. Any other flush draws them now.
    if (!inTimeStep_) renderPendingScenes();

    pruneDetachedSceneGraphs();

    gpuCanvases_->prune();

    // As in a windowed frame, a canvas drawing a texture whose upload is not
    // in yet keeps what it showed rather than wait for the copy
    // (render/gpu_image_upload.h); capturePixels and readbacks never defer.
    for (auto& cs : canvasScenes_.all()) cs->rasterize(/*mayDefer=*/true);
    canvasScenes_.dropGone(document_.get());

    // Headless has no present: the first flush after the page loaded is its
    // first frame (the page laid out and its canvases drawn), for startup
    // timing. Free after the first.
    if (displayMode_ == DisplayMode::Headless) noteFramePresented();
}

void Engine::renderPendingScenes(bool forRead) {
    if (!sceneRenderPending_ || (forRead && inTimeStep_)) return;
    sceneRenderPending_ = false;
    for (auto& sg : sceneGraphs_)
        if (sg.graph) sg.graph->render();
    sceneDrawnForRead_ = forRead;
}

void Engine::redrawSkippedScenes() {
    for (auto& sg : sceneGraphs_)
        if (sg.graph && sg.graph->cullStats().pipelineSkips > 0) sg.graph->renderForRead();
}

void Engine::advanceTime(double ms) {
    double remaining = ms;
    const double targetVirtual = clock_.virtualNow() + ms;
    // The last frame flushed, before the clock moves past it.
    renderPendingScenes();
    while (remaining > 0) {
        double step;
        if (remaining <= 16.0) {
            step = std::max(0.0, targetVirtual - clock_.virtualNow());
            clock_.setVirtual(targetVirtual);
            remaining = 0;
        } else {
            step = 16.0;
            clock_.advanceVirtual(step);
            remaining -= step;
        }
        inTimeStep_ = true;
        // A headless frame is this step, in the flight recorder too (wall
        // time, as everywhere in the trace).
        // Its phases are timed as the windowed loop's are, so `trace` says
        // where a slow step went: control (injected input and its handlers),
        // tick (timers, promises, rAF, workers' messages; js of it the frame
        // callbacks), layoutWait (style and layout, which headless runs on
        // this thread), record (the rest of the flush), misc (media, audio).
        const double tStep = util::currentTimeMs();
        traceFrameBegin(tStep);
        beginGpuFrame();

        const double scaledStep = clock_.step(step);
        if (audioTimeline_) {
            audioTimeline_->beginFrame(frameNumber_, clock_.virtualNow(), clock_.virtualNow(),
                                       clock_.now() * 1e-3, /*steppedHeadless=*/true, step > 0.5 ? step : 16.0);
        }

        drainWheelSmoothing(static_cast<float>(step) / 1000.0f);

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
        if (audioEngine_) {
            audioFrameCarry_ += step * audioEngine_->sampleRate() / 1000.0;
            int audioFrames = static_cast<int>(std::floor(audioFrameCarry_ + 1e-9));
            audioFrameCarry_ -= audioFrames;
            if (audioFrames > 0)
                audioEngine_->renderBlock(audioFrames);
        }
        mediaHeldForStep_ = false;
        pumpVideoEvents();
        mediaHeldForStep_ = true;
        gpuCanvases_->pumpContextEvents();

        gpuCanvases_->syncSizes();

        // Agent-control commands and the input they play out (control.h):
        // a headless frame is this step.
        const double tControl = util::currentTimeMs();
        frameTrace_->current().miscMs = tControl - tStep;
        control_->pump();
        const double tTick = util::currentTimeMs();
        frameTrace_->current().controlMs = tTick - tControl;

        if (!clock_.paused()) fireFrameCallbacks(scaledStep);
        frameTrace_->current().jsMs = util::currentTimeMs() - tTick;
        tickTitleTooltip();  // a title's wait runs on the step's clock

        if (audioInference_) audioInference_->stepInline();
        auto pumps = framePumps_;
        for (auto& pump : pumps) pump();

        systemPanels_->tick(clock_.virtualNow());
        systemPanels_->stageCanvases();

        if (!clock_.paused()) iframes_->tick(clock_.now());
        if (!clock_.paused()) windowHosts_->tick(clock_.now());

        bro::engine::pumpNavMeshObstacles(static_cast<float>(scaledStep * 0.001));

        {
            float aiDt = static_cast<float>(scaledStep * 0.001);
            for (auto& sg : sceneGraphs_) {
                sg.graph->syncAgents(aiDt);
                sg.graph->tickAnimations(aiDt);
            }
            SceneAudioSync::sync(aiDt);
            if (worldAudio_) {
                worldAudio_->tick(audioEngine(), audioTimeline(), clock_.now() * 1e-3, aiDt);
            }
        }

        const double tFlush = util::currentTimeMs();
        frameTrace_->current().tickMs = tFlush - tTick;
        flush();
        {
            FrameRecord& rec = frameTrace_->current();
            const double inline_ = rec.styleMs + rec.layoutPassMs;
            rec.layoutWaitMs = inline_;
            rec.recordMs = std::max(0.0, util::currentTimeMs() - tFlush - inline_);
        }
        mediaHeldForStep_ = false;
        traceFrameEnd();
        inTimeStep_ = false;
    }
}

std::string Engine::eval(const std::string& code) {
    bool ok = bro::bronze_host::evalScript(*this, code);
    flush();
    if (!ok) {
        setTestFailure(true);
        return "error";
    }
    return "";
}

// The composited frame in device px (RGBA8): the same layer pipeline a
// windowed frame takes — record, replay into layer surfaces (Skia on the GPU,
// or on the CPU without one), composite — rendered on demand.
std::vector<uint8_t> Engine::capturePixels() { return capturePixelsImpl(nullptr); }

std::vector<uint8_t> Engine::captureHeld(uint64_t& held, bool video) {
    held = 0;
    // (A transparent frame's alpha has to be undone first: RGBA it is.)
    if (video && vulkanPresenter_ && !transparentFrames()) vulkanPresenter_->requestVideoReadback();
    auto pixels = capturePixelsImpl(&held);
    // A frame of CPU layers alone presents nothing: the request is not left
    // for a later capture.
    if (vulkanPresenter_) vulkanPresenter_->requestVideoReadback(false);
    return pixels;
}

bool Engine::takeHeldCapture(uint64_t held, std::vector<uint8_t>& out, render::ReadbackFormat& format) {
    format = render::ReadbackFormat::Rgba;
    if (!held || !vulkanPresenter_) return false;
    uint32_t w = 0, h = 0;
    if (!vulkanPresenter_->takeHeldReadback(held, out, w, h, &format)) return false;
    if (format == render::ReadbackFormat::Rgba && transparentFrames()) unpremultiplyRgba(out);
    return true;
}

void Engine::setHdrOutput(bool on) {
    hdrOutput_ = on;
    if (vulkanPresenter_) vulkanPresenter_->setHdr(on);
    for (auto& sg : sceneGraphs_)
        if (sg.graph) sg.graph->renderer().setHdrOutput(on);
    if (document_) document_->markDirty();
}

void Engine::dropHeldCapture(uint64_t held) {
    if (held && vulkanPresenter_) vulkanPresenter_->dropHeldReadback(held);
}

std::vector<uint8_t> Engine::capturePixelsImpl(uint64_t* held) {
    if (!document_) return {};
    auto* skia = dynamic_cast<render::SkiaRenderer*>(renderer_.get());
    if (!skia) return {};
    // The frame read back holds the pictures it paints: where a frame paints
    // the gap for an image still decoding, this paint waits for it. (The
    // load itself settles at a frame, as it does in a window.)
    layout::PaintWaitsHold paintWaits;

    beginGpuFrame();

    // The frame is read back in device px: viewport × render scale.
    int w = viewportWidth_, h = viewportHeight_;
    const int fw = deviceScale_.drawableW, fh = deviceScale_.drawableH;

    gpuCanvases_->syncSizes();

    for (auto& sg : sceneGraphs_) {
        if (sg.graph) sg.graph->materializeHtmlNodes(skia);
    }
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
    redrawSkippedScenes();

    for (auto& cs : canvasScenes_.all()) {
        cs->setViewportScroll(scrollY_);
        cs->rasterize();
    }
    canvasScenes_.dropGone(document_.get());

    if (systemPanels_->anyVisible()) {
        systemPanels_->tick(clock_.virtualNow());
        systemPanels_->stageCanvases();
    }

    std::vector<UILayer> appLayers, systemLayers;
    render::CommandBuffer scratchCmds, sysCmds;
    int insetTop = contentTop();
    int cw = std::max(1, w - contentRight());
    int ch = std::max(1, h - insetTop - contentBottom());

    // With the paint cache on (always, but for a test's A/B) a capture is a
    // windowed frame's pass: it records against the last capture and redraws
    // only the damage since the recording the pool it lands in holds, the
    // two pools alternating as the raster thread's do. Off, it records and
    // rasters everything into a pool of its own and leaves those as they were.
    const bool incremental = layout::DrawTraversal::paintCacheEnabled();
    render::CommandBuffer& appCmds = incremental ? captureCommands_ : scratchCmds;
    if (incremental) std::swap(captureCommands_, capturePrevCommands_);

    // A window's frame lays out a dirty document before it paints; so does
    // the capture. Without it, a screenshot taken right after a mutation
    // painted the new nodes with no boxes: a <select> refilled since the
    // last layout drew every new option's text stacked over its own label.
    flushLayoutForRead(document_.get());
    syncDatalist();
    tickTitleTooltip();
    updateSelectionSnapshot();
    skia->beginFrame(w, h);
    recordAppLayers(appCmds, w, h,
                    insetTop, contentRight(), contentBottom(), scrollY_, nullptr, false,
                    incremental ? &captureScrollLayers_ : nullptr);
    if (incremental) {
        ++captureGeneration_;
        captureDamage_.push(captureGeneration_, recordDamage(capturePrevCommands_, captureCommands_));
    }
    recordSystemPanelLayers(sysCmds, w, h);
    recordIframeLayers();
    if (terminalLayers_) terminalLayers_->record(deviceScale_.render);
    skia->setDeviceScale(deviceScale_.render);
    if (incremental) {
        const int k = captureNext_;
        captureNext_ ^= 1;
        replayAppLayers(skia, appCmds, capturePool_[k], capturePoolW_[k], capturePoolH_[k],
                        deviceScale_.toDevice(cw), deviceScale_.toDevice(ch), appLayers, nullptr,
                        &capturePoolState_[k], captureGeneration_, deviceScale_.render, &captureDamage_);
        captureScrollLayers_.replay(skia);
    } else {
        replayAppLayers(skia, appCmds,
                        screenshotHtmlPool_, screenshotHtmlPoolW_, screenshotHtmlPoolH_,
                        deviceScale_.toDevice(cw), deviceScale_.toDevice(ch), appLayers);
    }
    replaySystemPanelLayers(skia, sysCmds,
                            screenshotSystemPool_, screenshotSystemPoolW_,
                            screenshotSystemPoolH_,
                            fw, fh, systemLayers);
    replayIframeLayers(skia);
    if (terminalLayers_) terminalLayers_->replay(skia);
    skia->setDeviceScale(1.0f);
    skia->endFrame();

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
    if (!document_) return false;
    if (!ensureParentDir(path)) return false;
    auto pixels = capturePixels();
    if (pixels.empty()) return false;
    return broimage::encode_png_file(path, pixels.data(), deviceScale_.drawableW, deviceScale_.drawableH, 4);
}

bool Engine::screenshot(const std::string& path, int cx, int cy, int cw, int ch) {
    auto pixels = capturePixels();
    if (pixels.empty()) return false;

    // The rect is in CSS px; the frame is in device px.
    int fw = deviceScale_.drawableW, fh = deviceScale_.drawableH;
    if (fw != viewportWidth_ || fh != viewportHeight_) {
        const float sx = static_cast<float>(fw) / static_cast<float>(viewportWidth_);
        const float sy = static_cast<float>(fh) / static_cast<float>(viewportHeight_);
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

    if (!ensureParentDir(path)) return false;
    return broimage::encode_png_file(path, cropped.data(), cw, ch, 4);
}

// Sum of the scene graphs' last renders, each from its own timestamp pair;
// reading one waits for that render's ticket (`wait`), or takes the oldest
// render finished and not read yet. Without one, the previous answer stands.
double Engine::gpuFrameMs(bool wait) {
    renderPendingScenes(true);
    double sum = 0.0;
    bool timed = false;
    for (auto& sg : sceneGraphs_) {
        if (!sg.graph) continue;
        const double ms = sg.graph->renderer().takeGpuMs(wait);
        if (ms >= 0.0) { sum += ms; timed = true; }
    }
    if (timed) lastGpuFrameMs_ = sum;
    return lastGpuFrameMs_;
}

double Engine::refineBudgetMs() {
    double budget = -1.0;
    if (!vulkanContext_) return budget;
    // What the GPU must keep free of it: the present, the swapchain's
    // handoff and a frame's CPU-side jitter.
    constexpr double kMarginMs = 0.25;
    constexpr double kLeastShare = 1.0 / 7.0;
    for (auto& sg : sceneGraphs_) {
        if (!sg.graph) continue;
        const double ms = sg.graph->renderer().latestGpuMs();
        const double target = sg.graph->renderer().frameTargetMs();
        if (ms < 0.0 || target <= 0.0) continue;
        const double b = std::max(kLeastShare * target, target - ms - kMarginMs);
        budget = budget < 0.0 ? b : std::min(budget, b);
    }
    return budget;
}

bool Engine::gpuPasses(std::vector<std::pair<std::string, double>>& passes,
                       std::vector<std::pair<std::string, double>>& compute, bool& computed) {
    passes.clear();
    compute.clear();
    computed = false;
    scene::SceneRenderer::timeGpuPasses();
    renderPendingScenes(true);
    bool any = false;
    for (auto& sg : sceneGraphs_)
        if (sg.graph && sg.graph->renderer().gpuPasses(passes, compute, computed)) any = true;
    return any;
}

std::vector<Engine::SceneDrawCount> Engine::sceneDrawCounts() {
    scene::SceneRenderer::countDraws();
    renderPendingScenes(true);
    std::vector<SceneDrawCount> out;
    for (auto& sg : sceneGraphs_) {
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
    for (auto& sg : sceneGraphs_)
        if (sg.graph) sg.graph->renderer().pendingWork(out);
    // (Wall-clock work, as pipelines are: perf.settle waits for it in time.)
    if (const size_t images = layout::imageLoadsPending(); images > 0)
        out.push_back("images: " + std::to_string(images) + " decoding");
    for (auto& [id, source] : pendingWorkSources_) source(out);
    return out;
}

uint64_t Engine::addPendingWorkSource(PendingWorkSource source) {
    const uint64_t id = nextPendingWorkSource_++;
    pendingWorkSources_.emplace_back(id, std::move(source));
    return id;
}

void Engine::removePendingWorkSource(uint64_t id) {
    std::erase_if(pendingWorkSources_, [id](const auto& s) { return s.first == id; });
}

void Engine::advanceSceneExposure(float seconds) {
    for (auto& sg : sceneGraphs_)
        if (sg.graph) sg.graph->renderer().advanceExposureTime(seconds);
}

dom::Element* Engine::querySelector(const std::string& selector) const {
    if (!document_) return nullptr;

    if (!selector.empty() && selector[0] == '#') {
        return document_->getElementById(selector.substr(1));
    }

    return document_->querySelector(selector);
}

void Engine::dispatchClickOn(dom::Element* target) {
    if (!target) return;
    if (document_) document_->setActiveElement(target);
    dom::MouseEvent event("click");
    event.setIsTrusted(true);
    dispatchEvent(target, event);
}

scene::CullStats Engine::sceneCullStats() const {
    scene::CullStats sum;
    for (const auto& sg : sceneGraphs_) {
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
    out.reserve(sceneGraphs_.size());
    for (const auto& sg : sceneGraphs_) {
        if (!sg.graph) continue;
        dom::Element* el = liveElementOf(sg);
        if (!el) continue;
        const auto& style = el->computedStyle();
        auto dit = style.find("display");
        if (dit != style.end() && dit->second == "none") continue;
        out.push_back(sg.graph.get());
    }
    return out;
}

} // namespace bro::engine
