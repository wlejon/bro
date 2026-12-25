#pragma once

// The viewer's language and region (docs/settings.md "Language and region"):
// the locale every page formats in by default (Intl, toLocaleString,
// navigator.language), over the OS's own unless chosen, and what the viewer
// overrides of it: the clock, the date's order, the week's first day, units
// and temperature. Apps read it as bro.locale.

#include "util/locale_data.h"

#include <memory>
#include <string>
#include <vector>

namespace bro::engine {

class Settings;

struct ViewerLocale {
    std::string tag = "en-US";            // canonical
    std::vector<std::string> languages;   // navigator.languages: the tag, then the OS's others
    util::LocaleOverrides overrides;
    util::LocaleData data;                // the tag's data with the overrides applied
    bool imperial = false, fahrenheit = false;
};

/// Put the keys' defaults in the settings' engine layer.
void defineLocaleDefaults(Settings& settings);

/// The locale as the settings and the OS have it.
ViewerLocale readViewerLocale(const Settings& settings);

/// A language over the chosen one, for as long as this process says so (a
/// DevTools client's); "" for none. Engine::applyLocale takes it up.
void overrideLanguage(const std::string& tag);

/// The process's current one (Intl reads it on any thread), and setting it.
std::shared_ptr<const ViewerLocale> viewerLocale();
void setViewerLocale(ViewerLocale locale);

} // namespace bro::engine
