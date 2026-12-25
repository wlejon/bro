#pragma once

// Recorded commands into Vulkan's. ResourceRecorder brings resources to the
// state their next use needs: their first contents (zero, unless the use
// writes all of it), then the barrier. CommandExecutor replays a command
// buffer's list on top of it. Both write into the queue's open command buffer.

#include "webgpu/gpu/commands.h"

#include <vulkan/vulkan.h>

#include <cstdint>
#include <memory>
#include <span>
#include <vector>

namespace bro::webgpu {

class ResourceRecorder {
public:
    ResourceRecorder(GPUDevice& device, VkCommandBuffer commands) : device_(device), vk_(commands) {}

    /// Barriers are gathered until flush(). `overwrites`: the use writes the whole of it.
    void useBuffer(GPUBuffer& buffer, const Access& access, bool overwrites = false);
    void useTexture(GPUTexture& texture, const SubresourceRange& range, VkImageLayout layout, const Access& access,
                    bool overwrites = false);
    /// Only the barrier: its contents are the caller's concern.
    void transition(GPUTexture& texture, const SubresourceRange& range, VkImageLayout layout, const Access& access) {
        barriers_.image(*texture.image(), range, layout, access);
    }
    /// Clear to zero what has no contents yet.
    void initBuffer(GPUBuffer& buffer);
    void initTexture(GPUTexture& texture, const SubresourceRange& range);
    /// Clear some aspects (FormatAspect) to zero, whatever they have.
    void clearTexture(GPUTexture& texture, const SubresourceRange& range, uint8_t aspects);
    void flush() { barriers_.flush(vk_); }

    VkCommandBuffer vk() const { return vk_; }
    GPUDevice& device() const { return device_; }

private:
    GPUDevice& device_;
    VkCommandBuffer vk_;
    BarrierBatch barriers_;
};

class CommandExecutor {
public:
    CommandExecutor(GPUDevice& device, VkCommandBuffer commands) : resources_(device, commands), vk_(commands) {}

    void run(const CommandList& list);
    /// After the last list: what was copied for the CPU to read becomes visible to it.
    void finish();

private:
    struct BoundGroup {
        GPUBindGroup* group = nullptr;
        const uint32_t* offsets = nullptr;
        uint32_t offsetCount = 0;
    };

    void execute(const cmd::CopyBuffer& c);
    void execute(const cmd::CopyBufferTexture& c);
    void execute(const cmd::CopyTexture& c);
    void execute(const cmd::ClearBuffer& c);
    void execute(const cmd::ResolveQueries& c);
    void execute(const cmd::BeginRenderPass& c);
    void execute(const cmd::EndRenderPass& c);
    void execute(const cmd::BeginComputePass& c);
    void execute(const cmd::EndComputePass& c);
    void execute(const cmd::SetRenderPipeline& c);
    void execute(const cmd::SetComputePipeline& c);
    void execute(const cmd::SetBindGroup& c);
    void execute(const cmd::SetVertexBuffer& c);
    void execute(const cmd::SetIndexBuffer& c);
    void execute(const cmd::Draw& c);
    void execute(const cmd::DrawIndexed& c);
    void execute(const cmd::DrawIndirect& c);
    void execute(const cmd::SetViewport& c);
    void execute(const cmd::SetScissor& c);
    void execute(const cmd::SetBlendConstant& c);
    void execute(const cmd::SetStencilReference& c);
    void execute(const cmd::BeginOcclusionQuery& c);
    void execute(const cmd::EndOcclusionQuery& c);
    void execute(const cmd::ExecuteBundle& c);
    void execute(const cmd::Dispatch& c);
    void execute(const cmd::DispatchIndirect& c);
    void execute(const cmd::PushLabel& c);
    void execute(const cmd::PopLabel& c);

    void prepare(const UsageScope& scope, const RenderPass* pass);   // contents and barriers
    void resetState();
    void checkIndirect(std::span<const IndirectDraw> draws);   // before the pass they are in
    void bindGroups(const PipelineBase& pipeline, VkPipelineBindPoint point);
    void setViewport(float x, float y, float width, float height, float minDepth, float maxDepth);
    void beginStamps(const PassTimestampWrites& writes);
    void endStamps(const PassTimestampWrites& writes);
    void wroteForCpu(const GPUBuffer& buffer) { cpuReads_ |= (buffer.usage() & BufferUsage::MapRead) != 0; }

    ResourceRecorder resources_;
    VkCommandBuffer vk_;
    const CommandList* list_ = nullptr;   // a bundle's while it runs

    std::shared_ptr<RenderPass> pass_;
    std::shared_ptr<PassTimestampWrites> computeStamps_;
    GPURenderPipeline* renderPipeline_ = nullptr;
    GPUComputePipeline* computePipeline_ = nullptr;
    GPUPipelineLayout* boundLayout_ = nullptr;   // the sets bound went with it
    BoundGroup groups_[kMaxBindGroups];
    uint32_t dirtyGroups_ = 0;
    VkBuffer indirect_ = VK_NULL_HANDLE;   // the pass's checked arguments; null: they are not drawn
    uint32_t indirectBase_ = 0;            // of a DrawIndirect's index, to be one in `indirect_`
    VkRect2D scissor_{};
    bool noViewport_ = false;   // it is empty, which Vulkan has no viewport for
    uint32_t query_ = 0;
    bool cpuReads_ = false;
};

} // namespace bro::webgpu
