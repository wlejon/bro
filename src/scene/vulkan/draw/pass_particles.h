#pragma once

// 3D particle systems: camera-facing quads, one instance per live particle
// (sorted back to front by the node), premultiplied-over or additive, soft
// against the opaque depth snapshot; never depth-writing.
//
// Without temporal antialiasing they draw in the HDR scope after the
// translucent meshes. With it they draw over the gathered frame (the
// `gathered` instance, after PassFleeting), unjittered and at the output's
// size, and leave no trace in its history: a particle is somewhere else each
// frame and writes no motion, so gathered it was held to the colours about
// it and a small mote (dust, an ember) faded to nothing.

#include "scene/vulkan/frame/scene_pass.h"
#include "scene/vulkan/frame/scene_vk_allocator.h"
#include "scene/vulkan/frame/scene_vk_target_format.h"

#include <vulkan/vulkan.h>

namespace bro::scene::vk {

class PassParticles final : public ScenePass {
public:
    explicit PassParticles(bool gathered = false) : gathered_(gathered) {}
    const char* name() const override { return gathered_ ? "particles-gathered" : "particles"; }
    bool lazySetup() const override { return true; }
    bool setup(SceneGpu& gpu) override;
    void resize(SceneGpu& gpu, uint32_t width, uint32_t height) override;
    bool active(const SceneFrame& frame) const override;
    void declare(const SceneFrame& frame, PassIO& io) const override;
    void record(SceneFrame& frame) override;
    void cleanup(SceneGpu& gpu) override;

private:
    /// Every live, unculled system's draw into the open rendering, through
    /// `cameraSet` into a target of `target`'s format.
    void drawSystems(SceneFrame& frame, VkDescriptorSet cameraSet, const TargetFormat& target);

    const bool gathered_;
    SceneVkImage image_;   // gathered: the gathered frame with them over it (that frame itself is the next one's history)
    /// draw/particles.bk's ParticlePush.
    struct alignas(16) Push {
        float model[16];
        float camRight[4];
        float camUp[4];
        float params[4];   // sheet cols, rows, textured, softness distance
    };

    VkPipeline pipeline(const TargetFormat& target, bool additive);

    SceneVkDevice* device_ = nullptr;
    VkDescriptorSetLayout materialLayout_ = VK_NULL_HANDLE;   // texture, scene depth
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkShaderModule vs_ = VK_NULL_HANDLE;
    VkShaderModule fs_ = VK_NULL_HANDLE;
    PipelineVariants pipelines_;
};

}  // namespace bro::scene::vk
