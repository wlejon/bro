// Compartments: the registry, entry, and teardown (host_compartment.h).
//
// Everything here is the main thread's: compartments are made, entered and
// destroyed on the page thread only. A Worker's thread has realms of its own
// and no compartments; asked there, currentCompartment answers the app's, and
// the Worker's grants are the ones it was started under (host_worker.cpp).

#include "bronze_host/host_compartment.h"
#include "bronze_host/host_context.h"

#include "bronze_host/app_aot.h"
#include "bronze_host/bronze_host.h"
#include "bronze_host/eval.h"
#include "bronze_host/eval_jit.h"
#include "bronze_host/host_appview.h"
#include "api/api.h"  // brokit::api::enableAsyncContext
#include "bronze_host/host_brokit.h"
#include "bronze_host/host_globals_internal.h"
#include "bronze_host/host_js_modules.h"
#include "bronze_host/host_membrane.h"
#include "bronze_host/host_realm_link.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_scheduler.h"
#include "engine/app_permissions.h"
#include "engine/app_runtime.h"
#include "engine/engine.h"
#include "util/log.h"

#include <embed/embed_access.h>

#include <algorithm>
#include <chrono>
#include <thread>
#include <unordered_map>
#include <unordered_set>

namespace bro::bronze_host {

namespace {

std::thread::id g_mainThread = std::this_thread::get_id();
bool g_mainThreadSet = false;
double g_appViewSliceMs = kAppViewSliceMs;

struct HostCompartmentState {
    Compartment app;
    std::vector<std::unique_ptr<Compartment>> live;
    std::vector<std::unique_ptr<Compartment>> dead;
    std::unordered_map<const dom::Document*, Compartment*> byDocument;
    std::unordered_map<const ev::Realm*, Compartment*> byRealm;
    std::unordered_set<const dom::Document*> deadDocuments;
    uint64_t nextId = 1;
    std::vector<ev::Realm*> entered;
    std::unique_ptr<ev::Persistent> deadJobError;

