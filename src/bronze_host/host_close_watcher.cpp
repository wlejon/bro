#include "bronze_host/host_close_watcher.h"

#include "bronze_host/host_builder.h"
#include "bronze_host/host_compartment.h"
#include "bronze_host/host_globals_internal.h"
#include "bronze_host/host_js_modules.h"
#include "bronze_host/host_realm_link.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_values.h"
#include "dom/document.h"
#include "dom/element.h"

#include <algorithm>
#include <memory>
#include <span>
#include <utility>
#include <vector>

extern "C" void bro_close_watcher_main();

namespace bro::bronze_host {

namespace {

constexpr const char* kHook = "closeWatcher";

struct Watcher {
    uint64_t id = 0;
    const dom::Document* doc = nullptr;   // compared, never read
    std::function<bool()> wants;
    std::function<void()> ask;
    std::vector<uint32_t> below;   // node ids: the top layer when it was made
};

std::vector<Watcher>& watchers() {
    static auto* all = new std::vector<Watcher>();
    return *all;
}

const Watcher* find(uint64_t id) {
    for (const Watcher& w : watchers())
        if (w.id == id) return &w;
    return nullptr;
}

bool newerThanTopLayer(const Watcher& w, const dom::Document* doc) {
    for (const auto& e : doc->topLayer())
        if (std::find(w.below.begin(), w.below.end(), e.element->nodeId()) == w.below.end()) return false;
    return true;
}

// One of the page's: js/close_watcher.js is called with its number.
Value openWatcher(Value, std::span<const Value>) {
    dom::Document* doc = currentHostDocument();
    if (!doc) return ev::fromDouble(0);
    const uint64_t compartment = currentCompartmentId();
    const auto number = std::make_shared<uint64_t>(0);
    const auto alive = [compartment] {
        const Compartment* c = compartmentById(compartment);
        return c && !c->dying;
    };
    *number = addCloseWatcher(doc, alive, [compartment, number] {
        runEntry(compartmentById(compartment), EntryKind::Sync, [number] {
            const Value args[1] = {ev::fromDouble(static_cast<double>(*number))};
            callRealmHook(kHook, args);
        });
    });
    return ev::fromDouble(static_cast<double>(*number));
}

}  // namespace

uint64_t addCloseWatcher(dom::Document* doc, std::function<bool()> wants, std::function<void()> ask) {
    static uint64_t last = 0;
    Watcher w;
    w.id = ++last;
    w.doc = doc;
    w.wants = std::move(wants);
    w.ask = std::move(ask);
    for (const auto& e : doc->topLayer()) w.below.push_back(e.element->nodeId());
    watchers().push_back(std::move(w));
    return last;
}

void removeCloseWatcher(uint64_t id) {
    std::erase_if(watchers(), [id](const Watcher& w) { return w.id == id; });
}

bool hasCloseWatchers(dom::Document* doc) {
    return std::any_of(watchers().begin(), watchers().end(), [doc](const Watcher& w) { return w.doc == doc && w.wants(); });
}

bool askCloseWatchers(dom::Document* doc, bool aheadOfTopLayer) {
    if (!doc) return false;
    std::vector<uint64_t> newest;
    for (auto it = watchers().rbegin(); it != watchers().rend(); ++it)
        if (it->doc == doc) newest.push_back(it->id);
    for (const uint64_t id : newest) {
        const Watcher* w = find(id);
        if (!w || !w->wants()) continue;
        if (aheadOfTopLayer && !newerThanTopLayer(*w, doc)) return false;
        const std::function<void()> ask = w->ask;   // it may remove itself
        ask();
        return true;
    }
    return false;
}

void clearCloseWatchers() { watchers().clear(); }

void installCloseWatcherModule() {
    const ev::Persistent global(ev::globalValue("globalThis").value);
    ObjectBuilder native;
    native.def("on", 1, [](Value, std::span<const Value> a) -> Value {
        setRealmHook(kHook, argAt(a, 0));
        return ev::undefined();
    });
    native.def("open", 0, openWatcher);
    native.def("close", 1, [](Value, std::span<const Value> a) -> Value {
        removeCloseWatcher(static_cast<uint64_t>(ev::toDouble(argAt(a, 0))));
        return ev::undefined();
    });
    ev::setProperty(global.get(), "__bro_close_watcher", native.get());
    ev::runEntry(bro_close_watcher_main);
    ev::deleteProperty(global.get(), "__bro_close_watcher");
    adoptGlobalProperty("CloseWatcher");
}

}  // namespace bro::bronze_host
