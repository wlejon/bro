#pragma once

// GPUCommandEncoder, GPURenderPassEncoder, GPUComputePassEncoder and
// GPURenderBundleEncoder. As the standard has it, a bad command makes the
// encoder invalid, which is reported once, by finish(); a call after end() or
// finish() is an error at once.

#include "webgpu/gpu/commands.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace bro::webgpu {

/// What a command encoder and its passes (or a bundle encoder) record into.
struct Encoding {
    enum class State : uint8_t { Open, Locked, Ended };   // Locked: a pass is open
    State state = State::Open;
    const uint64_t serial = nextSerial();   // GPUObject::takenBy_
    static uint64_t nextSerial();
    std::string error;   // the first
    CommandList list;
    void fail(std::string why) {
        if (error.empty()) error = std::move(why);
    }
};

/// GPUDebugCommandsMixin.
class DebugCommands : public GPUObject {
public:
    void pushDebugGroup(const std::string& groupLabel);
    void popDebugGroup();
    void insertDebugMarker(const std::string& markerLabel);

protected:
    DebugCommands(std::shared_ptr<GPUDevice> device, const char* kind, std::string label,
                  std::shared_ptr<Encoding> encoding);
    /// Whether `call` may record; if not, that has been reported.
    virtual bool open(const char* call) = 0;
    void fail(const char* call, const std::string& why);
    void record(Command command) { encoding_->list.commands.push_back(std::move(command)); }
    /// `object` is usable, and is kept until the commands have been submitted; else the encoder has failed.
    bool take(const char* call, const std::shared_ptr<GPUObject>& object, const char* what);

    std::shared_ptr<Encoding> encoding_;
    uint32_t debugDepth_ = 0;
};

/// GPUBindingCommandsMixin.
class BindingCommands : public DebugCommands {
public:
    /// A null `group` takes the one there away.
    void setBindGroup(uint32_t index, const std::shared_ptr<GPUBindGroup>& group,
                      std::span<const uint32_t> dynamicOffsets = {});

protected:
    BindingCommands(std::shared_ptr<GPUDevice> device, const char* kind, std::string label,
                    std::shared_ptr<Encoding> encoding)
        : DebugCommands(std::move(device), kind, std::move(label), std::move(encoding)) {}
    /// The pass's scope gets what a group binds, where setting it is a use.
    virtual void groupSet(const char* call, GPUBindGroup& group) = 0;
    /// The groups go with the pipeline: empty, or what is wrong. What it finds is kept until either changes.
    std::string checkGroups(const PipelineBase& pipeline);
    void resetGroups();

    GPUBindGroup* groups_[kMaxBindGroups]{};
    std::vector<uint32_t> groupOffsets_[kMaxBindGroups];
    bool groupsChecked_ = false;
};

/// GPURenderCommandsMixin.
class RenderCommands : public BindingCommands {
public:
    void setPipeline(const std::shared_ptr<GPURenderPipeline>& pipeline);
    void setIndexBuffer(const std::shared_ptr<GPUBuffer>& buffer, IndexFormat format, uint64_t offset = 0,
                        std::optional<uint64_t> size = {});
    /// A null `buffer` takes the one there away.
    void setVertexBuffer(uint32_t slot, const std::shared_ptr<GPUBuffer>& buffer, uint64_t offset = 0,
                         std::optional<uint64_t> size = {});
    void draw(uint32_t vertexCount, uint32_t instanceCount = 1, uint32_t firstVertex = 0, uint32_t firstInstance = 0);
    void drawIndexed(uint32_t indexCount, uint32_t instanceCount = 1, uint32_t firstIndex = 0, int32_t baseVertex = 0,
                     uint32_t firstInstance = 0);
    void drawIndirect(const std::shared_ptr<GPUBuffer>& indirectBuffer, uint64_t indirectOffset);
    void drawIndexedIndirect(const std::shared_ptr<GPUBuffer>& indirectBuffer, uint64_t indirectOffset);

protected:
    RenderCommands(std::shared_ptr<GPUDevice> device, const char* kind, std::string label,
                   std::shared_ptr<Encoding> encoding)
        : BindingCommands(std::move(device), kind, std::move(label), std::move(encoding)) {}
    virtual UsageScope& scope() = 0;
    void groupSet(const char* call, GPUBindGroup& group) override;
    void conflict(const char* call, const GPUObject& object);
    void resetState();   // as a pass begins, and after its bundles

    RenderTargetLayout targets_;
    bool depthReadOnly_ = false, stencilReadOnly_ = false;
    uint64_t drawCount_ = 0;

private:
    bool checkDraw(const char* call, bool indexed);
    void indirect(const char* call, const std::shared_ptr<GPUBuffer>& buffer, uint64_t offset, bool indexed);
    /// The vertex buffers hold what a direct draw reads of them.
    bool checkReach(const char* call, std::optional<uint64_t> vertices, uint64_t instances);

