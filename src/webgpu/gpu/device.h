#pragma once

// GPUAdapter, GPUDevice and GPUQueue.
//
// How a binding wraps this module:
//   - Every GPU* class here is one JS interface. A wrapper holds the
//     std::shared_ptr; an object lives as long as something (a wrapper, a
//     bind group, a recorded command) still names it, and its Vulkan handles
//     until the GPU is done with it too. A create* call always answers an
//     object: a bad descriptor makes an invalid one and an error in the
//     innermost error scope, as in the standard, and using an invalid object
//     makes another. Only what the standard throws at the call is reported to
//     the caller (a null result, or a `thrown` string).
//   - Everything runs on the thread that runs the engine's frames
//     (render::VulkanFrames), destructors included. There is no device
//     timeline apart from it: when a call returns, its errors are reported.
//   - Promises are callbacks. Those that wait for the GPU, or for a pipeline
//     being compiled, are called from GPUDevice::tick(), which the event loop
//     calls every turn; the rest are called before the call returns.
//   - Work is recorded into the current frame's command buffer and submitted
//     by queue.submit(), by anything that waits, and at the latest when the
//     frame ends.
//   - The VulkanContext outlives every use of a device. Before it goes,
//     destroy() each device: every object it made then holds no Vulkan handle
//     and may be let go of at any time after.

#include "webgpu/gpu/capabilities.h"
#include "webgpu/gpu/descriptors.h"

#include <vulkan/vulkan.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_set>
#include <vector>

namespace bro::render { class VulkanContext; }

namespace bro::webgpu {

class GPUAdapter;
class GPUBindGroup;
class GPUCommandBuffer;
class GPUCommandEncoder;
class GPUComputePipeline;
class GPUDevice;
class GPUExternalTexture;
class GPUQueue;
class GPURenderBundleEncoder;
class GPURenderPipeline;
class IndirectKernel;
class PipelineWorker;
class TimestampKernel;

/// GPUValidationError, GPUOutOfMemoryError or GPUInternalError, by `type`.
struct GPUError {
    ErrorFilter type = ErrorFilter::Validation;
    std::string message;
};

struct DeviceLostInfo {
    DeviceLostReason reason = DeviceLostReason::Unknown;
    std::string message;
};

/// How a promise ends: resolved, or rejected with a DOMException of that name.
enum class PromiseStatus : uint8_t { Resolved, OperationError, AbortError };

/// What every object a device makes has: GPUObjectBase, and whether it is valid.
class GPUObject : public std::enable_shared_from_this<GPUObject> {
public:
    virtual ~GPUObject();
    GPUObject(const GPUObject&) = delete;
    GPUObject& operator=(const GPUObject&) = delete;

    const std::string& label() const { return label_; }
    void setLabel(std::string label) { label_ = std::move(label); }

    bool valid() const { return valid_; }
    GPUDevice& device() const { return *device_; }
    /// `Buffer "vertices"`: how messages name it.
    std::string describe() const;

    /// Let go of the Vulkan handles, once the GPU is done with them. Called
    /// when the object or its device goes; may be called twice.
    virtual void releaseNative() {}

protected:
    GPUObject(std::shared_ptr<GPUDevice> device, const char* kind, std::string label);
    void setValid(bool valid) { valid_ = valid; }

private:
    friend class DebugCommands;
    uint64_t takenBy_ = 0;   // the last Encoding that kept it: kept once, however often it is set
    std::shared_ptr<GPUDevice> device_;
    const char* kind_;
    std::string label_;
    bool valid_ = false;
};

struct AdapterInfo {
    std::string vendor, architecture, device, description;
    uint32_t subgroupMinSize = 4, subgroupMaxSize = 128;
    bool isFallbackAdapter = false;
};

/// What requestDevice answers: a device, or why its promise is rejected.
struct DeviceRequest {
    enum class Failure : uint8_t { NoFailure, TypeError, OperationError };
    std::shared_ptr<GPUDevice> device;
    Failure failure = Failure::NoFailure;
    std::string message;
};

class GPUAdapter {
public:
    /// navigator.gpu.requestAdapter(): bro's one Vulkan device, or null when
    /// it is lost or has no synchronization2. `shaderFeatures`: the features
    /// of WGSL itself (shader-f16, clip-distances, dual-source-blending,
    /// subgroups) that the shader compiler has.
    static std::shared_ptr<GPUAdapter> request(render::VulkanContext& context, const FeatureSet& shaderFeatures = {});

