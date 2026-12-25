// GPUCommandEncoder: copies, and the checks a pass begins with.

#include "webgpu/gpu/copies.h"
#include "webgpu/gpu/encoders.h"

#include "render/vulkan_context.h"

#include <algorithm>

namespace bro::webgpu {

namespace {

constexpr VkPipelineStageFlags2 kDepthStages =
    VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;

// A view a pass can draw to: one level, one layer, every aspect.
std::string checkAttachment(const GPUDevice& device, const GPUTextureView* view, const char* what) {
    std::string why;
    if (!device.usable(view, what, why)) return why;
    const GPUTexture& t = view->texture();
    if (!(view->usage() & TextureUsage::RenderAttachment))
        return std::string(what) + ": " + t.describe() + " is not a RENDER_ATTACHMENT";
    if (view->range().mips != 1 || view->range().layers != 1)
        return std::string(what) + ": the view has more than one mip level or layer";
    if (view->dimension() != TextureViewDimension::D2 && view->dimension() != TextureViewDimension::D2Array &&
        view->dimension() != TextureViewDimension::D3)
        return std::string(what) + ": the view is " + std::string(nameOf(view->dimension()));
    if (selectAspects(t.format(), view->aspect()) != formatInfo(t.format()).aspects)
        return std::string(what) + ": the view leaves out an aspect";
    return {};
}

} // namespace

GPUCommandEncoder::GPUCommandEncoder(std::shared_ptr<GPUDevice> dev, const std::string& label)
    : DebugCommands(std::move(dev), "CommandEncoder", label, std::make_shared<Encoding>()) {
    setValid(!device().lost());
}

bool GPUCommandEncoder::open(const char* call) {
    if (device().lost()) return false;
    if (encoding_->state == Encoding::State::Ended) {
        device().validationError(std::string(call) + ": " + describe() + " is finished");
        return false;
    }
    if (encoding_->state == Encoding::State::Locked) {
        fail(call, "a pass is open");
        return false;
    }
    return true;
}

// ---------------------------------------------------------------- Passes

std::string GPUCommandEncoder::checkStamps(const PassTimestampWrites& w) {
    std::string why;
    if (!device().has(FeatureName::TimestampQuery)) return "timestampWrites needs the feature timestamp-query";
    if (!device().usable(w.querySet.get(), "the timestamps' query set", why)) return why;
    if (w.querySet->type() != QueryType::Timestamp) return w.querySet->describe() + " is not of timestamps";
    if (!w.beginningOfPassWriteIndex && !w.endOfPassWriteIndex) return "timestampWrites writes nothing";
    if (w.beginningOfPassWriteIndex && w.endOfPassWriteIndex &&
        *w.beginningOfPassWriteIndex == *w.endOfPassWriteIndex)
        return "timestampWrites writes one query twice";
    for (const auto& index : {w.beginningOfPassWriteIndex, w.endOfPassWriteIndex})
        if (index && *index >= w.querySet->count())
            return w.querySet->describe() + " has no query " + std::to_string(*index);
    return {};
}

std::string GPUCommandEncoder::checkDepthAttachment(RenderPass& pass) {
    const RenderPassDepthStencilAttachment& d = *pass.desc.depthStencilAttachment;
    if (std::string why = checkAttachment(device(), d.view.get(), "the depth attachment"); !why.empty()) return why;
    const GPUTexture& t = d.view->texture();
    const FormatInfo& f = formatInfo(t.format());
    if (f.isColor()) return "the depth attachment is " + std::string(f.name);
    const auto ops = [](const char* aspect, bool has, bool readOnly, LoadOp load, StoreOp store) -> std::string {
        const bool given = load != LoadOp::Undefined || store != StoreOp::Undefined;
        if ((!has || readOnly) && given)
            return std::string(aspect) + "LoadOp and " + aspect + "StoreOp are given, and the aspect is " +
                   (has ? "read only" : "not there");
        if (has && !readOnly && (load == LoadOp::Undefined || store == StoreOp::Undefined))
            return std::string(aspect) + "LoadOp or " + aspect + "StoreOp is missing";
        return {};
    };
    std::string why = ops("depth", f.hasDepth(), d.depthReadOnly, d.depthLoadOp, d.depthStoreOp);
    if (why.empty()) why = ops("stencil", f.hasStencil(), d.stencilReadOnly, d.stencilLoadOp, d.stencilStoreOp);
    if (!why.empty()) return why;
    if (f.hasDepth() && d.depthLoadOp == LoadOp::Clear &&
        (!d.depthClearValue || !(*d.depthClearValue >= 0.0f && *d.depthClearValue <= 1.0f)))
        return "depthClearValue is missing or not within 0 and 1";
    return {};
}

std::string GPUCommandEncoder::checkRenderPass(RenderPass& pass) {
    const RenderPassDescriptor& d = pass.desc;
    const Limits& l = device().limits();
    if (d.colorAttachments.size() > l.maxColorAttachments) return "more colour attachments than maxColorAttachments";
    bool any = false;
    // Every attachment has the first one's size and samples.
    const auto fitsPass = [&](const GPUTextureView& view, const char* what) -> std::string {
        const Extent3D size = view.texture().mipSize(view.range().baseMip);
        const uint32_t samples = view.texture().sampleCount();
        if (!any) {
            any = true;
            pass.width = size.width;
            pass.height = size.height;
            pass.targets.sampleCount = samples;
            return {};
        }
        if (size.width != pass.width || size.height != pass.height)
            return std::string(what) + " is " + std::to_string(size.width) + "x" + std::to_string(size.height) +
                   ", the pass " + std::to_string(pass.width) + "x" + std::to_string(pass.height);
        if (samples != pass.targets.sampleCount) return std::string(what) + " has another sample count than the pass";
        return {};
    };

    std::vector<std::pair<const GPUTextureView*, uint32_t>> written;   // colour targets, their 3D slice
    const auto twice = [&](const GPUTextureView& view, uint32_t slice) {
        for (const auto& [other, otherSlice] : written)
            if (&other->texture() == &view.texture() && other->range().baseMip == view.range().baseMip &&
                other->range().baseLayer == view.range().baseLayer && otherSlice == slice)
                return true;
        written.emplace_back(&view, slice);
        return false;
    };
    const auto use = [&](GPUTextureView& view) {
        encoding_->list.refs.insert(view.shared_from_this());
        return pass.scope.add(view.texture(), view.range(), Use::Attachment,
                              VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                              VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                              VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    };

    std::string why;
    uint64_t bytes = 0;
    for (const auto& slot : d.colorAttachments) {
        pass.targets.colorFormats.push_back(TextureFormat::Undefined);
        if (!slot) continue;
        if (why = checkAttachment(device(), slot->view.get(), "a colour attachment"); !why.empty()) return why;
        GPUTextureView& view = *slot->view;
        const FormatInfo& f = formatInfo(view.format());
        if (!f.isColor()) return "a colour attachment is " + std::string(f.name);
        if (slot->loadOp == LoadOp::Undefined || slot->storeOp == StoreOp::Undefined)
            return "a colour attachment has no loadOp or storeOp";
        const bool d3 = view.dimension() == TextureViewDimension::D3;
        if (d3 != slot->depthSlice.has_value()) return "depthSlice goes with a 3d view, and only with one";
        if (d3 && *slot->depthSlice >= view.texture().mipSize(view.range().baseMip).depthOrArrayLayers)
            return "depthSlice is not in the texture";
        if (d3 && !device().context().imageView2DOn3D()) return "this device cannot draw to a 3d texture's slice";
        if (why = fitsPass(view, "a colour attachment"); !why.empty()) return why;
        if (twice(view, slot->depthSlice.value_or(0))) return "two colour attachments are the same";
        use(view);
        pass.targets.colorFormats.back() = view.format();
        bytes = (bytes + f.targetAlignment - 1) / f.targetAlignment * f.targetAlignment + f.targetCost;

        if (!slot->resolveTarget) continue;
        if (why = checkAttachment(device(), slot->resolveTarget.get(), "a resolve target"); !why.empty()) return why;
        GPUTextureView& resolve = *slot->resolveTarget;
        if (view.texture().sampleCount() == 1) return "a resolveTarget goes only with a multisampled attachment";
        if (resolve.texture().sampleCount() != 1) return "a resolve target has one sample";
        if (resolve.dimension() == TextureViewDimension::D3) return "a resolve target is not 3d";
        if (resolve.format() != view.format()) return "a resolve target has its attachment's format";
        if (!(formatCaps(view.format(), device().features()) & FormatCap::Resolve))
            return std::string(f.name) + " cannot be resolved";
        const Extent3D size = resolve.texture().mipSize(resolve.range().baseMip);
        if (size.width != pass.width || size.height != pass.height) return "a resolve target has its attachment's size";
        if (twice(resolve, 0)) return "two resolve targets are the same";
        use(resolve);
    }
    if (bytes > l.maxColorAttachmentBytesPerSample)
        return "the colour attachments take more bytes a sample than maxColorAttachmentBytesPerSample";

    if (d.depthStencilAttachment) {
        const RenderPassDepthStencilAttachment& ds = *d.depthStencilAttachment;
        if (why = checkDepthAttachment(pass); !why.empty()) return why;
        GPUTextureView& view = *ds.view;
        if (why = fitsPass(view, "the depth attachment"); !why.empty()) return why;
        const FormatInfo& f = formatInfo(view.texture().format());
        pass.targets.depthStencilFormat = view.texture().format();
        encoding_->list.refs.insert(view.shared_from_this());
        const bool depthRead = !f.hasDepth() || ds.depthReadOnly;
        const bool stencilRead = !f.hasStencil() || ds.stencilReadOnly;
        const bool readOnly = depthRead && stencilRead;
        const VkImageLayout layout = readOnly      ? view.texture().sampledLayout()
                                     : f.hasDepth() && f.hasStencil() && depthRead
                                         ? VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_STENCIL_ATTACHMENT_OPTIMAL
                                     : f.hasDepth() && f.hasStencil() && stencilRead
                                         ? VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_STENCIL_READ_ONLY_OPTIMAL
                                         : VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        pass.scope.add(view.texture(), view.range(), readOnly ? Use::AttachmentRead : Use::Attachment, kDepthStages,
                       VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                           (readOnly ? VkAccessFlags2{0} : VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT),
                       layout);
    }
    if (!any) return "it has no attachment";
    pass.targets.trim();

    if (d.occlusionQuerySet) {
        if (!device().usable(d.occlusionQuerySet.get(), "the occlusion query set", why)) return why;
        if (d.occlusionQuerySet->type() != QueryType::Occlusion)
            return d.occlusionQuerySet->describe() + " is not of occlusion queries";
        encoding_->list.querySets.insert(d.occlusionQuerySet.get());
    }
    if (d.timestampWrites) {
        if (why = checkStamps(*d.timestampWrites); !why.empty()) return why;
        encoding_->list.querySets.insert(d.timestampWrites->querySet.get());
    }
    return {};
}

std::shared_ptr<GPURenderPassEncoder> GPUCommandEncoder::beginRenderPass(const RenderPassDescriptor& d) {
    auto pass = std::make_shared<RenderPass>();
    pass->desc = d;
    if (!open("beginRenderPass"))
        return std::make_shared<GPURenderPassEncoder>(device().shared_from_this(), std::make_shared<Encoding>(), pass,
                                                      false);
    const std::string why = checkRenderPass(*pass);
    if (!why.empty()) fail("beginRenderPass", why);
    encoding_->state = Encoding::State::Locked;
    pass->firstIndirect = static_cast<uint32_t>(encoding_->list.indirect.size());
    record(cmd::BeginRenderPass{pass});
    return std::make_shared<GPURenderPassEncoder>(device().shared_from_this(), encoding_, pass, why.empty());
}

std::shared_ptr<GPUComputePassEncoder> GPUCommandEncoder::beginComputePass(const ComputePassDescriptor& d) {
    if (!open("beginComputePass"))
        return std::make_shared<GPUComputePassEncoder>(device().shared_from_this(), std::make_shared<Encoding>(),
                                                       d.label, false);
    std::string why;
    std::shared_ptr<PassTimestampWrites> stamps;
    if (d.timestampWrites) {
        why = checkStamps(*d.timestampWrites);
        if (why.empty()) {
            stamps = std::make_shared<PassTimestampWrites>(*d.timestampWrites);
            encoding_->list.querySets.insert(stamps->querySet.get());
        } else {
            fail("beginComputePass", why);
        }
    }
    encoding_->state = Encoding::State::Locked;
    record(cmd::BeginComputePass{stamps});
    return std::make_shared<GPUComputePassEncoder>(device().shared_from_this(), encoding_, d.label, why.empty());
}

// ---------------------------------------------------------------- Copies

void GPUCommandEncoder::copyBufferToBuffer(const std::shared_ptr<GPUBuffer>& source, uint64_t sourceOffset,
                                           const std::shared_ptr<GPUBuffer>& destination, uint64_t destinationOffset,
                                           std::optional<uint64_t> size) {
    const char* call = "copyBufferToBuffer";
    if (!open(call) || !take(call, source, "the source") || !take(call, destination, "the destination")) return;
    if (!size && sourceOffset > source->size()) return fail(call, "the offset is past the source's end");
    const uint64_t bytes = size.value_or(source->size() - std::min(sourceOffset, source->size()));
    if (!(source->usage() & BufferUsage::CopySrc)) return fail(call, source->describe() + " was made without COPY_SRC");
    if (!(destination->usage() & BufferUsage::CopyDst))
        return fail(call, destination->describe() + " was made without COPY_DST");
    if (source == destination) return fail(call, "the source is the destination");
    if (bytes % 4 != 0 || sourceOffset % 4 != 0 || destinationOffset % 4 != 0)
        return fail(call, "the size and the offsets are multiples of 4");
    if (sourceOffset > source->size() || bytes > source->size() - sourceOffset)
        return fail(call, "it runs past the source's end");
    if (destinationOffset > destination->size() || bytes > destination->size() - destinationOffset)
        return fail(call, "it runs past the destination's end");
    encoding_->list.buffers.insert(source.get());
    encoding_->list.buffers.insert(destination.get());
    if (bytes > 0) record(cmd::CopyBuffer{source.get(), sourceOffset, destination.get(), destinationOffset, bytes});
}

void GPUCommandEncoder::copyLinear(const char* call, const TexelCopyBufferInfo& linear,
                                   const TexelCopyTextureInfo& texture, const Extent3D& size, bool toTexture) {
    if (!open(call) || !take(call, linear.buffer, "the buffer") || !take(call, texture.texture, "the texture")) return;
    const uint32_t wanted = toTexture ? BufferUsage::CopySrc : BufferUsage::CopyDst;
    if (!(linear.buffer->usage() & wanted))
        return fail(call, linear.buffer->describe() + " was made without " + (toTexture ? "COPY_SRC" : "COPY_DST"));
    if (std::string why = checkLinearTextureCopy(
            device(), texture, size, toTexture ? TextureUsage::CopyDst : TextureUsage::CopySrc, toTexture);
        !why.empty())
        return fail(call, why);
    if (linear.bytesPerRow && *linear.bytesPerRow % 256 != 0) return fail(call, "bytesPerRow is not a multiple of 256");
    const TextureCopy copy = textureCopy(texture);
    const bool color = formatInfo(texture.texture->format()).isColor();
    const uint32_t unit = color ? copyBlockBytes(texture.texture->format(), copy.aspects, toTexture) : 4;
    if (linear.offset % unit != 0)
        return fail(call, "the buffer's offset is not a multiple of " + std::to_string(unit));
    const LinearSize l = checkLinearLayout(linear, linear.buffer->size(), texture, size, toTexture);
    if (!l.error.empty()) return fail(call, l.error);
    encoding_->list.buffers.insert(linear.buffer.get());
    encoding_->list.textures.insert(texture.texture.get());
    if (isEmpty(size)) return;
    record(cmd::CopyBufferTexture{linear.buffer.get(), toTexture, linear.offset, linear.bytesPerRow.value_or(0),
                                  linear.rowsPerImage.value_or(0), copy, size});
}

void GPUCommandEncoder::copyBufferToTexture(const TexelCopyBufferInfo& source, const TexelCopyTextureInfo& destination,
                                            const Extent3D& size) {
    copyLinear("copyBufferToTexture", source, destination, size, true);
}

void GPUCommandEncoder::copyTextureToBuffer(const TexelCopyTextureInfo& source, const TexelCopyBufferInfo& destination,
                                            const Extent3D& size) {
    copyLinear("copyTextureToBuffer", destination, source, size, false);
}

void GPUCommandEncoder::copyTextureToTexture(const TexelCopyTextureInfo& source,
                                             const TexelCopyTextureInfo& destination, const Extent3D& size) {
    const char* call = "copyTextureToTexture";
    if (!open(call) || !take(call, source.texture, "the source") || !take(call, destination.texture, "the destination"))
        return;
    std::string why = checkTextureCopy(device(), source, size, TextureUsage::CopySrc);
    if (why.empty()) why = checkTextureCopy(device(), destination, size, TextureUsage::CopyDst);
    if (!why.empty()) return fail(call, why);
    const GPUTexture& s = *source.texture;
    const GPUTexture& d = *destination.texture;
    if (s.sampleCount() != d.sampleCount()) return fail(call, "the textures' sample counts differ");
    if (withoutSrgb(s.format()) != withoutSrgb(d.format()))
        return fail(call, std::string(nameOf(s.format())) + " is not copied to " + std::string(nameOf(d.format())));
    const TextureCopy from = textureCopy(source), to = textureCopy(destination);
    const uint8_t all = formatInfo(s.format()).aspects;
    if (from.aspects != all || to.aspects != all) return fail(call, "every aspect is copied, or none");
    if (&s == &d && from.mip == to.mip) {
        const SubresourceRange a = rangeOf(from, size), b = rangeOf(to, size);
        if (a.baseLayer < b.baseLayer + b.layers && b.baseLayer < a.baseLayer + a.layers)
            return fail(call, "the source and the destination overlap");
    }
    encoding_->list.textures.insert(source.texture.get());
    encoding_->list.textures.insert(destination.texture.get());
    if (!isEmpty(size)) record(cmd::CopyTexture{from, to, size});
}

void GPUCommandEncoder::clearBuffer(const std::shared_ptr<GPUBuffer>& buffer, uint64_t offset,
                                    std::optional<uint64_t> size) {
    const char* call = "clearBuffer";
    if (!open(call) || !take(call, buffer, "the buffer")) return;
    if (!size && offset > buffer->size()) return fail(call, "the offset is past the buffer's end");
    const uint64_t bytes = size.value_or(buffer->size() - std::min(offset, buffer->size()));
    if (!(buffer->usage() & BufferUsage::CopyDst)) return fail(call, buffer->describe() + " was made without COPY_DST");
    if (offset % 4 != 0 || bytes % 4 != 0) return fail(call, "the offset and the size are multiples of 4");
    if (offset > buffer->size() || bytes > buffer->size() - offset) return fail(call, "it runs past the buffer's end");
    encoding_->list.buffers.insert(buffer.get());
    if (bytes > 0) record(cmd::ClearBuffer{buffer.get(), offset, bytes});
}

void GPUCommandEncoder::resolveQuerySet(const std::shared_ptr<GPUQuerySet>& set, uint32_t first, uint32_t count,
                                        const std::shared_ptr<GPUBuffer>& destination, uint64_t offset) {
    const char* call = "resolveQuerySet";
    if (!open(call) || !take(call, set, "the query set") || !take(call, destination, "the destination")) return;
    if (!(destination->usage() & BufferUsage::QueryResolve))
        return fail(call, destination->describe() + " was made without QUERY_RESOLVE");
    if (first >= set->count() || count > set->count() - first)
        return fail(call, set->describe() + " has only " + std::to_string(set->count()) + " queries");
    if (offset % 256 != 0) return fail(call, "the offset is not a multiple of 256");
    if (offset > destination->size() || uint64_t{count} * 8 > destination->size() - offset)
        return fail(call, "it runs past the destination's end");
    encoding_->list.querySets.insert(set.get());
    encoding_->list.buffers.insert(destination.get());
    if (count > 0) record(cmd::ResolveQueries{set.get(), first, count, destination.get(), offset});
}

std::shared_ptr<GPUCommandBuffer> GPUCommandEncoder::finish(const std::string& label) {
    std::string why;
    const bool ended = encoding_->state == Encoding::State::Ended;
    if (ended) why = "it is finished already";
    else if (encoding_->state == Encoding::State::Locked) why = "a pass is still open";
    else if (!encoding_->error.empty()) why = encoding_->error;
    else if (debugDepth_ != 0) why = "a debug group is still open";
    encoding_->state = Encoding::State::Ended;
    const bool good = why.empty() && valid() && !device().lost();
    if (!why.empty()) device().validationError("finish: " + describe() + ": " + why);
    return std::make_shared<GPUCommandBuffer>(device().shared_from_this(), label,
                                              good ? std::move(encoding_->list) : CommandList{}, good);
}

} // namespace bro::webgpu
