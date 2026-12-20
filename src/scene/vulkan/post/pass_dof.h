#pragma once

// Depth of field on the HDR image, before bloom and tonemapping: at half
// resolution each pixel keeps how far out of focus it is (from the depth
// snapshot), then the lens's disc is gathered about each, nothing sharp
// spreading and the far blur stopping at what is sharp before it. That is
// composited with the sharp image into dofHdr, the frame's hdrResult from
// there on. It runs on each render before PassTemporal gathers them, on the
// depth that render was drawn with; what is drawn over the gathered frame
// (PassFleeting, the particles) is not blurred.

#include "scene/vulkan/frame/scene_pass.h"

#include <vulkan/vulkan.h>

namespace bro::scene::vk {

class PassDoF final : public ScenePass {
public:
    const char* name() const override { return "depth-of-field"; }
    bool lazySetup() const override { return true; }
    bool setup(SceneGpu& gpu) override;
    void resize(SceneGpu& gpu, uint32_t width, uint32_t height) override;
    bool active(const SceneFrame& frame) const override;
    void declare(const SceneFrame& frame, PassIO& io) const override;
    void record(SceneFrame& frame) override;
    void cleanup(SceneGpu& gpu) override;

private:
    SceneVkDevice* device_ = nullptr;
    VkSampler sampler_ = VK_NULL_HANDLE;   // linear, clamp
    struct Stage {
        VkDescriptorSetLayout set = VK_NULL_HANDLE;
        VkPipelineLayout layout = VK_NULL_HANDLE;
        VkPipeline pipeline = VK_NULL_HANDLE;
    };
    Stage halve_, gather_, composite_;
    SceneVkImage half_;    // half-res: colour, and how far out of focus (-1 near .. 1 far)
    SceneVkImage blur_;    // half-res: the disc's, and how far the near blur covers
};

}  // namespace bro::scene::vk
