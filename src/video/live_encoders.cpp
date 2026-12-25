#include "video/live_encoders.h"

#include "broaudio/dsp/stream_resampler.h"

#include <opus/opus.h>
#include <vpx/vp8cx.h>
#include <vpx/vpx_encoder.h>
#include <vpx/vpx_image.h>

#include <algorithm>
#include <cstring>
#include <thread>

namespace bro::video {

namespace {

class Vpx final : public VpxEncoder {
public:
    ~Vpx() override {
        if (begun_) vpx_codec_destroy(&codec_);
    }

    bool begin(const VpxSettings& s, std::string& error) {
        s_ = s;
        if (s.width <= 0 || s.height <= 0 || s.width > 16383 || s.height > 16383) {
            error = "a picture of " + std::to_string(s.width) + "x" + std::to_string(s.height) + " cannot be encoded";
            return false;
        }
        const auto* iface = s.vp8 ? vpx_codec_vp8_cx() : vpx_codec_vp9_cx();
        vpx_codec_enc_cfg_t& c = config_;
        if (vpx_codec_enc_config_default(iface, &c, 0) != VPX_CODEC_OK) {
            error = "libvpx has no settings for this codec";
            return false;
        }
        const double fps = std::clamp(s.fps, 1.0, 240.0);
        c.g_w = static_cast<unsigned>(s.width);
        c.g_h = static_cast<unsigned>(s.height);
        c.g_timebase.num = 1;
        c.g_timebase.den = 1000000;
        c.g_threads = std::clamp(std::thread::hardware_concurrency(), 1u, 16u);
        c.g_pass = VPX_RC_ONE_PASS;
        c.g_lag_in_frames = 0;   // a packet for each picture, at once
        c.g_error_resilient = 0;
        c.rc_dropframe_thresh = 0;
        c.rc_end_usage = s.constantRate ? VPX_CBR : VPX_VBR;
        c.rc_target_bitrate = static_cast<unsigned>(
            s.bitrateKbps > 0 ? std::clamp(s.bitrateKbps, 1, 1000000)
                              : std::clamp(static_cast<int>(s.width * static_cast<double>(s.height) * fps * 0.1 / 1000), 300, 20000));
        c.kf_mode = VPX_KF_AUTO;
        c.kf_min_dist = 0;
        c.kf_max_dist = s.keyEvery > 0 ? static_cast<unsigned>(s.keyEvery) : 3000u;
        if (vpx_codec_enc_init(&codec_, iface, &c, 0) != VPX_CODEC_OK) {
            error = "libvpx: " + why();
            return false;
        }
        begun_ = true;
        const int speed = s.realtime ? (s.vp8 ? -6 : 7) : 4;
        vpx_codec_control(&codec_, VP8E_SET_CPUUSED, speed);
        if (!s.vp8) {
            int columns = 0;
            while (columns < 6 && (s.width >> (columns + 1)) >= 256) ++columns;
            vpx_codec_control(&codec_, VP9E_SET_TILE_COLUMNS, columns);
            vpx_codec_control(&codec_, VP9E_SET_ROW_MT, 1);
            vpx_codec_control(&codec_, VP9E_SET_COLOR_SPACE, VPX_CS_BT_709);
            vpx_codec_control(&codec_, VP9E_SET_COLOR_RANGE, VPX_CR_STUDIO_RANGE);
        }
        usual_ = static_cast<int64_t>(1000000 / fps);
        return true;
    }

