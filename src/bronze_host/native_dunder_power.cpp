// __bro.power: the battery and the viewer's battery saver for the Power panel
// (system/settings/power.html, engine/power_saver.h), and headless's
// __host.setPower to give a test a battery.
#include "bronze_host/host_builder.h"
#include "bronze_host/host_runtime.h"
#include "embed/embed_bind.h"
#include "engine/engine.h"
#include "engine/power_saver.h"
#include "engine/settings.h"
#include "scene/quality_override.h"

#include <span>
#include <string>

namespace bro::bronze_host {

namespace {

// __bro.power.state() -> {state, percent, secondsLeft, saver, saverFps}
Value stateFn(Value, std::span<const Value>) {
    ev::ObjectBuilder out;
    if (auto* eng = hostEngine()) {
        eng->updatePowerSaver(false);
        const platform::PowerInfo& p = eng->powerInfo();
        out.set("state", engine::powerStateName(p.state));
        out.set("percent", static_cast<double>(p.percent));
        out.set("secondsLeft", static_cast<double>(p.secondsLeft));
        out.set("saver", eng->powerSaver());
        out.set("saverFps", eng->powerSaver() && eng->settings() ? engine::powerSaverFps(*eng->settings()) : 0.0);
        // What the scene renders with now (the video settings', and the saver's over them).
        const scene::QualityOverride& q = scene::qualityOverride();
        ev::ObjectBuilder qo;
        qo.set("ssao", static_cast<double>(q.ssao));
        qo.set("reflections", static_cast<double>(q.reflections));
        qo.set("resolution", static_cast<double>(q.resolution));
        out.set("quality", qo.build());
    }
    return out.build();
}

} // namespace

void installDunderPower(ev::Value powerRoot) {
    ev::bindNamespace(powerRoot, "__bro.power").rawFn("state", 0, &stateFn);
}

// __host.setPower({state: 'battery'|'charging'|'charged'|'mains', percent}) or
// setPower(null) for the machine's battery again.
Value hostSetPowerFn(Value, std::span<const Value> a) {
    auto* eng = hostEngine();
    if (!eng) return ev::undefined();
    if (a.empty() || !ev::isObject(a[0])) { eng->setPowerOverride(nullptr); return ev::undefined(); }
    platform::PowerInfo p;
    Value st = ev::getProperty(a[0], "state");
    const std::string s = ev::isString(st) ? ev::toUtf8(st) : "battery";
    p.state = s == "charging" ? platform::PowerInfo::State::Charging
            : s == "charged" ? platform::PowerInfo::State::Charged
            : s == "mains" ? platform::PowerInfo::State::NoBattery
            : platform::PowerInfo::State::OnBattery;
    Value pc = ev::getProperty(a[0], "percent");
    p.percent = ev::isNumber(pc) ? static_cast<int>(ev::toDouble(pc)) : -1;
    eng->setPowerOverride(&p);
    return ev::undefined();
}

} // namespace bro::bronze_host
