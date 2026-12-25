#pragma once

// The IDL attributes that name another element where the content attribute
// holds its id (HTML 2.6.1 "reflecting content attributes in IDL attributes",
// Element? and FrozenArray<Element>?): commandForElement, popoverTargetElement,
// ariaActiveDescendantElement, ariaLabelledByElements and the like.

#include "bronze_host/host_builder.h"

namespace bro::dom { class Element; }

namespace bro::bronze_host {

/// The element `attr` of `el` names: the one script set, while the two are in
/// trees that can see each other, else the one with that id. Null for none.
dom::Element* attrElement(dom::Element* el, const char* attr);

/// The accessor `idl` for it. Both names must outlive the prototype.
void decorateAttrElement(ObjectBuilder& b, const char* idl, const char* attr);

/// ARIAMixin's element attributes, for Element's prototype.
void decorateAriaElements(ObjectBuilder& b);

}  // namespace bro::bronze_host
