// AV1's OBUs, sequence header and tile groups (AV1 specification, 5.3 to 5.5 and 5.11.1).

#include "video/hw/av1_headers.h"

#ifdef VK_KHR_video_decode_av1

#include "video/bitstream.h"

namespace bro::video::hw {

bool nextObu(std::span<const uint8_t> d, size_t& at, Obu& out) {
    if (at >= d.size()) return false;
    out = {};
    size_t p = at;
    out.at = p;
    const uint8_t head = d[p++];
    if (head & 0x80) return false;
    out.type = head >> 3 & 15;
    out.extended = head & 4;
    if (out.extended) {
        if (p >= d.size()) return false;
        out.temporal = d[p] >> 5;
        out.spatial = d[p] >> 3 & 3;
        ++p;
    }
    size_t size = d.size() - p;
    if (head & 2) {
        uint64_t said = 0;
        for (int i = 0;; ++i) {
            if (i == 8 || p >= d.size()) return false;
            const uint8_t b = d[p++];
            said |= uint64_t(b & 0x7f) << (7 * i);
            if (!(b & 0x80)) break;
        }
        if (said > d.size() - p) return false;
        size = size_t(said);
    }
    out.payloadAt = p;
    out.end = at = p + size;
    return true;
}

PictureColour Av1Sequence::colour() const {
    PictureColour c;
    c.primaries = uint8_t(color.color_primaries);
    c.transfer = uint8_t(color.transfer_characteristics);
    c.matrix = uint8_t(color.matrix_coefficients);
    c.fullRange = color.flags.color_range != 0;
    return c;
}

StdVideoAV1SequenceHeader Av1Sequence::linked() const {
    StdVideoAV1SequenceHeader h = header;
    h.pColorConfig = &color;
    h.pTimingInfo = h.flags.timing_info_present_flag ? &timing : nullptr;
    return h;
}

namespace {

void readColor(BitReader& r, int profile, StdVideoAV1ColorConfig& c) {
    const bool high = r.flag();
    if (profile == 2 && high) c.BitDepth = r.flag() ? 12 : 10;
    else c.BitDepth = high ? 10 : 8;
    c.flags.mono_chrome = profile == 1 ? 0 : r.bit();
    c.flags.color_description_present_flag = r.bit();
    int primaries = 2, transfer = 2, matrix = 2;
    if (c.flags.color_description_present_flag) {
        primaries = int(r.u(8));
        transfer = int(r.u(8));
        matrix = int(r.u(8));
    }
    c.color_primaries = StdVideoAV1ColorPrimaries(primaries);
    c.transfer_characteristics = StdVideoAV1TransferCharacteristics(transfer);
    c.matrix_coefficients = StdVideoAV1MatrixCoefficients(matrix);
    c.chroma_sample_position = STD_VIDEO_AV1_CHROMA_SAMPLE_POSITION_UNKNOWN;
    if (c.flags.mono_chrome) {
        c.flags.color_range = r.bit();
        c.subsampling_x = c.subsampling_y = 1;
        return;
    }
    if (primaries == 1 && transfer == 13 && matrix == 0) {   // sRGB
        c.flags.color_range = 1;
    } else {
        c.flags.color_range = r.bit();
        if (profile == 0) {
            c.subsampling_x = c.subsampling_y = 1;
        } else if (profile == 2) {
            c.subsampling_x = c.BitDepth == 12 ? uint8_t(r.bit()) : uint8_t(1);
            if (c.BitDepth == 12 && c.subsampling_x) c.subsampling_y = uint8_t(r.bit());
        }
        if (c.subsampling_x && c.subsampling_y) c.chroma_sample_position = StdVideoAV1ChromaSamplePosition(r.u(2));
    }
    c.flags.separate_uv_delta_q = r.bit();
}

} // namespace

bool readSequence(std::span<const uint8_t> payload, Av1Sequence& s) {
    BitReader r(payload);
    s = {};
    StdVideoAV1SequenceHeader& h = s.header;
    const int profile = int(r.u(3));
    if (profile > 2) return false;
    h.seq_profile = StdVideoAV1Profile(profile);
    h.flags.still_picture = r.bit();
    h.flags.reduced_still_picture_header = r.bit();
    const bool reduced = h.flags.reduced_still_picture_header;
    if (reduced) {
        s.points.resize(1);
        r.skip(5);   // seq_level_idx
    } else {
        h.flags.timing_info_present_flag = r.bit();
        int delayBits = 0;
        if (h.flags.timing_info_present_flag) {
            s.timing.num_units_in_display_tick = r.u(32);
            s.timing.time_scale = r.u(32);
            s.timing.flags.equal_picture_interval = r.bit();
            if (s.timing.flags.equal_picture_interval) s.timing.num_ticks_per_picture_minus_1 = r.ue();
            s.decoderModel = r.flag();
            if (s.decoderModel) {
                delayBits = int(r.u(5)) + 1;
                r.skip(32);   // num_units_in_decoding_tick
                s.removalTimeBits = int(r.u(5)) + 1;
                s.presentationTimeBits = int(r.u(5)) + 1;
            }
        }
        h.flags.initial_display_delay_present_flag = r.bit();
        s.points.resize(r.u(5) + 1);
        for (Av1Sequence::OperatingPoint& p : s.points) {
            p.idc = int(r.u(12));
            if (r.u(5) > 7) r.skip(1);   // seq_level_idx, seq_tier
            if (s.decoderModel) {
                p.decoderModel = r.flag();
                if (p.decoderModel) r.skip(size_t(delayBits) * 2 + 1);
            }
            if (h.flags.initial_display_delay_present_flag && r.flag()) r.skip(4);
        }
    }
    h.frame_width_bits_minus_1 = uint8_t(r.u(4));
    h.frame_height_bits_minus_1 = uint8_t(r.u(4));
    h.max_frame_width_minus_1 = uint16_t(r.u(h.frame_width_bits_minus_1 + 1));
    h.max_frame_height_minus_1 = uint16_t(r.u(h.frame_height_bits_minus_1 + 1));
    if (!reduced) h.flags.frame_id_numbers_present_flag = r.bit();
    if (h.flags.frame_id_numbers_present_flag) {
        h.delta_frame_id_length_minus_2 = uint8_t(r.u(4));
        h.additional_frame_id_length_minus_1 = uint8_t(r.u(3));
    }
    h.flags.use_128x128_superblock = r.bit();
    h.flags.enable_filter_intra = r.bit();
    h.flags.enable_intra_edge_filter = r.bit();
    h.seq_force_screen_content_tools = STD_VIDEO_AV1_SELECT_SCREEN_CONTENT_TOOLS;
    h.seq_force_integer_mv = STD_VIDEO_AV1_SELECT_INTEGER_MV;
    if (!reduced) {
        h.flags.enable_interintra_compound = r.bit();
        h.flags.enable_masked_compound = r.bit();
        h.flags.enable_warped_motion = r.bit();
        h.flags.enable_dual_filter = r.bit();
        h.flags.enable_order_hint = r.bit();
        if (h.flags.enable_order_hint) {
            h.flags.enable_jnt_comp = r.bit();
            h.flags.enable_ref_frame_mvs = r.bit();
        }
        if (!r.flag()) h.seq_force_screen_content_tools = uint8_t(r.bit());
        if (h.seq_force_screen_content_tools > 0 && !r.flag()) h.seq_force_integer_mv = uint8_t(r.bit());
        if (h.flags.enable_order_hint) h.order_hint_bits_minus_1 = uint8_t(r.u(3));
    }
    h.flags.enable_superres = r.bit();
    h.flags.enable_cdef = r.bit();
    h.flags.enable_restoration = r.bit();
    readColor(r, profile, s.color);
    h.flags.film_grain_params_present = r.bit();
    return r.ok();
}

bool readTileGroup(std::span<const uint8_t> packet, size_t at, size_t end, const Av1Frame& frame, Av1Tiles& tiles) {
    if (at >= end || end > packet.size()) return false;
    const int count = frame.tileCount();
    BitReader r(packet.subspan(at, end - at));
    int first = 0, last = count - 1;
    if (count > 1 && r.flag()) {
        const int bits = frame.columnsLog2 + frame.rowsLog2;
        first = int(r.u(bits));
        last = int(r.u(bits));
    }
    if (!r.ok() || size_t(first) != tiles.offsets.size() || last < first || last >= count) return false;
    size_t p = at + (r.position() + 7) / 8;
    for (int t = first; t <= last; ++t) {
        size_t size = 0;
        if (t == last) {
            size = p <= end ? end - p : 0;
        } else {
            const size_t bytes = size_t(frame.tiles.tile_size_bytes_minus_1) + 1;
            if (p + bytes > end) return false;
            for (size_t i = 0; i < bytes; ++i) size |= size_t(packet[p + i]) << (8 * i);
            ++size;
            p += bytes;
        }
        if (size == 0 || p > end || size > end - p) return false;
        tiles.offsets.push_back(uint32_t(p));
        tiles.sizes.push_back(uint32_t(size));
        p += size;
    }
    return true;
}

} // namespace bro::video::hw

#endif
