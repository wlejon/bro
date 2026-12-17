// `bro.time` (docs/time-api.js) — directly bound over bronze::embed::bindNamespace:
// the engine's one scaled clock, its scale and its pause flag.

#include "bronze_host/host_bro_namespaces.h"
#include "bronze_host/host_runtime.h"
#include "engine/engine.h"

#include "embed/embed_bind.h"

namespace bro::bronze_host {

namespace {

double timeScaleGet() noexcept {
    auto* eng = hostEngine();
    return eng ? eng->clock().scale() : 1.0;
}

void timeScaleSet(double v) noexcept {
    // EngineClock::setScale clamps to [0, 100] and ignores non-finite values (e.g. NaN).
    if (auto* eng = hostEngine()) eng->clock().setScale(v);
}

bool timePausedGet() noexcept {
    auto* eng = hostEngine();
    return eng && eng->clock().paused();
}

void timePausedSet(bool v) noexcept {
    if (auto* eng = hostEngine()) eng->setTimePaused(v);
}

double timeViewerScaleGet() noexcept {
    auto* eng = hostEngine();
    return eng ? eng->clock().viewerScale() : 1.0;
}
bool timeFollowsViewerGet() noexcept {
    auto* eng = hostEngine();
    return !eng || eng->clock().followsViewer();
}
void timeFollowsViewerSet(bool v) noexcept {
    if (auto* eng = hostEngine()) eng->clock().setFollowsViewer(v);
}
double timeNowGet() noexcept {
    auto* eng = hostEngine();
    return eng ? eng->clock().now() : hostClockMs();
}

}  // namespace

void installTimeApi(Value broRoot) {
    ev::Persistent root(broRoot);
    Value timeObj = ev::getProperty(root.get(), "time");
    if (!ev::isObject(timeObj)) return;
    ev::bindNamespace(timeObj, "bro.time")
        .prop<&timeScaleGet, &timeScaleSet>("scale")
        .prop<&timePausedGet, &timePausedSet>("paused")
        .prop<&timeViewerScaleGet>("viewerScale")
        .prop<&timeFollowsViewerGet, &timeFollowsViewerSet>("followsViewer")
        .prop<&timeNowGet>("now");
}

}  // namespace bro::bronze_host
