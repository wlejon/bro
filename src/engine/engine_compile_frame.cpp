// Frames drawn while the page thread is busy at boot: while a page script
// compiles on another thread (bronze_host/eval_jit.cpp, compileWithPumping),
// and while the page's scripts wait on natives that do their work elsewhere
// (util/page_pump.h). What the window shows is the page's own markup — its
// HTML and CSS are parsed and laid out before any script compiles — with a
// compile's progress published on <html>, so an app's loading screen is
// ordinary markup and CSS (docs/compile-progress.md).
// No script of the page runs from here: no timers, no rAF, no input dispatch
// beyond what the event loop's handlers already do (a compile's frames poll
// the event loop; a busy page's pump leaves the events queued).

#include "engine/engine.h"
#include "engine/engine_impl.h"
#include "engine/layout_pipeline.h"
#include "engine/splash_status.h"

#include "dom/document.h"
#include "dom/element.h"
#include "platform/event_loop.h"
#include "platform/window.h"
#include "platform/window_system.h"
#include "render/recording_renderer.h"
#include "render/skia_backend.h"
#include "util/page_pump.h"
#include "util/time.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <thread>

namespace bro::engine {

namespace {

Engine* g_pumpEngine = nullptr;

void enginePagePump(util::PumpReason reason) {
    if (g_pumpEngine) g_pumpEngine->pumpWhileBusy(reason);
}

}  // namespace

void Engine::setCompileProgress(bool compiling, double progress) {
    impl_->splash_->setCompileProgress(compiling ? std::clamp(progress, 0.0, 1.0) : -1.0);  // the splash's work line
    dom::Element* root = impl_->document_ ? impl_->document_->documentElement() : nullptr;
    if (!root) return;
    if (!compiling) {
        if (root->hasAttribute("bro-compiling")) {
            root->removeAttribute("bro-compiling");
            root->style().removeProperty("--bro-compile-progress");
        }
        return;
    }
    char text[32];
    std::snprintf(text, sizeof(text), "%.3f", std::clamp(progress, 0.0, 1.0));
    if (!root->hasAttribute("bro-compiling")) root->setAttribute("bro-compiling", "");
    if (root->style().getProperty("--bro-compile-progress") != text) {
        root->style().setProperty("--bro-compile-progress", text);
    }
}

// The page's markup as it stands, laid out and presented: a boot frame.
void Engine::drawBootFrame() {
    if (!impl_->window_) return;
    // A resize while booting: the run loop's handler is not installed yet,
    // so the window's size is read back directly.
    int winW = 0, winH = 0;
    impl_->window_->getSize(winW, winH);
    if (winW > 0 && winH > 0 &&
        (impl_->pageResizePending_ || winW != impl_->viewportWidth_ || winH != impl_->viewportHeight_)) {
        impl_->pageResizePending_ = false;
        handleResize(winW, winH);
    }

    // Not between a layout pass and the frame's claim of it; at boot there
    // is no pipeline yet.
    if (impl_->layoutPipeline_ && !impl_->layoutPipeline_->isIdle()) return;
    auto* skia = dynamic_cast<render::SkiaRenderer*>(impl_->renderer_.get());
    if (!skia || !impl_->document_ || !impl_->document_->documentElement()) return;

    // The markup's CSS animations and transitions run through the boot: the
    // engine's clock goes on by the time since the last boot frame (a long
    // gap counts as one frame), and what the tick changed is painted below.
    // Their events stay pending for the first frame of the run loop.
    static double s_lastBootFrameMs = 0.0;
    const double bootNow = util::currentTimeMs();
    if (s_lastBootFrameMs > 0.0) impl_->clock_.startAt(impl_->clock_.now() + std::clamp(bootNow - s_lastBootFrameMs, 0.0, 50.0));
    s_lastBootFrameMs = bootNow;
    impl_->document_->setTransitionManager(&impl_->transitionManager_, impl_->clock_.now());
    impl_->animationManager_.setKeyframes(&impl_->document_->cascade().keyframes());
    impl_->document_->setAnimationManager(&impl_->animationManager_);
    impl_->document_->setWebAnimationManager(&impl_->webAnimationManager_);
    const bool animActive = impl_->transitionManager_.tick(impl_->clock_.now()) | impl_->animationManager_.tick(impl_->clock_.now()) |
                            impl_->webAnimationManager_.tick(impl_->clock_.now());
    if (animActive) impl_->document_->markPaintDirty();
    // Laid out as a script's geometry read lays it out (mid-script too): the
    // paint half of the dirty flag stays armed for the first frame, and a
    // structure change leaves the frame its iframe sync.
    if (impl_->document_->isDirty()) {
        if (impl_->document_->isStructureDirty()) impl_->iframes_->markStructureChanged();
        flushLayoutForRead(impl_->document_.get());
    }
    if (!impl_->document_->layoutRoot()) return;

    const int w = impl_->viewportWidth_;
    const int h = impl_->viewportHeight_;
    const int insetTop = contentTop();
    const int cw = std::max(1, w - contentRight());
    const int ch = std::max(1, h - insetTop - contentBottom());
    std::vector<UILayer> appLayers, systemLayers;
    render::CommandBuffer appCmds, sysCmds;
    impl_->recordAppLayers(appCmds, w, h, insetTop, contentRight(), contentBottom(), impl_->scrollY_);
    impl_->recordSystemPanelLayers(sysCmds, w, h);

    impl_->beginGpuFrame();
    skia->beginFrame(w, h);
    skia->setDeviceScale(impl_->deviceScale_.render);
    impl_->replayAppLayers(skia, appCmds, impl_->raster_.screenshotHtmlPool, impl_->raster_.screenshotHtmlPoolW, impl_->raster_.screenshotHtmlPoolH,
                    impl_->deviceScale_.toDevice(cw), impl_->deviceScale_.toDevice(ch), appLayers);
    impl_->replaySystemPanelLayers(skia, sysCmds, impl_->raster_.screenshotSystemPool, impl_->raster_.screenshotSystemPoolW, impl_->raster_.screenshotSystemPoolH,
                            impl_->deviceScale_.toDevice(w), impl_->deviceScale_.toDevice(h), systemLayers);
    skia->setDeviceScale(1.0f);
    skia->endFrame();

    impl_->beginFrameComposite();
    if (impl_->drmCtx_) impl_->drmCtx_->clientLayersComposited = false;
    impl_->compositeLayers(appLayers, insetTop);
    impl_->compositeRemainingClientWindows();
    impl_->compositeLayers(systemLayers);
    impl_->presentWhat_ = "boot";
    impl_->presentCurrentFrame();
    impl_->presentWhat_ = "frame";
    impl_->releaseClientWindowFrames();
}

void Engine::pumpCompileFrame(double progress) {
    setCompileProgress(true, progress);
    if (impl_->displayMode_ != DisplayMode::Windowed || !impl_->window_ || !impl_->renderer_) {
        std::this_thread::sleep_for(std::chrono::milliseconds(16));
        util::notePagePump();
        return;
    }
    if (impl_->eventLoop_) {
        impl_->eventLoop_->pollEvents();
    } else {
        platform::pumpEvents();
    }
    util::notePagePump("compile");
    const double frameStart = util::currentTimeMs();
    if (impl_->splash_->splashVisible()) {
        // The splash covers the window. A compile in the run loop is one a
        // frame's script asked for, inside that frame.
        presentBusySplash(/*advanceFrame=*/!impl_->running_);
    } else {
        drawBootFrame();
    }

    // About one frame per display refresh; the compile is on another core.
    const double spent = util::currentTimeMs() - frameStart;
    if (spent < 16.0) {
        std::this_thread::sleep_for(std::chrono::microseconds(static_cast<int64_t>((16.0 - spent) * 1000.0)));
    }
}

// Headless has no window to answer: the pump is only noted (pumpPageThread),
// which keeps a headless run's boot timeline comparable to a window's and its
// frames deterministic. A window processes its messages, leaving the events
// queued for the next frame's poll, and while the page boots (before the run
// loop) a native's wait on CPU work draws the page as it stands. Script
// interrupted mid-run draws nothing of the page; nor does a GPU wait (a frame
// would recycle the frame resources it waits to read), or a wait inside a
// frame.
//
// The splash, while it is up, is drawn from every pump but a GPU wait's, boot
// or frames, script interrupted or not: it runs no script and dispatches
// nothing, and draws within the GPU frame slot the busy stretch holds
// (presentBusySplash), so a long stretch of script never leaves it standing
// still. A GPU wait may be the engine's own, inside a present or a slot's
// turn; a script's (a kernel's dispatch or read) pumps as Interrupt
// (util::ScriptGpuWait).
void Engine::pumpWhileBusy(util::PumpReason reason) {
    if (impl_->displayMode_ != DisplayMode::Windowed || !impl_->window_) return;
    platform::pumpEvents();
    if (!impl_->renderer_) return;
    if (impl_->splash_->splashVisible()) {
        if (reason != util::PumpReason::GpuWait) {
            impl_->splash_->noteBusyInScript(reason == util::PumpReason::Interrupt);
            presentBusySplash(/*advanceFrame=*/false);
        }
        return;
    }
    // (InFrame: inside a frame's recording, where a boot frame's new slot
    // would recycle what the recording holds.)
    if (reason != util::PumpReason::Wait || impl_->running_) return;
    static double s_lastDrawMs = 0.0;
    const double now = util::currentTimeMs();
    if (now - s_lastDrawMs < 16.0) return;
    s_lastDrawMs = now;
    drawBootFrame();
}

void Engine::installPagePump() {
    util::setPageThread();
    g_pumpEngine = this;
    util::setPagePump(&enginePagePump);
}

void Engine::removePagePump() {
    if (g_pumpEngine != this) return;
    util::setPagePump(nullptr);
    g_pumpEngine = nullptr;
}

} // namespace bro::engine
