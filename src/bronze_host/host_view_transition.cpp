// `__bro_view_transition`: the host half of js/view_transition.js, over the
// engine's transitions (engine/view_transitions.h):
//
//   available()               whether this realm's document is the window's page
//   start(id, types)          a transition, under a number the module gives it
//   updateDone(id, ok)        its callback is done with, or failed
//   skip(id, error, message)
//   setTypes(id, types)
//   hold(id, on)              it stays after its animations while on
//   onEvent(fn)               fn(kind, id, error, message): 'update' (run the
//                             callback), 'ready', 'skipped', 'finished'

#include "bronze_host/host_brokit.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_compartment.h"
#include "bronze_host/host_js_modules.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_values.h"

#include "engine/engine.h"
#include "engine/view_transitions.h"

#include <cstdint>
#include <span>
#include <string>
#include <utility>
#include <vector>

extern "C" void bro_view_transition_main();

namespace bro::bronze_host {

namespace {

// The app realm's onEvent function. Never freed, as every root of this layer.
ev::Persistent& listener() {
    static auto* p = new ev::Persistent();
    return *p;
}

// Calls of the module's into the engine now running. What the engine tells it
// meanwhile settles promises whose reactions wait for that code to end.
int g_calls = 0;

struct Calling {
    Calling() { ++g_calls; }
    ~Calling() { --g_calls; }
    Calling(const Calling&) = delete;
    Calling& operator=(const Calling&) = delete;
};

void tell(const char* kind, uint64_t id, const std::string& error = {}, const std::string& message = {}) {
    {
        CompartmentScope scope(&appCompartment());
        if (!scope.entered() || !ev::isFunction(listener().get())) return;
        const ev::Persistent fn(listener().get());
        const ev::Persistent kindV(ev::fromUtf8(kind));
        const ev::Persistent errorV(ev::fromUtf8(error));
        const ev::Persistent messageV(ev::fromUtf8(message));
        const Value args[4] = {kindV.get(), ev::fromDouble(static_cast<double>(id)), errorV.get(), messageV.get()};
        const ev::CallResult r = ev::call(fn.get(), ev::undefined(), std::span<const Value>(args, 4));
        if (r.thrown) reportBronzeError("startViewTransition", r.value);
    }
    if (g_calls == 0) drainMicrotasksAndLocalFetches();
}

engine::ViewTransitions& transitions(engine::Engine& eng) {
    if (engine::ViewTransitions* made = eng.existingViewTransitions()) return *made;
    engine::ViewTransitions& vt = eng.viewTransitions();
    engine::ViewTransitions::Client client;
    client.callUpdate = [](uint64_t id) { postHostTask([id] { tell("update", id); }); };
    client.ready = [](uint64_t id) { tell("ready", id); };
    client.skipped = [](uint64_t id, const char* error, const std::string& message) { tell("skipped", id, error, message); };
    client.finished = [](uint64_t id) { tell("finished", id); };
    client.callFinish = [](uint64_t id) {
        postHostTask([id] {
            engine::Engine* e = hostEngine();
            if (engine::ViewTransitions* made = e ? e->existingViewTransitions() : nullptr) made->finish(id);
        });
    };
    vt.setClient(std::move(client));
    return vt;
}

uint64_t idAt(std::span<const Value> a) { return u64At(a, 0); }

std::vector<std::string> stringsAt(std::span<const Value> a, size_t i) {
    std::vector<std::string> out;
    if (!ev::isObject(argAt(a, i))) return out;
    const ev::Persistent list(argAt(a, i));
    const Value length = ev::getProperty(list.get(), "length");
    uint32_t n = 0;
    if (!ev::isNumber(length) || !lengthWithin(ev::toDouble(length), kMaxHostListLength, n)) return out;
    for (uint32_t k = 0; k < n; ++k) out.push_back(ev::toUtf8(ev::getElement(list.get(), k)));
    return out;
}

}  // namespace

void installViewTransitionModule() {
    ObjectBuilder b;
    b.def("available", 0, [](Value, std::span<const Value>) -> Value {
        engine::Engine* e = hostEngine();
        return ev::fromBool(e && e->document() && currentCompartment() == &appCompartment());
    });
    b.def("start", 2, [](Value, std::span<const Value> a) -> Value {
        const Calling calling;
        const uint64_t id = idAt(a);
        std::vector<std::string> types = stringsAt(a, 1);
        if (engine::Engine* e = hostEngine()) transitions(*e).start(id, std::move(types));
        return ev::undefined();
    });
    b.def("updateDone", 2, [](Value, std::span<const Value> a) -> Value {
        const Calling calling;
        engine::Engine* e = hostEngine();
        if (engine::ViewTransitions* vt = e ? e->existingViewTransitions() : nullptr) vt->updateDone(idAt(a), boolAt(a, 1));
        return ev::undefined();
    });
    b.def("skip", 3, [](Value, std::span<const Value> a) -> Value {
        const Calling calling;
        const uint64_t id = idAt(a);
        const std::string error = ev::toUtf8(argAt(a, 1));
        const std::string message = ev::toUtf8(argAt(a, 2));
        engine::Engine* e = hostEngine();
        if (engine::ViewTransitions* vt = e ? e->existingViewTransitions() : nullptr) vt->skip(id, error.c_str(), message);
        return ev::undefined();
    });
    b.def("setTypes", 2, [](Value, std::span<const Value> a) -> Value {
        const uint64_t id = idAt(a);
        std::vector<std::string> types = stringsAt(a, 1);
        engine::Engine* e = hostEngine();
        if (engine::ViewTransitions* vt = e ? e->existingViewTransitions() : nullptr) vt->setTypes(id, std::move(types));
        return ev::undefined();
    });
    b.def("hold", 2, [](Value, std::span<const Value> a) -> Value {
        engine::Engine* e = hostEngine();
        if (engine::ViewTransitions* vt = e ? e->existingViewTransitions() : nullptr) vt->hold(idAt(a), boolAt(a, 1));
        return ev::undefined();
    });
    b.def("onEvent", 1, [](Value, std::span<const Value> a) -> Value {
        if (currentCompartment() == &appCompartment()) listener().set(argAt(a, 0));
        return ev::undefined();
    });
    ev::registerGlobal("__bro_view_transition", b.get());
    ev::runEntry(bro_view_transition_main);
    adoptGlobalProperty("ViewTransition");
    adoptGlobalProperty("ViewTransitionTypeSet");
}

}  // namespace bro::bronze_host
