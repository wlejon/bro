#include "video/layered_encoder.h"

#include "video/call_encoder.h"
#include "video/call_h264.h"

#include <vpx/vp8cx.h>
#include <vpx/vpx_encoder.h>
#include <vpx/vpx_image.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <string>
#include <thread>
#include <utility>

namespace bro::video {

namespace {

constexpr int kMostSpatial = 3, kMostTemporal = 3;
constexpr double kLeastWidth = 192, kLeastHeight = 128;   // what every system's H.264 encoder takes

/// VP8 or VP9, by libvpx.
class LayeredVpx final : public CallEncoder {
public:
    ~LayeredVpx() override {
        if (begun_) vpx_codec_destroy(&codec_);
    }

    bool begin(const LayeredSettings& s, std::string& error) override {
        s_ = s;
        const auto* iface = s.isVp8() ? vpx_codec_vp8_cx() : vpx_codec_vp9_cx();
        vpx_codec_enc_cfg_t& c = config_;
        if (vpx_codec_enc_config_default(iface, &c, 0) != VPX_CODEC_OK) {
            error = "libvpx has no settings for this codec";
            return false;
        }
        const bool layered = s.temporal > 1 || s.spatial > 1;
        c.g_w = static_cast<unsigned>(s.width);
        c.g_h = static_cast<unsigned>(s.height);
        c.g_timebase = {1, 1000000};
        c.g_threads = s.threads;
        c.g_pass = VPX_RC_ONE_PASS;
        c.g_lag_in_frames = 0;
        c.g_error_resilient = layered ? VPX_ERROR_RESILIENT_DEFAULT : 0;
        c.rc_end_usage = VPX_CBR;
        // A picture is left out before it overruns. (Of spatial layers, one
        // could be left out from under the next.)
        c.rc_dropframe_thresh = s.spatial > 1 ? 0 : 30;
        c.rc_min_quantizer = 2;
        c.rc_max_quantizer = 56;
        c.rc_undershoot_pct = 100;
        c.rc_overshoot_pct = 15;
        c.rc_buf_initial_sz = 500;
        c.rc_buf_optimal_sz = 600;
        c.rc_buf_sz = 1000;
        c.kf_mode = VPX_KF_DISABLED;   // when it is asked for one, and only then
        c.ss_number_layers = static_cast<unsigned>(s.spatial);
        c.ts_number_layers = static_cast<unsigned>(s.temporal);
        if (s.temporal == 2) {
            c.ts_periodicity = 2;
            c.ts_rate_decimator[0] = 2;
            c.ts_rate_decimator[1] = 1;
            c.ts_layer_id[1] = 1;
        } else if (s.temporal == 3) {
            c.ts_periodicity = 4;
            c.ts_rate_decimator[0] = 4;
            c.ts_rate_decimator[1] = 2;
            c.ts_rate_decimator[2] = 1;
            c.ts_layer_id[1] = 2;
            c.ts_layer_id[2] = 1;
            c.ts_layer_id[3] = 2;
        } else {
            c.ts_periodicity = 1;
            c.ts_rate_decimator[0] = 1;
        }
        if (!s.isVp8())
            c.temporal_layering_mode = s.temporal == 3   ? VP9E_TEMPORAL_LAYERING_MODE_0212
                                       : s.temporal == 2 ? VP9E_TEMPORAL_LAYERING_MODE_0101
                                                         : VP9E_TEMPORAL_LAYERING_MODE_NOLAYERING;
        share(s.kbps);
        if (vpx_codec_enc_init(&codec_, iface, &c, 0) != VPX_CODEC_OK) {
            error = "libvpx: " + why();
            return false;
        }
        begun_ = true;
        const int speed = s.isVp8() ? -6 : 7;
        vpx_codec_control(&codec_, VP8E_SET_CPUUSED, speed);
        vpx_codec_control(&codec_, VP8E_SET_STATIC_THRESHOLD, 1u);
        // A key picture of no more than so many times the usual, in percent.
        const unsigned most = static_cast<unsigned>(std::max(300.0, 0.5 * c.rc_buf_optimal_sz * s.fps / 10));
        vpx_codec_control(&codec_, VP8E_SET_MAX_INTRA_BITRATE_PCT, most);
        if (s.isVp8()) return true;

        int columns = 0;
        while (columns < 6 && (s.width >> (columns + 1)) >= 256) ++columns;
        vpx_codec_control(&codec_, VP9E_SET_TILE_COLUMNS, columns);
        vpx_codec_control(&codec_, VP9E_SET_ROW_MT, 1);
        vpx_codec_control(&codec_, VP9E_SET_AQ_MODE, 3u);
        vpx_codec_control(&codec_, VP9E_SET_COLOR_SPACE, VPX_CS_BT_709);
        vpx_codec_control(&codec_, VP9E_SET_COLOR_RANGE, VPX_CR_STUDIO_RANGE);
        if (!layered) return true;
        vpx_svc_extra_cfg_t svc{};
        for (int i = 0; i < s.spatial; ++i) {
            svc.max_quantizers[i] = static_cast<int>(c.rc_max_quantizer);
            svc.min_quantizers[i] = static_cast<int>(c.rc_min_quantizer);
            svc.scaling_factor_num[i] = 1;
            svc.scaling_factor_den[i] = 1 << (s.spatial - 1 - i);
            svc.speed_per_layer[i] = speed;
        }
        svc.temporal_layering_mode = c.temporal_layering_mode;
        vpx_codec_priv_output_cx_pkt_cb_pair_t each{&LayeredVpx::given, this};
        if (vpx_codec_control(&codec_, VP9E_SET_SVC, 1) != VPX_CODEC_OK ||
            vpx_codec_control(&codec_, VP9E_SET_SVC_PARAMETERS, &svc) != VPX_CODEC_OK ||
            vpx_codec_control(&codec_, VP9E_REGISTER_CX_CALLBACK, static_cast<void*>(&each)) != VPX_CODEC_OK) {
            error = "libvpx: " + why();
            return false;
        }
        return true;
    }

