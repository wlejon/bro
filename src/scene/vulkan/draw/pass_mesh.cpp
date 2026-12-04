#include "scene/vulkan/draw/pass_mesh.h"

#include "scene/nodes/mesh_node.h"
#include "scene/scene_graph.h"
#include "scene/vulkan/frame/scene_defaults.h"
#include "scene/vulkan/frame/scene_frame.h"
#include "scene/vulkan/frame/scene_gpu_resources.h"
#include "scene/vulkan/frame/scene_gpu_timer.h"
#include "scene/vulkan/draw/scene_mesh_drawer.h"
#include "scene/vulkan/frame/scene_targets.h"
#include "scene/vulkan/shadow/scene_shadow_pages.h"
#include "scene/vulkan/frame/scene_vk_descriptors.h"
#include "scene/vulkan/frame/scene_vk_device.h"

#include <algorithm>
#include <cstring>
#include <iterator>
#include <vector>

namespace bro::scene::vk {

void PassOpaque::declare(const SceneFrame& frame, PassIO& io) const {
    io.hdr({.indirect = frame.ssao});
    // (Its draws light through the shadow pages' pool and the moving maps.)
    io.sample(frame.gpu.shadows.pool);
    io.sample(frame.gpu.shadows.moving);
}

namespace {

// The opaque draws as the camera's region `view` holds them (0: every draw,
// a culled one its first region; kLate: the culled draws' second regions).
void recordOpaque(SceneFrame& frame, int view) {
    // Each draw's own time when the passes are timed (SceneGpuTimer), by kind.
    static constexpr const char* kKind[kMeshKindCount] = {
        "opaque:static", "opaque:instanced", "opaque:skinned", "opaque:scatter", "opaque:tube",
        "opaque:vegetation", "opaque:instancedVegetation"};
    const SceneMeshDrawer::ChunkCull cull{frame.renderer.cullingFrustum(), frame.view.eye, true};
    const bool idView = frame.renderer.debugView() == 6;
    const bool transIdView = frame.renderer.debugView() == 7;
    SceneMeshDrawer& meshes = frame.gpu.meshes;
    for (uint32_t i : frame.lists.opaque) {
        const MeshDraw& draw = frame.lists.meshes[i];
        if (view != 0 && !draw.culledIn(view)) continue;
        MeshDraw d = draw.culledIn(view) ? draw.inView(view) : draw;
        if (idView) {
            const uint32_t nid = d.nodeId;
            d.push.emissive[0] = static_cast<float>(nid & 0xFFu) / 255.0f;
            d.push.emissive[1] = static_cast<float>((nid >> 8) & 0xFFu) / 255.0f;
            d.push.emissive[2] = static_cast<float>((nid >> 16) & 0xFFu) / 255.0f;
            d.push.emissive[3] = 1.0f;
        } else if (transIdView) {
            d.push.emissive[0] = 0.0f;
            d.push.emissive[1] = 0.0f;
            d.push.emissive[2] = 0.0f;
            d.push.emissive[3] = 1.0f;
        }
        // (A culled draw draws the instances the camera holds.)
        meshes.record(frame.cmd, frame.hdrTarget, frame.cameraSet, frame.lightingSet, d, &cull);
        if (frame.timer)
            frame.timer->mark(frame.cmd, draw.timerLabel ? draw.timerLabel : kKind[static_cast<int>(draw.kind)]);
    }
}

}  // namespace

void PassOpaque::record(SceneFrame& frame) { recordOpaque(frame, 0); }

bool PassOpaqueLate::active(const SceneFrame& frame) const {
    for (uint32_t i : frame.lists.opaque)
        if (frame.lists.meshes[i].culledIn(InstanceCullViews::kLate)) return true;
    return false;
}

void PassOpaqueLate::declare(const SceneFrame& frame, PassIO& io) const {
    io.hdr({.indirect = frame.ssao});
    io.sample(frame.gpu.shadows.pool);
    io.sample(frame.gpu.shadows.moving);
}

void PassOpaqueLate::record(SceneFrame& frame) { recordOpaque(frame, InstanceCullViews::kLate); }

bool PassTranslucent::active(const SceneFrame& frame) const {
    return frame.renderer.debugView() != 6 && !frame.lists.translucent.empty();
}

void PassTranslucent::declare(const SceneFrame& frame, PassIO& io) const {
    io.hdr();
    io.sample(frame.gpu.targets.colorSnapshot);
    io.sample(frame.gpu.targets.depthSnapshot);
    // (Its draws light through the shadow pages' pool and the moving maps.)
    io.sample(frame.gpu.shadows.pool);
    io.sample(frame.gpu.shadows.moving);
}

void PassTranslucent::record(SceneFrame& frame) {
    const SceneCameraUniforms cam = frame.view.uniforms(&frame.renderer);
    const VkDescriptorBufferInfo camInfo = frame.gpu.device.frameUniform(&cam, sizeof(cam));
    const SceneDefaults& d = frame.gpu.defaults;
    const SceneTargets& t = frame.gpu.targets;
    VkDescriptorSet camSet = frame.gpu.device.frameSet(d.cameraLayout);
    SceneVkDescriptorWriter camWriter;
    camWriter.writeBuffer(0, camInfo.buffer, camInfo.range, camInfo.offset);
    camWriter.writeImage(1, t.colorSnapshot.view, d.sampler);
    camWriter.writeImage(2, t.depthSnapshot.view, t.depthSnapshot.sampler);
    camWriter.updateSet(frame.gpu.device.device(), camSet);

    const bool transIdView = frame.renderer.debugView() == 7;
    // (Drawn whole, not cut to chunks: a blend's order is its triangles'.)
    for (uint32_t i : frame.lists.translucent) {
        const MeshDraw& draw = frame.lists.meshes[i];
        MeshDraw md = draw.culledIn(0) ? draw.inView(0) : draw;
        if (transIdView) {
            const uint32_t nid = md.nodeId;
            md.push.emissive[0] = static_cast<float>(nid & 0xFFu) / 255.0f;
            md.push.emissive[1] = static_cast<float>((nid >> 8) & 0xFFu) / 255.0f;
            md.push.emissive[2] = static_cast<float>((nid >> 16) & 0xFFu) / 255.0f;
            md.push.emissive[3] = 1.0f;
        }
        frame.gpu.meshes.record(frame.cmd, frame.hdrTarget, camSet, frame.lightingSet, md);
    }
}

bool PassOverlay::active(const SceneFrame& frame) const {
    return frame.ldrResult &&
           (!frame.lists.overlay.empty() || frame.graph.hasGizmoProvider() || !gizmoIds_.empty());
}

void PassOverlay::declare(const SceneFrame& frame, PassIO& io) const {
    io.colorTarget(*frame.ldrResult);
    io.depthTarget(frame.gpu.targets.depth);
}

void PassOverlay::record(SceneFrame& frame) {
    SceneGpu& gpu = frame.gpu;
    VkCommandBuffer cmd = frame.cmd;
    SceneVkImage& color = *frame.ldrResult;
    SceneVkImage& depth = gpu.targets.depth;

    std::vector<MeshNode*> gizmos;
    if (frame.graph.hasGizmoProvider()) gizmos = frame.graph.gizmoMeshes();
    std::vector<uint32_t> ids;
    for (MeshNode* g : gizmos) {
        if (g) ids.push_back(g->id());
    }
    std::sort(ids.begin(), ids.end());
    std::vector<uint32_t> gone;
    std::set_difference(gizmoIds_.begin(), gizmoIds_.end(), ids.begin(), ids.end(), std::back_inserter(gone));
    if (!gone.empty()) gpu.resources.releaseNodes(gone);
    gizmoIds_ = std::move(ids);
    if (frame.lists.overlay.empty() && gizmoIds_.empty()) return;

    // The frame's camera without fog: the overlay keeps its authored colours.
    SceneCameraUniforms cam = frame.view.uniforms(&frame.renderer);
    std::fill(std::begin(cam.fogParams), std::end(cam.fogParams), 0.0f);
    std::fill(std::begin(cam.fogColor), std::end(cam.fogColor), 0.0f);
    const VkDescriptorBufferInfo camInfo = gpu.device.frameUniform(&cam, sizeof(cam));
    VkDescriptorSet cameraSet = gpu.device.frameSet(gpu.defaults.cameraLayout);
    SceneVkDescriptorWriter camWriter;
    camWriter.writeBuffer(0, camInfo.buffer, camInfo.range, camInfo.offset);
    camWriter.writeImage(1, gpu.defaults.black.view, gpu.defaults.sampler);
    camWriter.writeImage(2, gpu.defaults.black.view, gpu.defaults.nearestSampler);
    camWriter.updateSet(gpu.device.device(), cameraSet);

    VkRenderingAttachmentInfo colorAtt{};
    colorAtt.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
    colorAtt.imageView = color.view;
    colorAtt.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    colorAtt.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    colorAtt.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    VkRenderingAttachmentInfo depthAtt{};
    depthAtt.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
    depthAtt.imageView = depth.view;
    depthAtt.imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
    depthAtt.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    depthAtt.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    VkRenderingInfo info{};
    info.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
    info.renderArea = {{0, 0}, {color.width, color.height}};
    info.layerCount = 1;
    info.colorAttachmentCount = 1;
    info.pColorAttachments = &colorAtt;
    info.pDepthAttachment = &depthAtt;
    gpu.device.cmdBeginRendering(cmd, &info);
    const VkViewport viewport{0.0f, 0.0f, static_cast<float>(color.width), static_cast<float>(color.height), 0.0f,
                              1.0f};
    const VkRect2D scissor{{0, 0}, {color.width, color.height}};
    vkCmdSetViewport(cmd, 0, 1, &viewport);
    vkCmdSetScissor(cmd, 0, 1, &scissor);

    TargetFormat target = TargetFormat::colorOnly(color.format);
    target.depth = depth.format;
    for (uint32_t i : frame.lists.overlay) {
        MeshDraw draw = frame.lists.meshes[i];
        draw.translucent = true;   // blended, depth tested, no depth write
        draw.push.pbrParams[3] = static_cast<float>(
            (static_cast<uint32_t>(draw.push.pbrParams[3]) & ~mesh_flags::kReflectance) | mesh_flags::kTranslucent |
            mesh_flags::kDisplay);
        gpu.meshes.record(cmd, target, cameraSet, frame.lightingSet, draw);
    }

    for (MeshNode* gizmo : gizmos) {
        if (!gizmo || gizmo->mesh().empty()) continue;
        const GpuMesh* gm = gpu.resources.mesh(gizmo->id(), 0, gizmo->geometryGeneration(), gizmo->mesh());
        if (!gm) continue;
        MeshDraw draw;
        draw.kind = MeshKind::Static;
        draw.nodeId = gizmo->id();
        draw.vertices = gm->vertices.buffer;
        draw.indices = gm->indices.buffer;
        draw.indexCount = gm->indexCount;
        draw.translucent = true;
        draw.noDepthTest = true;   // handles stay on top
        std::memcpy(draw.push.model, frame.view.relative(gizmo->worldMatrix()).data, sizeof(draw.push.model));
        std::memcpy(draw.push.baseColor, gizmo->color(), sizeof(draw.push.baseColor));
        std::memcpy(draw.push.emissive, gizmo->emissiveColor(), 3 * sizeof(float));
        draw.push.emissive[3] = gizmo->emissive();
        draw.push.pbrParams[0] = 0.0f;   // metallic
        draw.push.pbrParams[1] = 1.0f;   // roughness
        draw.push.pbrParams[3] = static_cast<float>(mesh_flags::kUnlit | mesh_flags::kTranslucent | mesh_flags::kDisplay);
        gpu.meshes.record(cmd, target, cameraSet, frame.lightingSet, draw);
        frame.drewContent = true;
    }
    gpu.device.cmdEndRendering(cmd);
}

}  // namespace bro::scene::vk
