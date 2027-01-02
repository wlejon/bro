#include "engine/engine.h"
#include "engine/engine_impl.h"
#include "engine/audio_timeline.h"
#include "engine/audio_emitter_manager.h"
#include "engine/frame_composite.h"
#include "engine/control.h"
#include "engine/frame_trace.h"
#include "engine/game_input.h"
#include "engine/engine_drm.h"
#include "engine/frame_presenter.h"
#include "engine/layout_pipeline.h"
#include "engine/overflow.h"
#include "engine/replaced_elements.h"
#include "engine/navmesh_subsystem.h"
#include "engine/scene_audio_sync.h"
#include "engine/splash_status.h"
#include "engine/touch_input.h"
#include "render/vulkan_presenter.h"

#include "canvas/canvas_scene.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/event.h"
#include "layout/box.h"
#include "layout/element_ref_adapter.h"
#include "layout/shaped_text_metrics.h"
#include "audio_inference/audio_inference.h"
#include "platform/desktop_platform.h"
#include "platform/event_loop.h"
#include "platform/window.h"
#include "engine/host_runtime_bridge.h"

#include <broaudio/engine.h>
#include "scene/scene_graph.h"
#include "webgl/webgl2_context.h"
#include "util/frame_phase.h"
#include "util/interrupt.h"
#include "util/log.h"
#include "util/main_loop_wake.h"
#include "util/time.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <thread>
#include <vector>