    void setBitrate(int kbps) override {
        share(kbps);
        vpx_codec_enc_config_set(&codec_, &config_);
    }

    bool encode(const EncoderPlanes& planes, int64_t timestampUs, int64_t durationUs, bool key,
                std::vector<LayeredPacket>& out, std::string& error) override {
        vpx_image_t image;
        if (!vpx_img_wrap(&image, VPX_IMG_FMT_I420, static_cast<unsigned>(s_.width), static_cast<unsigned>(s_.height), 1,
                          const_cast<uint8_t*>(planes.y()))) {
            error = "libvpx does not take the picture";
            return false;
        }
        image.planes[VPX_PLANE_Y] = const_cast<uint8_t*>(planes.y());
        image.planes[VPX_PLANE_U] = const_cast<uint8_t*>(planes.u());
        image.planes[VPX_PLANE_V] = const_cast<uint8_t*>(planes.v());
        image.stride[VPX_PLANE_Y] = planes.strideY;
        image.stride[VPX_PLANE_U] = planes.strideC;
        image.stride[VPX_PLANE_V] = planes.strideC;
        image.cs = VPX_CS_BT_709;
        image.range = VPX_CR_STUDIO_RANGE;

        if (first_) origin_ = timestampUs;
        key = key || first_;
        if (key) place_ = 0;
        Place place;
        vpx_enc_frame_flags_t flags = key ? VPX_EFLAG_FORCE_KF : 0;
        if (s_.isVp8() && s_.temporal > 1) {
            place = placeOf(place_);
            vpx_codec_control(&codec_, VP8E_SET_TEMPORAL_LAYER_ID, static_cast<int>(place.temporal));
            if (!key) flags |= place.flags;
        }
        const int64_t pts = std::max(timestampUs - origin_, last_ + 1);
        const int64_t lasts = std::clamp<int64_t>(durationUs, 1, 10'000'000);
        packets_.clear();
        if (vpx_codec_encode(&codec_, &image, pts, static_cast<unsigned long>(lasts), flags, VPX_DL_REALTIME) != VPX_CODEC_OK) {
            error = "libvpx: " + why();
            return false;
        }
        first_ = false;
        last_ = pts;
        const bool separate = !s_.isVp8() && (s_.temporal > 1 || s_.spatial > 1);   // given() has them
        const void* iter = nullptr;
        while (const vpx_codec_cx_pkt_t* p = vpx_codec_get_cx_data(&codec_, &iter)) {
            if (separate || p->kind != VPX_CODEC_CX_FRAME_PKT) continue;
            take(*p, place);
        }
        // What was left out makes its place in the pattern nobody's: the next
        // takes it, and it stays whole.
        if (!packets_.empty() && s_.temporal > 1 && s_.isVp8()) place_ = (place_ + 1) % (s_.temporal == 2 ? 2 : 4);
        if (packets_.empty()) return true;
        const bool whole = packets_.front().packet.key;
        for (LayeredPacket& p : packets_) {
            p.packet.key = whole;
            p.packet.timestampUs = timestampUs;
            p.packet.durationUs = durationUs;
            p.layer.temporalCount = static_cast<uint8_t>(s_.temporal);
            p.layer.spatialCount = static_cast<uint8_t>(s_.spatial);
            p.layer.last = &p == &packets_.back();
            if (whole)
                for (int i = 0; i < s_.spatial; ++i) {
                    p.layer.widths[static_cast<size_t>(i)] = static_cast<uint16_t>(s_.width >> (s_.spatial - 1 - i));
                    p.layer.heights[static_cast<size_t>(i)] = static_cast<uint16_t>(s_.height >> (s_.spatial - 1 - i));
                }
            out.push_back(std::move(p));
        }
        return true;
    }

private:
    struct Place {
        uint8_t temporal = 0;
        bool sync = false;
        vpx_enc_frame_flags_t flags = 0;
    };

