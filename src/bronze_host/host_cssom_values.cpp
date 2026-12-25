// What the CSSOM's JavaScript (js/cssom_style.js, js/cssom_rules.js) asks
// htmlayout about the texts it reads, on `__bro_cssom`:
//
//   selectorText(text, nested, relative, namespaces)
//                             the selector list as the CSSOM writes it, or null
//                             when it is none; `namespaces` is [prefix, uri, ...]
//                             with '' for the default one
//   declaration(name, value)  the value as it is kept, or null when there is no
//                             such property or it cannot take the value
//   canonical(name, value)    the value as it is kept, unchecked (a descriptor)
//   expand(name, value)       [longhand, value, ...] of a shorthand

#include "bronze_host/host_builder.h"
#include "bronze_host/host_cssom_values.h"

#include "css/canonical_value.h"
#include "css/check.h"
#include "css/properties.h"
#include "css/selector.h"

#include <cstdint>
#include <span>
#include <string>
#include <utility>

namespace bro::bronze_host {

namespace css = htmlayout::css;

namespace {

css::SelectorNamespaces namespacesAt(std::span<const Value> a, size_t index) {
    css::SelectorNamespaces out;
    const Value list = argAt(a, index);
    if (!ev::isObject(list)) return out;
    const ev::Persistent root(list);
    const uint32_t n = static_cast<uint32_t>(ev::toDouble(ev::getProperty(root.get(), "length")));
    for (uint32_t i = 0; i + 1 < n; i += 2) {
        std::string prefix = ev::toUtf8(ev::getElement(root.get(), i));
        std::string uri = ev::toUtf8(ev::getElement(root.get(), i + 1));
        if (prefix.empty()) {
            out.hasDefault = true;
            out.defaultUri = std::move(uri);
        } else {
            out.prefixes.emplace_back(std::move(prefix), std::move(uri));
        }
    }
    return out;
}

}  // namespace

void defineCssomValueHooks(ObjectBuilder& b) {
    b.def("selectorText", 4, [](Value, std::span<const Value> a) -> Value {
        const std::string text = ev::toUtf8(argAt(a, 0));
        const bool nested = boolAt(a, 1), relative = boolAt(a, 2);
        const css::SelectorNamespaces namespaces = namespacesAt(a, 3);
        std::string out;
        if (!css::canonicalSelectorList(text, out, &namespaces, nested, relative)) return ev::null();
        return ev::fromUtf8(out);
    });
    b.def("declaration", 2, [](Value, std::span<const Value> a) -> Value {
        const std::string name = ev::toUtf8(argAt(a, 0));
        const std::string value = ev::toUtf8(argAt(a, 1));
        if (css::checkDeclaration(name, value) != css::DeclarationProblem::None) return ev::null();
        return ev::fromUtf8(css::canonicalValue(name, value));
    });
    b.def("canonical", 2, [](Value, std::span<const Value> a) -> Value {
        const std::string name = ev::toUtf8(argAt(a, 0));
        return ev::fromUtf8(css::canonicalValue(name, ev::toUtf8(argAt(a, 1))));
    });
    b.def("expand", 2, [](Value, std::span<const Value> a) -> Value {
        const std::string name = ev::toUtf8(argAt(a, 0));
        const std::string value = ev::toUtf8(argAt(a, 1));
        ev::ArrayBuilder out;
        if (css::isShorthandProperty(name)) {
            for (const css::ExpandedDecl& d : css::expandShorthand(name, value)) {
                out.push(ev::fromUtf8(d.property));
                out.push(ev::fromUtf8(d.value));
            }
        }
        return out.build();
    });
}

}  // namespace bro::bronze_host
