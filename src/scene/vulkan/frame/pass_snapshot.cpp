#include "scene/vulkan/frame/pass_snapshot.h"

#include "scene/vulkan/frame/scene_frame.h"
#include "scene/vulkan/frame/scene_targets.h"

namespace bro::scene::vk {

namespace {

void copyWhole(VkCommandBuffer cmd, const SceneVkImage& src, const SceneVkImage& dst, VkImageAspectFlags aspect) {
    VkImageCopy region{};
    region.srcSubresource = {aspect, 0, 0, 1};
    region.dstSubresource = {aspect, 0, 0, 1};
    region.extent = {src.width, src.height, 1};
    vkCmdCopyImage(cmd, src.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst.image,
                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
}

}  // namespace

// Every frame: the deferred light rebuilds the opaque surfaces' positions
// from it (PassDeferredLight).
bool PassDepthSnapshot::active(const SceneFrame&) const { return true; }

void PassDepthSnapshot::declare(const SceneFrame& frame, PassIO& io) const {
    io.transferSrc(frame.gpu.targets.depth);
    io.transferDst(frame.gpu.targets.depthSnapshot);
}

void PassDepthSnapshot::record(SceneFrame& frame) {
    copyWhole(frame.cmd, frame.gpu.targets.depth, frame.gpu.targets.depthSnapshot, VK_IMAGE_ASPECT_DEPTH_BIT);
}

bool PassColorSnapshot::active(const SceneFrame& frame) const {
    return frame.ssr || !frame.lists.translucent.empty() || !frame.lists.fleeting.empty();
}

void PassColorSnapshot::declare(const SceneFrame& frame, PassIO& io) const {
    io.transferSrc(frame.gpu.targets.hdr);
    io.transferDst(frame.gpu.targets.colorSnapshot);
}

void PassColorSnapshot::record(SceneFrame& frame) {
    copyWhole(frame.cmd, frame.gpu.targets.hdr, frame.gpu.targets.colorSnapshot, VK_IMAGE_ASPECT_COLOR_BIT);
}

}  // namespace bro::scene::vk
