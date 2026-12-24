#pragma once

// The blended surfaces' layers (common/layers.bk): what a translucent or
// overlay draw leaves instead of blending itself, so it is lit by the one
// lighting every surface is (gbuffer::light). Each of its fragments in front
// of the opaque depth appends its G-buffer record to a list of its pixel's;
// then, outside any target, each probe slot's layers are lit in place with
// that slot's lighting set (lighting/layers_resolve.bk layers_light_frag);
// then the nearest 8 of a pixel are sorted and composited back to front, over
// the farther ones taken together, premultiplied, over the target
// (layers_composite_frag).
//
//   begin       empties the lists for a width x height target (outside
//               rendering); the pool of records grows (dropped ones show
//               for a frame) to what an earlier use took
//   cameraSet   a camera set the draws and the resolve bind: the uniforms,
//               the colour snapshot, the depth the draws are hidden behind
//               (black: none), the lists
//   beginDraws  a rendering of no attachment, for the draws (MeshDraws
//   endDraws    recorded with drawTarget())
//   light       lit, one draw a slot (outside rendering)
//   composite   into the open target
//
// The translucent pass and its composite (PassTranslucent,
// PassTranslucentComposite) use it into the HDR target, then the fleeting
// meshes (PassFleeting) over the frame temporal antialiasing gathered, then
// the overlay (PassOverlay) into the LDR result.

#include "scene/vulkan/frame/scene_vk_allocator.h"
#include "scene/vulkan/frame/scene_vk_target_format.h"

#include <vulkan/vulkan.h>

#include <cstdint>
#include <functional>
#include <span>

namespace bro::scene::vk {

class SceneVkDevice;
class SceneDefaults;

class SceneLayers {
public:
    /// The draws' target: no attachment.
    static TargetFormat drawTarget() { return TargetFormat{}; }

    /// Its stages begun on the compile pool (prefetchKernelStage), before the
    /// scene's setup compiles anything (layers_light_frag is a lighting's).
    static void prefetch();
    bool setup(SceneVkDevice& device, SceneVkAllocator& allocator, SceneDefaults& defaults);
    void cleanup();

    bool begin(VkCommandBuffer cmd, uint32_t width, uint32_t height);
    VkDescriptorSet cameraSet(const void* cameraUniforms, size_t size, VkImageView color, VkImageView depth);
    void beginDraws(VkCommandBuffer cmd);
    void endDraws(VkCommandBuffer cmd);
    void light(VkCommandBuffer cmd, VkDescriptorSet cameraSet, std::span<const VkDescriptorSet> lightingSets);
    void composite(VkCommandBuffer cmd, const TargetFormat& target, VkDescriptorSet cameraSet);
    /// A whole round of them over `image` (a colour attachment now), outside
    /// rendering: `draws` records the draws with the camera set it is given.
    void over(VkCommandBuffer cmd, SceneVkImage& image, const void* cameraUniforms, size_t size, VkImageView color,
              VkImageView depth, std::span<const VkDescriptorSet> lightingSets,
              const std::function<void(VkDescriptorSet)>& draws);

    /// The last use's lists (common/layers.bk), for a pass after it to read.
    VkBuffer heads() const { return heads_.buffer; }
    VkBuffer nodes() const { return nodes_.buffer; }

    /// Records the pool holds, and the most any of the last uses asked for.
    uint32_t capacity() const { return capacity_; }
    uint32_t mostTaken() const;
    /// Whether one of them dropped records that the next, its pool larger,
    /// will hold.
    bool overflowed() const;
    /// Uses so far.
    uint32_t uses() const { return use_; }

private:
    static constexpr uint32_t kRecordWords = 13;   // layers::RECORD_WORDS
    bool ensure(uint32_t width, uint32_t height, uint32_t records);

    SceneVkDevice* device_ = nullptr;
    SceneVkAllocator* allocator_ = nullptr;
    SceneDefaults* defaults_ = nullptr;
    SceneVkBuffer heads_;      // a word a pixel, then the records taken
    SceneVkBuffer nodes_;
    /// Host-visible: the records each of the last kUses took, a word each in
    /// turn (more than a frame's, so that a small use after a large one does
    /// not hide that the large one overflowed).
    static constexpr uint32_t kUses = 16;
    SceneVkBuffer taken_;
    uint32_t use_ = 0;
    uint32_t width_ = 0, height_ = 0;
    uint32_t capacity_ = 0;
    bool toldFull_ = false;    // the pool at its most dropped records: logged once
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkShaderModule vs_ = VK_NULL_HANDLE;
    VkShaderModule lightFs_ = VK_NULL_HANDLE;
    VkShaderModule compositeFs_ = VK_NULL_HANDLE;
    PipelineVariants lightPipelines_;
    PipelineVariants compositePipelines_;
};

}  // namespace bro::scene::vk
