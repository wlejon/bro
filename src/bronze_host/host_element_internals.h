#pragma once

// element.attachInternals() (js/element_internals.js over dom/element_internals.h)
// and what a form-associated custom element is told of its form.

#include <string>

namespace bro::dom {
class Element;
}

namespace bro::bronze_host {

// formAssociatedCallback and formDisabledCallback, when the element's form or
// its being disabled is no longer what they last said. Nothing for any element
// that is not form-associated.
void tellFormState(dom::Element* el);
// An attribute of `el` changed: `form` and `disabled` move the above, and a
// <fieldset>'s `disabled` that of the controls in it.
void noteFormAttribute(dom::Element* el, const std::string& name);
// Something came into or left a tree that may decide the form or the being
// disabled of controls elsewhere: an id, or a <legend>.
void noteDistantFormChange();
// formResetCallback: its form was reset. It runs with the next
// runCustomElementReactions(), or when the script under way returns.
void resetCustomControl(dom::Element* el);

void installElementInternalsModule();

}  // namespace bro::bronze_host
