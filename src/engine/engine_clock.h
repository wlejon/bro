#pragma once
// The engine's clock: the scaled time everything the page animates runs on
// (CSS transitions and animations, Web Animations, rAF timestamps, animated
// images; bro.time.now), its pause and scale (bro.time), and the wall time
// it is stepped from.
//
// Each frame steps it by the wall time since the last frame's instant (the
// vblank the frame will be shown at, or the server tick's start), times the
// scale, 0 while paused. Headless runs have a virtual wall clock instead, moved
// by advanceTime (and by the windowed pipeline's frames when a headless run
// drives them), so a test is the same on any machine.

#include "util/time.h"

#include <algorithm>
#include <cmath>

namespace bro::engine {

class EngineClock {
public:
    // The scaled time, ms.
    double now() const { return now_; }
    void startAt(double ms) { now_ = ms; }

    // bro.time: a scale in [0, 100] and a pause. Audio follows the pause, not
    // the scale (Engine::setTimePaused).
    double scale() const { return scale_; }
    void setScale(double scale) {
        gather();
        if (std::isfinite(scale)) scale_ = std::clamp(scale, 0.0, 100.0);
    }
    bool paused() const { return paused_; }
    void setPaused(bool paused) { gather(); paused_ = paused; }
    // The viewer's speed (time.speed): over the app's scale, unless the app
    // keeps its own pace (bro.time.followsViewer = false).
    double viewerScale() const { return viewer_; }
    void setViewerScale(double s) {
        gather();
        if (std::isfinite(s)) viewer_ = std::clamp(s, 0.1, 4.0);
    }
    bool followsViewer() const { return followsViewer_; }
    void setFollowsViewer(bool f) { gather(); followsViewer_ = f; }
    // The viewer's pause (attention.pauseInBackground while the window is
    // unfocused): like the viewer's speed, only for an app that follows it.
    void setViewerPaused(bool p) { gather(); viewerPaused_ = p; }
    // Stopped, by the app's pause or the viewer's.
    bool halted() const { return paused_ || (viewerPaused_ && followsViewer_); }
    double effectiveScale() const { return halted() ? 0.0 : scale_ * (followsViewer_ ? viewer_ : 1.0); }

    // Advance by `wallMs` of wall time; returns the scaled step.
    double step(double wallMs) {
        const double scaled = wallMs * effectiveScale();
        now_ += scaled;
        ahead_ = 0.0;
        aheadFrom_ = live_ ? util::currentTimeMs() : 0.0;
        return scaled;
    }

    // How far time has gone on since the last step, scaled: what a script
    // measures its own work by (performance.now), while now() stands for the
    // whole frame. Only a clock of real time does (every mode but headless,
    // whose time is moved by the test).
    void setLive(bool live) { live_ = live; aheadFrom_ = live ? util::currentTimeMs() : 0.0; }
    bool live() const { return live_; }
    double sinceStep() const {
        return live_ ? ahead_ + std::max(0.0, util::currentTimeMs() - aheadFrom_) * effectiveScale() : 0.0;
    }
    // The wall time from the last frame instant to `atMs` (0 for the first,
    // and for an instant not after the last), which becomes the last.
    double wallSince(double atMs) {
        const double dt = lastWallMs_ > 0.0 && atMs > lastWallMs_ ? atMs - lastWallMs_ : 0.0;
        lastWallMs_ = std::max(lastWallMs_, atMs);
        return dt;
    }
    // The next frame instant starts the count again (a run starting after
    // the clock moved under advanceTime).
    void restartWall() { lastWallMs_ = 0.0; }
    // The last frame instant (0 before the first): a frame starting before
    // it steps the clock by nothing.
    double lastWall() const { return lastWallMs_; }

    // Headless: the virtual wall clock.
    double virtualNow() const { return virtual_; }
    void setVirtual(double ms) { virtual_ = ms; }
    void advanceVirtual(double ms) { virtual_ += ms; }

private:
    // What has gone by at the scale until now, before the scale changes.
    void gather() {
        if (!live_) return;
        ahead_ = sinceStep();
        aheadFrom_ = util::currentTimeMs();
    }

    double now_ = 0.0;
    bool live_ = false;
    double ahead_ = 0.0;
    double aheadFrom_ = 0.0;
    double scale_ = 1.0;
    double viewer_ = 1.0;
    bool followsViewer_ = true;
    bool viewerPaused_ = false;
    bool paused_ = false;
    double lastWallMs_ = 0.0;
    double virtual_ = 0.0;
};

} // namespace bro::engine
