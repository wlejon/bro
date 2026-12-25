#pragma once

// The WebGPU binding's own types. A JS object is a cell with the core's
// shared_ptr in it (src/webgpu/gpu/device.h); GPU, GPUAdapter, GPUDevice, the
// errors and the other cold classes are js/webgpu.js, over the hook object
// installWebGPUGlobals makes. Everything is on the engine's frame thread. Each
// page of the app (its own, a frame's, a window's) has its devices to itself
// (webgpu_device.cpp), which go with it.

#include "bronze_host/webgpu_convert.h"

#include "bronze_host/host_runtime.h"
#include "bronze_host/host_values.h"

#include "embed/embed_bind.h"
#include "webgpu/gpu/webgpu.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace bro::dom { class Document; }

namespace bro::bronze_host {

/// GPUObjectBase: what every object a device makes has.
template <class T>
struct GpuHandle {
    using Core = T;
    std::shared_ptr<T> core;
    std::string label() const { return core->label(); }
    void setLabel(Value v) { core->setLabel(hostDomString(v)); }
};

/// Bytes counted toward a garbage collection while a wrapper alone may hold them.
class GpuMemory {
public:
    GpuMemory() = default;
    GpuMemory(const GpuMemory&) = delete;
    GpuMemory& operator=(const GpuMemory&) = delete;
    ~GpuMemory() { set(0); }
    void set(uint64_t bytes);

private:
    int64_t bytes_ = 0;
};

struct GpuAdapter {
    std::shared_ptr<webgpu::GPUAdapter> core;
};

struct GpuDevice : GpuHandle<webgpu::GPUDevice> {
    void destroy();
    Value createBuffer(Value descriptor);
    Value createTexture(Value descriptor);
    Value createSampler(Value descriptor);
    Value createBindGroupLayout(Value descriptor);
    Value createPipelineLayout(Value descriptor);
    Value createBindGroup(Value descriptor);
    Value createShaderModule(Value descriptor);
    Value createComputePipeline(Value descriptor);
    Value createRenderPipeline(Value descriptor);
    Value createComputePipelineAsync(Value descriptor);
    Value createRenderPipelineAsync(Value descriptor);
    Value createCommandEncoder(Value descriptor);
    Value createRenderBundleEncoder(Value descriptor);
    Value createQuerySet(Value descriptor);
    Value importExternalTexture(Value descriptor);
    void pushErrorScope(Value filter);
    /// [filter, message], or null for no error.
    Value popErrorScope();
};

struct GpuQueue : GpuHandle<webgpu::GPUQueue> {
    void submit(Value commandBuffers);
    Value onSubmittedWorkDone();
    void writeBuffer(Value buffer, double bufferOffset, Value data, std::optional<double> dataOffset,
                     std::optional<double> size);
    void writeTexture(Value destination, Value data, Value dataLayout, Value size);
    void copyExternalImageToTexture(Value source, Value destination, Value copySize);
};

struct GpuBuffer : GpuHandle<webgpu::GPUBuffer> {
    ~GpuBuffer();
    double size() const { return static_cast<double>(core->size()); }
    double usage() const { return core->usage(); }
    std::string mapState() const { return std::string(webgpu::nameOf(core->mapState())); }
    Value mapAsync(double mode, std::optional<double> offset, std::optional<double> size);
    Value getMappedRange(std::optional<double> offset, std::optional<double> size);
    void unmap();
    void destroy();
    /// Close the ArrayBuffers over its memory, which is about to be the GPU's.
    void detach();

    std::vector<ev::Persistent> ranges;
    GpuMemory memory;
};

struct GpuTexture : GpuHandle<webgpu::GPUTexture> {
    double width() const { return core->width(); }
    double height() const { return core->height(); }
    double depthOrArrayLayers() const { return core->depthOrArrayLayers(); }
    double mipLevelCount() const { return core->mipLevelCount(); }
    double sampleCount() const { return core->sampleCount(); }
    std::string dimension() const { return std::string(webgpu::nameOf(core->dimension())); }
    std::string format() const { return std::string(webgpu::nameOf(core->format())); }
    double usage() const { return core->usage(); }
    Value createView(Value descriptor);
    void destroy();

