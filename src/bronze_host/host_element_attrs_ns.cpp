// The namespaced attribute methods (DOM 4.9): setAttributeNS, getAttributeNS,
// hasAttributeNS, removeAttributeNS, and what js/attr.js makes Attr nodes of.
//
// An attribute is one of Element::attributes() when it has no namespace or
// its name says it (`xlink:href`), and one of namespacedAttributes()
// otherwise (dom/namespaced_attributes.h). A lookup by (namespace, local
// name) finds it in either, whatever its prefix.

#include "bronze_host/bronze_host.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_custom_elements.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_element_video.h"
#include "bronze_host/host_node.h"
#include "bronze_host/host_qualified_name.h"
#include "bronze_host/host_reflect.h"
#include "bronze_host/host_trusted_types.h"
#include "bronze_host/host_values.h"

#include "dom/element.h"
#include "dom/namespaced_attributes.h"

#include <string>
#include <vector>

namespace bro::bronze_host {

namespace {

dom::Element* receiver(Value self) {
    HostNodeState* st = hostNodeStateOfValue(self);
    if (!st) ev::throwTypeError("Illegal invocation");
    return st->el;
}

// The name in attributes() of (ns, local), or "" for none.
std::string plainName(const dom::Element* el, const std::string& ns, const std::string& local) {
    for (const auto& [name, value] : el->attributes()) {
        (void)value;
        if (name.size() >= local.size() && dom::impliedAttributeNamespace(name) == ns &&
            dom::attributeLocalName(ns, name) == local)
            return name;
    }
    if (ns.empty() && local == "style" && el->hasAttribute("style")) return "style";
    return {};
}

void writePlain(dom::Element* el, const std::string& name, const std::string& value) {
    if (name != "src" || !setMediaSource(el, value)) writeReflected(el, name, value);
}

// Sets (ns, local name of `name`); one that is there keeps its prefix, unless
// `rename`.
void setEntry(dom::Element* el, const std::string& ns, const std::string& name, const std::string& value,
              bool rename) {
    const CustomAttributeNamespace custom(ns);
    const std::string local = dom::attributeLocalName(ns, name);
    const bool implied = dom::impliedAttributeNamespace(name) == ns;
    if (std::string plain = plainName(el, ns, local); !plain.empty()) {
        if (!rename || plain == name) return writePlain(el, plain, value);
        removeReflected(el, plain);
    } else if (dom::findNamespacedAttribute(el, ns, local)) {
        if (!rename || !implied) {
            dom::setNamespacedAttribute(el, ns, name, value, rename);
            return runCustomElementReactions();
        }
        dom::removeNamespacedAttribute(el, ns, local);
    }
    if (implied || ns.empty()) return writePlain(el, name, value);
    dom::setNamespacedAttribute(el, ns, name, value);
    runCustomElementReactions();
}

std::string nsArg(std::span<const Value> a, size_t i) {
    const Value v = argAt(a, i);
    return ev::isNull(v) || ev::isUndefined(v) ? std::string() : hostDomString(v);
}

}  // namespace

void decorateElementNamespacedAttributes(ObjectBuilder& b) {
    b.def("setAttributeNS", 3, [](Value self, std::span<const Value> a) -> Value {
        const ev::Persistent held(self);
        dom::Element* el = receiver(self);
        const std::string ns = nsArg(a, 0);
        const std::string name = hostDomString(argAt(a, 1));
        validateQualifiedName(ns, name, NameContext::Attribute);
        const std::string value = trustedAttributeText(el, ns.empty() ? name : std::string(), argAt(a, 2));
        // (The conversions may have run script.)
        if ((el = receiver(held.get()))) setEntry(el, ns, name, value, false);
        return ev::undefined();
    });
    b.def("getAttributeNS", 2, [](Value self, std::span<const Value> a) -> Value {
        const ev::Persistent held(self);
        const std::string ns = nsArg(a, 0), local = hostDomString(argAt(a, 1));
        const dom::Element* el = receiver(held.get());
        if (!el) return ev::null();
        if (const auto* own = dom::findNamespacedAttribute(el, ns, local)) return ev::fromUtf8(own->value);
        const std::string name = plainName(el, ns, local);
        return name.empty() ? ev::null() : ev::fromUtf8(el->getAttribute(name));
    });
    b.def("hasAttributeNS", 2, [](Value self, std::span<const Value> a) -> Value {
        const ev::Persistent held(self);
        const std::string ns = nsArg(a, 0), local = hostDomString(argAt(a, 1));
        const dom::Element* el = receiver(held.get());
        return ev::fromBool(el && (dom::findNamespacedAttribute(el, ns, local) || !plainName(el, ns, local).empty()));
    });
    b.def("removeAttributeNS", 2, [](Value self, std::span<const Value> a) -> Value {
        const ev::Persistent held(self);
        const std::string ns = nsArg(a, 0), local = hostDomString(argAt(a, 1));
        dom::Element* el = receiver(held.get());
        if (!el) return ev::undefined();
        const CustomAttributeNamespace custom(ns);
        if (dom::removeNamespacedAttribute(el, ns, local)) runCustomElementReactions();
        else if (const std::string name = plainName(el, ns, local); !name.empty()) removeReflected(el, name);
        return ev::undefined();
    });

    // js/attr.js takes these three off the prototype as it loads.
    //
    // [namespace or null, name, namespace or null, name, ...], in order.
    b.def("__attributeEntries", 0, [](Value self, std::span<const Value>) -> Value {
        const dom::Element* el = receiver(self);
        const std::vector<dom::AttributeEntry> all =
            el ? dom::allAttributes(el) : std::vector<dom::AttributeEntry>();
        return hostArrayOf(all.size() * 2, [&all](size_t i) {
            const dom::AttributeEntry& e = all[i / 2];
            if (i % 2) return ev::fromUtf8(e.name);
            return e.ns.empty() ? ev::null() : ev::fromUtf8(e.ns);
        });
    });
    // (namespace, name, value, whether an attribute there takes this prefix)
    b.def("__setAttributeEntry", 4, [](Value self, std::span<const Value> a) -> Value {
        const ev::Persistent held(self);
        const std::string ns = nsArg(a, 0), name = hostDomString(argAt(a, 1)), value = hostDomString(argAt(a, 2));
        const bool rename = boolAt(a, 3);
        if (dom::Element* el = receiver(held.get())) setEntry(el, ns, name, value, rename);
        return ev::undefined();
    });
    // createAttribute's check of (name), and createAttributeNS's of (name, ns).
    b.def("__checkAttributeName", 2, [](Value, std::span<const Value> a) -> Value {
        const std::string name = hostDomString(argAt(a, 0));
        if (!ev::isUndefined(argAt(a, 1))) validateQualifiedName(nsArg(a, 1), name, NameContext::Attribute);
        else if (!isValidAttributeLocalName(name))
            ev::throwValue(hostMakeDomError("InvalidCharacterError", "'" + name + "' is not a valid attribute name."));
        return ev::undefined();
    });
}

}  // namespace bro::bronze_host
