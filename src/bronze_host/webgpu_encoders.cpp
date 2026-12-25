// GPUCommandEncoder, the pass encoders and GPURenderBundleEncoder. The calls a
// frame makes thousands of read numbers and unwrap objects, and nothing else;
// they are in webgpu_internal.h where the two render encoders share them.

#include "bronze_host/webgpu_internal.h"

#include "embed/embed_typed_array.h"

namespace bro::bronze_host {

void gpuSetBindGroup(webgpu::BindingCommands& commands, double index, Value group, Value offsets, Value start,
                     Value length) {
    static const std::shared_ptr<webgpu::GPUBindGroup> kNone;
    const GpuBindGroup* cell = gpuCell<GpuBindGroup>(group);
    if (!cell && !ev::isNull(group) && !ev::isUndefined(group))
        ev::throwTypeError("setBindGroup: bindGroup is not a GPUBindGroup");
    const uint32_t at = gpuU32(index, "setBindGroup", "index");
    const std::shared_ptr<webgpu::GPUBindGroup>& core = cell ? cell->core : kNone;
    if (ev::isUndefined(offsets)) return commands.setBindGroup(at, core);

    if (!ev::isUndefined(start)) {
        // (index, bindGroup, Uint32Array, start, length)
        const GpuPath call{"setBindGroup"};
        const uint64_t from = static_cast<uint64_t>(
            gpuInteger(start, {"dynamicOffsetsDataStart", &call}, 0, 9007199254740991.0));
        const uint64_t count =
            static_cast<uint64_t>(gpuInteger(length, {"dynamicOffsetsDataLength", &call}, 0, 4294967295.0));
        const ev::TypedArrayInfo info = ev::typedArrayInfo(offsets);
        if (!ev::isTypedArray(offsets) || (info && info.elementKind != ev::elements::Uint32))
            ev::throwTypeError("setBindGroup: dynamicOffsetsData is not a Uint32Array");
        if (from > info.elementCount || count > info.elementCount - from)
            ev::throwRangeError("setBindGroup: " + std::to_string(count) + " offsets from " + std::to_string(from) +
                                " are not within dynamicOffsetsData, which has " + std::to_string(info.elementCount));
        return commands.setBindGroup(
            at, core, {reinterpret_cast<const uint32_t*>(info.data) + from, static_cast<size_t>(count)});
    }
    const GpuPath call{"setBindGroup"};
    const GpuPath path{"dynamicOffsets", &call};
    const GpuList list(offsets, path);
    SmallBuffer<uint32_t, 16> storage;
    uint32_t* const out = storage.resize(list.size());
    for (uint32_t i = 0; i < list.size(); ++i)
        out[i] = static_cast<uint32_t>(gpuInteger(list[i], list.path(i), 0, 4294967295.0));
    commands.setBindGroup(at, core, {out, list.size()});
}

// -------------------------------------------------------- GPURenderPassEncoder

void GpuRenderPassEncoder::setViewport(double x, double y, double width, double height, double minDepth,
                                       double maxDepth) {
    core->setViewport(gpuF32(x, "setViewport", "x"), gpuF32(y, "setViewport", "y"),
                      gpuF32(width, "setViewport", "width"), gpuF32(height, "setViewport", "height"),
                      gpuF32(minDepth, "setViewport", "minDepth"), gpuF32(maxDepth, "setViewport", "maxDepth"));
}

void GpuRenderPassEncoder::setScissorRect(double x, double y, double width, double height) {
    core->setScissorRect(gpuU32(x, "setScissorRect", "x"), gpuU32(y, "setScissorRect", "y"),
                         gpuU32(width, "setScissorRect", "width"), gpuU32(height, "setScissorRect", "height"));
}

void GpuRenderPassEncoder::setBlendConstant(Value color) {
    const GpuPath call{"setBlendConstant"};
    core->setBlendConstant(gpuColor(color, {"color", &call}));
}

void GpuRenderPassEncoder::setStencilReference(double reference) {
    core->setStencilReference(gpuU32(reference, "setStencilReference", "reference"));
}

void GpuRenderPassEncoder::beginOcclusionQuery(double queryIndex) {
    core->beginOcclusionQuery(gpuU32(queryIndex, "beginOcclusionQuery", "queryIndex"));
}

void GpuRenderPassEncoder::executeBundles(Value bundles) {
    const GpuPath call{"executeBundles"};
    const GpuPath path{"bundles", &call};
    const GpuList list(bundles, path);
    std::vector<std::shared_ptr<webgpu::GPURenderBundle>> all;
    all.reserve(list.size());
    for (uint32_t i = 0; i < list.size(); ++i) all.push_back(gpuNeed<GpuRenderBundle>(list[i], list.path(i)));
    core->executeBundles(all);
}

Value GpuRenderBundleEncoder::finish(Value descriptor) {
    const GpuPath call{"finish"};
    return gpuWrap<GpuRenderBundle>(core->finish(GpuDict(descriptor, call).label()));
}

// ------------------------------------------------------- GPUComputePassEncoder

void GpuComputePassEncoder::dispatchWorkgroups(double x, std::optional<double> y, std::optional<double> z) {
    core->dispatchWorkgroups(gpuU32(x, "dispatchWorkgroups", "workgroupCountX"),
                             gpuU32(y.value_or(1.0), "dispatchWorkgroups", "workgroupCountY"),
                             gpuU32(z.value_or(1.0), "dispatchWorkgroups", "workgroupCountZ"));
}

void GpuComputePassEncoder::dispatchWorkgroupsIndirect(GpuBuffer* buffer, double offset) {
    core->dispatchWorkgroupsIndirect(buffer->core, gpuU64(offset, "dispatchWorkgroupsIndirect", "indirectOffset"));
}

// ----------------------------------------------------------- GPUCommandEncoder

Value GpuCommandEncoder::beginRenderPass(Value descriptor) {
    return gpuWrap<GpuRenderPassEncoder>(core->beginRenderPass(gpuRenderPassDescriptor(descriptor, {"beginRenderPass"})));
}

Value GpuCommandEncoder::beginComputePass(Value descriptor) {
    return gpuWrap<GpuComputePassEncoder>(
        core->beginComputePass(gpuComputePassDescriptor(descriptor, {"beginComputePass"})));
}

void GpuCommandEncoder::copyBufferToBuffer(Value source, Value a, Value b, Value c, Value d) {
    const GpuPath call{"copyBufferToBuffer"};
    const std::shared_ptr<webgpu::GPUBuffer>& from = gpuNeed<GpuBuffer>(source, {"source", &call});
    const auto offset = [&](Value v, const char* name) {
        return static_cast<uint64_t>(gpuInteger(v, {name, &call}, 0, 9007199254740991.0));
    };
    const auto size = [&](Value v) {
        return ev::isUndefined(v) ? std::optional<uint64_t>() : std::optional<uint64_t>(offset(v, "size"));
    };
    // (source, destination, size?), or with an offset after each buffer.
    if (const GpuBuffer* to = gpuCell<GpuBuffer>(a)) return core->copyBufferToBuffer(from, 0, to->core, 0, size(b));
    core->copyBufferToBuffer(from, offset(a, "sourceOffset"), gpuNeed<GpuBuffer>(b, {"destination", &call}),
                             offset(c, "destinationOffset"), size(d));
}

void GpuCommandEncoder::copyBufferToTexture(Value source, Value destination, Value copySize) {
    const GpuPath call{"copyBufferToTexture"};
    core->copyBufferToTexture(gpuTexelCopyBufferInfo(source, {"source", &call}),
                              gpuTexelCopyTextureInfo(destination, {"destination", &call}),
                              gpuExtent(copySize, {"copySize", &call}));
}

void GpuCommandEncoder::copyTextureToBuffer(Value source, Value destination, Value copySize) {
    const GpuPath call{"copyTextureToBuffer"};
    core->copyTextureToBuffer(gpuTexelCopyTextureInfo(source, {"source", &call}),
                              gpuTexelCopyBufferInfo(destination, {"destination", &call}),
                              gpuExtent(copySize, {"copySize", &call}));
}

void GpuCommandEncoder::copyTextureToTexture(Value source, Value destination, Value copySize) {
    const GpuPath call{"copyTextureToTexture"};
    core->copyTextureToTexture(gpuTexelCopyTextureInfo(source, {"source", &call}),
                               gpuTexelCopyTextureInfo(destination, {"destination", &call}),
                               gpuExtent(copySize, {"copySize", &call}));
}

void GpuCommandEncoder::clearBuffer(GpuBuffer* buffer, std::optional<double> offset, std::optional<double> size) {
    core->clearBuffer(buffer->core, gpuU64(offset.value_or(0.0), "clearBuffer", "offset"),
                      gpuU64(size, "clearBuffer", "size"));
}

void GpuCommandEncoder::resolveQuerySet(GpuQuerySet* querySet, double firstQuery, double queryCount,
                                        GpuBuffer* destination, double destinationOffset) {
    core->resolveQuerySet(querySet->core, gpuU32(firstQuery, "resolveQuerySet", "firstQuery"),
                          gpuU32(queryCount, "resolveQuerySet", "queryCount"), destination->core,
                          gpuU64(destinationOffset, "resolveQuerySet", "destinationOffset"));
}

Value GpuCommandEncoder::finish(Value descriptor) {
    const GpuPath call{"finish"};
    return gpuWrap<GpuCommandBuffer>(core->finish(GpuDict(descriptor, call).label()));
}

// --------------------------------------------------------------------- Install

namespace {

template <class Cell>
auto bindDebugCommands() {
    auto b = ev::bindClass<Cell>();
    b.nonConstructible();
    b.template prop<&Cell::label, &Cell::setLabel>("label");
    b.template method<&Cell::pushDebugGroup>("pushDebugGroup");
    b.template method<&Cell::popDebugGroup>("popDebugGroup");
    b.template method<&Cell::insertDebugMarker>("insertDebugMarker");
    return b;
}

template <class Cell>
auto bindRenderCommands() {
    auto b = bindDebugCommands<Cell>();
    b.template method<&Cell::setBindGroup>("setBindGroup", 2);
    b.template method<&Cell::setPipeline>("setPipeline");
    b.template method<&Cell::setIndexBuffer>("setIndexBuffer");
    b.template method<&Cell::setVertexBuffer>("setVertexBuffer");
    b.template method<&Cell::draw>("draw");
    b.template method<&Cell::drawIndexed>("drawIndexed");
    b.template method<&Cell::drawIndirect>("drawIndirect");
    b.template method<&Cell::drawIndexedIndirect>("drawIndexedIndirect");
    return b;
}

}  // namespace

void gpuInstallEncoders() {
    bindRenderCommands<GpuRenderPassEncoder>()
        .method<&GpuRenderPassEncoder::setViewport>("setViewport")
        .method<&GpuRenderPassEncoder::setScissorRect>("setScissorRect")
        .method<&GpuRenderPassEncoder::setBlendConstant>("setBlendConstant")
        .method<&GpuRenderPassEncoder::setStencilReference>("setStencilReference")
        .method<&GpuRenderPassEncoder::beginOcclusionQuery>("beginOcclusionQuery")
        .method<&GpuRenderPassEncoder::endOcclusionQuery>("endOcclusionQuery")
        .method<&GpuRenderPassEncoder::executeBundles>("executeBundles")
        .method<&GpuRenderPassEncoder::end>("end")
        .install();
    bindRenderCommands<GpuRenderBundleEncoder>()
        .method<&GpuRenderBundleEncoder::finish>("finish", 0)
        .install();
    bindDebugCommands<GpuComputePassEncoder>()
        .method<&GpuComputePassEncoder::setBindGroup>("setBindGroup", 2)
        .method<&GpuComputePassEncoder::setPipeline>("setPipeline")
        .method<&GpuComputePassEncoder::dispatchWorkgroups>("dispatchWorkgroups")
        .method<&GpuComputePassEncoder::dispatchWorkgroupsIndirect>("dispatchWorkgroupsIndirect")
        .method<&GpuComputePassEncoder::end>("end")
        .install();
    bindDebugCommands<GpuCommandEncoder>()
        .method<&GpuCommandEncoder::beginRenderPass>("beginRenderPass")
        .method<&GpuCommandEncoder::beginComputePass>("beginComputePass", 0)
        .method<&GpuCommandEncoder::copyBufferToBuffer>("copyBufferToBuffer", 2)
        .method<&GpuCommandEncoder::copyBufferToTexture>("copyBufferToTexture")
        .method<&GpuCommandEncoder::copyTextureToBuffer>("copyTextureToBuffer")
        .method<&GpuCommandEncoder::copyTextureToTexture>("copyTextureToTexture")
        .method<&GpuCommandEncoder::clearBuffer>("clearBuffer")
        .method<&GpuCommandEncoder::resolveQuerySet>("resolveQuerySet")
        .method<&GpuCommandEncoder::finish>("finish", 0)
        .install();
}

}  // namespace bro::bronze_host