    GpuMemory memory;
};

struct GpuTextureView : GpuHandle<webgpu::GPUTextureView> {};
struct GpuExternalTexture : GpuHandle<webgpu::GPUExternalTexture> {};
struct GpuSampler : GpuHandle<webgpu::GPUSampler> {};
struct GpuBindGroupLayout : GpuHandle<webgpu::GPUBindGroupLayout> {};
struct GpuPipelineLayout : GpuHandle<webgpu::GPUPipelineLayout> {};
struct GpuBindGroup : GpuHandle<webgpu::GPUBindGroup> {};
struct GpuShaderModule : GpuHandle<webgpu::GPUShaderModule> {
    Value getCompilationInfo();
};
struct GpuComputePipeline : GpuHandle<webgpu::GPUComputePipeline> {
    Value getBindGroupLayout(double index);
};
struct GpuRenderPipeline : GpuHandle<webgpu::GPURenderPipeline> {
    Value getBindGroupLayout(double index);
};
struct GpuCommandBuffer : GpuHandle<webgpu::GPUCommandBuffer> {};
struct GpuRenderBundle : GpuHandle<webgpu::GPURenderBundle> {};
struct GpuQuerySet : GpuHandle<webgpu::GPUQuerySet> {
    std::string type() const { return std::string(webgpu::nameOf(core->type())); }
    double count() const { return core->count(); }
    void destroy() { core->destroy(); }
};

/// GPUDebugCommandsMixin.
template <class T>
struct GpuDebugCommands : GpuHandle<T> {
    void pushDebugGroup(Value label) { this->core->pushDebugGroup(hostDomString(label)); }
    void popDebugGroup() { this->core->popDebugGroup(); }
    void insertDebugMarker(Value label) { this->core->insertDebugMarker(hostDomString(label)); }
};

void gpuSetBindGroup(webgpu::BindingCommands& commands, double index, Value group, Value offsets, Value start,
                     Value length);

/// GPUBindingCommandsMixin.
template <class T>
struct GpuBindingCommands : GpuDebugCommands<T> {
    void setBindGroup(double index, Value group, Value offsets, Value start, Value length) {
        gpuSetBindGroup(*this->core, index, group, offsets, start, length);
    }
};

/// GPURenderCommandsMixin.
template <class T>
struct GpuRenderCommands : GpuBindingCommands<T> {
    void setPipeline(GpuRenderPipeline* pipeline) { this->core->setPipeline(pipeline->core); }
    void setIndexBuffer(GpuBuffer* buffer, Value format, std::optional<double> offset, std::optional<double> size) {
        this->core->setIndexBuffer(buffer->core, gpuEnum<webgpu::IndexFormat>(format, kIndexFormat),
                                   gpuU64(offset.value_or(0.0), "setIndexBuffer", "offset"),
                                   gpuU64(size, "setIndexBuffer", "size"));
    }
    void setVertexBuffer(double slot, Value buffer, std::optional<double> offset, std::optional<double> size);
    void draw(double vertexCount, std::optional<double> instanceCount, std::optional<double> firstVertex,
              std::optional<double> firstInstance) {
        this->core->draw(gpuU32(vertexCount, "draw", "vertexCount"),
                         gpuU32(instanceCount.value_or(1.0), "draw", "instanceCount"),
                         gpuU32(firstVertex.value_or(0.0), "draw", "firstVertex"),
                         gpuU32(firstInstance.value_or(0.0), "draw", "firstInstance"));
    }
    void drawIndexed(double indexCount, std::optional<double> instanceCount, std::optional<double> firstIndex,
                     std::optional<double> baseVertex, std::optional<double> firstInstance) {
        this->core->drawIndexed(gpuU32(indexCount, "drawIndexed", "indexCount"),
                                gpuU32(instanceCount.value_or(1.0), "drawIndexed", "instanceCount"),
                                gpuU32(firstIndex.value_or(0.0), "drawIndexed", "firstIndex"),
                                gpuI32(baseVertex.value_or(0.0), "drawIndexed", "baseVertex"),
                                gpuU32(firstInstance.value_or(0.0), "drawIndexed", "firstInstance"));
    }
    void drawIndirect(GpuBuffer* buffer, double offset) {
        this->core->drawIndirect(buffer->core, gpuU64(offset, "drawIndirect", "indirectOffset"));
    }
    void drawIndexedIndirect(GpuBuffer* buffer, double offset) {
        this->core->drawIndexedIndirect(buffer->core, gpuU64(offset, "drawIndexedIndirect", "indirectOffset"));
    }

private:
    static constexpr GpuPath kIndexCall{"setIndexBuffer", nullptr, 0};
    static constexpr GpuPath kIndexFormat{"indexFormat", &kIndexCall, 0};
};

struct GpuRenderPassEncoder : GpuRenderCommands<webgpu::GPURenderPassEncoder> {
    void setViewport(double x, double y, double width, double height, double minDepth, double maxDepth);
    void setScissorRect(double x, double y, double width, double height);
    void setBlendConstant(Value color);
    void setStencilReference(double reference);
    void beginOcclusionQuery(double queryIndex);
    void endOcclusionQuery() { core->endOcclusionQuery(); }
    void executeBundles(Value bundles);
    void end() { core->end(); }
};

struct GpuRenderBundleEncoder : GpuRenderCommands<webgpu::GPURenderBundleEncoder> {
    Value finish(Value descriptor);
};

struct GpuComputePassEncoder : GpuBindingCommands<webgpu::GPUComputePassEncoder> {
    void setPipeline(GpuComputePipeline* pipeline) { core->setPipeline(pipeline->core); }
    void dispatchWorkgroups(double x, std::optional<double> y, std::optional<double> z);
    void dispatchWorkgroupsIndirect(GpuBuffer* buffer, double offset);
    void end() { core->end(); }
};

struct GpuCommandEncoder : GpuDebugCommands<webgpu::GPUCommandEncoder> {
    Value beginRenderPass(Value descriptor);
    Value beginComputePass(Value descriptor);
    void copyBufferToBuffer(Value source, Value sourceOffset, Value destination, Value destinationOffset, Value size);
    void copyBufferToTexture(Value source, Value destination, Value copySize);
    void copyTextureToBuffer(Value source, Value destination, Value copySize);
    void copyTextureToTexture(Value source, Value destination, Value copySize);
    void clearBuffer(GpuBuffer* buffer, std::optional<double> offset, std::optional<double> size);
    void resolveQuerySet(GpuQuerySet* querySet, double firstQuery, double queryCount, GpuBuffer* destination,
                         double destinationOffset);
    Value finish(Value descriptor);
};

/// The engine owns the context (engine/gpu_canvases.h), which goes with its canvas.
struct GpuCanvasContext {
    std::weak_ptr<webgpu::GPUCanvasContext> context;
    void configure(Value configuration);
    void unconfigure();
    Value getConfiguration();
    Value getCurrentTexture();

