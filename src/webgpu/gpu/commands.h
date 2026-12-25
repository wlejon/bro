#pragma once

// What the encoders record: plain commands, checked as they are recorded and
// turned into Vulkan's by CommandExecutor when they are submitted, which is
// when the states of the resources they use are known.

#include "webgpu/gpu/bindings.h"
#include "webgpu/gpu/device.h"
#include "webgpu/gpu/pipelines.h"
#include "webgpu/gpu/resources.h"
#include "webgpu/gpu/state.h"

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_set>
#include <variant>
#include <vector>

namespace bro::webgpu {

class GPURenderBundle;

/// An indirect draw's arguments, and the indices there are for them: checked
/// on the GPU before the pass (IndirectKernel).
struct IndirectDraw {
    GPUBuffer* buffer = nullptr;
    uint64_t offset = 0;
    bool indexed = false;
    uint32_t indices = 0;
};

/// A render pass: its descriptor, and what everything in it does to each resource.
struct RenderPass {
    RenderPassDescriptor desc;
    RenderTargetLayout targets;
    uint32_t width = 0, height = 0;
    UsageScope scope;
    std::vector<uint32_t> occlusionQueries;   // those it writes
    uint32_t firstIndirect = 0, indirectCount = 0;   // of CommandList::indirect, its bundles' too
};

/// One side of a texture copy.
struct TextureCopy {
    GPUTexture* texture = nullptr;
    uint32_t mip = 0;
    Origin3D origin;
    uint8_t aspects = 0;   // FormatAspect
};

namespace cmd {
struct CopyBuffer { GPUBuffer* source; uint64_t sourceOffset; GPUBuffer* destination; uint64_t destinationOffset, size; };
struct CopyBufferTexture {
    GPUBuffer* buffer;
    bool toTexture;
    uint64_t offset;
    uint32_t bytesPerRow, rowsPerImage;   // 0: tight
    TextureCopy texture;
    Extent3D size;
};
struct CopyTexture { TextureCopy source, destination; Extent3D size; };
struct ClearBuffer { GPUBuffer* buffer; uint64_t offset, size; };
struct ResolveQueries { GPUQuerySet* set; uint32_t first, count; GPUBuffer* destination; uint64_t offset; };

struct BeginRenderPass { std::shared_ptr<RenderPass> pass; };
struct EndRenderPass {};
struct BeginComputePass { std::shared_ptr<PassTimestampWrites> stamps; };   // null: none
struct EndComputePass {};

struct SetRenderPipeline { GPURenderPipeline* pipeline; };
struct SetComputePipeline { GPUComputePipeline* pipeline; };
struct SetBindGroup { uint32_t index; GPUBindGroup* group; uint32_t firstOffset, offsetCount; };   // group null: unset
struct SetVertexBuffer { uint32_t slot; GPUBuffer* buffer; uint64_t offset, size; };                // buffer null: unset
struct SetIndexBuffer { GPUBuffer* buffer; IndexFormat format; uint64_t offset; };
struct Draw { uint32_t vertices, instances, firstVertex, firstInstance; };
struct DrawIndexed { uint32_t indices, instances, firstIndex; int32_t baseVertex; uint32_t firstInstance; };
struct DrawIndirect { uint32_t index; };   // in CommandList::indirect
struct SetViewport { float x, y, width, height, minDepth, maxDepth; };
struct SetScissor { uint32_t x, y, width, height; };
struct SetBlendConstant { float rgba[4]; };
struct SetStencilReference { uint32_t reference; };
struct BeginOcclusionQuery { uint32_t index; };
struct EndOcclusionQuery {};
struct ExecuteBundle { GPURenderBundle* bundle; uint32_t firstIndirect; };   // where its indirect draws are in the pass's list

/// `scope`: what the dispatch does to each resource (shared by those alike).
struct Dispatch { uint32_t x, y, z; std::shared_ptr<const UsageScope> scope; };
struct DispatchIndirect { GPUBuffer* buffer; uint64_t offset; std::shared_ptr<const UsageScope> scope; };

struct PushLabel { uint32_t label; };   // in CommandList::labels
struct PopLabel {};
}

using Command =
    std::variant<cmd::CopyBuffer, cmd::CopyBufferTexture, cmd::CopyTexture, cmd::ClearBuffer, cmd::ResolveQueries,
                 cmd::BeginRenderPass, cmd::EndRenderPass, cmd::BeginComputePass, cmd::EndComputePass,
                 cmd::SetRenderPipeline, cmd::SetComputePipeline, cmd::SetBindGroup, cmd::SetVertexBuffer,
                 cmd::SetIndexBuffer, cmd::Draw, cmd::DrawIndexed, cmd::DrawIndirect, cmd::SetViewport,
                 cmd::SetScissor, cmd::SetBlendConstant, cmd::SetStencilReference, cmd::BeginOcclusionQuery,
                 cmd::EndOcclusionQuery, cmd::ExecuteBundle, cmd::Dispatch, cmd::DispatchIndirect, cmd::PushLabel,
                 cmd::PopLabel>;

struct CommandList {
    std::vector<Command> commands;
    std::vector<uint32_t> offsets;     // SetBindGroup's dynamic ones
    std::vector<std::string> labels;
    std::vector<IndirectDraw> indirect;
    /// What the commands name, kept alive.
    std::unordered_set<std::shared_ptr<GPUObject>> refs;

