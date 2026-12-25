// Optional capability pack: net (bro_net + bro_steam / bro.net + bro.steam).

#include "bronze_host/host_extensions.h"
#include "bronze_host/packs/pack_net_internal.h"

#include "bronze_host/host_bro_namespaces.h"
#include "bronze_host/host_js_modules.h"
#include "bronze_host/host_rtc.h"
#include "engine/engine.h"
#include "net/bronze_api/net_capsule_api.h"
#include "net/net_service.h"
#include "steam/steam_service.h"

#include <memory>
#include <mutex>
#include <unordered_map>

extern "C" void bro_net_sync_main();

namespace bro::bronze_host {

namespace {

void installNetSyncModule() {
    bronze::embed::runEntry(bro_net_sync_main);
    adoptGlobalProperty("__bro_net_sync");
}

struct EngineNetServices {
    std::unique_ptr<net::NetService> net;
    std::unique_ptr<steam::SteamService> steam;
    bool hooksRegistered = false;
    bool shuttingDown = false;
};

struct NetServiceStore {
    std::mutex mu;
    std::unordered_map<const engine::Engine*, EngineNetServices> byEngine;
};

NetServiceStore& serviceStore() {
    static auto* s = new NetServiceStore();
    return *s;
}

void destroyServicesFor(engine::Engine& engine) {
    // Release main-thread JS subscriber wrappers before destroying the services
    // so poll/cleanup hooks never dereference freed subscriber pointers.
    releaseNetStatePackImpl();
    cleanupSteamBindingsPackImpl();
    std::unique_ptr<net::NetService> net;
    std::unique_ptr<steam::SteamService> steam;
    {
        auto& s = serviceStore();
        std::lock_guard<std::mutex> lock(s.mu);
        auto it = s.byEngine.find(&engine);
        if (it == s.byEngine.end()) return;
        it->second.shuttingDown = true;
        net = std::move(it->second.net);
        steam = std::move(it->second.steam);
    }
    engine.setSubsystemActive("net", false);
    engine.setSubsystemActive("steam", false);
    // Destroy outside lock.
    net.reset();
    steam.reset();
}

void eraseEngineRecord(engine::Engine& engine) {
    destroyServicesFor(engine);
    auto& s = serviceStore();
    std::lock_guard<std::mutex> lock(s.mu);
    s.byEngine.erase(&engine);
}

void registerCleanupHooksLocked(engine::Engine& engine, EngineNetServices& entry) {
    if (entry.hooksRegistered) return;
    entry.hooksRegistered = true;
    engine.addBackgroundStopHook([&engine] { destroyServicesFor(engine); });
    engine.addShutdownHook([&engine] { eraseEngineRecord(engine); });
}

void attachNetEngine(engine::Engine& engine) {
    setNetPollHooks(&pollNetPackImpl, &releaseNetStatePackImpl);
    setSteamHooks(&drainSteamEventsPackImpl, &cleanupSteamBindingsPackImpl);
    engine.setSubsystemActive("net", false);
    engine.setSubsystemActive("steam", false);
}

void installNetRealm(engine::Engine* engine) {
    setNetPollHooks(&pollNetPackImpl, &releaseNetStatePackImpl);
    installNetSyncModule();
    installRtcModule();
    static engine::Engine* s_hooked = nullptr;
    if (engine && s_hooked != engine) {
        s_hooked = engine;
        engine->addBackgroundStopHook([] {
            closeRtcConnections();
            s_hooked = nullptr;
        });
    }
    ev::GlobalValue broG = ev::globalValue("bro");
    if (broG.found && ev::isObject(broG.value)) {
        ev::Persistent broRoot(broG.value);
        installNetApi(broRoot.get());
        installNetCapsules();
    }
}

void installSteamRealm(engine::Engine*) {
    setSteamHooks(&drainSteamEventsPackImpl, &cleanupSteamBindingsPackImpl);
    ev::GlobalValue broG = ev::globalValue("bro");
    if (!broG.found || !ev::isObject(broG.value)) return;
    ev::Persistent b(broG.value);
    ev::Persistent steam(makeBroSteamValue());
    ev::setProperty(b.get(), "steam", steam.get());
}

void installNetWorker() {
    setNetPollHooks(&pollNetPackImpl, &releaseNetStatePackImpl);
    installNetSyncModule();
    installRtcTransforms(/*worker=*/true);
    ev::GlobalValue broG = ev::globalValue("bro");
    if (broG.found && ev::isObject(broG.value)) {
        ev::Persistent broRoot(broG.value);
        installNetApi(broRoot.get());
        installNetCapsules();
    }
}

const PackExtension* netExtension() {
    static const PackExtension kExt{
        .name = "net",
        .onEngineAttach = &attachNetEngine,
        .installRealm = &installNetRealm,
        .installSecondary = &installSteamRealm,
        .installWorker = &installNetWorker,
        .tickWorker = &tickRtcTransforms,
        .shutdownWorker = &releaseNetStatePackImpl,
        .shutdownForReload = &resetRtcModule,
    };
    return &kExt;
}

}  // namespace

net::NetService* existingNetServiceFor(engine::Engine& engine) {
    auto& s = serviceStore();
    std::lock_guard<std::mutex> lock(s.mu);
    auto it = s.byEngine.find(&engine);
    if (it == s.byEngine.end() || it->second.shuttingDown) return nullptr;
    return it->second.net.get();
}

net::NetService* netServiceFor(engine::Engine& engine) {
    bool created = false;
    net::NetService* out = nullptr;
    {
        auto& s = serviceStore();
        std::lock_guard<std::mutex> lock(s.mu);
        auto& entry = s.byEngine[&engine];
        if (entry.shuttingDown) return nullptr;
        if (!entry.net) {
            entry.net = std::make_unique<net::NetService>();
            created = true;
            registerCleanupHooksLocked(engine, entry);
        }
        out = entry.net.get();
    }
    if (created) engine.setSubsystemActive("net", true);
    return out;
}

steam::SteamService* existingSteamServiceFor(engine::Engine& engine) {
    auto& s = serviceStore();
    std::lock_guard<std::mutex> lock(s.mu);
    auto it = s.byEngine.find(&engine);
    if (it == s.byEngine.end() || it->second.shuttingDown) return nullptr;
    return it->second.steam.get();
}

steam::SteamService* steamServiceFor(engine::Engine& engine) {
    bool created = false;
    steam::SteamService* out = nullptr;
    {
        auto& s = serviceStore();
        std::lock_guard<std::mutex> lock(s.mu);
        auto& entry = s.byEngine[&engine];
        if (entry.shuttingDown) return nullptr;
        if (!entry.steam) {
            entry.steam = std::make_unique<steam::SteamService>();
            created = true;
            registerCleanupHooksLocked(engine, entry);
        }
        out = entry.steam.get();
    }
    if (created) engine.setSubsystemActive("steam", true);
    return out;
}

}  // namespace bro::bronze_host

BRO_DEFINE_PACK_ENTRY(net, bro::bronze_host::netExtension)