    ev::Persistent configuration;   // what getConfiguration() answers
    ev::Persistent texture;         // the wrapper of `current`
    std::weak_ptr<webgpu::GPUTexture> current;
};

/// The one HostClass of each cell type.
template <class Cell>
ev::HostClass& gpuClass() {
    static ev::HostClass cls;
    return cls;
}

}  // namespace bro::bronze_host

#define BRO_GPU_CLASS(Cell, name) \
    BRONZE_DECLARE_CLASS_TRAITS(bro::bronze_host::Cell, bro::bronze_host::gpuClass<bro::bronze_host::Cell>(), name)
BRO_GPU_CLASS(GpuAdapter, "GPUAdapterHandle");
BRO_GPU_CLASS(GpuDevice, "GPUDeviceHandle");
BRO_GPU_CLASS(GpuQueue, "GPUQueue");
BRO_GPU_CLASS(GpuBuffer, "GPUBuffer");
BRO_GPU_CLASS(GpuTexture, "GPUTexture");
BRO_GPU_CLASS(GpuTextureView, "GPUTextureView");
BRO_GPU_CLASS(GpuExternalTexture, "GPUExternalTexture");
BRO_GPU_CLASS(GpuSampler, "GPUSampler");
BRO_GPU_CLASS(GpuBindGroupLayout, "GPUBindGroupLayout");
BRO_GPU_CLASS(GpuPipelineLayout, "GPUPipelineLayout");
BRO_GPU_CLASS(GpuBindGroup, "GPUBindGroup");
BRO_GPU_CLASS(GpuShaderModule, "GPUShaderModule");
BRO_GPU_CLASS(GpuComputePipeline, "GPUComputePipeline");
BRO_GPU_CLASS(GpuRenderPipeline, "GPURenderPipeline");
BRO_GPU_CLASS(GpuCommandBuffer, "GPUCommandBuffer");
BRO_GPU_CLASS(GpuRenderBundle, "GPURenderBundle");
BRO_GPU_CLASS(GpuQuerySet, "GPUQuerySet");
BRO_GPU_CLASS(GpuRenderPassEncoder, "GPURenderPassEncoder");
BRO_GPU_CLASS(GpuRenderBundleEncoder, "GPURenderBundleEncoder");
BRO_GPU_CLASS(GpuComputePassEncoder, "GPUComputePassEncoder");
BRO_GPU_CLASS(GpuCommandEncoder, "GPUCommandEncoder");
BRO_GPU_CLASS(GpuCanvasContext, "GPUCanvasContext");
#undef BRO_GPU_CLASS

