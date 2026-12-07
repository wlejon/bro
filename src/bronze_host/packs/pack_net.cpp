// Optional capability pack: net (bro_net + bro_steam / bro.net + bro.steam).

#include "bronze_host/host_extensions.h"
#include "bronze_host/packs/pack_net_internal.h"

#include "bronze_host/host_bro_namespaces.h"
#include "bronze_host/host_js_modules.h"
#include "engine/engine.h"
#include "net/bronze_api/net_rollback_api.h"
#include "net/net_service.h"
#include "steam/steam_service.h"

#include <memory>
#include <mutex>
#include <unordered_map>

namespace bro::bronze_host {

namespace {

struct EngineNetServices {
    std::unique_ptr<net::NetService> net;
    std::unique_ptr<steam::SteamService> steam;
    bool hooksRegistered = false;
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
    std::unique_ptr<net::NetService> net;
    std::unique_ptr<steam::SteamService> steam;
    {
        auto& s = serviceStore();
        std::lock_guard<std::mutex> lock(s.mu);
        auto it = s.byEngine.find(&engine);
        if (it == s.byEngine.end()) return;
        net = std::move(it->second.net);
        steam = std::move(it->second.steam);
        s.byEngine.erase(it);
    }
    engine.setSubsystemActive("net", false);
    engine.setSubsystemActive("steam", false);
    // Destroy outside lock.
    net.reset();
    steam.reset();
}

void registerCleanupHooksLocked(engine::Engine& engine, EngineNetServices& entry) {
    if (entry.hooksRegistered) return;
    entry.hooksRegistered = true;
    engine.addBackgroundStopHook([&engine] { destroyServicesFor(engine); });
    engine.addShutdownHook([&engine] { destroyServicesFor(engine); });
}

void attachNetEngine(engine::Engine& engine) {
    setNetPollHooks(&pollNetPackImpl, &releaseNetStatePackImpl);
    setSteamHooks(&drainSteamEventsPackImpl, &cleanupSteamBindingsPackImpl);
    engine.setSubsystemActive("net", false);
    engine.setSubsystemActive("steam", false);
}

void installNetRealm(engine::Engine*) {
    setNetPollHooks(&pollNetPackImpl, &releaseNetStatePackImpl);
    installNetSyncModule();
    ev::GlobalValue broG = ev::globalValue("bro");
    if (broG.found && ev::isObject(broG.value)) {
        ev::Persistent broRoot(broG.value);
        installNetApi(broRoot.get());
        installNetRollbackExtensions();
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
    ev::GlobalValue broG = ev::globalValue("bro");
    if (broG.found && ev::isObject(broG.value)) {
        ev::Persistent broRoot(broG.value);
        installNetApi(broRoot.get());
        installNetRollbackExtensions();
    }
}

const PackExtension* netExtension() {
    static const PackExtension kExt{
        .name = "net",
        .onEngineAttach = &attachNetEngine,
        .installRealm = &installNetRealm,
        .installSecondary = &installSteamRealm,
        .installWorker = &installNetWorker,
        .tickWorker = nullptr,
        .shutdownWorker = nullptr,
        .shutdownForReload = nullptr,
    };
    return &kExt;
}

}  // namespace

net::NetService* netServiceFor(engine::Engine& engine) {
    bool created = false;
    net::NetService* out = nullptr;
    {
        auto& s = serviceStore();
        std::lock_guard<std::mutex> lock(s.mu);
        auto& entry = s.byEngine[&engine];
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

steam::SteamService* steamServiceFor(engine::Engine& engine) {
    bool created = false;
    steam::SteamService* out = nullptr;
    {
        auto& s = serviceStore();
        std::lock_guard<std::mutex> lock(s.mu);
        auto& entry = s.byEngine[&engine];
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
