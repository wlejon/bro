// The splash and the corner status panel (splash_status.h).
//
// The pipeline count is the scene's pipeline_async::inFlight() (graphics
// pipelines built off the frame thread), the same that scene.pendingWork()
// reports.

#include "engine/splash_status.h"
#include "engine/engine.h"

#include "bronze_host/bronze_host.h"
#include "dom/document.h"
#include "dom/element.h"

#include <cmath>
#include <string>

// (Declared in scene_vk_target_format.h, which needs the scene's Vulkan
// function table; this is the one function the engine reads from it.)
namespace bro::scene::vk::pipeline_async {
int inFlight();
}

namespace bro::engine {

namespace {

int pipelinesBuilding() {
    return scene::vk::pipeline_async::inFlight();
}

std::string workText(bool compiling, double compileProgress) {
    const int building = pipelinesBuilding();
    std::string out;
    auto add = [&](const std::string& s) {
        if (!out.empty()) out += "   ";
        out += s;
    };
    if (compiling && compileProgress >= 0.0)
        add("compiling scripts " + std::to_string(static_cast<int>(std::lround(compileProgress * 100.0))) + "%");
    if (building > 0) add("building pipelines " + std::to_string(building));
    return out;
}

SystemDocument* findGroup(std::vector<SystemDocument>& docs, const char* group) {
    for (auto& d : docs)
        if (d.group == group) return &d;
    return nullptr;
}

// Writes `text` into the panel's #bro-work, when it changed.
void writeWork(SystemDocument* doc, std::string& last, const std::string& text) {
    if (!doc || !doc->document || last == text) return;
    dom::Element* el = doc->document->getElementById("bro-work");
    if (!el) return;
    el->setTextContent(text);
    doc->document->markDirty();
    last = text;
}

}  // namespace

SplashStatus::SplashStatus(Engine& engine) : engine_(engine) {}

void SplashStatus::configure(bool splashEnabled, bool statusEnabled) {
    splashEnabled_ = splashEnabled;
    statusEnabled_ = statusEnabled;
}

void SplashStatus::showSplash(double nowMs) {
    splashVisible_ = true;
    dismissTriggered_ = false;
    readyMs_ = -1.0;
    startMs_ = nowMs;
}

void SplashStatus::dismissSplash() {
    if (!splashVisible_) return;
    splashVisible_ = false;
    engine_.systemPanels().markDirty();
}

bool SplashStatus::backgroundWorkPending() {
    return pipelinesBuilding() > 0;
}

void SplashStatus::tick(double nowMs) {
    tickWorkStatus(nowMs);
    tickSplash(nowMs);
}

void SplashStatus::tickSplash(double nowMs) {
    std::vector<SystemDocument>& docs = engine_.systemPanels().docs();
    SystemDocument* splash = findGroup(docs, "splash");
    if (!splashVisible_) {
        // A hidden splash animates nothing. Its rAF loop ends itself once its
        // own dismiss fade finishes, but an app with "splash": false never
        // shows it, and a fade cut short by the timeout below never finishes:
        // either way the loop would run every frame forever, and a pending
        // frame callback keeps the window from ever idling.
        if (splash && splash->document)
            bronze_host::clearHostAnimationFramesForDocument(splash->document.get());
        return;
    }
    constexpr double kMinDisplayMs = 1800.0;
    // Past its minimum and the page's compile, the splash waits for the
    // scene's pipelines asked for so far (what the first frames asked for),
    // at most this long; what is left then shows in the status panel.
    constexpr double kShaderWaitCapMs = 4000.0;
    const double elapsed = nowMs - startMs_;
    bool ready = false;
    if (!appCompiling_ && elapsed >= kMinDisplayMs && !dismissTriggered_) {
        if (readyMs_ < 0.0) readyMs_ = nowMs;
        ready = !backgroundWorkPending() || nowMs - readyMs_ >= kShaderWaitCapMs;
    }
    if (ready) {
        dismissTriggered_ = true;
        dismissStartMs_ = nowMs;
        if (splash && splash->document) bronze_host::triggerSplashDismiss(splash->document.get());
    }
    if (!appCompiling_ && dismissTriggered_) {
        constexpr double kDismissFadeTimeoutMs = 1500.0;
        if (nowMs - dismissStartMs_ >= kDismissFadeTimeoutMs) {
            splashVisible_ = false;
            engine_.systemPanels().markDirty();
        }
    }
}

void SplashStatus::tickWorkStatus(double nowMs) {
    std::vector<SystemDocument>& docs = engine_.systemPanels().docs();
    if (splashVisible_) {
        writeWork(findGroup(docs, "splash"), splashWorkText_, workText(appCompiling_, compileProgress_));
        return;
    }
    if (!statusEnabled_) return;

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
        writeWork(status, statusWorkText_, workText(false, -1.0));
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
