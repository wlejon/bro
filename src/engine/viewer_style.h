#pragma once

// What the viewer asks of every page (docs/settings.md "Text and reading"
// and "Appearance"): text size, a minimum, a font, line, letter, word and
// paragraph spacing (the text.* keys), and contrast, forced colours and less
// transparency (appearance.*). Every document gets them as dom::ViewerPrefs:
// the media features pages can read, and the adjustments htmlayout makes to
// every computed style (css/user_style.h).

#include "dom/document.h"

namespace bro::engine {

class Settings;

/// Put the keys' defaults in the settings' engine layer.
void defineViewerStyleDefaults(Settings& settings);

/// The prefs as the settings have them; `reducedMotion` comes from the video
/// settings (graphics.comfort.reduceMotion and what the app allows).
dom::ViewerPrefs readViewerPrefs(const Settings& settings, bool reducedMotion);

/// The viewer's speed for the app's clock (time.speed, 0.1 - 4), over the
/// app's own scale unless it keeps its pace (EngineClock::followsViewer).
double viewerSpeed(const Settings& settings);

/// The app in the background (attention.*): its sound's volume (0 - 1),
/// whether its clock stops, and whether it may flash the taskbar.
float backgroundVolume(const Settings& settings);
bool pauseInBackground(const Settings& settings);
bool attentionFlashAllowed(const Settings& settings);

/// Quiet (attention.quiet, until attention.quietUntil if set, ms since the
/// epoch): no notifications, flashing or beeps from any app.
bool attentionQuiet(const Settings& settings);
/// Whether an app's notification shows (attention.notifications not off,
/// and not quiet), and whether it plays its sound (not `silent`).
bool notificationsAllowed(const Settings& settings);
bool notificationsSilent(const Settings& settings);
/// Whether bro.window.beep sounds (not quiet, notifications not silent or off).
bool beepAllowed(const Settings& settings);

} // namespace bro::engine
