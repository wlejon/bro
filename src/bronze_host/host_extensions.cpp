// Runtime extension and modular capability pack registry.
//
// Core subsystems (`core_media`, `core_compute`, `core_world`, `core_desktop`)
// install directly. The 9 optional capability packs (`flora`, `lm`, `soundml`,
// `vision`, `diffusion`, `net`, `remote`, `wl`, `lua`) are probed via stat()
// when built as sidecar shared libraries (`BRO_SHARED_PACKS=ON`) and dlopen'd
// lazily on first JS touch, or registered statically when built with
// `BRO_SHARED_PACKS=OFF` (Windows and standalone static embedders).

#include "bronze_host/host_extensions.h"

#include "bronze_host/bronze_host.h"
#include "bronze_host/host_bro_namespaces.h"
#include "bronze_host/host_js_modules.h"
#include "bronze_host/host_natives.h"
#include "bronze_host/host_solve.h"
#include "engine/engine.h"
#include "api/api.h"  // brokit::api::resolveAssetPath
#include "util/exe_dir.h"
#include "util/log.h"

#include <algorithm>
#include <atomic>
#include <filesystem>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#if !defined(_WIN32)
#include <dlfcn.h>
#endif

// Static pack entry points (declared only when compiled in static pack mode).
#ifdef BRO_STATIC_PACK_FLORA
extern "C" const bro::bronze_host::PackExtension* bro_pack_extension_flora();
#endif
#ifdef BRO_STATIC_PACK_LM
extern "C" const bro::bronze_host::PackExtension* bro_pack_extension_lm();
#endif
#ifdef BRO_STATIC_PACK_SOUNDML
extern "C" const bro::bronze_host::PackExtension* bro_pack_extension_soundml();
#endif
#ifdef BRO_STATIC_PACK_VISION
extern "C" const bro::bronze_host::PackExtension* bro_pack_extension_vision();
#endif
#ifdef BRO_STATIC_PACK_DIFFUSION
extern "C" const bro::bronze_host::PackExtension* bro_pack_extension_diffusion();
#endif
#ifdef BRO_STATIC_PACK_NET
extern "C" const bro::bronze_host::PackExtension* bro_pack_extension_net();
#endif
#ifdef BRO_STATIC_PACK_REMOTE
extern "C" const bro::bronze_host::PackExtension* bro_pack_extension_remote();
#endif
#ifdef BRO_STATIC_PACK_WL
extern "C" const bro::bronze_host::PackExtension* bro_pack_extension_wl();
#endif
#ifdef BRO_STATIC_PACK_LUA
extern "C" const bro::bronze_host::PackExtension* bro_pack_extension_lua();
#endif

namespace bro::bronze_host {

namespace {

namespace fs = std::filesystem;

struct PackMeta {
    const char* name;
    std::vector<const char*> prereqs;
    std::vector<const char*> namespaces;
    std::vector<const char*> workerNamespaces;
    bool supportsWorker = false;
    bool platformSupported = true;
    const char* platformReason = nullptr;
};

const std::vector<PackMeta>& packCatalog() {
    static const std::vector<PackMeta> kCatalog = {
        {"flora", {}, {"flora"}, {"flora"}, true, true, nullptr},
        {"lm", {}, {"lm"}, {"lm"}, true, true, nullptr},
        {"soundml", {"lm"},
         {"stt", "tts", "diar", "rave", "music", "wake", "kws", "sense", "gesture", "listen"},
         {"stt", "tts", "diar", "rave", "music"},
         true, true, nullptr},
        {"vision", {}, {"vision"}, {"vision"}, true, true, nullptr},
        {"diffusion", {"lm", "vision"},
         {"diffusion", "triposplat", "motion"},
         {"diffusion", "triposplat", "motion"},
         true, true, nullptr},
        {"net", {}, {"net", "steam"}, {"net"}, true, true, nullptr},
        {"remote", {}, {"remote"}, {}, false,
#if defined(__APPLE__)
         false, "only available on Linux and Windows"
#else
         true, nullptr
#endif
        },
        {"wl", {}, {"wl"}, {}, false,
#if defined(__linux__)
         true, nullptr
#else
         false, "only available on Linux"
#endif
        },
        {"lua", {}, {"lua"}, {"lua"}, true, true, nullptr},
    };
    return kCatalog;
}

const PackMeta* findPackMeta(std::string_view name) {
    for (const auto& m : packCatalog()) {
        if (m.name == name) return &m;
    }
    return nullptr;
}

struct PackRegistry {
    std::mutex mu;
    bool staticRegistered = false;
    std::unordered_map<std::string, PackExtension> loaded;
    std::unordered_map<std::string, std::string> resolvedSidecarPaths;
    std::unordered_set<std::string> missingSidecars;
    std::unordered_map<const engine::Engine*, std::unordered_set<std::string>> attachedByEngine;

