#pragma once

// Resource states. Every buffer, and every mip level of every layer of a
// texture, carries what the commands recorded so far (in queue order) did to
// it last; recording the next use asks a BarrierBatch for it, which adds a
// synchronization2 barrier only where one is needed: after a write, or for
// another layout. States outlive a submission, so a barrier recorded later
// orders against the submissions before it too (one queue).
//
// A UsageScope is the standard's: what one render pass or one dispatch does
// to each resource, all at once. It answers whether those uses go together,
// and is what is transitioned to before the pass or dispatch begins.

#include "webgpu/gpu/enums.h"

#include <vulkan/vulkan.h>

#include <cstdint>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace bro::webgpu {

class GPUBindGroup;
class GPUBuffer;
class GPUTexture;
class GPUTextureView;
class TextureImage;

/// How a command uses a resource.
struct Access {
    VkPipelineStageFlags2 stages = 0;
    VkAccessFlags2 access = 0;
    bool write = false;
};

struct AccessState {
    VkPipelineStageFlags2 writeStages = 0;   // of the last write (or layout change)
    VkAccessFlags2 writeAccess = 0;
    VkPipelineStageFlags2 readStages = 0;    // of the reads since, which see it
    VkAccessFlags2 readAccess = 0;
};
struct SubresourceState : AccessState {
    VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
};

/// Mip levels and layers of a texture.
struct SubresourceRange {
    uint32_t baseMip = 0, mips = 1;
    uint32_t baseLayer = 0, layers = 1;
};

/// Barriers gathered, then recorded together.
class BarrierBatch {
public:
    void buffer(AccessState& state, const Access& next);
    void image(TextureImage& image, const SubresourceRange& range, VkImageLayout layout, const Access& next);
    void flush(VkCommandBuffer cmd);

private:
    VkMemoryBarrier2 memory_{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    bool hasMemory_ = false;
    std::vector<VkImageMemoryBarrier2> images_;
};

/// The standard's internal usages.
namespace Use {
inline constexpr uint32_t Input = 0x1, Constant = 0x2, StorageRead = 0x4, Storage = 0x8, AttachmentRead = 0x10,
                          Attachment = 0x20;
/// Whether these may all be of one subresource in one scope.
constexpr bool compatible(uint32_t uses) {
    constexpr uint32_t kReads = Input | Constant | StorageRead | AttachmentRead;
    return (uses & ~kReads) == 0 || uses == Storage || uses == Attachment;
}
}

class UsageScope {
public:
    struct BufferUse {
        uint32_t uses = 0;
        VkPipelineStageFlags2 stages = 0;
        VkAccessFlags2 access = 0;
    };
    struct TextureUse {
        uint32_t uses = 0;
        VkPipelineStageFlags2 stages = 0;
        VkAccessFlags2 access = 0;
        VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
    };

    // Each answers false when the use conflicts with one already there.
    bool add(GPUBuffer& buffer, uint32_t use, VkPipelineStageFlags2 stages, VkAccessFlags2 access);
    bool add(GPUTexture& texture, const SubresourceRange& range, uint32_t use, VkPipelineStageFlags2 stages,
             VkAccessFlags2 access, VkImageLayout layout);
    /// Everything the group binds. A group already added is not looked at again.
    bool add(GPUBindGroup& group);
    /// A bundle's scope.
    bool add(const UsageScope& other);

    const std::unordered_map<GPUBuffer*, BufferUse>& buffers() const { return buffers_; }
    /// A texture's uses, one per subresource (TextureImage::index).
    const std::unordered_map<GPUTexture*, std::vector<TextureUse>>& textures() const { return textures_; }

private:
    bool addUse(GPUTexture& texture, uint32_t subresource, const TextureUse& use);

    std::unordered_map<GPUBuffer*, BufferUse> buffers_;
    std::unordered_map<GPUTexture*, std::vector<TextureUse>> textures_;
    std::unordered_set<GPUBindGroup*> groups_;
};

/// The shader stages of a ShaderStage visibility.
VkPipelineStageFlags2 shaderPipelineStages(uint32_t visibility);

} // namespace bro::webgpu
