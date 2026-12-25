#pragma once

#include <vulkan/vulkan.h>

#include <cstdint>

namespace bro::render { class VulkanContext; }

namespace bro::webgpu {

/// A small brokernel compute stage of the implementation's own: one storage
/// buffer at binding 0, and push constants. Built when first used.
class InternalKernel {
public:
    /// The strings are literals: they are kept as they are.
    InternalKernel(render::VulkanContext& context, const char* source, const char* file, const char* entry,
                   uint32_t pushBytes);
    ~InternalKernel();
    InternalKernel(const InternalKernel&) = delete;
    InternalKernel& operator=(const InternalKernel&) = delete;

    /// Dispatch it over `buffer`. The caller orders the buffer's accesses: a
    /// compute shader's storage reads and writes. The pipeline and set 0 bound
    /// to the compute bind point are its own afterwards. False when it cannot be built.
    bool record(VkCommandBuffer cmd, const VkDescriptorBufferInfo& buffer, const void* push, uint32_t groups);

private:
    bool build();

    render::VulkanContext& context_;
    const char* source_;
    const char* file_;
    const char* entry_;
    uint32_t pushBytes_;
    bool tried_ = false;
    VkDescriptorSetLayout setLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkPipeline pipeline_ = VK_NULL_HANDLE;
};

} // namespace bro::webgpu
