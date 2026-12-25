// An <input>'s value as a number or a Date (HTML 4.10.5.4): valueAsNumber,
// valueAsDate, stepUp and stepDown.

#include "bronze_host/host_builder.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_node.h"
#include "bronze_host/host_values.h"
#include "bronze_host/host_web_globals.h"
#include "dom/element.h"
#include "layout/date_value.h"
#include "layout/form_control.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <string>

namespace bro::bronze_host {

namespace {

using Kind = layout::ValueKind;
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

std::string text(Kind kind, double v) {
    if (kind != Kind::Number) return layout::dateValueText(kind, v);
    return std::isfinite(v) ? ev::toUtf8(ev::fromDouble(v)) : std::string();  // as JS writes it
}

dom::Element* elementOf(Value self) {
    HostNodeState* st = hostNodeStateOfValue(self);
    return st ? st->el : nullptr;
}

Value notItsKind(const char* what) {
    return ev::throwValue(hostMakeDomError("InvalidStateError", std::string(what) + ": this input's type has no such value"));
}

// The kinds valueAsDate reads and writes: a datetime-local names no instant.
bool hasDate(Kind kind) { return layout::isDateKind(kind) && kind != Kind::Local; }

Value step(Value self, std::span<const Value> a, double sign, const char* name) {
    dom::Element* el = elementOf(self);
    const Kind kind = layout::valueKindOf(el);
    if (kind == Kind::None) return notItsKind(name);
    const layout::ValueRange range = layout::valueRangeOf(el, kind);
    if (range.step == 0) return notItsKind(name);
    const double by = range.step, base = range.base, lo = range.min, hi = range.max;
    const double n = a.empty() || ev::isUndefined(a[0]) ? 1.0 : std::trunc(ev::toDouble(a[0]));
    if (n == 0 || !std::isfinite(n)) return ev::undefined();
    double v = layout::parseControlValue(kind, layout::formValue(el));
    if (std::isnan(v)) v = 0.0;
    const double at = (v - base) / by, whole = std::round(at);
    // Off a step, the first one goes to the step beside it.
    const double to = std::abs(at - whole) < 1e-9 ? whole + sign * n
                    : (sign * n > 0 ? std::ceil(at) : std::floor(at)) + (sign * n > 0 ? sign * n - 1 : sign * n + 1);
    double out = base + to * by;
    if (!std::isnan(hi) && out > hi) out = base + std::floor((hi - base) / by + 1e-9) * by;
    if (!std::isnan(lo) && out < lo) out = lo;
    // 0.1 steps are not to leave 0.30000000000000004.
    if (kind == Kind::Number) {
        char t[40];
        std::snprintf(t, sizeof t, "%.12g", out);
        out = std::strtod(t, nullptr);
    }
    layout::setFormValue(el, text(kind, out));
    return ev::undefined();
}

}  // namespace

void decorateInputNumbers(ObjectBuilder& b) {
    b.accessor("valueAsNumber",
        [](Value self, std::span<const Value>) -> Value {
            dom::Element* el = elementOf(self);
            const Kind kind = layout::valueKindOf(el);
            return ev::fromDouble(kind == Kind::None ? kNaN : layout::parseControlValue(kind, layout::formValue(el)));
        },
        [](Value self, std::span<const Value> a) -> Value {
            dom::Element* el = elementOf(self);
            const Kind kind = layout::valueKindOf(el);
            if (kind == Kind::None) return notItsKind("valueAsNumber");
            const double v = ev::toDouble(argAt(a, 0));
            if (std::isinf(v)) return ev::throwTypeError("valueAsNumber: the number must be finite");
            layout::setFormValue(el, text(kind, v));
            return ev::undefined();
        });
    b.accessor("valueAsDate",
        [](Value self, std::span<const Value>) -> Value {
            dom::Element* el = elementOf(self);
            const Kind kind = layout::valueKindOf(el);
            if (!hasDate(kind)) return ev::null();
            double v = layout::parseControlValue(kind, layout::formValue(el));
            if (std::isnan(v)) return ev::null();
            if (kind == Kind::Month) {
                const double y = std::floor(v / 12.0);
                v = layout::dateMs(static_cast<int>(1970 + y), static_cast<int>(v - y * 12.0) + 1, 1);
            }
            const Value ms = ev::fromDouble(v);
            const auto made = ev::construct(ev::globalValue("Date").value, std::span<const Value>(&ms, 1));
            return made.thrown ? ev::null() : made.value;
        },
        [](Value self, std::span<const Value> a) -> Value {
            dom::Element* el = elementOf(self);
            const Kind kind = layout::valueKindOf(el);
            if (!hasDate(kind)) return notItsKind("valueAsDate");
            const Value d = argAt(a, 0);
            double v = ev::isNull(d) ? kNaN : ev::toDouble(d);
            if (kind == Kind::Month && !std::isnan(v)) {
                const layout::CalendarDay day = layout::calendarDay(v);
                v = (day.year - 1970) * 12.0 + day.month - 1;
            }
            layout::setFormValue(el, text(kind, v));
            return ev::undefined();
        });
    b.def("stepUp", 0, [](Value self, std::span<const Value> a) { return step(self, a, 1.0, "stepUp"); });
    b.def("stepDown", 0, [](Value self, std::span<const Value> a) { return step(self, a, -1.0, "stepDown"); });
}

}  // namespace bro::bronze_host
