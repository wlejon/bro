// The windowed loop with nothing to do. A frame whose picture is the one on
// screen is not presented again (holdUnchangedFrame); where the event loop
// can block, a frame is held only when nothing is about to change the
// picture, and the loop then waits for work instead of the next vblank:
// input, a wake from another thread, the next timer, a terminal's blink, or
// kIdlePollMs, whichever comes first. Anything animating (a CSS animation, a
// requestAnimationFrame loop, a playing video, a 3D scene in which something
// moves or still settles (scene/scene_stillness.h), a WebGL canvas) keeps
// every frame presented, paced by the swapchain as before.
#include "engine/engine.h"
#include "engine/engine_impl.h"
#include "engine/app_runtime.h"
#include "engine/control.h"
#include "engine/frame_presenter.h"
#include "engine/layout_pipeline.h"
#include "engine/splash_status.h"
#include "engine/window_host.h"

#include "engine/host_runtime_bridge.h"
#include "dom/document.h"
#include "layout/el_terminal.h"
#include "platform/event_loop.h"
#include "platform/window.h"
#include "render/vulkan_presenter.h"
#include "util/main_loop_wake.h"
#include "util/time.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>

namespace bro::engine {

namespace {

void wakeWindowLoop(void* ctx) {
    if (auto* loop = static_cast<platform::EventLoop*>(ctx)) loop->wake();
}

}  // namespace

void Engine::Impl::installMainLoopWaker() {
    if (!eventLoop_ || !eventLoop_->canWaitEvents()) return;
    util::setMainLoopWaker(&wakeWindowLoop, eventLoop_.get());
}

void Engine::Impl::removeMainLoopWaker() {
    util::setMainLoopWaker(nullptr);
}

bool Engine::Impl::windowIdle() const {
    // Headless frames of the windowed pipeline wait on the event loop when
    // there is one, else they sleep (idleWait).
    if (!headless_.pipeline && (!eventLoop_ || !eventLoop_->canWaitEvents())) return false;
    if (!hasRenderedOnce_ || uiDirty_ || systemPanels_->dirty() || raster_.appBaseDirty || splash_->splashVisible() || splash_->statusVisible() ||
        pendingAppReload_)
        return false;
    if (document_ && document_->isDirty()) return false;
    if (viewTransitions_ && viewTransitions_->active()) return false;
    // A pass in flight (or its result not yet taken), or animations it is
    // running.
    if (!layoutPipeline_ || !layoutPipeline_->isIdle() || layoutPipeline_->animationsActive() ||
        layoutPipeline_->promotedActive() || layoutPipeline_->baseAnimated())
        return false;
    if (!framePresenter_ || !framePresenter_->isRasterIdle()) return false;
    if (vulkanPresenter_ && vulkanPresenter_->flashSettling()) return false;  // presents still owed
    if (wheelResidualY_ != 0.0f) return false;
    if (document_ && document_->scrollMotion() && document_->scrollMotion()->active()) return false;
    if (clickThrough_.inputRegionStale) return false;  // a click-through region still to catch up
    if (control_ && control_->hasTickers()) return false;  // input timelines, recordings
    if (gpuCanvases_ && gpuCanvases_->webgpuWaiting()) return false;  // its promises settle in a coming turn
    // Script with work for the very next frame: a requestAnimationFrame
    // callback, promise jobs, a host task, a timer already due.
    if (!clock_.paused() && hostBridge().hostFrameDueInMs() <= 0.0) return false;
    return true;
}

void Engine::releaseHeapOnHeldFrame() {
    // Gone idle: hand the heaps' free pages back. The start leaves tens of
    // MB free in the heap (the page's compile, its tier-ups, the first
    // layouts and rasters), so the first releases come soon after it (2 s,
    // then 10 s); later ones at most once a minute. Only after frames were
    // drawn since the last: an idle window frees nothing new.
    if (impl_->heldFrame_ + 1 != impl_->trace_.frameNumber) impl_->trace_.drawnSinceTrim = true;  // the frame before this one was drawn
    if (!impl_->trace_.drawnSinceTrim || impl_->displayMode_ != DisplayMode::Windowed) return;
    const double sinceStart = sinceStartMs();
    if (sinceStart < 2000.0) return;
    const double gap = impl_->trace_.lastTrimMs < 10000.0 ? 8000.0 : 60000.0;
    if (impl_->trace_.lastTrimMs >= 0.0 && sinceStart - impl_->trace_.lastTrimMs < gap) return;
    impl_->trace_.lastTrimMs = sinceStart;
    impl_->trace_.drawnSinceTrim = false;
    // The JS heap's young generation first (a minor collection empties its
    // eden, whose pages then go), the compiled functions' MIR bodies (their
    // bytecode or native code is what runs), then the C heap's free pages.
    hostBridge().releaseIdleJsHeap();
    hostBridge().releaseIdleCompiledBodies();
    releaseFreeHeapPages();
}

// With every window minimized or hidden the swapchains present nothing, and a
// page with a requestAnimationFrame loop would run it as fast as it can (120
// thousand times a second). It runs at 60 a second instead; events and wakes
// from other threads end the wait.
void Engine::Impl::paceUnseen() {
    if (!window_ || headless_.pipeline || !(window_->isMinimized() || window_->isHidden())) return;
    if (!eventLoop_ || (windowHosts_ && windowHosts_->anyOnScreen())) return;
    const double waitMs = clock_.lastWall() + 1000.0 / 60.0 - util::currentTimeMs();
    if (waitMs > 0.0) eventLoop_->waitEvents(waitMs);
}

void Engine::Impl::idleWait() {
    double waitMs = kIdlePollMs;
    if (!clock_.paused()) {
        // Timer deadlines are on the scaled clock.
        const double scale = clock_.effectiveScale();
        if (scale > 0.0) waitMs = std::min(waitMs, hostBridge().hostFrameDueInMs() / scale);
    }
    const double now = util::currentTimeMs();
    layout::ElTerminal::forEach([&](layout::ElTerminal& t) { waitMs = std::min(waitMs, t.nextRepaintInMs(now)); });
    waitMs = std::min(waitMs, titleTooltipDueInMs());  // a title about to show
    waitMs = std::min(waitMs, interestDueInMs());
    // The clock steps to the vblank a frame is expected on (windowedFrame),
    // so a frame starting before the last frame's instant moves it not at
    // all: a timer due sooner than that cannot fire until then. Waking for
    // it only ran held frames back to back, each a frame of a headless
    // runFrames(n), until the instant passed.
    if (const double untilInstant = clock_.lastWall() - 1.0 - now; untilInstant > waitMs)
        waitMs = std::min(untilInstant, kIdlePollMs);
    if (waitMs <= 0.0) return;
    if (eventLoop_ && eventLoop_->canWaitEvents())
        eventLoop_->waitEvents(waitMs);
    else
        std::this_thread::sleep_for(std::chrono::microseconds(static_cast<int64_t>(waitMs * 1000.0)));
}

}  // namespace bro::engine
