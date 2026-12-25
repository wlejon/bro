#include "bronze_host/host_module_groups.h"

#include "bronze_host/bronze_host.h"
#include "bronze_host/host_class.h"
#include "bronze_host/host_compartment.h"
#include "bronze_host/host_js_modules.h"
#include "bronze_host/host_natives.h"

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace bro::bronze_host {

// A `bro.<ns>` (or `bro.image.gpu`, ...) member standing in as an accessor
// until its group runs, and what the member held before (the empty
// placeholder makeRoot made, or nothing).
struct DeferredMember {
    ev::Persistent parent;
    std::string member;
    bool hadValue = false;
    ev::Persistent previous;
};

struct ModuleGroup {
    const char* label = "";
    bool started = false;
    void (*install)() = nullptr;
    std::vector<DeferredMember> members;
    std::vector<std::string> globals;
    // The group's members and globals, for isDeferredName; emptied when it runs.
    std::vector<std::string> names;
};

namespace {

// Each compartment's groups: every realm installs its own, and a group runs
// in the realm that installed it. Per thread, and never freed, like every root
// this layer keeps (its Persistents must not be destroyed by teardown after
// the heap); a compartment's groups go with it (dropModuleGroups).
using Groups = std::vector<std::unique_ptr<ModuleGroup>>;
std::unordered_map<uint64_t, Groups>& groupsByCompartment() {
    thread_local auto* all = new std::unordered_map<uint64_t, Groups>();
    return *all;
}

Groups& groups() { return groupsByCompartment()[currentCompartment()->id]; }

std::string labelsOf(bool started) {
    std::string out;
    for (const auto& g : groups()) {
        if (g->started != started) continue;
        if (!out.empty()) out += ' ';
        out += g->label;
    }
    return out;
}

void ensure(const char* label) {
    if (ModuleGroup* g = findGroup(label)) runGroup(*g);
}

}  // namespace

ModuleGroup* findGroup(const char* label) {
    for (const auto& g : groups())
        if (std::string_view(g->label) == label) return g.get();
    return nullptr;
}

void runGroup(ModuleGroup& g) {
    if (g.started) return;
    g.started = true;
    ev::runAsLazyInit([&g] {
        // The members as data properties again, before any module reads them:
        // a module mounts onto `bro.<ns>` (makeRoot's placeholder) the way it
        // did at boot.
        for (DeferredMember& m : g.members) {
            ev::deleteProperty(m.parent.get(), m.member);
            if (m.hadValue) m.parent.set(ev::setProperty(m.parent.get(), m.member, m.previous.get()));
        }
        for (const std::string& gn : g.globals) {
            ev::forceLazyGlobal(gn);
        }
        g.install();
        g.names.clear();
        // `available: true` on what the group mounted.
        markAvailableNamespaces();
    });
}

void deferMember(ModuleGroup& g, Value parentIn, const char* member) {
    if (!ev::isObject(parentIn)) return;
    DeferredMember m;
    m.parent.set(parentIn);
    m.member = member;
    {
        Value cur = ev::getProperty(m.parent.get(), member);
        if (!ev::isUndefined(cur)) {
            m.hadValue = true;
            m.previous.set(cur);
        }
    }
    ModuleGroup* gp = &g;
    const std::string name(member);
    // The parent is read back through its own Persistent in the group, which
    // outlives these functions.
    const size_t index = g.members.size();
    // Each callback copies its captures first: running the group deletes the
    // accessor, after which a collection may free the function object and
    // this closure with it while the callback is still running.
    const ev::Persistent getter(ev::makeFunction(
        [gp, index](Value, std::span<const Value>) -> Value {
            ModuleGroup* group = gp;
            const size_t at = index;
            runGroup(*group);
            const DeferredMember& dm = group->members[at];
            return ev::getProperty(dm.parent.get(), dm.member);
        },
        0));
    const ev::Persistent setter(ev::makeFunction(
        [gp, index](Value, std::span<const Value> a) -> Value {
            ModuleGroup* group = gp;
            const size_t at = index;
            const ev::Persistent v(a.empty() ? ev::undefined() : a[0]);
            runGroup(*group);
            DeferredMember& dm = group->members[at];
            dm.parent.set(ev::setProperty(dm.parent.get(), dm.member, v.get()));
            return ev::undefined();
        },
        1));
    ev::deleteProperty(m.parent.get(), member);
    if (ev::isFunction(m.parent.get())) {
        // (embed::defineAccessor takes plain objects only: a member of a
        // constructor is Object.defineProperty's to make.)
        const ev::Persistent objects(ev::globalValue("Object").value);
        ObjectBuilder descriptor;
        descriptor.set("get", getter.get());
        descriptor.set("set", setter.get());
        descriptor.set("enumerable", true);
        descriptor.set("configurable", true);
        const ev::Persistent keep(descriptor.get()), key(ev::fromUtf8(name));
        const Value args[3] = {m.parent.get(), key.get(), keep.get()};
        ev::call(ev::getProperty(objects.get(), "defineProperty"), objects.get(), std::span<const Value>(args, 3));
    } else {
        m.parent.set(ev::defineAccessor(m.parent.get(), member, getter.get(), setter.get(), /*enumerable=*/true));
    }
    // Only top-level `bro.<ns>` names belong in `g.names` (checked by
    // markAvailableNamespaces); sub-properties and `__brokit_modules` entries
    // such as `require('net')` must not shadow `bro.net`.
    const ev::GlobalValue broG = ev::globalValue("bro");
    if (broG.found && m.parent.get() == broG.value) {
        g.names.push_back(name);
    }
    g.members.push_back(std::move(m));
}

void deferGlobal(ModuleGroup& g, const char* name) {
    ModuleGroup* gp = &g;
    g.names.emplace_back(name);
    g.globals.emplace_back(name);
    ev::registerLazyGlobal(name, [gp] { runGroup(*gp); });
}

ModuleGroup& newGroup(const char* label, void (*install)()) {
    auto g = std::make_unique<ModuleGroup>();
    g->label = label;
    g->install = install;
    ModuleGroup& out = *g;
    groups().push_back(std::move(g));
    return out;
}

Value broMember(const char* sub) {
    ev::GlobalValue broG = ev::globalValue("bro");
    if (!broG.found || !ev::isObject(broG.value)) return ev::undefined();
    return ev::getProperty(broG.value, sub);
}

bool isDeferredName(const char* name) {
    for (const auto& g : groups()) {
        if (g->started) continue;
        for (const std::string& n : g->names) {
            if (n == name) return true;
        }
    }
    return false;
}

void ensure3DModules() { ensure("3d"); }
void ensureTensorApi() { ensure("tensor"); }
void ensureWebGLGlobals() { ensure("webgl"); }
void ensureWebGPUGlobals() { ensure("webgpu"); }
void ensureMeshApi() { ensure("mesh"); }
void ensureAudioApi() { ensure("audio"); }
void ensureNetApi() { ensure("net"); }
void ensureServiceWorkerModule() { ensure("service_worker"); }

void deferVisionWildlifeMember() {
    ModuleGroup* wg = findGroup("vision.wildlife");
    if (wg && !wg->started && wg->members.empty()) {
        deferMember(*wg, broMember("vision"), "wildlife");
    }
}

void deferEarLoadClapMember() {
    ModuleGroup* sg = findGroup("soundml");
    if (sg && !sg->started) {
        deferMember(*sg, broMember("ear"), "loadClap");
    }
}

void dropModuleGroups(uint64_t compartmentId) { groupsByCompartment().erase(compartmentId); }

std::string deferredModuleGroups() { return labelsOf(false); }
std::string loadedModuleGroups() { return labelsOf(true); }

}  // namespace bro::bronze_host
