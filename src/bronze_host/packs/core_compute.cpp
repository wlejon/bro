// Core compute/tensor/kernel/table/tilecache/voxeldag installers (always in bro_bronze_host).

#include "bronze_host/host_extensions.h"

#include "bronze_host/bronze_host.h"
#include "bronze_host/host_bro_namespaces.h"
#include "bronze_host/host_diff_tape.h"
#include "bronze_host/host_js_modules.h"
#include "bronze_host/host_kernel_gpu.h"
#include "bronze_host/host_kernel_tensor.h"
#include "bronze_host/host_natives.h"
#include "bronze_host/host_tiles.h"
#include "bronze_host/host_voxeldag.h"
#include "engine/engine.h"

#include "api/api.h"  // brokit::api::resolveAssetPath
#include <brokernel/api.h>
#include <brotable/api.h>
#include <brotensor/api.h>

namespace bro::bronze_host {

void installTensorJsApi() {
    brotensor::api::installTensor();
    adoptGlobalProperty("GpuTensor");
    installDiffTape();
}

void installCoreComputeApis(engine::Engine& engine, bool /*installHooks*/) {
    setPathResolverOnce<&brotensor::api::setPathResolver, &brokit::api::resolveAssetPath>();
    installKernelGpu(engine);
    brokernel::api::installKernel();
    installKernelBackground();
    installBuilding();
    installKernelTensorInterop();
    installTiles(engine);
    installVoxelDag(engine);
    setPathResolverOnce<&brotable::api::setPathResolver, &brokit::api::resolveAssetPath>();
    addTableTensorExtension();
    brotable::api::installTable();
}

void installWorkerCoreComputeApis() {
    setPathResolverOnce<&brotensor::api::setPathResolver, &brokit::api::resolveAssetPath>();
    brotensor::api::installTensor();
    adoptGlobalProperty("GpuTensor");
    installDiffTape();
    brokernel::api::installKernel();
    installKernelTensorInterop();
    setPathResolverOnce<&brotable::api::setPathResolver, &brokit::api::resolveAssetPath>();
    addTableTensorExtension();
    brotable::api::installTable();
}

void shutdownCoreComputeForReload() {
    brokernel::api::shutdownKernelAsync();
}

}  // namespace bro::bronze_host
