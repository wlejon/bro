#include "util/time_zone.h"

#include "util/string_utils.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>

#ifdef __APPLE__
#include <CoreFoundation/CoreFoundation.h>
#endif

namespace bro::util {

namespace {

bool isUtc(const std::string& lower) {
    return lower == "utc" || lower == "gmt" || lower == "etc/utc" || lower == "etc/gmt" || lower == "etc/uct" || lower == "etc/zulu";
}

// Zones without letters give "+03": GMT+3, as English writes it.
std::string readable(std::string abbreviation, int offset) {
    if (!abbreviation.empty() && abbreviation[0] != '+' && abbreviation[0] != '-') return abbreviation;
    const int minutes = std::abs(offset) / 60;
    char out[16];
    if (minutes % 60) std::snprintf(out, sizeof out, "GMT%c%d:%02d", offset < 0 ? '-' : '+', minutes / 60, minutes % 60);
    else if (minutes) std::snprintf(out, sizeof out, "GMT%c%d", offset < 0 ? '-' : '+', minutes / 60);
    else return "GMT";
    return out;
}

#ifdef __APPLE__

template <class T>
struct Held {
    T ref = nullptr;
    ~Held() { if (ref) CFRelease(ref); }
};

std::string textOf(CFStringRef s) {
    char out[128];
    return s && CFStringGetCString(s, out, sizeof out, kCFStringEncodingUTF8) ? out : std::string();
}

#else

const std::chrono::time_zone* zoneNamed(const std::string& name) {
    try {
        return std::chrono::locate_zone(name);
    } catch (...) {
        return nullptr;
    }
}

#endif

}  // namespace

#ifdef __APPLE__

std::string canonicalTimeZone(const std::string& name) {
    const std::string lower = toLower(name);
    if (isUtc(lower)) return "UTC";
    Held<CFArrayRef> names{CFTimeZoneCopyKnownNames()};
    for (CFIndex i = 0, n = names.ref ? CFArrayGetCount(names.ref) : 0; i < n; ++i) {
        const std::string known = textOf(static_cast<CFStringRef>(CFArrayGetValueAtIndex(names.ref, i)));
        if (toLower(known) == lower) return known;
    }
    return {};
}

std::optional<ZoneTime> timeInZone(const std::string& zone, int64_t unixSeconds) {
    if (isUtc(toLower(zone))) return ZoneTime{0, "UTC"};
    Held<CFStringRef> name{CFStringCreateWithCString(nullptr, zone.c_str(), kCFStringEncodingUTF8)};
    Held<CFTimeZoneRef> tz{name.ref ? CFTimeZoneCreateWithName(nullptr, name.ref, false) : nullptr};
    if (!tz.ref) return std::nullopt;
    const CFAbsoluteTime at = static_cast<double>(unixSeconds) - kCFAbsoluteTimeIntervalSince1970;
    const int offset = static_cast<int>(CFTimeZoneGetSecondsFromGMT(tz.ref, at));
    Held<CFStringRef> letters{CFTimeZoneCopyAbbreviation(tz.ref, at)};
    return ZoneTime{offset, readable(textOf(letters.ref), offset)};
}

std::string systemTimeZone() {
    Held<CFTimeZoneRef> tz{CFTimeZoneCopySystem()};
    const std::string name = tz.ref ? textOf(CFTimeZoneGetName(tz.ref)) : std::string();
    return name.empty() ? "UTC" : name;
}

#else

std::string canonicalTimeZone(const std::string& name) {
    const std::string lower = toLower(name);
    if (isUtc(lower)) return "UTC";
    if (const auto* zone = zoneNamed(name)) return std::string(zone->name()) == "Etc/UTC" ? "UTC" : name;
    try {
        const auto& db = std::chrono::get_tzdb();
        for (const auto& z : db.zones) if (toLower(std::string(z.name())) == lower) return std::string(z.name());
        for (const auto& l : db.links) if (toLower(std::string(l.name())) == lower) return std::string(l.name());
    } catch (...) {
    }
    return {};
}

std::optional<ZoneTime> timeInZone(const std::string& zone, int64_t unixSeconds) {
    if (isUtc(toLower(zone))) return ZoneTime{0, "UTC"};
    const auto* tz = zoneNamed(zone);
    if (!tz) return std::nullopt;
    const auto info = tz->get_info(std::chrono::sys_seconds(std::chrono::seconds(unixSeconds)));
    const int offset = static_cast<int>(info.offset.count());
    return ZoneTime{offset, readable(info.abbrev, offset)};
}

std::string systemTimeZone() {
    try {
        const std::string name(std::chrono::current_zone()->name());
        return isUtc(toLower(name)) ? "UTC" : name;
    } catch (...) {
        return "UTC";
    }
}

#endif

}  // namespace bro::util
