#include "video/call_h264.h"

#include <brovideo/encoder.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>

namespace bro::video {

namespace {

class CallH264 final : public CallEncoder {
public:
    bool begin(const LayeredSettings& s, std::string& error) override {
        kbps_ = s.kbps;
        brovideo::EncoderConfig c;
        c.codec = brovideo::Codec::H264;
        c.h264_profile = brovideo::H264Profile::ConstrainedBaseline;
        c.width = static_cast<uint32_t>(s.width);
        c.height = static_cast<uint32_t>(s.height);
        c.fps = static_cast<uint32_t>(std::clamp(std::lround(s.fps), 1L, 240L));
        c.bitrate_kbps = rate(c.fps, static_cast<int64_t>(1e6 / std::max(s.fps, 1.0)));
        encoder_ = brovideo::create_encoder(c, &error);
        return encoder_ != nullptr;
    }

    void setBitrate(int kbps) override { kbps_ = kbps; }

    bool encode(const EncoderPlanes& planes, int64_t timestampUs, int64_t durationUs, bool key,
                std::vector<LayeredPacket>& out, std::string& error) override {
        follow(durationUs, key);
        interleave(planes);
        brovideo::Frame f;
        f.width = static_cast<uint32_t>(planes.width);
        f.height = static_cast<uint32_t>(planes.height);
        f.cpu = nv12_.data();
        f.cpu_stride = f.width;
        f.cpu_format = brovideo::PixelFormat::NV12;
        f.pts_ns = timestampUs * 1000;
        brovideo::Packet p;
        if (!encoder_->encode(f, key, {}, p, &error)) return false;
        if (p.data.empty()) return true;
        LayeredPacket one;
        one.packet.bytes = std::move(p.data);
        one.packet.key = p.keyframe;
        one.packet.timestampUs = timestampUs;
        one.packet.durationUs = durationUs;
        if (p.keyframe) {
            one.layer.widths[0] = static_cast<uint16_t>(planes.width);
            one.layer.heights[0] = static_cast<uint16_t>(planes.height);
        }
        out.push_back(std::move(one));
        return true;
    }

private:
    // The encoder shares its rate out among as many pictures a second as it
    // was made for. When they come slower or faster, it is told another rate.
    uint32_t rate(uint32_t fps, int64_t durationUs) const {
        const double each = kbps_ * static_cast<double>(std::clamp<int64_t>(durationUs, 1'000, 1'000'000)) / 1e6;
        return static_cast<uint32_t>(std::clamp(each * fps, 20.0, 1'000'000.0));
    }

    void follow(int64_t durationUs, bool key) {
        brovideo::EncoderConfig c = encoder_->config();
        const uint32_t wanted = rate(c.fps, durationUs), had = c.bitrate_kbps;
        const double off = std::abs(static_cast<double>(wanted) - had) / had;
        if (off < 0.05 || encoder_->set_bitrate(wanted, nullptr)) return;
        // This one changes it only with a key picture.
        if (!key && off < 0.3) return;
        c.bitrate_kbps = wanted;
        encoder_->reconfigure(c, nullptr);
    }

    void interleave(const EncoderPlanes& p) {
        const auto w = static_cast<size_t>(p.width), h = static_cast<size_t>(p.height);
        nv12_.resize(w * h + w * (h / 2));
        for (size_t y = 0; y < h; ++y) std::memcpy(nv12_.data() + y * w, p.y() + y * static_cast<size_t>(p.strideY), w);
        for (size_t y = 0; y < h / 2; ++y) {
            const uint8_t* u = p.u() + y * static_cast<size_t>(p.strideC);
            const uint8_t* v = p.v() + y * static_cast<size_t>(p.strideC);
            uint8_t* to = nv12_.data() + w * (h + y);
            for (size_t x = 0; x < w / 2; ++x) {
                to[2 * x] = u[x];
                to[2 * x + 1] = v[x];
            }
        }
    }

    std::unique_ptr<brovideo::Encoder> encoder_;
    int kbps_ = 300;
    std::vector<uint8_t> nv12_;
};

} // namespace

bool callSendsH264() { return brovideo::supported(brovideo::Codec::H264, brovideo::Direction::Encode); }

std::unique_ptr<CallEncoder> makeCallH264() { return std::make_unique<CallH264>(); }

} // namespace bro::video
