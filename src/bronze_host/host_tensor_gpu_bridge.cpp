#include "bronze_host/host_tensor_gpu_bridge.h"

#include "render/vulkan_compute.h"
#include "render/vulkan_context.h"
#include "render/vulkan_external_buffer.h"

#include <brotensor/kernel_interop.h>
#include <brotensor/tensor.h>

#include <cstring>
#include <mutex>
#include <vector>

namespace bro::bronze_host {

namespace {

std::mutex& bridgeMutex() {
    static std::mutex m;
    return m;
}

render::VulkanExternalBridgeBuffer& bridgeBuffer() {
    static render::VulkanExternalBridgeBuffer b;
    static bool wired = false;
    if (!wired) {
        b.setOnRelease([](uint64_t id) { brotensor::interop::release_external_buffer(id); });
        wired = true;
    }
    return b;
}

brotensor::interop::ExternalBufferHandle makeExternalHandle(
    const render::VulkanContext& ctx, const render::VulkanExternalBridgeBuffer& buf) {
    brotensor::interop::ExternalBufferHandle h;
    h.id = buf.id();
    std::memcpy(h.device_uuid, ctx.deviceUUID(), 16);
    h.size_bytes = static_cast<size_t>(buf.size());
    h.fd = buf.fd();
    h.win32_handle = buf.win32Handle();
    return h;
}

bool gpuCopyBuffersSync(render::VulkanContext& ctx, VkBuffer src, VkDeviceSize srcOffset,
                        VkBuffer dst, VkDeviceSize dstOffset, VkDeviceSize size) {
    return render::VulkanExternalBridgeBuffer::copyBuffersSync(ctx, src, srcOffset, dst, dstOffset, size);
}

}  // namespace

bool copyComputeBufferToTensor(render::VulkanContext* ctx, const render::ComputeBuffer& src,
                               size_t srcOffset, brotensor::Tensor& dst, size_t nbytes,
                               std::string* err) {
    if (nbytes == 0) return true;
    if (srcOffset > static_cast<size_t>(src.size()) || nbytes > static_cast<size_t>(src.size()) - srcOffset) {
        if (err) *err = "copyComputeBufferToTensor: source range out of bounds";
        return false;
    }
    if (nbytes > dst.bytes()) {
        if (err) *err = "copyComputeBufferToTensor: destination tensor is too small";
        return false;
    }
    if (!ctx || !ctx->isValid() || src.buffer() == VK_NULL_HANDLE) {
        if (err) *err = "copyComputeBufferToTensor: no active Vulkan compute context";
        return false;
    }

    // 1. External-memory D2D (zero CPU staging, zero PCIe round-trip).
    if (ctx->hasExternalMemory() &&
        brotensor::interop::can_import_external_buffer(dst.device, ctx->deviceUUID())) {
        std::lock_guard<std::mutex> lk(bridgeMutex());
        auto& bridge = bridgeBuffer();
        if (bridge.ensure(*ctx, static_cast<VkDeviceSize>(nbytes))) {
            if (gpuCopyBuffersSync(*ctx, src.buffer(), static_cast<VkDeviceSize>(srcOffset),
                                   bridge.buffer(), 0, static_cast<VkDeviceSize>(nbytes))) {
                const auto ext = makeExternalHandle(*ctx, bridge);
                if (brotensor::interop::copy_external_to_tensor(ext, 0, dst, nbytes, nullptr)) {
                    return true;
                }
            }
        }
    }

    // 2. UMA direct write (CPU / Metal shared / coherent Vulkan UMA).
    const auto v = brotensor::interop::view(dst);
    void* directPtr = !v.is_gpu() ? v.host_ptr : v.uma_host_ptr;
    if (directPtr != nullptr) {
        if (ctx->compute().read(src, static_cast<VkDeviceSize>(srcOffset), directPtr, nbytes)) {
            return true;
        }
    }

    // 3. Host staging fallback.
    std::vector<uint8_t> staging(nbytes);
    if (!ctx->compute().read(src, static_cast<VkDeviceSize>(srcOffset), staging.data(), nbytes)) {
        if (err) *err = "copyComputeBufferToTensor: GPU buffer read failed";
        return false;
    }
    return brotensor::interop::copy_bytes_to_tensor(staging.data(), nbytes, dst, err);
}

bool copyTensorToComputeBuffer(render::VulkanContext* ctx, const brotensor::Tensor& src,
                               render::ComputeBuffer& dst, size_t dstOffset, size_t nbytes,
                               std::string* err) {
    if (nbytes == 0) return true;
    if (nbytes > src.bytes()) {
        if (err) *err = "copyTensorToComputeBuffer: source tensor is too small";
        return false;
    }
    if (dstOffset > static_cast<size_t>(dst.size()) || nbytes > static_cast<size_t>(dst.size()) - dstOffset) {
        if (err) *err = "copyTensorToComputeBuffer: destination range out of bounds";
        return false;
    }
    if (!ctx || !ctx->isValid() || dst.buffer() == VK_NULL_HANDLE) {
        if (err) *err = "copyTensorToComputeBuffer: no active Vulkan compute context";
        return false;
    }

    // 1. External-memory D2D (brotensor Vulkan/CUDA -> bro Vulkan).
    if (ctx->hasExternalMemory() &&
        brotensor::interop::can_import_external_buffer(src.device, ctx->deviceUUID())) {
        std::lock_guard<std::mutex> lk(bridgeMutex());
        auto& bridge = bridgeBuffer();
        if (bridge.ensure(*ctx, static_cast<VkDeviceSize>(nbytes))) {
            const auto ext = makeExternalHandle(*ctx, bridge);
            if (brotensor::interop::copy_tensor_to_external(src, ext, 0, nbytes, nullptr)) {
                if (gpuCopyBuffersSync(*ctx, bridge.buffer(), 0, dst.buffer(),
                                       static_cast<VkDeviceSize>(dstOffset),
                                       static_cast<VkDeviceSize>(nbytes))) {
                    return true;
                }
            }
        }
    }

    // 2. UMA direct read (CPU / Metal shared / coherent Vulkan UMA).
    const auto v = brotensor::interop::view(src);
    const void* directPtr = !v.is_gpu() ? v.host_ptr : v.uma_host_ptr;
    if (directPtr != nullptr) {
        if (ctx->compute().write(dst, static_cast<VkDeviceSize>(dstOffset), directPtr, nbytes)) {
            return true;
        }
    }

    // 3. Host staging fallback.
    std::vector<uint8_t> staging(nbytes);
    if (!brotensor::interop::copy_bytes_from_tensor(src, staging.data(), nbytes, err)) {
        return false;
    }
    if (!ctx->compute().write(dst, static_cast<VkDeviceSize>(dstOffset), staging.data(), nbytes)) {
        if (err) *err = "copyTensorToComputeBuffer: GPU buffer write failed";
        return false;
    }
    return true;
}

void shutdownTensorGpuBridge() {
    std::lock_guard<std::mutex> lk(bridgeMutex());
    bridgeBuffer().destroy();
}

}  // namespace bro::bronze_host
