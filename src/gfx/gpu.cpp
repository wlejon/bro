#include "gfx/gpu.h"

#include "gfx/gpu_core.h"
#include "render/kernel_shader.h"
#include "render/vulkan_context.h"
#include "render/vulkan_descriptor_check.h"
#include "render/vulkan_util.h"
#include "util/log.h"

#include "draw.bk.src.h"
#include "filter.bk.src.h"
#include "smaller.bk.src.h"
#include "video.bk.src.h"

#include <cstring>
#include <utility>

namespace bro::gfx {

namespace {

constexpr uint32_t kSetsPerPool = 256;

VkPipelineColorBlendAttachmentState blendOf(GpuMix mix) {
    VkPipelineColorBlendAttachmentState b{};
    b.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    b.blendEnable = mix != GpuMix::Replace;
    auto by = [&b](VkBlendFactor s, VkBlendFactor d) {
        b.srcColorBlendFactor = b.srcAlphaBlendFactor = s;
        b.dstColorBlendFactor = b.dstAlphaBlendFactor = d;
    };
    switch (mix) {
        case GpuMix::Over: by(VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA); break;
        case GpuMix::Under: by(VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA, VK_BLEND_FACTOR_ONE); break;
        case GpuMix::Out: by(VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA); break;
        case GpuMix::Atop: by(VK_BLEND_FACTOR_DST_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA); break;
        case GpuMix::Xor: by(VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA); break;
        case GpuMix::Plus: by(VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ONE); break;
        case GpuMix::Screen: by(VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR); break;
        case GpuMix::Keep: by(VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_SRC_ALPHA); break;
        default: by(VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ZERO); break;
    }
    return b;
}

} // namespace

// ---- Setting up --------------------------------------------------------------------

bool GpuCore::init() {
    VkDevice device = vulkan->device();
    const struct { const char* text; const char* file; const char* entry; } sources[7] = {
        {kBkDrawSrc, "draw.bk", "draw_vert"},
        {kBkDrawSrc, "draw.bk", "draw_frag"},
        {kBkDrawSrc, "draw.bk", "mix_frag"},
        {kBkFilterSrc, "filter.bk", "filter_frag"},
        {kBkSmallerSrc, "smaller.bk", "smaller_frag"},
        {kBkVideoSrc, "video.bk", "video_frag"},
        {kBkSmallerSrc, "smaller.bk", "smaller_vert"},
    };
    for (int k = 0; k < 7; ++k) {
        std::string err;
        const render::KernelShader shader = render::compileKernelShader(sources[k].text, sources[k].file, sources[k].entry, &err);
        if (!shader) {
            LOG_ERROR("gfx: %s does not compile: %s", sources[k].file, err.c_str());
            return false;
        }
        VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        info.codeSize = shader.spirv.size() * sizeof(uint32_t);
        info.pCode = shader.spirv.data();
        if (vkCreateShaderModule(device, &info, nullptr, &stages[k]) != VK_SUCCESS) return false;
        entries[k] = shader.entry;
    }

    auto setLayout = [&](VkDescriptorType type, VkShaderStageFlags at, VkDescriptorSetLayout& out) {
        VkDescriptorSetLayoutBinding b[2]{};
        for (uint32_t k = 0; k < 2; ++k) b[k] = {k, type, 1, at, nullptr};
        VkDescriptorSetLayoutCreateInfo info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        info.bindingCount = 2;
        info.pBindings = b;
        return vkCreateDescriptorSetLayout(device, &info, nullptr, &out) == VK_SUCCESS;
    };
    if (!setLayout(VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, kStages, dataLayout) ||
        !setLayout(VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_SHADER_STAGE_FRAGMENT_BIT, imageLayout)) {
        return false;
    }
    const VkDescriptorSetLayout sets[2] = {dataLayout, imageLayout};
    const VkPushConstantRange push{kStages, 0, 4 * sizeof(float)};
    VkPipelineLayoutCreateInfo info{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    info.setLayoutCount = 2;
    info.pSetLayouts = sets;
    info.pushConstantRangeCount = 1;
    info.pPushConstantRanges = &push;
    if (vkCreatePipelineLayout(device, &info, nullptr, &layout) != VK_SUCCESS) return false;

    // Whether all of the GPU's memory can be written (a resizable BAR, or one
    // memory for both), not the 256 MB window that is short for it.
    const VkPhysicalDeviceMemoryProperties& mem = vulkan->memoryProperties();
    constexpr VkMemoryPropertyFlags kBoth =
        VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    for (uint32_t k = 0; k < mem.memoryTypeCount; ++k) {
        const VkMemoryType& t = mem.memoryTypes[k];
        if ((t.propertyFlags & kBoth) == kBoth && mem.memoryHeaps[t.heapIndex].size > (VkDeviceSize(512) << 20)) writesData = true;
    }

    std::lock_guard lock(mutex);
    const uint8_t clear[4] = {};
    none = make(1, 1, VK_FORMAT_R8G8B8A8_UNORM, 1, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
    Buffer from;
    if (!none || !buffer(from, 4, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                         VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) {
        return false;
    }
    std::memcpy(from.mapped, clear, 4);
    bufferBytes += size_t(from.size);
    uploads.push_back({.texture = none, .from = from});
    return pipeline(GpuStage::Draw, GpuMix::Over, VK_FORMAT_R8G8B8A8_UNORM) != VK_NULL_HANDLE;
}

void GpuCore::shutdown() {
    stopUploads();
    vulkan->queue().waitIdle();
    std::vector<std::shared_ptr<Texture>> gone;
    {
        std::lock_guard lock(mutex);
        for (Upload& u : uploads) {
            vulkan->destroyBuffer(u.from.buffer, u.from.alloc);
            gone.push_back(std::move(u.texture));
            gone.push_back(std::move(u.planes));
        }
        uploads.clear();
        for (Spare& s : spares) gone.push_back(std::move(s.texture));
        spares.clear();
        for (auto& [id, p] : pictures) gone.push_back(std::move(p.texture));
        pictures.clear();
        gone.push_back(std::move(none));
    }
    gone.clear();
    std::lock_guard lock(mutex);
    VkDevice device = vulkan->device();
    // What somebody still holds becomes a texture of nothing.
    for (Texture* t : live) {
        vkDestroyImageView(device, t->view_, nullptr);
        vulkan->destroyImage(t->image_, t->alloc_);
        t->image_ = VK_NULL_HANDLE;
        t->view_ = VK_NULL_HANDLE;
    }
    live.clear();
    vulkan->queue().waitIdle();
    collect();
    for (auto& s : slots) destroy(*s);
    slots.clear();
    for (auto& [key, p] : pipelines) vkDestroyPipeline(device, p, nullptr);
    pipelines.clear();
    for (VkShaderModule m : stages)
        if (m != VK_NULL_HANDLE) vkDestroyShaderModule(device, m, nullptr);
    if (layout != VK_NULL_HANDLE) vkDestroyPipelineLayout(device, layout, nullptr);
    for (VkDescriptorSetLayout l : {dataLayout, imageLayout})
        if (l != VK_NULL_HANDLE) vkDestroyDescriptorSetLayout(device, l, nullptr);
    vulkan = nullptr;
}

VkPipeline GpuCore::pipeline(GpuStage stage, GpuMix mix, VkFormat format) {
    VkPipeline& out = pipelines[{stage, mix, format}];
    if (out != VK_NULL_HANDLE) return out;
    VkPipelineShaderStageCreateInfo s[2]{};
    const int at[2] = {stage >= GpuStage::Smaller ? 6 : 0, 1 + int(stage)};
    for (int k = 0; k < 2; ++k) {
        s[k].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        s[k].stage = k ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_VERTEX_BIT;
        s[k].module = stages[at[k]];
        s[k].pName = entries[at[k]].c_str();
    }
    VkPipelineVertexInputStateCreateInfo input{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo viewport{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    viewport.viewportCount = viewport.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    raster.polygonMode = VK_POLYGON_MODE_FILL;
    raster.cullMode = VK_CULL_MODE_NONE;
    raster.lineWidth = 1;
    VkPipelineMultisampleStateCreateInfo samples{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    samples.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    const VkPipelineColorBlendAttachmentState one = blendOf(mix);
    VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    blend.attachmentCount = 1;
    blend.pAttachments = &one;
    const VkDynamicState states[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dynamic.dynamicStateCount = 2;
    dynamic.pDynamicStates = states;
    VkPipelineRenderingCreateInfo rendering{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    rendering.colorAttachmentCount = 1;
    rendering.pColorAttachmentFormats = &format;
    VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    info.pNext = &rendering;
    info.stageCount = 2;
    info.pStages = s;
    info.pVertexInputState = &input;
    info.pInputAssemblyState = &assembly;
    info.pViewportState = &viewport;
    info.pRasterizationState = &raster;
    info.pMultisampleState = &samples;
    info.pColorBlendState = &blend;
    info.pDynamicState = &dynamic;
    info.layout = layout;
    if (vkCreateGraphicsPipelines(vulkan->device(), vulkan->pipelineCache(), 1, &info, nullptr, &out) != VK_SUCCESS) {
        LOG_ERROR("gfx: no pipeline (stage %d, blend %d, format %d)", int(stage), int(mix), int(format));
        out = VK_NULL_HANDLE;
    }
    return out;
}

// ---- Submissions -------------------------------------------------------------------

void GpuCore::destroy(Slot& s) {
    vulkan->queue().waitSubmitted(s.ticket);
    for (const Buffer* b : {&s.data, &s.staging}) {
        if (b->buffer == VK_NULL_HANDLE) continue;
        bufferBytes -= size_t(b->size);
        vulkan->destroyBuffer(b->buffer, b->alloc);
    }
    VkDevice device = vulkan->device();
    for (VkDescriptorPool p : s.sets) vkDestroyDescriptorPool(device, p, nullptr);
    for (VkImageView v : s.views) vkDestroyImageView(device, v, nullptr);
    vkDestroyCommandPool(device, s.pool, nullptr);
}

std::unique_ptr<GpuCore::Slot> GpuCore::slot() {
    render::VulkanQueue& queue = vulkan->queue();
    std::unique_ptr<Slot> s;
    // The one used last, so that those made while the GPU was behind lie
    // unused and go (Gpu::collect).
    for (size_t k = slots.size(); k-- > 0;) {
        if (!queue.isComplete(slots[k]->ticket)) continue;
        s = std::move(slots[k]);
        slots.erase(slots.begin() + ptrdiff_t(k));
        break;
    }
    VkDevice device = vulkan->device();
    if (s) {
        queue.waitSubmitted(s->ticket);
        vkResetCommandPool(device, s->pool, 0);
        for (VkImageView v : s->views) vkDestroyImageView(device, v, nullptr);
        s->views.clear();
        for (VkDescriptorPool p : s->sets) vkResetDescriptorPool(device, p, 0);
        s->setPool = 0;
        s->setsLeft = s->sets.empty() ? 0 : kSetsPerPool;
    } else {
        s = std::make_unique<Slot>();
        VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        pool.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
        pool.queueFamilyIndex = uint32_t(vulkan->queueFamilies().graphicsFamily);
        if (vkCreateCommandPool(device, &pool, nullptr, &s->pool) != VK_SUCCESS) return nullptr;
        VkCommandBufferAllocateInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        info.commandPool = s->pool;
        info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        info.commandBufferCount = 1;
        if (vkAllocateCommandBuffers(device, &info, &s->cmd) != VK_SUCCESS) {
            vkDestroyCommandPool(device, s->pool, nullptr);
            return nullptr;
        }
    }
    s->used = Clock::now();
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(s->cmd, &begin);
    return s;
}

uint64_t GpuCore::submit(std::unique_ptr<Slot> s) {
    vkEndCommandBuffer(s->cmd);
    render::QueueSubmit batch;
    batch.commandBuffers.push_back(s->cmd);
    // The pictures this reads go before it, and those of another thread that
    // has not come to submit them yet.
    std::lock_guard lock(mutex);
    flushUploads();
    const uint64_t ticket = s->ticket = vulkan->queue().submit(batch);
    slots.push_back(std::move(s));
    return ticket;
}

VkDescriptorSet GpuCore::set(Slot& s, VkDescriptorSetLayout l) {
    VkDevice device = vulkan->device();
    if (s.setsLeft == 0) {
        if (!s.sets.empty()) ++s.setPool;
        if (s.setPool >= s.sets.size()) {
            const VkDescriptorPoolSize sizes[2] = {{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 2 * kSetsPerPool},
                                                   {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2 * kSetsPerPool}};
            VkDescriptorPoolCreateInfo info{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
            info.maxSets = kSetsPerPool;
            info.poolSizeCount = 2;
            info.pPoolSizes = sizes;
            VkDescriptorPool pool = VK_NULL_HANDLE;
            if (vkCreateDescriptorPool(device, &info, nullptr, &pool) != VK_SUCCESS) return VK_NULL_HANDLE;
            s.sets.push_back(pool);
        }
        s.setsLeft = kSetsPerPool;
    }
    --s.setsLeft;
    VkDescriptorSetAllocateInfo info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    info.descriptorPool = s.sets[s.setPool];
    info.descriptorSetCount = 1;
    info.pSetLayouts = &l;
    VkDescriptorSet out = VK_NULL_HANDLE;
    vkAllocateDescriptorSets(device, &info, &out);
    return out;
}

VkDescriptorSet GpuCore::images(Slot& s, VkImageView first, VkImageView second) {
    const VkDescriptorSet out = set(s, imageLayout);
    const VkDescriptorImageInfo infos[2] = {{VK_NULL_HANDLE, first, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
                                            {VK_NULL_HANDLE, second, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}};
    VkWriteDescriptorSet w[2]{};
    for (uint32_t k = 0; k < 2; ++k) {
        w[k].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        w[k].dstSet = out;
        w[k].dstBinding = k;
        w[k].descriptorCount = 1;
        w[k].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
        w[k].pImageInfo = &infos[k];
    }
    render::updateDescriptorSetsChecked(vulkan->device(), 2, w);
    return out;
}

// The records, then the words, where the shaders read them.
bool GpuCore::fill(Slot& s, const GpuFrame& frame, VkDeviceSize& wordsAt) {
    const VkDeviceSize align = std::max<VkDeviceSize>(vulkan->deviceProperties().limits.minStorageBufferOffsetAlignment, 16);
    const VkDeviceSize quads = frame.quads.size() * sizeof(GpuQuad), words = frame.words.size() * sizeof(uint32_t);
    wordsAt = (quads + align - 1) / align * align;
    const VkDeviceSize size = wordsAt + words;
    auto fit = [&](Buffer& b, VkBufferUsageFlags usage, VkMemoryPropertyFlags memory) {
        if (b.size >= size) return true;
        const VkDeviceSize old = b.size;
        if (b.buffer != VK_NULL_HANDLE) vulkan->destroyBuffer(b.buffer, b.alloc);   // the slot is done with it
        const bool ok = buffer(b, std::max<VkDeviceSize>(size + size / 2, 64 << 10), usage, memory);
        std::lock_guard lock(mutex);
        bufferBytes += size_t(b.size) - size_t(old);
        return ok;
    };
    constexpr VkMemoryPropertyFlags kHost = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    if (!fit(s.data, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | (writesData ? 0 : VK_BUFFER_USAGE_TRANSFER_DST_BIT),
             VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | (writesData ? kHost : 0)) ||
        (!writesData && !fit(s.staging, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, kHost))) {
        return false;
    }
    uint8_t* to = static_cast<uint8_t*>(writesData ? s.data.mapped : s.staging.mapped);
    std::memcpy(to, frame.quads.data(), quads);
    std::memcpy(to + wordsAt, frame.words.data(), words);
    if (!writesData) {
        const VkBufferCopy copy{0, 0, size};
        vkCmdCopyBuffer(s.cmd, s.staging.buffer, s.data.buffer, 1, &copy);
        render::cmdBufferBarrier(s.cmd, s.data.buffer, 0, VK_WHOLE_SIZE, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                 VK_ACCESS_TRANSFER_WRITE_BIT,
                                 VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                                 VK_ACCESS_SHADER_READ_BIT);
    }
    return true;
}

void GpuCore::record(Slot& s, const GpuFrame& frame) {
    VkDevice device = vulkan->device();
    VkCommandBuffer cmd = s.cmd;
    VkDeviceSize wordsAt = 0;
    if (!fill(s, frame, wordsAt)) return;

    const VkDescriptorSet data = set(s, dataLayout);
    const VkDescriptorBufferInfo buffers[2] = {{s.data.buffer, 0, frame.quads.size() * sizeof(GpuQuad)},
                                               {s.data.buffer, wordsAt, frame.words.size() * sizeof(uint32_t)}};
    VkWriteDescriptorSet writes[2]{};
    for (uint32_t k = 0; k < 2; ++k) {
        writes[k].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[k].dstSet = data;
        writes[k].dstBinding = k;
        writes[k].descriptorCount = 1;
        writes[k].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        writes[k].pBufferInfo = &buffers[k];
    }
    render::updateDescriptorSetsChecked(device, 2, writes);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &data, 0, nullptr);

    std::map<std::pair<VkImageView, VkImageView>, VkDescriptorSet> pairs;
    auto imagesOf = [&](const Texture* a, const Texture* b) {
        const VkImageView views[2] = {a && a->view() ? a->view() : none->view(), b && b->view() ? b->view() : none->view()};
        VkDescriptorSet& out = pairs[{views[0], views[1]}];
        if (out != VK_NULL_HANDLE) return out;
        out = images(s, views[0], views[1]);
        return out;
    };
    constexpr VkImageLayout kRead = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    constexpr VkImageLayout kDrawn = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    auto barrier = [cmd](const Texture& t, VkImageLayout from, VkImageLayout to, VkPipelineStageFlags src, VkAccessFlags wrote,
                         VkPipelineStageFlags dst, VkAccessFlags uses) {
        render::ImageBarrier b;
        b.image = t.image();
        b.oldLayout = from, b.newLayout = to;
        b.srcStages = src, b.srcAccess = wrote;
        b.dstStages = dst, b.dstAccess = uses;
        render::cmdImageBarrier(cmd, b);
    };
    constexpr VkPipelineStageFlags kShader = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    constexpr VkPipelineStageFlags kColor = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    constexpr VkPipelineStageFlags kCopy = VK_PIPELINE_STAGE_TRANSFER_BIT;
    // Whoever last used a texture of ours: these passes, a copy, or another
    // reader (a compute stage of the scene's among them).
    constexpr VkPipelineStageFlags kAny = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;

    for (const GpuPass& p : frame.passes) {
        if (p.to->image() == VK_NULL_HANDLE) continue;
        if (p.under && !p.copy.empty()) {
            barrier(*p.to, kRead, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, kAny, 0, kCopy, VK_ACCESS_TRANSFER_READ_BIT);
            barrier(*p.under, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, kAny, 0, kCopy,
                    VK_ACCESS_TRANSFER_WRITE_BIT);
            VkImageCopy copy{};
            copy.srcSubresource = copy.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            copy.srcOffset = {p.copy.left, p.copy.top, 0};
            copy.extent = {uint32_t(p.copy.width()), uint32_t(p.copy.height()), 1};
            vkCmdCopyImage(cmd, p.to->image(), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, p.under->image(),
                           VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
            barrier(*p.under, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, kRead, kCopy, VK_ACCESS_TRANSFER_WRITE_BIT, kShader,
                    VK_ACCESS_SHADER_READ_BIT);
            barrier(*p.to, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, kDrawn, kCopy, 0, kColor,
                    VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
        } else {
            barrier(*p.to, p.clear ? VK_IMAGE_LAYOUT_UNDEFINED : kRead, kDrawn, kAny, 0, kColor,
                    VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
        }
        VkRenderingAttachmentInfo color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        color.imageView = p.to->view();
        color.imageLayout = kDrawn;
        color.loadOp = p.clear ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
        color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        VkRenderingInfo rendering{VK_STRUCTURE_TYPE_RENDERING_INFO};
        rendering.renderArea = {{0, 0}, {uint32_t(p.width), uint32_t(p.height)}};
        rendering.layerCount = 1;
        rendering.colorAttachmentCount = 1;
        rendering.pColorAttachments = &color;
        vkCmdBeginRendering(cmd, &rendering);
        const VkViewport viewport{0, 0, float(p.width), float(p.height), 0, 1};
        vkCmdSetViewport(cmd, 0, 1, &viewport);
        vkCmdSetScissor(cmd, 0, 1, &rendering.renderArea);
        const float push[4] = {p.origin.x, p.origin.y, float(p.width), float(p.height)};
        vkCmdPushConstants(cmd, layout, kStages, 0, sizeof push, push);
        VkPipeline bound = VK_NULL_HANDLE;
        VkDescriptorSet read = VK_NULL_HANDLE;
        for (const GpuDraw& d : p.draws) {
            VkPipeline want;
            {
                std::lock_guard lock(mutex);
                want = pipeline(d.stage, d.mix, p.to->format());
            }
            if (want == VK_NULL_HANDLE) continue;
            if (want != bound) vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, bound = want);
            if (const VkDescriptorSet i = imagesOf(d.first, d.second); i != read) {
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 1, 1, &i, 0, nullptr);
                read = i;
            }
            vkCmdDraw(cmd, 6, d.count, 0, d.quad);
        }
        vkCmdEndRendering(cmd);
        barrier(*p.to, kDrawn, kRead, kColor, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, kAny, VK_ACCESS_SHADER_READ_BIT);
    }
}

// ---- Gpu ----------------------------------------------------------------------------

std::unique_ptr<Gpu> Gpu::make(render::VulkanContext& vulkan) {
    if (!vulkan.isValid()) return nullptr;
    std::unique_ptr<Gpu> out(new Gpu);
    out->core_ = std::make_shared<GpuCore>(vulkan);
    if (!out->core_->init()) {
        LOG_ERROR("gfx: this device cannot be drawn with");
        return nullptr;
    }
    out->core_->takeUploads();
    return out;
}

Gpu::~Gpu() {
    if (core_) core_->shutdown();
}

render::VulkanContext& Gpu::vulkan() const { return *core_->vulkan; }

TextureRef Gpu::target(int width, int height) {
    collect();
    std::shared_ptr<Texture> t;
    std::unique_ptr<GpuCore::Slot> s;
    {
        std::lock_guard lock(core_->mutex);
        t = core_->make(width, height, VK_FORMAT_R8G8B8A8_UNORM, 1,
                        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                            VK_IMAGE_USAGE_TRANSFER_DST_BIT);
        if (t) s = core_->slot();
    }
    if (!s) return nullptr;
    render::cmdTransitionImage(s->cmd, t->image(), render::colorRange(), VK_IMAGE_LAYOUT_UNDEFINED,
                               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    const VkClearColorValue clear{};
    const VkImageSubresourceRange all = render::colorRange();
    vkCmdClearColorImage(s->cmd, t->image(), VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &clear, 1, &all);
    render::cmdTransitionImage(s->cmd, t->image(), all, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                               VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    core_->submit(std::move(s));
    return t;
}

uint64_t Gpu::draw(std::span<const Part> parts) {
    collect();
    GpuFrame frame;
    frame.take = [this](VkFormat format, int w, int h) {
        std::lock_guard lock(core_->mutex);
        return core_->takeSpare(format, w, h);
    };
    frame.textureOf = [this, &frame](const Image& image, bool mipmaps) {
        TextureRef t = core_->textureOf(image, mipmaps);
        if (t) frame.keep.push_back(t);
        return t;
    };
    for (const Part& p : parts) frame.add(*p.list, p.to, p.only);
    if (frame.passes.empty()) return 0;
    std::unique_ptr<GpuCore::Slot> s;
    std::vector<TextureRef> chains;   // of what the targets held before
    {
        std::lock_guard lock(core_->mutex);
        for (const Part& p : parts)
            if (p.to && p.to->chain_) chains.push_back(std::exchange(p.to->chain_, nullptr));
        s = core_->slot();
    }
    if (!s) return 0;
    core_->record(*s, frame);
    return core_->submit(std::move(s));
}

uint64_t Gpu::write(const TextureRef& to, std::span<const Write> writes) {
    if (!to || to->image() == VK_NULL_HANDLE) return 0;
    collect();
    const IRect whole{0, 0, to->width(), to->height()};
    size_t bytes = 0;
    for (const Write& w : writes) {
        const IRect r = w.to.intersect(whole);
        if (!r.empty()) bytes += size_t(r.width()) * size_t(r.height()) * 4;
    }
    GpuCore::Buffer from;
    if (bytes == 0 || !core_->buffer(from, bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                                     VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) {
        return 0;
    }
    std::unique_ptr<GpuCore::Slot> s;
    TextureRef chain;   // of what it held before
    {
        std::lock_guard lock(core_->mutex);
        core_->bufferBytes += size_t(from.size);
        chain.swap(to->chain_);
        s = core_->slot();
    }
    uint64_t ticket = 0;
    if (s) {
        constexpr VkImageLayout kTo = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        const VkImageSubresourceRange all = render::colorRange();
        render::cmdTransitionImage(s->cmd, to->image(), all, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, kTo);
        uint8_t* p = static_cast<uint8_t*>(from.mapped);
        size_t at = 0;
        IRect written;   // since the last barrier
        for (const Write& w : writes) {
            const IRect r = w.to.intersect(whole);
            if (r.empty()) continue;
            const size_t row = size_t(r.width()) * 4;
            const uint8_t* rgba = w.rgba + size_t(r.top - w.to.top) * w.stride + size_t(r.left - w.to.left) * 4;
            for (int y = 0; y < r.height(); ++y) std::memcpy(p + at + size_t(y) * row, rgba + size_t(y) * w.stride, row);
            if (!written.intersect(r).empty()) {
                render::cmdTransitionImage(s->cmd, to->image(), all, kTo, kTo);
                written = {};
            }
            written = written.join(r);
            VkBufferImageCopy copy{};
            copy.bufferOffset = at;
            copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            copy.imageOffset = {r.left, r.top, 0};
            copy.imageExtent = {uint32_t(r.width()), uint32_t(r.height()), 1};
            vkCmdCopyBufferToImage(s->cmd, from.buffer, to->image(), kTo, 1, &copy);
            at += row * size_t(r.height());
        }
        render::cmdTransitionImage(s->cmd, to->image(), all, kTo, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        ticket = core_->submit(std::move(s));
    }
    std::lock_guard lock(core_->mutex);
    core_->retire(VK_NULL_HANDLE, VK_NULL_HANDLE, 0, from);
    return ticket;
}

TextureRef Gpu::copy(const Texture& from, const IRect& r) {
    const IRect b = r.intersect({0, 0, from.width(), from.height()});
    if (b.empty() || from.image() == VK_NULL_HANDLE) return nullptr;
    std::shared_ptr<Texture> t;
    std::unique_ptr<GpuCore::Slot> s;
    {
        std::lock_guard lock(core_->mutex);
        t = core_->make(b.width(), b.height(), from.format(), 1,
                        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                            VK_IMAGE_USAGE_TRANSFER_DST_BIT);
        if (t) s = core_->slot();
    }
    if (!s) return nullptr;
    const VkImageSubresourceRange all = render::colorRange();
    constexpr VkImageLayout kRead = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    render::cmdTransitionImage(s->cmd, from.image(), all, kRead, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    render::cmdTransitionImage(s->cmd, t->image(), all, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkImageCopy copy{};
    copy.srcSubresource = copy.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.srcOffset = {b.left, b.top, 0};
    copy.extent = {uint32_t(b.width()), uint32_t(b.height()), 1};
    vkCmdCopyImage(s->cmd, from.image(), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, t->image(), VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                   1, &copy);
    render::cmdTransitionImage(s->cmd, from.image(), all, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, kRead);
    render::cmdTransitionImage(s->cmd, t->image(), all, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, kRead);
    core_->submit(std::move(s));
    return t;
}

bool Gpu::read(const Texture& from, const IRect& r, uint8_t* rgba, size_t stride) {
    if (r.empty() || !IRect{0, 0, from.width(), from.height()}.contains(r) || from.image() == VK_NULL_HANDLE ||
        from.format() != VK_FORMAT_R8G8B8A8_UNORM) {
        return false;
    }
    const size_t row = size_t(r.width()) * 4;
    GpuCore::Buffer to;
    constexpr VkMemoryPropertyFlags kHost = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    // From memory the CPU caches: reading any other is many times slower.
    if (!core_->buffer(to, row * size_t(r.height()), VK_BUFFER_USAGE_TRANSFER_DST_BIT, kHost | VK_MEMORY_PROPERTY_HOST_CACHED_BIT) &&
        !core_->buffer(to, row * size_t(r.height()), VK_BUFFER_USAGE_TRANSFER_DST_BIT, kHost)) {
        return false;
    }
    std::unique_ptr<GpuCore::Slot> s;
    {
        std::lock_guard lock(core_->mutex);
        s = core_->slot();
    }
    bool ok = false;
    if (s) {
        const VkImageSubresourceRange all = render::colorRange();
        render::cmdTransitionImage(s->cmd, from.image(), all, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                                   VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        VkBufferImageCopy copy{};
        copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy.imageOffset = {r.left, r.top, 0};
        copy.imageExtent = {uint32_t(r.width()), uint32_t(r.height()), 1};
        vkCmdCopyImageToBuffer(s->cmd, from.image(), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, to.buffer, 1, &copy);
        render::cmdTransitionImage(s->cmd, from.image(), all, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                   VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        render::cmdBufferBarrier(s->cmd, to.buffer, 0, VK_WHOLE_SIZE, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                                 VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
        ok = core_->vulkan->queue().wait(core_->submit(std::move(s)));
        const uint8_t* p = static_cast<const uint8_t*>(to.mapped);
        for (int y = 0; ok && y < r.height(); ++y) std::memcpy(rgba + size_t(y) * stride, p + size_t(y) * row, row);
    }
    core_->vulkan->destroyBuffer(to.buffer, to.alloc);
    return ok;
}

} // namespace bro::gfx
