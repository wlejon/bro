// `bro.time` (docs/time-api.js) — directly bound over bronze::embed::bindNamespace:
// the engine's one scaled clock, its scale and its pause flag.

#include "bronze_host/host_bro_namespaces.h"
#include "bronze_host/host_runtime.h"
#include "engine/engine.h"

#include "embed/embed_bind.h"

namespace bro::bronze_host {

namespace {

double timeScaleGet() {
    auto* eng = hostEngine();
    return eng ? eng->timeScale() : 1.0;
}

void timeScaleSet(double v) {
    // Engine::setTimeScale clamps to [0, 100] and ignores non-finite values (e.g. NaN).
    if (auto* eng = hostEngine()) eng->setTimeScale(v);
}

bool timePausedGet() {
    auto* eng = hostEngine();
    return eng && eng->timePaused();
}

void timePausedSet(bool v) {
    if (auto* eng = hostEngine()) eng->setTimePaused(v);
}

double timeNowGet() {
    auto* eng = hostEngine();
    return eng ? eng->timeNowMs() : hostClockMs();
}

}  // namespace

void installTimeApi(Value broRoot) {
    ev::Persistent root(broRoot);
    Value timeObj = ev::getProperty(root.get(), "time");
    if (!ev::isObject(timeObj)) return;
    ev::bindNamespace(timeObj, "bro.time")
        .prop<&timeScaleGet, &timeScaleSet>("scale")
        .prop<&timePausedGet, &timePausedSet>("paused")
        .prop<&timeNowGet>("now");
}

}  // namespace bro::bronze_host
