#include "video/hw/device.h"

#include "render/device_planes.h"
#include "render/vulkan_context.h"

#include <mutex>

namespace bro::video::hw {
namespace {

std::mutex g_mutex;

Device& current() {
    static Device device;
    return device;
}

VkVideoCodecOperationFlagsKHR operationOf(Codec codec) {
#ifdef VK_KHR_video_decode_av1
    if (codec == Codec::AV1) return VK_VIDEO_CODEC_OPERATION_DECODE_AV1_BIT_KHR;
#endif
#ifdef VK_KHR_video_decode_vp9
    if (codec == Codec::VP9) return VK_VIDEO_CODEC_OPERATION_DECODE_VP9_BIT_KHR;
#endif
    (void)codec;
    return 0;
}

} // namespace

void setDevice(render::VulkanContext* vulkan) {
    Device before;
    {
        std::lock_guard lock(g_mutex);
        Device& now = current();
        if (now.vulkan == vulkan) return;
        before = std::move(now);
        now = {};
        if (vulkan && vulkan->videoQueue()) now = {vulkan, std::make_shared<render::DevicePlanesPool>(*vulkan)};
    }
    if (before.pictures) before.pictures->close();
}

Device deviceFor(Codec codec) {
    std::lock_guard lock(g_mutex);
    const Device& now = current();
    if (!now.vulkan || !(now.vulkan->videoDecode().codecs & operationOf(codec))) return {};
    return now;
}

} // namespace bro::video::hw
