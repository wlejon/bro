// The frame flight recorder's hooks into the frame loops (frame_trace.h), and
// starting the agent control socket (control.h). The loops time their own
// phases into frameTrace_->current(); these fill in what crosses threads —
// the layout pass the frame waited on, the raster result it showed — and
// close the record with the flip it presented on.

#include "engine/engine.h"
#include "engine/engine_impl.h"
#include "engine/audio_timeline.h"
#include "engine/app_runtime.h"
#include "engine/control.h"
#include "engine/frame_trace.h"
#include "engine/layout_pipeline.h"
#include "layout/el_terminal.h"
#include "platform/window.h"
#include "render/vulkan_presenter.h"
#include "render/vulkan_swapchain.h"
#include "util/boot_trace.h"
#include "util/log.h"
#include "util/time.h"

#ifdef __linux__
#include "render/kms_direct_presenter.h"
#endif

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <filesystem>

#if defined(_WIN32)
#include <process.h>
#else
#include <unistd.h>
#endif

namespace bro::engine {

void Engine::Impl::traceFrameBegin(double frameStart) {
    ++trace_.frameNumber;
    trace_.frameTrace->begin(trace_.frameNumber, frameStart);
    // A window system that reports when frames reached the screen (Wayland
    // presentation-time) fills in their vblanks after the fact, and is told
    // which frame the coming present belongs to.
    if (displayMode_ == DisplayMode::Windowed && window_) {
        for (const platform::PresentedFrame& p : window_->takePresentedFrames()) {
            if (p.presented) {
                trace_.frameTrace->notePresentation(p.tag, p.presentedMs, p.sequence, p.refreshMs);
                if (audioTimeline_) audioTimeline_->notePresentation(p.tag, p.presentedMs);
            }
        }
        if (vulkanSwapchain_) {
            for (const auto& cp : vulkanSwapchain_->takeCompletedPresents()) {
                trace_.frameTrace->notePresentation(cp.tag, cp.completedMs, cp.presentId, 0.0);
                if (audioTimeline_) audioTimeline_->notePresentation(cp.tag, cp.completedMs);
            }
            vulkanSwapchain_->setPresentTag(trace_.frameNumber);
        }
    }
#ifdef __linux__
    if (auto* kms = vulkanPresenter_ ? vulkanPresenter_->kmsDirectPresenter() : nullptr) {
        trace_.flipCountAtFrameStart = kms->lastFlip().count;
        if (trace_.frameTrace->refreshPeriodMs() <= 0.0) trace_.frameTrace->setRefreshPeriodMs(kms->refreshPeriodMs());
    }
#endif
}

void Engine::Impl::traceLayoutSignalled() {
    FrameRecord& r = trace_.frameTrace->current();
    r.layoutRan = true;
    trace_.layoutSignalTimeMs = clock_.now();
}

void Engine::Impl::traceLayoutClaimed() {
    FrameRecord& r = trace_.frameTrace->current();
    r.styleMs = raster_.layoutPassTimes.styleMs;
    r.layoutPassMs = raster_.layoutPassTimes.layoutMs;
    r.animTickMs = raster_.layoutPassTimes.animTickMs;
    r.layoutWaitMs = r.styleMs + r.animTickMs + r.layoutPassMs;
    r.activeAnimations = raster_.layoutPassTimes.activeAnimations;
    r.promotedElements = raster_.layoutPassTimes.promoted;
    r.layoutPerformed = raster_.layoutPassTimes.layoutPerformed;
}

void Engine::Impl::traceRasterSignalled() {
    trace_.frameTrace->current().rasterSignalled = true;
    trace_.contentGenSignalled = trace_.frameNumber;
    trace_.contentTimeSignalled = trace_.layoutSignalTimeMs;
}

void Engine::Impl::traceRasterConsumed() {
    FrameRecord& r = trace_.frameTrace->current();
    r.rasterConsumed = true;
    r.rasterMs = raster_.rasterPassTimes.rasterMs;
    trace_.contentGenShown = trace_.contentGenSignalled;
    trace_.contentTimeShown = trace_.contentTimeSignalled;
}

void Engine::Impl::traceKeyPress() {
    FrameRecord& r = trace_.frameTrace->current();
    if (r.keyAtMs == 0.0) r.keyAtMs = util::currentTimeMs();
}

void Engine::Impl::traceFrameEnd() {
    FrameRecord& r = trace_.frameTrace->current();
    r.endMs = util::currentTimeMs();
    // Terminals: input written to a program this frame, and output newer
    // than any shown before taken for this frame's paint.
    double newestOutput = trace_.ptyOutputTraced;
    layout::ElTerminal::forEach([&](layout::ElTerminal& t) {
        const double in = t.lastInputMs();
        if (in >= r.startMs && (r.ptyWriteAtMs == 0.0 || in < r.ptyWriteAtMs)) r.ptyWriteAtMs = in;
        newestOutput = std::max(newestOutput, t.shownOutputMs());
    });
    if (newestOutput > trace_.ptyOutputTraced) {
        r.ptyOutputAtMs = newestOutput;
        trace_.ptyOutputTraced = newestOutput;
    }
    r.contentGen = trace_.contentGenShown;
    r.contentTimeMs = trace_.contentTimeShown;
    // Headless's advanceTime has no layout pipeline; its step set the flag as it ticked.
    if (layoutPipeline_) r.animating = layoutPipeline_->animationsActive() || layoutPipeline_->promotedActive();
    // A KMS frame's flip fills in its vblank when it lands (drmFlipLanded),
    // usually before this, sometimes during the next frame.
    if (!r.presented && displayMode_ != DisplayMode::Drm && r.presentMs > 0.0) r.presented = 1;
    // The boot trace has where a long frame's time went (util/boot_trace.h).
    if (util::bootTraceOn() && r.endMs - r.startMs >= 100.0) {
        char buf[256];
        std::snprintf(buf, sizeof(buf),
                      "%.0f ms: events %.0f, control %.0f, misc %.0f, input %.0f, tick %.0f (js %.0f), layout %.0f, "
                      "record %.0f, composite %.0f, present %.0f, pacing %.0f, gc %.0f",
                      r.endMs - r.startMs, r.eventsMs, r.controlMs, r.miscMs, r.inputMs, r.tickMs, r.jsMs,
                      r.layoutWaitMs, r.recordMs, r.compositeMs, r.presentMs, r.pacingWaitMs, r.gcMs);
        util::bootMark("long frame", buf);
    }
    trace_.frameTrace->commit();
}

void Engine::startControl() {
    if (impl_->control_->running()) return;
    const char* env = std::getenv("BRO_CONTROL");
    const bool off = env && (std::strcmp(env, "0") == 0 || std::strcmp(env, "off") == 0);
    const bool on = env && *env && !off;
    if (off) return;
    const bool display = impl_->displayMode_ == DisplayMode::Drm || impl_->desktopShell_;
    // An app in a session whose display serves the agent view serves its own
    // endpoint, so the display finds it by process id: one the display
    // started (BRO_CONTROL_SESSION), or one started otherwise (a systemd
    // unit) while the display's endpoint is there.
    const char* session = std::getenv("BRO_CONTROL_SESSION");
    const bool inSession = (session && *session && std::strcmp(session, "0") != 0) ||
                           (!display && !session && impl_->displayMode_ == DisplayMode::Windowed &&
                            controlDisplayServes());
    if (!display && !on && !inSession) return;
    // The display server (or the session's desktop shell) is "display";
    // anything else is named after its app and pid, so several can run side
    // by side. BRO_CONTROL=<name> (not 1) picks the name.
    std::string name;
    if (on && std::strcmp(env, "1") != 0 && std::strcmp(env, "on") != 0) {
        name = env;
    } else if (display) {
        name = "display";
    } else {
        // The app's id (its manifest's, else its folder's name), so an
        // embedder whose UI folder is a generic ui/ is still itself.
        std::string app = currentApp().id;
        if (app.empty()) app = std::filesystem::path(impl_->appDir_).filename().string();
        if (app.empty()) app = "bro";
#if defined(_WIN32)
        const long long pid = ::_getpid();
#else
        const long long pid = ::getpid();
#endif
        // Endpoint names are at most 64 characters: the app gives way, the pid stays.
        const std::string suffix = "-" + std::to_string(pid);
        name = app.substr(0, 64 - suffix.size()) + suffix;
    }
    for (char& c : name)
        if (!std::isalnum(static_cast<unsigned char>(c)) && c != '-' && c != '_' && c != '.') c = '_';
    if (name.size() > 64) name.resize(64);
    std::string why;
    if (!impl_->control_->start(name, &why)) LOG_WARN("Engine: agent control not started: %s", why.c_str());
}

}  // namespace bro::engine
