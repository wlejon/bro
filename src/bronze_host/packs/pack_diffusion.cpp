// Optional capability pack: diffusion (brodiffusion + bro.motion / ARDY-G1).

#include "bronze_host/host_extensions.h"
#include "bronze_host/host_bro_namespaces.h"
#include "bronze_host/host_js_modules.h"
#include "engine/engine.h"

#include <brodiffusion/api.h>

namespace bro::bronze_host {

namespace {

void attachDiffusionEngine(engine::Engine& engine) {
    setPathResolverOnce<&brodiffusion::api::setPathResolver, &resolveHostAssetPath>();
    engine.addFramePump([] {
        brodiffusion::api::tickDiffusionAsync();
        if (ev::microtasksPending()) ev::drainMicrotasks();
    });
    engine.addShutdownHook([] { brodiffusion::api::shutdownDiffusionAsync(); });
}

void installDiffusionRealm(engine::Engine*) {
    setPathResolverOnce<&brodiffusion::api::setPathResolver, &resolveHostAssetPath>();
    ensureTensorApi();
    brodiffusion::api::installDiffusion();
    ev::GlobalValue broG = ev::globalValue("bro");
    if (broG.found && ev::isObject(broG.value)) {
        ev::Persistent root(broG.value);
        installMotionApi(root.get());
    }
}

void installDiffusionWorker() {
    setPathResolverOnce<&brodiffusion::api::setPathResolver, &resolveHostAssetPath>();
    brodiffusion::api::installDiffusion();
    ev::GlobalValue broG = ev::globalValue("bro");
    if (broG.found && ev::isObject(broG.value)) {
        ev::Persistent root(broG.value);
        installMotionApi(root.get());
    }
}

void tickDiffusionWorker() { brodiffusion::api::tickDiffusionAsync(); }
void shutdownDiffusionWorker() { brodiffusion::api::shutdownDiffusionAsync(); }
void shutdownDiffusionReload() { brodiffusion::api::shutdownDiffusionAsync(); }

const PackExtension* diffusionExtension() {
    static const PackExtension kExt{
        .name = "diffusion",
        .onEngineAttach = &attachDiffusionEngine,
        .installRealm = &installDiffusionRealm,
        .installSecondary = nullptr,
        .installWorker = &installDiffusionWorker,
        .tickWorker = &tickDiffusionWorker,
        .shutdownWorker = &shutdownDiffusionWorker,
        .shutdownForReload = &shutdownDiffusionReload,
    };
    return &kExt;
}

}  // namespace

}  // namespace bro::bronze_host

BRO_DEFINE_PACK_ENTRY(diffusion, bro::bronze_host::diffusionExtension)
