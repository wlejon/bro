#include "webgpu/gpu/state.h"

#include "webgpu/gpu/bindings.h"
#include "webgpu/gpu/resources.h"

namespace bro::webgpu {

namespace {

// Whether a read has to wait: the last write is not yet visible to it.
bool unseen(const AccessState& s, const Access& read) {
    return s.writeStages != 0 && ((read.stages & ~s.readStages) != 0 || (read.access & ~s.readAccess) != 0);
}

void noteWrite(AccessState& s, const Access& a) {
    s.writeStages = a.stages;
    s.writeAccess = a.access;
    s.readStages = 0;
    s.readAccess = 0;
}

bool sameBarrier(const VkImageMemoryBarrier2& a, const VkImageMemoryBarrier2& b) {
    return a.image == b.image && a.srcStageMask == b.srcStageMask && a.srcAccessMask == b.srcAccessMask &&
           a.dstStageMask == b.dstStageMask && a.dstAccessMask == b.dstAccessMask && a.oldLayout == b.oldLayout &&
           a.newLayout == b.newLayout;
}

} // namespace

VkPipelineStageFlags2 shaderPipelineStages(uint32_t visibility) {
    VkPipelineStageFlags2 stages = 0;
    if (visibility & ShaderStage::Vertex) stages |= VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT;
    if (visibility & ShaderStage::Fragment) stages |= VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
    if (visibility & ShaderStage::Compute) stages |= VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    return stages;
}

void BarrierBatch::buffer(AccessState& s, const Access& next) {
    VkPipelineStageFlags2 src = 0, dst = next.stages;
    VkAccessFlags2 dstAccess = next.access;
    if (next.write) {
        src = s.writeStages | s.readStages;
    } else if (unseen(s, next)) {
        src = s.writeStages;
        dst |= s.readStages;
        dstAccess |= s.readAccess;
    }
    if (src != 0) {
        hasMemory_ = true;
        memory_.srcStageMask |= src;
        memory_.srcAccessMask |= s.writeAccess;
        memory_.dstStageMask |= dst;
        memory_.dstAccessMask |= dstAccess;
    }
    if (next.write) {
        noteWrite(s, next);
    } else {
        s.readStages |= next.stages;
        s.readAccess |= next.access;
    }
}

void BarrierBatch::image(TextureImage& image, const SubresourceRange& range, VkImageLayout layout,
                         const Access& next) {
    size_t previousLayer = images_.size();   // where the barriers of the layer before begin
    for (uint32_t layer = range.baseLayer; layer < range.baseLayer + range.layers; ++layer) {
        const size_t first = images_.size();
        for (uint32_t mip = range.baseMip; mip < range.baseMip + range.mips; ++mip) {
            SubresourceState& s = image.state(image.index(mip, layer));
            const bool change = s.layout != layout;
            const bool wait = change || (next.write ? (s.writeStages | s.readStages) != 0 : unseen(s, next));
            if (wait) {
                VkImageMemoryBarrier2 b{};
                b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
                b.srcStageMask = change || next.write ? s.writeStages | s.readStages : s.writeStages;
                b.srcAccessMask = s.writeAccess;
                b.dstStageMask = next.stages;
                b.dstAccessMask = next.access;
                if (!change && !next.write) {
                    b.dstStageMask |= s.readStages;
                    b.dstAccessMask |= s.readAccess;
                }
                b.oldLayout = s.layout;
                b.newLayout = layout;
                b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                b.image = image.vk();
                b.subresourceRange = {image.aspects(), mip, 1, layer, 1};
                VkImageMemoryBarrier2* last = images_.size() > first ? &images_.back() : nullptr;
                if (last && sameBarrier(*last, b) &&
                    last->subresourceRange.baseMipLevel + last->subresourceRange.levelCount == mip)
                    ++last->subresourceRange.levelCount;
                else
                    images_.push_back(b);
            }
            if (next.write) {
                noteWrite(s, next);
            } else if (change) {
                // The layout change is a write these reads see, and a later
                // read elsewhere waits for (nothing left to make available).
                s.writeStages = next.stages;
                s.writeAccess = 0;
                s.readStages = next.stages;
                s.readAccess = next.access;
            } else {
                s.readStages |= next.stages;
                s.readAccess |= next.access;
            }
            s.layout = layout;
        }
        // The same barrier as the layer before's: one over both.
        if (images_.size() == first + 1 && first == previousLayer + 1) {
            VkImageMemoryBarrier2& before = images_[previousLayer];
            const VkImageMemoryBarrier2& now = images_[first];
            if (sameBarrier(before, now) &&
                before.subresourceRange.baseMipLevel == now.subresourceRange.baseMipLevel &&
                before.subresourceRange.levelCount == now.subresourceRange.levelCount &&
                before.subresourceRange.baseArrayLayer + before.subresourceRange.layerCount == layer) {
                ++before.subresourceRange.layerCount;
                images_.pop_back();
                continue;
            }
        }
        previousLayer = first;
    }
}

void BarrierBatch::flush(VkCommandBuffer cmd) {
    if (!hasMemory_ && images_.empty()) return;
    VkDependencyInfo dep{};
    dep.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
    dep.memoryBarrierCount = hasMemory_ ? 1u : 0u;
    dep.pMemoryBarriers = &memory_;
    dep.imageMemoryBarrierCount = static_cast<uint32_t>(images_.size());
    dep.pImageMemoryBarriers = images_.data();
    vkCmdPipelineBarrier2(cmd, &dep);
    memory_ = VkMemoryBarrier2{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    hasMemory_ = false;
    images_.clear();
}

bool UsageScope::add(GPUBuffer& buffer, uint32_t use, VkPipelineStageFlags2 stages, VkAccessFlags2 access) {
    BufferUse& u = buffers_[&buffer];
    u.uses |= use;
    u.stages |= stages;
    u.access |= access;
    return Use::compatible(u.uses);
}

bool UsageScope::addUse(GPUTexture& texture, uint32_t subresource, const TextureUse& use) {
    std::vector<TextureUse>& subs = textures_[&texture];
    if (subs.empty()) subs.resize(size_t{texture.mipLevelCount()} * texture.arrayLayers());
    TextureUse& u = subs[subresource];
    // Layouts agree wherever the uses do (GPUTexture::sampledLayout), but for
    // a read-only attachment whose other aspect is written.
    const bool sameLayout = u.uses == 0 || u.layout == use.layout;
    u.uses |= use.uses;
    u.stages |= use.stages;
    u.access |= use.access;
    u.layout = use.layout;
    return sameLayout && Use::compatible(u.uses);
}

bool UsageScope::add(GPUTexture& texture, const SubresourceRange& range, uint32_t use, VkPipelineStageFlags2 stages,
                     VkAccessFlags2 access, VkImageLayout layout) {
    bool ok = true;
    for (uint32_t layer = range.baseLayer; layer < range.baseLayer + range.layers; ++layer)
        for (uint32_t mip = range.baseMip; mip < range.baseMip + range.mips; ++mip)
            ok &= addUse(texture, layer * texture.mipLevelCount() + mip, {use, stages, access, layout});
    return ok;
}

bool UsageScope::add(GPUBindGroup& group) {
    if (!groups_.insert(&group).second) return true;
    bool ok = true;
    for (const GPUBindGroup::BufferUse& b : group.bufferUses()) ok &= add(*b.buffer, b.use, b.stages, b.access);
    for (const GPUBindGroup::TextureUse& t : group.textureUses())
        ok &= add(t.view->texture(), t.view->range(), t.use, t.stages, t.access, t.layout);
    return ok;
}

bool UsageScope::add(const UsageScope& other) {
    bool ok = true;
    for (const auto& [buffer, u] : other.buffers_) ok &= add(*buffer, u.uses, u.stages, u.access);
    for (const auto& [texture, subs] : other.textures_)
        for (uint32_t i = 0; i < subs.size(); ++i)
            if (subs[i].uses != 0) ok &= addUse(*texture, i, subs[i]);
    return ok;
}

} // namespace bro::webgpu
