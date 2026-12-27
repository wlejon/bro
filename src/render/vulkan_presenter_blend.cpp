// VulkanPresenter's blended layers: each GPU image over what is below it, and
// the CPU layer above each over that, drawn from per-frame-slot textures as
// premultiplied-alpha textured triangles under dynamic rendering.

#include "render/vulkan_presenter.h"
#include "render/kernel_shader.h"
#include "render/pixel_convert.h"
#include "render/vulkan_util.h"
#include "render/vulkan_descriptor_check.h"
#include "util/log.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iterator>

namespace bro::render {

namespace {

// present.bk's PresentPush: the draw's transfer, the part of the layer drawn
// and the rounded corners it is cut to. As large as push constants may be
// everywhere.
struct OverlayPush {
    int32_t transfer;
    float alpha;
    int32_t roundCount;
    int32_t pad;
    float uvRect[4];
    RoundedClip rounds[LayerQuad::kRounds];
};
static_assert(sizeof(OverlayPush) == 128);

} // namespace

bool VulkanPresenter::initBlendResources() {
    VkDevice device = context_.device();

    VkSamplerCreateInfo samplerInfo{};
    samplerInfo.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    samplerInfo.magFilter = VK_FILTER_NEAREST;  // drawn 1:1
    samplerInfo.minFilter = VK_FILTER_NEAREST;
    samplerInfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    samplerInfo.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    samplerInfo.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    samplerInfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    blendSampler_ = context_.sampler(samplerInfo);
    if (blendSampler_ == VK_NULL_HANDLE) {
        LOG_ERROR("VulkanPresenter: Failed to create blend sampler");
        return false;
    }
    samplerInfo.magFilter = VK_FILTER_LINEAR;  // an image drawn at another size
    samplerInfo.minFilter = VK_FILTER_LINEAR;
    blendSamplerLinear_ = context_.sampler(samplerInfo);
    if (blendSamplerLinear_ == VK_NULL_HANDLE) {
        LOG_ERROR("VulkanPresenter: Failed to create blend sampler");
        return false;
    }

    VkDescriptorSetLayoutBinding binding{};
    binding.binding = 0;
    binding.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    binding.descriptorCount = 1;
    binding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    VkDescriptorSetLayoutCreateInfo layoutInfo{};
    layoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    layoutInfo.bindingCount = 1;
    layoutInfo.pBindings = &binding;
    if (vkCreateDescriptorSetLayout(device, &layoutInfo, nullptr, &blendSetLayout_) != VK_SUCCESS) {
        LOG_ERROR("VulkanPresenter: Failed to create blend descriptor set layout");
        return false;
    }

    const VkPushConstantRange push{VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(OverlayPush)};
    VkPipelineLayoutCreateInfo pipeLayoutInfo{};
    pipeLayoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    pipeLayoutInfo.setLayoutCount = 1;
    pipeLayoutInfo.pSetLayouts = &blendSetLayout_;
    pipeLayoutInfo.pushConstantRangeCount = 1;
    pipeLayoutInfo.pPushConstantRanges = &push;
    if (vkCreatePipelineLayout(device, &pipeLayoutInfo, nullptr, &blendPipelineLayout_) != VK_SUCCESS) {
        LOG_ERROR("VulkanPresenter: Failed to create blend pipeline layout");
        return false;
    }
    return true;
}

void VulkanPresenter::destroyBlendResources() {
    VkDevice device = context_.device();
    for (auto& [format, pipeline] : blendPipelines_) vkDestroyPipeline(device, pipeline, nullptr);
    blendPipelines_.clear();
    for (auto& slot : aboveTex_)
        for (auto& tex : slot) destroyImageNow(tex);
    for (auto& slot : imageTex_)
        for (auto& tex : slot) destroyImageNow(tex);
    if (blendPipelineLayout_ != VK_NULL_HANDLE) vkDestroyPipelineLayout(device, blendPipelineLayout_, nullptr);
    if (blendSetLayout_ != VK_NULL_HANDLE) vkDestroyDescriptorSetLayout(device, blendSetLayout_, nullptr);
    blendPipelineLayout_ = VK_NULL_HANDLE;
    blendSetLayout_ = VK_NULL_HANDLE;
    blendSampler_ = VK_NULL_HANDLE;
    blendSamplerLinear_ = VK_NULL_HANDLE;
}

VkPipeline VulkanPresenter::blendPipeline(VkFormat targetFormat) {
    auto it = blendPipelines_.find(targetFormat);
    if (it != blendPipelines_.end()) return it->second;
    VkPipeline pipeline = createPresentPipeline(targetFormat, "present_overlay_frag", blendPipelineLayout_, true);
    if (pipeline != VK_NULL_HANDLE) blendPipelines_[targetFormat] = pipeline;
    return pipeline;
}

// A full-screen-triangle pipeline of present.bk's onto `targetFormat`: the
// fragment stage `frag`, premultiplied blending or none.
VkPipeline VulkanPresenter::createPresentPipeline(VkFormat targetFormat, const char* frag, VkPipelineLayout layout,
                                                  bool blended) {
    VkDevice device = context_.device();
    VkShaderModule modules[2] = {VK_NULL_HANDLE, VK_NULL_HANDLE};
    // shaders/present.bk, compiled by brokernel.
    std::string err;
    const KernelShader shaders[2] = {renderKernelShader(RenderKernelSource::Present, "present_quad_vert", &err),
                                     renderKernelShader(RenderKernelSource::Present, frag, &err)};
    if (!shaders[0] || !shaders[1]) {
        LOG_ERROR("VulkanPresenter: present.bk does not compile: %s", err.c_str());
        return VK_NULL_HANDLE;
    }
    for (int i = 0; i < 2; ++i) {
        VkShaderModuleCreateInfo info{};
        info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
        info.codeSize = shaders[i].spirv.size() * sizeof(uint32_t);
        info.pCode = shaders[i].spirv.data();
        if (vkCreateShaderModule(device, &info, nullptr, &modules[i]) != VK_SUCCESS) {
            LOG_ERROR("VulkanPresenter: Failed to create blend shader module");
            if (modules[0]) vkDestroyShaderModule(device, modules[0], nullptr);
            return VK_NULL_HANDLE;
        }
    }

    VkPipelineShaderStageCreateInfo stages[2]{};
    for (int i = 0; i < 2; ++i) {
        stages[i].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[i].stage = i == 0 ? VK_SHADER_STAGE_VERTEX_BIT : VK_SHADER_STAGE_FRAGMENT_BIT;
        stages[i].module = modules[i];
        stages[i].pName = shaders[i].entry.c_str();
    }

    VkPipelineVertexInputStateCreateInfo vertexInput{};
    vertexInput.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    VkPipelineInputAssemblyStateCreateInfo inputAssembly{};
    inputAssembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    inputAssembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo viewportState{};
    viewportState.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    viewportState.viewportCount = 1;
    viewportState.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo raster{};
    raster.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    raster.polygonMode = VK_POLYGON_MODE_FILL;
    raster.lineWidth = 1.0f;
    raster.cullMode = VK_CULL_MODE_NONE;
    VkPipelineMultisampleStateCreateInfo multisample{};
    multisample.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

    VkPipelineColorBlendAttachmentState blend{};
    blend.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                           VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    blend.blendEnable = blended ? VK_TRUE : VK_FALSE;
    blend.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;  // premultiplied
    blend.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    blend.colorBlendOp = VK_BLEND_OP_ADD;
    blend.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    blend.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    blend.alphaBlendOp = VK_BLEND_OP_ADD;
    VkPipelineColorBlendStateCreateInfo colorBlend{};
    colorBlend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    colorBlend.attachmentCount = 1;
    colorBlend.pAttachments = &blend;

    const VkDynamicState dynamicStates[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynamic{};
    dynamic.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dynamic.dynamicStateCount = 2;
    dynamic.pDynamicStates = dynamicStates;

    VkPipelineRenderingCreateInfo rendering{};
    rendering.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
    rendering.colorAttachmentCount = 1;
    rendering.pColorAttachmentFormats = &targetFormat;

    VkGraphicsPipelineCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    info.pNext = &rendering;
    info.stageCount = 2;
    info.pStages = stages;
    info.pVertexInputState = &vertexInput;
    info.pInputAssemblyState = &inputAssembly;
    info.pViewportState = &viewportState;
    info.pRasterizationState = &raster;
    info.pMultisampleState = &multisample;
    info.pColorBlendState = &colorBlend;
    info.pDynamicState = &dynamic;
    info.layout = layout;

    VkPipeline pipeline = VK_NULL_HANDLE;
    VkResult res = vkCreateGraphicsPipelines(device, context_.pipelineCache(), 1, &info, nullptr, &pipeline);
    vkDestroyShaderModule(device, modules[0], nullptr);
    vkDestroyShaderModule(device, modules[1], nullptr);
    if (res != VK_SUCCESS) {
        LOG_ERROR("VulkanPresenter: Failed to create the %s pipeline (%d)", frag, res);
        return VK_NULL_HANDLE;
    }
    return pipeline;
}

// This slot's texture `index` from `ring`, at the given size and format. A
// second use in one frame (a second present) must not overwrite the first's
// texture before the GPU has read it, so it gets a fresh one (the old one is
// retired).
VulkanPresenter::Image* VulkanPresenter::slotTexture(TextureRing& ring, size_t index, uint32_t width,
                                                     uint32_t height, VkFormat format) {
    auto& frames = context_.frames();
    std::vector<Image>& slot = ring[frames.frameIndex()];
    if (slot.size() <= index) slot.resize(index + 1);
    Image& tex = slot[index];
    if (tex.lastUseSerial == frames.frameSerial()) retireImage(tex);
    constexpr VkImageUsageFlags kUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    if (!ensureImage(tex, width, height, format, kUsage)) return nullptr;
    tex.lastUseSerial = frames.frameSerial();
    return &tex;
}

bool VulkanPresenter::describeTexture(VkImageView view, VkSampler sampler, BlendDraw& out) {
    out.set = context_.frames().allocDescriptorSet(blendSetLayout_);
    if (out.set == VK_NULL_HANDLE) return false;
    VkDescriptorImageInfo imageInfo{sampler, view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet write{};
    write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    write.dstSet = out.set;
    write.dstBinding = 0;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    write.pImageInfo = &imageInfo;
    updateDescriptorSetsChecked(context_.device(), 1, &write);
    return true;
}

namespace {

// `r` cut to the target; empty when they do not meet.
VkRect2D clampToTarget(int64_t x0, int64_t y0, int64_t x1, int64_t y1, uint32_t targetW, uint32_t targetH) {
    x0 = std::clamp<int64_t>(x0, 0, targetW);
    y0 = std::clamp<int64_t>(y0, 0, targetH);
    x1 = std::clamp<int64_t>(x1, x0, targetW);
    y1 = std::clamp<int64_t>(y1, y0, targetH);
    return {{static_cast<int32_t>(x0), static_cast<int32_t>(y0)},
            {static_cast<uint32_t>(x1 - x0), static_cast<uint32_t>(y1 - y0)}};
}

} // namespace

// The CPU layer into this slot's texture, in its own byte order (a BGRA
// texture samples as RGBA, so there is no swizzle), drawn 1:1 at the top-left.
bool VulkanPresenter::uploadLayerTexture(VkCommandBuffer cmd, const PresentPixels& layer, size_t index,
                                         const Target& target, BlendDraw& out) {
    const VkFormat format = layer.bgra ? VK_FORMAT_B8G8R8A8_UNORM : VK_FORMAT_R8G8B8A8_UNORM;
    Image* tex = slotTexture(aboveTex_, index, layer.width, layer.height, format);
    UploadSlice staging = context_.frames().allocUpload(static_cast<VkDeviceSize>(layer.width) * layer.height * 4);
    if (!tex || !staging || !describeTexture(tex->view, blendSampler_, out)) return false;
    out.dst = {0.0f, 0.0f, static_cast<float>(layer.width), static_cast<float>(layer.height), 0.0f, 1.0f};
    out.scissor = clampToTarget(0, 0, layer.width, layer.height, target.width, target.height);
    out.transfer = transferOnto(false, target);  // CPU layers are sRGB

    copyPixels32(staging.mapped, static_cast<size_t>(layer.width) * 4, layer.pixels,
                 layer.stride ? layer.stride : static_cast<size_t>(layer.width) * 4,
                 layer.width, layer.height, /*swapRB=*/false);
    cmdTransitionImage(cmd, tex->image, colorRange(), VK_IMAGE_LAYOUT_UNDEFINED,
                       VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkBufferImageCopy region{};
    region.bufferOffset = staging.offset;
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {layer.width, layer.height, 1};
    vkCmdCopyBufferToImage(cmd, staging.buffer, tex->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    cmdTransitionImage(cmd, tex->image, colorRange(), VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                       VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    return true;
}

namespace {

// Where `image` lands on the target: its destination rectangle, and the
// scissor that cuts it to its clip and the target.
void placeImage(const PresentImage& image, uint32_t targetW, uint32_t targetH, VkViewport& dst,
                VkRect2D& scissor) {
    dst = {image.dstX, image.dstY, image.dstW, image.dstH, 0.0f, 1.0f};
    int64_t x0 = static_cast<int64_t>(std::floor(image.dstX));
    int64_t y0 = static_cast<int64_t>(std::floor(image.dstY));
    int64_t x1 = static_cast<int64_t>(std::ceil(image.dstX + image.dstW));
    int64_t y1 = static_cast<int64_t>(std::ceil(image.dstY + image.dstH));
    if (image.clipped) {
        x0 = std::max<int64_t>(x0, image.clip.offset.x);
        y0 = std::max<int64_t>(y0, image.clip.offset.y);
        x1 = std::min<int64_t>(x1, int64_t{image.clip.offset.x} + image.clip.extent.width);
        y1 = std::min<int64_t>(y1, int64_t{image.clip.offset.y} + image.clip.extent.height);
    }
    scissor = clampToTarget(x0, y0, x1, y1, targetW, targetH);
}

bool isScaled(const PresentImage& image) {
    return image.dstW != static_cast<float>(image.width) || image.dstH != static_cast<float>(image.height);
}

} // namespace

// A sampleable image (PresentImage::view) drawn straight from its own view.
bool VulkanPresenter::describeInPlace(const PresentImage& image, const Target& target, BlendDraw& out) {
    if (!describeTexture(image.view, isScaled(image) ? blendSamplerLinear_ : blendSampler_, out)) return false;
    placeImage(image, target.width, target.height, out.dst, out.scissor);
    out.transfer = transferOnto(image.pq, target);
    out.alpha = image.alpha;
    std::copy(std::begin(image.rounds), std::end(image.rounds), out.rounds);
    out.roundCount = image.roundCount;
    return true;
}

// A GPU image blitted into this slot's texture, so it can be sampled whatever
// its own usage flags and format, and drawn into its destination rectangle.
bool VulkanPresenter::copyImageTexture(VkCommandBuffer cmd, const PresentImage& image, size_t index,
                                       const Target& target, BlendDraw& out) {
    // (A PQ image keeps its precision.)
    Image* tex = slotTexture(imageTex_, index, image.width, image.height,
                             image.pq ? VK_FORMAT_R16G16B16A16_SFLOAT : VK_FORMAT_R8G8B8A8_UNORM);
    if (!tex || !describeTexture(tex->view, isScaled(image) ? blendSamplerLinear_ : blendSampler_, out))
        return false;
    placeImage(image, target.width, target.height, out.dst, out.scissor);
    out.transfer = transferOnto(image.pq, target);
    out.alpha = image.alpha;
    std::copy(std::begin(image.rounds), std::end(image.rounds), out.rounds);
    out.roundCount = image.roundCount;

    const bool toSrc = image.layout != VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    if (toSrc)
        cmdTransitionImage(cmd, image.image, colorRange(), image.layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    cmdTransitionImage(cmd, tex->image, colorRange(), VK_IMAGE_LAYOUT_UNDEFINED,
                       VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkImageBlit blit{};
    blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    blit.srcOffsets[1] = {static_cast<int32_t>(image.width), static_cast<int32_t>(image.height), 1};
    blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    blit.dstOffsets[1] = blit.srcOffsets[1];
    vkCmdBlitImage(cmd, image.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                   tex->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_NEAREST);
    cmdTransitionImage(cmd, tex->image, colorRange(), VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                       VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    if (toSrc)
        cmdTransitionImage(cmd, image.image, colorRange(), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, image.layout);
    return true;
}

// Blend each draw onto the target (in COLOR_ATTACHMENT_OPTIMAL), in order;
// with `clear`, onto transparent black instead of what the target held.
void VulkanPresenter::recordBlendDraws(VkCommandBuffer cmd, const Target& target,
                                       const std::vector<BlendDraw>& draws, bool clear) {
    VkPipeline pipeline = blendPipeline(target.format);
    if (pipeline == VK_NULL_HANDLE) return;

    VkRenderingAttachmentInfo color{};
    color.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
    color.imageView = target.view;
    color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    color.loadOp = clear ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
    color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    VkRenderingInfo rendering{};
    rendering.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
    rendering.renderArea = {{0, 0}, {target.width, target.height}};
    rendering.layerCount = 1;
    rendering.colorAttachmentCount = 1;
    rendering.pColorAttachments = &color;

    vkCmdBeginRendering(cmd, &rendering);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    for (const BlendDraw& d : draws) {
        if (d.scissor.extent.width == 0 || d.scissor.extent.height == 0) continue;
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, blendPipelineLayout_, 0, 1, &d.set,
                                0, nullptr);
        // The viewport is the destination cut to the scissor, and the shader
        // samples the matching part of the layer: a destination can be wider
        // than the device's largest viewport (a <canvas> box stretched to
        // 23000 px, 16384 on Apple GPUs), which is invalid and drew nothing.
        // Every fragment drawn lies in the scissor, so the cut changes none.
        VkViewport vp = d.dst;
        float uv[4] = {0.0f, 0.0f, 1.0f, 1.0f};
        if (d.dst.width > 0.0f && d.dst.height > 0.0f) {
            vp.x = static_cast<float>(d.scissor.offset.x);
            vp.y = static_cast<float>(d.scissor.offset.y);
            vp.width = static_cast<float>(d.scissor.extent.width);
            vp.height = static_cast<float>(d.scissor.extent.height);
            uv[0] = (vp.x - d.dst.x) / d.dst.width;
            uv[1] = (vp.y - d.dst.y) / d.dst.height;
            uv[2] = vp.width / d.dst.width;
            uv[3] = vp.height / d.dst.height;
        }
        vkCmdSetViewport(cmd, 0, 1, &vp);
        vkCmdSetScissor(cmd, 0, 1, &d.scissor);
        OverlayPush push{d.transfer, d.alpha, d.roundCount, 0, {uv[0], uv[1], uv[2], uv[3]}, {}};
        std::copy(std::begin(d.rounds), std::end(d.rounds), push.rounds);
        vkCmdPushConstants(cmd, blendPipelineLayout_, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push), &push);
        vkCmdDraw(cmd, 3, 1, 0, 0);
    }
    vkCmdEndRendering(cmd);
}

} // namespace bro::render