    const FeatureSet& features() const { return features_; }
    const Limits& limits() const { return limits_; }
    const AdapterInfo& info() const { return info_; }
    render::VulkanContext& context() const { return context_; }

    /// An adapter gives one device.
    DeviceRequest requestDevice(const DeviceDescriptor& descriptor = {});

    explicit GPUAdapter(render::VulkanContext& context, const FeatureSet& shaderFeatures);

private:
    render::VulkanContext& context_;
    FeatureSet features_;
    Limits limits_;
    AdapterInfo info_;
    bool consumed_ = false;
};

/// The device's queue (its wrapper holds GPUDevice::queue()'s pointer, which
/// keeps the device).
class GPUQueue {
public:
    explicit GPUQueue(GPUDevice& device);
    ~GPUQueue();
    GPUQueue(const GPUQueue&) = delete;
    GPUQueue& operator=(const GPUQueue&) = delete;

    const std::string& label() const { return label_; }
    void setLabel(std::string label) { label_ = std::move(label); }

    void submit(const std::vector<std::shared_ptr<GPUCommandBuffer>>& commandBuffers);
    void onSubmittedWorkDone(std::function<void(PromiseStatus)> done);
    /// `size` bytes at `data`, copied before this returns. False when the call
    /// throws an OperationError, its message in `thrown`.
    bool writeBuffer(const std::shared_ptr<GPUBuffer>& buffer, uint64_t bufferOffset, const void* data, size_t size,
                     std::string* thrown = nullptr);
    void writeTexture(const TexelCopyTextureInfo& destination, const void* data, size_t dataSize,
                      const TexelCopyBufferLayout& layout, const Extent3D& size);
    /// False when the call throws an OperationError (the box is not in the source).
    bool copyExternalImageToTexture(const ExternalImageSource& source, const ExternalImageDestination& destination,
                                    const Extent3D& copySize, std::string* thrown = nullptr);

    // --- For the module's own classes ---
    /// The open command buffer, begun if there is none; null once lost.
    VkCommandBuffer commands();
    /// Submit what is recorded. The ticket (VulkanQueue) of the last WebGPU submission.
    uint64_t flush();
    uint64_t lastTicket() const { return lastTicket_; }

private:
    bool checkSubmit(const std::vector<std::shared_ptr<GPUCommandBuffer>>& commandBuffers);

    GPUDevice& device_;
    std::string label_;
    VkCommandBuffer open_ = VK_NULL_HANDLE;
    uint64_t lastTicket_ = 0;
};

class GPUDevice : public std::enable_shared_from_this<GPUDevice> {
public:
    GPUDevice(render::VulkanContext& context, const DeviceDescriptor& descriptor, const FeatureSet& features,
              const Limits& limits, const AdapterInfo& info);
    ~GPUDevice();
    GPUDevice(const GPUDevice&) = delete;
    GPUDevice& operator=(const GPUDevice&) = delete;

    const std::string& label() const { return label_; }
    void setLabel(std::string label) { label_ = std::move(label); }
    const FeatureSet& features() const { return features_; }
    bool has(FeatureName feature) const { return features_.has(feature); }
    const Limits& limits() const { return limits_; }
    const AdapterInfo& adapterInfo() const { return info_; }
    std::shared_ptr<GPUQueue> queue();

    /// Lose the device on purpose, and release everything it made. Its mapped
    /// buffers are unmapped, so a binding detaches their ArrayBuffers first.
    void destroy();
    /// A format of a feature the device was not given: a call naming it
    /// throws a TypeError.
    bool allows(TextureFormat format) const;

