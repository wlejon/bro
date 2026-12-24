#pragma once

// Locale data for formatting numbers, dates and times (CLDR's, for the
// locales a desktop is most often set to), and the formatting itself. Intl
// (bronze_host/host_intl.cpp) formats through it, and the viewer's region
// settings (engine/locale_prefs.h) resolve their `auto` values from it.

#include <string>
#include <vector>

namespace bro::util {

// A language's names and long-date patterns. Pattern tokens: {W} weekday,
// {d} day, {M} month name, {y} year. Month names are the form a date uses
// (genitive where the language has one: "16 grudnia 2026").
struct LocaleNames {
    const char* lang;
    const char* months[12];
    const char* monthsShort[12];
    const char* days[7];        // Sunday first
    const char* daysShort[7];
    const char* am;
    const char* pm;
    bool periodFirst;           // "오후 1:05" rather than "1:05 PM"
    const char* longPattern;    // "{d} {M} {y}"
    const char* fullPattern;    // "{W}, {d} {M} {y}"
    const char* dateTimeJoin;   // between a date and a time: ", "
};

struct LocaleData {
    const char* tag;            // "en-US"
    const char* decimal;        // UTF-8
    const char* group;
    int minGrouping;            // digits before grouping starts: 1, or 2 (no "1 000")
    bool indianGrouping;        // 12,34,567
    char dateOrder;             // 'M' month day year, 'D' day month year, 'Y' year month day
    const char* dateSep;        // "/", ".", "-", ". "
    const char* dateSuffix;     // after the year ("." in ko)
    bool padDay, padMonth;
    bool h12;                   // the locale's own clock
    bool padHour;               // on a 24-hour clock: "09:05"
    const char* timeSep;        // ":" ("." in fi, da)
    int firstDay;               // 1 Monday ... 7 Sunday
    bool imperial;              // miles, pounds
    bool fahrenheit;
    const LocaleNames* names;
    const char* longPattern;    // the locale's own, over its language's (en-US), or null
    const char* fullPattern;
};

// The data for a tag: the exact locale, else its language's first, else
// en-US. Its region (when it has one) decides first day, units and
// temperature even when the language's data stands in ("en-DE": Monday).
LocaleData lookupLocale(const std::string& tag);

// Canonical BCP 47 casing: "en-us" -> "en-US", "zh_hant_tw" -> "zh-Hant-TW".
std::string canonicalLocaleTag(const std::string& tag);

// What the viewer overrides of their own locale (docs/settings.md "Language
// and region"); applied to formatting in that locale only.
struct LocaleOverrides {
    int hourCycle = 0;          // 0 the locale's, 12 or 24
    char dateOrder = 0;         // 0 the locale's, or 'M', 'D', 'Y'
    int firstDay = 0;           // 0 the locale's, 1 Monday ... 7 Sunday
};
LocaleData applyOverrides(LocaleData d, const LocaleOverrides& o);

// ---- formatting -------------------------------------------------------------

// Groups `digits` (an integer's) by the locale's rule.
std::string groupDigits(const std::string& digits, const LocaleData& d);

struct DateFields {
    int year = 1970, month = 0, day = 1, weekday = 0;   // month 0-11, weekday 0 Sunday
    int hour = 0, minute = 0, second = 0;
};

// What DateTimeFormat (or toLocale*String) asked for.
struct DateRequest {
    bool year = false, month = false, day = false, weekday = false;
    bool hour = false, minute = false, second = false;
    bool twoDigitYear = false, twoDigitMonth = false, twoDigitDay = false, twoDigitHour = false;
    char monthStyle = 'n';      // 'n' numeric, 'l' long, 's' short, '1' one letter
    char weekdayStyle = 'l';    // 'l' long, 's' short, '1' one letter
    int hourCycle = 0;          // the request's own hour12/hourCycle: 0, 12 or 24
};

struct DatePart {
    const char* type;           // "year", "month", "dayPeriod", "literal", ... as formatToParts names them
    std::string text;
};
std::vector<DatePart> formatDateParts(const DateFields& f, const DateRequest& r, const LocaleData& d);
std::string formatDate(const DateFields& f, const DateRequest& r, const LocaleData& d);

} // namespace bro::util
