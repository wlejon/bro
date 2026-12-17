#include "engine/power_saver.h"

#include "engine/settings.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <utility>
#include <vector>

namespace bro::engine {

void definePowerDefaults(Settings& settings)
{
    settings.defineEngineDefaults({
        {"power.saver", "low"},          // off, low (below power.lowPercent on battery), battery, always
        {"power.lowPercent", "20"},
        {"power.saverFps", "30"},        // 0: no cap
        {"power.saverEffects", "true"},  // trim the costliest 3D effects while saving
    });
}

bool powerSaverActive(const Settings& s, const platform::PowerInfo& p)
{
    const std::string mode = s.getString("power.saver");
    if (mode == "always") return true;
    if (mode == "off" || p.state != platform::PowerInfo::State::OnBattery) return false;
    if (mode == "battery") return true;
    // "low": on battery below the threshold (an unknown charge is not low).
    const double low = std::clamp(std::atof(s.getString("power.lowPercent").c_str()), 1.0, 100.0);
    return p.percent >= 0 && p.percent <= low;
}

double powerSaverFps(const Settings& s)
{
    const double v = std::atof(s.getString("power.saverFps").c_str());
    return std::isfinite(v) && v > 0.0 ? std::clamp(v, 10.0, 240.0) : 0.0;
}

scene::QualityOverride applyPowerSaver(const Settings& s, scene::QualityOverride q)
{
    if (s.getString("power.saverEffects") != "true") return q;
    q.ssao = 0;
    q.reflections = 0;
    q.bounce = 0;
    q.lensEffects = 0;
    q.resolution = std::min(q.resolution, 0.75f);
    return q;
}

const char* powerStateName(platform::PowerInfo::State st)
{
    switch (st) {
    case platform::PowerInfo::State::NoBattery: return "mains";
    case platform::PowerInfo::State::OnBattery: return "battery";
    case platform::PowerInfo::State::Charging: return "charging";
    case platform::PowerInfo::State::Charged: return "charged";
    default: return "unknown";
    }
}

} // namespace bro::engine