    // VP8's layers by which pictures it may look at: LAST is of layer 0, GOLDEN
    // of layer 1, and what nobody needs changes neither, nor the probabilities.
    Place placeOf(int at) const {
        constexpr vpx_enc_frame_flags_t kBase = VP8_EFLAG_NO_REF_GF | VP8_EFLAG_NO_REF_ARF | VP8_EFLAG_NO_UPD_GF | VP8_EFLAG_NO_UPD_ARF;
        constexpr vpx_enc_frame_flags_t kOnBase = VP8_EFLAG_NO_REF_GF | VP8_EFLAG_NO_REF_ARF;
        constexpr vpx_enc_frame_flags_t kNothing =
            VP8_EFLAG_NO_UPD_LAST | VP8_EFLAG_NO_UPD_GF | VP8_EFLAG_NO_UPD_ARF | VP8_EFLAG_NO_UPD_ENTROPY;
        if (at == 0) return {0, false, kBase};
        if (s_.temporal == 2) return {1, true, kOnBase | kNothing};
        if (at == 1) return {2, true, kOnBase | kNothing};
        if (at == 2) return {1, true, kOnBase | VP8_EFLAG_NO_UPD_LAST | VP8_EFLAG_NO_UPD_ARF | VP8_EFLAG_NO_UPD_ENTROPY};
        return {2, false, VP8_EFLAG_NO_REF_ARF | kNothing};
    }