    bool encode(const Picture& picture, int64_t timestampUs, int64_t durationUs, bool key,
                std::vector<EncodedPacket>& out, std::string& error) override {
        if (!encoderPlanes(picture, s_.width, s_.height, planes_)) {
            error = "the picture has no pixels";
            return false;
        }
        vpx_image_t image;
        if (!vpx_img_wrap(&image, VPX_IMG_FMT_I420, static_cast<unsigned>(s_.width), static_cast<unsigned>(s_.height), 1,
                          planes_.bytes.data())) {
            error = "libvpx does not take the picture";
            return false;
        }
        image.planes[VPX_PLANE_Y] = const_cast<uint8_t*>(planes_.y());
        image.planes[VPX_PLANE_U] = const_cast<uint8_t*>(planes_.u());
        image.planes[VPX_PLANE_V] = const_cast<uint8_t*>(planes_.v());
        image.stride[VPX_PLANE_Y] = planes_.strideY;
        image.stride[VPX_PLANE_U] = planes_.strideC;
        image.stride[VPX_PLANE_V] = planes_.strideC;
        image.cs = VPX_CS_BT_709;
        image.range = VPX_CR_STUDIO_RANGE;

        // libvpx has its times go up from the first, whatever they are said to be.
        if (first_) {
            origin_ = timestampUs;
            first_ = false;
            key = true;
        }
        const int64_t pts = std::max(timestampUs - origin_, last_ + 1);
        const int64_t lasts = std::clamp<int64_t>(durationUs > 0 ? durationUs : usual_, 1, 10000000);
        const int64_t end = std::max(pts + lasts, end_ + 1);
        const vpx_codec_err_t r =
            vpx_codec_encode(&codec_, &image, pts, static_cast<unsigned long>(end - pts), key ? VPX_EFLAG_FORCE_KF : 0,
                             s_.realtime ? VPX_DL_REALTIME : VPX_DL_GOOD_QUALITY);
        if (r != VPX_CODEC_OK) {
            error = "libvpx: " + why();
            return false;
        }
        last_ = pts;
        end_ = end;

        const void* iter = nullptr;
        while (const vpx_codec_cx_pkt_t* p = vpx_codec_get_cx_data(&codec_, &iter)) {
            if (p->kind != VPX_CODEC_CX_FRAME_PKT) continue;
            EncodedPacket e;
            const auto* b = static_cast<const uint8_t*>(p->data.frame.buf);
            e.bytes.assign(b, b + p->data.frame.sz);
            e.timestampUs = timestampUs;
            e.durationUs = durationUs;
            e.key = (p->data.frame.flags & VPX_FRAME_IS_KEY) != 0;
            out.push_back(std::move(e));
        }
        return true;
    }

    void setBitrate(int kbps) override {
        config_.rc_target_bitrate = static_cast<unsigned>(std::clamp(kbps, 1, 1000000));
        vpx_codec_enc_config_set(&codec_, &config_);
    }

private:
    std::string why() {
        const char* detail = vpx_codec_error_detail(&codec_);
        const char* text = vpx_codec_error(&codec_);
        return detail ? detail : text ? text : "it failed";
    }

    VpxSettings s_;
    vpx_codec_ctx_t codec_{};
    vpx_codec_enc_cfg_t config_{};
    EncoderPlanes planes_;
    bool begun_ = false, first_ = true;
    int64_t origin_ = 0, last_ = -1, end_ = 0, usual_ = 33333;
};

class Opus final : public OpusStream {
public:
    ~Opus() override {
        if (enc_) opus_encoder_destroy(enc_);
        if (joiner_) opus_repacketizer_destroy(joiner_);
    }

