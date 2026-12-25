#pragma once

// GPUBindGroupLayout, GPUPipelineLayout and GPUBindGroup.

#include "webgpu/gpu/device.h"
#include "webgpu/gpu/resources.h"
#include "webgpu/gpu/state.h"

#include <vulkan/vulkan.h>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace bro::webgpu {

/// Descriptor sets of one layout, taken from pools made as they are needed
/// and given back to be written again.
class DescriptorSets {
public:
    DescriptorSets(VkDevice device, VkDescriptorSetLayout layout, std::vector<VkDescriptorPoolSize> perSet);
    ~DescriptorSets();
    DescriptorSets(const DescriptorSets&) = delete;
    DescriptorSets& operator=(const DescriptorSets&) = delete;

    VkDescriptorSet take();
    void giveBack(VkDescriptorSet set) { free_.push_back(set); }

private:
    VkDevice device_;
    VkDescriptorSetLayout layout_;   // its own: destroyed with it
    std::vector<VkDescriptorPoolSize> perSet_;
    std::vector<VkDescriptorPool> pools_;
    std::vector<VkDescriptorSet> free_;
};

class GPUBindGroupLayout final : public GPUObject {
public:
    /// `pipelineId` is nonzero for a layout an "auto" pipeline made: groups
    /// of it go only with that pipeline.
    GPUBindGroupLayout(std::shared_ptr<GPUDevice> device, const BindGroupLayoutDescriptor& descriptor,
                       uint64_t pipelineId = 0);
    /// An invalid one, for a call that failed.
    struct Invalid {};
    GPUBindGroupLayout(std::shared_ptr<GPUDevice> device, Invalid);
    ~GPUBindGroupLayout() override;

    void releaseNative() override;

    // --- For the module's own classes ---
    /// In binding order.
    const std::vector<BindGroupLayoutEntry>& entries() const { return entries_; }
    const BindGroupLayoutEntry* entry(uint32_t binding) const;
    /// The standard's group-equivalence.
    bool equivalent(const GPUBindGroupLayout& other) const;
    uint64_t pipelineId() const { return pipelineId_; }
    uint32_t dynamicOffsetCount() const { return dynamicOffsets_; }
    VkDescriptorSetLayout vk() const { return layout_; }
    const std::shared_ptr<DescriptorSets>& sets() const { return sets_; }

private:
    std::vector<BindGroupLayoutEntry> entries_;
    uint64_t pipelineId_ = 0;
    uint32_t dynamicOffsets_ = 0;
    VkDescriptorSetLayout layout_ = VK_NULL_HANDLE;
    std::shared_ptr<DescriptorSets> sets_;
};

/// Checks a binding against the limits of one shader stage and of a pipeline
/// layout, and counts it.
class BindingCounts {
public:
    void add(const BindGroupLayoutEntry& entry);
    /// Empty when everything counted is within `limits`.
    std::string overLimit(const Limits& limits) const;

private:
    struct Stage {
        uint32_t uniforms = 0, storages = 0, textures = 0, samplers = 0, storageTextures = 0;
    };
    Stage stages_[3];
    uint32_t dynamicUniforms_ = 0, dynamicStorages_ = 0;
};

class GPUPipelineLayout final : public GPUObject {
public:
    GPUPipelineLayout(std::shared_ptr<GPUDevice> device, const PipelineLayoutDescriptor& descriptor);
    ~GPUPipelineLayout() override;

    void releaseNative() override;

    // --- For the module's own classes ---
    uint32_t groupCount() const { return static_cast<uint32_t>(groups_.size()); }
    /// Null for an empty group.
    const std::shared_ptr<GPUBindGroupLayout>& group(uint32_t index) const { return groups_[index]; }
    VkPipelineLayout vk() const { return layout_; }

private:
    std::vector<std::shared_ptr<GPUBindGroupLayout>> groups_;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
};

class GPUBindGroup final : public GPUObject {
public:
    GPUBindGroup(std::shared_ptr<GPUDevice> device, const BindGroupDescriptor& descriptor);
    ~GPUBindGroup() override;

    void releaseNative() override;

    // --- For the module's own classes ---
    struct BufferUse {
        std::shared_ptr<GPUBuffer> buffer;
        uint32_t use = 0;                    // Use
        VkPipelineStageFlags2 stages = 0;
        VkAccessFlags2 access = 0;
        uint64_t offset = 0, size = 0;
        int32_t dynamic = -1;                // its index in dynamicBindings()
    };
    struct TextureUse {
        std::shared_ptr<GPUTextureView> view;
        uint32_t use = 0;
        VkPipelineStageFlags2 stages = 0;
        VkAccessFlags2 access = 0;
        VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
    };
    /// A buffer binding with a dynamic offset, in binding order: how far it may move.
    struct DynamicBinding {
        uint32_t binding = 0;
        uint64_t offset = 0, size = 0, bufferSize = 0;
        bool storage = false;
    };

    GPUBindGroupLayout& layout() const { return *layout_; }
    const std::vector<BufferUse>& bufferUses() const { return buffers_; }
    const std::vector<TextureUse>& textureUses() const { return textures_; }
    const std::vector<DynamicBinding>& dynamicBindings() const { return dynamic_; }
    /// The bytes bound at a buffer binding (0: none there).
    uint64_t boundSize(uint32_t binding) const;
    VkDescriptorSet vk() const { return set_; }

private:
    std::string bind(const BindGroupDescriptor& descriptor);   // empty, or what is wrong
    void write();

    std::shared_ptr<GPUBindGroupLayout> layout_;
    std::vector<BindGroupEntry> entries_;   // in binding order
    std::vector<BufferUse> buffers_;
    std::vector<TextureUse> textures_;
    std::vector<DynamicBinding> dynamic_;
    std::vector<std::pair<uint32_t, uint64_t>> sizes_;   // binding, bytes
    std::shared_ptr<DescriptorSets> sets_;
    VkDescriptorSet set_ = VK_NULL_HANDLE;
};

} // namespace bro::webgpu
