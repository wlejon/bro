#pragma once

// Temporal antialiasing and upsampling (SceneRenderer::setTemporalAA;
// post/temporal.bk): the lit frame, drawn through a camera moved by a part of
// a pixel a render (SceneView::jitterBy), gathered over the renders into an
// image of the output's size. The post chain reads that image
// (SceneFrame::hdrResult) in place of targets.hdr.
//
// A surface is found again by the camera's motion and its own, which the mesh
// stages write to the G-buffer (SceneTargets::kGBufferMotion): its node's and
// its bones' (NodeMotion), and its vertex hook's (run at the last render's
// time too, SceneView::sinceLast). What moves in any
// other way keeps only what the render's colours about it allow. The render is
// the size of the targets' G-buffer, SceneRenderer::temporalScale() of the
// output's a side.

#include "scene/vulkan/frame/scene_pass.h"

#include <bromath/mat.h>
#include <bromath/vec.h>

#include <vulkan/vulkan.h>

#include <array>

namespace bro::scene::vk {

class PassPostFx;

class PassTemporal final : public ScenePass {
public:
    /// The jitter of render `index`, in pixels of the render (-0.5..0.5 a
    /// side): Halton's points, as many as fill an output pixel of a render
    /// `scale` its size evenly.
    static std::array<float, 2> jitter(uint32_t index, float scale);

    const char* name() const override { return "temporal"; }
    bool setup(SceneGpu& gpu) override;
    void resize(SceneGpu& gpu, uint32_t width, uint32_t height) override;
    bool active(const SceneFrame& frame) const override;
    void declare(const SceneFrame& frame, PassIO& io) const override;
    void record(SceneFrame& frame) override;
    void cleanup(SceneGpu& gpu) override;

    /// Whose exposure the colours are mixed at (last render's).
    void readExposure(const PassPostFx& post) { post_ = &post; }

private:
    struct Uniforms {
        float invViewProj[16];
        float prevViewProj[16];
        float eyeDelta[4];
        float frame[4];
        float output[4];
    };

    SceneVkDevice* device_ = nullptr;
    const PassPostFx* post_ = nullptr;
    VkSampler sampler_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout setLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkPipeline pipeline_ = VK_NULL_HANDLE;
    // The gathered colour and the samples' worth it holds, this render's and
    // last render's. Made on first use.
    mutable SceneVkImage color_[2];
    mutable SceneVkImage held_[2];
    uint32_t current_ = 0;
    bool have_ = false;
    uint32_t lastIndex_ = 0;
    bromath::Mat4 prevViewProj_;
    bromath::Vec3 prevEye_{0.0f, 0.0f, 0.0f};
    std::array<double, 3> prevOrigin_{0.0, 0.0, 0.0};
};

}  // namespace bro::scene::vk
