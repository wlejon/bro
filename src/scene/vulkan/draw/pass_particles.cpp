#include "scene/vulkan/draw/pass_particles.h"
#include "scene/vulkan/frame/scene_shader_sets.h"

#include "scene/nodes/particles3d_node.h"
#include "scene/scene_graph.h"
#include "scene/vulkan/frame/scene_defaults.h"
#include "scene/vulkan/frame/scene_frame.h"
#include "scene/vulkan/frame/scene_frame_graph.h"
#include "scene/vulkan/frame/scene_gpu_resources.h"
#include "scene/vulkan/frame/scene_targets.h"
#include "scene/vulkan/frame/scene_vk_descriptors.h"
#include "scene/vulkan/draw/scene_vk_kernel_hook.h"
#include "scene/vulkan/frame/scene_vk_device.h"
#include "scene/vulkan/frame/scene_vk_pipeline.h"
#include "particles.bk.src.h"

#include <cstring>
#include <vector>

namespace bro::scene::vk {

namespace {

constexpr uint32_t kInstanceFloats = 10;   // position, size, colour, rotation, frame

}  // namespace

bool PassParticles::setup(SceneGpu& gpu) {
    device_ = &gpu.device;
    VkDevice dev = gpu.device.device();

    SceneVkDescriptorLayoutBuilder builder;
    builder.addBinding(0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT);
    builder.addBinding(1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT);
    materialLayout_ = builder.build(dev);
    if (!materialLayout_) return false;

    const VkDescriptorSetLayout sets[2] = {gpu.defaults.cameraLayout, materialLayout_};
    VkPushConstantRange push{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(Push)};
    VkPipelineLayoutCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    info.setLayoutCount = 2;
    info.pSetLayouts = sets;
    info.pushConstantRangeCount = 1;
    info.pPushConstantRanges = &push;
    if (vkCreatePipelineLayout(dev, &info, nullptr, &layout_) != VK_SUCCESS) return false;

    vs_ = createKernelStageModule(dev, "draw/particles.bk", kBkParticlesSrc, "particles_vert");
    fs_ = createKernelStageModule(dev, "draw/particles.bk", kBkParticlesSrc, "particles_frag");
    return vs_ && fs_;
}

void PassParticles::cleanup(SceneGpu& gpu) {
    gpu.allocator.destroyImage(image_);
    VkDevice dev = gpu.device.device();
    pipelines_.destroy(gpu.device);
    SceneVkShaderModule::destroy(dev, vs_);
    SceneVkShaderModule::destroy(dev, fs_);
    vs_ = fs_ = VK_NULL_HANDLE;
    if (layout_ || materialLayout_) {
        gpu.device.defer([dev, lay = layout_, mat = materialLayout_] {
            if (lay) vkDestroyPipelineLayout(dev, lay, nullptr);
            if (mat) vkDestroyDescriptorSetLayout(dev, mat, nullptr);
        });
    }
    layout_ = VK_NULL_HANDLE;
    materialLayout_ = VK_NULL_HANDLE;
}

VkPipeline PassParticles::pipeline(const TargetFormat& target, bool additive) {
    return pipelines_.get(additive ? 1 : 0, target, [&] {
        const VkVertexInputBindingDescription binding{0, kInstanceFloats * sizeof(float),
                                                      VK_VERTEX_INPUT_RATE_INSTANCE};
        const std::vector<VkVertexInputAttributeDescription> attributes = {
            {0, 0, VK_FORMAT_R32G32B32_SFLOAT, 0},                     // position
            {1, 0, VK_FORMAT_R32_SFLOAT, 3 * sizeof(float)},           // size
            {2, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 4 * sizeof(float)},  // colour
            {3, 0, VK_FORMAT_R32_SFLOAT, 8 * sizeof(float)},           // rotation
            {4, 0, VK_FORMAT_R32_SFLOAT, 9 * sizeof(float)},           // sheet frame
        };
        VkPipelineColorBlendAttachmentState blend{};
        blend.blendEnable = VK_TRUE;
        blend.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
        blend.dstColorBlendFactor = additive ? VK_BLEND_FACTOR_ONE : VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        blend.colorBlendOp = VK_BLEND_OP_ADD;
        blend.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        blend.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        blend.alphaBlendOp = VK_BLEND_OP_ADD;
        blend.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT |
                               VK_COLOR_COMPONENT_A_BIT;
        SceneVkPipelineBuilder b;
        b.setLabel("particles")
         .setShaderStages(vs_, fs_, "particles_vert", "particles_frag")
         .setVertexInput({binding}, attributes)
         .setInputTopology(VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST)
         .setPolygonMode(VK_POLYGON_MODE_FILL)
         .setCullMode(VK_CULL_MODE_NONE)
         .setTarget(target)
         .setColorBlendAttachment(0, blend)
         .enableDepthTest(false);
        return b.build(device_->device(), layout_);
    });
}

bool PassParticles::active(const SceneFrame& frame) const {
    if (frame.temporal != gathered_) return false;
    if (gathered_ && !frame.hdrResult) return false;
    if (frame.renderer.debugView() == 6 || frame.renderer.debugView() == 7) return false;
    for (const SceneNode* node : frame.lists.nodes) {
        if (node->type() == SceneNode::Type::Particles3D && static_cast<const Particles3DNode*>(node)->liveCount() > 0)
            return true;
    }
    return false;
}

void PassParticles::declare(const SceneFrame& frame, PassIO& io) const {
    io.sample(frame.gpu.targets.depthSnapshot);
    if (gathered_) {
        io.transferSrc(*frame.hdrResult);
    } else {
        io.hdr();
    }
}

void PassParticles::resize(SceneGpu& gpu, uint32_t, uint32_t) { gpu.allocator.destroyImage(image_); }

void PassParticles::record(SceneFrame& frame) {
    if (!gathered_) {
        drawSystems(frame, frame.cameraSet, frame.hdrTarget);
        return;
    }
    // Over a copy of the gathered frame, as PassFleeting draws.
    VkCommandBuffer cmd = frame.cmd;
    SceneGpu& gpu = frame.gpu;
    SceneVkImage& from = *frame.hdrResult;
    if (!image_.isValid() &&
        !gpu.allocator.createImage(from.width, from.height, SceneTargets::kHdrFormat,
                                   VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                                       VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                                   VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, image_)) {
        SceneFrameGraph::transition(cmd, from, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        return;
    }
    SceneFrameGraph::transition(cmd, image_, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkImageCopy copy{};
    copy.srcSubresource = copy.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.extent = {from.width, from.height, 1};
    vkCmdCopyImage(cmd, from.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, image_.image,
                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
    SceneFrameGraph::transition(cmd, from, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    SceneFrameGraph::transition(cmd, image_, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);

    // (As the gathered frame is: unjittered, of the output's size.)
    SceneView view = frame.view.steady();
    view.width = image_.width;
    view.height = image_.height;
    const SceneCameraUniforms cam = view.uniforms(&frame.renderer);
    const VkDescriptorBufferInfo camInfo = gpu.device.frameUniform(&cam, sizeof(cam));
    VkDescriptorSet cameraSet = gpu.device.frameSet(gpu.defaults.cameraLayout);
    if (cameraSet != VK_NULL_HANDLE) {
        SceneVkDescriptorWriter camWriter;
        camWriter.writeBuffer(0, camInfo.buffer, camInfo.range, camInfo.offset);
        camWriter.writeImage(1, gpu.defaults.black.view, gpu.defaults.sampler);
        camWriter.writeImage(2, gpu.defaults.black.view, gpu.defaults.nearestSampler);
        camWriter.updateSet(gpu.device.device(), cameraSet);

        VkRenderingAttachmentInfo colorAtt{};
        colorAtt.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
        colorAtt.imageView = image_.view;
        colorAtt.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        colorAtt.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        colorAtt.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        VkRenderingInfo info{};
        info.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
        info.renderArea = {{0, 0}, {image_.width, image_.height}};
        info.layerCount = 1;
        info.colorAttachmentCount = 1;
        info.pColorAttachments = &colorAtt;
        device_->cmdBeginRendering(cmd, &info);
        const VkViewport viewport{0.0f, 0.0f, static_cast<float>(image_.width), static_cast<float>(image_.height),
                                  0.0f, 1.0f};
        const VkRect2D scissor{{0, 0}, {image_.width, image_.height}};
        vkCmdSetViewport(cmd, 0, 1, &viewport);
        vkCmdSetScissor(cmd, 0, 1, &scissor);
        drawSystems(frame, cameraSet, TargetFormat::colorOnly(SceneTargets::kHdrFormat));
        device_->cmdEndRendering(cmd);
    }
    SceneFrameGraph::transition(cmd, image_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    frame.hdrResult = &image_;
}

void PassParticles::drawSystems(SceneFrame& frame, VkDescriptorSet cameraSet, const TargetFormat& target) {
    static const bromath::Mat4 kIdentity = bromath::midentity();
    const bromath::Vec3 camFwd = frame.view.forward();
    const bromath::Vec3 camRight = frame.view.right();
    const bromath::Vec3 camUp = frame.view.up();
    const SceneDefaults& d = frame.gpu.defaults;
    const SceneVkImage& depth = frame.gpu.targets.depthSnapshot;
    VkCommandBuffer cmd = frame.cmd;

    for (SceneNode* node : frame.lists.nodes) {
        if (node->type() != SceneNode::Type::Particles3D) continue;
        auto* p = static_cast<Particles3DNode*>(node);
        if (p->liveCount() <= 0) continue;
        if (frame.renderer.cameraCulled(p)) {
            frame.stats.particlesCulled++;
            continue;
        }
        frame.stats.particlesDrawn++;

        const std::vector<float>& data = p->buildInstanceData(camFwd);
        const auto count = static_cast<uint32_t>(p->activeParticleCount());
        if (count == 0 || data.empty()) continue;
        const size_t bytes = static_cast<size_t>(count) * kInstanceFloats * sizeof(float);
        const render::UploadSlice instances = device_->frameUpload(bytes);
        if (!instances) continue;
        std::memcpy(instances.mapped, data.data(), bytes);

        VkPipeline pipe = pipeline(target, p->blend() == Particles3DNode::Blend::Additive);
        if (!pipe) continue;

        Push push{};
        // World-space particles sit under an identity model; either way the
        // eye comes off it (camera-relative rendering).
        const bromath::Mat4 model =
            frame.view.relative(p->space() == Particles3DNode::SimSpace::Local ? p->worldMatrix() : kIdentity);
        std::memcpy(push.model, model.data, sizeof(push.model));
        push.camRight[0] = camRight.x;
        push.camRight[1] = camRight.y;
        push.camRight[2] = camRight.z;
        push.camUp[0] = camUp.x;
        push.camUp[1] = camUp.y;
        push.camUp[2] = camUp.z;
        push.params[0] = static_cast<float>(p->sheetCols());
        push.params[1] = static_cast<float>(p->sheetRows());
        push.params[3] = p->softness();

        const SceneVkImage* tex = nullptr;
        if (p->ensureTextureLoaded()) tex = frame.gpu.resources.texture(p->id(), TextureSlot::Particle, p->texture());
        push.params[2] = tex ? 1.0f : 0.0f;

        VkDescriptorSet set = device_->frameSet(materialLayout_);
        if (set == VK_NULL_HANDLE) continue;
        SceneVkDescriptorWriter writer;
        writer.writeImage(0, tex ? tex->view : d.white.view, tex ? tex->sampler : d.sampler);
        writer.writeImage(1, depth.view, depth.sampler);
        writer.updateSet(device_->device(), set);

        const VkDescriptorSet sets[2] = {cameraSet, set};
        bindScenePipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 2, sets, 0, nullptr);
        vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push),
                           &push);
        vkCmdBindVertexBuffers(cmd, 0, 1, &instances.buffer, &instances.offset);
        vkCmdDraw(cmd, 6, count, 0, 0);
        frame.drewContent = true;
    }
}

}  // namespace bro::scene::vk
