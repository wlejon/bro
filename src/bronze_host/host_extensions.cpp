// Runtime extension and modular capability pack registry.
//
// Core subsystems (`core_media`, `core_compute`, `core_world`, `core_desktop`)
// install directly. The 8 optional capability packs (`flora`, `lm`, `soundml`,
// `vision`, `diffusion`, `net`, `remote`, `wl`) are probed via stat()
// when built as sidecar shared libraries (`BRO_SHARED_PACKS=ON`) and dlopen'd
// lazily on first JS touch, or registered statically when built with
// `BRO_SHARED_PACKS=OFF` (Windows and standalone static embedders).

#include "bronze_host/host_extensions.h"
#include "bronze_host/host_context.h"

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
#include <utility>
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

// The packs the calling worker thread installed, in order (a pack's entry
// lives in the registry, which never drops one).
struct WorkerPack {
    std::string name;
    const PackExtension* ext;
};
std::vector<WorkerPack>& workerPacksInstalled() {
    thread_local std::vector<WorkerPack> installed;
    return installed;
}

std::atomic<void (*)()> g_pollNetFn{nullptr};
std::atomic<void (*)()> g_releaseNetFn{nullptr};
std::atomic<void (*)()> g_drainSteamFn{nullptr};
std::atomic<void (*)()> g_cleanupSteamFn{nullptr};
std::atomic<VisionProbeFn> g_visionProbeFn{nullptr};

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

const PackExtension* loadPackLocked(PackRegistry& r, std::unique_lock<std::mutex>& lock, std::string_view pack) {
    ensureStaticPacksRegisteredLocked(r);
    const PackMeta* meta = findPackMeta(pack);
    if (!meta || !meta->platformSupported) return nullptr;

    for (const char* prereq : meta->prereqs) {
        if (!loadPackLocked(r, lock, prereq)) return nullptr;
    }

    const std::string key(pack);
    if (auto it = r.loaded.find(key); it != r.loaded.end()) {
        return &it->second;
    }

#if !defined(_WIN32)
    const std::string path = findSidecarPathLocked(r, pack);
    if (path.empty()) return nullptr;

    // Release mutex across dlopen so the sidecar's constructor can safely call
    // registerPackExtension() without deadlocking; RAII guard ensures relock
    // even if entry() throws.
    void* handle = nullptr;
    std::string dlErr;
    const PackExtension* ext = nullptr;
    {
        struct ScopedUnlock {
            std::unique_lock<std::mutex>& lk;
            explicit ScopedUnlock(std::unique_lock<std::mutex>& l) : lk(l) { lk.unlock(); }
            ~ScopedUnlock() { lk.lock(); }
        } unlockGuard(lock);

        // dlerror() uses a non-thread-safe static buffer on POSIX; serialize
        // dlopen + dlerror across main/worker threads without holding r.mu.
        static std::mutex dlMu;
        {
            std::lock_guard<std::mutex> dlLock(dlMu);
            handle = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
            if (!handle) {
                const char* err = dlerror();
                if (err) dlErr = err;
            }
        }
        using EntryFn = const PackExtension* (*)();
        EntryFn entry = handle ? reinterpret_cast<EntryFn>(dlsym(handle, "bro_pack_extension_v1")) : nullptr;
        ext = entry ? entry() : nullptr;
    }

    if (!handle) {
        LOG_WARN("packs: failed to load %s (%s)", path.c_str(), dlErr.empty() ? "unknown error" : dlErr.c_str());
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
    r.loaded.try_emplace(ext.name, ext);
}

std::string resolveHostAssetPath(const std::string& path) {
    return brokit::api::resolveAssetPath(path);
}

engine::Engine* activeExtensionEngine() { return hostContext().engine; }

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
    if (const PackMeta* meta = findPackMeta(pack)) {
        for (const char* prereq : meta->prereqs) {
            if (!workerAllowsPackLocked(r, prereq)) return false;
        }
    }
    return isPackPresentLocked(r, pack);
}

