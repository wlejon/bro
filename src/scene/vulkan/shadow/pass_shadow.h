#pragma once

// The shadow views a frame draws (SceneRenderer's ShadowPlan; world/
// shadow_plan.h, world/shadow_pages.h), each its casters drawn depth-only
// into its rect of its target. Two kinds:
//  - the sun's moving maps (ShadowViewKind::Moving, Sway), drawn every
//    frame into the moving atlas (SceneShadowPages::moving), cleared first:
//    the cascades take what moves (skinned meshes, custom vertex chunks, a
//    caster changing, one settling), the swaying map what sways near the
//    eye. The lit shaders multiply them into the cached shadow.
//  - a rect of pages redrawn into the cache (ShadowViewKind::Pages), into
//    the scratch target (SceneShadowPages::scratch), cleared and drawn with
//    what holds still (and what sways where its sway does not show; all of
//    a local light's casters, or what moves alone over the page's still
//    depth, copied in first: PassShadowCopyIn), then copied into the pool
//    (PassShadowCopy), timed as the world service's span of shadow pages.
// Static, instanced (batched too), skinned and branch-tube casters (scatter
// leaves only when they carry vegetation records), drawn by the shared
// caster drawer (scene_caster_drawer.h: the colour pass's sways and custom
// vertex chunks, alpha cutouts). Casters are tested against each view's
// light volume, never the camera's: an off-screen caster still shadows what
// is on screen.

#include "scene/vulkan/frame/scene_pass.h"

#include <vulkan/vulkan.h>

namespace bro::scene::vk {

class PassShadow final : public ScenePass {
public:
    const char* name() const override { return "shadow"; }
    bool setup(SceneGpu&) override { return true; }
    bool active(const SceneFrame& frame) const override;
    void declare(const SceneFrame& frame, PassIO& io) const override;
    void record(SceneFrame& frame) override;
    bool apart(const SceneFrame& frame) const override;
    void recordApart(SceneFrame& frame, VkCommandBuffer cmd) override;
    void joined(SceneFrame& frame) override;
    void cleanup(SceneGpu&) override {}

private:
    /// View `index`'s casters (its rect's viewport).
    void drawView(SceneFrame& frame, VkCommandBuffer cmd, int index);
    bool lacking_ = false;   // a caster of this frame's pages was skipped
};

}  // namespace bro::scene::vk
