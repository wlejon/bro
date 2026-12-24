#pragma once
// IANA time zones ("Europe/Paris"), from what the system knows of them.

#include <cstdint>
#include <optional>
#include <string>

namespace bro::util {

struct ZoneTime {
    int offsetSeconds = 0;     // to add to UTC
    std::string abbreviation;  // "CET"; "GMT+3" where the zone has no letters
};

/// The zone's name as it is written ("europe/paris" -> "Europe/Paris"), or empty for one there is not.
std::string canonicalTimeZone(const std::string& name);

/// What `zone` is at `unixSeconds`. Nothing for a zone there is not.
std::optional<ZoneTime> timeInZone(const std::string& zone, int64_t unixSeconds);

/// The zone the system is set to; "UTC" when it cannot be told.
std::string systemTimeZone();

}  // namespace bro::util
