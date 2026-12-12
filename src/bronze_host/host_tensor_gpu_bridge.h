#pragma once

#include <cstddef>
#include <string>

namespace bro::render {
class ComputeBuffer;
class VulkanContext;
}

namespace brotensor {
struct Tensor;
}

namespace bro::bronze_host {

/// Copy `nbytes` from an engine Vulkan ComputeBuffer at `srcOffset` into `dst`:
///   1. External-memory D2D (Vulkan OPAQUE_FD / OPAQUE_WIN32 -> brotensor Vulkan/CUDA)
///   2. Zero-staging UMA copy (`uma_host_ptr`)
///   3. Host staging fallback
bool copyComputeBufferToTensor(render::VulkanContext* ctx, const render::ComputeBuffer& src,
                               size_t srcOffset, brotensor::Tensor& dst, size_t nbytes,
                               std::string* err = nullptr);

/// Copy `nbytes` from `src` into an engine Vulkan ComputeBuffer at `dstOffset`:
///   1. External-memory D2D (brotensor Vulkan/CUDA -> Vulkan OPAQUE_FD / OPAQUE_WIN32)
///   2. Zero-staging UMA copy (`uma_host_ptr`)
///   3. Host staging fallback
bool copyTensorToComputeBuffer(render::VulkanContext* ctx, const brotensor::Tensor& src,
                               render::ComputeBuffer& dst, size_t dstOffset, size_t nbytes,
                               std::string* err = nullptr);

/// Release cached external bridge buffer before VulkanContext teardown.
void shutdownTensorGpuBridge();

}  // namespace bro::bronze_host
