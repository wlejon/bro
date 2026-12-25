#include "layout/date_value.h"

#include "dom/element.h"
#include "util/string_utils.h"

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>

namespace bro::layout {

namespace {

using namespace std::chrono;
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
// The Monday of 1970's first week, which weeks are counted from.
constexpr double kFirstMonday = -3.0 * kDayMs;

double dayCountMs(sys_days d) { return static_cast<double>(d.time_since_epoch().count()) * kDayMs; }

double timeMs(const char* s) {
    int h = 0, m = 0, used = 0;
    double sec = 0;
    if (std::sscanf(s, "%2d:%2d%n", &h, &m, &used) != 2 || h > 23 || m > 59 || h < 0 || m < 0) return kNaN;
    if (s[used] == ':') sec = std::strtod(s + used + 1, nullptr);
    else if (s[used] != 0) return kNaN;
    if (sec < 0 || sec >= 60) return kNaN;
    return (h * 60 + m) * 60000.0 + std::round(sec * 1000.0);
}

// Monday of the ISO week.
sys_days weekStart(int y, int w) {
    const sys_days jan4 = sys_days(year_month_day{year(y), January, day(4)});
    return jan4 - days(weekday(jan4).iso_encoding() - 1) + days(7 * (w - 1));
}

std::string timeText(double ms) {
    const auto t = static_cast<int64_t>(ms);
    char out[32];
    int n = std::snprintf(out, sizeof out, "%02d:%02d", static_cast<int>(t / 3600000), static_cast<int>(t / 60000 % 60));
    if (t % 60000) n += std::snprintf(out + n, sizeof out - n, ":%02d", static_cast<int>(t / 1000 % 60));
    if (t % 1000) std::snprintf(out + n, sizeof out - n, ".%03d", static_cast<int>(t % 1000));
    return out;
}

}  // namespace

ValueKind valueKindOf(const dom::Element* el) {
    if (!el || util::toLower(el->tagName()) != "input") return ValueKind::None;
    const std::string t = util::toLower(el->getAttribute("type"));
    if (t == "number" || t == "range") return ValueKind::Number;
    if (t == "date") return ValueKind::Date;
    if (t == "month") return ValueKind::Month;
    if (t == "week") return ValueKind::Week;
    if (t == "time") return ValueKind::Time;
    if (t == "datetime-local") return ValueKind::Local;
    return ValueKind::None;
}

double dateMs(int y, int m, int d) {
    if (m < 1 || m > 12 || d < 1 || d > 31) return kNaN;
    const year_month_day ymd{year(y), month(static_cast<unsigned>(m)), day(static_cast<unsigned>(d))};
    return ymd.ok() ? dayCountMs(sys_days(ymd)) : kNaN;
}

CalendarDay calendarDay(double ms) {
    const sys_days date{days(static_cast<int>(std::floor(ms / kDayMs)))};
    const year_month_day ymd(date);
    return {static_cast<int>(ymd.year()), static_cast<int>(static_cast<unsigned>(ymd.month())),
            static_cast<int>(static_cast<unsigned>(ymd.day())), static_cast<int>(weekday(date).c_encoding())};
}

double parseControlValue(ValueKind kind, const std::string& v) {
    const char* s = v.c_str();
    int y = 0, a = 0, b = 0, used = 0;
    switch (kind) {
    case ValueKind::Number: {
        char* end = nullptr;
        const double d = std::strtod(s, &end);
        return end != s && *end == 0 && std::isfinite(d) ? d : kNaN;
    }
    case ValueKind::Date:
        return std::sscanf(s, "%d-%2d-%2d%n", &y, &a, &b, &used) == 3 && s[used] == 0 ? dateMs(y, a, b) : kNaN;
    case ValueKind::Month:
        return std::sscanf(s, "%d-%2d%n", &y, &a, &used) == 2 && s[used] == 0 && a >= 1 && a <= 12
                   ? (y - 1970) * 12.0 + a - 1
                   : kNaN;
    case ValueKind::Week:
        return std::sscanf(s, "%d-W%2d%n", &y, &a, &used) == 2 && s[used] == 0 && a >= 1 && a <= 53
                   ? dayCountMs(weekStart(y, a))
                   : kNaN;
    case ValueKind::Time:
        return timeMs(s);
    case ValueKind::Local: {
        if (std::sscanf(s, "%d-%2d-%2d%n", &y, &a, &b, &used) != 3 || (s[used] != 'T' && s[used] != ' ')) return kNaN;
        return dateMs(y, a, b) + timeMs(s + used + 1);  // NaN when either is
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
        if (std::abs(y) > 1e5) return {};
        std::snprintf(out, sizeof out, "%04d-%02d", static_cast<int>(1970 + y), static_cast<int>(v - y * 12.0) + 1);
        return out;
    }
    const double dayCount = std::floor(v / kDayMs), inDay = v - dayCount * kDayMs;
    if (kind == ValueKind::Time) return timeText(inDay);
    if (std::abs(dayCount) > 1e7) return {};
    const sys_days date{days(static_cast<int>(dayCount))};
    if (kind == ValueKind::Week) {
        const sys_days thursday = date - days(weekday(date).iso_encoding() - 1) + days(3);
        const int y = static_cast<int>(year_month_day(thursday).year());
        const int w = static_cast<int>((date - weekStart(y, 1)).count() / 7) + 1;
        std::snprintf(out, sizeof out, "%04d-W%02d", y, w);
        return out;
    }
    const CalendarDay d = calendarDay(v);
    std::snprintf(out, sizeof out, "%04d-%02d-%02d", d.year, d.month, d.day);
    return kind == ValueKind::Local ? out + ("T" + timeText(inDay)) : std::string(out);
}

bool ValueRange::contains(double v) const {
    // (A time's min after its max is a range over midnight.)
    if (min > max) return v >= min || v <= max;
    return !(v < min) && !(v > max);  // NaN compares false: no bound
}

bool ValueRange::onStep(double v) const {
    if (!(step > 0)) return true;
    const double off = v - base;
    // 0.3 is not three times 0.1 in binary.
    return std::fabs(off - std::round(off / step) * step) <= 1e-9;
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
    r.base = !std::isnan(r.min) ? r.min : kind == ValueKind::Week ? kFirstMonday : 0.0;
    return r;
}

}  // namespace bro::layout
