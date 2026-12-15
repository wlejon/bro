// Optional capability pack: diffusion (brodiffusion + bro.motion / ARDY-G1).

#include "bronze_host/host_extensions.h"
#include "bronze_host/host_bro_namespaces.h"
#include "bronze_host/host_js_modules.h"
#include "bronze_host/host_shared_tensor.h"
#include "engine/engine.h"

#include <brodiffusion/api.h>
#include <brotensor/tensor.h>
#include <mutex>

namespace bro::bronze_host {

namespace {

void registerDiffusionSharedTensorAllocator() {
    static std::once_flag once;
    std::call_once(once, [] {
        brodiffusion::api::setSharedTensorAllocator(
            [](int rows, int cols, int dtypeCode, int deviceType, int deviceIndex) -> bronze::Value {
                brotensor::Device dev{};
                dev.type = static_cast<brotensor::DeviceType>(deviceType);
                dev.index = deviceIndex;
                if (!dev.is_gpu()) return ev::undefined();
                SharedTensorAllocation alloc;
                std::string err;
                if (!createZeroCopySharedTensor(rows, cols, static_cast<brotensor::Dtype>(dtypeCode), dev, alloc, &err)) {
                    return ev::undefined();
                }
                return alloc.tensorJs;
            });
    });
}

void attachDiffusionEngine(engine::Engine& engine) {
    setPathResolverOnce<&brodiffusion::api::setPathResolver, &resolveHostAssetPath>();
    registerDiffusionSharedTensorAllocator();
    engine.addFramePump([] {
        brodiffusion::api::tickDiffusionAsync();
        if (ev::microtasksPending()) ev::drainMicrotasks();
    });
    engine.addShutdownHook([] { brodiffusion::api::shutdownDiffusionAsync(); });
}

void installDiffusionRealm(engine::Engine*) {
    setPathResolverOnce<&brodiffusion::api::setPathResolver, &resolveHostAssetPath>();
    registerDiffusionSharedTensorAllocator();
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
    registerDiffusionSharedTensorAllocator();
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
