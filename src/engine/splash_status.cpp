// The splash and the corner status panel (splash_status.h).
//
// What is building is bronze_host::buildingWork (scene shader stages and
// pipelines, kernels and their CPU builds, the code cache's native modules),
// the same lines bro.building() gives a page.

#include "engine/splash_status.h"
#include "engine/app_runtime.h"
#include "engine/engine.h"

#include "engine/host_runtime_bridge.h"
#include "dom/document.h"
#include "dom/element.h"
#include "scene/vulkan/frame/scene_vk_target_format.h"
#include "util/boot_trace.h"
#include "util/page_pump.h"
#include "util/time.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

namespace bro::engine {

namespace {

// Past the compile, the splash waits for frames to come steadily and for the
// work the first frames asked for, at most this long; what is left then shows
// in the status panel.
constexpr double kWaitCapMs = 20000.0;
// A frame that begins within this of the last one is steady, and steady
// frames for this long are frames coming steadily: an app's boot may go on
// over its first frames. Not longer: every app waits this long to be seen.
constexpr double kSteadyFrameMs = 150.0;
constexpr double kSteadyForMs = 200.0;
// The splash's fade (splash.html, html[bro-dismiss]) and a margin.
constexpr double kDismissFadeMs = 250.0;
// A stretch of script longer than this is said on the splash, with its time.
constexpr double kBusyShownMs = 400.0;

// The code cache's native modules are for the next launch: nothing of this one
// waits on them, so neither the splash nor the status panel says so, and the
// splash does not wait for them.
bool forNextLaunch(const std::string& line) { return line.rfind("building native code", 0) == 0; }

std::vector<std::string> buildingLines() {
    std::vector<std::string> lines;
    hostRuntimeBridge().buildingWork(lines);
    std::erase_if(lines, forNextLaunch);
    return lines;
}

std::string join(const std::vector<std::string>& lines, const char* sep) {
    std::string out;
    for (const std::string& s : lines) {
        if (!out.empty()) out += sep;
        out += s;
    }
    return out;
}

SystemDocument* findGroup(std::vector<SystemDocument>& docs, const char* group) {
    for (auto& d : docs)
        if (d.group == group) return &d;
    return nullptr;
}

// Writes `text` into the panel's element `id`, when it changed.
void writeText(SystemDocument* doc, const char* id, std::string& last, const std::string& text) {
    if (!doc || !doc->document || last == text) return;
    dom::Element* el = doc->document->getElementById(id);
    if (!el) return;
    el->setTextContent(text);
    doc->document->markDirty();
    last = text;
}

std::string seconds(double ms) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.1f s", ms / 1000.0);
    return buf;
}

}  // namespace

SplashStatus::SplashStatus(Engine& engine) : engine_(engine) {}

void SplashStatus::configure(bool splashEnabled, bool statusEnabled) {
    splashEnabled_ = splashEnabled;
    statusEnabled_ = statusEnabled;
}

void SplashStatus::showSplash(double nowMs) {
    util::bootMark("splash shown");
    splashVisible_ = true;
    dismissTriggered_ = false;
    readyMs_ = -1.0;
    startMs_ = nowMs;
    steadySinceMs_ = -1.0;
    lastFrameMs_ = -1.0;
    phaseText_.clear();
    busyText_.clear();
    workText_.clear();
    elapsedText_.clear();
    appText_.clear();
    progressText_.clear();
    // A splash shown again (a reload) starts without the last one's fade.
    if (SystemDocument* splash = findGroup(engine_.systemPanels().docs(), "splash");
        splash && splash->document && splash->document->documentElement()) {
        splash->document->documentElement()->removeAttribute("bro-dismiss");
        splash->document->markDirty();
    }
    util::setEagerPagePump(true);
    // Under the splash nothing of the scene is seen: no frame waits for a
    // pipeline (the splash waits for them instead).
    scene::vk::pipeline_async::setCovered(true);
}

void SplashStatus::setLoadProgress(double progress) {
    loadProgress_ = progress;
    loadToldMs_ = util::currentTimeMs();
}

void SplashStatus::showForLoading() {
    if (!splashEnabled_ || splashVisible_ || engine_.displayMode() != DisplayMode::Windowed) return;
    if (!findGroup(engine_.systemPanels().docs(), "splash")) return;
    showSplash(util::currentTimeMs());
    engine_.systemPanels().markDirty();
}

void SplashStatus::dismissSplash() {
    if (!splashVisible_) return;
    util::bootMark("splash gone");
    splashVisible_ = false;
    util::setEagerPagePump(false);
    scene::vk::pipeline_async::setCovered(false);
    engine_.systemPanels().markDirty();
}