    struct Bound {
        GPUBuffer* buffer = nullptr;
        uint64_t size = 0;
    };
    GPURenderPipeline* pipeline_ = nullptr;
    Bound vertices_[kMaxVertexBuffers];
    Bound index_;
    IndexFormat indexFormat_ = IndexFormat::Undefined;
};

class GPURenderPassEncoder final : public RenderCommands {
public:
    /// Made by GPUCommandEncoder::beginRenderPass.
    GPURenderPassEncoder(std::shared_ptr<GPUDevice> device, std::shared_ptr<Encoding> encoding,
                         std::shared_ptr<RenderPass> pass, bool valid);

    void setViewport(float x, float y, float width, float height, float minDepth, float maxDepth);
    void setScissorRect(uint32_t x, uint32_t y, uint32_t width, uint32_t height);
    void setBlendConstant(const Color& color);
    void setStencilReference(uint32_t reference);
    void beginOcclusionQuery(uint32_t queryIndex);
    void endOcclusionQuery();
    void executeBundles(const std::vector<std::shared_ptr<GPURenderBundle>>& bundles);
    void end();

private:
    bool open(const char* call) override;
    UsageScope& scope() override { return pass_->scope; }

    std::shared_ptr<RenderPass> pass_;
    bool ended_ = false;
    bool querying_ = false;
};

class GPUComputePassEncoder final : public BindingCommands {
public:
    /// Made by GPUCommandEncoder::beginComputePass.
    GPUComputePassEncoder(std::shared_ptr<GPUDevice> device, std::shared_ptr<Encoding> encoding, std::string label,
                          bool valid);

    void setPipeline(const std::shared_ptr<GPUComputePipeline>& pipeline);
    void dispatchWorkgroups(uint32_t x, uint32_t y = 1, uint32_t z = 1);
    void dispatchWorkgroupsIndirect(const std::shared_ptr<GPUBuffer>& indirectBuffer, uint64_t indirectOffset);
    void end();

private:
    bool open(const char* call) override;
    void groupSet(const char*, GPUBindGroup&) override {}
    /// Check the state, and say what a dispatch with it does; null when it is wrong.
    std::shared_ptr<const UsageScope> dispatchScope(const char* call, GPUBuffer* indirect);

    GPUComputePipeline* pipeline_ = nullptr;
    std::shared_ptr<const UsageScope> scope_;   // of the last dispatch, while nothing has changed
    bool ended_ = false;
};

class GPURenderBundleEncoder final : public RenderCommands {
public:
    GPURenderBundleEncoder(std::shared_ptr<GPUDevice> device, const RenderBundleEncoderDescriptor& descriptor);

    std::shared_ptr<GPURenderBundle> finish(const std::string& label = {});

private:
    bool open(const char* call) override;
    UsageScope& scope() override { return scope_; }

    UsageScope scope_;
};

class GPUCommandEncoder final : public DebugCommands {
public:
    GPUCommandEncoder(std::shared_ptr<GPUDevice> device, const std::string& label);

    std::shared_ptr<GPURenderPassEncoder> beginRenderPass(const RenderPassDescriptor& descriptor);
    std::shared_ptr<GPUComputePassEncoder> beginComputePass(const ComputePassDescriptor& descriptor = {});
    /// Without `size`, what is left of the source.
    void copyBufferToBuffer(const std::shared_ptr<GPUBuffer>& source, uint64_t sourceOffset,
                            const std::shared_ptr<GPUBuffer>& destination, uint64_t destinationOffset,
                            std::optional<uint64_t> size = {});
    void copyBufferToTexture(const TexelCopyBufferInfo& source, const TexelCopyTextureInfo& destination,
                             const Extent3D& copySize);
    void copyTextureToBuffer(const TexelCopyTextureInfo& source, const TexelCopyBufferInfo& destination,
                             const Extent3D& copySize);
    void copyTextureToTexture(const TexelCopyTextureInfo& source, const TexelCopyTextureInfo& destination,
                              const Extent3D& copySize);
    void clearBuffer(const std::shared_ptr<GPUBuffer>& buffer, uint64_t offset = 0, std::optional<uint64_t> size = {});
    void resolveQuerySet(const std::shared_ptr<GPUQuerySet>& querySet, uint32_t firstQuery, uint32_t queryCount,
                         const std::shared_ptr<GPUBuffer>& destination, uint64_t destinationOffset);
    std::shared_ptr<GPUCommandBuffer> finish(const std::string& label = {});

private:
    bool open(const char* call) override;
    void copyLinear(const char* call, const TexelCopyBufferInfo& linear, const TexelCopyTextureInfo& texture,
                    const Extent3D& size, bool toTexture);
    std::string checkRenderPass(RenderPass& pass);
    std::string checkDepthAttachment(RenderPass& pass);
    std::string checkStamps(const PassTimestampWrites& writes);
};

} // namespace bro::webgpu
