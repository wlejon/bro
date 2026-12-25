#pragma once

// Which part of its frame the engine's thread is in, for whoever looks at it
// from outside while it runs: the profiler's sampler (bronze_host/
// profile_capture.h) keeps it with each sample. The parts are the flight
// recorder's (engine/frame_trace.h), with the scenes' rendering apart from the
// tick that calls it, and layout forced by a script's read under style and
// layout rather than the script's part.
//
// Entering a part is a load and two stores of one word. Only the engine's
// thread writes it.

#include <atomic>
#include <cstddef>
#include <cstdint>

namespace bro::util {

enum class FramePhase : uint32_t {
    Outside,    // between frames, or a script driving the engine from outside one
    Events,     // transition and animation events
    Control,    // agent-control commands and the input they inject
    Misc,       // source watcher, media, terminals, taking the raster result
    Input,      // the window system's events and their handlers
    Tick,       // what advances with the clock: scenes, audio, observers, pumps
    Script,     // timers, promises, requestAnimationFrame
    Scene,      // the 3D scenes' rendering, the CPU side
    Style,
    Layout,
    Record,     // display lists and layers
    Composite,  // canvases, the composite's commands
    Present,
    Pacing,     // waiting for the next frame's time
    Gc,         // the JS heap, between frames
    Capture,    // a screenshot or a pixel read
    Count
};

inline const char* framePhaseName(uint32_t phase) {
    static constexpr const char* kNames[] = {"outside a frame", "events",    "control", "misc",   "input", "tick",
                                             "script",          "scene",     "style",   "layout", "record",
                                             "composite",       "present",   "pacing",  "gc",     "capture"};
    static_assert(sizeof(kNames) / sizeof(kNames[0]) == static_cast<size_t>(FramePhase::Count));
    return phase < static_cast<uint32_t>(FramePhase::Count) ? kNames[phase] : "unknown";
}

inline std::atomic<uint32_t> g_framePhase{0};

/// The part from here to the end of the scope, or to the next set(); then
/// what it was before.
class FramePhaseScope {
public:
    explicit FramePhaseScope(FramePhase phase) : before_(g_framePhase.load(std::memory_order_relaxed)) { set(phase); }
    ~FramePhaseScope() { g_framePhase.store(before_, std::memory_order_relaxed); }
    FramePhaseScope(const FramePhaseScope&) = delete;
    FramePhaseScope& operator=(const FramePhaseScope&) = delete;

    void set(FramePhase phase) { g_framePhase.store(static_cast<uint32_t>(phase), std::memory_order_relaxed); }

private:
    uint32_t before_;
};

} // namespace bro::util
