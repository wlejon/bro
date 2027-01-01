#pragma once
// The splash (system/splash.html) and the corner status panel
// (system/status.html): when the splash shows and goes, what it says, and the
// line of background work both show (the page's script compile, and what
// bronze_host::buildingWork lists: shaders, pipelines, kernels, native code),
// which after the splash appears in the corner while the work lasts and fades
// when it is done (docs/system-panels.md, docs/compile-progress.md).
//
// The splash is drawn from the page thread's pump as well as from frames
// (Engine::presentBusySplash), so it keeps moving while the page compiles,
// waits on natives, or runs a long stretch of script: what it shows is
// written here, and nothing of it runs script.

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
    // It is fading out: the page is seen through it.
    bool splashLeaving() const { return splashVisible_ && dismissTriggered_; }
    bool statusVisible() const { return statusVisible_; }
    // Show the splash from `nowMs` (boot, a reload).
    void showSplash(double nowMs);
    // Take it down now (its fade has run, or the splash page's own dismiss).
    void dismissSplash();
    // The splash's clock starts again at `nowMs` (the loop's first frame).
    void restartSplashClock(double nowMs) { if (splashVisible_) startMs_ = nowMs; }
    double splashStartMs() const { return startMs_; }

    // The page's scripts are compiling (the splash stays up), and how far.
    bool appCompiling() const { return appCompiling_; }
    void setAppCompiling(bool compiling) { appCompiling_ = compiling; }
    void setCompileProgress(double progress) { compileProgress_ = progress; }  // -1: none
    // How far the app says its own loading is (bro.loading()), 0 to 1.
    // -1: it does not say. While it is under 1 the splash stays, for as long
    // as it goes on being told.
    void setLoadProgress(double progress);
    // The splash again over a running page (bro.loading(0, { show: true })): the
    // app begins a long loading. Nothing where the app has no splash.
    void showForLoading();
    // A page script is compiled, run, or done running (eval_jit.cpp): what
    // the splash's phase line says while no compile is under way.
    enum class Script { Compiling, Running, Ran };
    void noteScript(Script what, const std::string& filename);
    // A frame of the run loop began: the splash goes only once frames come
    // steadily (an app's first frames may each run seconds of script).
    void noteFrame(double nowMs);
    // What the page thread was in when a busy stretch let the splash draw:
    // script (an interrupted script, or its own GPU wait) or the engine's own
    // work (a frame's pipelines, a wait).
    void noteBusyInScript(bool inScript) { busyInScript_ = inScript; }

    // Something is building off the frame thread (bronze_host::buildingWork).
    static bool backgroundWorkPending();

    // Once a frame, before the system panels lay out: what the splash says,
    // the status panel's coming and going, and the splash's dismissal.
    void tick(double nowMs);
    // From inside a busy stretch (Engine::presentBusySplash): what the splash
    // says only, decided nothing and running no script.
    void tickText(double nowMs);

private:
    void tickWorkStatus(double nowMs);
    void tickSplash(double nowMs);
    void writeSplash(double nowMs);
    bool framesFlowing() const;

    Engine& engine_;
    bool splashEnabled_ = true;
    bool statusEnabled_ = false;
    bool splashVisible_ = false;
    bool dismissTriggered_ = false;
    double startMs_ = 0.0;
    double dismissStartMs_ = 0.0;
    double readyMs_ = -1.0;          // when only the frames or the work held the splash
    bool appCompiling_ = false;
    double compileProgress_ = -1.0;  // 0..1 while a page script compiles
    double loadProgress_ = -1.0;     // 0..1 once the app says
    double loadToldMs_ = 0.0;        // when it last said so
    bool loadsShown_ = false;        // bro-loading is on the splash's page
    Script script_ = Script::Ran;
    bool anyScript_ = false;
    std::string scriptName_;         // the file's name, no directory
    double scriptSinceMs_ = 0.0;
    double lastFrameMs_ = -1.0;      // the run loop's last frame start
    double steadySinceMs_ = -1.0;    // since when each frame began soon after the last
    bool busyInScript_ = false;
    bool statusVisible_ = false;
    bool statusBusy_ = false;
    double statusBusySinceMs_ = -1.0;
    double statusIdleSinceMs_ = -1.0;
    std::string statusWorkText_;
    // What the splash's elements show now: written only when it changes.
    std::string phaseText_, busyText_, workText_, elapsedText_, appText_, progressText_;
};

} // namespace bro::engine
