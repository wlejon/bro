#include "bronze_host/host_navigation.h"

#include "bronze_host/host_compartment.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_events.h"
#include "bronze_host/host_globals_internal.h"
#include "bronze_host/host_js_modules.h"
#include "bronze_host/host_realm_link.h"
#include "bronze_host/host_values.h"
#include "dom/document.h"
#include "dom/element.h"

#include <span>

extern "C" void bro_navigation_main();

namespace bro::bronze_host {

namespace {

constexpr const char* kHook = "navigation";

// What the module's own document is: the realm's.
dom::Document* here() { return compartmentDocument(currentCompartmentId()); }

// {entries: [{key, id, url}], index}
Value historyValue(Value, std::span<const Value>) {
    const DocumentHistory h = documentHistory(here());
    ObjectBuilder out;
    out.set("entries", hostArrayOf(h.entries.size(), [&h](size_t i) {
        ObjectBuilder entry;
        entry.set("key", ev::fromDouble(static_cast<double>(h.entries[i].serial)));
        entry.set("id", ev::fromDouble(static_cast<double>(h.entries[i].id)));
        entry.set("url", ev::fromUtf8(h.entries[i].url));
        entry.set("sameDocument", ev::fromBool(h.entries[i].sameDocument));
        return entry.get();
    }));
    out.set("index", ev::fromDouble(static_cast<double>(h.index)));
    return out.get();
}

}  // namespace

NavigationAnswer askNavigation(dom::Document* doc, const NavigationAsk& ask) {
    if (!doc) return NavigationAnswer::Go;
    CompartmentScope scope(doc);
    if (!scope.entered() || !hasRealmHook(kHook)) return NavigationAnswer::Go;
    ObjectBuilder what;
    what.set("type", ev::fromUtf8(ask.type));
    what.set("url", ev::fromUtf8(ask.url));
    what.set("sameDocument", ev::fromBool(ask.sameDocument));
    what.set("hashChange", ev::fromBool(ask.hashChange));
    what.set("userInitiated", ev::fromBool(ask.userInitiated));
    what.set("index", ev::fromDouble(ask.index));
    what.set("source", hostElementValue(ask.source));
    what.set("answer", ev::fromDouble(1));
    const ev::Persistent asked(what.get());
    const ev::Persistent word(ev::fromUtf8("ask"));
    const Value args[2] = {word.get(), asked.get()};
    callRealmHook(kHook, args);
    const int answer = static_cast<int>(ev::toDouble(ev::getProperty(asked.get(), "answer")));
    return answer == 0 ? NavigationAnswer::Stop : answer == 2 ? NavigationAnswer::Intercepted : NavigationAnswer::Go;
}

void navigationCommitted(dom::Document* doc, const char* type) {
    if (!doc) return;
    CompartmentScope scope(doc);
    if (!scope.entered() || !hasRealmHook(kHook)) return;
    const ev::Persistent word(ev::fromUtf8("committed")), typeV(ev::fromUtf8(type));
    const Value args[2] = {word.get(), typeV.get()};
    callRealmHook(kHook, args);
}

void installNavigationModule() {
    const ev::Persistent global(ev::globalValue("globalThis").value);
    ObjectBuilder native;
    native.def("on", 1, [](Value, std::span<const Value> a) -> Value {
        setRealmHook(kHook, argAt(a, 0));
        return ev::undefined();
    });
    native.def("history", 0, historyValue);
    native.def("navigate", 2, [](Value, std::span<const Value> a) -> Value {
        const std::string url = hostDomString(argAt(a, 0));
        navigateFromScript(here(), url, boolAt(a, 1));
        return ev::undefined();
    });
    native.def("reload", 0, [](Value, std::span<const Value>) -> Value {
        reloadFromScript(here());
        return ev::undefined();
    });
    native.def("go", 1, [](Value, std::span<const Value> a) -> Value {
        traverseDocumentHistory(here(), i32At(a, 0));
        return ev::undefined();
    });
    ev::setProperty(global.get(), "__bro_navigation", native.get());
    ev::runEntry(bro_navigation_main);
    ev::deleteProperty(global.get(), "__bro_navigation");
    for (const char* name : kNavigationGlobals) adoptGlobalProperty(name);
}

}  // namespace bro::bronze_host
