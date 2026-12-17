// __bro.privacy: this app's permissions as the viewer sees and changes them in
// Preferences > Privacy (system/settings/privacy.html), over the grant store
// (engine/grant_store.h, docs/apps.md Permissions). Reading is open; a change
// is taken only while the engine dispatches the viewer's own click or key to
// a system panel (Engine::panelGesture): __bro is in the app's realm too, and
// an app must never decide its own grants.
#include "bronze_host/host_builder.h"
#include "bronze_host/host_runtime.h"
#include "embed/embed_bind.h"
#include "engine/app_runtime.h"
#include "engine/capabilities.h"
#include "engine/engine.h"
#include "engine/grant_store.h"

#include <span>
#include <string>

namespace bro::bronze_host {

namespace {

std::string identity() { return engine::appIdentityFor(engine::currentApp().dir); }

bool findEntry(engine::AppPermissionsEntry& out) {
    const std::string id = identity();
    for (auto& e : engine::listAppPermissions())
        if (e.identity == id) { out = std::move(e); return true; }
    return false;
}

// A change only at the viewer's hand, in the Preferences.
bool viewerHand() {
    auto* eng = hostEngine();
    if (eng && eng->panelGesture()) return true;
    ev::throwTypeError("__bro.privacy: a permission changes only by the viewer's own click in Preferences");
    return false;
}

// __bro.privacy.state() -> {app, id, identity, install, devMode,
//   capabilities: [{name, summary, decision, lastUsed}], picked: [path]}
Value stateFn(Value, std::span<const Value>) {
    ev::ObjectBuilder out;
    const engine::AppRuntimeInfo& app = engine::currentApp();
    out.set("app", app.manifest.name.empty() ? app.id : app.manifest.name);
    out.set("id", app.id);
    out.set("identity", identity());
    engine::AppPermissionsEntry e;
    const bool known = findEntry(e);
    out.set("install", known ? e.install : std::string());
    out.set("devMode", engine::loadGrantStore().devMode);
    // What the app declares now, from its manifest (the entry's when it has one).
    std::vector<std::string> declared = known ? e.declared : app.manifest.permissions;
    ev::ArrayBuilder caps;
    for (const std::string& name : declared) {
        const engine::Capability* c = engine::findCapability(name);
        if (!c || c->kind != engine::CapabilityKind::Ask) continue;
        ev::ObjectBuilder o;
        o.set("name", name);
        o.set("summary", c->summary);
        auto d = e.decisions.find(name);
        o.set("decision", d == e.decisions.end() ? "ask" : d->second == engine::Decision::Allow ? "allow"
                                                       : d->second == engine::Decision::Deny  ? "deny" : "ask");
        auto u = e.lastUsed.find(name);
        o.set("lastUsed", u == e.lastUsed.end() ? 0.0 : u->second);
        caps.push(o.build());
    }
    out.set("capabilities", caps.build());
    ev::ArrayBuilder picked;
    for (const std::string& p : e.picked) picked.push(ev::fromUtf8(p));
    out.set("picked", picked.build());
    return out.build();
}

// __bro.privacy.set(capability, 'allow' | 'deny' | 'ask')
Value setFn(Value, std::span<const Value> a) {
    if (a.size() < 2 || !ev::isString(a[0]) || !ev::isString(a[1])) return ev::throwTypeError("__bro.privacy.set(capability, decision)");
    const std::string cap = ev::toUtf8(a[0]), dec = ev::toUtf8(a[1]);
    const engine::Decision d = dec == "allow" ? engine::Decision::Allow : dec == "deny" ? engine::Decision::Deny
                             : dec == "ask" ? engine::Decision::Undecided : static_cast<engine::Decision>(-1);
    if (static_cast<int>(d) < 0) return ev::throwTypeError("__bro.privacy.set: decision is 'allow', 'deny' or 'ask'");
    if (!viewerHand()) return ev::undefined();
    std::string err;
    if (!engine::decideAppCapability(identity(), engine::currentApp().dir, cap, d, &err))
        return ev::throwTypeError(("__bro.privacy.set: " + err).c_str());
    return ev::fromBool(true);
}

// __bro.privacy.forget(path): take back a picked file or folder.
Value forgetFn(Value, std::span<const Value> a) {
    if (a.empty() || !ev::isString(a[0])) return ev::throwTypeError("__bro.privacy.forget(path)");
    if (!viewerHand()) return ev::undefined();
    std::string err;
    if (!engine::removeAppPicked(identity(), ev::toUtf8(a[0]), &err)) return ev::throwTypeError(("__bro.privacy.forget: " + err).c_str());
    return ev::fromBool(true);
}

// __bro.privacy.reset(): every decision and picked path forgotten (it asks again).
Value resetFn(Value, std::span<const Value>) {
    if (!viewerHand()) return ev::undefined();
    std::string err;
    if (!engine::resetAppPermissions(identity(), &err)) return ev::throwTypeError(("__bro.privacy.reset: " + err).c_str());
    return ev::fromBool(true);
}

} // namespace

void installDunderPrivacy(ev::Value privacyRoot) {
    ev::bindNamespace(privacyRoot, "__bro.privacy")
        .rawFn("state", 0, &stateFn)
        .rawFn("set", 2, &setFn)
        .rawFn("forget", 1, &forgetFn)
        .rawFn("reset", 0, &resetFn);
}

} // namespace bro::bronze_host
