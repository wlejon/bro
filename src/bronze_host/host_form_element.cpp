// What a form, and the elements that belong to one, have beside their values
// and reflected attributes: form.elements, length, submit, requestSubmit and
// reset; `form` of the elements with an owner; and the members of a fieldset,
// a label, a legend, an output, a button and an object.

#include "bronze_host/host_form_element.h"

#include "bronze_host/host_attr_elements.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_custom_elements.h"
#include "bronze_host/host_dom_lists.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_form_objects.h"
#include "bronze_host/host_form_submission.h"
#include "bronze_host/host_node.h"
#include "bronze_host/host_node_sweep.h"
#include "bronze_host/host_popover.h"
#include "bronze_host/host_reflect.h"
#include "bronze_host/host_validity_state.h"
#include "bronze_host/host_values.h"

#include "dom/control_state.h"
#include "dom/element.h"
#include "dom/element_internals.h"
#include "engine/element_activation.h"
#include "layout/form_control.h"

#include <string>
#include <vector>

namespace bro::bronze_host {

namespace {

// The form a member was called on.
dom::Element* formOf(Value self, const char* member) {
    dom::Element* el = hostElementOf(self);
    if (!dom::isHtmlTag(el, "FORM")) ev::throwTypeError(std::string(member) + ": illegal invocation");
    return el;
}

dom::Element* ownerOf(dom::Element* el) {
    if (dom::isHtmlTag(el, "OPTION")) return dom::formOwner(dom::selectOf(el));
    if (dom::isHtmlTag(el, "LABEL")) return dom::formOwner(layout::findLabeledControl(el));
    if (dom::isHtmlTag(el, "LEGEND")) {
        dom::Element* parent = el->parentElement();
        return dom::isHtmlTag(parent, "FIELDSET") ? dom::formOwner(parent) : nullptr;
    }
    return dom::formOwner(el);
}

bool isListed(const dom::Element* el) {
    for (const char* tag : {"INPUT", "BUTTON", "SELECT", "TEXTAREA", "FIELDSET", "OUTPUT", "OBJECT"})
        if (dom::isHtmlTag(el, tag)) return true;
    return dom::isFormAssociatedCustom(el);
}

void collectListed(const dom::Element* under, std::vector<dom::Element*>& out) {
    for (dom::Element* el : under->children()) {
        if (isListed(el)) out.push_back(el);
        collectListed(el, out);
    }
}

void constant(ObjectBuilder& b, const char* name, const char* value) {
    b.accessor(
        name, [value](Value, std::span<const Value>) -> Value { return ev::fromUtf8(value); }, nullptr);
}

Value requestSubmit(Value self, std::span<const Value> a) {
    dom::Element* form = formOf(self, "requestSubmit");
    dom::Element* submitter = nullptr;
    if (const Value given = argAt(a, 0); !ev::isUndefined(given) && !ev::isNull(given)) {
        submitter = hostElementOf(given);
        if (dom::buttonKindOf(submitter) != dom::ButtonKind::Submit)
            return ev::throwTypeError("requestSubmit: the submitter is not a submit button");
        if (dom::formOwner(submitter) != form)
            return ev::throwValue(hostMakeDomError("NotFoundError", "requestSubmit: the submitter is not the form's"));
    }
    engine::requestFormSubmit(form, submitter);
    return ev::undefined();
}

}  // namespace

void decorateFormOwner(ObjectBuilder& b) {
    b.accessor(
        "form",
        [](Value self, std::span<const Value>) -> Value {
            dom::Element* el = hostElementOf(self);
            return hostElementValue(el ? ownerOf(el) : nullptr);
        },
        nullptr);
}

void decorateFormProto(ObjectBuilder& b) {
    // Live, and the same object every time.
    b.accessor(
        "elements",
        [](Value self, std::span<const Value>) -> Value {
            HostNodeState* st = hostNodeStateOfValue(self);
            if (!st || !st->el) return ev::undefined();
            return hostCachedMember(st, "elements", [st]() -> Value {
                return makeLiveCollection([ref = StateRef(st)] { return listedElementsOf(ref->el); },
                                          CollectionKind::FormControls);
            });
        },
        nullptr);
    b.accessor(
        "length",
        [](Value self, std::span<const Value>) -> Value {
            return ev::fromDouble(static_cast<double>(listedElementsOf(formOf(self, "length")).size()));
        },
        nullptr);
    // No validation, and no submit event.
    b.def("submit", 0, [](Value self, std::span<const Value>) -> Value {
        submitForm(formOf(self, "submit"), nullptr);
        return ev::undefined();
    });
    b.def("requestSubmit", 0, requestSubmit);
    b.def("reset", 0, [](Value self, std::span<const Value>) -> Value {
        engine::resetForm(formOf(self, "reset"));
        runCustomElementReactions();
        return ev::undefined();
    });
    for (const char* name : {"checkValidity", "reportValidity"}) {
        b.def(name, 0, [name](Value self, std::span<const Value>) -> Value {
            return ev::fromBool(engine::checkFormValidity(formOf(self, name)));
        });
    }
}

void decorateFieldsetProto(ObjectBuilder& b) {
    decorateFormOwner(b);
    decorateValidity(b);
    constant(b, "type", "fieldset");
    b.accessor(
        "elements",
        [](Value self, std::span<const Value>) -> Value {
            HostNodeState* st = hostNodeStateOfValue(self);
            if (!st || !st->el) return ev::undefined();
            return hostCachedMember(st, "elements", [st]() -> Value {
                return makeLiveCollection([ref = StateRef(st)] {
                    std::vector<dom::Element*> out;
                    if (ref->el) collectListed(ref->el, out);
                    return out;
                });
            });
        },
        nullptr);
}

void decorateLabelProto(ObjectBuilder& b) {
    decorateFormOwner(b);
    b.accessor(
        "control",
        [](Value self, std::span<const Value>) -> Value {
            dom::Element* el = hostElementOf(self);
            return hostElementValue(el ? layout::findLabeledControl(el) : nullptr);
        },
        nullptr);
}

void decorateOutputProto(ObjectBuilder& b) {
    decorateLabels(b);
    decorateFormOwner(b);
    decorateValidity(b);
    constant(b, "type", "output");
    b.accessor(
        "defaultValue",
        [](Value self, std::span<const Value>) -> Value {
            dom::Element* el = hostElementOf(self);
            return el ? ev::fromUtf8(dom::outputDefault(el)) : ev::undefined();
        },
        [](Value self, std::span<const Value> a) -> Value {
            const std::string text = hostDomString(argAt(a, 0));
            if (dom::Element* el = hostElementOf(self)) dom::setOutputDefault(el, text);
            return ev::undefined();
        });
}

void decorateButtonProto(ObjectBuilder& b) {
    decorateLabels(b);
    decorateFormOwner(b);
    decorateValidity(b);
    // What a press does, which its type attribute alone does not say.
    b.accessor(
        "type",
        [](Value self, std::span<const Value>) -> Value {
            const dom::ButtonKind kind = dom::buttonKindOf(hostElementOf(self));
            return ev::fromUtf8(kind == dom::ButtonKind::Reset    ? "reset"
                                : kind == dom::ButtonKind::Button ? "button"
                                                                  : "submit");
        },
        [](Value self, std::span<const Value> a) -> Value {
            const std::string type = hostDomString(argAt(a, 0));
            if (dom::Element* el = hostElementOf(self)) el->setAttribute("type", type);
            return ev::undefined();
        });
    b.accessor(
        "command",
        [](Value self, std::span<const Value>) -> Value { return ev::fromUtf8(buttonCommand(hostElementOf(self))); },
        [](Value self, std::span<const Value> a) -> Value {
            const ev::Persistent receiver(self);
            const std::string command = hostDomString(argAt(a, 0));
            if (dom::Element* el = hostElementOf(receiver.get())) writeReflected(el, "command", command);
            return ev::undefined();
        });
    decorateAttrElement(b, "commandForElement", "commandfor");
    decorateAttrElement(b, "popoverTargetElement", "popovertarget");
    decorateAttrElement(b, "interestForElement", "interestfor");
}

void decorateListedProto(ObjectBuilder& b) {
    decorateFormOwner(b);
    decorateValidity(b);
}

}  // namespace bro::bronze_host
