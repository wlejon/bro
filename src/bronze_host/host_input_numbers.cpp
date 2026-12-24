// An <input>'s value as a number or a Date (HTML 4.10.5.4): valueAsNumber,
// valueAsDate, stepUp and stepDown.

#include "bronze_host/host_builder.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_node.h"
#include "bronze_host/host_values.h"
#include "bronze_host/host_web_globals.h"
#include "dom/element.h"
#include "layout/form_control.h"
#include "util/string_utils.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <limits>
#include <optional>
#include <string>

namespace bro::bronze_host {

namespace {

using namespace std::chrono;
constexpr double kDayMs = 86400000.0;
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

enum class Kind { None, Number, Date, Month, Week, Time, Local };

Kind kindOf(dom::Element* el) {
    if (!el || util::toLower(el->tagName()) != "input") return Kind::None;
    const std::string t = util::toLower(el->getAttribute("type"));
    if (t == "number" || t == "range") return Kind::Number;
    if (t == "date") return Kind::Date;
    if (t == "month") return Kind::Month;
    if (t == "week") return Kind::Week;
    if (t == "time") return Kind::Time;
    if (t == "datetime-local") return Kind::Local;
    return Kind::None;
}

std::optional<double> dayMs(int y, int m, int d) {
    const year_month_day ymd{year(y), month(static_cast<unsigned>(m)), day(static_cast<unsigned>(d))};
    if (!ymd.ok()) return std::nullopt;
    return sys_days(ymd).time_since_epoch().count() * kDayMs;
}

std::optional<double> timeMs(const char* s) {
    int h = 0, m = 0, used = 0;
    double sec = 0;
    if (std::sscanf(s, "%2d:%2d%n", &h, &m, &used) != 2 || h > 23 || m > 59 || h < 0 || m < 0) return std::nullopt;
    if (s[used] == ':') sec = std::strtod(s + used + 1, nullptr);
    return (h * 60 + m) * 60000.0 + std::round(sec * 1000.0);
}

// Monday of the ISO week.
sys_days weekStart(int y, int w) {
    const sys_days jan4 = sys_days(year_month_day{year(y), January, day(4)});
    return jan4 - days(weekday(jan4).iso_encoding() - 1) + days(7 * (w - 1));
}

double parse(Kind kind, const std::string& v) {
    const char* s = v.c_str();
    int y = 0, a = 0, b = 0, used = 0;
    switch (kind) {
    case Kind::Number: {
        char* end = nullptr;
        const double d = std::strtod(s, &end);
        return end != s && *end == 0 && std::isfinite(d) ? d : kNaN;
    }
    case Kind::Date:
        return std::sscanf(s, "%d-%2d-%2d", &y, &a, &b) == 3 ? dayMs(y, a, b).value_or(kNaN) : kNaN;
    case Kind::Month:
        return std::sscanf(s, "%d-%2d", &y, &a) == 2 && a >= 1 && a <= 12 ? (y - 1970) * 12.0 + a - 1 : kNaN;
    case Kind::Week:
        return std::sscanf(s, "%d-W%2d", &y, &a) == 2 && a >= 1 && a <= 53 ? weekStart(y, a).time_since_epoch().count() * kDayMs : kNaN;
    case Kind::Time:
        return timeMs(s).value_or(kNaN);
    case Kind::Local: {
        if (std::sscanf(s, "%d-%2d-%2d%n", &y, &a, &b, &used) != 3 || (s[used] != 'T' && s[used] != ' ')) return kNaN;
        const auto day = dayMs(y, a, b), time = timeMs(s + used + 1);
        return day && time ? *day + *time : kNaN;
    }
    case Kind::None: break;
    }
    return kNaN;
}

std::string timeText(double ms) {
    const auto t = static_cast<int64_t>(ms);
    char out[32];
    int n = std::snprintf(out, sizeof out, "%02d:%02d", static_cast<int>(t / 3600000), static_cast<int>(t / 60000 % 60));
    if (t % 60000) n += std::snprintf(out + n, sizeof out - n, ":%02d", static_cast<int>(t / 1000 % 60));
    if (t % 1000) std::snprintf(out + n, sizeof out - n, ".%03d", static_cast<int>(t % 1000));
    return out;
}

std::string text(Kind kind, double v) {
    if (!std::isfinite(v)) return {};
    char out[48];
    if (kind == Kind::Number) return ev::toUtf8(ev::fromDouble(v));   // as JS writes it
    if (kind == Kind::Month) {
        const double y = std::floor(v / 12.0);
        std::snprintf(out, sizeof out, "%04d-%02d", static_cast<int>(1970 + y), static_cast<int>(v - y * 12.0) + 1);
        return out;
    }
    const double dayCount = std::floor(v / kDayMs), inDay = v - dayCount * kDayMs;
    if (kind == Kind::Time) return timeText(inDay);
    if (std::abs(dayCount) > 1e7) return {};
    const sys_days date{days(static_cast<int>(dayCount))};
    if (kind == Kind::Week) {
        const sys_days thursday = date - days(weekday(date).iso_encoding() - 1) + days(3);
        const int y = static_cast<int>(year_month_day(thursday).year());
        std::snprintf(out, sizeof out, "%04d-W%02d", y, static_cast<int>((date - weekStart(y, 1)).count() / 7) + 1);
        return out;
    }
    const year_month_day ymd(date);
    std::snprintf(out, sizeof out, "%04d-%02u-%02u", static_cast<int>(ymd.year()), static_cast<unsigned>(ymd.month()), static_cast<unsigned>(ymd.day()));
    return kind == Kind::Local ? out + ("T" + timeText(inDay)) : out;
}

dom::Element* elementOf(Value self) {
    HostNodeState* st = hostNodeStateOfValue(self);
    return st ? st->el : nullptr;
}

Value notItsKind(const char* what) {
    return ev::throwValue(hostMakeDomError("InvalidStateError", std::string(what) + ": this input's type has no such value"));
}

Value step(Value self, std::span<const Value> a, double sign, const char* name) {
    dom::Element* el = elementOf(self);
    const Kind kind = kindOf(el);
    if (kind == Kind::None) return notItsKind(name);
    // What one step is, in the units valueAsNumber counts.
    const double unit = kind == Kind::Date ? kDayMs : kind == Kind::Week ? 7 * kDayMs : kind == Kind::Time || kind == Kind::Local ? 1000.0 : 1.0;
    const std::string s = util::toLower(el->getAttribute("step"));
    if (s == "any") return notItsKind(name);
    double by = parse(Kind::Number, s);
    if (!(by > 0)) by = kind == Kind::Time || kind == Kind::Local ? 60.0 : 1.0;
    by *= unit;
    const double lo = parse(kind, el->getAttribute("min")), hi = parse(kind, el->getAttribute("max"));
    const double base = std::isnan(lo) ? 0.0 : lo;
    const double n = a.empty() || ev::isUndefined(a[0]) ? 1.0 : std::trunc(ev::toDouble(a[0]));
    if (n == 0 || !std::isfinite(n)) return ev::undefined();
    double v = parse(kind, layout::formValue(el));
    if (std::isnan(v)) v = 0.0;
    const double at = (v - base) / by, whole = std::round(at);
    // Off a step, the first one goes to the step beside it.
    const double to = std::abs(at - whole) < 1e-9 ? whole + sign * n
                    : (sign * n > 0 ? std::ceil(at) : std::floor(at)) + (sign * n > 0 ? sign * n - 1 : sign * n + 1);
    double out = base + to * by;
    if (!std::isnan(hi) && out > hi) out = base + std::floor((hi - base) / by + 1e-9) * by;
    if (!std::isnan(lo) && out < lo) out = lo;
    // 0.1 steps are not to leave 0.30000000000000004.
    if (kind == Kind::Number) out = std::strtod([&] { char t[40]; std::snprintf(t, sizeof t, "%.12g", out); return std::string(t); }().c_str(), nullptr);
    layout::setFormValue(el, text(kind, out));
    return ev::undefined();
}

}  // namespace

void decorateInputNumbers(ObjectBuilder& b) {
    b.accessor("valueAsNumber",
        [](Value self, std::span<const Value>) -> Value {
            dom::Element* el = elementOf(self);
            const Kind kind = kindOf(el);
            return ev::fromDouble(kind == Kind::None ? kNaN : parse(kind, layout::formValue(el)));
        },
        [](Value self, std::span<const Value> a) -> Value {
            dom::Element* el = elementOf(self);
            const Kind kind = kindOf(el);
            if (kind == Kind::None) return notItsKind("valueAsNumber");
            const double v = ev::toDouble(argAt(a, 0));
            if (std::isinf(v)) return ev::throwTypeError("valueAsNumber: the number must be finite");
            layout::setFormValue(el, text(kind, v));
            return ev::undefined();
        });
    b.accessor("valueAsDate",
        [](Value self, std::span<const Value>) -> Value {
            dom::Element* el = elementOf(self);
            const Kind kind = kindOf(el);
            if (kind == Kind::None || kind == Kind::Number || kind == Kind::Local) return ev::null();
            double v = parse(kind, layout::formValue(el));
            if (std::isnan(v)) return ev::null();
            if (kind == Kind::Month) {
                const double y = std::floor(v / 12.0);
                v = dayMs(static_cast<int>(1970 + y), static_cast<int>(v - y * 12.0) + 1, 1).value_or(0.0);
            }
            const Value ms = ev::fromDouble(v);
            const auto made = ev::construct(ev::globalValue("Date").value, std::span<const Value>(&ms, 1));
            return made.thrown ? ev::null() : made.value;
        },
        [](Value self, std::span<const Value> a) -> Value {
            dom::Element* el = elementOf(self);
            const Kind kind = kindOf(el);
            if (kind == Kind::None || kind == Kind::Number || kind == Kind::Local) return notItsKind("valueAsDate");
            const Value d = argAt(a, 0);
            double v = ev::isNull(d) ? kNaN : ev::toDouble(d);
            if (kind == Kind::Month && !std::isnan(v)) {
                const year_month_day ymd(sys_days(days(static_cast<int>(std::floor(v / kDayMs)))));
                v = (static_cast<int>(ymd.year()) - 1970) * 12.0 + static_cast<unsigned>(ymd.month()) - 1;
            }
            layout::setFormValue(el, text(kind, v));
            return ev::undefined();
        });
    b.def("stepUp", 0, [](Value self, std::span<const Value> a) { return step(self, a, 1.0, "stepUp"); });
    b.def("stepDown", 0, [](Value self, std::span<const Value> a) { return step(self, a, -1.0, "stepDown"); });
}

}  // namespace bro::bronze_host