const PackExtension* ensurePackLoaded(std::string_view pack, bool attachEngine) {
    engine::Engine* eng = attachEngine ? hostContext().engine : nullptr;
    if (eng && !eng->isPackEnabled(pack)) return nullptr;

    const PackExtension* ext = nullptr;
    bool needAttach = false;
    {
        PackRegistry& r = registry();
        std::unique_lock<std::mutex> lock(r.mu);
        if (!attachEngine && !workerAllowsPackLocked(r, pack)) return nullptr;
        ext = loadPackLocked(r, lock, pack);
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
    ext->installRealm(hostContext().engine);
    return true;
}

bool installPackSecondary(std::string_view pack) {
    const PackExtension* ext = ensurePackLoaded(pack, /*attachEngine=*/true);
    if (!ext || !ext->installSecondary) return false;
    ext->installSecondary(hostContext().engine);
    return true;
}

void installCoreApis(engine::Engine& engine) {
    HostContext& ctx = hostContext();
    const bool installHooks = (ctx.coreApisEngine != &engine);
    if (!ctx.engine) ctx.engine = &engine;
    ctx.coreApisEngine = &engine;
    {
        PackRegistry& r = registry();
        std::lock_guard<std::mutex> lock(r.mu);
        ensureStaticPacksRegisteredLocked(r);
        r.workerPacksRestricted = engine.packsRestricted();
        r.workerEnabledPacks = engine.enabledPacks();
    }
    if (installHooks) {
        engine.addShutdownHook([&ctx, &engine] {
            if (ctx.coreApisEngine == &engine) ctx.coreApisEngine = nullptr;
            if (ctx.engine == &engine) ctx.engine = nullptr;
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

    // The packs wait for the worker's first touch of one of their names
    // (deferWorkerPacks, host_js_modules.cpp): loading a pack's library holds
    // the loader's lock, which every other thread's throw and symbol lookup
    // waits on, and a worker that loaded all of them at its start held it
    // through the page's boot.
    workerPacksInstalled().clear();
    deferWorkerPacks();
}

std::vector<std::string> workerPacks() {
    std::vector<std::string> out;
    for (const PackMeta& m : packCatalog()) {
        if (m.supportsWorker && isPackAvailableForWorker(m.name)) out.emplace_back(m.name);
    }
    return out;
}

std::vector<const char*> packPrereqs(std::string_view pack) {
    const PackMeta* m = findPackMeta(pack);
    return m ? m->prereqs : std::vector<const char*>{};
}

std::vector<const char*> workerPackNamespaces(std::string_view pack) {
    const PackMeta* m = findPackMeta(pack);
    return m ? m->workerNamespaces : std::vector<const char*>{};
}

bool installWorkerPack(std::string_view pack) {
    auto& installed = workerPacksInstalled();
    for (const WorkerPack& p : installed) {
        if (p.name == pack) return true;
    }
    if (!isPackAvailableForWorker(pack)) return false;
    // A pack's prerequisites first, as the catalog order installed them.
    for (const char* prereq : packPrereqs(pack)) {
        if (!installWorkerPack(prereq)) return false;
    }
    const PackExtension* ext = ensurePackLoaded(pack, /*attachEngine=*/false);
    if (!ext) return false;
    installed.push_back({std::string(pack), ext});
    if (ext->installWorker) ext->installWorker();
    return true;
}

void tickWorkerCoreAndPackApis() {
    tickWorkerCoreMediaApis();
    // Only the packs this worker installed: their jobs are this thread's.
    // (By index: a tick may run JS that installs another.)
    auto& installed = workerPacksInstalled();
    for (size_t i = 0; i < installed.size(); ++i) {
        if (installed[i].ext->tickWorker) installed[i].ext->tickWorker();
    }
}

void shutdownWorkerCoreAndPackApis() {
    std::vector<void (*)()> downs;
    for (const WorkerPack& p : workerPacksInstalled()) {
        if (p.ext->shutdownWorker) downs.push_back(p.ext->shutdownWorker);
    }
    workerPacksInstalled().clear();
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

namespace {
std::atomic<RtcTransformFn> g_rtcTransformFn{nullptr};
}  // namespace

void setRtcTransformHook(RtcTransformFn fn) { g_rtcTransformFn.store(fn, std::memory_order_release); }

bronze::Value beginRtcTransform(std::shared_ptr<void> pipe, bronze::Value data) {
    const ev::Persistent root(data);
    ensureNetApi();
    const auto fn = g_rtcTransformFn.load(std::memory_order_acquire);
    return fn ? fn(std::move(pipe), root.get()) : ev::undefined();
}

}  // namespace bro::bronze_host
