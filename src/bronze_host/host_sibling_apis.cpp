// Sibling library JavaScript API installers (called once per Bronze realm after roots).
// Each installer mounts once onto `bro`; none are re-entrant. Header comments trimmed for file-size compliance; order:
//   brotensor before ML inference stacks; installKernelGpu/Background/Tiles with kernel.

#include "bronze_host/bronze_host.h"
#include "bronze_host/host_js_modules.h"
#include "bronze_host/host_natives.h"
#include "bronze_host/host_solve.h"
#include "engine/engine.h"
#include "util/log.h"
#include "util/main_loop_wake.h"

#include <broaudio/api.h>
#include <brogameagent/api.h>
#include <brogameagent/types.h>
#include "engine/navmesh_subsystem.h"
#include <brotensor/api.h>
#include <brolm/api.h>
#include "api/api.h"  // brokit::api::resolveAssetPath

#include <brosoundml/api.h>
#include "audio_inference/audio_inference.h"
#include <brodiffusion/api.h>
#include <brovisionml/api.h>
#include "bronze_host/host_vision.h"
#include <broflora/api/api.h>
#include "bronze_host/host_kernel_gpu.h"
#include "bronze_host/host_kernel_tensor.h"
#include "bronze_host/host_tiles.h"
#include <brokernel/api.h>
#include "bronze_host/host_voxeldag.h"
#include <bromesh/api.h>
#include "bronze_host/native_scene_internal.h"
#include "dynamics/world.h"
#include <brothemes/api.h>
#include <brosearch/api.h>
#include <brotable/api.h>
#include "bronze_host/host_bro_namespaces.h"
#ifdef __linux__
#include <broseat/api.h>
#endif
#include <brodisplays/api.h>
#include <brocompositor/api.h>
#if defined(_WIN32)
#include <brocompositor/win/shell_backend.h>
#include "platform/window.h"
#elif defined(__APPLE__)
#include <brocompositor/mac/shell_backend.h>
#endif
#ifdef __linux__
#include <browl/api.h>
#endif
#include <broa11y/api.h>
#if !defined(__APPLE__)
#include "bronze_host/host_remote.h"
#endif
#include <broimage/api.h>
#include "render/image_codecs.h"

