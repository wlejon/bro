#include "layout/date_value.h"

#include "dom/control_state.h"
#include "dom/element.h"
#include "util/string_utils.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>

namespace bro::layout {

namespace {

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
// The Monday of 1970's first week, which weeks are counted from.
constexpr double kFirstMonday = -3.0 * kDayMs;
// The days a Date can name, either side of 1970.
constexpr double kMostDays = 1e8;

int daysInMonth(int y, int m) {
    static constexpr int kDays[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    const bool leap = (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
    return m == 2 && leap ? 29 : kDays[m - 1];
}

// Days since 1970 of a proleptic Gregorian date, counted in 400-year eras
// whose years begin in March.
int64_t dayNumber(int year, int month, int day) {
    const int64_t y = month <= 2 ? year - 1 : year;
    const int64_t era = (y >= 0 ? y : y - 399) / 400;
    const int64_t inEra = y - era * 400;
    const int64_t inYear = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;
    return era * 146097 + inEra * 365 + inEra / 4 - inEra / 100 + inYear - 719468;
}

// 1 Monday to 7 Sunday.
int isoWeekday(int64_t days) { return static_cast<int>(((days + 3) % 7 + 7) % 7) + 1; }

// The Monday a year's first week begins with: the one with January 4 in it.
int64_t firstWeekOf(int year) {
    const int64_t jan4 = dayNumber(year, 1, 4);
    return jan4 - (isoWeekday(jan4) - 1);
}

int weeksIn(int year) { return static_cast<int>((firstWeekOf(year + 1) - firstWeekOf(year)) / 7); }

// Reads `count` digits, or at least that many when `more`.
bool digits(const char*& s, int count, int& out, bool more = false) {
    int n = 0;
    int64_t v = 0;
    while (s[n] >= '0' && s[n] <= '9' && (more || n < count)) {
        v = std::min<int64_t>(v * 10 + (s[n] - '0'), 10000000);
        ++n;
    }
    if (n < count) return false;
    s += n;
    out = static_cast<int>(v);
    return true;
}

bool sign(const char*& s, char c) {
    if (*s != c) return false;
    ++s;
    return true;
}

bool yearOf(const char*& s, int& y) { return digits(s, 4, y, true) && y > 0 && y <= 275760; }

double timeMs(const char* s) {
    int h = 0, m = 0, sec = 0, ms = 0;
    if (!digits(s, 2, h) || !sign(s, ':') || !digits(s, 2, m) || h > 23 || m > 59) return kNaN;
    if (sign(s, ':')) {
        if (!digits(s, 2, sec) || sec > 59) return kNaN;
        if (sign(s, '.')) {
            int n = 0;
            for (int place = 100; n < 3 && s[n] >= '0' && s[n] <= '9'; ++n, place /= 10) ms += (s[n] - '0') * place;
            if (n == 0) return kNaN;
            s += n;
        }
    }
    return *s ? kNaN : ((h * 60 + m) * 60 + sec) * 1000.0 + ms;
}

double dateOf(const char*& s) {
    int y = 0, m = 0, d = 0;
    if (!yearOf(s, y) || !sign(s, '-') || !digits(s, 2, m) || !sign(s, '-') || !digits(s, 2, d)) return kNaN;
    return dateMs(y, m, d);
}

std::string timeText(double ms, bool shortest) {
    const auto t = static_cast<int64_t>(ms);
    char out[32];
    int n = std::snprintf(out, sizeof out, "%02d:%02d", static_cast<int>(t / 3600000), static_cast<int>(t / 60000 % 60));
    if (t % 60000) n += std::snprintf(out + n, sizeof out - n, ":%02d", static_cast<int>(t / 1000 % 60));
    if (t % 1000) n += std::snprintf(out + n, sizeof out - n, ".%03d", static_cast<int>(t % 1000));
    std::string text(out);
    if (shortest && t % 1000)
        while (text.back() == '0') text.pop_back();
    return text;
}

// A valid floating-point number, as HTML has it: no space, no plus sign, no
// point without digits after it.
bool isNumberText(const std::string& v) {
    size_t i = 0;
    const auto run = [&] {
        const size_t from = i;
        while (i < v.size() && v[i] >= '0' && v[i] <= '9') ++i;
        return i > from;
    };
    if (i < v.size() && v[i] == '-') ++i;
    const bool whole = run();
    if (i < v.size() && v[i] == '.') {
        ++i;
        if (!run()) return false;
    } else if (!whole) {
        return false;
    }
    if (i < v.size() && (v[i] == 'e' || v[i] == 'E')) {
        ++i;
        if (i < v.size() && (v[i] == '-' || v[i] == '+')) ++i;
        if (!run()) return false;
    }
    return i == v.size();
}

}  // namespace

ValueKind valueKindOf(const dom::Element* el) {
    if (!dom::isHtmlTag(el, "INPUT")) return ValueKind::None;
    switch (dom::inputKindOf(el)) {
        case dom::InputKind::Number:
        case dom::InputKind::Range: return ValueKind::Number;
        case dom::InputKind::Date: return ValueKind::Date;
        case dom::InputKind::Month: return ValueKind::Month;
        case dom::InputKind::Week: return ValueKind::Week;
        case dom::InputKind::Time: return ValueKind::Time;
        case dom::InputKind::LocalDateTime: return ValueKind::Local;
        default: return ValueKind::None;
    }
}

double dateMs(int y, int m, int d) {
    if (m < 1 || m > 12 || d < 1 || d > daysInMonth(y, m)) return kNaN;
    return static_cast<double>(dayNumber(y, m, d)) * kDayMs;
}

CalendarDay calendarDay(double ms) {
    const int64_t days = static_cast<int64_t>(std::floor(ms / kDayMs));
    const int64_t z = days + 719468;
    const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    const int64_t inEra = z - era * 146097;
    const int64_t year = (inEra - inEra / 1460 + inEra / 36524 - inEra / 146096) / 365;
    const int64_t inYear = inEra - (365 * year + year / 4 - year / 100);
    const int64_t fromMarch = (5 * inYear + 2) / 153;
    const int month = static_cast<int>(fromMarch < 10 ? fromMarch + 3 : fromMarch - 9);
    return {static_cast<int>(year + era * 400 + (month <= 2 ? 1 : 0)), month,
            static_cast<int>(inYear - (153 * fromMarch + 2) / 5 + 1), isoWeekday(days) % 7};
}

double parseControlValue(ValueKind kind, const std::string& v) {
    const char* s = v.c_str();
    int y = 0, a = 0;
    switch (kind) {
    case ValueKind::Number: {
        if (!isNumberText(v)) return kNaN;
        const double d = std::strtod(s, nullptr);
        return std::isfinite(d) ? d : kNaN;
    }
    case ValueKind::Date: {
        const double day = dateOf(s);
        return *s ? kNaN : day;
    }
    case ValueKind::Month:
        if (!yearOf(s, y) || !sign(s, '-') || !digits(s, 2, a) || *s || a < 1 || a > 12) return kNaN;
        return (y - 1970) * 12.0 + a - 1;
    case ValueKind::Week:
        if (!yearOf(s, y) || !sign(s, '-') || !sign(s, 'W') || !digits(s, 2, a) || *s || a < 1 || a > weeksIn(y)) return kNaN;
        return static_cast<double>(firstWeekOf(y) + 7 * (a - 1)) * kDayMs;
    case ValueKind::Time:
        return timeMs(s);
    case ValueKind::Local: {
        const double day = dateOf(s);
        return *s == 'T' || *s == ' ' ? day + timeMs(s + 1) : kNaN;  // NaN when either is
    }
    case ValueKind::None: break;
    }
    return kNaN;
}

std::string dateValueText(ValueKind kind, double v) {
    if (!std::isfinite(v) || !isDateKind(kind)) return {};
    char out[48];
    if (kind == ValueKind::Month) {
        const double y = std::floor(v / 12.0);
        if (y < -1969 || y > 275760 - 1970) return {};
        std::snprintf(out, sizeof out, "%04d-%02d", static_cast<int>(1970 + y), static_cast<int>(v - y * 12.0) + 1);
        return out;
    }
    double inDay = std::fmod(std::floor(v), kDayMs);
    if (inDay < 0) inDay += kDayMs;
    if (kind == ValueKind::Time) return timeText(inDay, false);
    const double dayCount = std::floor(v / kDayMs);
    if (std::abs(dayCount) > kMostDays) return {};
    if (kind == ValueKind::Week) {
        const auto day = static_cast<int64_t>(dayCount);
        const int64_t monday = day - (isoWeekday(day) - 1);
        const int y = calendarDay(static_cast<double>(monday + 3) * kDayMs).year;
        if (y < 1) return {};
        std::snprintf(out, sizeof out, "%04d-W%02d", y, static_cast<int>((monday - firstWeekOf(y)) / 7) + 1);
        return out;
    }
    const CalendarDay d = calendarDay(v);
    if (d.year < 1) return {};
    std::snprintf(out, sizeof out, "%04d-%02d-%02d", d.year, d.month, d.day);
    return kind == ValueKind::Local ? out + ("T" + timeText(inDay, true)) : std::string(out);
}

bool ValueRange::contains(double v) const {
    // (A time's min after its max is a range over midnight.)
    if (min > max) return v >= min || v <= max;
    return !(v < min) && !(v > max);  // NaN compares false: no bound
}

bool ValueRange::onStep(double v) const {
    if (!(step > 0)) return true;
    const double steps = std::fabs((v - base) / step);
    // Past this a double has no fractions to tell.
    if (steps >= 9007199254740992.0) return true;
    // 0.3 is not three times 0.1 in binary.
    return std::fabs(steps - std::round(steps)) <= std::max(1e-9, steps * 4e-16);
}

ValueRange valueRangeOf(const dom::Element* el, ValueKind kind) {
    ValueRange r{kNaN, kNaN};
    if (!el || kind == ValueKind::None) return r;
    r.min = parseControlValue(kind, el->getAttribute("min"));
    r.max = parseControlValue(kind, el->getAttribute("max"));
    const bool clock = kind == ValueKind::Time || kind == ValueKind::Local;
    const double unit = kind == ValueKind::Date ? kDayMs : kind == ValueKind::Week ? 7 * kDayMs : clock ? 1000.0 : 1.0;
    const std::string s = util::toLower(el->getAttribute("step"));
    if (s != "any") {
        const double by = parseControlValue(ValueKind::Number, s);
        r.step = (by > 0 ? by : clock ? 60.0 : 1.0) * unit;
    }
    // Counted from the min, else from the default value, else from the kind's zero.
    r.base = r.min;
    if (std::isnan(r.base)) r.base = parseControlValue(kind, el->getAttribute("value"));
    if (std::isnan(r.base)) r.base = kind == ValueKind::Week ? kFirstMonday : 0.0;
    if (dom::inputKindOf(el) == dom::InputKind::Range) {
        if (std::isnan(r.min)) r.min = 0.0;
        if (std::isnan(r.max)) r.max = 100.0;
    }
    return r;
}

}  // namespace bro::layout
