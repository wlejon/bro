#include "video/decode_limits.h"

#ifndef __APPLE__
#include "render/vulkan_context.h"
#include "video/vulkan_decoder.h"
#endif

#include <algorithm>
#include <cstddef>
#include <mutex>

namespace bro::video {

namespace {

struct Speed {
    double pixels = 0.0, seconds = 0.0;
};
std::mutex g_mutex;
Speed g_speeds[3];   // VP8, VP9, AV1

int placeOf(Codec codec) {
    return codec == Codec::VP8 ? 0 : codec == Codec::VP9 ? 1 : codec == Codec::AV1 ? 2 : -1;
}

constexpr double kLeast = 30.0 * 640 * 360;   // pixels before the speed is told
constexpr double kMost = 5.0;                 // seconds, past which what is older counts for less

#ifndef __APPLE__

// Pixels a second by the levels of each codec's specification, in the order
// of Vulkan's enumerations of them.
constexpr double kH264[] = {   // MaxMBPS * 256
    380160, 768000, 1536000, 3041280, 3041280, 5068800, 5184000, 10368000, 27648000, 55296000, 62914560,
    62914560, 133693440, 150994944, 251658240, 530841600, 1069547520, 2139095040, 4278190080.0};
constexpr double kH265[] = {   // MaxLumaSr
    552960, 3686400, 7372800, 16588800, 33177600, 66846720, 133693440, 267386880, 534773760, 1069547520,
    1069547520, 2139095040, 4278190080.0};
constexpr double kAv1[] = {   // MaxDisplayRate; 2.2, 2.3 and the like are not defined, and are as the one before
    4423680, 8363520, 8363520, 8363520, 19975680, 31950720, 31950720, 31950720, 70778880, 141557760, 141557760,
    141557760, 267386880, 534773760, 1069547520, 1069547520, 1069547520, 2139095040, 4278190080.0, 4278190080.0};
constexpr double kVp9[] = {   // MaxLumaSampleRate
    829440, 2764800, 4608000, 9216000, 20736000, 36864000, 83558400, 160432128, 311951360, 588251136, 1176502272,
    1176502272, 2353004544.0, 4706009088.0};

template <size_t N>
double rateOf(const double (&levels)[N], int level) {
    return levels[std::clamp(level, 0, int(N) - 1)];
}

/// Whether the device decodes this; what it takes of it is in `codec` and `caps`.
template <class Capabilities>
bool ask(render::VulkanContext& vulkan, VkVideoCodecOperationFlagBitsKHR operation, const void* profile, int bitDepth,
         Capabilities& codec, VkVideoCapabilitiesKHR& caps) {
    const auto capabilities = reinterpret_cast<PFN_vkGetPhysicalDeviceVideoCapabilitiesKHR>(
        vkGetInstanceProcAddr(vulkan.instance(), "vkGetPhysicalDeviceVideoCapabilitiesKHR"));
    if (!capabilities || !(vulkan.videoDecode().codecs & operation)) return false;
    VkVideoProfileInfoKHR info{VK_STRUCTURE_TYPE_VIDEO_PROFILE_INFO_KHR, profile};
    info.videoCodecOperation = operation;
    info.chromaSubsampling = VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR;
    info.lumaBitDepth = info.chromaBitDepth = bitDepth == 8 ? VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR : VK_VIDEO_COMPONENT_BIT_DEPTH_10_BIT_KHR;
    VkVideoDecodeCapabilitiesKHR decode{VK_STRUCTURE_TYPE_VIDEO_DECODE_CAPABILITIES_KHR, &codec};
    caps = {VK_STRUCTURE_TYPE_VIDEO_CAPABILITIES_KHR, &decode};
    return capabilities(vulkan.physicalDevice(), &info, &caps) == VK_SUCCESS;
}

#endif

} // namespace

DeviceLimits deviceLimits(Codec codec, int bitDepth) {
    DeviceLimits out;
#ifdef __APPLE__
    // VideoToolbox, which says no more than that.
    out.decodes = (codec == Codec::H264 && bitDepth == 8) || (codec == Codec::H265 && bitDepth <= 10);
#else
    render::VulkanContext* const vulkan = videoDevice();
    if (!vulkan || !vulkan->videoQueue() || bitDepth > 10) return out;
    VkVideoCapabilitiesKHR caps{};
    if (codec == Codec::H264 && bitDepth == 8) {
        VkVideoDecodeH264ProfileInfoKHR profile{VK_STRUCTURE_TYPE_VIDEO_DECODE_H264_PROFILE_INFO_KHR};
        profile.stdProfileIdc = STD_VIDEO_H264_PROFILE_IDC_HIGH;
        VkVideoDecodeH264CapabilitiesKHR own{VK_STRUCTURE_TYPE_VIDEO_DECODE_H264_CAPABILITIES_KHR};
        out.decodes = ask(*vulkan, VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR, &profile, bitDepth, own, caps);
        out.pixelsPerSecond = rateOf(kH264, int(own.maxLevelIdc));
    } else if (codec == Codec::H265) {
        VkVideoDecodeH265ProfileInfoKHR profile{VK_STRUCTURE_TYPE_VIDEO_DECODE_H265_PROFILE_INFO_KHR};
        profile.stdProfileIdc = bitDepth == 8 ? STD_VIDEO_H265_PROFILE_IDC_MAIN : STD_VIDEO_H265_PROFILE_IDC_MAIN_10;
        VkVideoDecodeH265CapabilitiesKHR own{VK_STRUCTURE_TYPE_VIDEO_DECODE_H265_CAPABILITIES_KHR};
        out.decodes = ask(*vulkan, VK_VIDEO_CODEC_OPERATION_DECODE_H265_BIT_KHR, &profile, bitDepth, own, caps);
        out.pixelsPerSecond = rateOf(kH265, int(own.maxLevelIdc));
    }
#ifdef VK_KHR_video_decode_av1
    else if (codec == Codec::AV1) {
        VkVideoDecodeAV1ProfileInfoKHR profile{VK_STRUCTURE_TYPE_VIDEO_DECODE_AV1_PROFILE_INFO_KHR};
        profile.stdProfile = STD_VIDEO_AV1_PROFILE_MAIN;
        VkVideoDecodeAV1CapabilitiesKHR own{VK_STRUCTURE_TYPE_VIDEO_DECODE_AV1_CAPABILITIES_KHR};
        out.decodes = ask(*vulkan, VK_VIDEO_CODEC_OPERATION_DECODE_AV1_BIT_KHR, &profile, bitDepth, own, caps);
        out.pixelsPerSecond = rateOf(kAv1, int(own.maxLevel));
    }
#endif
#ifdef VK_KHR_video_decode_vp9
    else if (codec == Codec::VP9) {
        VkVideoDecodeVP9ProfileInfoKHR profile{VK_STRUCTURE_TYPE_VIDEO_DECODE_VP9_PROFILE_INFO_KHR};
        profile.stdProfile = bitDepth == 8 ? STD_VIDEO_VP9_PROFILE_0 : STD_VIDEO_VP9_PROFILE_2;
        VkVideoDecodeVP9CapabilitiesKHR own{VK_STRUCTURE_TYPE_VIDEO_DECODE_VP9_CAPABILITIES_KHR};
        out.decodes = ask(*vulkan, VK_VIDEO_CODEC_OPERATION_DECODE_VP9_BIT_KHR, &profile, bitDepth, own, caps);
        out.pixelsPerSecond = rateOf(kVp9, int(own.maxLevel));
    }
#endif
    if (!out.decodes) return {};
    out.minWidth = int(caps.minCodedExtent.width);
    out.minHeight = int(caps.minCodedExtent.height);
    out.maxWidth = int(caps.maxCodedExtent.width);
    out.maxHeight = int(caps.maxCodedExtent.height);
    // A driver may leave the level at the lowest there is, whatever it takes:
    // it is good for 30 of its largest pictures a second at least.
    out.pixelsPerSecond = std::max(out.pixelsPerSecond, 30.0 * out.maxWidth * out.maxHeight);
#endif
    return out;
}

double softwareSpeed(Codec codec) {
    const int at = placeOf(codec);
    if (at < 0) return 0.0;
    std::lock_guard<std::mutex> lock(g_mutex);
    const Speed& s = g_speeds[at];
    return s.pixels >= kLeast && s.seconds > 0.0 ? s.pixels / s.seconds : 0.0;
}

void noteSoftwareDecode(Codec codec, uint64_t pixels, int64_t ns) {
    const int at = placeOf(codec);
    if (at < 0 || ns <= 0) return;
    std::lock_guard<std::mutex> lock(g_mutex);
    Speed& s = g_speeds[at];
    s.pixels += static_cast<double>(pixels);
    s.seconds += static_cast<double>(ns) / 1e9;
    if (s.seconds > kMost) {
        s.pixels /= 2;
        s.seconds /= 2;
    }
}

} // namespace bro::video