void SplashStatus::noteScript(Script what, const std::string& filename) {
    script_ = what;
    anyScript_ = true;
    scriptName_ = std::filesystem::path(filename).filename().string();
    scriptSinceMs_ = util::currentTimeMs();
}

void SplashStatus::noteFrame(double nowMs) {
    if (lastFrameMs_ < 0.0 || nowMs - lastFrameMs_ > kSteadyFrameMs) steadySinceMs_ = nowMs;
    lastFrameMs_ = nowMs;
}

bool SplashStatus::framesFlowing() const {
    return steadySinceMs_ >= 0.0 && lastFrameMs_ - steadySinceMs_ >= kSteadyForMs;
}

bool SplashStatus::backgroundWorkPending() { return !buildingLines().empty(); }

void SplashStatus::tick(double nowMs) {
    tickWorkStatus(nowMs);
    tickSplash(nowMs);
}

void SplashStatus::tickText(double nowMs) {
    if (splashVisible_) writeSplash(nowMs);
}

// What the splash says: what the boot is doing (its phase), how far when that
// is known (the compile's estimate, as --bro-progress on <html>), how long a
// stretch of script has run when that is long, what is building, and the time
// since the launch, which moves while anything at all does.
void SplashStatus::writeSplash(double nowMs) {
    SystemDocument* doc = findGroup(engine_.systemPanels().docs(), "splash");
    if (!doc || !doc->document) return;
    const std::vector<std::string> lines = buildingLines();
    const bool running = engine_.runLoopRunning();
    // A frame long under way: the run loop is in its script or its own work.
    const bool longFrame = running && lastFrameMs_ >= 0.0 && nowMs - lastFrameMs_ >= kBusyShownMs;

    std::string phase;
    if (appCompiling_) {
        phase = scriptName_.empty() ? "compiling scripts" : "compiling " + scriptName_;
    } else if (anyScript_ && script_ == Script::Running) {
        phase = "running " + scriptName_;
    } else if (longFrame && busyInScript_) {
        phase = "running scripts";
    } else if (running && !lines.empty()) {
        phase = "building graphics";
    } else if (running) {
        phase = dismissTriggered_ ? "ready" : "setting up";
    } else {
        phase = "starting";
    }

    // A stretch of script, the page's top level or a frame's, said with its
    // length once it is long: the window is answering, and this is why it
    // shows no more yet.
    std::string busy;
    const double since = running ? lastFrameMs_ : (script_ == Script::Running ? scriptSinceMs_ : -1.0);
    if (!appCompiling_ && since >= 0.0 && nowMs - since >= kBusyShownMs)
        busy = (running && !busyInScript_ ? "frame busy " : "script running ") + seconds(nowMs - since);

    std::string progress;
    if (appCompiling_ && compileProgress_ >= 0.0) {
        char text[16];
        std::snprintf(text, sizeof(text), "%.3f", compileProgress_);
        progress = text;
        phase += " " + std::to_string(static_cast<int>(std::lround(compileProgress_ * 100.0))) + "%";
    } else if (loadProgress_ >= 0.0) {
        char text[16];
        std::snprintf(text, sizeof(text), "%.3f", loadProgress_);
        progress = text;
        phase = "loading " + std::to_string(static_cast<int>(std::lround(loadProgress_ * 100.0))) + "%";
    }

    writeText(doc, "bro-app", appText_, engine_.appTitle());
    writeText(doc, "bro-phase", phaseText_, phase);
    writeText(doc, "bro-busy", busyText_, busy);
    writeText(doc, "bro-work", workText_, join(lines, "\n"));
    writeText(doc, "bro-elapsed", elapsedText_, seconds(sinceStartMs()));
    // (An app's page may show its own loading alone, not a compile before it.)
    const bool loads = !appCompiling_ && loadProgress_ >= 0.0;
    if (progress != progressText_ || loads != loadsShown_) {
        loadsShown_ = loads;
        if (dom::Element* root = doc->document->documentElement()) {
            if (loads) root->setAttribute("bro-loading", "");
            else root->removeAttribute("bro-loading");
            if (progress.empty()) {
                root->removeAttribute("bro-progress");
                root->style().removeProperty("--bro-progress");
            } else {
                root->setAttribute("bro-progress", "");
                root->style().setProperty("--bro-progress", progress);
            }
            doc->document->markDirty();
        }
        progressText_ = progress;
    }
    // The boot trace has what the splash said: its phase and work, not the
    // clock ticking.
    static std::string s_traced;
    const std::string traced = phase + (lines.empty() ? "" : " | " + join(lines, ", "));
    if (traced != s_traced) {
        s_traced = traced;
        util::bootMark("splash", traced);
    }
}

