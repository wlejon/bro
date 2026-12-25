#include "video/video_decoder.h"

#ifdef __APPLE__
#include "video/videotoolbox_decoder.h"
#else
#include "video/hw/hardware_decoder.h"
#include "video/vulkan_decoder.h"
#endif

#include <algorithm>

#include <vpx/vp8dx.h>
#include <vpx/vpx_decoder.h>
#include <vpx/vpx_image.h>

namespace bro::video {

namespace {

class VpxDecoder final : public VideoDecoder {
public:
    VpxDecoder(Codec codec, bool lowLatency, const PictureColour& container)
        : codec_(codec), container_(container), lowLatency_(lowLatency) {}

    ~VpxDecoder() override {
        if (inited_) vpx_codec_destroy(&ctx_);
    }

    bool init() {
        const vpx_codec_iface_t* iface = nullptr;
        if (codec_ == Codec::VP9) iface = vpx_codec_vp9_dx();
        else if (codec_ == Codec::VP8) iface = vpx_codec_vp8_dx();
        else return false;

        vpx_codec_dec_cfg_t cfg{};
        cfg.threads = 4;
        vpx_codec_flags_t flags = 0;
        if (vpx_codec_dec_init(&ctx_, iface, &cfg, flags) != VPX_CODEC_OK) return false;
        inited_ = true;

        if (lowLatency_) {
            // In VP9 this disables frame parallel decoding's reorder latency.
            vpx_codec_control(&ctx_, VP9D_SET_ROW_MT, 1);
        }
        return true;
    }

    bool decode(const MediaPacket& pkt) override {
        if (!inited_ && !init()) return false;
        if (!pkt.data || pkt.data->empty()) return true;
        if (pkt.data->size() > UINT32_MAX) return false;

        const int64_t pts = pkt.pts;
        const auto err = vpx_codec_decode(&ctx_, pkt.data->data(),
                                          static_cast<unsigned int>(pkt.data->size()),
                                          nullptr,
                                          0);
        if (err != VPX_CODEC_OK) {
            needsKey_ = true;
            return false;
        }
        // libvpx doesn't thread pts through user_priv reliably across versions;
        // stash the latest pts for the upcoming nextFrame() pulls.
        lastPts_ = pts;
        iter_ = nullptr;
        return true;
    }

    bool nextFrame(VideoFrame& out) override {
        if (!inited_) return false;
        vpx_image_t* img = vpx_codec_get_frame(&ctx_, &iter_);
        if (!img) return false;
        if (!(img->fmt & VPX_IMG_FMT_PLANAR)) return false;

        out.width = img->d_w;
        out.height = img->d_h;
        out.pts = lastPts_;
        out.y = img->planes[VPX_PLANE_Y];
        out.strideY = img->stride[VPX_PLANE_Y];
        setChroma420(out, {img->planes[VPX_PLANE_U], img->planes[VPX_PLANE_V], img->stride[VPX_PLANE_U],
                           img->x_chroma_shift != 0, img->y_chroma_shift != 0},
                     int(img->bit_depth), chroma_);
        PictureColour said;
        said.fullRange = img->range == VPX_CR_FULL_RANGE;
        switch (img->cs) {
            case VPX_CS_BT_601:
            case VPX_CS_SMPTE_170: said.matrix = 6; break;
            case VPX_CS_BT_709: said.matrix = 1; break;
            case VPX_CS_BT_2020: said.matrix = 9; break;
            default: if (codec_ == Codec::VP8) said.matrix = 6;
        }
        out.colour = yuvColourOf(said, container_, int(img->d_w), int(img->d_h), int(img->bit_depth));
        out.storage.reset();
        needsKey_ = false;
        return true;
    }