    bool begin(const OpusSettings& s, std::string& error) {
        const int rate = s.rate, channels = s.channels, bitrate = s.bitrate;
        if (s.packetUs < 2500 || s.packetUs > 120000 || s.packetUs % 2500) {
            error = "Opus has no packets of " + std::to_string(s.packetUs) + " microseconds";
            return false;
        }
        if (channels < 1 || channels > 2 || rate < 1000 || rate > 384000) {
            error = "Opus is encoded from one or two channels here, not " + std::to_string(channels) + " at " +
                    std::to_string(rate) + " Hz";
            return false;
        }
        inRate_ = rate;
        channels_ = channels;
        rate_ = rate == 8000 || rate == 12000 || rate == 16000 || rate == 24000 ? rate : 48000;
        if (rate_ != rate) resampler_ = broaudio::StreamResampler::create(channels, rate, rate_);
        int e = 0;
        enc_ = opus_encoder_create(rate_, channels,
                                   s.application == OpusSettings::For::Voip       ? OPUS_APPLICATION_VOIP
                                   : s.application == OpusSettings::For::LowDelay ? OPUS_APPLICATION_RESTRICTED_LOWDELAY
                                                                                  : OPUS_APPLICATION_AUDIO,
                                   &e);
        if (!enc_ || e != OPUS_OK) {
            error = std::string("Opus: ") + opus_strerror(e);
            return false;
        }
        if (bitrate > 0) opus_encoder_ctl(enc_, OPUS_SET_BITRATE(std::clamp(bitrate, 6000, 510000)));
        opus_encoder_ctl(enc_, OPUS_SET_VBR(s.constantRate ? 0 : 1));
        if (s.complexity >= 0) opus_encoder_ctl(enc_, OPUS_SET_COMPLEXITY(std::min(s.complexity, 10)));
        opus_encoder_ctl(enc_, OPUS_SET_PACKET_LOSS_PERC(std::clamp(s.lossPercent, 0, 100)));
        opus_encoder_ctl(enc_, OPUS_SET_INBAND_FEC(s.repair ? 1 : 0));
        opus_encoder_ctl(enc_, OPUS_SET_DTX(s.skipSilence ? 1 : 0));
        if (s.signal != OpusSettings::Signal::Any)
            opus_encoder_ctl(enc_, OPUS_SET_SIGNAL(s.signal == OpusSettings::Signal::Voice ? OPUS_SIGNAL_VOICE : OPUS_SIGNAL_MUSIC));
        opus_int32 lookahead = 0;
        opus_encoder_ctl(enc_, OPUS_GET_LOOKAHEAD(&lookahead));
        lookahead_ = lookahead;
        packetUs_ = s.packetUs;
        packet_ = part_ = static_cast<int>(static_cast<int64_t>(rate_) * packetUs_ / 1000000);
        const bool one = packetUs_ == 2500 || packetUs_ == 5000 || packetUs_ == 10000 || packetUs_ % 20000 == 0;
        if (!one) {
            // Opus has no frames so long: several short ones in a packet, which
            // have to be of one kind.
            part_ = rate_ / (packetUs_ % 5000 ? 400 : 200);
            joiner_ = opus_repacketizer_create();
            opus_encoder_ctl(enc_, OPUS_SET_FORCE_CHANNELS(channels));
            opus_encoder_ctl(enc_, OPUS_SET_BANDWIDTH(rate_ == 8000    ? OPUS_BANDWIDTH_NARROWBAND
                                                      : rate_ <= 16000 ? OPUS_BANDWIDTH_WIDEBAND
                                                      : rate_ == 24000 ? OPUS_BANDWIDTH_SUPERWIDEBAND
                                                                       : OPUS_BANDWIDTH_FULLBAND));
        }
        return true;
    }

    bool put(const float* samples, size_t frames, int64_t timestampUs, std::vector<EncodedPacket>& out,
             std::string& error) override {
        if (!frames) return true;
        if (!begun_) {
            begun_ = true;
            origin_ = timestampUs;
            taken_ = given_ = 0;
        }
        if (resampler_) {
            resampler_->put(samples, static_cast<int>(frames));
            pull();
        } else {
            held_.insert(held_.end(), samples, samples + frames * channels_);
            taken_ += static_cast<int64_t>(frames);
        }
        return encodeWhole(out, error);
    }

    bool finish(std::vector<EncodedPacket>& out, std::string& error) override {
        if (!begun_) return true;
        begun_ = false;
        if (resampler_) {
            resampler_->flush();
            pull();
            resampler_->clear();
        }
        // On, until what went in last has come out of the encoder's look-ahead.
        const int64_t need = taken_ + lookahead_;
        const int64_t end = (need + packet_ - 1) / packet_ * packet_;
        held_.resize(static_cast<size_t>(end - given_) * channels_, 0.0f);
        const size_t before = out.size();
        if (!encodeWhole(out, error)) return false;
        if (out.size() > before) out.back().discardNs = (end - need) * 1000000000LL / rate_;
        held_.clear();
        return true;
    }

