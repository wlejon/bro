#include "scene/vulkan/shadow/pass_shadow_history.h"

#include "scene/scene_renderer.h"
#include "scene/vulkan/frame/scene_frame.h"
#include "scene/vulkan/frame/scene_vk_device.h"
#include "util/log.h"

#include <cmath>
#include <cstring>

namespace bro::scene::vk {

SceneVkImage& PassShadowHistory::now(const SceneFrame& frame) const { return images_[frame.view.frameIndex & 1u]; }
SceneVkImage& PassShadowHistory::last(const SceneFrame& frame) const { return images_[~frame.view.frameIndex & 1u]; }

void PassShadowHistory::resize(SceneGpu& gpu, uint32_t width, uint32_t height) {
    have_ = false;
    for (SceneVkImage& image : images_) {
        gpu.allocator.destroyImage(image);
        if (!gpu.allocator.createStorageImage(width, height, 1, VK_FORMAT_R16G16B16A16_SFLOAT, image, false))
            LOG_ERROR("PassShadowHistory: Failed creating an image (%ux%u)", width, height);
    }
}

void PassShadowHistory::cleanup(SceneGpu& gpu) {
    for (SceneVkImage& image : images_) gpu.allocator.destroyImage(image);
    have_ = false;
}

void PassShadowHistory::declare(const SceneFrame& frame, PassIO& io) const { io.transferDst(now(frame)); }

void PassShadowHistory::record(SceneFrame& frame) {
    const SceneVkImage& image = now(frame);
    if (!image.isValid()) return;
    const VkClearColorValue none{};
    const VkImageSubresourceRange all{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdClearColorImage(frame.cmd, image.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &none, 1, &all);

    const SceneView& view = frame.view;
    const double time = frame.renderer.windTimeExact();
    const double dt = time - lastTime_;
    const bool follows = have_ && view.frameIndex == lastIndex_ + 1;
    const bromath::Vec3 delta = view.eye - prevEye_ +
                                bromath::Vec3{static_cast<float>(view.origin[0] - prevOrigin_[0]),
                                              static_cast<float>(view.origin[1] - prevOrigin_[1]),
                                              static_cast<float>(view.origin[2] - prevOrigin_[2])};
    Uniforms u{};
    // Moved as this render's picture is (SceneView::jitterBy): a still view's
    // surface finds itself at its own pixel, whatever the jitters were.
    bromath::Mat4 before = prevViewProj_;
    for (int c = 0; c < 4; ++c) {
        before.at(0, c) += 2.0f * view.jitter[0] / static_cast<float>(view.width) * before.at(3, c);
        before.at(1, c) += 2.0f * view.jitter[1] / static_cast<float>(view.height) * before.at(3, c);
    }
    std::memcpy(u.prevViewProj, before.data, sizeof(u.prevViewProj));
    u.eyeDelta[0] = delta.x;
    u.eyeDelta[1] = delta.y;
    u.eyeDelta[2] = delta.z;
    u.eyeDelta[3] = follows ? 1.0f : 0.0f;
    // Another render of the same moment is that moment's as it is: nothing
    // eases, and the same view gives the same pixels.
    const bool runs = dt > 1e-6;
    u.blend[0] = runs ? 1.0f - std::exp(static_cast<float>(-dt) / kFade) : 1.0f;
    // (The golden ratio's multiples: any few renders in a row spread evenly.)
    u.blend[1] = runs ? static_cast<float>(std::fmod(static_cast<double>(view.frameIndex & 0xFFFFu) * 0.6180339887498949, 1.0)) : 0.0f;
    block_ = frame.gpu.device.frameUniform(&u, sizeof(u));

    have_ = true;
    lastIndex_ = view.frameIndex;
    lastTime_ = time;
    prevViewProj_ = view.steadyViewProj;
    prevEye_ = view.eye;
    prevOrigin_ = view.origin;
}

}  // namespace bro::scene::vk
