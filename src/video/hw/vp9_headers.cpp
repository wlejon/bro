// VP9's superframes and uncompressed header (VP9 specification, annex B and 6.2).

#include "video/hw/vp9_headers.h"

#ifdef VK_KHR_video_decode_vp9

#include "video/bitstream.h"

#include <algorithm>

namespace bro::video::hw {

std::vector<std::span<const uint8_t>> framesOf(std::span<const uint8_t> packet) {
    std::vector<std::span<const uint8_t>> out;
    if (packet.empty()) return out;
    const uint8_t marker = packet.back();
    if ((marker & 0xe0) == 0xc0) {
        const size_t frames = size_t(marker & 7) + 1, each = size_t(marker >> 3 & 3) + 1, index = 2 + frames * each;
        if (packet.size() >= index && packet[packet.size() - index] == marker) {
            const uint8_t* p = packet.data() + packet.size() - index + 1;
            size_t at = 0;
            const size_t end = packet.size() - index;
            for (size_t f = 0; f < frames; ++f) {
                size_t size = 0;
                for (size_t i = 0; i < each; ++i) size |= size_t(*p++) << (8 * i);
                if (size > end - at) break;
                if (size) out.push_back(packet.subspan(at, size));
                at += size;
            }
            return out;
        }
    }
    out.push_back(packet);
    return out;
}

void Vp9Frame::link() {
    picture.pColorConfig = &color;
    picture.pLoopFilter = &loopFilter;
    picture.pSegmentation = &segmentation;
}

namespace {

int signedBits(BitReader& r, int bits) {
    const int v = int(r.u(bits));
    return r.flag() ? -v : v;
}

bool syncCode(BitReader& r) { return r.u(24) == 0x498342; }

bool readColor(BitReader& r, int profile, StdVideoVP9ColorConfig& c) {
    c = {};
    c.BitDepth = profile >= 2 ? (r.flag() ? 12 : 10) : 8;
    c.color_space = StdVideoVP9ColorSpace(r.u(3));
    const bool sampled = profile == 1 || profile == 3;
    if (c.color_space == STD_VIDEO_VP9_COLOR_SPACE_RGB) {
        c.flags.color_range = 1;
        return sampled && !r.flag();
    }
    c.flags.color_range = r.bit();
    c.subsampling_x = c.subsampling_y = 1;
    if (sampled) {
        c.subsampling_x = uint8_t(r.bit());
        c.subsampling_y = uint8_t(r.bit());
        return !r.flag();
    }
    return true;
}

Vp9Size readSize(BitReader& r) {
    Vp9Size s;
    s.width = int(r.u(16)) + 1;
    s.height = int(r.u(16)) + 1;
    return s;
}

void skipRenderSize(BitReader& r) {
    if (r.flag()) r.skip(32);
}

} // namespace

Vp9Headers::Result Vp9Headers::read(std::span<const uint8_t> frame, const Vp9Size (&places)[STD_VIDEO_VP9_NUM_REF_FRAMES], Vp9Frame& f) {
    f = {};
    StdVideoDecodeVP9PictureInfo& p = f.picture;
    BitReader r(frame);
    if (r.u(2) != 2) return Result::Broken;
    const uint32_t low = r.bit(), profile = low | r.bit() << 1;
    if (profile == 3 && r.flag()) return Result::Broken;
    p.profile = StdVideoVP9Profile(profile);
    f.showExisting = r.flag();
    if (f.showExisting) {
        f.existing = int(r.u(3));
        return !r.ok() ? Result::Broken : places[f.existing].width ? Result::Ok : Result::Missing;
    }
    p.frame_type = StdVideoVP9FrameType(r.bit());
    p.flags.show_frame = r.bit();
    p.flags.error_resilient_mode = r.bit();
    const bool resilient = p.flags.error_resilient_mode;

    if (f.key()) {
        if (!syncCode(r) || !readColor(r, int(profile), color_)) return Result::Broken;
        p.refresh_frame_flags = 0xff;
        f.size = readSize(r);
        skipRenderSize(r);
    } else {
        if (!p.flags.show_frame) p.flags.intra_only = r.bit();
        if (!resilient) p.reset_frame_context = uint8_t(r.u(2));
        if (p.flags.intra_only) {
            if (!syncCode(r)) return Result::Broken;
            if (profile > 0) {
                if (!readColor(r, int(profile), color_)) return Result::Broken;
            } else {
                color_ = {};
                color_.BitDepth = 8;
                color_.subsampling_x = color_.subsampling_y = 1;
                color_.color_space = STD_VIDEO_VP9_COLOR_SPACE_BT_601;
            }
            p.refresh_frame_flags = uint8_t(r.u(8));
            f.size = readSize(r);
            skipRenderSize(r);
        } else {
            p.refresh_frame_flags = uint8_t(r.u(8));
            for (int i = 0; i < 3; ++i) {
                f.references[i] = int(r.u(3));
                p.ref_frame_sign_bias_mask |= uint8_t(r.bit() << (i + 1));
            }
            if (!r.ok()) return Result::Broken;
            for (const int place : f.references)
                if (!places[place].width) return Result::Missing;
            bool found = false;
            for (int i = 0; i < 3 && !found; ++i) {
                found = r.flag();
                if (found) f.size = places[f.references[i]];
            }
            if (!found) f.size = readSize(r);
            skipRenderSize(r);
            p.flags.allow_high_precision_mv = r.bit();
            constexpr StdVideoVP9InterpolationFilter kFilters[4] = {
                STD_VIDEO_VP9_INTERPOLATION_FILTER_EIGHTTAP_SMOOTH, STD_VIDEO_VP9_INTERPOLATION_FILTER_EIGHTTAP,
                STD_VIDEO_VP9_INTERPOLATION_FILTER_EIGHTTAP_SHARP, STD_VIDEO_VP9_INTERPOLATION_FILTER_BILINEAR};
            p.interpolation_filter = r.flag() ? STD_VIDEO_VP9_INTERPOLATION_FILTER_SWITCHABLE : kFilters[r.u(2)];
        }
    }
    p.flags.refresh_frame_context = resilient ? 0u : r.bit();
    p.flags.frame_parallel_decoding_mode = resilient ? 1u : r.bit();
    p.frame_context_idx = uint8_t(r.u(2));
    if (f.intra() || resilient) {   // setup_past_independence
        loopFilter_ = {};
        loopFilter_.loop_filter_ref_deltas[0] = 1;
        loopFilter_.loop_filter_ref_deltas[2] = loopFilter_.loop_filter_ref_deltas[3] = -1;
        segmentation_ = {};
    }

    StdVideoVP9LoopFilter& l = loopFilter_;
    l.flags = {};
    l.update_ref_delta = l.update_mode_delta = 0;
    l.loop_filter_level = uint8_t(r.u(6));
    l.loop_filter_sharpness = uint8_t(r.u(3));
    l.flags.loop_filter_delta_enabled = r.bit();
    if (l.flags.loop_filter_delta_enabled) l.flags.loop_filter_delta_update = r.bit();
    if (l.flags.loop_filter_delta_update) {
        for (int i = 0; i < 4; ++i) {
            if (!r.flag()) continue;
            l.update_ref_delta |= uint8_t(1 << i);
            l.loop_filter_ref_deltas[i] = int8_t(signedBits(r, 6));
        }
        for (int i = 0; i < 2; ++i) {
            if (!r.flag()) continue;
            l.update_mode_delta |= uint8_t(1 << i);
            l.loop_filter_mode_deltas[i] = int8_t(signedBits(r, 6));
        }
    }

    const auto delta = [&] { return r.flag() ? int8_t(signedBits(r, 4)) : int8_t(0); };
    p.base_q_idx = uint8_t(r.u(8));
    p.delta_q_y_dc = delta();
    p.delta_q_uv_dc = delta();
    p.delta_q_uv_ac = delta();

    StdVideoVP9Segmentation& s = segmentation_;
    const uint32_t absolute = s.flags.segmentation_abs_or_delta_update;
    s.flags = {};
    s.flags.segmentation_abs_or_delta_update = absolute;
    p.flags.segmentation_enabled = r.bit();
    if (p.flags.segmentation_enabled) {
        const auto probability = [&](bool said) { return said && r.flag() ? uint8_t(r.u(8)) : uint8_t(255); };
        s.flags.segmentation_update_map = r.bit();
        if (s.flags.segmentation_update_map) {
            for (uint8_t& t : s.segmentation_tree_probs) t = probability(true);
            s.flags.segmentation_temporal_update = r.bit();
            for (uint8_t& t : s.segmentation_pred_prob) t = probability(s.flags.segmentation_temporal_update);
        }
        s.flags.segmentation_update_data = r.bit();
        if (s.flags.segmentation_update_data) {
            s.flags.segmentation_abs_or_delta_update = r.bit();
            constexpr int kBits[4] = {8, 6, 2, 0};
            for (int i = 0; i < 8; ++i) {
                s.FeatureEnabled[i] = 0;
                for (int j = 0; j < 4; ++j) {
                    s.FeatureData[i][j] = 0;
                    if (!r.flag()) continue;
                    s.FeatureEnabled[i] |= uint8_t(1 << j);
                    s.FeatureData[i][j] = int16_t(j < 2 ? signedBits(r, kBits[j]) : int(r.u(kBits[j])));
                }
            }
        }
    }

    const int across = (f.size.width + 63) / 64;
    int least = 0, most = 1;
    while ((64 << least) < across) ++least;
    while ((across >> most) >= 4) ++most;
    --most;
    p.tile_cols_log2 = uint8_t(least);
    while (p.tile_cols_log2 < most && r.flag()) ++p.tile_cols_log2;
    p.tile_rows_log2 = uint8_t(r.bit());
    if (p.tile_rows_log2) p.tile_rows_log2 = uint8_t(1 + r.bit());
    f.compressedBytes = r.u(16);
    f.headerBytes = uint32_t((r.position() + 7) / 8);
    if (!r.ok() || f.compressedBytes == 0 || size_t(f.headerBytes) + f.compressedBytes >= frame.size()) return Result::Broken;

    p.flags.UsePrevFrameMvs = !resilient && f.size == last_ && lastShown_ && !lastIntraOnly_;
    last_ = f.size;
    lastShown_ = p.flags.show_frame;
    lastIntraOnly_ = p.flags.intra_only;
    f.color = color_;
    f.loopFilter = loopFilter_;
    f.segmentation = segmentation_;
    return Result::Ok;
}

PictureColour Vp9Headers::colour() const {
    PictureColour c;
    c.fullRange = color_.flags.color_range != 0;
    switch (color_.color_space) {
        case STD_VIDEO_VP9_COLOR_SPACE_BT_601:
        case STD_VIDEO_VP9_COLOR_SPACE_SMPTE_170: c.matrix = 6; break;
        case STD_VIDEO_VP9_COLOR_SPACE_BT_709: c.matrix = 1; break;
        case STD_VIDEO_VP9_COLOR_SPACE_BT_2020: c.matrix = 9; break;
        default: break;
    }
    return c;
}

} // namespace bro::video::hw

#endif
