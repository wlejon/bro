// bro_hwdecodetest: VP9 and AV1 streams, of eight and ten bits, decoded by the
// GPU and by libvpx or dav1d. Both codecs say exactly what a picture is, so the
// two are to be the same byte for byte. Exits 77 where the GPU decodes neither.

#include <cstdio>

#ifdef __APPLE__

int main() {
    std::puts("SKIP: no Vulkan Video on macOS");
    return 77;
}

#else

#include "render/vulkan_context.h"
#include "render/vulkan_debug.h"
#include "video/hw/hardware_decoder.h"
#include "video/video_decoder.h"
#include "video/vulkan_decoder.h"
#include "video/webm_demuxer.h"
#include "video/webm_encoder.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

using namespace bro;
using namespace bro::video;

namespace {

constexpr int kWidth = 640, kHeight = 360, kFrames = 45;

// One still held when the device goes, as a script's reader is.
std::unique_ptr<VideoDecoder> outliving;
MediaPacket outlivingPacket;

enum class Outcome { Same, Different, NotHere };

struct Shot {
    uint32_t width = 0, height = 0;
    TimeNs pts = 0;
    util::YuvColour colour;
    std::vector<uint8_t> planes;   // I420 without gaps
};

// Something of every kind of block: a still ramp, stripes that slide, and a
// square of noise that jumps about.
int sample(int x, int y, int frame, int channel) {
    const int bx = 40 + frame * 11 % 500, by = 30 + frame * 7 % 250;
    if (x >= bx && x < bx + 80 && y >= by && y < by + 80) {
        uint32_t h = uint32_t(x) * 374761393u + uint32_t(y) * 668265263u + uint32_t(frame) * 1274126177u + uint32_t(channel) * 97u;
        h = (h ^ (h >> 13)) * 1103515245u;
        return int(h >> 24);
    }
    if (y < kHeight / 2) return (x * 255 / kWidth + channel * 40) & 255;
    return ((x + frame * 3) / 16 + y / 16) % 2 ? 200 - channel * 30 : 40 + channel * 30;
}

std::unique_ptr<WebmEncoder> encoder(const std::string& path, WebmEncoder::Codec codec, bool hdr, std::string& why) {
    WebmEncoder::Config config;
    config.codec = codec;
    config.width = kWidth;
    config.height = kHeight;
    config.keyframeIntervalSec = 1;
    config.hdr = hdr;
    return WebmEncoder::create(path, config, &why);
}

bool encode(WebmEncoder& to, bool hdr) {
    std::vector<uint8_t> rgba(hdr ? 0 : size_t(kWidth) * kHeight * 4, 255);
    std::vector<uint16_t> p010(hdr ? size_t(kWidth) * kHeight * 3 / 2 : 0);
    for (int f = 0; f < kFrames; ++f) {
        bool ok;
        if (hdr) {
            uint16_t* out = p010.data();
            for (int y = 0; y < kHeight; ++y)
                for (int x = 0; x < kWidth; ++x) *out++ = uint16_t((64 + sample(x, y, f, 0) * 3) << 6);
            for (int y = 0; y < kHeight / 2; ++y)
                for (int x = 0; x < kWidth; ++x) *out++ = uint16_t((256 + sample(x & ~1, y * 2, f, 1 + (x & 1)) * 2) << 6);
            ok = to.addFrameYuv(reinterpret_cast<const uint8_t*>(p010.data()));
        } else {
            for (int y = 0; y < kHeight; ++y)
                for (int x = 0; x < kWidth; ++x)
                    for (int c = 0; c < 3; ++c) rgba[(size_t(y) * kWidth + x) * 4 + c] = uint8_t(sample(x, y, f, c));
            ok = to.addFrameRGBA(rgba.data(), kWidth * 4);
        }
        if (!ok) return false;
    }
    return to.finish();
}

void append(std::vector<uint8_t>& to, const uint8_t* from, int stride, size_t row, size_t rows) {
    for (size_t y = 0; y < rows; ++y) to.insert(to.end(), from + ptrdiff_t(y) * stride, from + ptrdiff_t(y) * stride + row);
}

Shot shotOf(const VideoFrame& f) {
    Shot s{f.width, f.height, f.pts, f.colour, {}};
    if (f.device) {
        s.planes = f.device->read();
        return s;
    }
    const size_t b = size_t(f.colour.bytes()), cw = (size_t(f.width) + 1) / 2, ch = (size_t(f.height) + 1) / 2;
    append(s.planes, f.y, f.strideY, f.width * b, f.height);
    append(s.planes, f.u, f.strideU, cw * b, ch);
    append(s.planes, f.v, f.strideV, cw * b, ch);
    return s;
}

bool decodeAll(VideoDecoder& decoder, const std::vector<MediaPacket>& packets, std::vector<Shot>& shots) {
    VideoFrame frame;
    for (const MediaPacket& p : packets) {
        if (!decoder.decode(p)) return false;
        while (decoder.nextFrame(frame)) shots.push_back(shotOf(frame));
    }
    decoder.drain();
    while (decoder.nextFrame(frame)) shots.push_back(shotOf(frame));
    return true;
}

bool same(const std::vector<Shot>& gpu, const std::vector<Shot>& cpu, const char* name) {
    if (gpu.size() != cpu.size() || cpu.empty()) {
        std::printf("FAIL %s: %zu pictures by the GPU, %zu by the CPU\n", name, gpu.size(), cpu.size());
        return false;
    }
    for (size_t i = 0; i < cpu.size(); ++i) {
        const Shot &g = gpu[i], &c = cpu[i];
        if (g.width != c.width || g.height != c.height || g.pts != c.pts || g.planes.size() != c.planes.size()) {
            std::printf("FAIL %s: picture %zu is %ux%u at %lld ns in %zu bytes, and %ux%u at %lld ns in %zu by the CPU\n", name, i,
                        g.width, g.height, static_cast<long long>(g.pts), g.planes.size(),
                        c.width, c.height, static_cast<long long>(c.pts), c.planes.size());
            return false;
        }
        if (g.colour.matrix != c.colour.matrix || g.colour.transfer != c.colour.transfer || g.colour.full != c.colour.full ||
            g.colour.wide != c.colour.wide || g.colour.depth != c.colour.depth) {
            std::printf("FAIL %s: picture %zu means other colours\n", name, i);
            return false;
        }
        const auto at = std::mismatch(g.planes.begin(), g.planes.end(), c.planes.begin());
        if (at.first != g.planes.end()) {
            std::printf("FAIL %s: picture %zu differs from byte %zu on (%d, %d by the CPU)\n", name, i,
                        size_t(at.first - g.planes.begin()), int(*at.first), int(*at.second));
            return false;
        }
    }
    return true;
}

Outcome compare(const char* name, WebmEncoder::Codec kind, bool hdr) {
    const std::string path = std::string("hw_decode_") + name + ".webm";
    std::string why;
    auto to = encoder(path, kind, hdr, why);
    if (!to) {
        std::printf("skip %s: nothing here encodes it (%s)\n", name, why.c_str());
        return Outcome::NotHere;
    }
    if (!encode(*to, hdr)) {
        std::printf("FAIL %s: not encoded: %s\n", name, to->lastError().c_str());
        return Outcome::Different;
    }
    to.reset();

    TrackInfo track;
    std::vector<MediaPacket> packets;
    {
        WebMDemuxer from;
        if (!from.open(path)) {
            std::printf("FAIL %s: not read back: %s\n", name, from.lastError().c_str());
            return Outcome::Different;
        }
        for (const TrackInfo& t : from.tracks())
            if (t.kind == TrackKind::Video) track = t;
        for (MediaPacket p; from.readPacket(p); p = {})
            if (p.kind == TrackKind::Video) packets.push_back(p);
    }
    std::remove(path.c_str());

    auto software = [&]() -> std::unique_ptr<VideoDecoder> {
        if (track.codec == Codec::AV1) return createAv1Decoder(track.colour);
        return createVpxDecoder(track.codec, false, track.colour);
    };
    bool fell = false;
    size_t made = 0;   // by the GPU before that
    std::vector<Shot> gpu, cpu;
    {
        const auto decoder = hw::createHardwareDecoder(track.codec, track.codecPrivate, track.colour, [&] {
            fell = true;
            made = gpu.size();
            return software();
        });
        if (!decoder) {
            std::printf("skip %s: the GPU does not decode it\n", name);
            return Outcome::NotHere;
        }
        decoder->keepOnDevice(true);
        if (!decodeAll(*decoder, packets, gpu)) {
            std::printf("FAIL %s: refused by the GPU's decoder\n", name);
            return Outcome::Different;
        }
    }
    outliving = hw::createHardwareDecoder(track.codec, track.codecPrivate, track.colour, software);
    outlivingPacket = packets.front();
    if (outliving) outliving->decode(outlivingPacket);
    const auto decoder = software();
    if (!decoder || !decodeAll(*decoder, packets, cpu)) {
        std::printf("FAIL %s: refused by the CPU's decoder\n", name);
        return Outcome::Different;
    }
    // Also what a stream that went over to the CPU shows is to be the same.
    if (!same(gpu, cpu, name)) return Outcome::Different;
    if (made) {
        std::printf("FAIL %s: the GPU gave the stream up after %zu pictures\n", name, made);
        return Outcome::Different;
    }
    if (fell) {
        std::printf("skip %s: the GPU does not take this stream\n", name);
        return Outcome::NotHere;
    }
    std::printf("ok %s: %zu pictures\n", name, gpu.size());
    return Outcome::Same;
}

} // namespace

int main() {
    render::VulkanContextConfig config;
    config.headless = true;
    config.enableValidation = !render::getAvailableValidationLayers().empty();
    render::VulkanContext vulkan(config);
    if (!vulkan.init()) {
        std::puts("SKIP: no GPU");
        return 77;
    }
    setVideoDevice(&vulkan);
    const Outcome outcomes[] = {
        compare("vp9", WebmEncoder::Codec::VP9, false),
        compare("av1", WebmEncoder::Codec::AV1, false),
        compare("av1_10bit", WebmEncoder::Codec::AV1, true),
    };
    setVideoDevice(nullptr);
    if (VideoFrame none; outliving && (outliving->nextFrame(none) || outliving->decode(outlivingPacket))) {
        std::puts("FAIL: a decoder goes on without its device");
        return 1;
    }

    const uint32_t errors = render::vulkanValidationErrorCount();
    if (errors) std::printf("FAIL: %u validation errors\n", errors);
    if (errors || std::ranges::count(outcomes, Outcome::Different)) return 1;
    if (!std::ranges::count(outcomes, Outcome::Same)) {
        std::puts("SKIP: the GPU decodes neither VP9 nor AV1");
        return 77;
    }
    return 0;
}

#endif
