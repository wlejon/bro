// The app realm's host globals as installed, put back at a reload
// (host_global_sync.h). A page's own writes to them need nothing from here:
// bronze reads a name the page replaced from the global object
// (host_global_kinds.h).

#include "bronze_host/host_global_sync.h"

#include "bronze_host/host_class.h"
#include "bronze_host/host_global_kinds.h"
#include "bronze_host/host_js_modules.h"

#include <unordered_map>

namespace bro::bronze_host {

namespace {

// The app realm's host globals as installed, but its accessors, whose
// functions stay on the global object: what a reload registers again.
std::unordered_map<std::string, ev::Persistent>& baselineValues() {
    static auto* m = new std::unordered_map<std::string, ev::Persistent>();
    return *m;
}

}  // namespace

void snapshotBaselineHostGlobals() {
    auto& bv = baselineValues();
    bv.clear();
    for (const std::string& key : ev::hostGlobalNames()) {
        if (isDeferredName(key.c_str())) continue;
        if (isHostGlobalAccessor(key)) continue;
        ev::GlobalValue gv = ev::globalValue(key);
        if (gv.found) bv[key].set(gv.value);
    }
}

void restoreBaselineHostGlobals() {
    // Registering again also clears the mark of a name the page overrode.
    for (auto& [key, value] : baselineValues()) registerHostGlobal(key.c_str(), value.get(), hostGlobalKind(key));
}

}  // namespace bro::bronze_host
