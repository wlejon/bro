// The WebGL context's command stream: one open command buffer from the
// context's WebGLVkStream that every GPU operation is recorded into in API
// order, submitted (never waited on) at flushes, and the upload / layout /
// deferred-release helpers the API entry points build on.

#include "webgl/vulkan/webgl_vk_context.h"
#include "render/vulkan_util.h"
#include "util/log.h"

#include <algorithm>
#include <bit>
#include <cstring>

namespace bro::webgl::vk {

VkCommandBuffer WebGLVkContext::commands() {
    return stream_.commands();
}

VkCommandBuffer WebGLVkContext::transferCommands() {
    endRendering();
    return commands();
}

void WebGLVkContext::flushCommands() {
    endRendering();
    stream_.submit();
    queriesSubmitted();
    bufferWritesSubmitted();
}

void WebGLVkContext::flushIfOverBudget() {
    if (stream_.wantsSubmit()) flushCommands();
}

bool WebGLVkContext::waitForCommands() {
    flushCommands();
    return context_.queue().wait(stream_.lastTicket());
}

render::UploadSlice WebGLVkContext::stage(const void* data, VkDeviceSize size, VkDeviceSize alignment) {
    render::UploadSlice slice = stream_.allocUpload(size, alignment);
    if (!slice) {
        LOG_ERROR("WebGLVkContext: out of upload memory (%llu bytes)", static_cast<unsigned long long>(size));
        setSyntheticError(GL_OUT_OF_MEMORY);
        return slice;
    }
    if (data) std::memcpy(slice.mapped, data, static_cast<size_t>(size));
    else std::memset(slice.mapped, 0, static_cast<size_t>(size));
    return slice;
}

void WebGLVkContext::uploadToBuffer(VkBufferResource& res, VkDeviceSize offset, const void* data,
                                    VkDeviceSize size) {
    ++res.version;
    if (!res.isValid() || size == 0) return;
    flushIfOverBudget();
    render::UploadSlice staging = stage(data, size, 4);
    if (!staging) return;
    VkCommandBuffer cmd = transferCommands();
    render::cmdBufferBarrier(cmd, res.buffer, offset, size,
                             kBufferReadStages, VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT,
                             VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
    VkBufferCopy region{staging.offset, offset, size};
    vkCmdCopyBuffer(cmd, staging.buffer, res.buffer, 1, &region);
    render::cmdBufferBarrier(cmd, res.buffer, offset, size,
                             VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                             kBufferReadStages, kBufferReadAccess);
}

void WebGLVkContext::transitionTexture(VkCommandBuffer cmd, VkTextureResource& tex, VkImageLayout layout) {
    transitionTextureRange(cmd, tex, 0, tex.mipLevels, 0, tex.arrayLayers, layout);
}

// One barrier per run of layers sharing a layout, all in one call; a range
// in one layout throughout (the usual case) is one barrier.
void WebGLVkContext::transitionTextureRange(VkCommandBuffer cmd, VkTextureResource& tex, uint32_t level,
                                            uint32_t levelCount, uint32_t layer, uint32_t layerCount,
                                            VkImageLayout layout) {
    if (!tex.isValid() || levelCount == 0 || layerCount == 0) return;
    const VkImageAspectFlags aspect = render::imageAspectFor(tex.format);
    const uint32_t layers = tex.arrayLayers;
    auto at = [&](uint32_t l, uint32_t i) -> VkImageLayout& { return tex.layouts[static_cast<size_t>(l) * layers + i]; };

    std::vector<VkImageMemoryBarrier> barriers;
    VkPipelineStageFlags srcStages = 0, dstStages = 0;
    auto barrier = [&](VkImageLayout old, uint32_t l, uint32_t lc, uint32_t i, uint32_t ic) {
        if (old == layout) return;
        const render::LayoutUsage src = render::layoutUsage(old, /*asSource=*/true);
        const render::LayoutUsage dst = render::layoutUsage(layout, /*asSource=*/false);
        srcStages |= src.stages;
        dstStages |= dst.stages;
        VkImageMemoryBarrier b{};
        b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        b.srcAccessMask = src.access;
        b.dstAccessMask = dst.access;
        b.oldLayout = old;
        b.newLayout = layout;
        b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = tex.image;
        b.subresourceRange = {aspect, l, lc, i, ic};
        barriers.push_back(b);
    };

    const VkImageLayout first = at(level, layer);
    bool uniform = true;
    for (uint32_t l = level; uniform && l < level + levelCount; ++l)
        for (uint32_t i = layer; i < layer + layerCount; ++i)
            if (at(l, i) != first) {
                uniform = false;
                break;
            }
    if (uniform) {
        barrier(first, level, levelCount, layer, layerCount);
    } else {
        for (uint32_t l = level; l < level + levelCount; ++l) {
            for (uint32_t i = layer; i < layer + layerCount;) {
                const VkImageLayout old = at(l, i);
                uint32_t j = i + 1;
                while (j < layer + layerCount && at(l, j) == old) ++j;
                barrier(old, l, 1, i, j - i);
                i = j;
            }
        }
    }
    for (uint32_t l = level; l < level + levelCount; ++l)
        for (uint32_t i = layer; i < layer + layerCount; ++i) at(l, i) = layout;
    if (cmd != stream_.prePassCmdHandle()) {
        tex.lastSegmentSerial_ = stream_.segmentSerial();
    }
    if (!barriers.empty())
        vkCmdPipelineBarrier(cmd, srcStages, dstStages, 0, 0, nullptr, 0, nullptr,
                             static_cast<uint32_t>(barriers.size()), barriers.data());
}

void WebGLVkContext::releaseBuffer(VkBufferResource& res) {
    bindingsChanged();  // a descriptor may name it
    if (res.buffer != VK_NULL_HANDLE || res.allocId != 0) {
        render::VulkanContext* ctx = &context_;
        VkBuffer buffer = res.buffer;
        uint64_t allocId = res.allocId;
        stream_.defer([ctx, buffer, allocId] { ctx->destroyBuffer(buffer, allocId); });
    }
    if (res.download.buffer != VK_NULL_HANDLE) {
        render::VulkanContext* ctx = &context_;
        VkBuffer buffer = res.download.buffer;
        uint64_t allocId = res.download.allocId;
        stream_.defer([ctx, buffer, allocId] { ctx->destroyBuffer(buffer, allocId); });
    }
    res.download = BufferDownload{};
    res.deviceNewer = false;
    res.dirtyBegin = res.dirtyEnd = 0;
    res.buffer = VK_NULL_HANDLE;
    res.memory = VK_NULL_HANDLE;
    res.allocId = 0;
    res.offset = 0;
}

void WebGLVkContext::releaseTexture(VkTextureResource& tex) {
    bindingsChanged();  // a descriptor may name its views
    for (auto& [level, stray] : tex.strays) releaseTexture(*stray);
    strayLevels_ -= tex.strays.size();
    tex.strays.clear();
    render::VulkanContext* ctx = &context_;
    VkDevice dev = context_.device();
    VkImage image = tex.image;
    std::vector<VkImageView> views;
    for (const auto& [key, v] : tex.sampledViews) views.push_back(v);
    for (const auto& [key, v] : tex.attachmentViews) views.push_back(v);
    uint64_t allocId = tex.allocId;
    if (image != VK_NULL_HANDLE || !views.empty()) {
        stream_.defer([ctx, dev, image, views = std::move(views), allocId] {
            for (VkImageView v : views) vkDestroyImageView(dev, v, nullptr);
            if (image != VK_NULL_HANDLE) ctx->destroyImage(image, allocId);
        });
    }
    tex.image = VK_NULL_HANDLE;
    tex.memory = VK_NULL_HANDLE;
    tex.sampledViews.clear();
    tex.attachmentViews.clear();
    tex.layouts.clear();
    tex.allocId = 0;
    tex.offset = 0;
}

void* WebGLVkContext::readbackMemory(VkDeviceSize size) {
    if (readback_.buffer != VK_NULL_HANDLE && readback_.size >= size) return readback_.mapped;
    if (readback_.buffer != VK_NULL_HANDLE) {
        render::VulkanContext* ctx = &context_;
        Readback dead = readback_;
        stream_.defer([ctx, dead] { ctx->destroyBuffer(dead.buffer, dead.allocId); });
        readback_ = Readback{};
    }
    if (!createHostReadable(size, readback_.buffer, readback_.memory, readback_.offset, readback_.allocId,
                            readback_.mapped)) {
        readback_ = Readback{};
        return nullptr;
    }
    readback_.size = size;
    return readback_.mapped;
}

bool WebGLVkContext::createHostReadable(VkDeviceSize size, VkBuffer& buffer, VkDeviceMemory& memory,
                                        VkDeviceSize& offset, uint64_t& allocId, void*& mapped) {
    // Cached memory makes the CPU read fast; coherent keeps it simple.
    for (VkMemoryPropertyFlags flags : {VkMemoryPropertyFlags(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                                              VK_MEMORY_PROPERTY_HOST_COHERENT_BIT |
                                                              VK_MEMORY_PROPERTY_HOST_CACHED_BIT),
                                        VkMemoryPropertyFlags(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                                              VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)}) {
        buffer = VK_NULL_HANDLE;
        allocId = 0;
        mapped = nullptr;
        if (render::findMemoryType(context_.memoryProperties(), ~0u, flags) &&
            context_.createBuffer(size, VK_BUFFER_USAGE_TRANSFER_DST_BIT, flags, buffer, memory, offset, allocId,
                                  mapped) &&
            mapped)
            return true;
        if (buffer != VK_NULL_HANDLE) context_.destroyBuffer(buffer, allocId);
    }
    buffer = VK_NULL_HANDLE;
    allocId = 0;
    mapped = nullptr;
    LOG_ERROR("WebGLVkContext: failed to allocate %llu bytes of readback memory",
              static_cast<unsigned long long>(size));
    setSyntheticError(GL_OUT_OF_MEMORY);
    return false;
}

// Open a pass over the draw framebuffer: its attachments move to attachment
// layout and load what they hold. Nothing opens (and the GL error is set)
// when the framebuffer is incomplete.
void WebGLVkContext::beginRendering() {
    if (inRenderPass_) return;
    VkCommandBuffer cmd = commands();
    if (cmd == VK_NULL_HANDLE) return;
    RenderTarget target;
    if (!drawTarget(target) || target.extent.width == 0 || target.extent.height == 0) return;

    auto attachment = [&](const Surface& s, VkImageLayout layout) {
        VkRenderingAttachmentInfo info{};
        info.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
        if (!s) return info;
        transitionSurface(cmd, s, layout);
        info.imageView = s.view;
        info.imageLayout = layout;
        info.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        info.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        return info;
    };
    std::array<VkRenderingAttachmentInfo, 8> colors{};
    for (uint32_t i = 0; i < target.colorCount; ++i)
        colors[i] = attachment(target.color[i], VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    const VkRenderingAttachmentInfo depth =
        attachment(target.depth, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
    const VkRenderingAttachmentInfo stencil =
        attachment(target.stencil, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);

    VkRenderingInfo info{};
    info.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
    info.renderArea.extent = target.extent;
    info.layerCount = 1;
    info.colorAttachmentCount = target.colorCount;
    info.pColorAttachments = colors.data();
    info.pDepthAttachment = target.depth ? &depth : nullptr;
    info.pStencilAttachment = target.stencil ? &stencil : nullptr;
    prepareOcclusionSlot(cmd);
    vkCmdBeginRendering(cmd, &info);
    beginOcclusionSlot(cmd);
    pass_ = target;
    inRenderPass_ = true;
    // A new command buffer state (nothing bound or set), and a pass the
    // pipeline key and the feedback-loop check read.
    resetPassBindingState();
    pipelineStateChanged();
    bindingsChanged();
}

void WebGLVkContext::endRendering() {
    if (!inRenderPass_) return;
    VkCommandBuffer cmd = stream_.commands();
    endOcclusionSlot(cmd);
    vkCmdEndRendering(cmd);
    inRenderPass_ = false;
    resetPassBindingState();

    // What the pass wrote is visible to whatever reads or writes the images
    // next — another pass over them, a copy, or sampling.
    render::cmdMemoryBarrier(
        cmd,
        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
            VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
        VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
            VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
            VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
            VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT |
            VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT);

    // Textures go back to sampleable between passes.
    auto release = [&](const Surface& s) {
        if (s.source == Surface::Source::Texture)
            transitionSurface(cmd, s, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    };
    for (uint32_t i = 0; i < pass_.colorCount; ++i) release(pass_.color[i]);
    release(pass_.depth);
    release(pass_.stencil);
    pass_ = RenderTarget{};
    pipelineStateChanged();
    bindingsChanged();
}

// ---------------------------------------------------------------------------
// What the open pass has bound (PassBindings, webgl_vk_context_state.h)
// ---------------------------------------------------------------------------

void PassBindings::setViewport(VkCommandBuffer cmd, float x, float y, float width, float height, float minDepth,
                               float maxDepth) {
    // Compared field by field, as bits, against the values in registers: a
    // VkViewport the caller had just stored and this read back as wider words
    // stalls on the store-to-load forwarding every draw.
    auto same = [](float a, float b) { return std::bit_cast<uint32_t>(a) == std::bit_cast<uint32_t>(b); };
    if ((dynamicSet & kViewport) && same(viewport.x, x) && same(viewport.y, y) && same(viewport.width, width) &&
        same(viewport.height, height) && same(viewport.minDepth, minDepth) && same(viewport.maxDepth, maxDepth))
        return;
    viewport = {x, y, width, height, minDepth, maxDepth};
    vkCmdSetViewport(cmd, 0, 1, &viewport);
    dynamicSet |= kViewport;
}

void PassBindings::setScissor(VkCommandBuffer cmd, const VkRect2D& sc) {
    if ((dynamicSet & kScissor) && std::memcmp(&scissor, &sc, sizeof(sc)) == 0) return;
    vkCmdSetScissor(cmd, 0, 1, &sc);
    scissor = sc;
    dynamicSet |= kScissor;
}

void PassBindings::setDepthBias(VkCommandBuffer cmd, float constant, float slope, float clamp) {
    if ((dynamicSet & kDepthBias) && std::memcmp(&depthBiasConstant, &constant, 4) == 0 &&
        std::memcmp(&depthBiasSlope, &slope, 4) == 0 && std::memcmp(&depthBiasClamp, &clamp, 4) == 0)
        return;
    vkCmdSetDepthBias(cmd, constant, clamp, slope);
    depthBiasConstant = constant;
    depthBiasSlope = slope;
    depthBiasClamp = clamp;
    dynamicSet |= kDepthBias;
}

void PassBindings::setBlendConstants(VkCommandBuffer cmd, const float c[4]) {
    if ((dynamicSet & kBlendConstants) && std::memcmp(blendConstants, c, sizeof(blendConstants)) == 0) return;
    vkCmdSetBlendConstants(cmd, c);
    std::memcpy(blendConstants, c, sizeof(blendConstants));
    dynamicSet |= kBlendConstants;
}

void PassBindings::setLineWidth(VkCommandBuffer cmd, float width) {
    if ((dynamicSet & kLineWidth) && std::memcmp(&lineWidth, &width, 4) == 0) return;
    vkCmdSetLineWidth(cmd, width);
    lineWidth = width;
    dynamicSet |= kLineWidth;
}

void PassBindings::bindVertexBuffers(VkCommandBuffer cmd, uint32_t count, const VkBuffer* buffers,
                                     const VkDeviceSize* offsets) {
    uint32_t first = count, last = 0;
    for (uint32_t i = 0; i < count; ++i) {
        if (i < vertexBufferCount && vertexBuffers[i] == buffers[i] && vertexOffsets[i] == offsets[i]) continue;
        first = std::min(first, i);
        last = i;
    }
    if (first < count) {
        vkCmdBindVertexBuffers(cmd, first, last - first + 1, buffers + first, offsets + first);
        for (uint32_t i = first; i <= last; ++i) {
            vertexBuffers[i] = buffers[i];
            vertexOffsets[i] = offsets[i];
        }
    }
    // Bindings past `count` keep what they had: count only grows.
    vertexBufferCount = std::max(vertexBufferCount, count);
}

void PassBindings::bindIndexBuffer(VkCommandBuffer cmd, VkBuffer buffer, VkDeviceSize offset, VkIndexType type) {
    if (indexBuffer == buffer && indexOffset == offset && indexType == type) return;
    vkCmdBindIndexBuffer(cmd, buffer, offset, type);
    indexBuffer = buffer;
    indexOffset = offset;
    indexType = type;
}

} // namespace bro::webgl::vk
