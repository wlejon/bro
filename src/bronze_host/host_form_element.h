#pragma once

// The members of a form and of the elements that belong to one
// (host_form_element.cpp), each for its interface's prototype.

#include "bronze_host/host_class.h"

namespace bro::bronze_host {

void decorateFormProto(ObjectBuilder& b);
void decorateFieldsetProto(ObjectBuilder& b);
void decorateLabelProto(ObjectBuilder& b);
void decorateOutputProto(ObjectBuilder& b);
void decorateButtonProto(ObjectBuilder& b);

/// `form` alone: a legend's and an option's.
void decorateFormOwner(ObjectBuilder& b);
/// `form` and constraint validation: an input's, a select's, a textarea's, an object's.
void decorateListedProto(ObjectBuilder& b);

}  // namespace bro::bronze_host
