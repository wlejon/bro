#pragma once

// ValidityState and the constraint validation members (host_validity_state.cpp).

#include "bronze_host/host_class.h"

namespace bro::bronze_host {

struct HostNodeState;

/// The interface, once per realm, before any element is made.
void installValidityStateClass();

/// An element's one ValidityState.
Value validityStateOf(HostNodeState* st);

/// willValidate, validity, validationMessage, checkValidity, reportValidity
/// and setCustomValidity, for the prototype of a listed element.
void decorateValidity(ObjectBuilder& b);

}  // namespace bro::bronze_host