namespace bro::engine {

double Engine::serverUptime() const {
    if (impl_->server_.startTime <= 0.0) return 0.0;
    return (util::currentTimeMs() - impl_->server_.startTime) / 1000.0;
}

void Engine::run() {
    if (impl_->displayMode_ == DisplayMode::Headless) {
        impl_->clock_.setVirtual(util::currentTimeMs());
        impl_->clock_.startAt(impl_->clock_.virtualNow());
        impl_->splash_->restartSplashClock(impl_->clock_.virtualNow());
        startControl();
        return;
    }

    if (impl_->displayMode_ == DisplayMode::Server) {
        impl_->running_ = true;
        util::setMainLoopWaker(
            [](void* ctx) {
                if (auto* b = static_cast<HostRuntimeBridge*>(ctx)) b->wakeHostServerWait();
            },
            &hostBridge());
        if (impl_->server_.tickRateExplicit) {
            LOG_INFO("[server] Running at %.0f ticks/sec", impl_->server_.tickRate);
        } else {
            LOG_INFO("[server] Running (event-driven)");
        }

        while (impl_->running_ && !impl_->server_.stopRequested && !bro::util::interrupted()) {
            util::FramePhaseScope phase(util::FramePhase::Script);
            double tickStart = util::currentTimeMs();

            const double scaledTickDtMs = impl_->clock_.step(impl_->clock_.wallSince(tickStart));

            if (!impl_->clock_.paused()) impl_->fireFrameCallbacks(scaledTickDtMs);

            phase.set(util::FramePhase::Tick);
            if (impl_->audioEngine_) impl_->audioEngine_->update();

            auto pumps = impl_->framePumps_;
            for (auto& pump : pumps) pump();

            if (!impl_->running_ || impl_->server_.stopRequested || bro::util::interrupted()) break;

            phase.set(util::FramePhase::Pacing);
            double elapsed = util::currentTimeMs() - tickStart;
            bool fixedTick = impl_->server_.tickRateExplicit;
            if (fixedTick) {
                double tickIntervalMs = 1000.0 / impl_->server_.tickRate;
                double sleepMs = tickIntervalMs - elapsed;
                if (sleepMs > 0.5) {
                    std::this_thread::sleep_for(
                        std::chrono::microseconds(static_cast<int64_t>(sleepMs * 1000.0)));
                }
            } else {
                // The frame pumps' work lands on threads that wake nobody (a
                // model loading, speech being made), as in an idle window
                // (idleWait), so it is looked for as often as there.
                double waitMs = Impl::kIdlePollMs;
                if (!impl_->clock_.paused()) {
                    const double scale = impl_->clock_.effectiveScale();
                    if (scale > 0.0) {
                        const double timerWaitMs = hostBridge().hostTimerDueInMs() / scale;
                        waitMs = std::min(waitMs, timerWaitMs);
                        if (timerWaitMs > 0.0 && hostBridge().hostFrameDueInMs() <= 0.0) {
                            const double rafWaitMs = std::max(0.0, (1000.0 / impl_->server_.tickRate) - elapsed);
                            waitMs = std::min(waitMs, rafWaitMs);
                        }
                    }
                }
                if (hostBridge().brokitHasWorkInFlight()) {
                    waitMs = std::min(waitMs, 5.0);
                }
                if (waitMs > 0.0) {
                    hostBridge().waitHostServerEvents(waitMs);
                }
            }
        }

        util::setMainLoopWaker(nullptr);
        LOG_INFO("[server] Stopped (uptime: %.1fs)", serverUptime());
        return;
    }

    if (impl_->displayMode_ == DisplayMode::Drm) {
        impl_->runDrm();
        return;
    }

    impl_->running_ = true;
    impl_->splash_->restartSplashClock(util::currentTimeMs());

    impl_->installWindowEventHandlers();
    impl_->windowFocused_ = impl_->window_->isFocused();

    impl_->startFramePipeline();

    impl_->eventLoop_->setModalWindowEventHook([this]() { impl_->modalFrame(); });
    startControl();
    impl_->installMainLoopWaker();
    struct WakerGuard {
        Engine* self;
        ~WakerGuard() { self->impl_->removeMainLoopWaker(); }
    } wakerGuard{this};

    while (impl_->running_) {
        if (bro::util::interrupted()) {
            impl_->running_ = false;
            break;
        }
        impl_->windowedFrame();
    }

    shutdown();
}

// The event loop's callbacks into the engine: input, window state, focus.
void Engine::Impl::installWindowEventHandlers() {
    const uint32_t mainWinId = window_ ? window_->windowId() : 0;
    auto mainWin = [mainWinId](uint32_t id) { return id == mainWinId || id == 0; };
    auto host = [this](uint32_t id) -> uint64_t {
        WindowHost* h = windowHosts_->byWindowId(id);
        return h ? h->id : 0;
    };
    eventLoop_->onQuit = [this]() { running_ = false; };
    eventLoop_->onQuitRequested = [this]() { return engine_.pageAllowsClose(); };
    eventLoop_->onCloseRequested = [this](uint32_t id) { engine_.handleWindowCloseRequested(id); };
    eventLoop_->onResize = [this, mainWin](uint32_t id, uint32_t w, uint32_t h) {
        if (appReloading_) return;
        if (mainWin(id)) engine_.handleResize((int)w, (int)h);
        else windowHosts_->resized(id, (int)w, (int)h);
    };
    eventLoop_->onMouseDown = [this, mainWin, host](uint32_t id, float x, float y, uint8_t b) {
        if (appReloading_) return;
        if (mainWin(id)) engine_.handleMouseDown(x, y, (int)b);
        else engine_.hostMouseDown(host(id), x, y, (int)b);
        input_.pointerSamples.clear();
    };
    eventLoop_->onMouseUp = [this, mainWin, host](uint32_t id, float x, float y, uint8_t b) {
        if (appReloading_) return;
        if (mainWin(id)) engine_.handleMouseUp(x, y, (int)b);
        else engine_.hostMouseUp(host(id), x, y, (int)b);
        input_.pointerSamples.clear();
    };
    eventLoop_->onMouseMove = [this, mainWin, host](uint32_t id, float x, float y, float xr, float yr) {
        if (appReloading_) return;
        if (mainWin(id)) engine_.handleMouseMove(x, y, xr, yr);
        else engine_.hostMouseMove(host(id), x, y, xr, yr);
        input_.pointerSamples.clear();
    };
    // The touch a window's fingers go to; null while there is none to take them.
    auto fingers = [this, mainWin, host](uint32_t id) -> TouchInput* {
        if (appReloading_) return nullptr;
        return mainWin(id) ? touch_.get() : engine_.hostTouch(host(id));
    };
    eventLoop_->onPointerSamples = [this, fingers](uint32_t id, uint64_t finger,
                                                   const std::vector<platform::PointerSample>& samples) {
        if (appReloading_ || samples.empty()) return;
        if (!finger) engine_.notePointerSamples(samples);
        else if (TouchInput* t = fingers(id)) t->samples(finger, samples);
    };
    eventLoop_->onKeyDown = [this, mainWin, host](uint32_t id, int32_t k, int32_t s, uint16_t m, bool r) {
        if (appReloading_) return;
        if (!r) traceKeyPress();
        if (mainWin(id)) engine_.handleKeyDown(k, s, (int)m, r);
        else engine_.hostKeyDown(host(id), k, s, (int)m, r);
    };
    eventLoop_->onKeyUp = [this, mainWin, host](uint32_t id, int32_t k, int32_t s, uint16_t m, bool r) {
        if (appReloading_) return;
        if (mainWin(id)) engine_.handleKeyUp(k, s, (int)m, r);
        else engine_.hostKeyUp(host(id), k, s, (int)m, r);
    };
    eventLoop_->onTextInput = [this, mainWin, host](uint32_t id, const std::string& t) {
        if (appReloading_) return;
        if (mainWin(id)) engine_.handleTextInput(t);
        else engine_.hostTextInput(host(id), t);
    };
    eventLoop_->onTextEditing = [this, mainWin, host](uint32_t id, const std::string& t, int32_t s, int32_t l) {
        if (appReloading_) return;
        if (mainWin(id)) engine_.handleTextEditing(t, s, l);
        else engine_.hostTextEditing(host(id), t, s, l);
    };
    eventLoop_->onWheel = [this, mainWin, host](uint32_t id, float x, float y, float dx, float dy) {
        if (appReloading_) return;
        if (mainWin(id)) engine_.handleWheel(x, y, dx, dy);
        else engine_.hostWheel(host(id), x, y, dx, dy);
    };
    eventLoop_->onDropFile = [this, mainWin, host](uint32_t id, const std::vector<std::string>& p, float x, float y) {
        if (appReloading_) return;
        if (mainWin(id)) engine_.handleDropFile(p, x, y);
        else engine_.hostDropFile(host(id), p, x, y);
    };
    eventLoop_->onDropText = [this, mainWin, host](uint32_t id, const std::string& t, float x, float y) {
        if (appReloading_) return;
        if (mainWin(id)) engine_.handleDropText(t, x, y);
        else engine_.hostDropText(host(id), t, x, y);
    };
    eventLoop_->onOwnDragMotion = [this, mainWin](uint32_t id, float x, float y) {
        if (appReloading_) return;
        if (mainWin(id)) engine_.handleOwnDragMotion(x, y);
    };
    eventLoop_->onOwnDragLeave = [this, mainWin](uint32_t id) {
        if (appReloading_) return;
        if (mainWin(id)) engine_.handleOwnDragLeave();
    };
    eventLoop_->onOwnDragDrop = [this, mainWin](uint32_t id, float x, float y) {
        if (appReloading_) return;
        if (mainWin(id)) engine_.handleOwnDragDrop(x, y);
    };
    eventLoop_->onOwnDragEnd = [this](const std::string& action) { if (!appReloading_) engine_.handleOwnDragEnd(action); };
    eventLoop_->onFingerDown = [fingers](uint32_t wid, uint64_t id, float x, float y, float p) {
        if (TouchInput* t = fingers(wid)) t->down(id, x, y, p);
    };
    eventLoop_->onFingerMove = [fingers](uint32_t wid, uint64_t id, float x, float y, float p) {
        if (TouchInput* t = fingers(wid)) t->move(id, x, y, p);
    };
    eventLoop_->onFingerUp = [fingers](uint32_t wid, uint64_t id, float x, float y) {
        if (TouchInput* t = fingers(wid)) t->up(id, x, y);
    };
    eventLoop_->onFingerCancel = [fingers](uint32_t wid, uint64_t id, float x, float y) {
        if (TouchInput* t = fingers(wid)) t->cancel(id, x, y);
    };
    eventLoop_->onGamepadAdded = [this](uint32_t id) { if (!appReloading_) gameInput_->handleGamepadAdded(id); };
    eventLoop_->onGamepadRemoved = [this](uint32_t id) { if (!appReloading_) gameInput_->handleGamepadRemoved(id); };
    eventLoop_->onGamepadButton = [this](uint32_t id, int b, bool down) { if (!appReloading_) gameInput_->handleGamepadButton(id, b, down); };
    eventLoop_->onGamepadAxis = [this](uint32_t id, int a, float v) { if (!appReloading_) gameInput_->handleGamepadAxis(id, a, v); };
    eventLoop_->onPointerLeft = [this, mainWin](uint32_t id) {
        if (mainWin(id)) input_.pointerInWindow = false;
        else if (WindowHost* h = windowHosts_->byWindowId(id)) h->pointerIn = false;
    };
    eventLoop_->onFocusLost = [this, mainWin](uint32_t id) {
        if (appReloading_) return;
        if (mainWin(id)) {
            engine_.setWindowFocused(false);
        } else {
            windowHosts_->focusChanged(id, false);
        }
    };
    eventLoop_->onFocusGained = [this, mainWin](uint32_t id) {
        if (appReloading_) return;
        if (mainWin(id)) {
            engine_.setWindowFocused(true);
        } else {
            windowHosts_->focusChanged(id, true);
        }
    };
    eventLoop_->onMinimized = [this, mainWin](uint32_t id) {
        if (mainWin(id)) engine_.setPageVisibility(false);
        else windowHosts_->minimizedChanged(id, true);
    };
    eventLoop_->onMaximized = [this, mainWin](uint32_t id) {
        if (mainWin(id)) engine_.setPageVisibility(true);
        else windowHosts_->minimizedChanged(id, false);
    };
    eventLoop_->onRestored = [this, mainWin](uint32_t id) {
        if (mainWin(id)) engine_.setPageVisibility(true);
        else windowHosts_->minimizedChanged(id, false);
    };
    eventLoop_->onOccluded = [this, mainWin](uint32_t id) { if (!mainWin(id)) windowHosts_->occludedChanged(id, true); };
    eventLoop_->onExposed = [this, mainWin](uint32_t id) {
        // The window system asked for the picture again: present the next
        // frame even if it is unchanged.
        if (mainWin(id)) composite_->invalidatePresented();
        else windowHosts_->occludedChanged(id, false);
    };
    eventLoop_->onSystemThemeChanged = [this]() { engine_.applyColorScheme(); };
    eventLoop_->onDisplayScaleChanged = [this, mainWin](uint32_t id) {
        if (appReloading_) return;
        if (mainWin(id)) engine_.handleDisplayScaleChanged();
        else windowHosts_->displayScaleChanged(id);
    };
}

// The raster worker and the handoff between it and this thread, and the
// layout pass's state (the pass itself runs on this thread).
void Engine::Impl::startFramePipeline() {
    raster_.ready.store(false, std::memory_order_relaxed);

    framePresenter_ = std::make_unique<FramePresenter>();
    layoutPipeline_ = std::make_unique<LayoutPipeline>();

    raster_.thread = std::thread(&Engine::Impl::rasterThreadFunc, this);
    raster_.ready.wait(false, std::memory_order_acquire);
}

// One frame of the windowed loop. Headless runs the same frame through
// runPipelineFrames (headless_pipeline.cpp), presenting to an offscreen target.
// A modal frame (modalFrame) runs from inside the poll of the frame that
// started the modal loop: it neither waits for the window system nor polls,
// and is never held idle.
namespace {

// Nothing of it is on the page: it or something it is in is display:none. Its
// scene keeps its time and its state, and is not drawn.
bool undisplayed(const dom::Element* el) {
    for (const dom::Node* n = el; n; ) {
        if (n->nodeType() == dom::NodeType::Element) {
            const auto& style = static_cast<const dom::Element*>(n)->computedStyle();
            if (auto it = style.find("display"); it != style.end() && it->second == "none") return true;
        }
        const auto* root = n->nodeType() == dom::NodeType::DocumentFragment ? dynamic_cast<const dom::ShadowRoot*>(n) : nullptr;
        n = root ? root->host() : n->parentNode();
    }
    return false;
}

}  // namespace

void Engine::Impl::windowedFrame(bool modal) {
    // Stepped headless frames: the clock moves a fixed step per frame and
    // nothing waits on the wall clock.
    const bool stepped = headless_.pipeline && headless_.pipelineStepMs > 0.0;
    {
        // Where the window system says when it wants the next frame (a
        // Wayland frame callback), wait for that here, before input is read
        // and the frame built: the frame then carries the newest input and
        // its present goes out at once. Without the wait, a vsynced present
        // holds the finished frame until the compositor's next frame, and
        // everything it shows is a refresh older than it need be.
        util::FramePhaseScope phase(util::FramePhase::Pacing);
        const double frameWaitStart = util::currentTimeMs();
        if (!modal) paceUnseen();
        if (window_ && !headless_.pipeline && !modal) window_->waitForFrame(kFrameWaitMaxMs);
        double frameStart = util::currentTimeMs();
        phase.set(util::FramePhase::Events);
        splash_->noteFrame(frameStart);
        // The window was resized while a busy stretch drew the splash: the
        // page is laid out at the size (and told) now, between frames.
        if (pageResizePending_ && !modal) {
            pageResizePending_ = false;
            engine_.handleResize(viewportWidth_, viewportHeight_);
        }

        // Where the window system reports presentation (Wayland) and frames
        // are paced by it (vsync), the clock advances to the vblank this
        // frame is expected on, as under DRM: frame starts wander within the
        // refresh period, the screen does not. With vsync off several frames
        // fall within one refresh, and each has its own time (snapped, they
        // would all read the same vblank and see no time pass). Elsewhere the
        // frame start is the best guess there is.
        double clockAt = frameStart;
        if (!vulkanSwapchain_ || vulkanSwapchain_->vsync() ||
            vulkanSwapchain_->presentMode() == VK_PRESENT_MODE_FIFO_KHR) {   // vsync off, no MAILBOX/IMMEDIATE
            const double last = trace_.frameTrace->lastPresentationMs();
            const double period = trace_.frameTrace->refreshPeriodMs();
            if (last > 0.0 && period > 0.0 && frameStart - last < 1000.0) {
                clockAt = last + period;
                while (clockAt < frameStart + 1.0) clockAt += period;
            }
        }
        double wallFrameDtMs = 0.0;
        if (stepped) {
            wallFrameDtMs = headless_.pipelineStepMs;
        } else {
            wallFrameDtMs = clock_.wallSince(clockAt);
        }
        // Headless keeps its virtual clock on the frames' time, so what a
        // script does after the run (advanceTime, timers) carries on from it.
        if (headless_.pipeline) clock_.advanceVirtual(wallFrameDtMs);
        const double scaledFrameDtMs = clock_.step(wallFrameDtMs);
        // The record spans the wait: it is this frame's pacing.
        traceFrameBegin(frameWaitStart);
        trace_.frameTrace->current().pacingWaitMs = frameStart - frameWaitStart;
        if (audioTimeline_) {
            const double refresh = trace_.frameTrace->refreshPeriodMs() > 0.5
                ? trace_.frameTrace->refreshPeriodMs() : (1000.0 / 60.0);
            const double predDisplayMs = clockAt > frameStart ? clockAt : (frameStart + refresh);
            audioTimeline_->beginFrame(trace_.frameNumber, frameStart, predDisplayMs,
                                       clock_.now() * 1e-3, stepped, refresh);
        }
        // With no device to pull the sound (headless, or a machine without one) each
        // frame renders its own length of it, as Engine::advanceTime does: an
        // AudioContext's clock, and what follows it, goes on.
        if (audioEngine_ && std::strcmp(audioEngine_->audioBackendName(), "none") == 0) {
            audioFrameCarry_ += wallFrameDtMs * audioEngine_->sampleRate() / 1000.0;
            const int audioFrames = static_cast<int>(std::floor(audioFrameCarry_ + 1e-9));
            audioFrameCarry_ -= audioFrames;
            if (audioFrames > 0) audioEngine_->renderBlock(audioFrames);
        }

        FrameRecord& rec = trace_.frameTrace->current();
        double tPhase = util::currentTimeMs();
        rec.eventsMs = tPhase - frameStart;
        phase.set(util::FramePhase::Control);
        control_->pump();
        {
            const double t = util::currentTimeMs();
            rec.controlMs = t - tPhase;
            tPhase = t;
        }

        phase.set(util::FramePhase::Misc);
        pollAppWatcher(util::currentTimeMs());
        // Inside a headless script file's runFrames the reload waits for the
        // script to return: it would unload the app modules the script
        // imported while the script still runs them (setDriverScriptRunning).
        if (pendingAppReload_ && !driverScriptRunning_) {
            // The reload tears down what the raster worker reads, so it runs
            // against a quiescent worker. Waiting for it here, rather than
            // only reloading on a frame that happens to find it idle, is what
            // makes the reload land at all under an app that renders every
            // frame — the worker is back at work before this point comes
            // round again.
            framePresenter_->waitUntilIdle();
            engine_.processPendingAppReload();
        }

        drainDocumentFrees();

        pumpVideoEvents();
        pumpTerminals();
        pumpRemoteViews();
        gpuCanvases_->pumpContextEvents();

        if (framePresenter_->consumeIfReady()) traceRasterConsumed();

        if (canvasScenes_.hasParked() && framePresenter_->isRasterIdle()) {
            canvasScenes_.releaseParked();
            if (gpu_) gpu_->collect();
        }
        {
            const double t = util::currentTimeMs();
            rec.miscMs = t - tPhase;
            tPhase = t;
        }

        phase.set(util::FramePhase::Input);
        if (!modal) {
            if (eventLoop_) {
                modalFramesRan_ = false;
                struct BoolReset { bool& f; ~BoolReset() { f = false; } };
                pollingEvents_ = true;
                BoolReset resetPolling{pollingEvents_};
                eventLoop_->pollEvents();
            }
            util::notePagePump("frame");
            platform::desktop::pumpEvents();
            if (eventLoop_ && eventLoop_->shouldQuit()) {
                running_ = false;
                return;
            }
            // The poll ran a window move or resize, and frames of their own
            // through it (modalFrame): this one's clock and record are from
            // before it. What the poll delivered goes to the next frame.
            if (modalFramesRan_) {
                modalFramesRan_ = false;
                return;
            }
        }
        beginGpuFrame();
        {
            const double t = util::currentTimeMs();
            rec.inputMs = t - tPhase;
            tPhase = t;
        }

        phase.set(util::FramePhase::Tick);
        pruneDetachedSceneGraphs();
        gpuCanvases_->prune();

        float worldFrameDt = 1.0f / 60.0f;
        {
            double nowMs = clock_.now();
            float frameDt = (lastFrameTimeMs_ > 0.0)
                ? static_cast<float>((nowMs - lastFrameTimeMs_) / 1000.0)
                : 1.0f / 60.0f;
            if (frameDt < 0.0f) frameDt = 0.0f;
            if (frameDt > 0.1f) frameDt = 0.1f;
            lastFrameTimeMs_ = nowMs;
            worldFrameDt = frameDt;
            bro::engine::pumpNavMeshObstacles(frameDt);
            for (auto& sg : sceneGraphs_) {
                sg.graph->syncAgents(frameDt);
                sg.graph->tickAnimations(frameDt);
            }
            float wheelDt = wallFrameDtMs > 0.0
                ? static_cast<float>(wallFrameDtMs / 1000.0)
                : 1.0f / 60.0f;
            if (wheelDt > 0.1f) wheelDt = 0.1f;
            engine_.drainWheelSmoothing(wheelDt);
            engine_.tickScrolls(wheelDt);
            tickInputAssist();
        }

        const double now = headless_.pipeline ? clock_.virtualNow() : util::currentTimeMs();
        systemPanels_->tick(now);
        if (!clock_.paused() && iframes_->tick(clock_.now())) uiDirty_ = true;
        if (!clock_.paused() && windowHosts_->tick(clock_.now())) uiDirty_ = true;
        if (systemPanels_->dirty()) uiDirty_ = true;

        gpuCanvases_->syncSizes();

        {
            const double tJs = util::currentTimeMs();
            phase.set(util::FramePhase::Script);
            if (!clock_.paused()) fireFrameCallbacks(scaledFrameDtMs);
            phase.set(util::FramePhase::Tick);
            rec.jsMs = util::currentTimeMs() - tJs;
        }

        {
            auto pumps = framePumps_;
            for (auto& pump : pumps) pump();
        }

        // Sync scene listener/emitters and harvest Box3D + GPU audio excitations
        // AFTER rAF (physics step) and framePumps_ (GPU readback poll), so contacts
        // rendered on Frame N are scheduled for Frame N's display vblank, not N+1.
        sceneAudioSync_.sync(worldFrameDt);
        if (worldAudio_) {
            worldAudio_->tick(engine_.audioEngine(), engine_.audioTimeline(), clock_.now() * 1e-3, worldFrameDt);
        }

        materializeSceneHtml();
        tickAccessibility();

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
            sg.graph->setDeviceScale(deviceScale_.render);
            if (sg.element && undisplayed(sg.element)) continue;
            phase.set(util::FramePhase::Scene);
            sg.graph->render();
            phase.set(util::FramePhase::Tick);
        }

        awaitTerminalEcho(frameStart);

        bool layoutIdle = layoutPipeline_->isIdle();
        bool layoutSignaled = false;
        double passMs = 0.0;
        // The last layout is in: what is under a still pointer now (a
        // replaced element, one appearing, a scroll), before this frame's.
        if (layoutIdle && hoverRecheckDue()) recheckHover();
        bool animActive = layoutPipeline_->animationsActive();

        bool sceneHtmlDirty = false;
        for (auto& sg : sceneGraphs_) {
            if (sg.graph && sg.graph->hasPendingHtmlWork()) { sceneHtmlDirty = true; break; }
        }

        // Scroll-driven animations follow this frame's scrolling (one a scroll
        // layer took leaves the document clean).
        if (document_) webAnimationManager_.updateTimelines();
        bool baseWasDirty = document_ && document_->isDirty();

        if (layoutIdle && framePresenter_->isRasterIdle() && document_ &&
            (baseWasDirty || animActive || sceneHtmlDirty || !hasRenderedOnce_)) {
            if (document_->isStructureDirty()) {
                ensureReplacedElements(document_->documentElement());
                iframes_->markStructureChanged();
            }
            LayoutPipeline::Snapshot ls;
            ls.vpWidth          = viewportWidth_;
            ls.vpHeight         = viewportHeight_;
            ls.insetTop         = engine_.contentTop();
            ls.insetRight       = engine_.contentRight();
            ls.insetBottom      = engine_.contentBottom();
            ls.animationsActive = animActive;
            ls.hoveredElement   = input_.hoveredElement.get();
            ls.timeMs           = clock_.now();
            const double tPass = util::currentTimeMs();
            runLayoutPass(ls);
            passMs = util::currentTimeMs() - tPass;
            traceLayoutSignalled();
            layoutSignaled = true;
            noteHoverRecheck();
        }
        // The pass is the record's layoutWait (traceLayoutClaimed), not tick.
        rec.tickMs = util::currentTimeMs() - tPhase - passMs;

        if (!uiDirty_ && framePresenter_->isRasterIdle() && subDocLayersChanged()) uiDirty_ = true;
        renderAndPresentFrame(frameStart, now, wallFrameDtMs, layoutSignaled, baseWasDirty);
        traceFrameEnd();

        // A held frame: nothing is due, so wait for work rather than run
        // the next frame (engine_idle.cpp). Outside the frame records: an
        // idle stretch is not a frame.
        if (headless_.idleHeld) {
            headless_.idleHeld = false;
            phase.set(util::FramePhase::Pacing);
            if (!stepped && !modal) idleWait();
        }
    }
}

