#pragma once

// The scene's meshes in the HDR scope, from this frame's draw lists
// (scene_draw_list.h), drawn by SceneMeshDrawer:
//
//   PassOpaque       the opaque meshes, into the G-buffer (the opaque scope:
//                    SceneTargets::gbuffer), which PassDeferredLight lights.
//                    Always runs, so the G-buffer scope (which clears it)
//                    always exists.
//   PassOpaqueLate   the instances of the opaque culled draws that this
//                    frame's depth shows in sight and PassOpaque, drawing
//                    those seen last frame, left out (pass_draw_counts.h):
//                    into the same targets, after the late cull.
//   PassTranslucent  alpha-blended meshes, far to near, after decals.
//   PassFleeting     with temporal antialiasing, the blended meshes marked
//                    fleeting (MeshNode::setFleeting), over the gathered
//                    frame and left out of its history.
//   PassOverlay      after tonemapping, into the LDR frame: the unlit meshes
//                    (so their authored colours are not tonemapped), depth
//                    tested against the scene without writing it, alpha
//                    blended, unfogged; then the editor's transform handles
//                    (SceneGraph's gizmo provider) on top of everything.
//                    Handles that stop being provided have their GPU meshes
//                    released.

#include "scene/vulkan/draw/scene_mesh_drawer.h"
#include "scene/vulkan/frame/scene_pass.h"
#include "scene/vulkan/frame/scene_vk_allocator.h"

#include <vulkan/vulkan.h>

#include <cstdint>
#include <vector>

namespace bro::scene::vk {

class PassOpaque final : public ScenePass {
public:
    const char* name() const override { return "opaque"; }
    bool setup(SceneGpu&) override { return true; }
    void declare(const SceneFrame& frame, PassIO& io) const override;
    void record(SceneFrame& frame) override;
    void cleanup(SceneGpu&) override {}
};

class PassOpaqueLate final : public ScenePass {
public:
    const char* name() const override { return "opaque-late"; }
    bool setup(SceneGpu&) override { return true; }
    bool active(const SceneFrame& frame) const override;
    void declare(const SceneFrame& frame, PassIO& io) const override;
    void record(SceneFrame& frame) override;
    void cleanup(SceneGpu&) override {}
};

/// The translucent draws' layers (SceneLayers): drawn, then lit, outside
/// the HDR target; PassTranslucentComposite blends them over it.
class PassTranslucent final : public ScenePass {
public:
    const char* name() const override { return "translucent"; }
    bool setup(SceneGpu&) override { return true; }
    bool active(const SceneFrame& frame) const override;
    void declare(const SceneFrame& frame, PassIO& io) const override;
    void record(SceneFrame& frame) override;
    void cleanup(SceneGpu&) override {}

    /// This frame's layers were made (begin succeeded); their camera set.
    VkDescriptorSet layersSet() const { return set_; }

private:
    VkDescriptorSet set_ = VK_NULL_HANDLE;
};

class PassTranslucentComposite final : public ScenePass {
public:
    explicit PassTranslucentComposite(PassTranslucent& layers) : layers_(layers) {}
    const char* name() const override { return "translucent-composite"; }
    bool setup(SceneGpu&) override { return true; }
    bool active(const SceneFrame& frame) const override;
    void declare(const SceneFrame& frame, PassIO& io) const override;
    void record(SceneFrame& frame) override;
    void cleanup(SceneGpu&) override {}

private:
    PassTranslucent& layers_;
};

class PassFleeting final : public ScenePass {
public:
    const char* name() const override { return "fleeting"; }
    bool setup(SceneGpu&) override { return true; }
    void resize(SceneGpu& gpu, uint32_t width, uint32_t height) override;
    bool active(const SceneFrame& frame) const override;
    void declare(const SceneFrame& frame, PassIO& io) const override;
    void record(SceneFrame& frame) override;
    void cleanup(SceneGpu& gpu) override;

private:
    SceneVkImage image_;   // the gathered frame with them over it: that frame itself is the next one's history
};

class PassOverlay final : public ScenePass {
public:
    const char* name() const override { return "overlay"; }
    bool setup(SceneGpu&) override { return true; }
    bool active(const SceneFrame& frame) const override;
    void declare(const SceneFrame& frame, PassIO& io) const override;
    void record(SceneFrame& frame) override;
    void cleanup(SceneGpu&) override {}

private:
    std::vector<uint32_t> gizmoIds_;   // the handles drawn last frame, sorted
};

}  // namespace bro::scene::vk
