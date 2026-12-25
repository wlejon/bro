#pragma once

// Trusted Types: what a page may give to innerHTML, a script's src and the
// other places that turn a string into markup or code. A sink reads its
// argument through the functions here, which take the values a policy made
// (js/trusted_types.js), and take nothing else where the page's
//   <meta http-equiv="Content-Security-Policy"
//         content="require-trusted-types-for 'script'">
// asks for that. The policy is read from the document's <head> when the realm
// first reaches a sink or creates a policy.

#include "bronze_host/host_values.h"

#include <cstdint>
#include <string>

namespace bro::dom { class Element; }

namespace bro::bronze_host {

enum class TrustedKind : uint8_t { Html, Script, ScriptUrl };

// The string a sink is to use. `sink` names it for the page's default policy,
// "Element innerHTML". Throws a TypeError for one the page does not allow, and
// whatever the value's toString or the default policy throws.
std::string trustedSinkText(Value value, TrustedKind kind, const char* sink);
// The same, where null means "".
std::string trustedSinkTextOrEmpty(Value value, TrustedKind kind, const char* sink);

// An attribute's new value: a sink for `onclick` and its like, a script's src,
// an iframe's srcdoc, an embed's src and an object's data; else any string.
std::string trustedAttributeText(const dom::Element* el, const std::string& name, Value value);

// Code given as a plain string to eval or Function.
std::string trustedCodeText(const std::string& source, const char* sink);

void installTrustedTypesModule();

}  // namespace bro::bronze_host
