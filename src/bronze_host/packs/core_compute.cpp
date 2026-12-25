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
#include "compress/stream.h"
#include <brokernel/api.h>
#include <brotable/api.h>
#include <brotable/table_codec.h>
#include <brotensor/api.h>

namespace bro::bronze_host {

namespace {

brokit::compress::Format formatOf(brotable::HostCodec codec) {
    switch (codec) {
        case brotable::HostCodec::Zstd: return brokit::compress::Format::Zstd;
        case brotable::HostCodec::Brotli: return brokit::compress::Format::Brotli;
        case brotable::HostCodec::Lz4Frame: return brokit::compress::Format::Lz4;
        case brotable::HostCodec::Gzip: break;
    }
    return brokit::compress::Format::Gzip;
}

// What Parquet and Arrow files are packed with, by brokit's codecs.
void giveTableCodecs() {
    brotable::setHostCodecs(
        [](brotable::HostCodec codec, const uint8_t* src, size_t srcLen, size_t limit, std::vector<uint8_t>& out,
           std::string* err) {
            out.clear();
            return brokit::compress::decompress(formatOf(codec), {src, srcLen}, out, limit, {}, err);
        },
        [](brotable::HostCodec codec, const uint8_t* src, size_t srcLen, std::vector<uint8_t>& out, std::string* err) {
            out.clear();
            return brokit::compress::compress(formatOf(codec), {src, srcLen}, out, {}, err);
        });
}

} // namespace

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
    giveTableCodecs();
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
    giveTableCodecs();
    brotable::api::installTable();
}

void shutdownCoreComputeForReload() {
    brokernel::api::shutdownKernelAsync();
}

}  // namespace bro::bronze_host
