// The `pattern` attribute's match, which constraint validation
// (layout::form_validation) asks for: the one part of it that needs a realm,
// since the attribute is an ECMAScript RegExp and not std::regex's. An email
// address's domain is made ASCII by the URL parser's own conversion.

#include "bronze_host/host_element.h"
#include "bronze_host/host_values.h"

#include "api/idna.h"  // brokit::api::domainToAscii
#include "layout/control_value.h"
#include "layout/form_validation.h"

#include <string>

namespace bro::bronze_host {

namespace {

Value compile(const std::string& source, const char* flags) {
    const ev::GlobalValue ctor = ev::globalValue("RegExp");
    if (!ctor.found || !ev::isFunction(ctor.value)) return ev::undefined();
    const ev::Persistent ctorP(ctor.value), sourceP(ev::fromUtf8(source)), flagsP(ev::fromUtf8(flags));
    const Value args[2] = {sourceP.get(), flagsP.get()};
    const ev::CallResult r = ev::construct(ctorP.get(), std::span<const Value>(args, 2));
    return r.thrown || !ev::isObject(r.value) ? ev::undefined() : r.value;
}

// The pattern is compiled with the `v` flag, by itself first: "a)(b" is no
// pattern, though it is one inside `^(?:` and `)$`. One that does not compile
// asks nothing of the value.
bool testPatternWithRegExp(const std::string& pattern, const std::string& value) {
    if (ev::isUndefined(compile(pattern, "v"))) return true;
    const ev::Persistent re(compile("^(?:" + pattern + ")$", "v"));
    if (!ev::isObject(re.get())) return true;
    const ev::Persistent test(ev::getProperty(re.get(), "test"));
    if (!ev::isFunction(test.get())) return true;
    const Value arg = ev::fromUtf8(value);
    const ev::CallResult r = ev::call(test.get(), re.get(), std::span<const Value>(&arg, 1));
    return r.thrown || ev::toBool(r.value);
}

}  // namespace

void installHostPatternTester() {
    layout::setDefaultPatternTester(&testPatternWithRegExp);
    layout::setDomainToAscii(&brokit::api::domainToAscii);
}

}  // namespace bro::bronze_host
