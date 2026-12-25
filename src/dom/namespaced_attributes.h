#pragma once

// Attributes in a namespace (DOM 4.9).
//
// Element::attributes() has the attributes without a namespace, and those
// whose name says theirs: `xlink:href`, `xml:lang`, `xmlns` and `xmlns:p`, as
// the parsers leave them. Any other (setAttributeNS('urn:x', 'style', v)) is
// kept here, beside them, so nothing in the engine that asks for `style` or
// `src` takes it for the attribute of that name.

#include <cstddef>
#include <string>
#include <vector>

namespace bro::dom {

class Element;

struct NamespacedAttribute {
    std::string ns;
    std::string name;  // qualified
    std::string value;
    size_t before = 0;  // how many of the element's attributes() come before it
};

struct NamespacedAttributes {
    std::vector<NamespacedAttribute> list;  // in the element's order
};

// One attribute of an element, of either kind.
struct AttributeEntry {
    std::string ns;  // "" for none
    std::string name;
    std::string value;
};

// The namespace the name of an attribute in attributes() says, "" for none.
std::string impliedAttributeNamespace(const std::string& name);
// The local name: all of the name for an attribute without a namespace.
std::string attributeLocalName(const std::string& ns, const std::string& name);

// Every attribute in order, `style` last of those in attributes().
std::vector<AttributeEntry> allAttributes(const Element* el);

// The attribute kept here which getAttribute(name) means: null when there is
// none, or when one of attributes() with that name comes first.
NamespacedAttribute* firstNamespacedAttribute(const Element* el, const std::string& name);
NamespacedAttribute* findNamespacedAttribute(const Element* el, const std::string& ns, const std::string& local);

// Sets or appends (ns, local name of `name`). One that is there keeps its
// prefix, unless `rename`. For an `ns` that `name` does not imply.
void setNamespacedAttribute(Element* el, const std::string& ns, const std::string& name, const std::string& value,
                            bool rename = false);
bool removeNamespacedAttribute(Element* el, const std::string& ns, const std::string& local);
void copyNamespacedAttributes(const Element* from, Element* to);

// The attribute at `index` of attributes() is gone.
void noteAttributeErased(Element* el, size_t index);

}  // namespace bro::dom
