#pragma once

// IDL attributes that reflect a content attribute (HTML §2.6.1), from one
// table: host_reflect.cpp has a row for each, by interface.

#include "bronze_host/host_class.h"

#include <string>
#include <string_view>

namespace bro::dom { class Element; }

namespace bro::bronze_host {

// Puts `interfaceName`'s rows on its prototype. Once per realm, after the
// interface's own decorator, which leaves out what the table has.
void installReflection(std::string_view interfaceName, Value proto);

// An attribute written or removed by a script: the DOM, then a custom
// element's attributeChangedCallback.
void writeReflected(dom::Element* el, const std::string& name, const std::string& value);
void removeReflected(dom::Element* el, const std::string& name);

// The attribute as a floating-point number (HTML's rules for parsing one);
// false without it, or when it is not one.
bool attributeNumber(const dom::Element* el, const char* attr, double& out);

// WebIDL's `double` from any value: an object goes through valueOf() and
// toString(), and what those throw is thrown.
double hostNumber(Value v);

}  // namespace bro::bronze_host
