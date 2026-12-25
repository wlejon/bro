#pragma once
// Runtime extension and modular capability pack registry.
//
// Core subsystems (`core_media`, `core_compute`, `core_world`, `core_desktop`)
// are always compiled into `bro_bronze_host`. The 8 optional capability packs
// (`flora`, `lm`, `soundml`, `vision`, `diffusion`, `net`, `remote`, `wl`)
// are either lazy-loaded sidecar shared libraries (`libbro_ext_<pack>`,
// default on Linux/macOS) or statically linked into `bro_bronze_host` (Windows
// and standalone static embedders) depending on `BRO_SHARED_PACKS` / `BRO_PACKS`.

#include "embed/embed.h"

#include <functional>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <vector>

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

// Gives a sibling library its path resolver, once per process: the resolver is a
// std::function the library holds for every thread, and each worker realm
// installs the library on its own thread, so workers starting together must not
// assign it under one another (or under one already loading a file).
template <auto Set, auto Resolve>
void setPathResolverOnce() {
    static std::once_flag once;
    std::call_once(once, [] { Set(Resolve); });
}

// Active engine recorded for the current main realm (used by core installers
// and packs).
engine::Engine* activeExtensionEngine();

// Every core sibling library's JS API, installed exactly once PER REALM onto
// the roots installBroRoots has just published (main realm and each child
// compartment). host_extensions.cpp and packs/core_*.cpp are the only places
// in bro that call a sibling's install*(); none of them survives a second
// call on the same thread.
void installCoreApis(engine::Engine& engine);
void installCoreMediaApis(engine::Engine& engine, bool installHooks);
void installCoreComputeApis(engine::Engine& engine, bool installHooks);
void installCoreWorldApis(engine::Engine& engine, bool installHooks);
void installCoreDesktopApis(engine::Engine& engine, bool installHooks);

// Mount unavailable stubs on `bro` for any optional pack that is disabled or
// not installed in this build/runtime directory.
void mountUnavailablePackNamespaces(engine::Engine& engine, bronze::Value broRoot);
void mountUnavailableWorkerPackNamespaces(bronze::Value broRoot);

// The Worker realm's share: the core siblings and enabled packs whose state
// is per thread, installed on the calling worker's thread over its own roots
// (from installWorkerBroRoot). The tick pumps the calling thread's async jobs
// from the worker's loop; the shutdown, at worker exit before its realm goes,
// stops the async jobs that need an explicit join (diffusion).
// A worker's packs install on its first touch of one of their names
// (deferWorkerPacks); the tick and shutdown reach those it installed.
void installWorkerCoreAndPackApis();
// Ends the idle wait of the calling thread's loop, the main one's or a
// Worker's: for a job's own thread to call once it has something for that
// loop's tick. Callable from any thread, also after the loop has ended.
std::function<void()> threadLoopWake();
void tickWorkerCoreAndPackApis();
void shutdownWorkerCoreAndPackApis();
// The packs a worker may install, in catalog order; a pack's prerequisites
// and its worker namespaces on `bro`.
std::vector<std::string> workerPacks();
std::vector<const char*> packPrereqs(std::string_view pack);
std::vector<const char*> workerPackNamespaces(std::string_view pack);
// Load `pack` (and its prerequisites) and install it on the calling worker's
// thread, once. False when the worker may not have it.
bool installWorkerPack(std::string_view pack);
// (host_js_modules.cpp) The worker's pack namespaces and globals as
// accessors that install their pack on first touch.
void deferWorkerPacks();

// Optional pack cross-boundary hooks (registered by the `net` and `vision`
// packs when loaded; no-ops or clear errors when absent).
void setNetPollHooks(void (*pollFn)(), void (*releaseFn)());
void setSteamHooks(void (*drainFn)(), void (*cleanupFn)());

using VisionProbeFn = bronze::Value (*)(bronze::Value, std::span<const bronze::Value>);
void setVisionProbeHook(VisionProbeFn fn);
bronze::Value invokeVisionProbe(bronze::Value self, std::span<const bronze::Value> args);

// RTCRtpScriptTransform (the net pack, host_rtc_transform.cpp). `pipe` goes to
// `worker` with what `dataAndTransfer` says, a value and its transfer list;
// false when that is no Worker. There beginRtcTransform makes the event of it,
// undefined when the worker may not have the pack.
bool postRtcTransform(bronze::Value worker, std::shared_ptr<void> pipe, std::span<const bronze::Value> dataAndTransfer);
using RtcTransformFn = bronze::Value (*)(std::shared_ptr<void> pipe, bronze::Value data);
void setRtcTransformHook(RtcTransformFn fn);
bronze::Value beginRtcTransform(std::shared_ptr<void> pipe, bronze::Value data);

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
