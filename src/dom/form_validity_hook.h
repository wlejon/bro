#pragma once
// Constraint validation belongs to the layer above (layout/form_validation.h),
// which answers for the selectors matched here.

#include "dom/element.h"

namespace bro::dom {

using FormValidityHook = Element::Validity (*)(Element*);
void setFormValidityHook(FormValidityHook hook);

}  // namespace bro::dom
