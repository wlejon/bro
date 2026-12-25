#include "webgpu/gpu/internal_kernel.h"

#include "render/kernel_shader.h"
#include "render/vulkan_context.h"
#include "render/vulkan_descriptor_check.h"
#include "util/log.h"

#include <string>

namespace bro::webgpu {

InternalKernel::InternalKernel(render::VulkanContext& context, const char* source, const char* file, const char* entry,
                               uint32_t pushBytes)
    : context_(context), source_(source), file_(file), entry_(entry), pushBytes_(pushBytes) {}

InternalKernel::~InternalKernel() {
    if (!tried_) return;
    const VkDevice vk = context_.device();
    context_.frames().defer([vk, set = setLayout_, layout = layout_, pipeline = pipeline_] {
        if (pipeline != VK_NULL_HANDLE) vkDestroyPipeline(vk, pipeline, nullptr);
        if (layout != VK_NULL_HANDLE) vkDestroyPipelineLayout(vk, layout, nullptr);
        if (set != VK_NULL_HANDLE) vkDestroyDescriptorSetLayout(vk, set, nullptr);
    });
}

bool InternalKernel::build() {
    if (tried_) return pipeline_ != VK_NULL_HANDLE;
    tried_ = true;
    const VkDevice vk = context_.device();
    VkDescriptorSetLayoutBinding binding{0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo setInfo{};
    setInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    setInfo.bindingCount = 1;
    setInfo.pBindings = &binding;
    if (vkCreateDescriptorSetLayout(vk, &setInfo, nullptr, &setLayout_) != VK_SUCCESS) {
        setLayout_ = VK_NULL_HANDLE;
        return false;
    }
    const VkPushConstantRange push{VK_SHADER_STAGE_COMPUTE_BIT, 0, pushBytes_};
    VkPipelineLayoutCreateInfo layoutInfo{};
    layoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    layoutInfo.setLayoutCount = 1;
    layoutInfo.pSetLayouts = &setLayout_;
    layoutInfo.pushConstantRangeCount = 1;
    layoutInfo.pPushConstantRanges = &push;
    if (vkCreatePipelineLayout(vk, &layoutInfo, nullptr, &layout_) != VK_SUCCESS) {
        layout_ = VK_NULL_HANDLE;
        return false;
    }
    std::string error;
    const render::KernelShader shader = render::compileKernelShader(source_, file_, entry_, &error);
    if (!shader) {
        LOG_ERROR("WebGPU: %s does not compile: %s", file_, error.c_str());
        return false;
    }
    VkShaderModuleCreateInfo moduleInfo{};
    moduleInfo.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    moduleInfo.codeSize = shader.spirv.size() * sizeof(uint32_t);
    moduleInfo.pCode = shader.spirv.data();
    VkShaderModule module = VK_NULL_HANDLE;
    if (vkCreateShaderModule(vk, &moduleInfo, nullptr, &module) != VK_SUCCESS) return false;
    VkComputePipelineCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    info.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    info.stage.module = module;
    info.stage.pName = shader.entry.c_str();
    info.layout = layout_;
    if (vkCreateComputePipelines(vk, context_.pipelineCache(), 1, &info, nullptr, &pipeline_) != VK_SUCCESS)
        pipeline_ = VK_NULL_HANDLE;
    vkDestroyShaderModule(vk, module, nullptr);
    return pipeline_ != VK_NULL_HANDLE;
}

bool InternalKernel::record(VkCommandBuffer cmd, const VkDescriptorBufferInfo& buffer, const void* push,
                            uint32_t groups) {
    if (!build()) return false;
    const VkDescriptorSet set = context_.frames().allocDescriptorSet(setLayout_);
    if (set == VK_NULL_HANDLE) return false;
    VkWriteDescriptorSet write{};
    write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    write.dstSet = set;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    write.pBufferInfo = &buffer;
    render::updateDescriptorSetsChecked(context_.device(), 1, &write);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline_);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout_, 0, 1, &set, 0, nullptr);
    vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, pushBytes_, push);
    vkCmdDispatch(cmd, groups, 1, 1);
    return true;
}

} // namespace bro::webgpu