namespace bro::bronze_host {

/// The cell of a value; null when it is another thing.
template <class Cell>
Cell* gpuCell(Value v) {
    return static_cast<Cell*>(gpuClass<Cell>().unwrap(v));
}
/// The core object of a member that must be a `Cell`; else a TypeError.
template <class Cell>
const std::shared_ptr<typename Cell::Core>& gpuNeed(Value v, const GpuPath& at) {
    Cell* cell = gpuCell<Cell>(v);
    if (!cell) gpuTypeError(at, std::string("is not a ") + ev::ClassTraits<Cell>::jsName);
    return cell->core;
}

/// (Deferred: a cell's end may take Persistents and other objects with it.)
template <class Cell>
Value gpuWrap(std::shared_ptr<typename Cell::Core> core) {
    auto cell = std::make_unique<Cell>();
    cell->core = std::move(core);
    return gpuClass<Cell>().createInstance(std::move(cell), ev::Finalize::Deferred);
}

template <class T>
void GpuRenderCommands<T>::setVertexBuffer(double slot, Value buffer, std::optional<double> offset,
                                           std::optional<double> size) {
    static const std::shared_ptr<webgpu::GPUBuffer> kNone;
    const GpuBuffer* cell = gpuCell<GpuBuffer>(buffer);
    if (!cell && !ev::isNull(buffer) && !ev::isUndefined(buffer))
        ev::throwTypeError("setVertexBuffer: buffer is not a GPUBuffer");
    this->core->setVertexBuffer(gpuU32(slot, "setVertexBuffer", "slot"), cell ? cell->core : kNone,
                                gpuU64(offset.value_or(0.0), "setVertexBuffer", "offset"),
                                gpuU64(size, "setVertexBuffer", "size"));
}

/// A promise `begin` is given to settle; what it throws rejects it.
Value gpuPromise(const std::function<void(const ev::Persistent&)>& begin);

/// Whether the page that asked is still there (a promise of one gone is let be).
uint64_t gpuPage();
/// The device's mapped buffers are detached, it is destroyed, and its `lost` settles.
void gpuDestroyDevice(const std::shared_ptr<webgpu::GPUDevice>& device);
/// A buffer has (or has no more) ArrayBuffers over its memory.
void gpuNoteMapped(GpuBuffer* buffer, bool mapped);
/// A function js/webgpu.js put on the hook object, called.
Value gpuCallHook(const char* name, std::span<const Value> args);
/// The device of a JS GPUDevice; a TypeError for anything else.
std::shared_ptr<webgpu::GPUDevice> gpuDeviceOf(Value v, const GpuPath& at);

/// WGSL to a module's SPIR-V, its description and its messages (webgpu_compile.cpp).
webgpu::ShaderModuleDescriptor gpuCompileShader(const std::string& code, const webgpu::GPUDevice& device);
/// The WGSL features the compiler has whose use the device must allow.
webgpu::FeatureSet gpuShaderFeatures();
/// navigator.gpu.wgslLanguageFeatures.
std::span<const std::string_view> gpuLanguageFeatures();

/// importExternalTexture (webgpu_external.cpp).
Value gpuImportExternalTexture(const std::shared_ptr<webgpu::GPUDevice>& device, Value descriptor);
/// Expire the running page's external textures whose video or VideoFrame has moved on.
void gpuExpireExternalTextures();
/// Let go of those of the page of a compartment.
void gpuForgetExternalTextures(uint64_t compartment);

void gpuInstallQueue();
void gpuInstallResources();
void gpuInstallEncoders();
void gpuInstallCanvas();

}  // namespace bro::bronze_host