void SplashStatus::tickSplash(double nowMs) {
    std::vector<SystemDocument>& docs = engine_.systemPanels().docs();
    SystemDocument* splash = findGroup(docs, "splash");
    if (!splashVisible_) {
        // A hidden splash animates nothing. An app's own splash page with a
        // rAF loop ends it itself once its own dismiss fade finishes, but an
        // app with "splash": false never shows it, and a fade cut short by the
        // timeout below never finishes: either way the loop would run every
        // frame forever, and a pending frame callback keeps the window from
        // ever idling.
        if (splash && splash->document)
            engine_.hostBridge().clearHostAnimationFramesForDocument(splash->document.get());
        return;
    }
    bool ready = false;
    if (!appCompiling_ && !dismissTriggered_ && engine_.runLoopRunning()) {
        if (readyMs_ < 0.0) {
            readyMs_ = nowMs;
            util::bootMark("splash may go", "once frames come steadily and nothing is building");
        }
        // (An app that says it is still loading is not there yet; one that says
        // no more for long is not waited for.)
        const bool loading = loadProgress_ >= 0.0 && loadProgress_ < 1.0;
        const double since = std::max(readyMs_, loadToldMs_);
        const bool settled = !loading && framesFlowing() && buildingLines().empty();
        ready = settled || nowMs - since >= kWaitCapMs;
    }
    if (ready) {
        util::bootMark("splash dismiss", framesFlowing() ? "" : "waited its longest");
        dismissTriggered_ = true;
        dismissStartMs_ = nowMs;
        if (splash && splash->document) {
            if (dom::Element* root = splash->document->documentElement()) {
                root->setAttribute("bro-dismiss", "");
                splash->document->markDirty();
            }
            // An app's own splash page may run its own fade, and dismiss
            // itself through __bro.splash.dismiss() when it is done.
            engine_.hostBridge().triggerSplashDismiss(splash->document.get());
        }
    }
    if (dismissTriggered_ && nowMs - dismissStartMs_ >= kDismissFadeMs) dismissSplash();
    if (splashVisible_) writeSplash(nowMs);
}

void SplashStatus::tickWorkStatus(double nowMs) {
    if (splashVisible_ || !statusEnabled_) return;
    std::vector<SystemDocument>& docs = engine_.systemPanels().docs();

    // Work that lasts a moment (a pipeline or two made as a view turns) shows
    // nothing; work still under way as the splash goes shows at once.
    constexpr double kShowAfterMs = 250.0;
    constexpr double kHideAfterMs = 900.0;   // the box's fade (status.html) and a margin
    const bool busy = backgroundWorkPending();
    if (busy) {
        statusIdleSinceMs_ = -1.0;
        if (statusBusySinceMs_ < 0.0) statusBusySinceMs_ = readyMs_ >= 0.0 ? nowMs - kShowAfterMs : nowMs;
        readyMs_ = -1.0;
        if (!statusVisible_ && nowMs - statusBusySinceMs_ >= kShowAfterMs) {
            statusVisible_ = true;
            engine_.systemPanels().markDirty();
            return;  // built at the top of the next frame (SystemPanels::loadVisible)
        }
    } else {
        statusBusySinceMs_ = -1.0;
        readyMs_ = -1.0;
    }
    if (!statusVisible_) return;

    SystemDocument* status = findGroup(docs, "status");
    dom::Element* root = status && status->document ? status->document->documentElement() : nullptr;
    if (!root) return;
    if (busy) {
        const std::string text = join(buildingLines(), "   ");
        if (text != statusWorkText_) util::bootMark("status", text);
        writeText(status, "bro-work", statusWorkText_, text);
        if (!statusBusy_) {
            root->setAttribute("bro-busy", "");
            status->document->markDirty();
            statusBusy_ = true;
        }
        return;
    }
    if (statusBusy_) {
        root->removeAttribute("bro-busy");
        status->document->markDirty();
        statusBusy_ = false;
        statusIdleSinceMs_ = nowMs;
    }
    if (statusIdleSinceMs_ < 0.0) statusIdleSinceMs_ = nowMs;
    if (nowMs - statusIdleSinceMs_ >= kHideAfterMs) {
        statusVisible_ = false;
        statusIdleSinceMs_ = -1.0;
        engine_.systemPanels().markDirty();
    }
}

}  // namespace bro::engine