    static void given(vpx_codec_cx_pkt_t* p, void* self) {
        auto& e = *static_cast<LayeredVpx*>(self);
        if (p->kind != VPX_CODEC_CX_FRAME_PKT || p->data.frame.sz == 0) return;
        vpx_svc_layer_id_t id{};
        vpx_codec_control(&e.codec_, VP9E_GET_SVC_LAYER_ID, &id);
        Place place;
        place.temporal = static_cast<uint8_t>(id.temporal_layer_id);
        place.sync = id.temporal_layer_id > 0;
        e.take(*p, place);
        e.packets_.back().layer.spatial = static_cast<uint8_t>(id.spatial_layer_id);
        e.packets_.back().layer.onLower = id.spatial_layer_id > 0;
    }

    void take(const vpx_codec_cx_pkt_t& p, const Place& place) {
        LayeredPacket one;
        const auto* b = static_cast<const uint8_t*>(p.data.frame.buf);
        one.packet.bytes.assign(b, b + p.data.frame.sz);
        one.packet.key = (p.data.frame.flags & VPX_FRAME_IS_KEY) != 0;
        one.layer.temporal = one.packet.key ? 0 : place.temporal;
        one.layer.sync = !one.packet.key && place.sync;
        packets_.push_back(std::move(one));
    }

    void share(int kbps) {
        static constexpr double kSpatial[kMostSpatial][kMostSpatial] = {{1, 0, 0}, {0.27, 0.73, 0}, {0.09, 0.25, 0.66}};
        static constexpr double kTemporal[kMostTemporal][kMostTemporal] = {{1, 0, 0}, {0.6, 1, 0}, {0.45, 0.65, 1}};
        vpx_codec_enc_cfg_t& c = config_;
        double left = std::clamp(kbps, 1, 1'000'000);
        // From the lowest up, each what it needs before there is another.
        std::array<double, kMostSpatial> each{};
        const auto spatial = static_cast<size_t>(s_.spatial);
        size_t on = spatial;
        const auto pixels = [&](size_t i) { return static_cast<double>(s_.width) * s_.height / (1 << 2 * (spatial - 1 - i)); };
        const auto least = [&](size_t i) { return pixels(i) * s_.fps * 0.02 / 1000; };
        while (on > 1 && left * kSpatial[on - 1][on - 1] < least(on - 1)) --on;
        for (size_t i = 0; i < on; ++i) each[i] = left * kSpatial[on - 1][i];
        unsigned total = 0;
        for (size_t i = 0; i < spatial; ++i) {
            const auto top = static_cast<unsigned>(std::lround(each[i]));
            c.ss_target_bitrate[i] = top;
            total += top;
            for (int t = 0; t < s_.temporal; ++t) {
                const double part = each[i] * kTemporal[s_.temporal - 1][t];
                c.layer_target_bitrate[i * static_cast<size_t>(s_.temporal) + static_cast<size_t>(t)] =
                    static_cast<unsigned>(std::lround(part));
            }
        }
        for (int t = 0; t < s_.temporal; ++t)
            c.ts_target_bitrate[t] = static_cast<unsigned>(std::max(1L, std::lround(left * kTemporal[s_.temporal - 1][t])));
        c.rc_target_bitrate = std::max(total, 1u);
    }

    std::string why() {
        const char* detail = vpx_codec_error_detail(&codec_);
        const char* text = vpx_codec_error(&codec_);
        return detail ? detail : text ? text : "it failed";
    }

    LayeredSettings s_;
    vpx_codec_ctx_t codec_{};
    vpx_codec_enc_cfg_t config_{};
    bool begun_ = false, first_ = true;
    int place_ = 0;
    int64_t origin_ = 0, last_ = -1;
    std::vector<LayeredPacket> packets_;   // of the picture it is at
};

class CallLayers final : public CodecWork {
public:
    CallLayers(Codec codec, CallPicturesOut out) : codec_(codec), out_(std::move(out)) {}

