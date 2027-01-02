#include "scene/vulkan/shadow/pass_shadow.h"

#include "scene/vulkan/frame/scene_frame.h"
#include "scene/vulkan/frame/scene_gpu_timer.h"
#include "scene/vulkan/frame/scene_view.h"
#include "scene/vulkan/frame/scene_vk_device.h"
#include "scene/vulkan/shadow/scene_caster_drawer.h"
#include "scene/vulkan/shadow/scene_shadow_pages.h"

#include <algorithm>

namespace bro::scene::vk {

namespace {

// Slope-scaled polygon offset on the conventional [0,1] shadow depth: the big
// hammer against acne across the slopes a light sees. The receivers add a
// texel-sized normal offset and bias on top (common/lighting.bk). Only a
// two-sided caster stores faces the light sees. A closed one stores its far
// side, which no light reaches: pushing that away from the light would push it
// through the ground it nearly touches, and light would show there.
constexpr float kDepthBiasConstant = 4.0f;
constexpr float kDepthBiasSlope = 2.0f;

void setCasterBias(VkCommandBuffer cmd, bool twoSided) {
    vkCmdSetDepthBias(cmd, twoSided ? kDepthBiasConstant : 0.0f, 0.0f, twoSided ? kDepthBiasSlope : 0.0f);
}

/// A view's rect of the scratch target, its pages and their border.
VkRect2D viewRect(const ShadowViewPlan& v) {
    return {{v.scratchX, v.scratchY}, {static_cast<uint32_t>(v.texelsW), static_cast<uint32_t>(v.texelsH)}};
}

}  // namespace

bool PassShadow::active(const SceneFrame& frame) const {
    // Pages that failed to allocate draw nothing.
    const ShadowPlan& plan = frame.renderer.shadowPlan();
    return frame.gpu.shadows.ready() && plan.viewCount > 0;
}

void PassShadow::declare(const SceneFrame& frame, PassIO& io) const {
    io.depthTarget(frame.gpu.shadows.scratch);
    if (frame.renderer.shadowPlan().movingSize > 0) io.depthTarget(frame.gpu.shadows.moving);
}

void PassShadow::drawView(SceneFrame& frame, VkCommandBuffer cmd, int index) {
    const ShadowPlan& plan = frame.renderer.shadowPlan();
    const ShadowViewPlan& view = plan.views[index];
    const VkRect2D rect = viewRect(view);
    const VkViewport viewport{static_cast<float>(rect.offset.x), static_cast<float>(rect.offset.y),
                              static_cast<float>(rect.extent.width), static_cast<float>(rect.extent.height), 0.0f, 1.0f};
    vkCmdSetViewport(cmd, 0, 1, &viewport);
    vkCmdSetScissor(cmd, 0, 1, &rect);
    // The draws are relative to the frame's eye, the view to the plan's
    // (the same eye unless a caller re-planned in between).
    const bromath::Mat4 lightViewProj = toVulkanClip(rebased(view.relViewProj, frame.view.eye - plan.origin));
    const bool culling = frame.renderer.cullingFrustum() != nullptr;
    // The timed passes' names: the moving maps' casters by kind and the
    // pages' by kind, a run of draws under one name marked once as it ends.
    static constexpr const char* kMoving[kMeshKindCount] = {
        "shadow:moving:static", "shadow:moving:instanced", "shadow:moving:skinned", "shadow:moving:scatter",
        "shadow:moving:tube",   "shadow:moving:veg",       "shadow:moving:instancedVeg"};
    static constexpr const char* kPages[kMeshKindCount] = {
        "shadow:pages:static", "shadow:pages:instanced", "shadow:pages:skinned", "shadow:pages:scatter",
        "shadow:pages:tube",   "shadow:pages:veg",       "shadow:pages:instancedVeg"};
    const char* run = nullptr;
    int bias = -1;   // the sidedness it is set for
    SceneCasterDrawer::Bound bound;
    for (const MeshDraw& draw : frame.lists.meshes) {
        if (!draw.castsShadow || !shadowCastsInto(view, draw.shadowMotion, draw.shadowRange)) continue;
        if (draw.emptyIn(1 + index) ||
            (culling && !draw.reaches(view.frustum, frame.view.frameIndex))) {
            frame.stats.shadowCulled++;
            continue;
        }
        frame.stats.shadowDrawn++;
        const char* label = (view.kind != ShadowViewKind::Pages ? kMoving : kPages)[static_cast<int>(draw.kind)];
        if (frame.timer && run && run != label) frame.timer->mark(cmd, run);
        run = label;
        if (bias != static_cast<int>(draw.twoSided)) setCasterBias(cmd, draw.twoSided);
        bias = draw.twoSided;
        // (A culled draw casts the instances this view holds.)
        if (draw.culledIn(1 + index))
            frame.gpu.casters.draw(frame, cmd, lightViewProj, draw.inView(1 + index), culling ? &view.frustum : nullptr,
                                   SceneCasterDrawer::Mode::Caster, &bound);
        else
            frame.gpu.casters.draw(frame, cmd, lightViewProj, draw, culling ? &view.frustum : nullptr,
                                   SceneCasterDrawer::Mode::Caster, &bound);
    }
    if (frame.timer && run) frame.timer->mark(cmd, run);
}

void PassShadow::record(SceneFrame& frame) {
    recordApart(frame, frame.cmd);
    joined(frame);
}

bool PassShadow::apart(const SceneFrame& frame) const {
    // (A voxel world's shadow draws into the same targets, next.)
    return std::none_of(frame.lists.nodes.begin(), frame.lists.nodes.end(),
                        [](const SceneNode* n) { return n->type() == SceneNode::Type::VoxelWorld; });
}

void PassShadow::joined(SceneFrame& frame) {
    if (lacking_) frame.renderer.shadowPages().drewLacking();
    lacking_ = false;
}

void PassShadow::recordApart(SceneFrame& frame, VkCommandBuffer cmd) {
    const ShadowPlan& plan = frame.renderer.shadowPlan();

    // Depth into `target`, cleared whole first (the moving atlas) or rect
    // by rect as each view is drawn (the scratch target).
    const auto begin = [&](const SceneVkImage& target, bool clear) {
        VkRenderingAttachmentInfo depth{};
        depth.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
        depth.imageView = target.view;
        depth.imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
        depth.loadOp = clear ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
        depth.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        depth.clearValue.depthStencil = {1.0f, 0};
        VkRenderingInfo info{};
        info.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
        info.renderArea = {{0, 0}, {target.width, target.height}};
        info.layerCount = 1;
        info.pDepthAttachment = &depth;
        frame.gpu.device.cmdBeginRendering(cmd, &info);
    };

    // The sun's moving maps: what moves and what sways, every frame.
    if (plan.movingSize > 0) {
        begin(frame.gpu.shadows.moving, true);
        for (int v = 0; v < plan.viewCount; ++v)
            if (plan.views[v].kind != ShadowViewKind::Pages) drawView(frame, cmd, v);
        frame.gpu.device.cmdEndRendering(cmd);
        if (frame.timer) frame.timer->mark(cmd, "shadow:moving");
    }
    if (plan.staticPages == 0) return;

    begin(frame.gpu.shadows.scratch, false);
    const auto clearView = [&](int v) {
        VkClearAttachment clear{};
        clear.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
        clear.clearValue.depthStencil = {1.0f, 0};
        const VkClearRect clearRect{viewRect(plan.views[v]), 0, 1};
        vkCmdClearAttachments(cmd, 1, &clear, 1, &clearRect);
    };

    // The pages redrawn into the cache, all their casters at once: the
    // world service's jobs, each kind's views timed as its span with their
    // units (shadowViewUnits).
    {
        const auto drawKind = [&](int kind, bool plants, uint32_t pages, double units) {
            if (pages == 0) return;
            const bool stamped =
                frame.timer && kind >= 0 && frame.timer->beginSpan(cmd, static_cast<uint32_t>(kind), false);
            for (int v = 0; v < plan.viewCount; ++v) {
                if (plan.views[v].kind != ShadowViewKind::Pages || (plan.views[v].plants == ShadowPlants::All) != plants)
                    continue;
                if (plan.views[v].part != ShadowPart::Over) clearView(v);   // (else its still depth is there)
                drawView(frame, cmd, v);
            }
            if (stamped) frame.timer->endSpan(cmd, static_cast<uint32_t>(kind), false, units);
        };
        const uint32_t stillPages = plan.staticPages - plan.plantPages;
        // A caster skipped for a pipeline not yet in is missing from the
        // pages drawn now: they are drawn again once a frame skips nothing.
        const int skipsBefore = pipeline_async::skips();
        drawKind(frame.gpu.shadows.stillKind(), false, stillPages, plan.stillUnits);
        drawKind(frame.gpu.shadows.kind(), true, plan.plantPages, plan.plantUnits);
        if (pipeline_async::skips() != skipsBefore) lacking_ = true;
        if (frame.timer) frame.timer->mark(cmd, "shadow:pages");
    }

    frame.gpu.device.cmdEndRendering(cmd);
}

}  // namespace bro::scene::vk
