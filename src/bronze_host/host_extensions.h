#pragma once
// Runtime extension and modular capability pack registry.
//
// Core subsystems (`core_media`, `core_compute`, `core_world`, `core_desktop`)
// are always compiled into `bro_bronze_host`. The 9 optional capability packs
// (`flora`, `lm`, `soundml`, `vision`, `diffusion`, `net`, `remote`, `wl`,
// `lua`) are either lazy-loaded sidecar shared libraries (`libbro_ext_<pack>`,
// default on Linux/macOS) or statically linked into `bro_bronze_host` (Windows
// and standalone static embedders) depending on `BRO_SHARED_PACKS` / `BRO_PACKS`.

#include "embed/embed.h"

#include <span>
#include <string>
#include <string_view>

namespace bro::engine {
class Engine;
}

namespace bro::bronze_host {

#if defined(_WIN32)
#define BRO_PACK_EXPORT __declspec(dllexport)
#else
#define BRO_PACK_EXPORT __attribute__((visibility("default")))
#endif

struct PackExtension {
    const char* name = nullptr;
    // Called once per Engine on the main engine thread when the pack is first
    // activated for that Engine (frame pumps, shutdown hooks, path resolvers).
    void (*onEngineAttach)(engine::Engine&) = nullptr;
    // Called per JS realm (main realm or child compartment) when the pack's
    // primary deferred group or gated namespace is first touched.
    void (*installRealm)(engine::Engine*) = nullptr;
    // Optional secondary deferred group in the same pack (e.g. `bro.steam`
    // inside the `net` pack).
    void (*installSecondary)(engine::Engine*) = nullptr;
    // Worker-thread hooks (thread-local state only; never mutate Engine).
    void (*installWorker)() = nullptr;
    void (*tickWorker)() = nullptr;
    void (*shutdownWorker)() = nullptr;
    // Hot-reload cleanup (only called if the pack is currently loaded).
    void (*shutdownForReload)() = nullptr;
};

#if defined(BRO_PACK_SHARED)
#define BRO_DEFINE_PACK_ENTRY(PackId, ExtFn)                                                    \
    extern "C" BRO_PACK_EXPORT const bro::bronze_host::PackExtension* bro_pack_extension_v1() { \
        return ExtFn();                                                                         \
    }                                                                                           \
    namespace {                                                                                 \
    struct PackAutoReg_##PackId {                                                               \
        PackAutoReg_##PackId() {                                                                \
            if (const auto* ext = ExtFn()) bro::bronze_host::registerPackExtension(*ext);       \
        }                                                                                       \
    } g_packAutoReg_##PackId;                                                                   \
    }
#else
#define BRO_DEFINE_PACK_ENTRY(PackId, ExtFn)                                                   \
    extern "C" const bro::bronze_host::PackExtension* bro_pack_extension_##PackId() {          \
        return ExtFn();                                                                        \
    }
#endif

// Register a pack extension (idempotent by pack name; safe from static ctors
// and dlopen).
void registerPackExtension(const PackExtension& ext);

// Whether `pack` is enabled by the Engine (or active worker pack policy) AND
// either already registered or present as a sidecar library beside `libbro`.
// Never calls `dlopen`.
bool isPackAvailable(engine::Engine* engine, std::string_view pack);
bool isPackAvailableForWorker(std::string_view pack);

// Load `pack` (and its prerequisites) if enabled and available, attaching it
// to `activeEngine` once on the main thread. Returns nullptr if disabled or
// absent.
const PackExtension* ensurePackLoaded(std::string_view pack, bool attachEngine = true);

// Invoke `installRealm` / `installSecondary` for `pack`, loading it first if
// needed.
bool installPackRealm(std::string_view pack);
bool installPackSecondary(std::string_view pack);

// Resolve a virtual/app asset path through brokit (shared helper for packs so
// they never need to include brokit's internal `api/api.h` header).
std::string resolveHostAssetPath(const std::string& path);

// Active engine recorded for the current main realm (used by core installers
// and packs).
engine::Engine* activeExtensionEngine();

// Main-realm / child-compartment core installation (replaces installSiblingApis).
void installCoreApis(engine::Engine& engine);
void installCoreMediaApis(engine::Engine& engine, bool installHooks);
void installCoreComputeApis(engine::Engine& engine, bool installHooks);
void installCoreWorldApis(engine::Engine& engine, bool installHooks);
void installCoreDesktopApis(engine::Engine& engine, bool installHooks);

// Mount unavailable stubs on `bro` for any optional pack that is disabled or
// not installed in this build/runtime directory.
void mountUnavailablePackNamespaces(engine::Engine& engine, bronze::Value broRoot);
void mountUnavailableWorkerPackNamespaces(bronze::Value broRoot);

// Worker-realm core + enabled packs lifecycle (replaces *WorkerSiblingApis).
void installWorkerCoreAndPackApis();
void tickWorkerCoreAndPackApis();
void shutdownWorkerCoreAndPackApis();

// Hot-reload cleanup for core + loaded packs (replaces shutdownSiblingApisForReload).
void shutdownPackApisForReload();

// Optional pack cross-boundary hooks (registered by `net`, `vision`, `lua`
// packs when loaded; no-ops or clear errors when absent).
void setNetPollHooks(void (*pollFn)(), void (*releaseFn)());
void setSteamHooks(void (*drainFn)(), void (*cleanupFn)());

using VisionProbeFn = bronze::Value (*)(bronze::Value, std::span<const bronze::Value>);
void setVisionProbeHook(VisionProbeFn fn);
bronze::Value invokeVisionProbe(bronze::Value self, std::span<const bronze::Value> args);

struct LuaEvaluator {
    bool (*evalCode)(const std::string& code, const std::string& sourceName, std::string& errOut) = nullptr;
    bool (*evalFile)(const std::string& absPath, std::string& errOut) = nullptr;
};
void setLuaEvaluator(LuaEvaluator eval);
bool evalLuaCodeThroughPack(const std::string& code, const std::string& sourceName, std::string& errOut);
bool evalLuaFileThroughPack(const std::string& absPath, std::string& errOut);

// Core worker helpers implemented in `packs/core_*.cpp`.
void installWorkerCoreMediaApis();
void tickWorkerCoreMediaApis();
void shutdownWorkerCoreMediaApis();
void installWorkerCoreComputeApis();
void installWorkerCoreWorldApis();
void shutdownCoreMediaForReload();
void shutdownCoreComputeForReload();
void shutdownCoreWorldForReload();
void shutdownCoreDesktopForReload();

}  // namespace bro::bronze_host
