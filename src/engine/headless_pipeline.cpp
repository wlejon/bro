// Headless frames of the windowed frame loop (docs/headless.md, "The windowed
// pipeline"). advanceTime() runs style, layout and record inline on the
// calling thread and renders only when a script asks for pixels; a window
// runs a different machine: the frame's layout pass gated on the raster
// thread, the raster thread replaying into double-buffered layer pools, the presenter,
// idle holds and waits, the event pump and the source watcher. What lives
// only on that path (a leak, a race, a stall) is invisible to advanceTime.
// runPipelineFrames runs Engine::windowedFrame itself, the frame Engine::run
// loops on, presenting to the headless presenter's offscreen target.

#include "engine/engine.h"
#include "engine/engine_impl.h"
#include "engine/audio_timeline.h"
#include "engine/control.h"
#include "engine/frame_composite.h"
#include "engine/app_runtime.h"
#include "engine/frame_presenter.h"
#include "engine/frame_trace.h"
#include "engine/layout_pipeline.h"

#include "audio_inference/audio_inference.h"
#include "platform/event_loop.h"
#include "platform/window.h"
#include "platform/window_system.h"
#include "render/vulkan_presenter.h"
#include "util/interrupt.h"
#include "util/log.h"
#include "util/time.h"

#include <chrono>
#include <thread>