    bool run(CodecJob& job, const CodecSink&, std::string& error) override {
        if (job.kind != CodecJob::Kind::Picture || !job.picture || !out_.ready()) return true;
        const int64_t now = job.timestampUs, apart = now - last_;
        if (last_ && apart > 0) usual_ += (static_cast<double>(std::min<int64_t>(apart, 1'000'000)) - usual_) * 0.1;
        last_ = now;
        if (out_.behind()) {
            limitedAt_ = now;
            tell(0, now);
            return true;
        }
        const auto began = std::chrono::steady_clock::now();
        const std::vector<CallEncoding> encodings = out_.encodings();
        if (each_.size() != encodings.size()) each_.resize(encodings.size());
        const uint32_t keys = out_.keys();
        size_t on = 0;
        for (size_t i = 0; i < encodings.size(); ++i) on += encodings[i].active && out_.kbps(i) > 0 ? 1 : 0;
        for (size_t i = 0; i < encodings.size(); ++i) {
            One& one = each_[i];
            one.needKey = one.needKey || (keys >> i & 1);
            const int kbps = out_.kbps(i);
            if (!encodings[i].active || kbps <= 0) {
                one.needKey = true;
                continue;
            }
            if (encodings[i].mostFps > 0) {
                const auto least = static_cast<int64_t>(1e6 / std::max(encodings[i].mostFps, 0.1));
                if (now < one.due) continue;
                one.due = std::max(one.due + least, now - least / 2);
                if (one.due <= now) one.due = now + least * 9 / 10;
            }
            if (!encode(*job.picture, encodings[i], one, i, std::max(kbps, 20), encodings.size() == 1, on, now, error)) return false;
        }
        const auto spent = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - began).count();
        tell(spent, now);
        return true;
    }

private:
    struct One {
        std::unique_ptr<CallEncoder> encoder;
        LayeredSettings settings;
        bool needKey = true;
        int step = 0;
        int64_t changed = 0, due = 0;
        EncoderPlanes planes;
    };

    static constexpr double kSmaller[] = {1.0, 1.5, 2.0, 3.0, 4.0};
    static constexpr int kLast = 4;
    static constexpr double kPoor = 0.02, kGood = 0.045;   // bits for a pixel of a picture
    static constexpr double kBusy = 0.8, kEasy = 0.3;      // of the time from one picture to the next

    bool encode(const Picture& picture, const CallEncoding& wanted, One& one, size_t index, int kbps, bool alone, size_t on,
                int64_t now, std::string& error) {
        LayeredSettings s;
        s.codec = codec_;
        const bool h264 = codec_ == Codec::H264;
        s.temporal = h264 ? 1 : std::clamp(wanted.temporalLayers, 1, kMostTemporal);
        s.spatial = codec_ == Codec::VP9 ? std::clamp(wanted.spatialLayers, 1, kMostSpatial) : 1;
        s.fps = std::clamp(1e6 / usual_, 1.0, 240.0);
        if (wanted.mostFps > 0) s.fps = std::min(s.fps, wanted.mostFps);
        s.kbps = kbps;
        const double scale = std::isfinite(wanted.scaleDown) ? std::max(wanted.scaleDown, 1.0) : 1.0;
        // Of several encodings or layers the smaller ones are there already.
        if (alone && s.spatial == 1) chooseSize(picture, scale, s.fps, kbps, one, now);
        double by = scale * kSmaller[std::clamp(one.step + slower_, 0, kLast)];
        if (h264 && picture.width > 0 && picture.height > 0)
            by = std::min({by, picture.width / kLeastWidth, picture.height / kLeastHeight});
        const int whole = 2 << (s.spatial - 1);
        s.width = std::clamp(static_cast<int>(std::lround(picture.width / by)) / whole * whole, whole, 16382);
        s.height = std::clamp(static_cast<int>(std::lround(picture.height / by)) / whole * whole, whole, 16382);
        const unsigned cores = std::max(std::thread::hardware_concurrency(), 1u);
        s.threads = std::clamp<unsigned>(cores / 2 / static_cast<unsigned>(std::max<size_t>(on, 1)), 1u, 8u);

        const LayeredSettings& had = one.settings;
        const bool same = one.encoder && s.width == had.width && s.height == had.height && s.temporal == had.temporal &&
                          s.spatial == had.spatial;
        if (!same) {
            one.encoder.reset();   // the system may not have two at once
            one.encoder = h264 ? makeCallH264() : std::make_unique<LayeredVpx>();
            if (!one.encoder->begin(s, error)) {
                one.encoder.reset();
                return false;
            }
            one.settings = s;
            one.needKey = true;
            if (out_.size) out_.size(index, s.width, s.height);
        } else if (std::abs(kbps - had.kbps) * 20 > had.kbps) {
            one.encoder->setBitrate(kbps);
            one.settings.kbps = kbps;
        }
        if (!encoderPlanes(picture, s.width, s.height, one.planes)) {
            error = "the picture has no pixels";
            return false;
        }
        std::vector<LayeredPacket> packets;
        const auto lasts = static_cast<int64_t>(1e6 / s.fps);
        if (!one.encoder->encode(one.planes, now, lasts, one.needKey, packets, error)) return false;
        if (!packets.empty() && packets.front().packet.key) one.needKey = false;
        for (LayeredPacket& p : packets) {
            p.layer.encoding = static_cast<uint8_t>(index);
            out_.packet(std::move(p.packet), p.layer);
        }
        return true;
    }