    bool needsKeyframe() const override { return needsKey_; }

private:
    Codec codec_;
    PictureColour container_;
    bool lowLatency_;
    bool inited_ = false;
    vpx_codec_ctx_t ctx_{};
    vpx_codec_iter_t iter_ = nullptr;
    std::vector<uint8_t> chroma_;
    TimeNs lastPts_ = 0;
    bool needsKey_ = false;
};

template <typename Sample>
void halve(const uint8_t* from, int stride, int width, int height, bool wide, bool high, Sample* to) {
    const int w = (width + 1) / 2, h = (height + 1) / 2;
    for (int y = 0; y < h; ++y) {
        const int y0 = high ? y : y * 2, y1 = high ? y : std::min(y0 + 1, height - 1);
        const auto* top = reinterpret_cast<const Sample*>(from + ptrdiff_t(y0) * stride);
        const auto* bottom = reinterpret_cast<const Sample*>(from + ptrdiff_t(y1) * stride);
        for (int x = 0; x < w; ++x) {
            const int x0 = wide ? x : x * 2, x1 = wide ? x : std::min(x0 + 1, width - 1);
            to[size_t(y) * w + x] = Sample((top[x0] + top[x1] + bottom[x0] + bottom[x1] + 2) / 4);
        }
    }
}

} // namespace

void setChroma420(VideoFrame& out, const PlanarChroma& from, int depth, std::vector<uint8_t>& into) {
    if (from.u && from.v && from.halfWide && from.halfHigh) {
        out.u = from.u;
        out.v = from.v;
        out.strideU = out.strideV = from.stride;
        return;
    }
    const int w = int(out.width), h = int(out.height), bytes = depth > 8 ? 2 : 1;
    const size_t samples = size_t((w + 1) / 2) * size_t((h + 1) / 2);
    into.resize(samples * 2 * bytes);
    uint8_t* const planes[2] = {into.data(), into.data() + samples * bytes};
    const uint8_t* const sources[2] = {from.u, from.v};
    for (int p = 0; p < 2; ++p) {
        if (bytes == 2) {
            auto* to = reinterpret_cast<uint16_t*>(planes[p]);
            if (sources[p]) halve(sources[p], from.stride, w, h, from.halfWide, from.halfHigh, to);
            else std::fill_n(to, samples, uint16_t(1 << (depth - 1)));
        } else if (sources[p]) {
            halve(sources[p], from.stride, w, h, from.halfWide, from.halfHigh, planes[p]);
        } else {
            std::fill_n(planes[p], samples, uint8_t(128));
        }
    }
    out.u = planes[0];
    out.v = planes[1];
    out.strideU = out.strideV = (w + 1) / 2 * bytes;
}

util::YuvColour yuvColourOf(PictureColour said, const PictureColour& container, int width, int height, int depth) {
    if (said.primaries == 2) said.primaries = container.primaries;
    if (said.transfer == 2) said.transfer = container.transfer;
    if (said.matrix == 2) {
        said.matrix = container.matrix;
        said.fullRange = said.fullRange || container.fullRange;
    }
    if (said.matrix == 2) said.matrix = said.primaries == 9 ? 9 : height >= 720 || width >= 1280 ? 1 : 6;
    if (said.primaries == 2 && (said.matrix == 9 || said.matrix == 10)) said.primaries = 9;
    using C = util::YuvColour;
    C c;
    switch (said.matrix) {
        case 5:
        case 6: c.matrix = C::Matrix::Bt601; break;
        case 9:
        case 10: c.matrix = C::Matrix::Bt2020; break;
        default: c.matrix = C::Matrix::Bt709;
    }
    c.transfer = said.transfer == 16 ? C::Transfer::Pq : said.transfer == 18 ? C::Transfer::Hlg : C::Transfer::Sdr;
    c.wide = said.primaries == 9;
    c.full = said.fullRange;
    c.depth = uint8_t(depth);
    return c;
}

std::unique_ptr<VideoDecoder> createVpxDecoder(Codec codec, bool lowLatency, const PictureColour& container) {
    return std::make_unique<VpxDecoder>(codec, lowLatency, container);
}

std::unique_ptr<VideoDecoder> createVideoDecoder(const TrackInfo& track) {
#ifndef __APPLE__
    if (track.codec == Codec::VP9 || track.codec == Codec::AV1) {
        auto onGpu = hw::createHardwareDecoder(track.codec, track.codecPrivate, track.colour,
                                               [codec = track.codec, colour = track.colour]() -> std::unique_ptr<VideoDecoder> {
                                                   if (codec == Codec::AV1) return createAv1Decoder(colour);
                                                   return createVpxDecoder(codec, /*lowLatency=*/false, colour);
                                               });
        if (onGpu) return onGpu;
    }
#endif
    switch (track.codec) {
        case Codec::VP8:
        case Codec::VP9: return createVpxDecoder(track.codec, /*lowLatency=*/false, track.colour);
        case Codec::AV1: return createAv1Decoder(track.colour);
        case Codec::H264:
        case Codec::H265:
#ifdef __APPLE__
            return createVideoToolboxDecoder(track.codec, track.codecPrivate, track.colour);
#else
            return createVulkanDecoder(track.codec, track.codecPrivate, track.colour);
#endif
        default: return nullptr;
    }
}

} // namespace bro::video
