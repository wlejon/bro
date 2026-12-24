// bro_decodestream in.h264|in.h265 [out.yuv]: decodes a stream
// with start codes in hardware, as I420 of the bits it has. Says how many
// pictures came out and how long it took.

#include "video/bitstream.h"
#include "video/video_decoder.h"
#ifndef __APPLE__
#include "render/vulkan_context.h"
#include "render/vulkan_debug.h"
#include "video/vulkan_decoder.h"
#endif

#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>

using namespace bro;
using namespace bro::video;

int main(int argc, char** argv) {
    if (argc < 2) return std::puts("bro_decodestream in.h264|in.h265 [out.yuv]"), 2;
    const std::string name = argv[1];
    const bool h265 = name.ends_with("265") || name.ends_with("hevc") || name.ends_with("bit");
    std::ifstream in(name, std::ios::binary);
    const std::vector<uint8_t> all{std::istreambuf_iterator<char>(in), {}};

    // Cut into pictures: a new one starts at the units before its first slice.
    std::vector<std::vector<uint8_t>> packets(1);
    bool slices = false;
    eachNalAnnexB(all, [&](std::span<const uint8_t> u) {
        const int type = h265 ? u[0] >> 1 & 63 : u[0] & 31;
        const bool slice = h265 ? type < 32 : type == 1 || type == 5;
        const bool first = slice && u.size() > 2 && (h265 ? u[2] : u[1]) & 0x80;
        const bool suffix = h265 && (type == 40 || type == 36 || type == 37 || type == 38);
        if (slices && (first || (!slice && !suffix))) {
            packets.emplace_back();
            slices = false;
        }
        packets.back().insert(packets.back().end(), {0, 0, 1});
        packets.back().insert(packets.back().end(), u.begin(), u.end());
        slices = slices || slice;
    });

#ifndef __APPLE__
    render::VulkanContextConfig config;
    config.headless = true;
    config.enableValidation = !render::getAvailableValidationLayers().empty();
    render::VulkanContext vulkan(config);
    if (!vulkan.init()) return std::puts("no GPU"), 77;
    setVideoDevice(&vulkan);
#endif
    int shown = 0, refused = 0;
    double ms = 0;
    {
        const auto decoder = createVideoDecoder({.codec = h265 ? Codec::H265 : Codec::H264});
        if (!decoder) return std::puts("this machine does not decode it"), 77;
        std::ofstream out;
        if (argc > 2) out.open(argv[2], std::ios::binary);
        VideoFrame frame;
        auto take = [&] {
            while (decoder->nextFrame(frame)) {
                ++shown;
                if (out.is_open())
                    out.write(reinterpret_cast<const char*>(frame.y),
                              std::streamsize((size_t(frame.width) * frame.height + size_t((frame.width + 1) / 2) * ((frame.height + 1) / 2) * 2) *
                                              frame.colour.bytes()));
            }
        };
        const auto start = std::chrono::steady_clock::now();
        TimeNs at = 0;
        for (auto& p : packets) {
            MediaPacket packet;
            packet.pts = at++;
            packet.data = std::make_shared<std::vector<uint8_t>>(std::move(p));
            if (!decoder->decode(packet)) ++refused;
            take();
        }
        decoder->drain();
        take();
        ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    }
#ifndef __APPLE__
    setVideoDevice(nullptr);
#endif
    std::printf("%d pictures of %zu, %d refused, %.1f ms\n", shown, packets.size(), refused, ms);
    uint32_t errors = 0;
#ifndef __APPLE__
    errors = render::vulkanValidationErrorCount();
#endif
    if (errors) std::printf("%u validation errors\n", errors);
    return refused || errors ? 1 : 0;
}
