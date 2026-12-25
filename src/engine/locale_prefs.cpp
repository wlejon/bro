#include "engine/locale_prefs.h"

#include "engine/settings.h"
#include "layout/typed_date.h"
#include "platform/preferred_locales.h"

#include <atomic>
#include <mutex>
#include <utility>

namespace bro::engine {

namespace {

const std::pair<const char*, const char*> kKeys[] = {
    {"locale.language", ""},        // "": the OS's
    {"locale.hourCycle", "auto"},   // auto, 12, 24
    {"locale.dateOrder", "auto"},   // auto, mdy, dmy, ymd
    {"locale.firstDay", "auto"},    // auto, monday, saturday, sunday
    {"locale.units", "auto"},       // auto, metric, imperial
    {"locale.temperature", "auto"}, // auto, celsius, fahrenheit
};

std::mutex g_mu;
std::string g_overridden;  // overrideLanguage's; the main thread's
std::shared_ptr<const ViewerLocale> g_locale = std::make_shared<const ViewerLocale>(ViewerLocale{
    "en-US", {"en-US", "en"}, {}, util::lookupLocale("en-US"), true, true});

// The OS's languages, read once (they rarely change while an app runs).
const std::vector<std::string>& osLocales() {
    static const std::vector<std::string> list = [] {
        std::vector<std::string> l;
        for (const std::string& t : platform::preferredLocales()) l.push_back(util::canonicalLocaleTag(t));
        return l;
    }();
    return list;
}

} // namespace

void defineLocaleDefaults(Settings& settings) {
    std::vector<std::pair<std::string, std::string>> defs;
    for (const auto& [k, v] : kKeys) defs.emplace_back(k, v);
    settings.defineEngineDefaults(defs);
}

ViewerLocale readViewerLocale(const Settings& s) {
    ViewerLocale v;
    const std::string chosen = g_overridden.empty() ? s.getString("locale.language") : g_overridden;
    const std::vector<std::string>& os = osLocales();
    v.tag = !chosen.empty() ? util::canonicalLocaleTag(chosen) : !os.empty() ? os[0] : "en-US";
    // navigator.languages: the tag, its bare language, then the OS's others.
    auto add = [&](const std::string& t) {
        for (const std::string& x : v.languages) if (x == t) return;
        v.languages.push_back(t);
    };
    add(v.tag);
    if (const size_t dash = v.tag.find('-'); dash != std::string::npos) add(v.tag.substr(0, dash));
    for (const std::string& t : os) add(t);

    const std::string hc = s.getString("locale.hourCycle");
    v.overrides.hourCycle = hc == "12" ? 12 : hc == "24" ? 24 : 0;
    const std::string order = s.getString("locale.dateOrder");
    v.overrides.dateOrder = order == "mdy" ? 'M' : order == "dmy" ? 'D' : order == "ymd" ? 'Y' : 0;
    const std::string fd = s.getString("locale.firstDay");
    v.overrides.firstDay = fd == "monday" ? 1 : fd == "saturday" ? 6 : fd == "sunday" ? 7 : 0;
    v.data = util::applyOverrides(util::lookupLocale(v.tag), v.overrides);

    const std::string units = s.getString("locale.units");
    v.imperial = units == "imperial" || (units != "metric" && v.data.imperial);
    const std::string temp = s.getString("locale.temperature");
    v.fahrenheit = temp == "fahrenheit" || (temp != "celsius" && v.data.fahrenheit);
    return v;
}

void overrideLanguage(const std::string& tag) { g_overridden = tag; }

std::shared_ptr<const ViewerLocale> viewerLocale() {
    std::lock_guard<std::mutex> lock(g_mu);
    return g_locale;
}

void setViewerLocale(ViewerLocale locale) {
    layout::setTypedMonthFirst(locale.data.dateOrder == 'M');
    auto next = std::make_shared<const ViewerLocale>(std::move(locale));
    std::lock_guard<std::mutex> lock(g_mu);
    g_locale = std::move(next);
}

} // namespace bro::engine
