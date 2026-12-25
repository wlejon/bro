// CSS.registerProperty(): a custom property with a syntax, an initial value and
// whether it inherits, for the running document (CSS Properties and Values 1).

#include "bronze_host/host_builder.h"
#include "bronze_host/host_globals_internal.h"
#include "bronze_host/host_values.h"
#include "bronze_host/host_web_globals.h"

#include "css/custom_rules.h"
#include "dom/document.h"

#include <span>
#include <string>

namespace bro::bronze_host {

void defineRegisterProperty(ObjectBuilder& css) {
    css.def("registerProperty", 1, [](Value, std::span<const Value> a) -> Value {
        if (a.empty() || !ev::isObject(a[0])) return ev::throwTypeError("CSS.registerProperty: a definition is required");
        ev::Persistent def(a[0]);
        const auto text = [&](const char* key, std::string& out) {
            const Value v = ev::getProperty(def.get(), key);
            if (v.isUndefined()) return false;
            out = hostDomString(v);
            return true;
        };
        htmlayout::css::PropertyRule rule;
        if (!text("name", rule.name)) return ev::throwTypeError("CSS.registerProperty: name is required");
        const Value inherits = ev::getProperty(def.get(), "inherits");
        if (inherits.isUndefined()) return ev::throwTypeError("CSS.registerProperty: inherits is required");
        rule.inherits = ev::toBool(inherits);
        if (!text("syntax", rule.syntax)) rule.syntax = "*";
        rule.hasInitialValue = text("initialValue", rule.initialValue);
        dom::Document* doc = currentHostDocument();
        if (!doc) return ev::undefined();
        if (doc->cascade().isRegisteredByScript(rule.name))
            return ev::throwValue(hostMakeDomError("InvalidModificationError", rule.name + " is registered already"));
        if (!doc->registerCustomProperty(rule))
            return ev::throwValue(hostMakeDomError("SyntaxError", "CSS.registerProperty: the name, the syntax or the initial value of " +
                                                                      rule.name + " is not valid"));
        return ev::undefined();
    });
}

}  // namespace bro::bronze_host