#include <cmath>
#include <cstdint>
#include <string>
#include <vector>
namespace bro::bronze_host {

namespace {

// A bake's `fromDynamics` (a bro.dynamics World) and `dynamicsMask` (the layers of its
// fixed bodies to read, all when absent).
dynamics::World* bakeWorld(bronze::Value rootVal, uint32_t& mask) {
    bronze::embed::Persistent root(rootVal);
    dynamics::World* world = dynamicsWorld(dynamicsWorldId(bronze::embed::getProperty(root.get(), "fromDynamics")));
    mask = 0xffffffffu;
    bronze::Value mv = bronze::embed::getProperty(root.get(), "dynamicsMask");
    if (bronze::embed::isNumber(mv)) mask = static_cast<uint32_t>(static_cast<int64_t>(bronze::embed::toDouble(mv)));
    return world;
}

bool collectNavGeometry(bronze::Value rootValIn, std::vector<float>& xyz,
                        std::vector<uint32_t>& indices, std::string& err) {
    bronze::embed::Persistent rootVal(rootValIn);
    {
        uint32_t mask = 0;
        if (dynamics::World* world = bakeWorld(rootVal.get(), mask)) world->fixedTriangles(mask, xyz, indices);
    }

    bronze::Value fromTerrainV = bronze::embed::getProperty(rootVal.get(), "fromTerrain");
    if (bronze::embed::isUndefined(fromTerrainV) || bronze::embed::isNull(fromTerrainV)) return true;
    HostTerrainCell* tc = bronze::embed::isObject(fromTerrainV) ? terrainCellOf(fromTerrainV) : nullptr;
    if (!tc) {
        err = "bakeNavMesh: fromTerrain must be a scene.createTerrain() object";
        return false;
    }
    bronze::Value boundsV = bronze::embed::getProperty(rootVal.get(), "terrainBounds");
    if (!bronze::embed::isObject(boundsV)) {
        err = "bakeNavMesh: fromTerrain requires terrainBounds: {minX, minZ, maxX, maxZ}";
        return false;
    }
    bronze::embed::Persistent boundsRoot(boundsV);
    auto readBound = [&](const char* key, float& out) -> bool {
        bronze::Value v = bronze::embed::getProperty(boundsRoot.get(), key);
        if (!bronze::embed::isNumber(v)) return false;
        const double d = bronze::embed::toDouble(v);
        if (!std::isfinite(d)) return false;
        out = static_cast<float>(d);
        return true;
    };
    float minX = 0.0f, minZ = 0.0f, maxX = 0.0f, maxZ = 0.0f;
    if (!readBound("minX", minX) || !readBound("minZ", minZ) ||
        !readBound("maxX", maxX) || !readBound("maxZ", maxZ)) {
        err = "bakeNavMesh: terrainBounds requires finite minX, minZ, maxX, maxZ";
        return false;
    }
    auto readRootFloat = [&](const char* key, float def) -> float {
        bronze::Value v = bronze::embed::getProperty(rootVal.get(), key);
        if (!bronze::embed::isNumber(v)) return def;
        const double d = bronze::embed::toDouble(v);
        return std::isfinite(d) ? static_cast<float>(d) : def;
    };
    float step = readRootFloat("terrainStep", 1.0f);
    if (step <= 0.0f) step = 1.0f;
    float rayStart = readRootFloat("terrainRayStart", 100.0f);
    float rayLength = readRootFloat("terrainRayLength", 200.0f);

    if (maxX < minX || maxZ < minZ) return true;
    const double rawNx = std::floor(static_cast<double>(maxX - minX) / step) + 1.0;
    const double rawNz = std::floor(static_cast<double>(maxZ - minZ) / step) + 1.0;
    if (!(rawNx >= 2.0 && rawNz >= 2.0 && rawNx <= 4096.0 && rawNz <= 4096.0 && rawNx * rawNz <= 4194304.0)) {
        err = "bakeNavMesh: terrain grid dimensions out of range";
        return false;
    }
    const int nx = static_cast<int>(rawNx);
    const int nz = static_cast<int>(rawNz);
    if (nx >= 2 && nz >= 2) {
        uint32_t baseIdx = static_cast<uint32_t>(xyz.size() / 3);
        for (int ix = 0; ix < nx; ++ix) {
            float x = minX + ix * step;
            for (int iz = 0; iz < nz; ++iz) {
                float z = minZ + iz * step;
                float y = 0.0f;
                terrainSampleHeight(tc, x, z, rayStart, rayLength, y);
                xyz.push_back(x);
                xyz.push_back(y);
                xyz.push_back(z);
            }
        }
        for (int ix = 0; ix < nx - 1; ++ix) {
            for (int iz = 0; iz < nz - 1; ++iz) {
                uint32_t v00 = baseIdx + ix * nz + iz;
                uint32_t v01 = baseIdx + ix * nz + (iz + 1);
                uint32_t v10 = baseIdx + (ix + 1) * nz + iz;
                uint32_t v11 = baseIdx + (ix + 1) * nz + (iz + 1);
                indices.push_back(v00);
                indices.push_back(v01);
                indices.push_back(v10);
                indices.push_back(v10);
                indices.push_back(v01);
                indices.push_back(v11);
            }
        }
    }
    return true;
}

bool collectNavObstacles(bronze::Value rootValIn, float minX, float maxX, float minZ, float maxZ,
                         std::vector<brogameagent::AABB>& outBoxes, std::string&) {
    bronze::embed::Persistent rootVal(rootValIn);
    {
        uint32_t mask = 0;
        if (dynamics::World* dyn = bakeWorld(rootVal.get(), mask)) {
            float lo = -1e9f, hi = 1e9f;
            bronze::Value v = bronze::embed::getProperty(rootVal.get(), "dynamicsMinY");
            if (bronze::embed::isNumber(v)) lo = static_cast<float>(bronze::embed::toDouble(v));
            v = bronze::embed::getProperty(rootVal.get(), "dynamicsMaxY");
            if (bronze::embed::isNumber(v)) hi = static_cast<float>(bronze::embed::toDouble(v));
            for (const dynamics::Bounds& b : dyn->fixedBounds(mask)) {
                if (b.max[1] < lo || b.min[1] > hi) continue;
                // A floor under the whole grid blocks nothing.
                if (b.min[0] <= minX && b.max[0] >= maxX && b.min[2] <= minZ && b.max[2] >= maxZ) continue;
                outBoxes.push_back(brogameagent::AABB{0.5f * (b.min[0] + b.max[0]), 0.5f * (b.min[2] + b.max[2]),
                                                      0.5f * (b.max[0] - b.min[0]), 0.5f * (b.max[2] - b.min[2])});
            }
        }
    }
    return true;
}

engine::Engine* g_activeSiblingEngine = nullptr;

void installGameAiHooks() {
    brogameagent::api::NavMeshHooks hooks;
    hooks.registerNavMeshForPump = [](const std::shared_ptr<brogameagent::NavMesh>& m) {
        bro::engine::registerNavMeshForPump(m);
    };
    hooks.collectGeometry = &collectNavGeometry;
    hooks.collectObstacles = &collectNavObstacles;
    brogameagent::api::setNavMeshHooks(hooks);
}

}  // namespace

void installGameAiJsApi() {
    ensureTensorApi();
    brogameagent::api::installGameAi();
}

void installFloraJsApi() {
    ensureMeshApi();
    broflora::api::installFlora();
    adoptGlobalProperty("FloraWorld");
}

void installSearchJsApi() {
    brosearch::api::installSearch();
}

void installTensorJsApi() {
    brotensor::api::installTensor();
    adoptGlobalProperty("GpuTensor");
}

void installLmJsApi() {
    ensureTensorApi();
    brolm::api::installLM();
    for (const char* name : {"AsyncHandle", "QwenTokenizer", "MistralTokenizer", "GemmaTokenizer",
                             "Llama3Tokenizer", "LMModel", "Qwen35Model", "Qwen3VLModel", "NllbModel",
                             "ClipModel", "T5Model", "LayaModel", "ModernBertModel", "Grammar"}) {
        adoptGlobalProperty(name);
    }
}

void installDiffusionJsApi() {
    ensureTensorApi();
    brodiffusion::api::installDiffusion();
}

void installVisionJsApi() {
    ensureTensorApi();
    brovisionml::api::installVision();
    if (g_activeSiblingEngine) installVisionHostOps(g_activeSiblingEngine);
    deferVisionWildlifeMember();
}

void installSoundMlJsApi() {
    ensureAudioApi();
    ensureTensorApi();
    brosoundml::api::installSoundML();
}

void installMeshJsApi() {
    bromesh::api::installMesh();
    bromesh::api::installRigging();
    installSdfGraphGpuExtensions();
}

void installThemesJsApi() {
    bro::themes::api::installThemes();
}

void installA11yJsApi() {
    broa11y::api::installA11y();
}

void installAudioJsApi() {
    broaudio::api::installAudio();
    broaudio::api::installEar();
    deferEarLoadClapMember();
}

#if defined(__APPLE__)
namespace {
std::unique_ptr<brocompositor::mac::ShellBackend> s_macShellBackend;
}  // namespace
#endif

// **The window manager's view of the system starts when a page asks for it.**
// On macOS the shell backend behind `bro.compositor` lists every window of
// every app at creation (report_existing) and watches them: about 90 ms, which
// every windowed app paid before its first frame for a namespace only a desktop
// shell uses. `bro.compositor` is a deferred member (installDeferredModules),
// and its first touch starts this, once per process.
void startCompositorBackend() {
#if defined(__APPLE__)
    static bool s_tried = false;
    engine::Engine* eng = g_activeSiblingEngine;
    if (s_tried || !eng || eng->displayMode() == engine::DisplayMode::Headless) return;
    s_tried = true;
    std::string sErr;
    brocompositor::mac::ShellConfig sCfg; sCfg.recover = true; sCfg.report_existing = true;
    s_macShellBackend = brocompositor::mac::ShellBackend::create(sCfg, &sErr);
    if (!s_macShellBackend) {
        LOG_WARN("brocompositor: mac::ShellBackend::create failed: %s", sErr.c_str());
        return;
    }
    brocompositor::api::setEventQueue(std::shared_ptr<brocompositor::EventQueue>(
        &s_macShellBackend->events(), [](brocompositor::EventQueue*) {}));
    brocompositor::api::setCommandSink([](const std::vector<brocompositor::Command>& cmds) -> size_t {
        return s_macShellBackend ? s_macShellBackend->execute(cmds) : cmds.size();
    });
    if (eng->isDesktopShell()) {
        brocompositor::api::ShellRole role;
        role.is_desktop_shell = [] { return s_macShellBackend != nullptr; };
        role.reserve_edge = [](brocompositor::MonitorId m, brocompositor::Edge e, int32_t t) {
            return s_macShellBackend ? s_macShellBackend->reserve_edge(m, e, t) : brocompositor::kNoReservation;
        };
        role.release_edge = [](brocompositor::ReservationId id) { return s_macShellBackend && s_macShellBackend->release_edge(id); };
        brocompositor::api::setShellRole(std::move(role));
    }
#endif
}

void installSiblingApis(engine::Engine& engine) {
    const bool installHooks = (g_activeSiblingEngine != &engine);
    if (!g_activeSiblingEngine) g_activeSiblingEngine = &engine;
    if (installHooks) {
        engine.addShutdownHook([&engine] {
            if (g_activeSiblingEngine == &engine) g_activeSiblingEngine = nullptr;
        });
    }
    // AudioContext and the node classes need no root; bro.mic mounts onto
    // the `bro` root and re-sets the global to the object it found.
    broaudio::api::setAudioEngineProvider([]() -> broaudio::Engine* {
        return g_activeSiblingEngine ? g_activeSiblingEngine->audioEngine() : nullptr;
    });
    broaudio::api::setPathResolver(&brokit::api::resolveAssetPath);
    broaudio::api::installMic();
    installGameAiHooks();
    bromesh::api::setPathResolver(&brokit::api::resolveAssetPath);
    brotensor::api::setPathResolver(&brokit::api::resolveAssetPath);
    brolm::api::setPathResolver(&brokit::api::resolveAssetPath);
    if (installHooks) {
        engine.addFramePump([] {
            brolm::api::tickLMAsync();
            if (ev::microtasksPending()) ev::drainMicrotasks();
        });
        engine.addShutdownHook([] { brolm::api::shutdownLM(); });
    }
    brosoundml::api::setPathResolver(&brokit::api::resolveAssetPath);
    brosoundml::api::setLogHook([](const std::string& line) { LOG_INFO("%s", line.c_str()); });
    brosoundml::api::setAudioEngineProvider([]() -> broaudio::Engine* {
        return g_activeSiblingEngine ? g_activeSiblingEngine->audioEngine() : nullptr;
    });
    {
        brosoundml::api::InferenceScheduler sched;
        sched.addPump = [](std::function<void()> pump) -> std::uint32_t {
            engine::AudioInference* inference = g_activeSiblingEngine ? g_activeSiblingEngine->audioInference() : nullptr;
            return inference ? inference->addPump(std::move(pump)) : 0;
        };
        sched.removePump = [](std::uint32_t id) {
            if (auto* inference = g_activeSiblingEngine ? g_activeSiblingEngine->existingAudioInference() : nullptr)
                inference->removeTask(id);
        };
        sched.threaded = [] {
            engine::AudioInference* inference = g_activeSiblingEngine ? g_activeSiblingEngine->audioInference() : nullptr;
            return inference && inference->threaded();
        };
        brosoundml::api::setInferenceScheduler(std::move(sched));
    }
    if (installHooks) {
        engine.addFramePump([] { brosoundml::api::tickSoundML(); });
        engine.addShutdownHook([] { brosoundml::api::shutdownSoundML(); });
    }
    brodiffusion::api::setPathResolver(&brokit::api::resolveAssetPath);
    if (installHooks) {
        engine.addFramePump([] {
            brodiffusion::api::tickDiffusionAsync();
            if (ev::microtasksPending()) ev::drainMicrotasks();
        });
        engine.addShutdownHook([] { brodiffusion::api::shutdownDiffusionAsync(); });
    }
    brovisionml::api::setPathResolver(&brokit::api::resolveAssetPath);
    installKernelGpu(engine);
    brokernel::api::installKernel();
    installKernelBackground();
    installBuilding();
    installKernelTensorInterop();
    installTiles(engine);
    installVoxelDag(engine);
    brotable::api::setPathResolver(&brokit::api::resolveAssetPath);
    addTableTensorExtension();
    brotable::api::installTable();
    {
        broimage::api::setPathResolver(&brokit::api::resolveAssetPath);
        render::registerImageCodecs();
        broimage::api::installImage();
    }
    bro::themes::api::setPathResolver(&brokit::api::resolveAssetPath);
    if (installHooks) {
        engine.addFramePump([] {
            brosearch::api::tickSearchAsync();
            if (ev::microtasksPending()) ev::drainMicrotasks();
        });
        engine.addShutdownHook([] { brosearch::api::shutdownSearchAsync(); });
    }
#ifdef __linux__
    broseat::api::installSeat();
    if (installHooks) {
        // The idle timer (bro.seat.setIdleTimeout) runs on the engine's
        // record of user input: under DRM the engine reads the devices
        // itself, and a compositor client's idle-inhibit holds it off.
        // Headless, on its virtual clock, the session's other programs'
        // inhibitors are none of its business.
        engine.addFramePump([eng = &engine] {
            if (g_activeSiblingEngine == eng) {
                broseat::api::tickIdle(eng->activityClockMs(), eng->lastUserActivityMs(),
                                       eng->hostIdleInhibited(),
                                       eng->displayMode() != engine::DisplayMode::Headless);
            }
            broseat::api::tickSeatAsync();
            if (ev::microtasksPending()) ev::drainMicrotasks();
        });
        engine.addShutdownHook([] { broseat::api::shutdownSeatAsync(); });
    }
#endif
    brodisplays::api::installDisplays();
    if (installHooks) {
        engine.addFramePump([] {
            brodisplays::api::tickDisplaysAsync();
            if (ev::microtasksPending()) ev::drainMicrotasks();
        });
        engine.addShutdownHook([] { brodisplays::api::shutdownDisplaysAsync(); });
    }
    brocompositor::api::installCompositor();
    if (installHooks) {
#if defined(_WIN32)
        static std::unique_ptr<brocompositor::win::ShellBackend> s_winShellBackend;
        if (engine.displayMode() != engine::DisplayMode::Headless) {
            brocompositor::win::ShellConfig sCfg; sCfg.recover = true; sCfg.report_existing = true;
            std::string sErr;
            s_winShellBackend = brocompositor::win::ShellBackend::create(sCfg, &sErr);
            if (!s_winShellBackend) {
                LOG_WARN("brocompositor: win::ShellBackend::create failed: %s", sErr.c_str());
            } else {
                brocompositor::api::setEventQueue(std::shared_ptr<brocompositor::EventQueue>(
                    &s_winShellBackend->events(), [](brocompositor::EventQueue*) {}));
                brocompositor::api::setCommandSink([](const std::vector<brocompositor::Command>& cmds) -> size_t {
                    return s_winShellBackend ? s_winShellBackend->execute(cmds) : cmds.size();
                });
                brocompositor::api::setWindowIconSource(
                    [](brocompositor::WindowId id, int32_t size) -> std::optional<brocompositor::WindowIcon> {
                        return s_winShellBackend ? s_winShellBackend->window_icon(id, size) : std::nullopt;
                    });
                // Session shell (Explorer replacement): stays beneath apps until an
                // overlay raises it, and reserves work-area edges.
                if (engine.isDesktopShell()) {
                    brocompositor::api::ShellRole role;
                    role.is_desktop_shell = [] { return s_winShellBackend && s_winShellBackend->is_desktop_shell(); };
                    role.set_overlay = [](bool on) { return s_winShellBackend && s_winShellBackend->set_shell_raised(on); };
                    role.reserve_edge = [](brocompositor::MonitorId m, brocompositor::Edge e, int32_t t) {
                        return s_winShellBackend ? s_winShellBackend->reserve_edge(m, e, t) : brocompositor::kNoReservation;
                    };
                    role.release_edge = [](brocompositor::ReservationId id) { return s_winShellBackend && s_winShellBackend->release_edge(id); };
                    brocompositor::api::setShellRole(std::move(role));
                }
            }
        }
#endif
        engine.addFramePump([eng = &engine] {
#if defined(_WIN32)
            // Attached on the window's own thread (this one), once it exists.
            static bool s_shellAttached = false;
            if (!s_shellAttached && s_winShellBackend && g_activeSiblingEngine == eng &&
                eng->isDesktopShell() && eng->window()) {
                if (void* hwnd = eng->window()->nativeHandle().hwnd) {
                    s_shellAttached = true;
                    const bool ok = s_winShellBackend->attach_desktop_shell(
                        static_cast<uint64_t>(reinterpret_cast<uintptr_t>(hwnd)));
                    LOG_INFO("brocompositor: desktop shell window %p attached=%d registered=%d", hwnd, ok ? 1 : 0,
                             s_winShellBackend->is_desktop_shell() ? 1 : 0);
                }
            }
#else
            (void)eng;
#endif
            brocompositor::api::tickCompositorAsync();
            if (ev::microtasksPending()) ev::drainMicrotasks();
        });
        engine.addShutdownHook([] {
            brocompositor::api::shutdownCompositorAsync();
#if defined(_WIN32)
            brocompositor::api::setEventQueue(nullptr);
            brocompositor::api::setCommandSink({});
            brocompositor::api::setShellRole({});
            brocompositor::api::setWindowIconSource({});
            s_winShellBackend.reset();
#elif defined(__APPLE__)
            brocompositor::api::setEventQueue(nullptr);
            brocompositor::api::setCommandSink({});
            brocompositor::api::setShellRole({});
            s_macShellBackend.reset();
#endif
        });
    }
#ifdef __linux__
    browl::api::setAutoConnect(engine.displayMode() != engine::DisplayMode::Headless);
    browl::api::installWl();
    if (installHooks) {
        engine.addFramePump([] {
            browl::api::tickWlAsync();
            if (ev::microtasksPending()) ev::drainMicrotasks();
        });
        engine.addShutdownHook([] { browl::api::shutdownWlAsync(); });
    }
#endif
    if (installHooks) {
        engine.addFramePump([] {
            broa11y::api::tickA11yAsync();
            if (ev::microtasksPending()) ev::drainMicrotasks();
        });
        engine.addShutdownHook([] { broa11y::api::shutdownA11yAsync(); });
    }
#if !defined(__APPLE__)
    // bro.remote, with its frame pump and shutdown hook (host_remote.cpp).
    installRemoteHost(engine);
#endif
}

void shutdownSiblingApisForReload() {
    cancelSolveAsyncForReload();
    releaseDynamicsWorlds();
    brolm::api::shutdownLM();
    brosoundml::api::shutdownSoundML();
    brodiffusion::api::shutdownDiffusionAsync();
    shutdownVisionJobs();
    brosearch::api::shutdownSearchAsync();
#ifdef __linux__
    broseat::api::shutdownSeatAsync();
#endif
    brodisplays::api::shutdownDisplaysAsync();
#ifdef __linux__
    browl::api::shutdownWlAsync();
#endif
    brocompositor::api::shutdownCompositorAsync();
    brokernel::api::shutdownKernelAsync();
    broa11y::api::shutdownA11yAsync();
}

}  // namespace bro::bronze_host