// Win32 runs its own message loop for as long as the user drags the window
// by its title bar or an edge, inside the frame's pollEvents, and calls this
// on a timer from inside it. Frames go on there: timers, rAF, audio fed from
// script, layout and paint, at the size the window has now. Only from that
// poll, and one at a time: anything else that pumps the OS's messages is not
// at a point between frames.
void Engine::Impl::modalFrame() {
    // Not from a busy page's pump (util/page_pump.h): a native or a script
    // is mid-run below it.
    if (!pollingEvents_ || inModalFrame_ || !running_ || util::inPagePump()) return;
    if (window_) {
        int w = 0, h = 0;
        window_->getSize(w, h);
        // The resize events wait in the event queue until the drag ends.
        if (w > 0 && h > 0 && (w != viewportWidth_ || h != viewportHeight_)) engine_.handleResize(w, h);
    }
    struct BoolReset { bool& f; ~BoolReset() { f = false; } };
    inModalFrame_ = true;
    BoolReset resetModal{inModalFrame_};
    windowedFrame(/*modal=*/true);
    modalFramesRan_ = true;
}

void Engine::Impl::removeModalEventWatch() {
    if (eventLoop_) eventLoop_->setModalWindowEventHook(nullptr);
}

void Engine::Impl::drainDocumentFrees() {
    auto drain = [](dom::Document* doc) {
        if (doc && !doc->isStructureDirty()) doc->drainPendingFrees();
    };
    drain(document_.get());
    for (auto& d : iframes_->docs())
        if (d) drain(d->document.get());
    for (auto& h : windowHosts_->all())
        if (h) drain(h->document.get());
    for (auto& sys : systemPanels_->docs()) drain(sys.document.get());
}

