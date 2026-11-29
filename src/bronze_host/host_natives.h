#pragma once

// The roots' installers (host_bro_root.cpp, host_sibling_apis.cpp) and the
// cross-file entry points of bro's own namespaces (native_<ns>.cpp).
//
// `bro`, `__bro` and `__bro_native` are host globals holding one plain
// object per namespace. A namespace is bound straight onto its object with
// bronze::embed::bindNamespace (functions and getter/setter props deduced
// from C++ function pointers, rawFn / rawProp for hand-marshalled members)
// and its classes with bindClass / ClassBinding (embed/embed_bind.h); there
// is no JavaScript wrapper between the public path and the C++ unless a
// js/<name>.js module builds the public shape over `__bro_native.<ns>`
// (models, vision.wildlife).

#include <functional>
#include <initializer_list>
#include <string>

#include "runtime/value.h"

namespace bro::engine { class Engine; }
namespace bro::dynamics { class World; }

namespace bro::bronze_host {

// bro.server (native_server.cpp): the engine's server loop on the main
// thread (bro-server's tick rate, uptime and stop), and on a Worker's thread
// the worker's own loop through the control the worker set with
// setWorkerServerControl before its script ran.
struct WorkerServerControl {
    std::function<double()> tickRate;
    std::function<void(double)> setTickRate;
    std::function<double()> uptimeSec;
    std::function<void()> stop;
};
// Per thread; null (the default) means "this thread's realm is the engine's".
void setWorkerServerControl(const WorkerServerControl* control);
// Whether the calling thread runs a Worker's realm (its control is set for the
// life of the worker's script), so a binding can refuse what only the engine's
// own thread may touch (the DOM, the composited viewport).
bool onWorkerThread();
// bro.models (native_models.cpp): where model weights live;
// main realm only. js/models.js mounts it (installModelsModule).
void installModelsModule();
// The world a script's bro.dynamics World names on this thread (its `_id`), null once
// destroyed: for the host's own readers of a world (nav bakes, an agent's ground follow).
dynamics::World* dynamicsWorld(int32_t id);
// The world of an option holding a bro.dynamics World (`fromDynamics`, a ground follow's
// `world`); -1 when it holds none.
int32_t dynamicsWorldId(bronze::Value world);
// bro.profiler (native_profiler.cpp): bronze's sampling
// profiler over the threads registered with it — the main thread by
// registerProfilerMainThread as its realm is built, each Worker's for the
// life of a ProfilerThreadScope on that thread.
void registerProfilerMainThread();
struct ProfilerThreadScope {
    explicit ProfilerThreadScope(const std::string& name);
    ~ProfilerThreadScope();
    ProfilerThreadScope(const ProfilerThreadScope&) = delete;
    ProfilerThreadScope& operator=(const ProfilerThreadScope&) = delete;
};
// bro.net's state is per realm (one NetSubscriber and one dispatcher per
// thread, native_net.cpp): pollNet drains the CALLING thread's subscriber
// and fires its callbacks there; releaseNetState hands the calling thread's
// subscriber back to the service and frees the state, which a Worker does
// as its realm ends. Both are no-ops on a thread that never touched bro.net.
void pollNet();
void releaseNetState();

// Register the roots (`bro`, `__bro`, `__bro_native` with their namespace
// objects), the sibling APIs, bro's own namespaces and the engine-side hooks
// their callbacks ride on. Called once from installWebHostGlobals.
void installBroRoots(engine::Engine& engine);

// A Worker realm's `bro`: the root object with `bro.net` (and `bro.net.sync`)
// bound on the worker's thread, the compute
// namespaces a worker is FOR (bro.mesh / bro.rigging and their classes,
// bro.math, bro.image, bro.flora, bro.ai.game, bro.gpu / bro.tensor, bro.lm,
// bro.stt / tts / diar / rave, bro.diffusion / triposplat, bro.vision,
// bro.motion, bro.media) and a worker-scoped bro.server — docs/worker-api.js.
// No engine-bound namespace (window, settings, time, the scene, audio),
// since none of those is safe off the main thread. Called by
// WorkerInstance's thread after brokit is installed and before the worker
// script runs.
void installWorkerBroRoot();

// `available: true` on every compiled-in feature namespace under `bro`, after all wrapper modules have mounted; the compiled-out
// stubs already answer false. Called last from installWebHostGlobals and
// installWorkerBroRoot.
void markAvailableNamespaces();

// Every sibling library's JS API (broaudio, brogameagent, bromesh,
// brotensor, brolm, brosoundml, brodiffusion, brovisionml, broflora,
// broimage), each installed exactly once PER REALM, onto the roots
// installBroRoots has just published. host_sibling_apis.cpp is the ONLY
// place in bro that calls a sibling's install*(); none of them survives a
// second call on the same thread.
void installSiblingApis(engine::Engine& engine);

// The Worker realm's share of that list: the siblings whose state is per
// thread (their HostClass constructors and install guards), installed on the calling worker's thread over its own roots.
// Called from installWorkerBroRoot; tickWorkerSiblingApis pumps the calling
// thread's async jobs from the worker's loop.
void installWorkerSiblingApis();
void tickWorkerSiblingApis();
// At worker exit, before its realm goes: stops the calling thread's sibling
// async jobs that need an explicit join (diffusion).
void shutdownWorkerSiblingApis();

// The engine hook bro.settings.onChange listens through (native_settings.cpp).
void installSettingsObserver(engine::Engine& engine);

}  // namespace bro::bronze_host