    // Few bits show better in fewer pixels. Up again only after some seconds,
    // for each change of size costs a key picture.
    static void chooseSize(const Picture& p, double scale, double fps, int kbps, One& one, int64_t now) {
        const double pixels = static_cast<double>(p.width) * p.height / (scale * scale);
        if (pixels < 1) return;
        const double each = kbps * 1000.0 / fps / pixels;
        const auto bitsAt = [&](int step) { return each * kSmaller[step] * kSmaller[step]; };
        while (one.step < kLast && bitsAt(one.step) < kPoor && pixels / (kSmaller[one.step] * kSmaller[one.step]) > 40'000) {
            ++one.step;
            one.changed = now;
        }
        if (one.step > 0 && bitsAt(one.step - 1) > kGood && now - one.changed > 5'000'000) {
            --one.step;
            one.changed = now;
        }
    }

    // What it took, and smaller pictures where that is too long for this machine.
    void tell(int64_t spentUs, int64_t now) {
        if (spentUs > 0) load_ += (static_cast<double>(spentUs) / usual_ - load_) * 0.05;
        if (load_ > kBusy && slower_ < kLast && now - slowerAt_ > 3'000'000) {
            ++slower_;
            slowerAt_ = now;
            load_ = 0.5;
        } else if (slower_ > 0 && load_ < kEasy && now - slowerAt_ > 20'000'000) {
            --slower_;
            slowerAt_ = now;
        }
        const bool few = std::any_of(each_.begin(), each_.end(), [](const One& o) { return o.step > 0; }) ||
                         (limitedAt_ != 0 && now - limitedAt_ < 2'000'000);
        if (out_.spent)
            out_.spent(static_cast<uint64_t>(std::max<int64_t>(spentUs, 0)), slower_ > 0 ? CallPicturesOut::Limit::Processor
                                                                             : few       ? CallPicturesOut::Limit::Bandwidth
                                                                                         : CallPicturesOut::Limit::None);
    }

    Codec codec_;
    CallPicturesOut out_;
    std::vector<One> each_;
    int64_t last_ = 0;
    double usual_ = 33'333;   // from one picture to the next
    double load_ = 0;
    int slower_ = 0;
    int64_t slowerAt_ = 0, limitedAt_ = 0;
};

} // namespace

std::unique_ptr<CodecWork> callLayersWork(Codec codec, CallPicturesOut out) {
    return std::make_unique<CallLayers>(codec, std::move(out));
}

} // namespace bro::video
