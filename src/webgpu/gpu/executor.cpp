#include "webgpu/gpu/executor.h"

#include "render/vulkan_context.h"
#include "render/vulkan_debug.h"
#include "render/vulkan_util.h"
#include "webgpu/gpu/copies.h"
#include "webgpu/gpu/indirect_kernel.h"
#include "webgpu/gpu/timestamp_kernel.h"

#include <algorithm>
#include <cstring>

namespace bro::webgpu {

namespace {

constexpr Access kCopyRead{VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT, false};
constexpr Access kCopyWrite{VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, true};

VkClearColorValue clearValue(TextureFormat format, const Color& c) {
    const double in[4] = {c.r, c.g, c.b, c.a};
    const uint8_t types = formatInfo(format).sampleTypes;
    VkClearColorValue out{};
    for (int i = 0; i < 4; ++i) {
        // (A value outside the type is undefined in C++, and clamped here.)
        if (types & SampleTypeBit::Sint)
            out.int32[i] = static_cast<int32_t>(std::clamp(in[i], -2147483648.0, 2147483647.0));
        else if (types & SampleTypeBit::Uint)
            out.uint32[i] = static_cast<uint32_t>(std::clamp(in[i], 0.0, 4294967295.0));
        else
            out.float32[i] = static_cast<float>(in[i]);
    }
    return out;
}

// What a depth attachment's pass does with its two aspects when it ends.
struct DepthEnd {
    bool keeps = false;       // an aspect has contents after it
    uint8_t dropped = 0;      // FormatAspect: discarded
};
DepthEnd depthEnd(const RenderPassDepthStencilAttachment& d) {
    const FormatInfo& f = formatInfo(d.view->texture().format());
    DepthEnd out;
    if (f.hasDepth()) {
        if (d.depthReadOnly || d.depthStoreOp == StoreOp::Store) out.keeps = true;
        else out.dropped |= FormatAspect::Depth;
    }
    if (f.hasStencil()) {
        if (d.stencilReadOnly || d.stencilStoreOp == StoreOp::Store) out.keeps = true;
        else out.dropped |= FormatAspect::Stencil;
    }
    return out;
}

uint32_t subresource(const GPUTextureView& view) {
    return view.texture().image()->index(view.range().baseMip, view.range().baseLayer);
}

} // namespace

// ------------------------------------------------------------ ResourceRecorder

void ResourceRecorder::initBuffer(GPUBuffer& b) {
    if (!b.needsClear()) return;
    barriers_.buffer(b.state(), kCopyWrite);
    barriers_.flush(vk_);
    vkCmdFillBuffer(vk_, b.vk(), 0, b.allocatedSize(), 0);
    b.setCleared();
}

void ResourceRecorder::useBuffer(GPUBuffer& b, const Access& access, bool overwrites) {
    if (overwrites) b.setCleared();
    else initBuffer(b);
    barriers_.buffer(b.state(), access);
}

void ResourceRecorder::clearTexture(GPUTexture& t, const SubresourceRange& range, uint8_t aspects) {
    TextureImage& image = *t.image();
    const FormatInfo& f = formatInfo(t.format());
    barriers_.image(image, range, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, kCopyWrite);
    barriers_.flush(vk_);
    const bool whole = aspects == f.aspects;
    const VkImageSubresourceRange vkRange{whole ? image.aspects() : vkAspects(aspects), range.baseMip, range.mips,
                                          range.baseLayer, range.layers};
    if (!f.isColor()) {
        const VkClearDepthStencilValue zero{};
        vkCmdClearDepthStencilImage(vk_, image.vk(), VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &zero, 1, &vkRange);
    } else if (!f.compressed()) {
        const VkClearColorValue zero{};
        vkCmdClearColorImage(vk_, image.vk(), VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &zero, 1, &vkRange);
    } else {
        for (uint32_t mip = range.baseMip; mip < range.baseMip + range.mips; ++mip) {
            const Extent3D size = t.physicalMipSize(mip);
            const bool d3 = t.dimension() == TextureDimension::D3;
            const uint32_t depth = d3 ? size.depthOrArrayLayers : 1;
            const uint64_t bytes = uint64_t{size.width / f.blockWidth} * (size.height / f.blockHeight) * f.blockBytes * depth;
            const render::UploadSlice zeros = device_.context().frames().allocUpload(bytes, 16);
            if (!zeros) {
                device_.error(ErrorFilter::OutOfMemory, "no memory to clear " + t.describe());
                return;
            }
            std::memset(zeros.mapped, 0, static_cast<size_t>(bytes));
            std::vector<VkBufferImageCopy> regions;
            for (uint32_t layer = range.baseLayer; layer < range.baseLayer + range.layers; ++layer) {
                const TextureCopy copy{&t, mip, {0, 0, d3 ? 0 : layer}, f.aspects};
                regions.push_back(vkRegion(copy, {size.width, size.height, depth}, zeros.offset, 0, 0, true));
            }
            vkCmdCopyBufferToImage(vk_, zeros.buffer, image.vk(), VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                   static_cast<uint32_t>(regions.size()), regions.data());
        }
    }
    if (!whole) return;
    for (uint32_t layer = range.baseLayer; layer < range.baseLayer + range.layers; ++layer)
        for (uint32_t mip = range.baseMip; mip < range.baseMip + range.mips; ++mip)
            image.setInitialized(image.index(mip, layer), true);
}

void ResourceRecorder::initTexture(GPUTexture& t, const SubresourceRange& range) {
    TextureImage& image = *t.image();
    uint32_t bare = 0;
    for (uint32_t layer = range.baseLayer; layer < range.baseLayer + range.layers; ++layer)
        for (uint32_t mip = range.baseMip; mip < range.baseMip + range.mips; ++mip)
            bare += image.initialized(image.index(mip, layer)) ? 0 : 1;
    if (bare == 0) return;
    const uint8_t aspects = formatInfo(t.format()).aspects;
    if (bare == range.layers * range.mips) {
        clearTexture(t, range, aspects);
        return;
    }
    for (uint32_t layer = range.baseLayer; layer < range.baseLayer + range.layers; ++layer)
        for (uint32_t mip = range.baseMip; mip < range.baseMip + range.mips; ++mip)
            if (!image.initialized(image.index(mip, layer))) clearTexture(t, {mip, 1, layer, 1}, aspects);
}

void ResourceRecorder::useTexture(GPUTexture& t, const SubresourceRange& range, VkImageLayout layout,
                                  const Access& access, bool overwrites) {
    TextureImage& image = *t.image();
    if (overwrites) {
        for (uint32_t layer = range.baseLayer; layer < range.baseLayer + range.layers; ++layer)
            for (uint32_t mip = range.baseMip; mip < range.baseMip + range.mips; ++mip)
                image.setInitialized(image.index(mip, layer), true);
    } else {
        initTexture(t, range);
    }
    barriers_.image(image, range, layout, access);
}

// ------------------------------------------------------------- CommandExecutor

void CommandExecutor::run(const CommandList& list) {
    const CommandList* outer = list_;
    list_ = &list;
    for (const Command& command : list.commands)
        std::visit([this](const auto& c) { execute(c); }, command);
    list_ = outer;
}

void CommandExecutor::finish() {
    if (!cpuReads_) return;
    render::cmdMemoryBarrier(vk_, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                             VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
    cpuReads_ = false;
}

void CommandExecutor::execute(const cmd::CopyBuffer& c) {
    resources_.useBuffer(*c.source, kCopyRead);
    resources_.useBuffer(*c.destination, kCopyWrite, c.destinationOffset == 0 && c.size == c.destination->size());
    resources_.flush();
    const VkBufferCopy region{c.sourceOffset, c.destinationOffset, c.size};
    vkCmdCopyBuffer(vk_, c.source->vk(), c.destination->vk(), 1, &region);
    wroteForCpu(*c.destination);
}

void CommandExecutor::execute(const cmd::CopyBufferTexture& c) {
    GPUTexture& t = *c.texture.texture;
    const VkImageLayout layout =
        c.toTexture ? VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    resources_.useBuffer(*c.buffer, c.toTexture ? kCopyRead : kCopyWrite);
    resources_.useTexture(t, rangeOf(c.texture, c.size), layout, c.toTexture ? kCopyWrite : kCopyRead,
                          c.toTexture && coversWhole(c.texture, c.size));
    resources_.flush();
    const VkBufferImageCopy region = vkRegion(c.texture, c.size, c.offset, c.bytesPerRow, c.rowsPerImage, c.toTexture);
    if (c.toTexture) {
        vkCmdCopyBufferToImage(vk_, c.buffer->vk(), t.image()->vk(), layout, 1, &region);
    } else {
        vkCmdCopyImageToBuffer(vk_, t.image()->vk(), layout, c.buffer->vk(), 1, &region);
        wroteForCpu(*c.buffer);
    }
}

void CommandExecutor::execute(const cmd::CopyTexture& c) {
    GPUTexture& s = *c.source.texture;
    GPUTexture& d = *c.destination.texture;
    resources_.useTexture(s, rangeOf(c.source, c.size), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, kCopyRead);
    resources_.useTexture(d, rangeOf(c.destination, c.size), VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, kCopyWrite,
                          coversWhole(c.destination, c.size));
    resources_.flush();
    const bool d3 = s.dimension() == TextureDimension::D3 || d.dimension() == TextureDimension::D3;
    const VkExtent3D from = vkExtent(c.source, c.size), to = vkExtent(c.destination, c.size);
    VkImageCopy region{};
    region.srcSubresource = vkLayers(c.source, c.size);
    region.srcOffset = vkOffset(c.source);
    region.dstSubresource = vkLayers(c.destination, c.size);
    region.dstOffset = vkOffset(c.destination);
    region.extent = {std::min(from.width, to.width), std::min(from.height, to.height),
                     d3 ? c.size.depthOrArrayLayers : 1u};
    vkCmdCopyImage(vk_, s.image()->vk(), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, d.image()->vk(),
                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
}

void CommandExecutor::execute(const cmd::ClearBuffer& c) {
    resources_.useBuffer(*c.buffer, kCopyWrite, c.offset == 0 && c.size == c.buffer->size());
    resources_.flush();
    vkCmdFillBuffer(vk_, c.buffer->vk(), c.offset, c.size, 0);
    wroteForCpu(*c.buffer);
}

void CommandExecutor::execute(const cmd::ResolveQueries& c) {
    GPUBuffer& b = *c.destination;
    resources_.useBuffer(b, kCopyWrite, c.offset == 0 && uint64_t{c.count} * 8 == b.size());
    resources_.flush();
    bool stamps = false;
    for (uint32_t i = 0; i < c.count;) {
        const bool written = c.set->written(c.first + i);
        uint32_t end = i + 1;
        while (end < c.count && c.set->written(c.first + end) == written) ++end;
        const uint64_t at = c.offset + uint64_t{i} * 8, bytes = uint64_t{end - i} * 8;
        if (written)
            vkCmdCopyQueryPoolResults(vk_, c.set->vk(), c.first + i, end - i, b.vk(), at, 8,
                                      VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);
        else
            vkCmdFillBuffer(vk_, b.vk(), at, bytes, 0);
        stamps |= written && c.set->type() == QueryType::Timestamp;
        i = end;
    }
    TimestampKernel* kernel = stamps ? &resources_.device().timestampKernel() : nullptr;
    if (!kernel || kernel->identity()) return;
    resources_.useBuffer(b, {VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                             VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT, true});
    resources_.flush();
    if (!kernel->record(vk_, b.vk(), c.offset, c.count))
        resources_.device().error(ErrorFilter::Internal, "resolveQuerySet: the timestamps are left in device ticks");
}

// ---------------------------------------------------------------- Passes

void CommandExecutor::prepare(const UsageScope& scope, const RenderPass* pass) {
    for (const auto& [buffer, use] : scope.buffers()) resources_.initBuffer(*buffer);
    for (const auto& [texture, uses] : scope.textures()) {
        TextureImage& image = *texture->image();
        for (uint32_t i = 0; i < uses.size(); ++i) {
            // (What a pass draws to, its load operations see to.)
            if (uses[i].uses == 0 || (pass && uses[i].uses == Use::Attachment) || image.initialized(i)) continue;
            resources_.initTexture(*texture, {i % image.mips(), 1, i / image.mips(), 1});
        }
    }
    for (const auto& [buffer, use] : scope.buffers())
        resources_.useBuffer(*buffer, {use.stages, use.access, (use.uses & Use::Storage) != 0});

    const auto same = [](const UsageScope::TextureUse& a, const UsageScope::TextureUse& b) {
        return a.uses == b.uses && a.stages == b.stages && a.access == b.access && a.layout == b.layout;
    };
    // (Straight to the barriers: a pass's attachments may have no contents yet.)
    const auto transition = [&](GPUTexture& t, const SubresourceRange& range, const UsageScope::TextureUse& u) {
        resources_.transition(t, range, u.layout,
                              {u.stages, u.access, (u.uses & (Use::Storage | Use::Attachment)) != 0});
    };
    for (const auto& [texture, uses] : scope.textures()) {
        const TextureImage& image = *texture->image();
        const uint32_t mips = image.mips();
        if (std::all_of(uses.begin(), uses.end(),
                        [&, first = &uses.front()](const auto& u) { return u.uses != 0 && same(u, *first); })) {
            transition(*texture, {0, mips, 0, image.layers()}, uses.front());
            continue;
        }
        for (uint32_t layer = 0; layer < image.layers(); ++layer)
            for (uint32_t mip = 0; mip < mips;) {
                const UsageScope::TextureUse& u = uses[layer * mips + mip];
                uint32_t end = mip + 1;
                while (end < mips && same(uses[layer * mips + end], u)) ++end;
                if (u.uses != 0) transition(*texture, {mip, end - mip, layer, 1}, u);
                mip = end;
            }
    }
    resources_.flush();
}

void CommandExecutor::resetState() {
    renderPipeline_ = nullptr;
    computePipeline_ = nullptr;
    boundLayout_ = nullptr;
    std::fill(std::begin(groups_), std::end(groups_), BoundGroup{});
    dirtyGroups_ = 0;
}

void CommandExecutor::beginStamps(const PassTimestampWrites& w) {
    for (const auto& index : {w.beginningOfPassWriteIndex, w.endOfPassWriteIndex})
        if (index) vkCmdResetQueryPool(vk_, w.querySet->vk(), *index, 1);
    if (!w.beginningOfPassWriteIndex) return;
    vkCmdWriteTimestamp(vk_, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, w.querySet->vk(), *w.beginningOfPassWriteIndex);
    w.querySet->setWritten(*w.beginningOfPassWriteIndex);
}

void CommandExecutor::endStamps(const PassTimestampWrites& w) {
    if (!w.endOfPassWriteIndex) return;
    vkCmdWriteTimestamp(vk_, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, w.querySet->vk(), *w.endOfPassWriteIndex);
    w.querySet->setWritten(*w.endOfPassWriteIndex);
}

void CommandExecutor::execute(const cmd::BeginRenderPass& c) {
    pass_ = c.pass;
    const RenderPassDescriptor& d = pass_->desc;
    resetState();
    render::beginGpuLabel(vk_, d.label.empty() ? "WebGPU render pass" : d.label.c_str());

    // (The attachments of the pipelines: none after the last that is there.)
    std::vector<VkRenderingAttachmentInfo> colors(pass_->targets.colorFormats.size());
    for (size_t i = 0; i < colors.size(); ++i) {
        VkRenderingAttachmentInfo& a = colors[i];
        a = {};
        a.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
        a.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        a.storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        if (!d.colorAttachments[i]) continue;
        const RenderPassColorAttachment& from = *d.colorAttachments[i];
        GPUTextureView& view = *from.view;
        TextureImage& image = *view.texture().image();
        const uint32_t index = subresource(view);
        const bool slices = view.texture().mipSize(view.range().baseMip).depthOrArrayLayers > 1 &&
                            view.texture().dimension() == TextureDimension::D3;
        // One slice is drawn to; the others are to read zero.
        if (slices) resources_.initTexture(view.texture(), view.range());
        a.imageView = view.attachmentView(from.depthSlice.value_or(0));
        a.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        a.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        if (from.loadOp == LoadOp::Clear || !image.initialized(index)) {
            a.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
            a.clearValue.color = clearValue(view.format(), from.loadOp == LoadOp::Clear ? from.clearValue : Color{});
        }
        const bool store = slices || from.storeOp == StoreOp::Store;
        a.storeOp = store ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_DONT_CARE;
        image.setInitialized(index, store);
        if (from.resolveTarget) {
            a.resolveMode = VK_RESOLVE_MODE_AVERAGE_BIT;
            a.resolveImageView = from.resolveTarget->attachmentView(0);
            a.resolveImageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            from.resolveTarget->texture().image()->setInitialized(subresource(*from.resolveTarget), true);
        }
    }

    VkRenderingAttachmentInfo depth{}, stencil{};
    depth.sType = stencil.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
    VkRenderingInfo info{};
    info.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
    if (d.depthStencilAttachment) {
        const RenderPassDepthStencilAttachment& from = *d.depthStencilAttachment;
        GPUTextureView& view = *from.view;
        GPUTexture& texture = view.texture();
        TextureImage& image = *texture.image();
        const FormatInfo& f = formatInfo(texture.format());
        const uint32_t index = subresource(view);
        if ((f.hasDepth() && from.depthReadOnly) || (f.hasStencil() && from.stencilReadOnly))
            resources_.initTexture(texture, view.range());
        const bool bare = !image.initialized(index);
        const auto fill = [&](VkRenderingAttachmentInfo& a, bool readOnly, LoadOp load, StoreOp store) {
            a.imageView = view.attachmentView(0);
            a.imageLayout = pass_->scope.textures().at(&texture)[index].layout;
            a.loadOp = load == LoadOp::Clear || bare ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
            a.storeOp = readOnly                  ? VK_ATTACHMENT_STORE_OP_NONE
                        : store == StoreOp::Store ? VK_ATTACHMENT_STORE_OP_STORE
                                                  : VK_ATTACHMENT_STORE_OP_DONT_CARE;
        };
        if (f.hasDepth()) {
            fill(depth, from.depthReadOnly, from.depthLoadOp, from.depthStoreOp);
            if (from.depthLoadOp == LoadOp::Clear) depth.clearValue.depthStencil.depth = *from.depthClearValue;
            info.pDepthAttachment = &depth;
        }
        if (f.hasStencil()) {
            fill(stencil, from.stencilReadOnly, from.stencilLoadOp, from.stencilStoreOp);
            if (from.stencilLoadOp == LoadOp::Clear)
                stencil.clearValue.depthStencil.stencil = from.stencilClearValue & 0xFF;
            info.pStencilAttachment = &stencil;
        }
        image.setInitialized(index, depthEnd(from).keeps);
    }

    checkIndirect(std::span(list_->indirect).subspan(pass_->firstIndirect, pass_->indirectCount));
    indirectBase_ = 0u - pass_->firstIndirect;
    prepare(pass_->scope, pass_.get());
    if (d.timestampWrites) beginStamps(*d.timestampWrites);
    for (uint32_t query : pass_->occlusionQueries) vkCmdResetQueryPool(vk_, d.occlusionQuerySet->vk(), query, 1);

    info.renderArea.extent = {pass_->width, pass_->height};
    info.layerCount = 1;
    info.colorAttachmentCount = static_cast<uint32_t>(colors.size());
    info.pColorAttachments = colors.data();
    vkCmdBeginRendering(vk_, &info);

    setViewport(0.0f, 0.0f, static_cast<float>(pass_->width), static_cast<float>(pass_->height), 0.0f, 1.0f);
    scissor_ = {{0, 0}, {pass_->width, pass_->height}};
    vkCmdSetScissor(vk_, 0, 1, &scissor_);
    const float black[4] = {};
    vkCmdSetBlendConstants(vk_, black);
    vkCmdSetStencilReference(vk_, VK_STENCIL_FACE_FRONT_AND_BACK, 0);
}

void CommandExecutor::execute(const cmd::EndRenderPass&) {
    vkCmdEndRendering(vk_);
    const RenderPassDescriptor& d = pass_->desc;
    if (d.timestampWrites) endStamps(*d.timestampWrites);
    if (d.depthStencilAttachment) {
        // An aspect kept beside one discarded: that one is to read zero.
        const DepthEnd end = depthEnd(*d.depthStencilAttachment);
        GPUTextureView& view = *d.depthStencilAttachment->view;
        if (end.keeps && end.dropped != 0) resources_.clearTexture(view.texture(), view.range(), end.dropped);
    }
    render::endGpuLabel(vk_);
    resetState();
    pass_.reset();
}

void CommandExecutor::execute(const cmd::BeginComputePass& c) {
    resetState();
    render::beginGpuLabel(vk_, "WebGPU compute pass");
    computeStamps_ = c.stamps;
    if (computeStamps_) beginStamps(*computeStamps_);
}

void CommandExecutor::execute(const cmd::EndComputePass&) {
    if (computeStamps_) endStamps(*computeStamps_);
    computeStamps_.reset();
    render::endGpuLabel(vk_);
    resetState();
}

// ---------------------------------------------------------------- State

void CommandExecutor::execute(const cmd::SetRenderPipeline& c) {
    if (renderPipeline_ == c.pipeline) return;
    renderPipeline_ = c.pipeline;
    vkCmdBindPipeline(vk_, VK_PIPELINE_BIND_POINT_GRAPHICS, c.pipeline->vk());
}

void CommandExecutor::execute(const cmd::SetComputePipeline& c) {
    if (computePipeline_ == c.pipeline) return;
    computePipeline_ = c.pipeline;
    vkCmdBindPipeline(vk_, VK_PIPELINE_BIND_POINT_COMPUTE, c.pipeline->vk());
}

void CommandExecutor::execute(const cmd::SetBindGroup& c) {
    groups_[c.index] = {c.group, c.offsetCount ? list_->offsets.data() + c.firstOffset : nullptr, c.offsetCount};
    dirtyGroups_ |= 1u << c.index;
}

void CommandExecutor::bindGroups(const PipelineBase& pipeline, VkPipelineBindPoint point) {
    GPUPipelineLayout& layout = pipeline.layout();
    if (boundLayout_ != &layout) dirtyGroups_ = ~0u;
    boundLayout_ = &layout;
    if (dirtyGroups_ == 0) return;
    for (uint32_t i = 0; i < layout.groupCount() && i < kMaxBindGroups; ++i) {
        const BoundGroup& g = groups_[i];
        if (!(dirtyGroups_ & (1u << i)) || !g.group || !layout.group(i) || layout.group(i)->entries().empty()) continue;
        const VkDescriptorSet set = g.group->vk();
        vkCmdBindDescriptorSets(vk_, point, layout.vk(), i, 1, &set, g.offsetCount, g.offsets);
    }
    dirtyGroups_ = 0;
}

void CommandExecutor::execute(const cmd::SetVertexBuffer& c) {
    if (!c.buffer) return;
    // (Vulkan binds no empty range: one of a word is out of bounds just as soon for a draw that is checked.)
    const VkBuffer buffer = c.buffer->vk();
    const VkDeviceSize offset = c.size ? c.offset : 0, size = c.size ? c.size : 4;
    vkCmdBindVertexBuffers2(vk_, c.slot, 1, &buffer, &offset, &size, nullptr);
}

void CommandExecutor::execute(const cmd::SetIndexBuffer& c) {
    vkCmdBindIndexBuffer(vk_, c.buffer->vk(), c.offset < c.buffer->allocatedSize() ? c.offset : 0,
                         c.format == IndexFormat::Uint16 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32);
}

void CommandExecutor::setViewport(float x, float y, float width, float height, float minDepth, float maxDepth) {
    noViewport_ = !(width > 0.0f && height > 0.0f);
    if (noViewport_) return;
    // Upside down: WebGPU's clip space has y up, Vulkan's down.
    const VkViewport viewport{x, y + height, width, -height, minDepth, maxDepth};
    vkCmdSetViewport(vk_, 0, 1, &viewport);
}

void CommandExecutor::execute(const cmd::SetViewport& c) {
    setViewport(c.x, c.y, c.width, c.height, c.minDepth, c.maxDepth);
}

void CommandExecutor::execute(const cmd::SetScissor& c) {
    scissor_ = {{static_cast<int32_t>(c.x), static_cast<int32_t>(c.y)}, {c.width, c.height}};
    vkCmdSetScissor(vk_, 0, 1, &scissor_);
}

void CommandExecutor::execute(const cmd::SetBlendConstant& c) { vkCmdSetBlendConstants(vk_, c.rgba); }

void CommandExecutor::execute(const cmd::SetStencilReference& c) {
    vkCmdSetStencilReference(vk_, VK_STENCIL_FACE_FRONT_AND_BACK, c.reference & 0xFF);
}

void CommandExecutor::execute(const cmd::BeginOcclusionQuery& c) {
    GPUQuerySet& set = *pass_->desc.occlusionQuerySet;
    query_ = c.index;
    vkCmdBeginQuery(vk_, set.vk(), query_, 0);
    set.setWritten(query_);
}

void CommandExecutor::execute(const cmd::EndOcclusionQuery&) {
    vkCmdEndQuery(vk_, pass_->desc.occlusionQuerySet->vk(), query_);
}

void CommandExecutor::execute(const cmd::ExecuteBundle& c) {
    resetState();
    const uint32_t base = indirectBase_;
    indirectBase_ = base + c.firstIndirect;
    run(c.bundle->list());
    indirectBase_ = base;
    resetState();
}

// ---------------------------------------------------------------- Draws and dispatches

void CommandExecutor::checkIndirect(std::span<const IndirectDraw> draws) {
    indirect_ = VK_NULL_HANDLE;
    if (draws.empty()) return;
    GPUDevice& device = resources_.device();
    const uint32_t any = device.has(FeatureName::IndirectFirstInstance) ? IndirectKernel::AnyFirstInstance : 0;
    std::vector<IndirectKernel::Check> checks;
    checks.reserve(draws.size());
    for (const IndirectDraw& d : draws) {
        resources_.useBuffer(*d.buffer, kCopyRead);
        checks.push_back({d.buffer->vk(), d.offset, any | (d.indexed ? IndirectKernel::DrawIndexed : IndirectKernel::Draw),
                          d.indices});
    }
    resources_.flush();
    indirect_ = device.indirectKernel().record(vk_, checks);
    if (indirect_ == VK_NULL_HANDLE)
        device.error(ErrorFilter::Internal, "the pass's indirect draws could not be checked, and are left out");
}

void CommandExecutor::execute(const cmd::Draw& c) {
    if (noViewport_) return;
    bindGroups(*renderPipeline_, VK_PIPELINE_BIND_POINT_GRAPHICS);
    vkCmdDraw(vk_, c.vertices, c.instances, c.firstVertex, c.firstInstance);
}

void CommandExecutor::execute(const cmd::DrawIndexed& c) {
    if (noViewport_) return;
    bindGroups(*renderPipeline_, VK_PIPELINE_BIND_POINT_GRAPHICS);
    vkCmdDrawIndexed(vk_, c.indices, c.instances, c.firstIndex, c.baseVertex, c.firstInstance);
}

void CommandExecutor::execute(const cmd::DrawIndirect& c) {
    if (noViewport_ || indirect_ == VK_NULL_HANDLE) return;
    bindGroups(*renderPipeline_, VK_PIPELINE_BIND_POINT_GRAPHICS);
    const VkDeviceSize at = uint64_t{indirectBase_ + c.index} * IndirectKernel::kStride;
    if (list_->indirect[c.index].indexed)
        vkCmdDrawIndexedIndirect(vk_, indirect_, at, 1, sizeof(VkDrawIndexedIndirectCommand));
    else
        vkCmdDrawIndirect(vk_, indirect_, at, 1, sizeof(VkDrawIndirectCommand));
}

void CommandExecutor::execute(const cmd::Dispatch& c) {
    prepare(*c.scope, nullptr);
    bindGroups(*computePipeline_, VK_PIPELINE_BIND_POINT_COMPUTE);
    vkCmdDispatch(vk_, c.x, c.y, c.z);
}

void CommandExecutor::execute(const cmd::DispatchIndirect& c) {
    GPUDevice& device = resources_.device();
    resources_.useBuffer(*c.buffer, kCopyRead);
    resources_.flush();
    const IndirectKernel::Check check{c.buffer->vk(), c.offset, IndirectKernel::Dispatch,
                                      static_cast<uint32_t>(device.limits().maxComputeWorkgroupsPerDimension)};
    const VkBuffer checked = device.indirectKernel().record(vk_, {&check, 1});
    // The kernel's own pipeline and set are what is bound now.
    vkCmdBindPipeline(vk_, VK_PIPELINE_BIND_POINT_COMPUTE, computePipeline_->vk());
    boundLayout_ = nullptr;
    if (checked == VK_NULL_HANDLE) {
        device.error(ErrorFilter::Internal, "an indirect dispatch could not be checked, and is left out");
        return;
    }
    prepare(*c.scope, nullptr);
    bindGroups(*computePipeline_, VK_PIPELINE_BIND_POINT_COMPUTE);
    vkCmdDispatchIndirect(vk_, checked, 0);
}

void CommandExecutor::execute(const cmd::PushLabel& c) { render::beginGpuLabel(vk_, list_->labels[c.label].c_str()); }
void CommandExecutor::execute(const cmd::PopLabel&) { render::endGpuLabel(vk_); }

} // namespace bro::webgpu
