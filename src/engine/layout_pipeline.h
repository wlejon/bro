#pragma once

namespace bro::dom { class Element; }

namespace bro::engine {

/// What a layout pass lays out for: the viewport, the engine's insets, the
/// hovered element and the bro.time scaled timestamp (Engine::clock()) that CSS
/// transitions and animations are ticked with, so they obey global pause and
/// timescale.
struct LayoutPassSnapshot {
    int vpWidth = 0;
    int vpHeight = 0;
    int insetTop = 0;
    int insetRight = 0;
    int insetBottom = 0;
    bool animationsActive = false;
    dom::Element* hoveredElement = nullptr;
    double timeMs = 0.0;
};

/// The app document's layout pass, as the frame sees it: whether a pass ran
/// since its results were last taken in, and what it reported about
/// animations. The pass itself is Engine::runLayoutPass (engine_threads.cpp),
/// run on the main thread at the point in the frame that needs it; the frame
/// then claims it (transition events, scroll clamps, document height).
///
///     Idle ──runLayoutPass()──▶ Done ──claimDone()──▶ Idle
///
/// Main thread only.
class LayoutPipeline {
public:
    using Snapshot = LayoutPassSnapshot;

    /// No pass waits to be claimed.
    bool isIdle() const { return !done_; }

    /// A pass ran (runLayoutPass, at its end).
    void publishDone() { done_ = true; }

    /// Take a pass in: true iff one ran since the last claim.
    bool claimDone() {
        const bool done = done_;
        done_ = false;
        return done;
    }

    /// Whether the last pass advanced a CSS animation (drives the "needs
    /// another layout pass" decision).
    void setAnimationsActive(bool active) { animationsActive_ = active; }
    bool animationsActive() const { return animationsActive_; }

    /// Whether any compositor-promotable (transform/opacity-only) animation is
    /// advancing. When true and the document is otherwise clean, the frame
    /// re-records only the promoted layers and reuses the cached base.
    void setPromotedActive(bool active) { promotedActive_ = active; }
    bool promotedActive() const { return promotedActive_; }

    /// Whether the last pass advanced an animation the compositor cannot
    /// carry (left/width/color/...): that element's new value is in the base
    /// layer, so the base has to be re-recorded for it to show. The pass
    /// clears the document's dirty flag, so the frame cannot see this any
    /// other way.
    void setBaseAnimated(bool animated) { baseAnimated_ = animated; }
    bool baseAnimated() const { return baseAnimated_; }

private:
    bool done_ = false;
    bool animationsActive_ = false;
    bool promotedActive_ = false;
    bool baseAnimated_ = false;
};

} // namespace bro::engine