    /// Null (the call throws a RangeError) when mappedAtCreation is asked of
    /// a size not a multiple of 4 or no memory can be mapped.
    std::shared_ptr<GPUBuffer> createBuffer(const BufferDescriptor& descriptor);
    std::shared_ptr<GPUTexture> createTexture(const TextureDescriptor& descriptor);
    std::shared_ptr<GPUSampler> createSampler(const SamplerDescriptor& descriptor = {});
    std::shared_ptr<GPUBindGroupLayout> createBindGroupLayout(const BindGroupLayoutDescriptor& descriptor);
    std::shared_ptr<GPUPipelineLayout> createPipelineLayout(const PipelineLayoutDescriptor& descriptor);
    std::shared_ptr<GPUBindGroup> createBindGroup(const BindGroupDescriptor& descriptor);
    std::shared_ptr<GPUShaderModule> createShaderModule(ShaderModuleDescriptor descriptor);
    std::shared_ptr<GPUComputePipeline> createComputePipeline(const ComputePipelineDescriptor& descriptor);
    std::shared_ptr<GPURenderPipeline> createRenderPipeline(const RenderPipelineDescriptor& descriptor);
    /// The pipeline once compiled (on another thread; from tick()), or null
    /// and the GPUPipelineError's reason (Validation or Internal) and message.
    void createComputePipelineAsync(const ComputePipelineDescriptor& descriptor,
                                    std::function<void(std::shared_ptr<GPUComputePipeline>, GPUError)> done);
    void createRenderPipelineAsync(const RenderPipelineDescriptor& descriptor,
                                   std::function<void(std::shared_ptr<GPURenderPipeline>, GPUError)> done);
    std::shared_ptr<GPUCommandEncoder> createCommandEncoder(const std::string& label = {});
    std::shared_ptr<GPURenderBundleEncoder> createRenderBundleEncoder(const RenderBundleEncoderDescriptor& descriptor);
    std::shared_ptr<GPUQuerySet> createQuerySet(const QuerySetDescriptor& descriptor);
    /// The picture is copied before this returns. When it expires is the
    /// binding's to say (GPUExternalTexture::expire).
    std::shared_ptr<GPUExternalTexture> importExternalTexture(const ExternalTextureDescriptor& descriptor);

    void pushErrorScope(ErrorFilter filter);
    /// The innermost scope's first error (nullopt: none; the promise resolves
    /// to null). `empty` is set when there is no scope: an OperationError.
    std::optional<GPUError> popErrorScope(bool* empty = nullptr);
    /// Errors no scope caught ("uncapturederror"). Without a handler they are logged.
    void setUncapturedErrorHandler(std::function<void(const GPUError&)> handler) { onUncaptured_ = std::move(handler); }

    /// Set once the device is lost.
    const std::optional<DeviceLostInfo>& lost() const { return lost_; }
    /// The `lost` promise: called once, at once if it is lost already.
    void whenLost(std::function<void(const DeviceLostInfo&)> handler);

    /// Call back whatever the GPU has finished. Waits for nothing.
    void tick();
    /// Whether a later tick() has something to call back.
    bool waiting() const;
    /// Submit, wait for everything submitted here, and tick.
    void finish();

    // --- For the module's own classes ---
    render::VulkanContext& context() const { return context_; }
    VkDevice vk() const;
    void error(ErrorFilter type, std::string message);
    void validationError(std::string message) { error(ErrorFilter::Validation, std::move(message)); }
    void lose(DeviceLostReason reason, std::string message);
    /// Run `destroy` once the GPU is done with everything recorded so far.
    void defer(std::function<void()> destroy);
    /// Call `done` from tick() once `ticket` has completed (true), or when the device is lost (false).
    void whenComplete(uint64_t ticket, std::function<void(bool)> done);
    /// `object` was made by this device and is valid; else false, and the error's text in `why`.
    bool usable(const GPUObject* object, const char* what, std::string& why) const;
    /// The descriptor set layout of a group with nothing in it.
    VkDescriptorSetLayout emptySetLayout();
    TimestampKernel& timestampKernel();
    IndirectKernel& indirectKernel();
    /// The errors reported while `fn` runs go into its result, not to the scopes.
    std::optional<GPUError> capture(const std::function<void()>& fn);

private:
    friend class GPUObject;
    struct Scope {
        ErrorFilter filter;
        std::optional<GPUError> error;
    };
    struct Waiting {
        uint64_t ticket = 0;
        std::function<void(bool)> done;
    };
    void release();   // every Vulkan handle, of the objects and its own

    render::VulkanContext& context_;
    std::string label_;
    FeatureSet features_;
    Limits limits_;
    AdapterInfo info_;
    std::unique_ptr<GPUQueue> queue_;
    std::unique_ptr<PipelineWorker> worker_;
    std::unique_ptr<TimestampKernel> timestampKernel_;
    std::unique_ptr<IndirectKernel> indirectKernel_;
    VkDescriptorSetLayout emptySetLayout_ = VK_NULL_HANDLE;

    std::unordered_set<GPUObject*> objects_;   // alive, each with Vulkan handles to release
    std::vector<Scope> scopes_;
    std::vector<GPUError>* captured_ = nullptr;
    std::function<void(const GPUError&)> onUncaptured_;
    std::optional<DeviceLostInfo> lost_;
    std::vector<std::function<void(const DeviceLostInfo&)>> onLost_;
    std::vector<Waiting> waiting_;
    uint64_t frameEndHook_ = 0;
    bool released_ = false;
};

} // namespace bro::webgpu
