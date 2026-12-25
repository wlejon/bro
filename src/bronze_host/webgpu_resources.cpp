// What a device makes, other than encoders: buffers and their mapped ranges,
// textures, shader modules, pipelines and the objects that are only passed on.

#include "bronze_host/webgpu_internal.h"

#include "embed/embed_typed_array.h"

namespace bro::bronze_host {

// ------------------------------------------------------------------- GPUBuffer

GpuBuffer::~GpuBuffer() { detach(); }

void GpuBuffer::detach() {
    if (ranges.empty()) return;
    for (const ev::Persistent& range : ranges) ev::detachArrayBuffer(range.get());
    ranges.clear();
    gpuNoteMapped(this, false);
}

Value GpuBuffer::mapAsync(double mode, std::optional<double> offset, std::optional<double> size) {
    return gpuPromise([&](const ev::Persistent& promise) {
        const uint32_t how = gpuU32(mode, "mapAsync", "mode");
        const uint64_t from = gpuU64(offset.value_or(0.0), "mapAsync", "offset");
        core->mapAsync(how, from, gpuU64(size, "mapAsync", "size"),
                       [promise, asked = gpuPage()](webgpu::PromiseStatus status, const std::string& message) {
                           if (asked != gpuPage()) return;
                           if (status == webgpu::PromiseStatus::Resolved)
                               return ev::resolvePromise(promise.get(), ev::undefined());
                           const char* name =
                               status == webgpu::PromiseStatus::AbortError ? "AbortError" : "OperationError";
                           ev::rejectPromise(promise.get(), hostMakeDomError(name, message));
                       });
    });
}

Value GpuBuffer::getMappedRange(std::optional<double> offset, std::optional<double> size) {
    const uint64_t from = gpuU64(offset.value_or(0.0), "getMappedRange", "offset");
    const std::optional<uint64_t> bytes = gpuU64(size, "getMappedRange", "size");
    // (An ArrayBuffer is shorter than a buffer may be.)
    if (const uint64_t want = bytes ? *bytes : (from < core->size() ? core->size() - from : 0);
        want > ev::kMaxArrayBufferBytes)
        ev::throwRangeError("getMappedRange: " + std::to_string(want) + " bytes are more than an ArrayBuffer holds");
    std::string thrown;
    const webgpu::GPUBuffer::MappedRange range = core->getMappedRange(from, bytes, &thrown);
    if (!range.data) gpuDomError("OperationError", thrown);
    // An empty range has no memory to share.
    const Value made = range.size == 0
                           ? ev::createArrayBuffer(size_t{0})
                           : ev::createExternalArrayBuffer(static_cast<uint8_t*>(range.data),
                                                           static_cast<uint32_t>(range.size), [](void*, uint8_t*) {},
                                                           nullptr);
    ranges.emplace_back(made);
    gpuNoteMapped(this, true);
    return made;
}

void GpuBuffer::unmap() {
    detach();
    core->unmap();
}

void GpuBuffer::destroy() {
    detach();
    core->destroy();
    memory.set(0);
}

// ------------------------------------------------------------------ GPUTexture

Value GpuTexture::createView(Value descriptor) {
    return gpuWrap<GpuTextureView>(
        core->createView(gpuTextureViewDescriptor(descriptor, {"createView"}, core->device())));
}

void GpuTexture::destroy() {
    core->destroy();
    memory.set(0);
}

// --------------------------------------------------- GPUShaderModule, pipelines

Value GpuShaderModule::getCompilationInfo() {
    return gpuPromise([&](const ev::Persistent& promise) {
        const std::vector<webgpu::CompilationMessage>& messages = core->messages();
        const Value list = hostArrayOf(messages.size(), [&](size_t i) {
            const webgpu::CompilationMessage& m = messages[i];
            ObjectBuilder b;
            b.set("message", ev::fromUtf8(m.message));
            b.set("type", ev::fromUtf8(webgpu::nameOf(m.type)));
            b.set("lineNum", ev::fromDouble(static_cast<double>(m.lineNum)));
            b.set("linePos", ev::fromDouble(static_cast<double>(m.linePos)));
            b.set("offset", ev::fromDouble(static_cast<double>(m.offset)));
            b.set("length", ev::fromDouble(static_cast<double>(m.length)));
            return b.get();
        });
        ev::resolvePromise(promise.get(), gpuCallHook("compilationInfo", std::span<const Value>(&list, 1)));
    });
}

Value GpuComputePipeline::getBindGroupLayout(double index) {
    return gpuWrap<GpuBindGroupLayout>(core->getBindGroupLayout(gpuU32(index, "getBindGroupLayout", "index")));
}
Value GpuRenderPipeline::getBindGroupLayout(double index) {
    return gpuWrap<GpuBindGroupLayout>(core->getBindGroupLayout(gpuU32(index, "getBindGroupLayout", "index")));
}

// --------------------------------------------------------------------- Install

namespace {

/// An interface with nothing but a label.
template <class Cell>
void installPlain() {
    ev::bindClass<Cell>().nonConstructible().template prop<&Cell::label, &Cell::setLabel>("label").install();
}

}  // namespace

void gpuInstallResources() {
    installPlain<GpuTextureView>();
    installPlain<GpuExternalTexture>();
    installPlain<GpuSampler>();
    installPlain<GpuBindGroupLayout>();
    installPlain<GpuPipelineLayout>();
    installPlain<GpuBindGroup>();
    installPlain<GpuCommandBuffer>();
    installPlain<GpuRenderBundle>();
    ev::bindClass<GpuBuffer>()
        .nonConstructible()
        .prop<&GpuBuffer::label, &GpuBuffer::setLabel>("label")
        .prop<&GpuBuffer::size>("size")
        .prop<&GpuBuffer::usage>("usage")
        .prop<&GpuBuffer::mapState>("mapState")
        .method<&GpuBuffer::mapAsync>("mapAsync")
        .method<&GpuBuffer::getMappedRange>("getMappedRange")
        .method<&GpuBuffer::unmap>("unmap")
        .method<&GpuBuffer::destroy>("destroy")
        .install();
    ev::bindClass<GpuTexture>()
        .nonConstructible()
        .prop<&GpuTexture::label, &GpuTexture::setLabel>("label")
        .prop<&GpuTexture::width>("width")
        .prop<&GpuTexture::height>("height")
        .prop<&GpuTexture::depthOrArrayLayers>("depthOrArrayLayers")
        .prop<&GpuTexture::mipLevelCount>("mipLevelCount")
        .prop<&GpuTexture::sampleCount>("sampleCount")
        .prop<&GpuTexture::dimension>("dimension")
        .prop<&GpuTexture::format>("format")
        .prop<&GpuTexture::usage>("usage")
        .method<&GpuTexture::createView>("createView", 0)
        .method<&GpuTexture::destroy>("destroy")
        .install();
    ev::bindClass<GpuShaderModule>()
        .nonConstructible()
        .prop<&GpuShaderModule::label, &GpuShaderModule::setLabel>("label")
        .method<&GpuShaderModule::getCompilationInfo>("getCompilationInfo")
        .install();
    ev::bindClass<GpuComputePipeline>()
        .nonConstructible()
        .prop<&GpuComputePipeline::label, &GpuComputePipeline::setLabel>("label")
        .method<&GpuComputePipeline::getBindGroupLayout>("getBindGroupLayout")
        .install();
    ev::bindClass<GpuRenderPipeline>()
        .nonConstructible()
        .prop<&GpuRenderPipeline::label, &GpuRenderPipeline::setLabel>("label")
        .method<&GpuRenderPipeline::getBindGroupLayout>("getBindGroupLayout")
        .install();
    ev::bindClass<GpuQuerySet>()
        .nonConstructible()
        .prop<&GpuQuerySet::label, &GpuQuerySet::setLabel>("label")
        .prop<&GpuQuerySet::type>("type")
        .prop<&GpuQuerySet::count>("count")
        .method<&GpuQuerySet::destroy>("destroy")
        .install();
}

}  // namespace bro::bronze_host
