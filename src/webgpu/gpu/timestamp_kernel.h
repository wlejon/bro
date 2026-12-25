#pragma once

#include "webgpu/gpu/internal_kernel.h"

#include <cstdint>

namespace bro::webgpu {

/// Turns resolved timestamps from the device's ticks into nanoseconds, in the
/// buffer they were resolved to. Built when first used.
class TimestampKernel {
public:
    explicit TimestampKernel(render::VulkanContext& context);

    /// A tick is a nanosecond: there is nothing to do.
    bool identity() const { return period_ == 1.0f; }
    /// `count` 64-bit values at `offset` (a multiple of 256). The caller
    /// orders the buffer's accesses: a compute shader's storage reads and writes.
    bool record(VkCommandBuffer cmd, VkBuffer buffer, uint64_t offset, uint32_t count);

private:
    InternalKernel kernel_;
    float period_ = 1.0f;
};

} // namespace bro::webgpu
