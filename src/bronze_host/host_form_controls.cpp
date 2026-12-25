// What the form controls' interfaces have beyond their values and reflected
// attributes: labels and showPicker.

#include "bronze_host/host_builder.h"
#include "bronze_host/host_dom_lists.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_form_objects.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_values.h"
#include "dom/element.h"
#include "dom/element_internals.h"
#include "engine/engine.h"
#include "layout/form_control.h"
#include "util/string_utils.h"

#include <string>

namespace bro::bronze_host {

namespace {

Value showPicker(Value self, std::span<const Value>) {
    dom::Element* el = hostElementOf(self);
    engine::Engine* eng = hostEngine();
    if (!el || !eng) return ev::undefined();
    if (dom::isDisabledControl(el) || (util::toLower(el->tagName()) == "input" && el->hasAttribute("readonly")))
        return ev::throwValue(hostMakeDomError("InvalidStateError", "showPicker: the control cannot be changed"));
    eng->showControlPicker(el);
    return ev::undefined();
}

}  // namespace

void decorateLabels(ObjectBuilder& b) {
    b.accessor(
        "labels",
        [](Value self, std::span<const Value>) -> Value {
            dom::Element* el = hostElementOf(self);
            // A hidden input has none.
            if (!el || !layout::isLabelable(el)) return ev::null();
            return makeStaticNodeList(layout::labelsOf(el));
        },
        nullptr);
}

void decorateSelectProto(ObjectBuilder& b) {
    decorateLabels(b);
    decorateSelectOptions(b);
    b.def("showPicker", 0, showPicker);
}

void decorateInputPickers(ObjectBuilder& b) {
    decorateLabels(b);
    b.def("showPicker", 0, showPicker);
}

}  // namespace bro::bronze_host