size_t Engine::pendingDocumentFrees() const {
    size_t n = impl_->document_ ? impl_->document_->pendingFreeCount() : 0;
    for (auto& d : impl_->iframes_->docs())
        if (d && d->document) n += d->document->pendingFreeCount();
    for (auto& h : impl_->windowHosts_->all())
        if (h && h->document) n += h->document->pendingFreeCount();
    for (auto& sys : impl_->systemPanels_->docs())
        if (sys.document) n += sys.document->pendingFreeCount();
    return n;
}

void Engine::flushLayoutForRead(dom::Document* doc) {
    if (!doc || !impl_->textMetrics_ || !doc->isDirty() || !doc->documentElement()) return;
    if (doc->layoutIsCurrent()) return;
    if (doc == impl_->document_.get() && impl_->layoutPipeline_ && !impl_->layoutPipeline_->isIdle()) return;

    float width = 0.0f, height = 0.0f;
    dom::Element* hovered = nullptr;
    if (doc == impl_->document_.get()) {
        width  = static_cast<float>(contentWidth());
        height = static_cast<float>(contentHeight());
        hovered = impl_->input_.hoveredElement.get();
    } else {
        bool found = false;
        for (auto& sys : impl_->systemPanels_->docs()) {
            if (sys.document.get() != doc) continue;
            if (!impl_->systemPanels_->visible(sys)) return;
            width  = static_cast<float>(impl_->viewportWidth_);
            height = static_cast<float>(impl_->viewportHeight_);
            found = true;
            break;
        }
        for (auto& frame : impl_->iframes_->docs()) {
            if (!frame || frame->document.get() != doc) continue;
            width  = static_cast<float>(frame->boxW);
            height = static_cast<float>(frame->boxH);
            hovered = frame->hoveredElement.get();
            found = true;
            break;
        }
        for (auto& host : impl_->windowHosts_->all()) {
            if (!host || host->pendingClose || host->document.get() != doc) continue;
            width  = static_cast<float>(host->boxW);
            height = static_cast<float>(host->boxH);
            hovered = host->hoveredElement.get();
            found = true;
            break;
        }
        if (!found) {
            // A sub-document whose scripts run as it loads is in no list yet,
            // but it has its viewport. One without (a DOMParser's) has no layout.
            width  = doc->mediaContext().viewportWidth;
            height = doc->mediaContext().viewportHeight;
        }
        if (width <= 0.0f) return;
    }

    const double tForced = util::currentTimeMs();
    util::FramePhaseScope phase(util::FramePhase::Style);
    if (doc->isStructureDirty()) {
        impl_->ensureReplacedElements(doc->documentElement());
        // The pass below leaves the document clean: a frame put in since is told of now.
        impl_->iframes_->markStructureChanged();
    }

    dom::Element* previousHover = impl_->input_.hoveredElement.get();
    layout::ElementRefAdapter::setHoveredElement(hovered);
    // A transition or animation this resolve starts starts now, on the
    // scaled clock, as one the frame's layout pass starts does (it hands the
    // document its pass's time). The document still held the last pass's: a
    // page idle for a while (a tooltip's timer) started a 120 ms fade-in
    // hundreds of ms in the past, finished at its first tick, and left the
    // frame it was recorded in (opacity 0) on screen until the next input.
    if (doc == impl_->document_.get()) doc->setTransitionManager(&impl_->transitionManager_, impl_->clock_.now());
    doc->resolveStyles();
    if (doc == impl_->document_.get()) impl_->syncPageFonts();
    phase.set(util::FramePhase::Layout);
    if (doc->isLayoutDirty() || doc->isStructureDirty() || !doc->layoutRoot()) {
        doc->performLayout(width, height, *impl_->textMetrics_);
        if (dom::WebAnimationManager& web = webAnimationManagerFor(doc); web.hasTimelines())
            dom::settleTimelines(*doc, web, width, height, *impl_->textMetrics_);
    }

    doc->clearDirty();
    doc->markPaintDirty();

    if (hovered != previousHover)
        layout::ElementRefAdapter::setHoveredElement(previousHover);

    if (doc == impl_->document_.get())
        impl_->updateDocumentHeight();

    doc->noteLayoutCurrent();

    // Script-forced layout (a geometry read after a mutation), for the trace.
    if (impl_->trace_.frameTrace) {
        FrameRecord& rec = impl_->trace_.frameTrace->current();
        ++rec.forcedLayouts;
        rec.forcedLayoutMs += util::currentTimeMs() - tForced;
    }
}

// The main window gained or lost input focus (the window system's event, or
// headless windowFocus()): the page told, and what the viewer asks of an app
// in the background (attention.*) applied.
void Engine::setWindowFocused(bool focused) {
    if (impl_->windowFocused_ == focused) return;
    impl_->windowFocused_ = focused;
    if (!focused) exitPointerLock();
    setPageVisibility(focused);
    dispatchWindowFocusChange(focused);
    applyAttention();
}

void Engine::dispatchWindowFocusChange(bool focused) {
    dom::Event evt(focused ? "focus" : "blur", false, false);
    evt.setIsTrusted(true);
    dispatchWindowEvent(evt);
    hostBridge().dispatchWindowFocus(focused);
}

} // namespace bro::engine
