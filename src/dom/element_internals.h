#pragma once

// What element.attachInternals() keeps on the element: the custom states
// :state() matches, the ARIA semantics the element has without attributes,
// and, for a form-associated custom element, the validity its class set.
// Element::internals() is null on every element that has none.

#include "dom/node_handle.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace bro::dom {

class Element;

struct ElementInternalsData {
    bool attached = false;        // attachInternals() has been called
    bool formAssociated = false;  // the class says `static formAssociated = true`

    // setValidity(): bits in layout::ValidityReport's member order.
    uint32_t validityBits = 0;
    std::string validationMessage;

    std::vector<std::string> states;
    // By attribute name: "role", "aria-label", ...
    std::vector<std::pair<std::string, std::string>> aria;
    std::vector<ElementHandle> labelledBy;

    // What formAssociatedCallback and formDisabledCallback last said.
    ElementHandle toldForm;
    bool toldDisabled = false;
};

/// A custom element that takes part in forms as a control does, which it does
/// once its class has made it one: not during an upgrade's constructor.
bool isFormAssociatedCustom(const Element* el);

/// Whether a form control is disabled: by its own attribute, or by a
/// <fieldset disabled> around it (outside that fieldset's first <legend>).
bool isDisabledControl(const Element* el);

/// Puts a state in, or takes it out, and restyles what :state() decides.
void setCustomState(Element* el, const std::string& name, bool on);
bool hasCustomState(const Element* el, std::string_view name);

/// An ARIA attribute as assistive technology reads it: the element's own, or
/// the default its internals give. Empty for neither.
const std::string& ariaValue(const Element* el, const std::string& name);

}  // namespace bro::dom