    // Snapshot of the active engine's pack allowlist for worker threads.
    bool workerPacksRestricted = false;
    std::vector<std::string> workerEnabledPacks;
};

PackRegistry& registry() {
    static auto* r = new PackRegistry();
    return *r;
}

engine::Engine* g_activeEngine = nullptr;

std::atomic<void (*)()> g_pollNetFn{nullptr};
std::atomic<void (*)()> g_releaseNetFn{nullptr};
std::atomic<void (*)()> g_drainSteamFn{nullptr};
std::atomic<void (*)()> g_cleanupSteamFn{nullptr};
std::atomic<VisionProbeFn> g_visionProbeFn{nullptr};
std::mutex g_luaMu;
LuaEvaluator g_luaEval;

void ensureStaticPacksRegisteredLocked(PackRegistry& r) {
    if (r.staticRegistered) return;
    r.staticRegistered = true;
    auto reg = [&](const PackExtension* ext) {
        if (ext && ext->name && !r.loaded.count(ext->name)) {
            r.loaded.emplace(ext->name, *ext);
        }
    };
#ifdef BRO_STATIC_PACK_FLORA
    reg(bro_pack_extension_flora());
#endif
#ifdef BRO_STATIC_PACK_LM
    reg(bro_pack_extension_lm());
#endif
#ifdef BRO_STATIC_PACK_SOUNDML
    reg(bro_pack_extension_soundml());
#endif
#ifdef BRO_STATIC_PACK_VISION
    reg(bro_pack_extension_vision());
#endif
#ifdef BRO_STATIC_PACK_DIFFUSION
    reg(bro_pack_extension_diffusion());
#endif
#ifdef BRO_STATIC_PACK_NET
    reg(bro_pack_extension_net());
#endif
#ifdef BRO_STATIC_PACK_REMOTE
    reg(bro_pack_extension_remote());
#endif
#ifdef BRO_STATIC_PACK_WL
    reg(bro_pack_extension_wl());
#endif
#ifdef BRO_STATIC_PACK_LUA
    reg(bro_pack_extension_lua());
#endif
    (void)reg;
}

#if !defined(_WIN32)
std::string findSidecarPathLocked(PackRegistry& r, std::string_view pack) {
    const std::string key(pack);
    if (auto it = r.resolvedSidecarPaths.find(key); it != r.resolvedSidecarPaths.end()) {
        return it->second;
    }
    if (r.missingSidecars.count(key)) return {};

#if defined(__APPLE__)
    const std::string fname = "libbro_ext_" + key + ".dylib";
#else
    const std::string fname = "libbro_ext_" + key + ".so";
#endif
    std::error_code ec;
    const std::string dirs[] = {util::engineDir(), util::executableDir()};
    for (const std::string& dir : dirs) {
        if (dir.empty()) continue;
        fs::path cand = fs::path(dir) / fname;
        if (fs::is_regular_file(cand, ec)) {
            std::string resolved = cand.string();
            r.resolvedSidecarPaths.emplace(key, resolved);
            return resolved;
        }
    }
    r.missingSidecars.insert(key);
    return {};
}
#endif

bool workerAllowsPackLocked(const PackRegistry& r, std::string_view pack) {
    if (!r.workerPacksRestricted) return true;
    for (const auto& p : r.workerEnabledPacks) {
        if (p == pack) return true;
    }
    return false;
}

bool isPackPresentLocked(PackRegistry& r, std::string_view pack) {
    ensureStaticPacksRegisteredLocked(r);
    const PackMeta* meta = findPackMeta(pack);
    if (!meta || !meta->platformSupported) return false;
    for (const char* prereq : meta->prereqs) {
        if (!isPackPresentLocked(r, prereq)) return false;
    }
    if (r.loaded.count(std::string(pack))) return true;
#if !defined(_WIN32)
    return !findSidecarPathLocked(r, pack).empty();
#else
    return false;
#endif
}

const PackExtension* loadPackLocked(PackRegistry& r, std::string_view pack) {
    ensureStaticPacksRegisteredLocked(r);
    const PackMeta* meta = findPackMeta(pack);
    if (!meta || !meta->platformSupported) return nullptr;

    for (const char* prereq : meta->prereqs) {
        if (!loadPackLocked(r, prereq)) return nullptr;
    }

    const std::string key(pack);
    if (auto it = r.loaded.find(key); it != r.loaded.end()) {
        return &it->second;
    }

#if !defined(_WIN32)
    const std::string path = findSidecarPathLocked(r, pack);
    if (path.empty()) return nullptr;

    // Release mutex across dlopen so the sidecar's constructor can safely call
    // registerPackExtension() without deadlocking.
    r.mu.unlock();
    void* handle = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
    const char* dlErr = handle ? nullptr : dlerror();
    using EntryFn = const PackExtension* (*)();
    EntryFn entry = handle ? reinterpret_cast<EntryFn>(dlsym(handle, "bro_pack_extension_v1")) : nullptr;
    const PackExtension* ext = entry ? entry() : nullptr;
    r.mu.lock();

    if (!handle) {
        LOG_WARN("packs: failed to load %s (%s)", path.c_str(), dlErr ? dlErr : "unknown error");
        r.missingSidecars.insert(key);
        return nullptr;
    }
    if (ext && ext->name && !r.loaded.count(key)) {
        r.loaded.emplace(key, *ext);
    }
    auto it = r.loaded.find(key);
    return it != r.loaded.end() ? &it->second : nullptr;
#else
    return nullptr;
#endif
}

}  // namespace

void registerPackExtension(const PackExtension& ext) {
    if (!ext.name) return;
    PackRegistry& r = registry();
    std::lock_guard<std::mutex> lock(r.mu);
    r.loaded[ext.name] = ext;
}

std::string resolveHostAssetPath(const std::string& path) {
    return brokit::api::resolveAssetPath(path);
}

engine::Engine* activeExtensionEngine() { return g_activeEngine; }

bool isPackAvailable(engine::Engine* engine, std::string_view pack) {
    if (engine && !engine->isPackEnabled(pack)) return false;
    PackRegistry& r = registry();
    std::lock_guard<std::mutex> lock(r.mu);
    return isPackPresentLocked(r, pack);
}

bool isPackAvailableForWorker(std::string_view pack) {
    PackRegistry& r = registry();
    std::lock_guard<std::mutex> lock(r.mu);
    if (!workerAllowsPackLocked(r, pack)) return false;
    return isPackPresentLocked(r, pack);
}

const PackExtension* ensurePackLoaded(std::string_view pack, bool attachEngine) {
    engine::Engine* eng = attachEngine ? g_activeEngine : nullptr;
    if (eng && !eng->isPackEnabled(pack)) return nullptr;

    const PackExtension* ext = nullptr;
    bool needAttach = false;
    {
        PackRegistry& r = registry();
        std::lock_guard<std::mutex> lock(r.mu);
        if (!attachEngine && !workerAllowsPackLocked(r, pack)) return nullptr;
        ext = loadPackLocked(r, pack);
        if (ext && eng && ext->onEngineAttach) {
            auto& attached = r.attachedByEngine[eng];
            if (!attached.count(ext->name)) {
                attached.insert(ext->name);
                needAttach = true;
            }
        }
    }
    if (needAttach && ext && ext->onEngineAttach && eng) {
        ext->onEngineAttach(*eng);
    }
    return ext;
}

bool installPackRealm(std::string_view pack) {
    const PackExtension* ext = ensurePackLoaded(pack, /*attachEngine=*/true);
    if (!ext || !ext->installRealm) return false;
    ext->installRealm(g_activeEngine);
    return true;
}

bool installPackSecondary(std::string_view pack) {
    const PackExtension* ext = ensurePackLoaded(pack, /*attachEngine=*/true);
    if (!ext || !ext->installSecondary) return false;
    ext->installSecondary(g_activeEngine);
    return true;
}

void installCoreApis(engine::Engine& engine) {
    const bool installHooks = (g_activeEngine != &engine);
    if (!g_activeEngine) g_activeEngine = &engine;
    {
        PackRegistry& r = registry();
        std::lock_guard<std::mutex> lock(r.mu);
        ensureStaticPacksRegisteredLocked(r);
        r.workerPacksRestricted = engine.packsRestricted();
        r.workerEnabledPacks = engine.enabledPacks();
    }
    if (installHooks) {
        engine.addShutdownHook([&engine] {
            if (g_activeEngine == &engine) g_activeEngine = nullptr;
            PackRegistry& r = registry();
            std::lock_guard<std::mutex> lock(r.mu);
            r.attachedByEngine.erase(&engine);
        });
    }

    installCoreMediaApis(engine, installHooks);
    installCoreComputeApis(engine, installHooks);
    installCoreWorldApis(engine, installHooks);
    installCoreDesktopApis(engine, installHooks);
}

void mountUnavailablePackNamespaces(engine::Engine& engine, bronze::Value broRoot) {
    ev::Persistent root(broRoot);
    auto setStub = [&](const char* ns, const std::string& reason) {
        ev::Persistent stub(makeUnavailableNamespace(ns, reason));
        root.set(ev::setProperty(root.get(), ns, stub.get()));
    };

    for (const PackMeta& m : packCatalog()) {
        if (m.namespaces.empty()) continue;
        if (isPackAvailable(&engine, m.name)) continue;

        std::string reason;
        if (!m.platformSupported && m.platformReason) {
            reason = m.platformReason;
        } else if (!engine.isPackEnabled(m.name)) {
            reason = std::string("runtime pack '") + m.name + "' is not enabled for this app";
        } else {
            reason = std::string("runtime pack '") + m.name + "' is not installed";
        }
        for (const char* ns : m.namespaces) {
            setStub(ns, reason);
        }
    }
}

void mountUnavailableWorkerPackNamespaces(bronze::Value broRoot) {
    ev::Persistent root(broRoot);
    for (const PackMeta& m : packCatalog()) {
        if (m.workerNamespaces.empty()) continue;
        if (isPackAvailableForWorker(m.name)) continue;
        const std::string reason = std::string("runtime pack '") + m.name + "' is not enabled or installed";
        for (const char* ns : m.workerNamespaces) {
            ev::Persistent stub(makeUnavailableNamespace(ns, reason));
            root.set(ev::setProperty(root.get(), ns, stub.get()));
        }
    }
}

void installWorkerCoreAndPackApis() {
    installWorkerCoreMediaApis();
    installWorkerCoreComputeApis();
    installWorkerCoreWorldApis();

    for (const PackMeta& m : packCatalog()) {
        if (!m.supportsWorker) continue;
        if (!isPackAvailableForWorker(m.name)) continue;
        if (const PackExtension* ext = ensurePackLoaded(m.name, /*attachEngine=*/false)) {
            if (ext->installWorker) ext->installWorker();
        }
    }
}

void tickWorkerCoreAndPackApis() {
    tickWorkerCoreMediaApis();
    std::vector<void (*)()> ticks;
    {
        PackRegistry& r = registry();
        std::lock_guard<std::mutex> lock(r.mu);
        for (const auto& [name, ext] : r.loaded) {
            if (ext.tickWorker && workerAllowsPackLocked(r, name)) {
                ticks.push_back(ext.tickWorker);
            }
        }
    }
    for (auto fn : ticks) fn();
}

void shutdownWorkerCoreAndPackApis() {
    std::vector<void (*)()> downs;
    {
        PackRegistry& r = registry();
        std::lock_guard<std::mutex> lock(r.mu);
        for (const auto& [name, ext] : r.loaded) {
            if (ext.shutdownWorker && workerAllowsPackLocked(r, name)) {
                downs.push_back(ext.shutdownWorker);
            }
        }
    }
    for (auto fn : downs) fn();
    shutdownWorkerCoreMediaApis();
}

void shutdownPackApisForReload() {
    cancelSolveAsyncForReload();
    releaseDynamicsWorlds();

    std::vector<void (*)()> reloadHooks;
    {
        PackRegistry& r = registry();
        std::lock_guard<std::mutex> lock(r.mu);
        for (const auto& [name, ext] : r.loaded) {
            if (ext.shutdownForReload) reloadHooks.push_back(ext.shutdownForReload);
        }
    }
    for (auto fn : reloadHooks) fn();

    shutdownCoreMediaForReload();
    shutdownCoreComputeForReload();
    shutdownCoreWorldForReload();
    shutdownCoreDesktopForReload();
}

void setNetPollHooks(void (*pollFn)(), void (*releaseFn)()) {
    g_pollNetFn.store(pollFn, std::memory_order_release);
    g_releaseNetFn.store(releaseFn, std::memory_order_release);
}

void setSteamHooks(void (*drainFn)(), void (*cleanupFn)()) {
    g_drainSteamFn.store(drainFn, std::memory_order_release);
    g_cleanupSteamFn.store(cleanupFn, std::memory_order_release);
}

void pollNet() {
    if (auto fn = g_pollNetFn.load(std::memory_order_acquire)) fn();
}

void releaseNetState() {
    if (auto fn = g_releaseNetFn.load(std::memory_order_acquire)) fn();
}

void drainSteamEvents() {
    if (auto fn = g_drainSteamFn.load(std::memory_order_acquire)) fn();
}

void cleanupSteamBindings() {
    if (auto fn = g_cleanupSteamFn.load(std::memory_order_acquire)) fn();
}

void setVisionProbeHook(VisionProbeFn fn) {
    g_visionProbeFn.store(fn, std::memory_order_release);
}

bronze::Value invokeVisionProbe(bronze::Value self, std::span<const bronze::Value> args) {
    ensurePackLoaded("vision", /*attachEngine=*/true);
    if (auto fn = g_visionProbeFn.load(std::memory_order_acquire)) {
        return fn(self, args);
    }
    return ev::throwError("__host.visionProbe: 'vision' runtime pack is not available");
}

void setLuaEvaluator(LuaEvaluator eval) {
    std::lock_guard<std::mutex> lock(g_luaMu);
    g_luaEval = eval;
}

bool evalLuaCodeThroughPack(const std::string& code, const std::string& sourceName, std::string& errOut) {
    ensurePackLoaded("lua", /*attachEngine=*/true);
    LuaEvaluator evCopy;
    {
        std::lock_guard<std::mutex> lock(g_luaMu);
        evCopy = g_luaEval;
    }
    if (!evCopy.evalCode) {
        errOut = "Lua scripts require the 'lua' runtime pack";
        return false;
    }
    return evCopy.evalCode(code, sourceName, errOut);
}

bool evalLuaFileThroughPack(const std::string& absPath, std::string& errOut) {
    ensurePackLoaded("lua", /*attachEngine=*/true);
    LuaEvaluator evCopy;
    {
        std::lock_guard<std::mutex> lock(g_luaMu);
        evCopy = g_luaEval;
    }
    if (!evCopy.evalFile) {
        errOut = "Lua scripts require the 'lua' runtime pack";
        return false;
    }
    return evCopy.evalFile(absPath, errOut);
}

// Legacy names kept as thin forwarders so existing callers continue to compile cleanly.
void installSiblingApis(engine::Engine& engine) { installCoreApis(engine); }
void shutdownSiblingApisForReload() { shutdownPackApisForReload(); }
void installWorkerSiblingApis() { installWorkerCoreAndPackApis(); }
void tickWorkerSiblingApis() { tickWorkerCoreAndPackApis(); }
void shutdownWorkerSiblingApis() { shutdownWorkerCoreAndPackApis(); }

}  // namespace bro::bronze_host
