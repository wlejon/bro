#include "bronze_host/host_permission_status.h"

#include "bronze_host/host_builder.h"
#include "bronze_host/host_compartment.h"
#include "bronze_host/host_confine.h"
#include "bronze_host/host_js_modules.h"
#include "engine/app_permissions.h"

#include <algorithm>
#include <map>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

extern "C" void bro_permission_status_main();

namespace bro::bronze_host {

namespace {

constexpr const char* kHook = "permissionStatus";

// The web's powerful features bro has, and the capability each is behind;
// those behind none are every app's.
struct Feature {
    std::string_view name, capability;
};
constexpr Feature kFeatures[] = {
    {"bluetooth", "bluetooth"},
    {"camera", "camera"},
    {"clipboard-read", ""},
    {"clipboard-write", ""},
    {"display-capture", "screen"},
    {"idle-detection", ""},
    {"microphone", "mic"},
    {"midi", "midi"},
    {"notifications", ""},
    {"persistent-storage", ""},
    {"screen-wake-lock", ""},
};

const char* stateName(engine::GrantState s) {
    switch (s) {
        case engine::GrantState::Granted: return "granted";
        case engine::GrantState::Denied: return "denied";
        case engine::GrantState::Undecided: break;
    }
    return "prompt";
}

std::string statesOf(const engine::AppPermissions& permissions) {
    std::string out;
    for (const Feature& f : kFeatures)
        if (!f.capability.empty()) out += stateName(permissions.state(f.capability))[0];
    return out;
}

struct Watcher {
    RealmLink link;
    std::string states;  // as it last heard
};
std::mutex g_mu;
std::vector<Watcher> g_watchers;
// overridePermissionStatus: name to state, by compartment.
std::map<uint64_t, std::map<std::string, std::string>> g_overrides;

// What a watcher compares; g_mu is held.
std::string statesFor(const engine::AppPermissions& permissions, const RealmLink& link) {
    std::string out = statesOf(permissions);
    if (const auto it = g_overrides.find(link.compartment); link.page && it != g_overrides.end())
        for (const auto& [name, state] : it->second) out += "," + name + "=" + state;
    return out;
}

// (name) -> 'granted' | 'denied' | 'prompt', or undefined for a name bro does
// not know
Value stateCall(Value, std::span<const Value> a) {
    const std::string name = ev::toUtf8(argAt(a, 0));
    if (const RealmLink link = currentRealmLink(); link.page) {
        std::string state;
        {
            std::lock_guard<std::mutex> lock(g_mu);
            if (const auto it = g_overrides.find(link.compartment); it != g_overrides.end())
                if (const auto own = it->second.find(name); own != it->second.end()) state = own->second;
        }
        if (!state.empty()) return ev::fromUtf8(state);
    }
    for (const Feature& f : kFeatures) {
        if (f.name != name) continue;
        if (f.capability.empty()) return ev::fromUtf8("granted");
        // Whatever the app was granted is not a confined Worker's.
        if (threadConfined()) return ev::fromUtf8("denied");
        return ev::fromUtf8(stateName(engine::appPermissions().state(f.capability)));
    }
    return ev::undefined();
}

Value watchCall(Value, std::span<const Value>) {
    if (threadConfined()) return ev::undefined();
    Watcher w{currentRealmLink(), {}};
    std::lock_guard<std::mutex> lock(g_mu);
    w.states = statesFor(engine::appPermissions(), w.link);
    const bool known = std::any_of(g_watchers.begin(), g_watchers.end(),
                                   [&w](const Watcher& o) { return o.link.sameRealm(w.link); });
    if (!known) g_watchers.push_back(std::move(w));
    return ev::undefined();
}

}  // namespace

void checkPermissionStatuses() {
    std::vector<RealmLink> changed;
    {
        std::lock_guard<std::mutex> lock(g_mu);
        for (Watcher& w : g_watchers) {
            // (A worker's are the app's own: host code on its thread has no
            // compartment.)
            const Compartment* c = w.link.page ? compartmentById(w.link.compartment) : nullptr;
            std::string now = statesFor(c && c->permissions ? *c->permissions : engine::processPermissions(), w.link);
            if (now == w.states) continue;
            w.states = std::move(now);
            changed.push_back(w.link);
        }
    }
    for (const RealmLink& link : changed) {
        postToRealm(link, [] {
            const ev::Persistent word(ev::fromUtf8("changed"));
            const Value args[1] = {word.get()};
            callRealmHook(kHook, args);
        });
    }
}

void overridePermissionStatus(uint64_t compartment, const std::string& name, const std::string& state) {
    {
        std::lock_guard<std::mutex> lock(g_mu);
        std::map<std::string, std::string>& own = g_overrides[compartment];
        const auto had = own.find(name);
        if (state == (had == own.end() ? std::string() : had->second)) {
            if (own.empty()) g_overrides.erase(compartment);
            return;
        }
        if (state.empty()) own.erase(had);
        else own[name] = state;
        if (own.empty()) g_overrides.erase(compartment);
    }
    checkPermissionStatuses();
}

void forgetRealmPermissionStatuses(const RealmLink& link) {
    std::lock_guard<std::mutex> lock(g_mu);
    std::erase_if(g_watchers, [&link](const Watcher& w) { return w.link.sameRealm(link); });
}

void installPermissionStatusModule() {
    const ev::Persistent global(ev::globalValue("globalThis").value);
    ObjectBuilder native;
    native.def("on", 1, [](Value, std::span<const Value> a) -> Value {
        setRealmHook(kHook, argAt(a, 0));
        return ev::undefined();
    });
    native.def("state", 1, stateCall);
    native.def("watch", 0, watchCall);
    ev::setProperty(global.get(), "__bro_permission_status", native.get());
    ev::runEntry(bro_permission_status_main);
    ev::deleteProperty(global.get(), "__bro_permission_status");
    for (const char* name : {"Permissions", "PermissionStatus"}) adoptGlobalProperty(name);
}

}  // namespace bro::bronze_host
