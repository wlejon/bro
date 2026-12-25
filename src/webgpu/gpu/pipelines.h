#pragma once

// GPUShaderModule, GPUComputePipeline and GPURenderPipeline.

#include "webgpu/gpu/bindings.h"
#include "webgpu/gpu/device.h"

#include <vulkan/vulkan.h>

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace bro::webgpu {

class GPUShaderModule final : public GPUObject {
public:
    GPUShaderModule(std::shared_ptr<GPUDevice> device, ShaderModuleDescriptor descriptor);
    ~GPUShaderModule() override;

    /// getCompilationInfo().messages.
    const std::vector<CompilationMessage>& messages() const { return messages_; }

    void releaseNative() override;

    // --- For the module's own classes ---
    const ShaderReflection& reflection() const { return reflection_; }
    VkShaderModule vk() const { return module_; }

private:
    ShaderReflection reflection_;
    std::vector<CompilationMessage> messages_;
    VkShaderModule module_ = VK_NULL_HANDLE;
};

/// One stage of a pipeline, its entry point found and its overrides given values.
struct PipelineStage {
    std::shared_ptr<GPUShaderModule> module;
    const ShaderEntryPoint* entry = nullptr;   // in the module's reflection
    std::vector<VkSpecializationMapEntry> specEntries;
    std::vector<uint8_t> specData;
    std::vector<std::pair<uint32_t, double>> values;   // an override's index in the reflection, its value

    /// `out` and what it points to stay valid as long as this is.
    void fill(VkPipelineShaderStageCreateInfo& out, VkSpecializationInfo& spec) const;
};

/// What the two kinds of pipeline share: the layout and what it asks of the bind groups.
class PipelineBase : public GPUObject {
public:
    std::shared_ptr<GPUBindGroupLayout> getBindGroupLayout(uint32_t index);

    // --- For the module's own classes ---
    /// Its descriptor passed every check: it is to be built, then valid if that works.
    bool checked() const { return checked_; }
    GPUPipelineLayout& layout() const { return *layout_; }
    /// The bytes a buffer binding whose layout does not say must have when a draw or dispatch uses it.
    struct MinimumSize {
        uint32_t group = 0, binding = 0;
        uint64_t size = 0;
    };
    const std::vector<MinimumSize>& minimumSizes() const { return minimumSizes_; }
    VkPipeline vk() const { return pipeline_; }
    void releaseNative() override;
    /// The driver's half: makes the VkPipeline. On any thread, touching
    /// nothing but this object and what it holds; its result goes to finishBuild().
    virtual VkResult build() = 0;
    /// Valid, or not and an Internal error's message answered.
    std::string finishBuild(VkResult result);

protected:
    PipelineBase(std::shared_ptr<GPUDevice> device, const char* kind, std::string label)
        : GPUObject(std::move(device), kind, std::move(label)) {}
    /// Find the stage's entry point, check its constants. Empty, or what is wrong.
    std::string resolveStage(const ProgrammableStage& from, uint32_t stage, PipelineStage& out);
    /// Take `explicitLayout`, or make one from what the stages use, and check them against it.
    std::string resolveLayout(const std::shared_ptr<GPUPipelineLayout>& explicitLayout,
                              const std::vector<const PipelineStage*>& stages);

    std::shared_ptr<GPUPipelineLayout> layout_;
    std::vector<MinimumSize> minimumSizes_;
    VkPipeline pipeline_ = VK_NULL_HANDLE;
    bool checked_ = false;
};

class GPUComputePipeline final : public PipelineBase {
public:
    GPUComputePipeline(std::shared_ptr<GPUDevice> device, const ComputePipelineDescriptor& descriptor);
    ~GPUComputePipeline() override;
    VkResult build() override;

private:
    PipelineStage stage_;
};

/// The attachments a render pass has, a pipeline draws to and a bundle was
/// recorded for: equal where they go together.
struct RenderTargetLayout {
    std::vector<TextureFormat> colorFormats;   // without trailing Undefined
    TextureFormat depthStencilFormat = TextureFormat::Undefined;
    uint32_t sampleCount = 1;
    bool operator==(const RenderTargetLayout&) const = default;
    void trim();
};

class GPURenderPipeline final : public PipelineBase {
public:
    GPURenderPipeline(std::shared_ptr<GPUDevice> device, const RenderPipelineDescriptor& descriptor);
    ~GPURenderPipeline() override;
    VkResult build() override;

    // --- For the module's own classes ---
    const RenderTargetLayout& targets() const { return targets_; }
    bool writesDepth() const { return writesDepth_; }
    bool writesStencil() const { return writesStencil_; }
    bool isStrip() const {
        return desc_.primitive.topology == PrimitiveTopology::LineStrip ||
               desc_.primitive.topology == PrimitiveTopology::TriangleStrip;
    }
    IndexFormat stripIndexFormat() const { return desc_.primitive.stripIndexFormat; }
    /// What a draw reads of each vertex buffer slot.
    struct VertexSlot {
        bool used = false;
        uint64_t stride = 0;
        uint64_t lastStride = 0;   // the bytes the last vertex (or instance) reaches
        VertexStepMode stepMode = VertexStepMode::Vertex;
    };
    const std::vector<VertexSlot>& vertexSlots() const { return slots_; }

private:
    std::string validate(const RenderPipelineDescriptor& descriptor);
    std::string validateVertex();
    std::string validateDepthStencil();
    std::string validateTargets();
    std::string validateInterStage() const;

    RenderPipelineDescriptor desc_;
    PipelineStage vertex_, fragment_;
    RenderTargetLayout targets_;
    std::vector<VertexSlot> slots_;
    VkFormat vkDepthFormat_ = VK_FORMAT_UNDEFINED;
    bool writesDepth_ = false, writesStencil_ = false;
};

/// Compiles pipelines on a few threads of its own, for create*PipelineAsync.
class PipelineWorker {
public:
    PipelineWorker() = default;
    ~PipelineWorker();   // cancel(), its callbacks not called
    PipelineWorker(const PipelineWorker&) = delete;
    PipelineWorker& operator=(const PipelineWorker&) = delete;

    /// `done` is called by collect(), on the thread that calls it.
    void compile(std::shared_ptr<PipelineBase> pipeline, std::function<void(VkResult)> done);
    void collect();
    /// Whether something is being compiled, or is to be collected.
    bool busy();
    /// Wait for everything given to compile() to be compiled.
    void drain();
    /// Give up what is not begun (VK_ERROR_DEVICE_LOST) and wait for the rest.
    void cancel();

private:
    struct Job {
        std::shared_ptr<PipelineBase> pipeline;
        std::function<void(VkResult)> done;
        VkResult result = VK_SUCCESS;
    };
    void run();

    std::mutex mutex_;
    std::condition_variable work_, idle_;
    std::deque<Job> queued_;
    std::vector<Job> finished_;
    std::vector<std::thread> threads_;
    size_t running_ = 0;
    bool stop_ = false;
};

} // namespace bro::webgpu
