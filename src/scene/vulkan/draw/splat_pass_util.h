#pragma once

// What the two splat passes (pass_gaussian_splat.h, pass_opaque_splat.h) share.

#include "scene/nodes/gaussian_splat_node.h"
#include "render/vulkan_compute.h"
#include "scene/vulkan/draw/scene_vk_kernel_hook.h"
#include "scene/vulkan/frame/scene_vk_device.h"
#include "scene/vulkan/frame/scene_vk_pipeline.h"

#include <vulkan/vulkan.h>

#include <algorithm>
#include <cstdint>
#include <initializer_list>

namespace bro::scene::vk {

inline constexpr VkDeviceSize kSplatRowBytes = GaussianSplatNode::kRowFloats * sizeof(float);

/// Whether the node's splats are drawn as a surface (PassOpaqueSplat) or
/// blended (PassGaussianSplat): as it asks, where the device can.
inline bool drawnOpaque(const SceneVkDevice& device, const GaussianSplatNode& node) {
    return node.opaque() && device.context().computeFeatures().bufferInt64Atomics &&
           device.context().computeFeatures().shaderInt64;
}

/// The splats drawn of a node: what its buffer holds, to `most`.
inline uint32_t drawnSplats(const GaussianSplatNode& node, uint32_t most) {
    size_t n = node.splatCount();
    if (const auto& bound = node.externalSplatBuffer())
        n = bound->buffer() ? std::min<size_t>(n, static_cast<size_t>(bound->size() / kSplatRowBytes)) : 0;
    return static_cast<uint32_t>(std::min<size_t>(n, most));
}

inline VkPipeline splatComputeStage(VkDevice dev, VkPipelineLayout layout, const char* file, const char* src,
                                    const char* entry) {
    VkShaderModule mod = createKernelStageModule(dev, file, src, entry);
    if (!mod) return VK_NULL_HANDLE;
    VkPipeline pipe = createComputePipeline(dev, mod, layout, entry, entry);
    SceneVkShaderModule::destroy(dev, mod);
    return pipe;
}

inline VkPipelineLayout splatPipelineLayout(VkDevice dev, std::initializer_list<VkDescriptorSetLayout> sets,
                                            uint32_t pushBytes = 0) {
    const VkPushConstantRange push{VK_SHADER_STAGE_COMPUTE_BIT, 0, pushBytes};
    VkPipelineLayoutCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    info.setLayoutCount = static_cast<uint32_t>(sets.size());
    info.pSetLayouts = sets.begin();
    info.pushConstantRangeCount = pushBytes ? 1 : 0;
    info.pPushConstantRanges = pushBytes ? &push : nullptr;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    return vkCreatePipelineLayout(dev, &info, nullptr, &layout) == VK_SUCCESS ? layout : VK_NULL_HANDLE;
}

}  // namespace bro::scene::vk
