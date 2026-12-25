#pragma once

// The names DOM takes (DOM 1.4): what createElement(NS), createAttribute(NS)
// and setAttribute(NS) refuse, and a qualified name taken apart.

#include <string>

namespace bro::bronze_host {

bool isValidElementLocalName(const std::string& name);
bool isValidAttributeLocalName(const std::string& name);

struct QualifiedName {
    std::string prefix;  // "" for none
    std::string local;
};

enum class NameContext { Element, Attribute };

// DOM's "validate and extract" of `name` in `ns` ("" for none). Throws an
// InvalidCharacterError or a NamespaceError.
QualifiedName validateQualifiedName(const std::string& ns, const std::string& name, NameContext context);

}  // namespace bro::bronze_host
