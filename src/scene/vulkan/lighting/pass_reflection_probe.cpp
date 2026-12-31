#include "scene/vulkan/lighting/pass_reflection_probe.h"
#include "scene/vulkan/lighting/pass_deferred_light.h"

#include "scene/depth_policy.h"
#include "scene/nodes/reflection_probe_node.h"
#include "scene/scene_graph.h"
#include "scene/vulkan/frame/scene_defaults.h"
#include "scene/vulkan/lighting/scene_atmosphere.h"
#include "scene/vulkan/lighting/scene_environment.h"
#include "scene/vulkan/frame/scene_frame.h"
#include "scene/vulkan/lighting/scene_lighting.h"
#include "scene/vulkan/draw/scene_mesh_drawer.h"
#include "scene/vulkan/frame/scene_targets.h"
#include "scene/vulkan/shadow/scene_shadow_pages.h"
#include "scene/vulkan/frame/scene_vk_depth.h"
#include "scene/vulkan/frame/scene_vk_device.h"
#include "util/log.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <vector>

namespace bro::scene::vk {

namespace {

constexpr VkFormat kCubeFormat = SceneEnvironment::kCubeFormat;
constexpr float kFaceNear = 0.05f;
constexpr float kMinFaceFar = 1000.0f;

// Cube face order +X, -X, +Y, -Y, +Z, -Z with the cube convention's ups: row 0
// of a face is its -t edge, which an unflipped projection puts at the top.
const bromath::Vec3 kFaceDirs[6] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
const bromath::Vec3 kFaceUps[6] = {{0, -1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}, {0, -1, 0}, {0, -1, 0}};

// Prefilter mips: down to an 8 px face (128 -> 5), the density of the
// environment's 256² x 6.
uint32_t specularMips(int res) {
    uint32_t mips = 1;
    for (int s = res; s > 8; s >>= 1) ++mips;
    return mips;
}

bool createCube(SceneVkAllocator& allocator, uint32_t size, uint32_t mips, SceneVkImage& out) {
    return allocator.createImage(size, size, kCubeFormat,
                                 VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                                     VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                                 VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, out, mips, VK_SAMPLE_COUNT_1_BIT,
                                 VK_IMAGE_ASPECT_COLOR_BIT, 6, VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT);
}

}  // namespace

void PassReflectionProbe::release(SceneGpu& gpu, Probe& probe) {
    VkDevice dev = gpu.device.device();
    gpu.device.defer([dev, views = probe.faces] {
        for (VkImageView v : views) {
            if (v != VK_NULL_HANDLE) vkDestroyImageView(dev, v, nullptr);
        }
    });
    probe.faces = {};
    gpu.allocator.destroyImage(probe.capture);
    gpu.allocator.destroyImage(probe.specular);
    gpu.allocator.destroyImage(probe.depth);
    for (SceneVkImage& g : probe.gbuffer) gpu.allocator.destroyImage(g);
    probe.captured = false;
    probe.face = 0;
}

void PassReflectionProbe::releaseNodes(SceneGpu& gpu, std::span<const uint32_t> ids) {
    for (uint32_t id : ids) {
        auto it = probes_.find(id);
        if (it == probes_.end()) continue;
        release(gpu, it->second);
        probes_.erase(it);
    }
}

void PassReflectionProbe::cleanup(SceneGpu& gpu) {
    for (auto& [id, probe] : probes_) release(gpu, probe);
    probes_.clear();
}

bool PassReflectionProbe::active(const SceneFrame& frame) const {
    return !(frame.rtActive && frame.renderer.ssrEnabled() && frame.renderer.ssrIntensity() > 0.0f);
}

PassReflectionProbe::Probe* PassReflectionProbe::ensure(SceneGpu& gpu, const ReflectionProbeNode& node) {
    Probe& probe = probes_[node.id()];
    const int res = std::clamp(node.resolution(), 16, 1024);
    if (probe.capture.isValid() && probe.resolution == res) return &probe;
    release(gpu, probe);

    probe.resolution = res;
    const auto size = static_cast<uint32_t>(res);
    const uint32_t mips = static_cast<uint32_t>(std::floor(std::log2(static_cast<float>(res)))) + 1;
    bool ok = createCube(gpu.allocator, size, mips, probe.capture) &&
              createCube(gpu.allocator, size, specularMips(res), probe.specular) &&
              gpu.allocator.createImage(size, size, SceneTargets::kDepthFormat,
                                        VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                                        VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, probe.depth, 1, VK_SAMPLE_COUNT_1_BIT,
                                        VK_IMAGE_ASPECT_DEPTH_BIT);
    for (uint32_t i = 0; ok && i < SceneTargets::kGBufferCount; ++i) {
        ok = gpu.allocator.createImage(size, size, SceneTargets::kGBufferFormats[i],
                                       VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                                       VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, probe.gbuffer[i], 1,
                                       VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
    }
    for (uint32_t f = 0; ok && f < 6; ++f) {
        VkImageViewCreateInfo info{};
        info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        info.image = probe.capture.image;
        info.viewType = VK_IMAGE_VIEW_TYPE_2D;
        info.format = kCubeFormat;
        info.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, f, 1};
        ok = vkCreateImageView(gpu.device.device(), &info, nullptr, &probe.faces[f]) == VK_SUCCESS;
    }
    if (!ok) {
        LOG_ERROR("PassReflectionProbe: Failed creating the %dx%d probe cubes", res, res);
        release(gpu, probe);
        probes_.erase(node.id());
        return nullptr;
    }
    return &probe;
}

void PassReflectionProbe::declare(const SceneFrame& frame, PassIO& io) const {
    // Only a capture reads anything: a frame with none waits on nothing
    // here (so the frame's compute runs on under what follows).
    bool capturing = false;
    for (const SceneNode* shown : frame.lists.nodes)
        if (shown->type() == SceneNode::Type::ReflectionProbe &&
            static_cast<const ReflectionProbeNode*>(shown)->captureRequested())
            capturing = true;
    if (!capturing) return;
    // The faces bind the frame's lighting set, whose shadow bindings must be readable.
    io.sample(frame.gpu.shadows.pool);
    io.sample(frame.gpu.shadows.moving);
    // Its faces draw the atmosphere's sky and air from this frame's tables.
    if (frame.gpu.atmosphere.active()) io.readsCompute();
}

void PassReflectionProbe::record(SceneFrame& frame) {
    for (SceneNode* shown : frame.lists.nodes) {
        if (shown->type() != SceneNode::Type::ReflectionProbe) continue;
        auto* node = static_cast<ReflectionProbeNode*>(shown);
        if (!node->captureRequested()) continue;
        Probe* probe = ensure(frame.gpu, *node);
        // A capture is kept for good, of the scene as it is when asked for:
        // it holds what it draws (waits for a pipeline still building, in a
        // window too) where a frame would skip it and the probe keep the gap.
        pipeline_async::Hold hold;
        if (!probe || !capture(frame, *node, *probe)) {
            // A broken capture does not retry (and re-log) every frame.
            node->clearCaptureRequest();
            LOG_ERROR("PassReflectionProbe: capturing probe '%s' failed", node->name().c_str());
        }
    }
    assign(frame);
}

bool PassReflectionProbe::capture(SceneFrame& frame, ReflectionProbeNode& node, Probe& probe) {
    SceneGpu& gpu = frame.gpu;
    SceneVkAllocator& alloc = gpu.allocator;
    // The probes' specular reads the split-sum LUT, environment or not.
    if (!gpu.environment.ensureBrdfLut(gpu, frame.cmd)) return false;

    SceneVkImage& cube = probe.capture;
    if (!node.captureUnderWay()) probe.face = 0;
    if (probe.face == 0) {
        node.beginCapture();
        alloc.transitionImageLayout(frame.cmd, cube.image, kCubeFormat, cube.currentLayout,
                                    VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, cube.mipLevels, 0,
                                    VK_IMAGE_ASPECT_COLOR_BIT, 6, 0);
        cube.currentLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    }
    if (probe.captured && node.captureSpread() && probe.face < 6) {
        renderFace(frame, node, probe, probe.face++);
        return true;
    }
    for (; probe.face < 6; ++probe.face) renderFace(frame, node, probe, probe.face);
    probe.face = 0;

    // Mip the capture (the prefilter's Krivanek bias reads its levels), then
    // build the roughness chain from it.
    alloc.transitionImageLayout(frame.cmd, cube.image, kCubeFormat, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, cube.mipLevels, 0, VK_IMAGE_ASPECT_COLOR_BIT, 6,
                                0);
    alloc.generateMipmaps(frame.cmd, cube.image, kCubeFormat, probe.resolution, probe.resolution, cube.mipLevels, 0,
                          6);
    cube.currentLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    if (!gpu.environment.prefilter(gpu, frame.cmd, cube, probe.specular)) return false;
    probe.captured = true;
    node.markCaptured();
    return true;
}

void PassReflectionProbe::renderFace(SceneFrame& frame, const ReflectionProbeNode& node, Probe& probe, int face) {
    SceneGpu& gpu = frame.gpu;
    VkCommandBuffer cmd = frame.cmd;
    const auto res = static_cast<uint32_t>(probe.resolution);

    const auto& world = node.worldMatrix();
    const bromath::Vec3 eye{world.at(0, 3), world.at(1, 3), world.at(2, 3)};
    const float farZ = std::max(frame.view.farZ, kMinFaceFar);
    // toVulkanClip twice is no flip at all: the face keeps y up in clip space.
    SceneView view =
        SceneView::make(bromath::mlookAt(eye, eye + kFaceDirs[face], kFaceUps[face]),
                        toVulkanClip(makePerspective(3.14159265358979f * 0.5f, 1.0f, kFaceNear, farZ)), eye,
                        kFaceNear, farZ, true, res, res);
    const SceneCameraUniforms cam = view.uniforms(&frame.renderer);
    const VkDescriptorBufferInfo camInfo = gpu.device.frameUniform(&cam, sizeof(cam));
    VkDescriptorSet cameraSet = gpu.device.frameSet(gpu.defaults.cameraLayout);
    SceneVkDescriptorWriter camWriter;
    camWriter.writeBuffer(0, camInfo.buffer, camInfo.range, camInfo.offset);
    camWriter.writeImage(1, gpu.defaults.black.view, gpu.defaults.sampler);
    camWriter.writeImage(2, gpu.defaults.black.view, gpu.defaults.nearestSampler);
    camWriter.updateSet(gpu.device.device(), cameraSet);
    // The face draws relative to the probe: its own lighting, and every draw
    // (prepared relative to the frame's eye) re-based onto it.
    SceneLightingUniforms lighting = sceneLighting(frame.renderer, gpu, view);
    LocalLightingBuffers probeLocal{};
    uploadLocalLightingData(frame.renderer, gpu, eye, lighting, probeLocal);
    const VkDescriptorSet lightingSet = writeLightingSet(gpu, lighting, VK_NULL_HANDLE, nullptr, &probeLocal);
    const bromath::Vec3 rebase = frame.view.eye - eye;
    std::map<const uint8_t*, VkDescriptorSet> shadedSets;

    // The G-buffer and depth, cleared (the depth to the far plane, which the
    // light leaves to the sky).
    SceneVkAllocator& alloc = gpu.allocator;
    for (SceneVkImage& g : probe.gbuffer) {
        alloc.transitionImageLayout(cmd, g.image, g.format, g.currentLayout, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        g.currentLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    }
    alloc.transitionImageLayout(cmd, probe.depth.image, SceneTargets::kDepthFormat, probe.depth.currentLayout,
                                VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL, 1, 0, VK_IMAGE_ASPECT_DEPTH_BIT);
    probe.depth.currentLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
    auto attach = [](VkImageView view, VkImageLayout layout) {
        VkRenderingAttachmentInfo a{};
        a.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
        a.imageView = view;
        a.imageLayout = layout;
        a.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        a.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        return a;
    };
    VkRenderingAttachmentInfo gAtt[SceneTargets::kGBufferCount];
    for (uint32_t i = 0; i < SceneTargets::kGBufferCount; ++i) {
        gAtt[i] = attach(probe.gbuffer[i].view, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    }
    VkRenderingAttachmentInfo depthAtt = attach(probe.depth.view, VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL);
    depthAtt.clearValue.depthStencil = {depth::clearFar(), 0};
    VkRenderingInfo info{};
    info.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
    info.renderArea = {{0, 0}, {res, res}};
    info.layerCount = 1;
    info.colorAttachmentCount = SceneTargets::kGBufferCount;
    info.pColorAttachments = gAtt;
    info.pDepthAttachment = &depthAtt;
    gpu.device.cmdBeginRendering(cmd, &info);
    const VkViewport viewport{0.0f, 0.0f, static_cast<float>(res), static_cast<float>(res), 0.0f, 1.0f};
    const VkRect2D scissor{{0, 0}, {res, res}};
    vkCmdSetViewport(cmd, 0, 1, &viewport);
    vkCmdSetScissor(cmd, 0, 1, &scissor);

    TargetFormat target;
    for (uint32_t i = 0; i < SceneTargets::kGBufferCount; ++i) target.color[i] = SceneTargets::kGBufferFormats[i];
    target.colorCount = SceneTargets::kGBufferCount;
    target.depth = SceneTargets::kDepthFormat;

    const bool cull = frame.renderer.frustumCullingEnabled();
    for (const MeshDraw& draw : frame.lists.meshes) {
        if (draw.translucent || draw.shadowOnly || draw.raytraceOnly || !draw.probed) continue;   // no sorted translucent pass in a capture
        if (cull && draw.hasBounds && !bromath::fintersects(view.frustum, draw.bounds)) continue;
        MeshDraw faceDraw = draw;
        faceDraw.mirrored = true;
        faceDraw.rebase(rebase);
        const auto flags = static_cast<uint32_t>(draw.push.pbrParams[3]);
        // The capture is raw radiance: alpha is coverage, not the SSR mask.
        faceDraw.push.pbrParams[3] = static_cast<float>(flags & ~mesh_flags::kReflectance);
        faceDraw.lightingSet = VK_NULL_HANDLE;
        if (flags & mesh_flags::kShadeMap) {
            auto [it, fresh] = shadedSets.try_emplace(draw.shade.pixels, VK_NULL_HANDLE);
            if (fresh) it->second = shadedLightingSet(gpu, lighting, draw.shade, eye, &probeLocal);
            faceDraw.lightingSet = it->second;
        }
        const SceneMeshDrawer::ChunkCull chunkCull{cull ? &view.frustum : nullptr, eye, true};
        gpu.meshes.record(cmd, target, cameraSet, lightingSet, faceDraw, &chunkCull);
    }
    gpu.device.cmdEndRendering(cmd);

    // Then the face: the sky, and the surfaces lit over it.
    for (SceneVkImage& g : probe.gbuffer) {
        alloc.transitionImageLayout(cmd, g.image, g.format, g.currentLayout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        g.currentLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    }
    alloc.transitionImageLayout(cmd, probe.depth.image, SceneTargets::kDepthFormat, probe.depth.currentLayout,
                                VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, 1, 0, VK_IMAGE_ASPECT_DEPTH_BIT);
    probe.depth.currentLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    VkRenderingAttachmentInfo color = attach(probe.faces[face], VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    color.clearValue.color = {{0.0f, 0.0f, 0.0f, 0.0f}};
    info.colorAttachmentCount = 1;
    info.pColorAttachments = &color;
    info.pDepthAttachment = nullptr;
    gpu.device.cmdBeginRendering(cmd, &info);
    vkCmdSetViewport(cmd, 0, 1, &viewport);
    vkCmdSetScissor(cmd, 0, 1, &scissor);
    const TargetFormat faceTarget = TargetFormat::colorOnly(kCubeFormat);
    if (gpu.environment.skyVisible(frame.renderer, true)) {
        gpu.environment.drawSky(gpu, cmd, faceTarget, cameraSet, lightingSet, frame.renderer);
    }
    SceneDeferredLight::Inputs in;
    for (uint32_t i = 0; i < SceneTargets::kGBufferLit; ++i) in.gbuffer[i] = probe.gbuffer[i].view;
    in.depth = probe.depth.view;
    in.cameraSet = cameraSet;
    in.lightingSets = std::span<const VkDescriptorSet>(&lightingSet, 1);
    gpu.deferred.record(cmd, faceTarget, in);
    gpu.device.cmdEndRendering(cmd);
}

void PassReflectionProbe::assign(SceneFrame& frame) {
    struct Volume {
        ProbeLighting lighting;
        bromath::Mat4 worldToLocal;
        float volume;
    };
    std::vector<Volume> volumes;
    for (SceneNode* shown : frame.lists.nodes) {
        if (shown->type() != SceneNode::Type::ReflectionProbe) continue;
        auto* node = static_cast<ReflectionProbeNode*>(shown);
        auto it = probes_.find(node->id());
        if (!node->hasData() || it == probes_.end() || !it->second.captured) continue;
        const bromath::Mat4& w = node->worldMatrix();
        float volume = 1.0f;
        for (int c = 0; c < 3; ++c) {
            volume *= std::sqrt(w.at(0, c) * w.at(0, c) + w.at(1, c) * w.at(1, c) + w.at(2, c) * w.at(2, c));
        }
        volumes.push_back({{node, it->second.specular.view, it->second.specular.mipLevels}, bromath::minverse(w),
                           volume});
    }
    if (volumes.empty()) return;
    // Highest priority first; ties to the smallest (most local) box.
    std::stable_sort(volumes.begin(), volumes.end(), [](const Volume& a, const Volume& b) {
        if (a.lighting.node->priority() != b.lighting.node->priority())
            return a.lighting.node->priority() > b.lighting.node->priority();
        return a.volume < b.volume;
    });

    // Of the highest priority's boxes that hold the draw's centre, the one
    // that holds the most of its bounds (a mesh from floor to ceiling is not
    // a small box's whose middle is at its middle), or null.
    auto probeFor = [&](const MeshDraw& draw) -> const ProbeLighting* {
        const bromath::Vec3 c = draw.center;
        const bromath::Vec3 e = draw.hasBounds ? (draw.bounds.max - draw.bounds.min) * 0.5f : bromath::Vec3{0, 0, 0};
        const Volume* best = nullptr;
        float most = 0.0f;
        for (const Volume& v : volumes) {
            if (best && v.lighting.node->priority() != best->lighting.node->priority()) break;
            const bromath::Mat4& m = v.worldToLocal;
            float held = 1.0f;
            for (int r = 0; r < 3 && held > 0.0f; ++r) {
                const float at = m.at(r, 0) * c.x + m.at(r, 1) * c.y + m.at(r, 2) * c.z + m.at(r, 3);
                const float reach = std::fabs(m.at(r, 0)) * e.x + std::fabs(m.at(r, 1)) * e.y + std::fabs(m.at(r, 2)) * e.z;
                if (std::fabs(at) > 0.5f) held = 0.0f;
                else if (reach > 1e-6f) held *= (std::min(at + reach, 0.5f) - std::max(at - reach, -0.5f)) / (2.0f * reach);
            }
            // (As good as the same: the smaller box, which came first.)
            if (held > 0.0f && (!best || held > most * 1.02f)) {
                best = &v;
                most = held;
            }
        }
        return best ? &best->lighting : nullptr;
    };
    for (MeshDraw& draw : frame.lists.meshes) {
        const ProbeLighting* probe = probeFor(draw);
        if (!probe) continue;
        const bool shaded = static_cast<uint32_t>(draw.push.pbrParams[3]) & mesh_flags::kShadeMap;
        draw.lightingSet = lightingSetFor(frame, probe, shaded ? &draw.shade : nullptr);
    }
}

}  // namespace bro::scene::vk