    // What must not be destroyed (nor a buffer mapped) when they are submitted.
    std::unordered_set<GPUBuffer*> buffers;
    std::unordered_set<GPUTexture*> textures;
    std::unordered_set<GPUQuerySet*> querySets;

    /// Everything a scope uses is used by the commands.
    void use(const UsageScope& scope) {
        for (const auto& [buffer, u] : scope.buffers()) buffers.insert(buffer);
        for (const auto& [texture, u] : scope.textures()) textures.insert(texture);
    }
};

class GPUCommandBuffer final : public GPUObject {
public:
    GPUCommandBuffer(std::shared_ptr<GPUDevice> device, std::string label, CommandList list, bool valid)
        : GPUObject(std::move(device), "CommandBuffer", std::move(label)), list_(std::move(list)) {
        setValid(valid);
    }

    // --- For the module's own classes ---
    const CommandList& list() const { return list_; }
    bool submitted() const { return submitted_; }
    /// It goes to the queue once; then it lets go of what it holds.
    void setSubmitted() { submitted_ = true; }
    void release() { list_ = CommandList{}; }

private:
    CommandList list_;
    bool submitted_ = false;
};

class GPURenderBundle final : public GPUObject {
public:
    GPURenderBundle(std::shared_ptr<GPUDevice> device, std::string label, CommandList list, UsageScope scope,
                    RenderTargetLayout targets, bool depthReadOnly, bool stencilReadOnly, uint64_t drawCount, bool valid)
        : GPUObject(std::move(device), "RenderBundle", std::move(label)), list_(std::move(list)),
          scope_(std::move(scope)), targets_(std::move(targets)), depthReadOnly_(depthReadOnly),
          stencilReadOnly_(stencilReadOnly), drawCount_(drawCount) {
        setValid(valid);
    }

    // --- For the module's own classes ---
    const CommandList& list() const { return list_; }
    const UsageScope& scope() const { return scope_; }
    const RenderTargetLayout& targets() const { return targets_; }
    bool depthReadOnly() const { return depthReadOnly_; }
    bool stencilReadOnly() const { return stencilReadOnly_; }
    uint64_t drawCount() const { return drawCount_; }

private:
    CommandList list_;
    UsageScope scope_;
    RenderTargetLayout targets_;
    bool depthReadOnly_ = false, stencilReadOnly_ = false;
    uint64_t drawCount_ = 0;
};

} // namespace bro::webgpu
