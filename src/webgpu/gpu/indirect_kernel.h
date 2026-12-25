#pragma once

#include "webgpu/gpu/internal_kernel.h"

#include <cstdint>
#include <span>

namespace bro::webgpu {

/// Checks the arguments of indirect draws and dispatches on the GPU, where the
/// standard has a bad one do nothing and Vulkan has it undefined: more
/// workgroups than the limit, indices past the index buffer's end, and a
/// firstInstance without the feature indirect-first-instance.
class IndirectKernel {
public:
    explicit IndirectKernel(render::VulkanContext& context);

    enum Kind : uint32_t { Dispatch = 0, Draw = 1, DrawIndexed = 3, AnyFirstInstance = 4 };   // the last or-ed to a draw
    struct Check {
        VkBuffer buffer = VK_NULL_HANDLE;
        uint64_t offset = 0;
        uint32_t kind = Dispatch;
        uint32_t most = 0;   // workgroups a dimension, or the index buffer's indices
    };
    /// The bytes from one check's arguments to the next one's, in the answer.
    static constexpr uint64_t kStride = 32;

    /// Copies the arguments into a buffer that lasts the frame, those of a bad
    /// one all zero, ready to be read as indirect arguments. The caller has
    /// made each source readable by a copy. Null without memory for it.
    VkBuffer record(VkCommandBuffer cmd, std::span<const Check> checks);

private:
    render::VulkanContext& context_;
    InternalKernel kernel_;
};

} // namespace bro::webgpu
