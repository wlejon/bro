// bro.eye.style: where an element's value of a CSS property comes from.
#include "bronze_host/host_access.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_eye_creative.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_values.h"

#include "css/check.h"
#include "css/properties.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/style_proxy.h"
#include "engine/engine.h"
#include "layout/computed_style.h"

#include <span>
#include <string>
#include <vector>

namespace bro::bronze_host::eye_detail {
namespace {

using htmlayout::css::ExplainedDeclaration;

Value text(const std::string& s) { return s.empty() ? ev::null() : ev::fromUtf8(s); }

Value originName(const ExplainedDeclaration& d) {
    using htmlayout::css::Origin;
    if (d.from == ExplainedDeclaration::From::Inline) return ev::fromUtf8("style attribute");
    if (d.from == ExplainedDeclaration::From::Attribute) return ev::fromUtf8("attribute");
    return ev::fromUtf8(d.origin == Origin::Author ? "page" : d.origin == Origin::User ? "viewer" : "bro");
}

Value declarationValue(const ExplainedDeclaration& d, bool beaten) {
    ObjectBuilder o;
    o.set("property", ev::fromUtf8(d.property));
    o.set("value", ev::fromUtf8(d.value));
    o.set("gives", ev::fromUtf8(d.gives));
    o.set("important", ev::fromBool(d.important));
    o.set("selector", text(d.selector));
    const uint32_t s = d.specificity;
    const double parts[] = {double(s >> 16), double((s >> 8) & 0xff), double(s & 0xff)};
    o.set("specificity", d.from == ExplainedDeclaration::From::Rule ? hostArrayOf(3, [&](size_t i) { return ev::fromDouble(parts[i]); }) : ev::null());
    o.set("layer", text(d.layer));
    o.set("origin", originName(d));
    o.set("file", text(d.file));
    o.set("line", d.file.empty() || d.line == 0 ? ev::null() : ev::fromDouble(d.line));
    if (beaten) o.set("lost", ev::fromUtf8(d.lost));
    return o.build();
}

// "marginLeft" and "margin-left" are both "margin-left".
std::string cssName(const std::string& name) {
    if (name.starts_with("--")) return name;
    if (name == "cssFloat") return "float";
    std::string s = dom::StyleProxy::camelToKebab(name);
    return s.starts_with("webkit-") ? "-" + s : s;
}

}  // namespace

Value jsEyeStyle(Value, std::span<const Value> a) {
    engine::Engine* engine = hostEngine();
    if (!engine) return ev::throwError("bro.eye.style is unavailable in Worker realms");
    dom::Element* element = a.empty() ? nullptr : hostElementOf(a[0]);
    if (!element || a.size() < 2 || !ev::isString(a[1]))
        return ev::throwTypeError("bro.eye.style(element, property): an element and the name of a CSS property");
    dom::Document* doc = element->document();
    dom::Element* top = element;
    while (doc) {
        dom::Element* up = doc->styleParentOf(top);
        if (!up) break;
        top = up;
    }
    if (!doc || top != doc->documentElement()) return ev::throwError("bro.eye.style: the element is in no document, so it has no style");

    std::string property = cssName(ev::toUtf8(a[1]));
    const bool custom = property.starts_with("--");
    if (!custom && !htmlayout::css::isReadProperty(property)) {
        const std::string near = htmlayout::css::nearestDeclaration(property, "");
        return ev::throwError("bro.eye.style: bro has no CSS property '" + property + "'" +
                              (near.empty() ? "" : "; is it '" + near + "'?"));
    }
    if (property == "all") return ev::throwError("bro.eye.style: 'all' is every property; ask of one");
    if (!custom && htmlayout::css::isShorthandProperty(property)) {
        const auto longhands = htmlayout::css::expandShorthand(property, "unset");
        if (longhands.size() != 1) {
            std::string names;
            for (const auto& l : longhands)
                if (l.property != property) names += (names.empty() ? "" : ", ") + l.property;
            if (!names.empty())
                return ev::throwError("bro.eye.style: '" + property + "' is short for several; ask of one: " + names);
        } else {
            property = longhands[0].property;
        }
    }

    engine->flushLayoutForRead(doc);
    // Nothing says anything of an inherited property here: it is as its parent
    // has it, so what says it there, or further up.
    const bool inherits = custom || htmlayout::css::isInherited(property);
    dom::Element* on = element;
    std::vector<ExplainedDeclaration> all = doc->explainStyle(on, property);
    const auto declares = [&] { return !all.empty() && all.front().lost.empty(); };
    std::vector<ExplainedDeclaration> refused;
    while (!declares() && inherits) {
        dom::Element* up = doc->styleParentOf(on);
        if (!up) break;
        if (on == element) refused = std::move(all);
        on = up;
        all = doc->explainStyle(on, property);
    }
    const bool found = declares();
    if (!found && on != element) all.clear();

    ObjectBuilder o;
    o.set("property", ev::fromUtf8(property));
    const auto& computed = element->computedStyle();
    const auto own = computed.find(property);
    o.set("computed", ev::fromUtf8(custom ? (own == computed.end() ? std::string() : own->second)
                                          : layout::computedProperty(element, property, engine->textMetrics())));
    o.set("from", ev::fromUtf8(!found ? "initial" : on == element ? "declared" : "inherited"));
    o.set("element", hostElementValue(found ? on : element));
    o.set("winner", found ? declarationValue(all.front(), false) : ev::null());
    if (found) all.erase(all.begin());
    // A refused value of the element's own is why it inherits.
    all.insert(all.begin(), refused.begin(), refused.end());
    o.set("beaten", hostArrayOf(all.size(), [&](size_t i) { return declarationValue(all[i], true); }));
    return o.build();
}

}  // namespace bro::bronze_host::eye_detail
