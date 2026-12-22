#include "scene/vulkan/draw/pass_mesh.h"

#include "render/vulkan_util.h"

#include "scene/nodes/mesh_node.h"
#include "scene/scene_graph.h"
#include "scene/vulkan/frame/scene_defaults.h"
#include "scene/vulkan/frame/scene_frame.h"
#include "scene/vulkan/frame/scene_frame_graph.h"
#include "scene/vulkan/frame/scene_gpu_resources.h"
#include "scene/vulkan/frame/scene_gpu_timer.h"
#include "scene/vulkan/draw/scene_mesh_drawer.h"
#include "scene/vulkan/frame/scene_targets.h"
#include "scene/vulkan/lighting/scene_layers.h"
#include "scene/vulkan/shadow/scene_shadow_pages.h"
#include "scene/vulkan/frame/scene_vk_descriptors.h"
#include "scene/vulkan/frame/scene_vk_device.h"

#include <algorithm>
#include <cstring>
#include <iterator>
#include <vector>

namespace bro::scene::vk {

void PassOpaque::declare(const SceneFrame& frame, PassIO& io) const {
    io.hdr({.gbuffer = true});
    // (A hook may read the shadow pages' pool and the moving maps.)
    io.sample(frame.gpu.shadows.pool);
    io.sample(frame.gpu.shadows.moving);
}

namespace {

// The opaque draws as the camera's region `view` holds them (0: every draw,
// a culled one its first region; kLate: the culled draws' second regions).
void recordOpaque(SceneFrame& frame, int view) {
    // The draws' time when the passes are timed (SceneGpuTimer), by kind: a
    // run of one kind has one mark, since a scene may have more draws than
    // the timer has marks.
    static constexpr const char* kKind[kMeshKindCount] = {
        "opaque:static", "opaque:instanced", "opaque:skinned", "opaque:scatter", "opaque:tube",
        "opaque:vegetation", "opaque:instancedVegetation"};
    const SceneMeshDrawer::ChunkCull cull{frame.renderer.cullingFrustum(), frame.view.eye, true};
    const bool idView = frame.renderer.debugView() == 6;
    const bool transIdView = frame.renderer.debugView() == 7;
    SceneMeshDrawer& meshes = frame.gpu.meshes;
    const char* run = nullptr;
    for (uint32_t i : frame.lists.opaque) {
        const MeshDraw& draw = frame.lists.meshes[i];
        if (draw.emptyIn(view) || (view != 0 && !draw.culledIn(view))) continue;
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
        const char* label = draw.timerLabel ? draw.timerLabel : kKind[static_cast<int>(draw.kind)];
        if (frame.timer && run && run != label) frame.timer->mark(frame.cmd, run);
        run = label;
        // (A culled draw draws the instances the camera holds.)
        meshes.record(frame.cmd, frame.hdrTarget, frame.cameraSet, frame.lightingSet, d, &cull);
    }
    if (frame.timer && run) frame.timer->mark(frame.cmd, run);
}

}  // namespace

void PassOpaque::record(SceneFrame& frame) { recordOpaque(frame, 0); }

bool PassOpaqueLate::active(const SceneFrame& frame) const {
    for (uint32_t i : frame.lists.opaque)
        if (frame.lists.meshes[i].culledIn(InstanceCullViews::kLate)) return true;
    return false;
}

void PassOpaqueLate::declare(const SceneFrame& frame, PassIO& io) const {
    io.hdr({.gbuffer = true});
    io.sample(frame.gpu.shadows.pool);
    io.sample(frame.gpu.shadows.moving);
}

void PassOpaqueLate::record(SceneFrame& frame) { recordOpaque(frame, InstanceCullViews::kLate); }

bool PassTranslucent::active(const SceneFrame& frame) const {
    return frame.renderer.debugView() != 6 && !frame.lists.translucent.empty();
}

namespace {

// Slot 0 with the frame's lighting set, then each probe's with its own.
std::vector<VkDescriptorSet> slotLightingSets(const SceneFrame& frame) {
    std::vector<VkDescriptorSet> sets{frame.lightingSet};
    sets.insert(sets.end(), frame.probeLightingSets.begin(), frame.probeLightingSets.end());
    return sets;
}

}  // namespace

void PassTranslucent::declare(const SceneFrame& frame, PassIO& io) const {
    // (Its draws append to the layers, no target; read what a hook samples.)
    io.sample(frame.gpu.targets.colorSnapshot);
    io.sample(frame.gpu.targets.depthSnapshot);
    // (The layers light through the shadow pages' pool and the moving maps.)
    io.sample(frame.gpu.shadows.pool);
    io.sample(frame.gpu.shadows.moving);
}

void PassTranslucent::record(SceneFrame& frame) {
    set_ = VK_NULL_HANDLE;
    SceneLayers& layers = frame.gpu.layers;
    const SceneTargets& t = frame.gpu.targets;
    if (!layers.begin(frame.cmd, t.width(), t.height())) return;
    const SceneCameraUniforms cam = frame.view.uniforms(&frame.renderer);
    VkDescriptorSet camSet = layers.cameraSet(&cam, sizeof(cam), t.colorSnapshot.view, t.depthSnapshot.view);
    if (camSet == VK_NULL_HANDLE) return;

    layers.beginDraws(frame.cmd);
    const bool transIdView = frame.renderer.debugView() == 7;
    for (uint32_t i : frame.lists.translucent) {
        const MeshDraw& draw = frame.lists.meshes[i];
        if (draw.emptyIn(0)) continue;
        MeshDraw md = draw.culledIn(0) ? draw.inView(0) : draw;
        if (transIdView) {
            const uint32_t nid = md.nodeId;
            md.push.emissive[0] = static_cast<float>(nid & 0xFFu) / 255.0f;
            md.push.emissive[1] = static_cast<float>((nid >> 8) & 0xFFu) / 255.0f;
            md.push.emissive[2] = static_cast<float>((nid >> 16) & 0xFFu) / 255.0f;
            md.push.emissive[3] = 1.0f;
        }
        frame.gpu.meshes.record(frame.cmd, SceneLayers::drawTarget(), camSet, frame.lightingSet, md);
    }
    layers.endDraws(frame.cmd);
    layers.light(frame.cmd, camSet, slotLightingSets(frame));
    set_ = camSet;
}

bool PassTranslucentComposite::active(const SceneFrame& frame) const {
    return layers_.active(frame);
}

void PassTranslucentComposite::declare(const SceneFrame&, PassIO& io) const {
    io.hdr();
}

void PassTranslucentComposite::record(SceneFrame& frame) {
    if (layers_.layersSet() == VK_NULL_HANDLE) return;
    frame.gpu.layers.composite(frame.cmd, frame.hdrTarget, layers_.layersSet());
}

bool PassFleeting::active(const SceneFrame& frame) const { return frame.temporal && !frame.lists.fleeting.empty(); }

void PassFleeting::declare(const SceneFrame& frame, PassIO& io) const {
    io.transferSrc(*frame.hdrResult);
    io.sample(frame.gpu.targets.colorSnapshot);
    io.sample(frame.gpu.targets.depthSnapshot);
    io.sample(frame.gpu.shadows.pool);
    io.sample(frame.gpu.shadows.moving);
}

void PassFleeting::record(SceneFrame& frame) {
    VkCommandBuffer cmd = frame.cmd;
    SceneVkImage& from = *frame.hdrResult;
    if (!image_.isValid() &&
        !frame.gpu.allocator.createImage(from.width, from.height, SceneTargets::kHdrFormat,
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
    const SceneTargets& t = frame.gpu.targets;
    frame.gpu.layers.over(cmd, image_, &cam, sizeof(cam), t.colorSnapshot.view, t.depthSnapshot.view,
                          slotLightingSets(frame), [&](VkDescriptorSet set) {
        for (uint32_t i : frame.lists.fleeting) {
            const MeshDraw& draw = frame.lists.meshes[i];
            if (draw.emptyIn(0)) continue;
            frame.gpu.meshes.record(cmd, SceneLayers::drawTarget(), set, frame.lightingSet,
                                    draw.culledIn(0) ? draw.inView(0) : draw);
        }
    });
    SceneFrameGraph::transition(cmd, image_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    frame.hdrResult = &image_;
}

void PassFleeting::resize(SceneGpu& gpu, uint32_t, uint32_t) { gpu.allocator.destroyImage(image_); }

void PassFleeting::cleanup(SceneGpu& gpu) { gpu.allocator.destroyImage(image_); }

bool PassOverlay::active(const SceneFrame& frame) const {
    return frame.ldrResult &&
           (!frame.lists.overlay.empty() || frame.graph.hasGizmoProvider() || !gizmoIds_.empty());
}

void PassOverlay::declare(const SceneFrame& frame, PassIO& io) const {
    io.colorTarget(*frame.ldrResult);
    // (Its draws are layers hidden behind the opaque depth, lit through the
    // shadow pages, composited over the LDR result.)
    io.sample(frame.gpu.targets.depthSnapshot);
    io.sample(frame.gpu.shadows.pool);
    io.sample(frame.gpu.shadows.moving);
}

void PassOverlay::record(SceneFrame& frame) {
    SceneGpu& gpu = frame.gpu;
    VkCommandBuffer cmd = frame.cmd;
    SceneVkImage& color = *frame.ldrResult;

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
    // (Drawn over the gathered frame: unjittered, at the output's size.)
    SceneView over = frame.view.steady();
    over.width = color.width;
    over.height = color.height;
    SceneCameraUniforms cam = over.uniforms(&frame.renderer);
    std::fill(std::begin(cam.fogParams), std::end(cam.fogParams), 0.0f);
    std::fill(std::begin(cam.fogColor), std::end(cam.fogColor), 0.0f);
    const std::vector<VkDescriptorSet> lightingSets = slotLightingSets(frame);
    // The overlay's meshes (hidden behind the opaque depth), then the gizmo
    // handles over them (hidden behind nothing: they stay on top).
    auto round = [&](VkImageView depth, auto&& draws) {
        gpu.layers.over(cmd, color, &cam, sizeof(cam), VK_NULL_HANDLE, depth, lightingSets, draws);
    };

    const TargetFormat target = SceneLayers::drawTarget();
    if (!frame.lists.overlay.empty()) round(gpu.targets.depthSnapshot.view, [&](VkDescriptorSet cameraSet) {
        for (uint32_t i : frame.lists.overlay) {
            MeshDraw draw = frame.lists.meshes[i];
            draw.translucent = true;
            draw.push.pbrParams[3] = static_cast<float>(
                (static_cast<uint32_t>(draw.push.pbrParams[3]) & ~mesh_flags::kReflectance) |
                mesh_flags::kTranslucent | mesh_flags::kDisplay);
            gpu.meshes.record(cmd, target, cameraSet, frame.lightingSet, draw);
        }
    });

    if (!gizmos.empty()) {
        if (!frame.lists.overlay.empty()) {
            // Separate the overlay's color-attachment writes from the gizmos'
            // LOAD_OP_LOAD color-attachment pass on the same LDR image.
            render::cmdMemoryBarrier(
                cmd,
                VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
        }
        round(VK_NULL_HANDLE, [&](VkDescriptorSet cameraSet) {
        for (MeshNode* gizmo : gizmos) {
            if (!gizmo || gizmo->mesh().empty()) continue;
            const GpuMesh* gm = gpu.resources.mesh(gizmo->id(), 0, gizmo->geometryGeneration(), gizmo->mesh());
            if (!gm) continue;
            MeshDraw draw;
            draw.kind = MeshKind::Static;
            draw.nodeId = gizmo->id();
            draw.vertices = gm->vertices.buffer;
            draw.geometry = gm->generation;
            draw.indices = gm->indices.buffer;
            draw.indexCount = gm->indexCount;
            draw.translucent = true;
            std::memcpy(draw.push.model, frame.view.relative(gizmo->worldMatrix()).data, sizeof(draw.push.model));
            std::memcpy(draw.push.baseColor, gizmo->color(), sizeof(draw.push.baseColor));
            std::memcpy(draw.push.emissive, gizmo->emissiveColor(), 3 * sizeof(float));
            draw.push.emissive[3] = gizmo->emissive();
            draw.push.pbrParams[0] = 0.0f;   // metallic
            draw.push.pbrParams[1] = 1.0f;   // roughness
            draw.push.pbrParams[3] =
                static_cast<float>(mesh_flags::kUnlit | mesh_flags::kTranslucent | mesh_flags::kDisplay);
            gpu.meshes.record(cmd, target, cameraSet, frame.lightingSet, draw);
            frame.drewContent = true;
        }
        });
    }
}

}  // namespace bro::scene::vk
