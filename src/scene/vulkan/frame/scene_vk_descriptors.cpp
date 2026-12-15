#include "scene/vulkan/frame/scene_vk_descriptors.h"
#include "render/vulkan_descriptor_check.h"
#include "util/log.h"

#include <cassert>

namespace bro::scene::vk {

void SceneVkDescriptorLayoutBuilder::addBinding(uint32_t binding, VkDescriptorType type,
                                               uint32_t count, VkShaderStageFlags stageFlags,
                                               VkSampler immutableSampler) {
    assert(immutableSampler == VK_NULL_HANDLE || count == 1);
    VkDescriptorSetLayoutBinding b{};
    b.binding = binding;
    b.descriptorType = type;
    b.descriptorCount = count;
    b.stageFlags = stageFlags;
    b.pImmutableSamplers = nullptr;  // resolved in build(), once immutableSamplers_ stops growing
    bindings_.push_back(b);
    immutableSamplers_.emplace_back();
    if (immutableSampler != VK_NULL_HANDLE) immutableSamplers_.back().push_back(immutableSampler);
}

void SceneVkDescriptorLayoutBuilder::addSamplers(uint32_t binding, std::initializer_list<VkSampler> samplers,
                                                VkShaderStageFlags stageFlags) {
    for ([[maybe_unused]] VkSampler s : samplers) assert(s != VK_NULL_HANDLE);
    VkDescriptorSetLayoutBinding b{};
    b.binding = binding;
    b.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
    b.descriptorCount = static_cast<uint32_t>(samplers.size());
    b.stageFlags = stageFlags;
    bindings_.push_back(b);
    immutableSamplers_.emplace_back(samplers);
}

void SceneVkDescriptorLayoutBuilder::clear() {
    bindings_.clear();
    immutableSamplers_.clear();
}

VkDescriptorSetLayout SceneVkDescriptorLayoutBuilder::build(VkDevice device) {
    for (size_t i = 0; i < bindings_.size(); ++i)
        bindings_[i].pImmutableSamplers = immutableSamplers_[i].empty() ? nullptr : immutableSamplers_[i].data();
    VkDescriptorSetLayoutCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    info.bindingCount = static_cast<uint32_t>(bindings_.size());
    info.pBindings = bindings_.empty() ? nullptr : bindings_.data();

    VkDescriptorSetLayout layout = VK_NULL_HANDLE;
    if (vkCreateDescriptorSetLayout(device, &info, nullptr, &layout) != VK_SUCCESS) {
        LOG_ERROR("SceneVkDescriptorLayoutBuilder: Failed to create descriptor set layout");
        return VK_NULL_HANDLE;
    }
    return layout;
}

VkDescriptorSetLayout SceneVkDescriptorLayoutBuilder::createCameraLayout(VkDevice device) {
    SceneVkDescriptorLayoutBuilder builder;
    // (Compute too: the plants' leaf poses sway in the camera's wind.)
    builder.addBinding(0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1,
                       VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT);
    // Opaque scene colour and depth snapshots for refractive/depth-aware translucent passes.
    builder.addBinding(1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT);
    builder.addBinding(2, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT);
    // The blended surfaces' layers (common/layers.bk, SceneLayers): written
    // only where layers are drawn and resolved.
    builder.addBinding(3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT);
    builder.addBinding(4, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT);
    return builder.build(device);
}

VkDescriptorSetLayout SceneVkDescriptorLayoutBuilder::createMaterialLayout(VkDevice device, uint32_t samplerCount) {
    SceneVkDescriptorLayoutBuilder builder;
    for (uint32_t i = 0; i < samplerCount; ++i) {
        builder.addBinding(i, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT);
    }
    return builder.build(device);
}

VkDescriptorSetLayout SceneVkDescriptorLayoutBuilder::createLightingLayout(VkDevice device,
                                                                         VkSampler shadowCompareSampler,
                                                                         VkSampler linearSampler) {
    assert(shadowCompareSampler != VK_NULL_HANDLE && linearSampler != VK_NULL_HANDLE);
    // (Compute too: the bounce light relights its voxels with the lighting,
    // lighting/bounce.bk's bounce_relight.)
    constexpr VkShaderStageFlags stages = VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT;
    SceneVkDescriptorLayoutBuilder builder;
    builder.addBinding(0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, stages);
    // The shadow pages' pool (1) and the sun's moving atlas (15), bare
    // images compared through binding 16's sampler.
    // Bare images sharing binding 8's sampler: two sampler descriptors for the
    // whole set, so material + custom + lighting stay within 16 per stage.
    for (uint32_t binding = 1; binding <= 7; ++binding)
        builder.addBinding(binding, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, stages);
    builder.addBinding(8, VK_DESCRIPTOR_TYPE_SAMPLER, 1, stages, linearSampler);
    // The atmosphere's tables (SceneAtmosphere::writeBindings), through the
    // same sampler: transmittance, sky view, the aerial perspective's
    // in-scatter and transmittance, the sky's light.
    for (uint32_t binding = 9; binding <= 13; ++binding)
        builder.addBinding(binding, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, stages);
    builder.addBinding(14, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, stages);
    builder.addBinding(15, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, stages);
    builder.addBinding(16, VK_DESCRIPTOR_TYPE_SAMPLER, 1, stages, shadowCompareSampler);
    builder.addBinding(17, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, stages);
    builder.addBinding(18, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, stages);
    builder.addBinding(19, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, stages);
    // The bounce light's probes (SceneBounce).
    builder.addBinding(20, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, stages);
    // The sun's cover map (SceneGpu::sunCover).
    builder.addBinding(21, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, stages);
    return builder.build(device);
}

namespace {

struct WriterLists {
    std::vector<VkDescriptorBufferInfo> buffers;
    std::vector<VkDescriptorImageInfo> images;
    std::vector<VkAccelerationStructureKHR> accelHandles;
    std::vector<VkWriteDescriptorSetAccelerationStructureKHR> accelInfos;
    std::vector<VkWriteDescriptorSet> writes;
};

thread_local std::vector<WriterLists> t_spareLists;

} // namespace

SceneVkDescriptorWriter::SceneVkDescriptorWriter() {
    if (t_spareLists.empty()) return;
    WriterLists& l = t_spareLists.back();
    bufferInfos_ = std::move(l.buffers);
    imageInfos_ = std::move(l.images);
    accelHandles_ = std::move(l.accelHandles);
    accelInfos_ = std::move(l.accelInfos);
    writes_ = std::move(l.writes);
    t_spareLists.pop_back();
}

SceneVkDescriptorWriter::~SceneVkDescriptorWriter() {
    clear();
    if (t_spareLists.size() >= 16) return;
    t_spareLists.push_back({std::move(bufferInfos_), std::move(imageInfos_), std::move(accelHandles_),
                            std::move(accelInfos_), std::move(writes_)});
}

void SceneVkDescriptorWriter::writeBuffer(uint32_t binding, VkBuffer buffer, VkDeviceSize size,
                                          VkDeviceSize offset, VkDescriptorType type) {
    VkDescriptorBufferInfo bufInfo{};
    bufInfo.buffer = buffer;
    bufInfo.offset = offset;
    bufInfo.range = size;
    bufferInfos_.push_back(bufInfo);

    VkWriteDescriptorSet write{};
    write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    write.dstBinding = binding;
    write.descriptorCount = 1;
    write.descriptorType = type;
    // pBufferInfo will be resolved during updateSet to prevent vector reallocation invalidation
    writes_.push_back(write);
}

void SceneVkDescriptorWriter::writeImage(uint32_t binding, VkImageView imageView, VkSampler sampler,
                                         VkImageLayout layout, VkDescriptorType type, uint32_t element) {
    VkDescriptorImageInfo imgInfo{};
    imgInfo.imageView = imageView;
    imgInfo.sampler = sampler;
    imgInfo.imageLayout = layout;
    imageInfos_.push_back(imgInfo);

    VkWriteDescriptorSet write{};
    write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    write.dstBinding = binding;
    write.dstArrayElement = element;
    write.descriptorCount = 1;
    write.descriptorType = type;
    writes_.push_back(write);
}

void SceneVkDescriptorWriter::writeAccelerationStructure(uint32_t binding, VkAccelerationStructureKHR as) {
    accelHandles_.push_back(as);
    VkWriteDescriptorSetAccelerationStructureKHR asInfo{};
    asInfo.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR;
    asInfo.accelerationStructureCount = 1;
    accelInfos_.push_back(asInfo);

    VkWriteDescriptorSet write{};
    write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    write.dstBinding = binding;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
    writes_.push_back(write);
}

void SceneVkDescriptorWriter::clear() {
    bufferInfos_.clear();
    imageInfos_.clear();
    accelHandles_.clear();
    accelInfos_.clear();
    writes_.clear();
}

void SceneVkDescriptorWriter::updateSet(VkDevice device, VkDescriptorSet set) {
    size_t bufIdx = 0;
    size_t imgIdx = 0;
    size_t asIdx = 0;

    for (auto& write : writes_) {
        write.dstSet = set;
        if (write.descriptorType == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER ||
            write.descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER ||
            write.descriptorType == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC) {
            write.pBufferInfo = &bufferInfos_[bufIdx++];
        } else if (write.descriptorType == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER ||
                   write.descriptorType == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE ||
                   write.descriptorType == VK_DESCRIPTOR_TYPE_SAMPLER ||
                   write.descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE) {
            write.pImageInfo = &imageInfos_[imgIdx++];
        } else if (write.descriptorType == VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR) {
            accelInfos_[asIdx].pAccelerationStructures = &accelHandles_[asIdx];
            write.pNext = &accelInfos_[asIdx++];
        }
    }

    if (!writes_.empty()) {
        render::updateDescriptorSetsChecked(device, static_cast<uint32_t>(writes_.size()), writes_.data());
    }
}

SceneVkDescriptorPool::~SceneVkDescriptorPool() {
    destroy();
}

bool SceneVkDescriptorPool::init(VkDevice device, uint32_t maxSets,
                                 const std::vector<VkDescriptorPoolSize>& customSizes) {
    destroy();
    device_ = device;

    std::vector<VkDescriptorPoolSize> poolSizes = customSizes;
    if (poolSizes.empty()) {
        poolSizes = {
            { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, maxSets * 2 },
            { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, maxSets * 5 },
            { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, maxSets * 8 },
            { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, maxSets * 4 }
        };
    }

    VkDescriptorPoolCreateInfo poolInfo{};
    poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    poolInfo.flags = 0;
    poolInfo.maxSets = maxSets;
    poolInfo.poolSizeCount = static_cast<uint32_t>(poolSizes.size());
    poolInfo.pPoolSizes = poolSizes.data();

    if (vkCreateDescriptorPool(device_, &poolInfo, nullptr, &pool_) != VK_SUCCESS) {
        LOG_ERROR("SceneVkDescriptorPool: Failed to create descriptor pool");
        return false;
    }
    return true;
}

void SceneVkDescriptorPool::destroy() {
    if (device_ != VK_NULL_HANDLE && pool_ != VK_NULL_HANDLE) {
        vkDestroyDescriptorPool(device_, pool_, nullptr);
        pool_ = VK_NULL_HANDLE;
    }
}

VkDescriptorSet SceneVkDescriptorPool::allocate(VkDescriptorSetLayout layout) {
    assert(pool_ != VK_NULL_HANDLE);

    VkDescriptorSetAllocateInfo allocInfo{};
    allocInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    allocInfo.descriptorPool = pool_;
    allocInfo.descriptorSetCount = 1;
    allocInfo.pSetLayouts = &layout;

    VkDescriptorSet set = VK_NULL_HANDLE;
    VkResult res = vkAllocateDescriptorSets(device_, &allocInfo, &set);
    if (res != VK_SUCCESS) {
        LOG_ERROR("SceneVkDescriptorPool: Failed to allocate descriptor set: %d", res);
        return VK_NULL_HANDLE;
    }
    return set;
}

void SceneVkDescriptorPool::reset() {
    if (device_ != VK_NULL_HANDLE && pool_ != VK_NULL_HANDLE) {
        vkResetDescriptorPool(device_, pool_, 0);
    }
}

} // namespace bro::scene::vk
