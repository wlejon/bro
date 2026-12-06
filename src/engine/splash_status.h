#pragma once
// The splash (system/splash.html) and the corner status panel
// (system/status.html): when the splash shows and goes, and the line of
// background work both show (the page's script compile, and what
// bronze_host::buildingWork lists: shaders, pipelines, kernels, native code), which after the splash appears in the corner while the work lasts
// and fades when it is done (docs/system-panels.md, docs/compile-progress.md).

#include <string>

namespace bro::engine {

class Engine;

class SplashStatus {
public:
    explicit SplashStatus(Engine& engine);

    // The app shows the splash (its manifest / --splash), and the status
    // panel is shown at all (every window; headless only with the splash).
    void configure(bool splashEnabled, bool statusEnabled);
    bool splashEnabled() const { return splashEnabled_; }

    bool splashVisible() const { return splashVisible_; }
    bool statusVisible() const { return statusVisible_; }
    // Show the splash from `nowMs` (boot, a reload).
    void showSplash(double nowMs);
    // Take it down now (the splash page's own dismiss, once its fade ends).
    void dismissSplash();
    // The splash's clock starts again at `nowMs` (the loop's first frame).
    void restartSplashClock(double nowMs) { if (splashVisible_) startMs_ = nowMs; }
    double splashStartMs() const { return startMs_; }

    // The page's scripts are compiling (the splash stays up), and how far.
    bool appCompiling() const { return appCompiling_; }
    void setAppCompiling(bool compiling) { appCompiling_ = compiling; }
    void setCompileProgress(double progress) { compileProgress_ = progress; }  // -1: none

    // Something is building off the frame thread (bronze_host::buildingWork).
    static bool backgroundWorkPending();

    // Once a frame, before the system panels lay out: the work line, the
    // status panel's coming and going, and the splash's dismissal.
    void tick(double nowMs);

private:
    void tickWorkStatus(double nowMs);
    void tickSplash(double nowMs);

    Engine& engine_;
    bool splashEnabled_ = true;
    bool statusEnabled_ = false;
    bool splashVisible_ = false;
    bool dismissTriggered_ = false;
    double startMs_ = 0.0;
    double dismissStartMs_ = 0.0;
    double readyMs_ = -1.0;          // when only the pipelines held the splash
    bool appCompiling_ = false;
    double compileProgress_ = -1.0;  // 0..1 while a page script compiles
    bool statusVisible_ = false;
    bool statusBusy_ = false;
    double statusBusySinceMs_ = -1.0;
    double statusIdleSinceMs_ = -1.0;
    std::string splashWorkText_, statusWorkText_;
};

} // namespace bro::engine
