// An <input>'s value as a number or a Date (HTML 4.10.5.4): valueAsNumber,
// valueAsDate, stepUp and stepDown.

#include "bronze_host/host_builder.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_node.h"
#include "bronze_host/host_reflect.h"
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

// A Date's time; NaN for null. Date.prototype.getTime refuses anything else.
double timeOf(Value date) {
    if (ev::isNull(date) || ev::isUndefined(date)) return kNaN;
    const ev::Persistent arg(date);
    const ev::Persistent proto(ev::getProperty(ev::globalValue("Date").value, "prototype"));
    const ev::Persistent getTime(ev::getProperty(proto.get(), "getTime"));
    const ev::CallResult r = ev::call(getTime.get(), arg.get(), {});
    if (r.thrown) ev::throwTypeError("valueAsDate: the value is not a Date");
    return ev::toDouble(r.value);
}

Value step(Value self, std::span<const Value> a, double sign, const char* name) {
    const ev::Persistent receiver(self);
    dom::Element* el = elementOf(self);
    const Kind kind = layout::valueKindOf(el);
    if (kind == Kind::None) return notItsKind(name);
    const layout::ValueRange range = layout::valueRangeOf(el, kind);
    if (range.step == 0) return notItsKind(name);
    const double by = range.step, base = range.base;
    const double n = sign * (a.empty() || ev::isUndefined(a[0]) ? 1 : jsToInt32(hostNumber(a[0])));
    // The conversion may have run the argument's valueOf().
    el = elementOf(receiver.get());
    if (n == 0 || !el) return ev::undefined();
    // The first and the last step within min and max.
    const double lo = base + std::ceil((range.min - base) / by - 1e-9) * by;
    const double hi = base + std::floor((range.max - base) / by + 1e-9) * by;
    if (range.min > range.max || lo > hi) return ev::undefined();
    double v = layout::parseControlValue(kind, layout::formValue(el));
    const bool empty = std::isnan(v);
    if (empty) v = 0.0;
    // Off a step, it goes to the step beside it.
    const double at = (v - base) / by, whole = std::round(at);
    const double to = std::abs(at - whole) < 1e-9 ? whole + n : n > 0 ? std::ceil(at) : std::floor(at);
    double out = base + to * by;
    if (out < lo) out = lo;
    if (out > hi) out = hi;
    // A value brought into the range against the way it was to go stays.
    if (!empty && (n > 0 ? out < v : out > v)) return ev::undefined();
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
            const ev::Persistent receiver(self);
            const double v = hostNumber(argAt(a, 0));
            if (std::isinf(v)) return ev::throwTypeError("valueAsNumber: the number must be finite");
            dom::Element* el = elementOf(receiver.get());
            const Kind kind = layout::valueKindOf(el);
            if (kind == Kind::None) return notItsKind("valueAsNumber");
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
            const ev::Persistent receiver(self);
            double v = timeOf(argAt(a, 0));
            dom::Element* el = elementOf(receiver.get());
            const Kind kind = layout::valueKindOf(el);
            if (!hasDate(kind)) return notItsKind("valueAsDate");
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
