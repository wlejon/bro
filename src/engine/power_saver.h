#pragma once

// The viewer's battery saver (docs/settings.md "Power"): when it is on (on
// battery, below a charge, or always, as power.saver says) every app runs at
// a lower frame rate and, unless the viewer keeps them, without the costliest
// 3D effects. No app policy turns it off: the battery is the viewer's.

#include "platform/system_info.h"
#include "scene/quality_override.h"

#include <string>

namespace bro::engine {

class Settings;

void definePowerDefaults(Settings& settings);

/// Whether the saver is on for this battery state.
bool powerSaverActive(const Settings& settings, const platform::PowerInfo& power);

/// The frame rate the saver holds every app to (0: none).
double powerSaverFps(const Settings& settings);

/// The saver's quality over `q` (the video settings'), when it trims effects.
scene::QualityOverride applyPowerSaver(const Settings& settings, scene::QualityOverride q);

const char* powerStateName(platform::PowerInfo::State s);   // "battery", "charging", ...

} // namespace bro::engine
