// ValidityState, and the constraint validation members of the elements that
// have them: willValidate, validity, validationMessage, checkValidity,
// reportValidity and setCustomValidity. What is at fault is worked out by
// layout::computeValidity at each read, so a ValidityState is always current.

#include "bronze_host/host_builder.h"
#include "bronze_host/host_class.h"
#include "bronze_host/host_dom_lists.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_node.h"
#include "bronze_host/host_node_sweep.h"
#include "bronze_host/host_validity_state.h"
#include "bronze_host/host_values.h"

#include "dom/control_state.h"
#include "dom/element.h"
#include "dom/event.h"
#include "dom/event_dispatch.h"
#include "layout/form_validation.h"

#include <string>
#include <utility>

namespace bro::bronze_host {

namespace {

HostClass g_validityStateClass;

using Report = layout::ValidityReport;

constexpr std::pair<const char*, bool Report::*> kFaults[] = {
    {"valueMissing", &Report::valueMissing},       {"typeMismatch", &Report::typeMismatch},
    {"patternMismatch", &Report::patternMismatch}, {"tooLong", &Report::tooLong},
    {"tooShort", &Report::tooShort},               {"rangeUnderflow", &Report::rangeUnderflow},
    {"rangeOverflow", &Report::rangeOverflow},     {"stepMismatch", &Report::stepMismatch},
    {"badInput", &Report::badInput},               {"customError", &Report::customError},
};

Report reportOf(Value self) {
    auto* st = static_cast<HostNodeState*>(g_validityStateClass.unwrap(self));
    if (!st) ev::throwTypeError("ValidityState: illegal invocation");
    return layout::computeValidity(st->el);
}

Value check(Value self, std::span<const Value>) {
    dom::Element* el = hostElementOf(self);
    if (!el || !layout::willValidate(el) || layout::computeValidity(el).valid()) return ev::fromBool(true);
    dom::Event evt("invalid", false, true);
    evt.setIsTrusted(true);
    dom::dispatchDomEvent(el, evt);
    return ev::fromBool(false);
}

}  // namespace

void installValidityStateClass() {
    g_validityStateClass.install(
        "ValidityState", 0,
        [](Value, std::span<const Value>) -> Value { return ev::throwTypeError("Illegal constructor"); },
        [](ObjectBuilder& b) {
            for (const auto& entry : kFaults) {
                b.accessor(
                    entry.first, [fault = entry.second](Value self, std::span<const Value>) -> Value { return ev::fromBool(reportOf(self).*fault); },
                    nullptr);
            }
            b.accessor(
                "valid", [](Value self, std::span<const Value>) -> Value { return ev::fromBool(reportOf(self).valid()); },
                nullptr);
        });
}

Value validityStateOf(HostNodeState* st) {
    return hostCachedMember(st, "validity",
                            [st]() -> Value { return g_validityStateClass.make(st, stateHandleDtor(st)); });
}

void decorateValidity(ObjectBuilder& b) {
    b.def("checkValidity", 0, check);
    // There is no bubble to show the message in: the same as checkValidity.
    b.def("reportValidity", 0, check);
    b.def("setCustomValidity", 1, [](Value self, std::span<const Value> a) -> Value {
        const std::string message = dom::withNewlines(hostDomString(argAt(a, 0)));
        if (dom::Element* el = hostElementOf(self)) el->setCustomValidity(message);
        return ev::undefined();
    });
    b.accessor(
        "willValidate",
        [](Value self, std::span<const Value>) -> Value { return ev::fromBool(layout::willValidate(hostElementOf(self))); },
        nullptr);
    b.accessor(
        "validity",
        [](Value self, std::span<const Value>) -> Value {
            HostNodeState* st = hostNodeStateOfValue(self);
            return st && st->el ? validityStateOf(st) : ev::undefined();
        },
        nullptr);
    b.accessor(
        "validationMessage",
        [](Value self, std::span<const Value>) -> Value {
            dom::Element* el = hostElementOf(self);
            if (!layout::willValidate(el)) return ev::fromUtf8("");
            const Report report = layout::computeValidity(el);
            return ev::fromUtf8(report.valid() ? std::string() : layout::defaultValidationMessage(report, el));
        },
        nullptr);
}

}  // namespace bro::bronze_host