namespace bro::engine {

namespace {
// The refresh a real-time run is paced to, as a FIFO swapchain paces a window.
constexpr double kHeadlessRefreshMs = 1000.0 / 60.0;
}  // namespace

Engine::PipelineRun Engine::runPipelineFrames(int frames, double stepMs) {
    PipelineRunOptions opts;
    opts.stepMs = stepMs;
    return runPipelineFrames(frames, opts);
}

Engine::PipelineRun Engine::runPipelineFrames(int frames, const PipelineRunOptions& opts) {
    PipelineRun run;
    if (impl_->displayMode_ != DisplayMode::Headless || frames <= 0) return run;

    if (opts.realAudio || opts.audioLatencyMs > 0.0) {
        configureHeadlessRealtimeAudio(opts.audioLatencyMs);
    }
    if (opts.gpuLatencyMs >= 0.0) {
        audioTimeline().setInjectedGpuLatencyMs(opts.gpuLatencyMs);
    }
    const double stepMs = opts.stepMs;

    const bool startedHere = !impl_->headless_.pipelineStarted;
    if (startedHere) {
        impl_->headless_.pipelineStarted = true;
        // What a window brings up beside its frames: the event loop (over the
        // hidden window), the audio-inference worker, the source
        // watcher, the layout and raster threads, the main-loop waker.
        if (!impl_->eventLoop_ && impl_->window_) {
            impl_->eventLoop_ = platform::windowSystem().createEventLoop();
            if (impl_->eventLoop_) impl_->installWindowEventHandlers();
        }
        if (impl_->audioInference_) impl_->audioInference_->startThread();
        impl_->initAppWatcher();
        impl_->startFramePipeline();
        startControl();  // BRO_CONTROL's socket, as a window opens it
        impl_->installMainLoopWaker();
        LOG_INFO("Headless: windowed frame pipeline started (event loop: %s)", impl_->eventLoop_ ? "yes" : "no");
    }
    struct WakerGuard {
        Engine* self;
        bool active;
        ~WakerGuard() { if (active) self->impl_->removeMainLoopWaker(); }
    } wakerGuard{this, startedHere};

    // A clock that last moved under advanceTime (or an earlier run) starts
    // this run from now, not from then.
    impl_->clock_.restartWall();
    impl_->lastUIRenderMs_ = 0.0;
    impl_->headless_.pipelineVblankMs = util::currentTimeMs();
    impl_->headless_.pipelineStepMs = stepMs > 0.0 ? stepMs : 0.0;
    impl_->headless_.pipelineRefreshMs = opts.refreshHz > 0.0 ? 1000.0 / opts.refreshHz : 0.0;
    impl_->headless_.pipelineRun = PipelineRun{};
    impl_->headless_.pipelineRun.frameMs.reserve(static_cast<std::size_t>(frames));
    impl_->headless_.pipeline = true;
    impl_->running_ = true;

    const bool recordingInline =
        !opts.recordDir.empty() &&
        beginInlineAvRecording(*this, opts.recordDir, opts.recordScale, impl_->headless_.pipelineStepMs > 0.0);

    const double t0 = util::currentTimeMs();
    int n = 0;
    while (n < frames && impl_->running_ && !bro::util::interrupted()) {
        // (A frame's time is its start to the next's, as the screen sees it: its work,
        // its present and the wait for the vblank it is paced to.)
        const double frameStart = util::currentTimeMs();
        impl_->windowedFrame();
        ++n;
        // Stepped, each frame's raster lands before the next frame, as on a
        // machine that keeps up with every frame. Otherwise what a run of
        // stepped frames records and rasters would be the machine's speed (a
        // raster thread slower than the steps merged a change a frame into a
        // few passes); a real-time run keeps a window's own timing, races
        // and all. (The layout pass runs in the frame, on this thread.)
        if (impl_->headless_.pipelineStepMs > 0.0 && impl_->framePresenter_) {
            while (impl_->framePresenter_->isRasterBusyOrRequested()) impl_->framePresenter_->waitForRaster(100.0);
        }
        impl_->headless_.pipelineRun.frameMs.push_back(util::currentTimeMs() - frameStart);
    }

    // Leave the raster worker idle: what runs next (the script, advanceTime,
    // a capture) is on this thread, over the pools it reads.
    if (impl_->framePresenter_) {
        while (impl_->framePresenter_->isRasterBusyOrRequested()) impl_->framePresenter_->waitForRaster(100.0);
        if (impl_->framePresenter_->consumeIfReady()) impl_->traceRasterConsumed();
    }

    if (recordingInline) {
        finishInlineAvRecording(*this, impl_->headless_.pipelineStepMs > 0.0 ? impl_->headless_.pipelineStepMs : kHeadlessRefreshMs);
    }

    impl_->headless_.pipeline = false;
    impl_->running_ = false;
    run = impl_->headless_.pipelineRun;
    run.frames = n;
    run.wallMs = util::currentTimeMs() - t0;
    return run;
}

bool Engine::Impl::presentHeadlessPipelineFrame(const render::PresentFrame& frame) {
    bool presented = false;
    updatePresentComfort();
    if (vulkanPresenter_) {
        presented = vulkanPresenter_->present(frame);
        if (!presented) LOG_ERROR("Engine: presenting the headless pipeline frame failed");
        composite_->releaseSubmitted();
    } else {
        presented = static_cast<bool>(frame.below);  // the CPU composite is the frame
    }
    if (presented) {
        headless_.pipelinePresentedLast = true;
        noteFramePresented();
        ++headless_.pipelineRun.presented;
    }
    if (headless_.pipelineStepMs <= 0.0) {
        // A FIFO swapchain blocks the present until the next vblank (unpaced, as with
        // vsync off, it goes out at once).
        const double now = util::currentTimeMs();
        const double next = headless_.pipelineVblankMs + headless_.pipelineRefreshMs;
        if (headless_.pipelineRefreshMs > 0.0 && next > now) {
            std::this_thread::sleep_for(std::chrono::microseconds(static_cast<int64_t>((next - now) * 1000.0)));
            headless_.pipelineVblankMs = next;
        } else {
            headless_.pipelineVblankMs = now;
        }
        ++headless_.pipelineVblankSeq;
        if (trace_.frameTrace) {
            trace_.frameTrace->notePresentation(trace_.frameNumber, headless_.pipelineVblankMs, headless_.pipelineVblankSeq,
                                          headless_.pipelineRefreshMs > 0.0 ? headless_.pipelineRefreshMs : kHeadlessRefreshMs);
        }
        if (audioTimeline_) {
            audioTimeline_->notePresentation(trace_.frameNumber, headless_.pipelineVblankMs);
        }
        if (presented) captureInlineAvFrame(engine_, headless_.pipelineVblankMs);
    } else if (presented) {
        captureInlineAvFrame(engine_, clock_.virtualNow());
    }
    return presented;
}

}  // namespace bro::engine