    HostCompartmentState() {
        app.id = 0;
        app.kind = CompartmentKind::App;
        app.permissions = &engine::processPermissions();
    }
};

HostCompartmentState& compState() {
    return hostContext().slot<HostCompartmentState>(HostSlot::Compartments);
}

Compartment& appSlot() { return compState().app; }

// Permanently locked-down permissions for stopped/dying compartments so a dead
// document or unwinding child compartment can NEVER inherit or exercise host
// processPermissions() or stale prior grants.
engine::AppPermissions& deniedPermissions() {
    static engine::AppPermissions* denied = [] {
        auto* p = new engine::AppPermissions();
        p->configureDenied("(stopped)");
        return p;
    }();
    return *denied;
}

Compartment& deadSlot() {
    static Compartment* dead = [] {
        auto* c = new Compartment();
        c->id = UINT64_MAX;
        c->kind = CompartmentKind::Frame;
        c->name = "(stopped)";
        c->permissions = &deniedPermissions();
        c->dying = true;
        return c;
    }();
    return *dead;
}

bool onMainThread() { return !g_mainThreadSet || std::this_thread::get_id() == g_mainThread; }

// firstInRealm's record: per realm, the keys asked so far. Reached through a
// plain pointer, null once its owner has gone: bronze destroys a thread's
// realms from its own thread-exit destructor, which may run after this
// library's thread-locals are destroyed, and a trivially destructible
// thread_local is still readable then where the map itself is not.
using RealmKeys = std::unordered_map<const ev::Realm*, std::unordered_set<const void*>>;
thread_local RealmKeys* t_realmKeys = nullptr;
struct RealmKeysOwner {
    RealmKeys* keys = nullptr;
    ~RealmKeysOwner() {
        t_realmKeys = nullptr;
        delete keys;
    }
};
thread_local RealmKeysOwner t_realmKeysOwner;

RealmKeys& realmKeys() {
    if (!t_realmKeys) {
        t_realmKeysOwner.keys = new RealmKeys();
        t_realmKeys = t_realmKeysOwner.keys;
    }
    return *t_realmKeys;
}

void forgetRealmKeys(ev::Realm* realm) {
    if (t_realmKeys) t_realmKeys->erase(realm);
}

std::vector<PerCompartment*>& perCompartmentSlots();  // below

// On its realm stack, on the host's scope stack, or with an entry running on
// its fiber: its realm must outlive this turn.
bool compartmentInUse(const Compartment* c) {
    if (c->fiberDepth > 0) return true;
    if (ev::currentRealm() == c->realm) return true;
    const auto& entered = compState().entered;
    return std::find(entered.begin(), entered.end(), c->realm) != entered.end();
}

// The permissions resolver (engine/app_permissions.h): the current
// compartment's grants on the page thread, the Worker's own on its thread.
// A dying/stopped compartment is locked to deniedPermissions() even while
// deferred in `dead` awaiting stack unwind.
thread_local const std::shared_ptr<engine::AppPermissions>* t_grants = nullptr;

engine::AppPermissions* resolvePermissions() {
    if (!onMainThread()) return t_grants ? t_grants->get() : nullptr;
    Compartment* c = currentCompartment();
    if (!c) return nullptr;
    if (c->dying) return &deniedPermissions();
    return c->permissions;
}

// RAII realm entry for revocation/teardown paths that must enter c->realm even
// while c->dying == true (keeping permissions monotonically locked to
// deniedPermissions()), while remaining exception-safe and respecting the
// fiber no-yield invariant.
class TeardownRealmGuard {
public:
    explicit TeardownRealmGuard(ev::Realm* realm) {
        if (!realm || !onMainThread()) return;
        if (ev::currentRealm() == realm) return;
        ev::enterRealm(realm);
        compState().entered.push_back(realm);
        pushed_ = true;
        if (ev::runningCompartment() != nullptr) {
            ev::beginNoYield();
            noYield_ = true;
        }
    }
    ~TeardownRealmGuard() {
        if (!pushed_) return;
        if (noYield_) ev::endNoYield();
        compState().entered.pop_back();
        ev::exitRealm();
    }
    TeardownRealmGuard(const TeardownRealmGuard&) = delete;
    TeardownRealmGuard& operator=(const TeardownRealmGuard&) = delete;

private:
    bool pushed_ = false;
    bool noYield_ = false;
};

// A stopped appview's grants end for its Workers too, whose threads run until
// its teardown ends them. (A frame's are its appview's, which goes on.)
void lockGrants(const Compartment& c) {
    if (c.kind == CompartmentKind::AppView && c.ownPermissions) c.ownPermissions->lockDenied();
}

void finishDestroy(std::unique_ptr<Compartment> owned) {
    Compartment* c = owned.get();
    c->queued.clear();
    if (c->fiber) {
        // A job suspended on it is unwound first, while its realm still
        // stands (terminated: nothing the app can catch runs).
        ev::destroyCompartment(c->fiber);
        c->fiber = nullptr;
    }
    if (c->realm) {
        ev::Realm* deadRealm = c->realm;
        compState().byRealm.erase(c->realm);
        forgetRealmKeys(c->realm);
        brokit::api::dropAsyncContextHost(c->id + 1);
        ev::destroyRealm(c->realm);
        c->realm = nullptr;
        clearReloadedModulesForRealm(deadRealm);
    }
    for (ev::ModuleHandle h : c->moduleHandles) {
        if (h != 0) ev::unloadModule(h);
    }
    c->moduleHandles.clear();
}

}  // namespace

const char* compartmentKindName(CompartmentKind kind) {
    switch (kind) {
        case CompartmentKind::App: return "app";
        case CompartmentKind::Frame: return "iframe";
        case CompartmentKind::Window: return "window";
        case CompartmentKind::Panel: return "panel";
        case CompartmentKind::AppView: return "appview";
    }
    return "?";
}

void initAppCompartment(engine::Engine& engine) {
    g_mainThread = std::this_thread::get_id();
    g_mainThreadSet = true;
    auto& st = compState();
    Compartment& app = st.app;
    app.realm = ev::currentRealm();
    app.document = nullptr;
    app.permissions = &engine::processPermissions();
    app.name = app.permissions->appName();
    app.appDir = engine.appDir();
    app.basePath = engine.appFolder();
    st.byRealm[app.realm] = &app;
    engine::setPermissionsResolver(&resolvePermissions);
    ev::addRealmDestroyHook(&forgetRealmKeys);
}

Compartment& appCompartment() { return appSlot(); }

Compartment* currentCompartment() {
    if (!onMainThread()) return &appSlot();
    auto& st = compState();
    auto it = st.byRealm.find(ev::currentRealm());
    return it != st.byRealm.end() ? it->second : &st.app;
}

std::shared_ptr<engine::AppPermissions> currentOwnGrants() {
    if (!onMainThread()) return t_grants ? *t_grants : nullptr;
    return currentCompartment()->ownPermissions;
}

void setThreadGrants(const std::shared_ptr<engine::AppPermissions>* grants) { t_grants = grants; }

bool inChildCompartment() { return currentCompartment()->kind != CompartmentKind::App; }

bool mayDrawWithGpu() {
    const Compartment* c = currentCompartment();
    if (c->kind == CompartmentKind::App) return true;
    return c->kind != CompartmentKind::Panel && sameApp(c, &appCompartment());
}

const engine::AppRuntimeInfo& compartmentApp() {
    Compartment* c = currentCompartment();
    return c && c->app ? *c->app : engine::currentApp();
}

uint64_t currentCompartmentId() { return currentCompartment()->id; }

Compartment* compartmentForDocument(const dom::Document* doc) {
    auto& st = compState();
    if (!doc) return &st.app;
    auto it = st.byDocument.find(doc);
    if (it != st.byDocument.end()) return it->second;
    if (st.deadDocuments.count(doc)) return &deadSlot();
    return &st.app;
}

void noteDocumentOwner(const dom::Document* doc, Compartment* owner) {
    if (!doc || !owner || owner->kind == CompartmentKind::App) return;
    compState().byDocument[doc] = owner;
}

void forgetDocumentOwner(const dom::Document* doc) {
    auto& byDoc = compState().byDocument;
    auto it = byDoc.find(doc);
    if (it != byDoc.end() && it->second->document != doc) byDoc.erase(it);
}

Compartment* compartmentById(uint64_t id) {
    auto& st = compState();
    if (id == 0) return &st.app;
    for (auto& c : st.live)
        if (c->id == id) return c.get();
    return nullptr;
}

dom::Document* compartmentDocument(uint64_t id) {
    Compartment* c = compartmentById(id);
    if (!c || c->dying) return nullptr;
    if (c->document) return c->document;
    engine::Engine* e = id == 0 ? hostEngine() : nullptr;
    return e ? e->document() : nullptr;
}

Compartment* compartmentForWindowHost(uint64_t windowHostId) {
    if (windowHostId == 0) return nullptr;
    for (auto& c : compState().live)
        if (c->windowHostId == windowHostId) return c.get();
    return nullptr;
}

bool sameApp(const Compartment* a, const Compartment* b) {
    if (!a || !b) return false;
    if (a == b) return true;
    return ev::sameRealmGroup(a->realm, b->realm);
}

Compartment* compartmentForRealm(const ev::Realm* realm) {
    auto& byRealm = compState().byRealm;
    auto it = byRealm.find(realm);
    return it != byRealm.end() ? it->second : nullptr;
}

std::vector<Compartment*> allCompartments() {
    auto& st = compState();
    std::vector<Compartment*> out;
    out.push_back(&st.app);
    for (auto& c : st.live) out.push_back(c.get());
    return out;
}

Compartment* createCompartment(engine::Engine& engine, CompartmentSetup setup) {
    auto& st = compState();
    auto owned = std::make_unique<Compartment>();
    Compartment* c = owned.get();
    c->id = st.nextId++;
    c->kind = setup.kind;
    c->document = setup.document;
    c->parent = setup.parent;
    c->hostElement = setup.hostElement;
    c->windowHostId = setup.windowHostId;
    c->name = setup.name.empty() ? appSlot().name : setup.name;
    c->appDir = std::move(setup.appDir);
    c->basePath = std::move(setup.basePath);
    c->storageFolder = std::move(setup.storageFolder);
    if (c->storageFolder.empty() && setup.parent) c->storageFolder = setup.parent->storageFolder;
    c->aotDir = std::move(setup.aotDir);
    c->aotExe = std::move(setup.aotExe);
    if (setup.permissions) {
        c->ownPermissions = std::move(setup.permissions);
        c->permissions = c->ownPermissions.get();
    } else {
        const Compartment* owner = setup.parent ? setup.parent : &appSlot();
        c->ownPermissions = owner->ownPermissions;
        c->permissions = owner->permissions;
    }
    c->app = setup.app ? std::move(setup.app) : (setup.parent ? setup.parent->app : nullptr);
    c->realm = ev::createRealm();
    // One app's compartments are one ownership group, joined before the realm
    // makes anything: an appview starts an app of its own, and what it hosts
    // joins it.
    if (c->kind != CompartmentKind::AppView) {
        const Compartment* owner = c->parent ? c->parent : &appSlot();
        if (owner->realm) ev::joinRealmGroup(c->realm, owner->realm);
    }
    // Another app runs in time slices on a fiber of its own, so it cannot
    // stall its host page, and so does each frame in it. Its scripts compile
    // on that stack, hence its size.
    if (c->kind == CompartmentKind::AppView || (c->parent && c->parent->fiber)) {
        ev::CompartmentOptions opts;
        opts.sliceMs = g_appViewSliceMs;
        opts.stackBytes = size_t{8} << 20;
        opts.name = c->name;
        c->fiber = ev::createCompartment(c->realm, opts);
        if (!c->fiber) LOG_WARN("appview '%s': no fiber; it runs on the page's stack", c->name.c_str());
    }
    st.live.push_back(std::move(owned));
    if (c->document) {
        st.deadDocuments.erase(c->document);
        st.byDocument[c->document] = c;
    }
    st.byRealm[c->realm] = c;
    {
        CompartmentScope scope(c);
        installRealmHostGlobals(engine, *c);
    }
    LOG_INFO("compartment %llu: %s '%s' (%s)", static_cast<unsigned long long>(c->id),
             compartmentKindName(c->kind), c->name.c_str(), c->basePath.c_str());
    return c;
}

void setAppViewSliceMs(double ms) { g_appViewSliceMs = ms > 0.0 ? ms : kAppViewSliceMs; }

void revokeCompartmentAccess(Compartment* c, const std::string& why) {
    if (!c || c->kind == CompartmentKind::App || c->dying) return;
    c->dying = true;
    lockGrants(*c);
    c->queued.clear();
    if (c->realm && onMainThread()) {
        TeardownRealmGuard guard(c->realm);
        bronze::embed::revokeHeldAccessInRealm(
            c->realm, (c->name.empty() ? std::string("the app") : c->name) + " was stopped: " + why);
    }
    // Cascade immediate revocation to any live child compartments (e.g., an
    // iframe hosted inside a stopped appview) so they cannot continue holding
    // capabilities or permissions until the next frame seam.
    std::vector<Compartment*> children;
    for (auto& other : compState().live) {
        if (other->parent == c && !other->dying) children.push_back(other.get());
    }
    for (Compartment* child : children) revokeCompartmentAccess(child, why);
}

// The host's tables keyed by compartment.
static void dropHostTables(uint64_t id) {
    dropRealmHooks(id);
    dropBrokitPumpsForCompartment(id);
    brokit::api::dropAsyncContextHost(id + 1);
    clearDynamicFunctionsForCompartment(id);
    clearWindowName(id);
    clearParsedDocumentsForCompartment(id);
    clearWindowProxies(id);
    clearCustomElementsForCompartment(id);
    dropScheduledTasks(id);
    dropObserverState(id);
    if (auto* eng = hostEngine(); eng && eng->onDropCompartment()) eng->onDropCompartment()(id);
    dropModuleGroups(id);
    for (PerCompartment* slot : perCompartmentSlots()) slot->drop(id);
}

void destroyCompartment(Compartment* c, const std::string& why) {
    if (!c || c->kind == CompartmentKind::App || c->tornDown) return;
    auto& st = compState();
    auto findLive = [&st, c]() {
        return std::find_if(st.live.begin(), st.live.end(), [c](const auto& p) { return p.get() == c; });
    };
    if (findLive() == st.live.end()) return;
    c->dying = true;
    c->tornDown = true;
    lockGrants(*c);
    c->queued.clear();
    if (c->realm && onMainThread()) {
        // Enter c->realm directly while keeping c->dying == true so permissions
        // stay monotonically locked to deniedPermissions() throughout teardown.
        TeardownRealmGuard guard(c->realm);
        bronze::embed::revokeHeldAccessInRealm(
            c->realm, (c->name.empty() ? std::string("the app") : c->name) + " was stopped: " + why);
        for (auto h = c->teardownHooks.rbegin(); h != c->teardownHooks.rend(); ++h)
            if (*h) (*h)();
        c->teardownHooks.clear();
        // Its ports, locks, shared workers and place as a service worker's client.
        endRealmSharing();
        if (!c->aotDir.empty()) {
            bronze::embed::writeInlineCacheHarvests();
            settleAotHarvestsForDir(c->aotDir);
        }
    }
    dropHostTables(c->id);
    for (auto d = st.byDocument.begin(); d != st.byDocument.end();)
        d = d->second == c ? st.byDocument.erase(d) : std::next(d);
    if (c->document) st.deadDocuments.insert(c->document);
    c->document = nullptr;
    c->hostElement = nullptr;
    // Its children (a frame inside an appview) go with it.
    std::vector<Compartment*> children;
    for (auto& other : st.live)
        if (other->parent == c && !other->tornDown) children.push_back(other.get());
    // Re-locate `c` after teardown hooks/callbacks, which may have mutated st.live.
    auto it = findLive();
    if (it == st.live.end()) return;
    std::unique_ptr<Compartment> owned = std::move(*it);
    st.live.erase(it);
    for (Compartment* child : children) {
        child->parent = nullptr;
        destroyCompartment(child, why);
    }
    if (compartmentInUse(c)) {
        st.dead.push_back(std::move(owned));
        return;
    }
    finishDestroy(std::move(owned));
}

void destroyCompartmentForDocument(const dom::Document* doc) {
    auto& st = compState();
    auto it = st.byDocument.find(doc);
    if (it != st.byDocument.end()) destroyCompartment(it->second);
    // The document itself goes now: a later one at its address is new.
    st.deadDocuments.erase(doc);
}

void destroyChildCompartments(const std::string& why) {
    std::vector<Compartment*> all;
    for (auto& c : compState().live) all.push_back(c.get());
    for (Compartment* c : all) destroyCompartment(c, why);
    reapDeadCompartments();
}

void endAppCompartment() {
    auto& st = compState();
    destroyChildCompartments("the app ended");
    Compartment& app = st.app;
    if (!app.realm) return;
    for (auto h = app.teardownHooks.rbegin(); h != app.teardownHooks.rend(); ++h)
        if (*h) (*h)();
    app.teardownHooks.clear();
    endRealmSharing();
    dropHostTables(app.id);
    forgetRealmKeys(app.realm);
    clearReloadedModulesForRealm(app.realm);
}

void reapDeadCompartments() {
    auto& dead = compState().dead;
    for (auto it = dead.begin(); it != dead.end();) {
        if (compartmentInUse(it->get())) {
            ++it;
            continue;
        }
        std::unique_ptr<Compartment> owned = std::move(*it);
        it = dead.erase(it);
        finishDestroy(std::move(owned));
    }
}

CompartmentScope::CompartmentScope(Compartment* c) {
    if (!onMainThread()) return;
    if (!c) c = &appSlot();
    if (c->dying || !c->realm) return;
    ok_ = true;
    if (ev::currentRealm() == c->realm) return;
    ev::enterRealm(c->realm);
    compState().entered.push_back(c->realm);
    pushed_ = true;
    // Entering another compartment from an app's fiber (a capability call
    // into the page, a clone): nothing suspends until the host is back out,
    // so the scope stack never holds a suspended fiber's entry.
    if (ev::runningCompartment() != nullptr) {
        ev::beginNoYield();
        noYield_ = true;
    }
}

CompartmentScope::~CompartmentScope() {
    if (!pushed_) return;
    if (noYield_) ev::endNoYield();
    compState().entered.pop_back();
    ev::exitRealm();
}

// ---- time slices ----------------------------------------------------------

namespace {

double steadyMs() {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// An app the runtime terminated (its sync entry ran over, or the fiber ended
// on a host error): reported, its page told, and torn down.
void stopTerminated(Compartment* c, const std::string& reason, const std::string& site) {
    if (c->dying) return;
    LOG_ERROR("%s '%s' was stopped: %s%s%s", compartmentKindName(c->kind), c->name.c_str(), reason.c_str(),
              site.empty() ? "" : "\n    at ", site.c_str());
    noteAppViewTerminated(*c, reason, site);
    destroyCompartment(c, reason);
}

void settle(Compartment* c, const ev::CompartmentStatus& s) {
    if (!s.uncaught.empty()) {
        LOG_ERROR("%s '%s': uncaught %s", compartmentKindName(c->kind), c->name.c_str(), s.uncaught.c_str());
        noteAppViewError(*c, s.uncaught);
    }
    if (s.state == ev::CompartmentState::Terminated) {
        stopTerminated(c, s.terminationReason, s.terminationSite);
        return;
    }
    // Not responding: one job still yielding past kNotRespondingMs, told to
    // the page once, and again when it finishes.
    if (s.state == ev::CompartmentState::Yielded) {
        const double now = steadyMs();
        if (c->suspendedSinceMs == 0) c->suspendedSinceMs = now;
        if (!c->notResponding && now - c->suspendedSinceMs >= kNotRespondingMs) {
            c->notResponding = true;
            LOG_WARN("%s '%s' is not responding: one job has run %d ms", compartmentKindName(c->kind),
                     c->name.c_str(), static_cast<int>(now - c->suspendedSinceMs));
            noteAppViewResponding(*c, false);
        }
    } else {
        c->suspendedSinceMs = 0;
        if (c->notResponding) {
            c->notResponding = false;
            noteAppViewResponding(*c, true);
        }
    }
}

// Run (or resume) on the fiber, from the host's own stack, entered there too
// so the host's tables see the compartment in use for the length of it.
ev::CompartmentStatus onFiber(Compartment* c, const std::function<void()>* body) {
    CompartmentScope scope(c);
    ++c->fiberDepth;
    ev::CompartmentStatus s = body ? ev::runInCompartment(c->fiber, *body) : ev::resumeCompartment(c->fiber);
    --c->fiberDepth;
    return s;
}

bool suspended(const Compartment* c) {
    return c->fiber && ev::compartmentState(c->fiber) == ev::CompartmentState::Yielded;
}

// The live compartment `id`, or null once it is stopped: settle may destroy
// one outright, so nothing reads a compartment past it but through this.
Compartment* live(uint64_t id) {
    Compartment* c = compartmentById(id);
    return c && !c->dying ? c : nullptr;
}

// Finish the job suspended on compartment `id`'s fiber by `deadlineMs`, or
// stop the app. False when it was stopped.
bool finishSuspended(uint64_t id, double deadlineMs) {
    for (Compartment* c = live(id); c && suspended(c); c = live(id)) {
        if (steadyMs() >= deadlineMs) {
            const std::string reason = "it did not return within " +
                                       std::to_string(static_cast<int>(kSyncEntryBudgetMs)) +
                                       " ms where its host page waits on it (an event or a call)";
            {
                CompartmentScope scope(c);
                ++c->fiberDepth;
                ev::terminateCompartment(c->fiber, reason);
                --c->fiberDepth;
            }
            // The termination's report, with where the app was.
            settle(c, onFiber(c, nullptr));
            if (Compartment* still = live(id)) stopTerminated(still, reason, {});
            return false;
        }
        settle(c, onFiber(c, nullptr));
    }
    return live(id) != nullptr;
}

}  // namespace

bool runEntry(Compartment* c, EntryKind kind, std::function<void()> body) {
    if (!c) c = &appSlot();
    if (c->dying || !c->realm) return false;
    // No fiber, or already on one (this app's own code reached the host, or
    // another app's called across): here, to its end.
    if (!c->fiber || !onMainThread() || ev::runningCompartment() != nullptr) {
        CompartmentScope scope(c);
        if (!scope.entered()) return false;
        body();
        return true;
    }
    if (kind == EntryKind::Async && (suspended(c) || !c->queued.empty())) {
        c->queued.push_back(std::move(body));
        return true;
    }
    const uint64_t id = c->id;
    const double deadline = steadyMs() + kSyncEntryBudgetMs;
    if (suspended(c) && !finishSuspended(id, deadline)) return false;
    c->running = std::move(body);
    settle(c, onFiber(c, &c->running));
    if (kind == EntryKind::Sync) {
        if (Compartment* still = live(id); still && suspended(still)) finishSuspended(id, deadline);
    }
    return true;
}

bool runEntry(const dom::Document* doc, EntryKind kind, std::function<void()> body) {
    return runEntry(compartmentForDocument(doc), kind, std::move(body));
}

void serviceCompartmentFibers() {
    std::vector<uint64_t> ids;
    for (auto& c : compState().live)
        if (c->fiber && !c->dying) ids.push_back(c->id);
    for (uint64_t id : ids) {
        // Each step may tear any compartment down: looked up again.
        Compartment* c = compartmentById(id);
        if (!c || c->dying || !c->fiber) continue;
        if (suspended(c)) settle(c, onFiber(c, nullptr));
        while ((c = compartmentById(id)) && !c->dying && !suspended(c) && !c->queued.empty()) {
            c->running = std::move(c->queued.front());
            c->queued.pop_front();
            settle(c, onFiber(c, &c->running));
        }
    }
    dispatchAppViewEvents();
}

std::vector<CompartmentDiagnostics> compartmentDiagnostics() {
    const auto& live = compState().live;
    std::vector<CompartmentDiagnostics> out;
    out.reserve(live.size());
    for (const auto& c : live) {
        if (!c || c->dying) continue;
        CompartmentDiagnostics d;
        d.id = c->id;
        d.kind = c->kind;
        d.name = c->name;
        d.responding = !c->notResponding;
        d.hasFiber = c->fiber != nullptr;
        if (c->fiber) {
            d.overruns = ev::compartmentOverruns(c->fiber);
            d.longestOverrunMs = ev::compartmentLongestOverrunMs(c->fiber);
            d.longestOverrunSite = ev::compartmentLongestOverrunSite(c->fiber);
        }
        out.push_back(std::move(d));
    }
    return out;
}

namespace {
std::vector<PerCompartment*>& perCompartmentSlots() {
    static auto* v = new std::vector<PerCompartment*>();
    return *v;
}
}  // namespace

PerCompartment::PerCompartment() { perCompartmentSlots().push_back(this); }

PerCompartment::~PerCompartment() {
    auto& v = perCompartmentSlots();
    v.erase(std::remove(v.begin(), v.end(), this), v.end());
}

void PerCompartment::set(Value v) {
    ev::Persistent value(v);
    const uint64_t id = currentCompartment()->id;
    for (auto& [cid, slot] : slots_)
        if (cid == id) {
            slot->set(value.get());
            return;
        }
    slots_.emplace_back(id, std::make_unique<ev::Persistent>(value.get()));
}

Value PerCompartment::get() const { return getFor(currentCompartment()->id); }

Value PerCompartment::getFor(uint64_t compartmentId) const {
    for (const auto& [cid, slot] : slots_)
        if (cid == compartmentId) return slot->get();
    return ev::undefined();
}

void PerCompartment::forEachFunction(const std::function<void(Value fn)>& call) const {
    std::vector<std::pair<uint64_t, ev::Persistent>> fns;
    for (const auto& [cid, slot] : slots_)
        if (ev::isFunction(slot->get())) fns.emplace_back(cid, ev::Persistent(slot->get()));
    for (auto& [cid, fn] : fns) {
        Compartment* c = compartmentById(cid);
        if (!c) continue;
        CompartmentScope scope(c);
        if (scope.entered()) call(fn.get());
    }
}

void PerCompartment::drop(uint64_t compartmentId) {
    slots_.erase(std::remove_if(slots_.begin(), slots_.end(),
                                [compartmentId](const auto& s) { return s.first == compartmentId; }),
                 slots_.end());
}

// ---- promise jobs (bronze's job-context hooks) ------------------------------
// A promise job runs in the compartment that subscribed it (a `then`, an
// `await` in a frame's script), as NewPromiseReactionJob runs in its handler's
// realm. The checkpoint itself runs wherever the host drains it, so each job
// carries its compartment (id + 1; 0 is "none") and enters it.

namespace {

struct JobEntryState {
    bool pushed = false;
    bool noYield = false;
};
thread_local std::vector<JobEntryState> s_jobEntered;

uint64_t captureJobContext() {
    if (!onMainThread()) return 0;
    return currentCompartmentId() + 1;
}

Value deadJobErrorSentinel() {
    auto& st = compState();
    if (!st.deadJobError) {
        // Construct the sentinel in the host app realm so it always belongs to
        // a live realm even when aborted from a dying child compartment.
        CompartmentScope appScope(&st.app);
        ev::CallResult err = ev::catchThrow([]() -> Value {
            return ev::throwTypeError("compartment stopped");
        });
        st.deadJobError = std::make_unique<ev::Persistent>(err.value);
    }
    return st.deadJobError->get();
}

void enterJobContext(uint64_t context) {
    JobEntryState st;
    if (context != 0 && onMainThread()) {
        Compartment* c = compartmentById(context - 1);
        // Fail closed when the subscribing compartment has stopped or died:
        // native host functions (and .bind() wrappers over them) have
        // realmSlot == 0 and would otherwise execute in the caller's (e.g.
        // host app's) realm with host permissions! Throwing the unforgeable
        // sentinel before pushing to s_jobEntered aborts contextCall cleanly
        // before bronze_dynamic_call without turning a stopped appview's
        // cancelled microtasks into fatal host unhandledrejection events.
        if (!c || c->dying || !c->realm) {
            ev::throwValue(deadJobErrorSentinel());
        }
        if (ev::currentRealm() != c->realm) {
            ev::enterRealm(c->realm);
            compState().entered.push_back(c->realm);
            st.pushed = true;
            if (ev::runningCompartment() != nullptr) {
                ev::beginNoYield();
                st.noYield = true;
            }
        }
    }
    s_jobEntered.push_back(st);
}

void leaveJobContext(uint64_t) {
    if (s_jobEntered.empty()) return;
    const JobEntryState st = s_jobEntered.back();
    s_jobEntered.pop_back();
    if (st.pushed) {
        if (st.noYield) ev::endNoYield();
        compState().entered.pop_back();
        ev::exitRealm();
    }
}

}  // namespace

void installJobCompartmentHooks() {
    // Through brokit, so that AsyncLocalStorage follows promises too.
    brokit::api::enableAsyncContext(&captureJobContext, &enterJobContext, &leaveJobContext);
}

bool isDeadCompartmentJobError(Value v) {
    if (!onMainThread()) return false;
    auto* st = hostContext().slotIfPresent<HostCompartmentState>(HostSlot::Compartments);
    return st && st->deadJobError && ev::toBits(v) == ev::toBits(st->deadJobError->get());
}

bool onPageRealmThread() { return onMainThread(); }

bool firstInRealm(const void* key) {
    return realmKeys()[ev::currentRealm()].insert(key).second;
}

std::string compartmentLogPrefix() {
    Compartment* c = currentCompartment();
    if (!c || c->kind == CompartmentKind::App) return {};
    return std::string("[") + compartmentKindName(c->kind) + " " + c->name + "] ";
}

}  // namespace bro::bronze_host