    int rate() const override { return rate_; }
    int64_t delayNs() const override { return static_cast<int64_t>(lookahead_) * 1000000000LL / rate_; }
    std::vector<uint8_t> head() const override {
        std::vector<uint8_t> h(19, 0);
        std::memcpy(h.data(), "OpusHead", 8);
        const int skip = static_cast<int>(static_cast<int64_t>(lookahead_) * 48000 / rate_);
        h[8] = 1;
        h[9] = static_cast<uint8_t>(channels_);
        h[10] = static_cast<uint8_t>(skip);
        h[11] = static_cast<uint8_t>(skip >> 8);
        for (int i = 0; i < 4; ++i) h[12 + i] = static_cast<uint8_t>(inRate_ >> (8 * i));
        return h;
    }

private:
    void pull() {
        const int n = resampler_->available();
        if (n <= 0) return;
        const size_t at = held_.size();
        held_.resize(at + static_cast<size_t>(n) * channels_);
        const int got = resampler_->get(held_.data() + at, n);
        held_.resize(at + static_cast<size_t>(std::max(got, 0)) * channels_);
        taken_ += std::max(got, 0);
    }

    bool encodeWhole(std::vector<EncodedPacket>& out, std::string& error) {
        const size_t each = static_cast<size_t>(packet_) * channels_;
        size_t at = 0;
        for (; at + each <= held_.size(); at += each) {
            EncodedPacket e;
            const int n = encodeOne(held_.data() + at, e.bytes);
            if (n < 0) {
                error = std::string("Opus: ") + opus_strerror(n);
                return false;
            }
            e.bytes.resize(static_cast<size_t>(n));
            e.timestampUs = origin_ + given_ * 1000000LL / rate_;
            e.durationUs = packetUs_;
            e.key = true;
            given_ += packet_;
            out.push_back(std::move(e));
        }
        held_.erase(held_.begin(), held_.begin() + static_cast<std::ptrdiff_t>(at));
        return true;
    }

    /// A packet's worth of samples; the bytes of it, or Opus' error.
    int encodeOne(const float* samples, std::vector<uint8_t>& out) {
        constexpr int kMost = 1500;   // a frame has no more than 1275
        const int parts = packet_ / part_;
        if (parts == 1) {
            out.resize(6 * kMost);
            return opus_encode_float(enc_, samples, packet_, out.data(), static_cast<opus_int32>(out.size()));
        }
        parts_.resize(static_cast<size_t>(parts) * kMost);
        opus_repacketizer_init(joiner_);
        for (int i = 0; i < parts; ++i) {
            uint8_t* to = parts_.data() + static_cast<size_t>(i) * kMost;
            const int n = opus_encode_float(enc_, samples + static_cast<size_t>(i) * part_ * channels_, part_, to, kMost);
            if (n < 0) return n;
            if (const int r = opus_repacketizer_cat(joiner_, to, n); r != OPUS_OK) return r;
        }
        out.resize(parts_.size() + 256);
        return opus_repacketizer_out(joiner_, out.data(), static_cast<opus_int32>(out.size()));
    }

    OpusEncoder* enc_ = nullptr;
    OpusRepacketizer* joiner_ = nullptr;   // null where a packet is one frame
    std::unique_ptr<broaudio::StreamResampler> resampler_;   // null where Opus takes the rate as it is
    std::vector<float> held_;
    std::vector<uint8_t> parts_;
    int inRate_ = 0, rate_ = 0, channels_ = 0, packet_ = 0, part_ = 0, packetUs_ = 0, lookahead_ = 0;
    bool begun_ = false;
    int64_t origin_ = 0;
    int64_t taken_ = 0, given_ = 0;   // frames at rate_, since it began
};

} // namespace

std::unique_ptr<VpxEncoder> VpxEncoder::create(const VpxSettings& settings, std::string& error) {
    auto e = std::make_unique<Vpx>();
    if (!e->begin(settings, error)) return nullptr;
    return e;
}

std::unique_ptr<OpusStream> OpusStream::create(const OpusSettings& settings, std::string& error) {
    auto e = std::make_unique<Opus>();
    if (!e->begin(settings, error)) return nullptr;
    return e;
}

std::unique_ptr<OpusStream> OpusStream::create(int rate, int channels, int bitrate, std::string& error) {
    OpusSettings s;
    s.rate = rate;
    s.channels = channels;
    s.bitrate = bitrate;
    return create(s, error);
}

} // namespace bro::video
