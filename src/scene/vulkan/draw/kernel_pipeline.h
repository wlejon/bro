#pragma once

// Pipelines of the engine's brokernel compute stages, and their layouts.

#include "scene/vulkan/draw/scene_vk_kernel_hook.h"
#include "scene/vulkan/frame/scene_vk_pipeline.h"

#include <vulkan/vulkan.h>

#include <cstdint>
#include <initializer_list>

namespace bro::scene::vk {

inline VkPipeline kernelComputePipeline(VkDevice dev, VkPipelineLayout layout, const char* file, const char* src,
                                        const char* entry) {
    VkShaderModule mod = createKernelStageModule(dev, file, src, entry);
    if (!mod) return VK_NULL_HANDLE;
    VkPipeline pipe = createComputePipeline(dev, mod, layout, entry, entry);
    SceneVkShaderModule::destroy(dev, mod);
    return pipe;
}

/// `pushBytes` of push constants, for compute stages.
inline VkPipelineLayout kernelPipelineLayout(VkDevice dev, std::initializer_list<VkDescriptorSetLayout> sets,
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
