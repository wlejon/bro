#include "video/av1_obu.h"

namespace bro::video {

namespace {

constexpr int kObuSequenceHeader = 1;
constexpr int kObuTemporalDelimiter = 2;

// One OBU of a buffer: where it starts, its header's type, where its payload
// starts and ends (the end of the buffer for an OBU with no size field).
struct Obu {
    size_t start = 0, payload = 0, end = 0;
    int type = 0;
};

bool nextObu(std::span<const uint8_t> b, size_t pos, Obu& o) {
    if (pos >= b.size()) return false;
    o.start = pos;
    const uint8_t h = b[pos++];
    if (h & 0x80) return false;                 // forbidden bit
    o.type = (h >> 3) & 0x0F;
    if (h & 0x04) {                             // extension header
        if (pos >= b.size()) return false;
        ++pos;
    }
    if (h & 0x02) {                             // size field: leb128
        uint64_t sz = 0;
        int i = 0;
        for (; i < 8; ++i) {
            if (pos >= b.size()) return false;
            const uint8_t c = b[pos++];
            sz |= uint64_t(c & 0x7F) << (7 * i);
            if (!(c & 0x80)) break;
        }
        if (i == 8 || sz > b.size() - pos) return false;
        o.payload = pos;
        o.end = pos + size_t(sz);
    } else {
        o.payload = pos;
        o.end = b.size();
    }
    return true;
}

// Bits of a sequence header, most significant first (the spec's f(n)).
struct Bits {
    std::span<const uint8_t> b;
    size_t bit = 0;
    bool over = false;
    uint32_t f(int n) {
        uint32_t v = 0;
        for (int i = 0; i < n; ++i) {
            if (bit >= b.size() * 8) { over = true; return 0; }
            v = (v << 1) | ((b[bit >> 3] >> (7 - (bit & 7))) & 1u);
            ++bit;
        }
        return v;
    }
    void uvlc() {
        int zeros = 0;
        while (!over && f(1) == 0) ++zeros;
        if (zeros < 32) f(zeros);
    }
};

}  // namespace

std::vector<uint8_t> av1BlockFromTemporalUnit(std::span<const uint8_t> tu) {
    std::vector<uint8_t> out;
    out.reserve(tu.size());
    Obu o;
    for (size_t pos = 0; pos < tu.size(); pos = o.end) {
        if (!nextObu(tu, pos, o)) return {};
        if (o.type != kObuTemporalDelimiter) out.insert(out.end(), tu.begin() + o.start, tu.begin() + o.end);
    }
    return out;
}

std::vector<uint8_t> av1CodecPrivate(std::span<const uint8_t> tu) {
    Obu o;
    for (size_t pos = 0; pos < tu.size(); pos = o.end) {
        if (!nextObu(tu, pos, o)) return {};
        if (o.type != kObuSequenceHeader) continue;

        // The sequence header (AV1 spec 5.5), as far as the colour config.
        Bits r{tu.subspan(o.payload, o.end - o.payload)};
        const uint32_t profile = r.f(3);
        r.f(1);                                     // still_picture
        const bool reduced = r.f(1);
        uint32_t level0 = 0, tier0 = 0;
        if (reduced) {
            level0 = r.f(5);
        } else {
            bool decoderModel = false;
            uint32_t bufferDelayLen = 0;
            if (r.f(1)) {                           // timing_info_present_flag
                r.f(32); r.f(32);                   // num_units_in_display_tick, time_scale
                if (r.f(1)) r.uvlc();               // equal_picture_interval: num_ticks_per_picture_minus_1
                decoderModel = r.f(1);
                if (decoderModel) {
                    bufferDelayLen = r.f(5) + 1;
                    r.f(32);                        // num_units_in_decoding_tick
                    r.f(5); r.f(5);                 // buffer_removal_time / frame_presentation_time lengths
                }
            }
            const bool initialDisplayDelay = r.f(1);
            const uint32_t ops = r.f(5) + 1;
            for (uint32_t i = 0; i < ops; ++i) {
                r.f(12);                            // operating_point_idc
                const uint32_t level = r.f(5);
                const uint32_t tier = level > 7 ? r.f(1) : 0;
                if (i == 0) { level0 = level; tier0 = tier; }
                if (decoderModel && r.f(1)) {       // decoder_model_present_for_this_op
                    r.f(int(bufferDelayLen)); r.f(int(bufferDelayLen));
                    r.f(1);                         // low_delay_mode_flag
                }
                if (initialDisplayDelay && r.f(1)) r.f(4);
            }
        }
        const int wBits = int(r.f(4)) + 1, hBits = int(r.f(4)) + 1;
        r.f(wBits); r.f(hBits);                     // max_frame_width / height _minus_1
        if (!reduced && r.f(1)) { r.f(4); r.f(3); } // frame_id_numbers_present_flag
        r.f(1); r.f(1); r.f(1);                     // 128x128 superblock, filter intra, intra edge
        if (!reduced) {
            r.f(1); r.f(1); r.f(1); r.f(1);         // interintra, masked, warped motion, dual filter
            const bool orderHint = r.f(1);
            if (orderHint) { r.f(1); r.f(1); }      // jnt_comp, ref_frame_mvs
            uint32_t forceScreenContent = 2;        // SELECT_SCREEN_CONTENT_TOOLS
            if (!r.f(1)) forceScreenContent = r.f(1);
            if (forceScreenContent > 0 && !r.f(1)) r.f(1);  // seq_choose_integer_mv, seq_force_integer_mv
            if (orderHint) r.f(3);                  // order_hint_bits_minus_1
        }
        r.f(1); r.f(1); r.f(1);                     // superres, cdef, restoration
        // color_config
        const uint32_t highBitdepth = r.f(1);
        const uint32_t twelveBit = (profile == 2 && highBitdepth) ? r.f(1) : 0;
        const uint32_t mono = profile == 1 ? 0 : r.f(1);
        uint32_t cp = 2, tc = 2, mc = 2;
        if (r.f(1)) { cp = r.f(8); tc = r.f(8); mc = r.f(8); }
        uint32_t ssx = 1, ssy = 1, csp = 0;
        if (mono) {
            r.f(1);                                 // color_range
        } else if (cp == 1 && tc == 13 && mc == 0) {
            ssx = ssy = 0;                          // sRGB
        } else {
            r.f(1);                                 // color_range
            if (profile == 0) { ssx = ssy = 1; }
            else if (profile == 1) { ssx = ssy = 0; }
            else if (twelveBit) { ssx = r.f(1); ssy = ssx ? r.f(1) : 0; }
            else { ssx = 1; ssy = 0; }
            if (ssx && ssy) csp = r.f(2);
        }
        if (r.over) return {};

        std::vector<uint8_t> av1c = {
            0x81,                                   // marker, version 1
            uint8_t((profile << 5) | level0),
            uint8_t((tier0 << 7) | (highBitdepth << 6) | (twelveBit << 5) | (mono << 4) | (ssx << 3) | (ssy << 2) | csp),
            0x00,                                   // no initial_presentation_delay
        };
        av1c.insert(av1c.end(), tu.begin() + o.start, tu.begin() + o.end);
        return av1c;
    }
    return {};
}

}  // namespace bro::video
