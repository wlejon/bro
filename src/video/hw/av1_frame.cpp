// AV1's frame header (AV1 specification, 5.9 and the processes of 7 that reading it needs).

#include "video/hw/av1_headers.h"

#ifdef VK_KHR_video_decode_av1

#include "video/bitstream.h"

#include <algorithm>
#include <cstring>

namespace bro::video::hw {
namespace {

constexpr int kNames = STD_VIDEO_AV1_REFS_PER_FRAME;   // LAST to ALTREF, 1 to 7
constexpr int kPlaces = STD_VIDEO_AV1_NUM_REF_FRAMES;
constexpr int8_t kRefDeltas[8] = {1, 0, 0, 0, -1, 0, -1, -1};
enum { Identity = 0, Translation = 1, RotZoom = 2, Affine = 3 };

int log2Of(int unit, int target) {   // tile_log2
    int k = 0;
    while ((unit << k) < target) ++k;
    return k;
}

void identity(StdVideoAV1GlobalMotion& m) {
    m = {};
    for (auto& p : m.gm_params) p[2] = p[5] = 1 << 16;
}

class Reader {
public:
    Reader(std::span<const uint8_t> payload, const Obu& obu, const Av1Sequence& sequence, const Av1Reference (&references)[kPlaces], Av1Frame& frame)
        : r(payload), obu_(obu), seq(sequence), h(sequence.header), refs(references), f(frame), p(frame.picture) {}

    HeaderResult read() {
        const HeaderResult result = uncompressed();
        f.bits = r.position();
        return result == HeaderResult::Ok && !r.ok() ? HeaderResult::Broken : result;
    }

private:
    int signedBits(int n) {   // su(n)
        const int v = int(r.u(n)), sign = 1 << (n - 1);
        return v & sign ? v - 2 * sign : v;
    }
    int below(int n) {   // ns(n)
        int w = 0;
        for (int x = n; x; x >>= 1) ++w;
        const int m = (1 << w) - n, v = int(r.u(w - 1));
        return v < m ? v : (v << 1) - m + int(r.bit());
    }
    // How far order hint `a` is after `b`.
    int distance(int a, int b) const {
        if (!h.flags.enable_order_hint) return 0;
        const int m = 1 << (seq.orderHintBits() - 1), d = a - b;
        return (d & (m - 1)) - (d & m);
    }

    HeaderResult uncompressed() {
        const bool reduced = h.flags.reduced_still_picture_header, ids = h.flags.frame_id_numbers_present_flag;
        const bool timed = seq.decoderModel && !seq.timing.flags.equal_picture_interval;
        const int idBits = ids ? seq.frameIdBits() : 0;
        p.frame_type = STD_VIDEO_AV1_FRAME_TYPE_KEY;
        f.show = true;
        p.flags.error_resilient_mode = 1;
        if (!reduced) {
            f.showExisting = r.flag();
            if (f.showExisting) {
                f.existing = int(r.u(3));
                if (timed) r.skip(size_t(seq.presentationTimeBits));
                if (ids) r.skip(size_t(idBits));
                return !r.ok() ? HeaderResult::Broken : refs[f.existing].valid ? HeaderResult::Ok : HeaderResult::Missing;
            }
            p.frame_type = StdVideoAV1FrameType(r.u(2));
            f.show = r.flag();
            if (f.show && timed) r.skip(size_t(seq.presentationTimeBits));
            f.showable = f.show ? p.frame_type != STD_VIDEO_AV1_FRAME_TYPE_KEY : r.flag();
            if (p.frame_type != STD_VIDEO_AV1_FRAME_TYPE_SWITCH && !(p.frame_type == STD_VIDEO_AV1_FRAME_TYPE_KEY && f.show))
                p.flags.error_resilient_mode = r.bit();
        }
        const bool intra = f.intra(), key = p.frame_type == STD_VIDEO_AV1_FRAME_TYPE_KEY, change = p.frame_type == STD_VIDEO_AV1_FRAME_TYPE_SWITCH;
        const bool resilient = p.flags.error_resilient_mode;

        p.flags.disable_cdf_update = r.bit();
        p.flags.allow_screen_content_tools =
            h.seq_force_screen_content_tools == STD_VIDEO_AV1_SELECT_SCREEN_CONTENT_TOOLS ? r.bit() : h.seq_force_screen_content_tools & 1u;
        if (p.flags.allow_screen_content_tools)
            p.flags.force_integer_mv = h.seq_force_integer_mv == STD_VIDEO_AV1_SELECT_INTEGER_MV ? r.bit() : h.seq_force_integer_mv & 1u;
        if (intra) p.flags.force_integer_mv = 1;
        if (ids) p.current_frame_id = r.u(idBits);
        p.flags.frame_size_override_flag = change ? 1u : reduced ? 0u : r.bit();
        p.OrderHint = uint8_t(r.u(seq.orderHintBits()));
        p.primary_ref_frame = intra || resilient ? uint8_t(STD_VIDEO_AV1_PRIMARY_REF_NONE) : uint8_t(r.u(3));
        if (seq.decoderModel) {
            p.flags.buffer_removal_time_present_flag = r.bit();
            if (p.flags.buffer_removal_time_present_flag) {
                for (const Av1Sequence::OperatingPoint& o : seq.points) {
                    if (o.decoderModel && (o.idc == 0 || ((o.idc >> obu_.temporal & 1) && (o.idc >> (obu_.spatial + 8) & 1))))
                        r.skip(size_t(seq.removalTimeBits));
                }
            }
        }
        p.refresh_frame_flags = change || (key && f.show) ? uint8_t(0xff) : uint8_t(r.u(8));
        if ((!intra || p.refresh_frame_flags != 0xff) && resilient && h.flags.enable_order_hint) {
            // Frames that never came are said here by their order; making something up for them is not for this decoder.
            bool missing = false;
            for (const Av1Reference& ref : refs) {
                const uint32_t hint = r.u(seq.orderHintBits());
                missing = missing || !ref.valid || ref.orderHint != hint;
            }
            if (missing && !intra) return HeaderResult::Missing;
        }

        if (intra) {
            if (!frameSize()) return HeaderResult::Broken;
            renderSize();
            if (p.flags.allow_screen_content_tools && f.upscaledWidth == f.frameWidth) p.flags.allow_intrabc = r.bit();
        } else {
            const HeaderResult made = interReferences(resilient, idBits);
            if (made != HeaderResult::Ok) return made;
        }
        p.flags.disable_frame_end_update_cdf = reduced || p.flags.disable_cdf_update ? 1u : r.bit();

        // What carries over from the frame this one is coded after, or the defaults.
        const Av1Reference* const before = p.primary_ref_frame == STD_VIDEO_AV1_PRIMARY_REF_NONE ? nullptr : &refs[f.references[p.primary_ref_frame]];
        if (before) {
            std::copy_n(before->refDeltas, 8, f.loopFilter.loop_filter_ref_deltas);
            std::copy_n(before->modeDeltas, 2, f.loopFilter.loop_filter_mode_deltas);
            f.segmentation = before->segmentation;
        } else {
            std::copy_n(kRefDeltas, 8, f.loopFilter.loop_filter_ref_deltas);
        }

        if (!tileInfo()) return HeaderResult::Broken;
        quantization();
        segmentation(before != nullptr);
        if (f.quantization.base_q_idx > 0) p.flags.delta_q_present = r.bit();
        if (p.flags.delta_q_present) {
            p.delta_q_res = uint8_t(r.u(2));
            if (!p.flags.allow_intrabc) p.flags.delta_lf_present = r.bit();
            if (p.flags.delta_lf_present) {
                p.delta_lf_res = uint8_t(r.u(2));
                p.flags.delta_lf_multi = r.bit();
            }
        }
        const bool lossless = codedLossless();
        loopFilter(lossless);
        cdef(lossless);
        restoration(lossless && f.frameWidth == f.upscaledWidth);
        p.TxMode = lossless ? STD_VIDEO_AV1_TX_MODE_ONLY_4X4 : r.flag() ? STD_VIDEO_AV1_TX_MODE_SELECT : STD_VIDEO_AV1_TX_MODE_LARGEST;
        if (!intra) p.flags.reference_select = r.bit();
        skipMode(intra);
        if (!intra && !resilient && h.flags.enable_warped_motion) p.flags.allow_warped_motion = r.bit();
        p.flags.reduced_tx_set = r.bit();
        globalMotion(intra, before);
        if (!filmGrain()) return HeaderResult::Broken;
        return HeaderResult::Ok;
    }

    // --- Size and references ---

    bool superres() {
        f.frameWidth = f.upscaledWidth;
        if (h.flags.enable_superres) p.flags.use_superres = r.bit();
        if (p.flags.use_superres) {
            p.coded_denom = uint8_t(r.u(3));
            const int denominator = p.coded_denom + 9;
            f.frameWidth = (f.upscaledWidth * 8 + denominator / 2) / denominator;
        }
        return f.frameWidth > 0 && f.height > 0;
    }
    bool frameSize() {
        if (p.flags.frame_size_override_flag) {
            f.upscaledWidth = int(r.u(h.frame_width_bits_minus_1 + 1)) + 1;
            f.height = int(r.u(h.frame_height_bits_minus_1 + 1)) + 1;
        } else {
            f.upscaledWidth = seq.width();
            f.height = seq.height();
        }
        return superres();
    }
    void renderSize() {
        f.renderWidth = f.upscaledWidth;
        f.renderHeight = f.height;
        p.flags.render_and_frame_size_different = r.bit();
        if (p.flags.render_and_frame_size_different) {
            f.renderWidth = int(r.u(16)) + 1;
            f.renderHeight = int(r.u(16)) + 1;
        }
    }

    HeaderResult interReferences(bool resilient, int idBits) {
        if (h.flags.enable_order_hint) p.flags.frame_refs_short_signaling = r.bit();
        if (p.flags.frame_refs_short_signaling) {
            const int last = int(r.u(3)), golden = int(r.u(3));
            for (const Av1Reference& ref : refs)
                if (!ref.valid) return HeaderResult::Missing;
            if (!shortReferences(last, golden)) return HeaderResult::Broken;
        }
        for (int i = 0; i < kNames; ++i) {
            if (!p.flags.frame_refs_short_signaling) f.references[i] = int(r.u(3));
            if (idBits) {
                const uint32_t delta = r.u(h.delta_frame_id_length_minus_2 + 2) + 1, all = 1u << idBits;
                p.expectedFrameId[i + 1] = (p.current_frame_id + all - delta % all) % all;
            }
        }
        for (const int place : f.references)
            if (!refs[place].valid) return HeaderResult::Missing;

        bool found = false;
        if (p.flags.frame_size_override_flag && !resilient) {
            for (int i = 0; i < kNames && !found; ++i) {
                found = r.flag();
                if (!found) continue;
                const Av1Reference& ref = refs[f.references[i]];
                f.upscaledWidth = ref.upscaledWidth;
                f.height = ref.height;
                f.renderWidth = ref.renderWidth;
                f.renderHeight = ref.renderHeight;
                if (!superres()) return HeaderResult::Broken;
            }
        }
        if (!found) {
            if (!frameSize()) return HeaderResult::Broken;
            renderSize();
        }
        if (!p.flags.force_integer_mv) p.flags.allow_high_precision_mv = r.bit();
        p.flags.is_filter_switchable = r.bit();
        p.interpolation_filter = p.flags.is_filter_switchable ? STD_VIDEO_AV1_INTERPOLATION_FILTER_SWITCHABLE : StdVideoAV1InterpolationFilter(r.u(2));
        p.flags.is_motion_mode_switchable = r.bit();
        if (!resilient && h.flags.enable_ref_frame_mvs) p.flags.use_ref_frame_mvs = r.bit();
        for (int i = 0; i < kNames; ++i) {
            const uint8_t hint = refs[f.references[i]].orderHint;
            p.OrderHints[i + 1] = hint;
            if (distance(hint, p.OrderHint) > 0) f.signBias |= uint8_t(1 << (i + 1));
        }
        return HeaderResult::Ok;
    }

    // set_frame_refs: all seven from two, by the order of what is kept.
    bool shortReferences(int last, int golden) {
        int* const to = f.references;
        std::fill_n(to, kNames, -1);
        to[0] = last;     // LAST
        to[3] = golden;   // GOLDEN
        const int middle = 1 << (seq.orderHintBits() - 1);
        int shifted[kPlaces];
        bool used[kPlaces]{};
        for (int i = 0; i < kPlaces; ++i) shifted[i] = middle + distance(refs[i].orderHint, p.OrderHint);
        if (shifted[last] >= middle || shifted[golden] >= middle) return false;
        used[last] = used[golden] = true;
        const auto pick = [&](bool backward, auto&& better) {
            int best = -1;
            for (int i = 0; i < kPlaces; ++i)
                if (!used[i] && (shifted[i] >= middle) == backward && (best < 0 || better(shifted[i], shifted[best]))) best = i;
            return best;
        };
        const auto take = [&](int name, int place) {
            if (place < 0) return;
            to[name - 1] = place;
            used[place] = true;
        };
        const auto latest = [](int a, int b) { return a >= b; };
        const auto earliest = [](int a, int b) { return a < b; };
        take(STD_VIDEO_AV1_REFERENCE_NAME_ALTREF_FRAME, pick(true, latest));
        take(STD_VIDEO_AV1_REFERENCE_NAME_BWDREF_FRAME, pick(true, earliest));
        take(STD_VIDEO_AV1_REFERENCE_NAME_ALTREF2_FRAME, pick(true, earliest));
        for (const int name : {STD_VIDEO_AV1_REFERENCE_NAME_LAST2_FRAME, STD_VIDEO_AV1_REFERENCE_NAME_LAST3_FRAME, STD_VIDEO_AV1_REFERENCE_NAME_BWDREF_FRAME,
                               STD_VIDEO_AV1_REFERENCE_NAME_ALTREF2_FRAME, STD_VIDEO_AV1_REFERENCE_NAME_ALTREF_FRAME})
            if (to[name - 1] < 0) take(name, pick(false, latest));
        int first = 0;
        for (int i = 1; i < kPlaces; ++i)
            if (shifted[i] < shifted[first]) first = i;
        for (int i = 0; i < kNames; ++i)
            if (to[i] < 0) to[i] = first;
        return true;
    }

    // --- Tiles ---

    // One direction of them: where each starts, in superblocks of `shift` 4x4 units' log2.
    int uniform(int blocks, int log2, int shift, int units, uint16_t* starts, uint16_t* lessOne) {
        const int each = (blocks + (1 << log2) - 1) >> log2;
        int n = 0;
        for (int at = 0; at < blocks; at += each, ++n) {
            starts[n] = uint16_t(at << shift);
            lessOne[n] = uint16_t(std::min(each, blocks - at) - 1);
        }
        starts[n] = uint16_t(units);
        return n;
    }
    // -1: too many.
    int listed(int blocks, int atMost, int most, int shift, int units, uint16_t* starts, uint16_t* lessOne, int& widest) {
        int n = 0;
        for (int at = 0; at < blocks; ++n) {
            if (n == most || !r.ok()) return -1;
            starts[n] = uint16_t(at << shift);
            lessOne[n] = uint16_t(below(std::min(blocks - at, atMost)));
            widest = std::max(widest, lessOne[n] + 1);
            at += lessOne[n] + 1;
        }
        starts[n] = uint16_t(units);
        return n;
    }
    int grown(int from, int to) {
        while (from < to && r.flag()) ++from;
        return from;
    }

    bool tileInfo() {
        StdVideoAV1TileInfo& t = f.tiles;
        const int columns4 = 2 * ((f.frameWidth + 7) >> 3), rows4 = 2 * ((f.height + 7) >> 3);
        const int shift = h.flags.use_128x128_superblock ? 5 : 4;
        const int across = (columns4 + (1 << shift) - 1) >> shift, down = (rows4 + (1 << shift) - 1) >> shift;
        const int sizeLog2 = shift + 2, widest = 4096 >> sizeLog2, largest = (4096 * 2304) >> (2 * sizeLog2);
        const int leastColumns = log2Of(widest, across);
        const int least = std::max(leastColumns, log2Of(largest, across * down));
        constexpr int kMost = STD_VIDEO_AV1_MAX_TILE_COLS;
        int n = 0;
        t.flags.uniform_tile_spacing_flag = r.bit();
        if (t.flags.uniform_tile_spacing_flag) {
            f.columnsLog2 = grown(leastColumns, log2Of(1, std::min(across, kMost)));
            if (f.columnsLog2 > 6) return false;
            n = uniform(across, f.columnsLog2, shift, columns4, f.columnStarts, f.widthsMinus1);
            t.TileCols = uint8_t(n);
            f.rowsLog2 = grown(std::max(least - f.columnsLog2, 0), log2Of(1, std::min(down, kMost)));
            if (f.rowsLog2 > 6) return false;
            n = uniform(down, f.rowsLog2, shift, rows4, f.rowStarts, f.heightsMinus1);
            t.TileRows = uint8_t(n);
        } else {
            int wide = 1, high = 1;
            n = listed(across, widest, kMost, shift, columns4, f.columnStarts, f.widthsMinus1, wide);
            if (n <= 0) return false;
            t.TileCols = uint8_t(n);
            f.columnsLog2 = log2Of(1, n);
            const int area = least > 0 ? (across * down) >> (least + 1) : across * down;
            n = listed(down, std::max(area / wide, 1), kMost, shift, rows4, f.rowStarts, f.heightsMinus1, high);
            if (n <= 0) return false;
            t.TileRows = uint8_t(n);
            f.rowsLog2 = log2Of(1, n);
        }
        if (f.columnsLog2 + f.rowsLog2 > 0) {
            t.context_update_tile_id = uint16_t(r.u(f.columnsLog2 + f.rowsLog2));
            t.tile_size_bytes_minus_1 = uint8_t(r.u(2));
        }
        return t.context_update_tile_id < f.tileCount();
    }

    // --- Quantizers, segments and filters ---

    int8_t deltaQ() { return r.flag() ? int8_t(signedBits(7)) : int8_t(0); }

    void quantization() {
        StdVideoAV1Quantization& q = f.quantization;
        q.base_q_idx = uint8_t(r.u(8));
        q.DeltaQYDc = deltaQ();
        if (!seq.color.flags.mono_chrome) {
            if (seq.color.flags.separate_uv_delta_q) q.flags.diff_uv_delta = r.bit();
            q.DeltaQUDc = q.DeltaQVDc = deltaQ();
            q.DeltaQUAc = q.DeltaQVAc = deltaQ();
            if (q.flags.diff_uv_delta) {
                q.DeltaQVDc = deltaQ();
                q.DeltaQVAc = deltaQ();
            }
        }
        q.flags.using_qmatrix = r.bit();
        if (q.flags.using_qmatrix) {
            q.qm_y = uint8_t(r.u(4));
            q.qm_u = q.qm_v = uint8_t(r.u(4));
            if (seq.color.flags.separate_uv_delta_q) q.qm_v = uint8_t(r.u(4));
        }
    }

    void segmentation(bool after) {
        constexpr int kBits[8] = {8, 6, 6, 6, 6, 3, 0, 0}, kLimit[8] = {255, 63, 63, 63, 63, 7, 0, 0};
        StdVideoAV1Segmentation& s = f.segmentation;
        p.flags.segmentation_enabled = r.bit();
        if (!p.flags.segmentation_enabled) {
            s = {};
            return;
        }
        p.flags.segmentation_update_map = 1;
        p.flags.segmentation_update_data = 1;
        if (after) {
            p.flags.segmentation_update_map = r.bit();
            if (p.flags.segmentation_update_map) p.flags.segmentation_temporal_update = r.bit();
            p.flags.segmentation_update_data = r.bit();
        }
        if (!p.flags.segmentation_update_data) return;
        s = {};
        for (int i = 0; i < 8; ++i) {
            for (int j = 0; j < 8; ++j) {
                if (!r.flag()) continue;
                const int v = j < 5 ? signedBits(kBits[j] + 1) : int(r.u(kBits[j]));
                s.FeatureEnabled[i] |= uint8_t(1 << j);
                s.FeatureData[i][j] = int16_t(std::clamp(v, j < 5 ? -kLimit[j] : 0, kLimit[j]));
            }
        }
    }

    bool codedLossless() const {
        const StdVideoAV1Quantization& q = f.quantization;
        if (q.DeltaQYDc || q.DeltaQUDc || q.DeltaQUAc || q.DeltaQVDc || q.DeltaQVAc) return false;
        for (int i = 0; i < 8; ++i) {
            int index = q.base_q_idx;
            if (p.flags.segmentation_enabled && (f.segmentation.FeatureEnabled[i] & 1)) index = std::clamp(index + f.segmentation.FeatureData[i][0], 0, 255);
            if (index) return false;
        }
        return true;
    }

    void loopFilter(bool lossless) {
        StdVideoAV1LoopFilter& l = f.loopFilter;
        if (lossless || p.flags.allow_intrabc) {
            std::copy_n(kRefDeltas, 8, l.loop_filter_ref_deltas);
            l.loop_filter_mode_deltas[0] = l.loop_filter_mode_deltas[1] = 0;
            l.flags.loop_filter_delta_enabled = 1;
            return;
        }
        l.loop_filter_level[0] = uint8_t(r.u(6));
        l.loop_filter_level[1] = uint8_t(r.u(6));
        if (!seq.color.flags.mono_chrome && (l.loop_filter_level[0] || l.loop_filter_level[1])) {
            l.loop_filter_level[2] = uint8_t(r.u(6));
            l.loop_filter_level[3] = uint8_t(r.u(6));
        }
        l.loop_filter_sharpness = uint8_t(r.u(3));
        l.flags.loop_filter_delta_enabled = r.bit();
        if (!l.flags.loop_filter_delta_enabled) return;
        l.flags.loop_filter_delta_update = r.bit();
        if (!l.flags.loop_filter_delta_update) return;
        for (int i = 0; i < 8; ++i) {
            if (!r.flag()) continue;
            l.update_ref_delta |= uint8_t(1 << i);
            l.loop_filter_ref_deltas[i] = int8_t(signedBits(7));
        }
        for (int i = 0; i < 2; ++i) {
            if (!r.flag()) continue;
            l.update_mode_delta |= uint8_t(1 << i);
            l.loop_filter_mode_deltas[i] = int8_t(signedBits(7));
        }
    }

    void cdef(bool lossless) {
        if (lossless || p.flags.allow_intrabc || !h.flags.enable_cdef) return;
        StdVideoAV1CDEF& c = f.cdef;
        c.cdef_damping_minus_3 = uint8_t(r.u(2));
        c.cdef_bits = uint8_t(r.u(2));
        for (int i = 0; i < 1 << c.cdef_bits; ++i) {
            c.cdef_y_pri_strength[i] = uint8_t(r.u(4));
            c.cdef_y_sec_strength[i] = uint8_t(r.u(2));
            if (seq.color.flags.mono_chrome) continue;
            c.cdef_uv_pri_strength[i] = uint8_t(r.u(4));
            c.cdef_uv_sec_strength[i] = uint8_t(r.u(2));
        }
    }

    // Sizes are said as their log2 less 5.
    void restoration(bool allLossless) {
        StdVideoAV1LoopRestoration& l = f.restoration;
        for (uint16_t& s : l.LoopRestorationSize) s = 1;
        if (allLossless || p.flags.allow_intrabc || !h.flags.enable_restoration) return;
        constexpr StdVideoAV1FrameRestorationType kTypes[4] = {
            STD_VIDEO_AV1_FRAME_RESTORATION_TYPE_NONE, STD_VIDEO_AV1_FRAME_RESTORATION_TYPE_SWITCHABLE, STD_VIDEO_AV1_FRAME_RESTORATION_TYPE_WIENER,
            STD_VIDEO_AV1_FRAME_RESTORATION_TYPE_SGRPROJ};
        for (int i = 0; i < (seq.color.flags.mono_chrome ? 1 : 3); ++i) {
            l.FrameRestorationType[i] = kTypes[r.u(2)];
            if (l.FrameRestorationType[i] == STD_VIDEO_AV1_FRAME_RESTORATION_TYPE_NONE) continue;
            p.flags.UsesLr = 1;
            if (i > 0) p.flags.usesChromaLr = 1;
        }
        if (!p.flags.UsesLr) return;
        int shift = int(r.bit()), chroma = 0;
        if (h.flags.use_128x128_superblock) ++shift;
        else if (shift) shift += int(r.bit());
        if (seq.color.subsampling_x && seq.color.subsampling_y && p.flags.usesChromaLr) chroma = int(r.bit());
        l.LoopRestorationSize[0] = uint16_t(1 + shift);
        l.LoopRestorationSize[1] = l.LoopRestorationSize[2] = uint16_t(1 + shift - chroma);
    }

    // --- Prediction ---

    void skipMode(bool intra) {
        if (intra || !p.flags.reference_select || !h.flags.enable_order_hint) return;
        int forward = -1, backward = -1, forwardHint = 0, backwardHint = 0;
        for (int i = 0; i < kNames; ++i) {
            const int hint = p.OrderHints[i + 1], d = distance(hint, p.OrderHint);
            if (d < 0 && (forward < 0 || distance(hint, forwardHint) > 0)) {
                forward = i;
                forwardHint = hint;
            } else if (d > 0 && (backward < 0 || distance(hint, backwardHint) < 0)) {
                backward = i;
                backwardHint = hint;
            }
        }
        if (forward < 0) return;
        int other = backward;
        if (other < 0) {
            int hintThen = 0;
            for (int i = 0; i < kNames; ++i) {
                const int hint = p.OrderHints[i + 1];
                if (distance(hint, forwardHint) < 0 && (other < 0 || distance(hint, hintThen) > 0)) {
                    other = i;
                    hintThen = hint;
                }
            }
            if (other < 0) return;
        }
        p.SkipModeFrame[0] = uint8_t(1 + std::min(forward, other));
        p.SkipModeFrame[1] = uint8_t(1 + std::max(forward, other));
        p.flags.skip_mode_present = r.bit();
    }

    int subexp(int symbols) {   // decode_subexp
        int i = 0, mk = 0;
        constexpr int k = 3;
        for (;;) {
            const int b = i ? k + i - 1 : k, a = 1 << b;
            if (symbols <= mk + 3 * a) return below(symbols - mk) + mk;
            if (!r.flag()) return int(r.u(b)) + mk;
            ++i;
            mk += a;
        }
    }
    static int recentered(int about, int v) {   // inverse_recenter
        if (v > 2 * about) return v;
        return v & 1 ? about - ((v + 1) >> 1) : about + (v >> 1);
    }
    int32_t motionParameter(int type, int index, int32_t before) {   // read_global_param
        int bits = 12, precision = 15;
        if (index < 2) {
            const int coarse = p.flags.allow_high_precision_mv ? 0 : 1;
            bits = type == Translation ? 9 - coarse : 12;
            precision = type == Translation ? 3 - coarse : 6;
        }
        const int down = 16 - precision;
        const bool one = index % 3 == 2;   // about 1, not 0
        const int most = 1 << bits, about = (before >> down) - (one ? 1 << precision : 0);
        // decode_signed_subexp_with_ref(-most, most + 1, about)
        const int span = 2 * most + 1, from = about + most, v = subexp(span);
        const int at = (from << 1) <= span ? recentered(from, v) : span - 1 - recentered(span - 1 - from, v);
        return int32_t(at - most) * (1 << down) + (one ? 1 << 16 : 0);
    }

    void globalMotion(bool intra, const Av1Reference* before) {
        identity(f.motion);
        if (intra) return;
        StdVideoAV1GlobalMotion unmoved;
        identity(unmoved);
        const StdVideoAV1GlobalMotion& was = before ? before->motion : unmoved;
        for (int name = 1; name <= kNames; ++name) {
            int type = Identity;
            if (r.flag()) type = r.flag() ? RotZoom : r.flag() ? Translation : Affine;
            f.motion.GmType[name] = uint8_t(type);
            int32_t* const to = f.motion.gm_params[name];
            const auto one = [&](int i) { to[i] = motionParameter(type, i, was.gm_params[name][i]); };
            if (type >= RotZoom) {
                one(2);
                one(3);
                if (type == Affine) {
                    one(4);
                    one(5);
                } else {
                    to[4] = -to[3];
                    to[5] = to[2];
                }
            }
            if (type >= Translation) {
                one(0);
                one(1);
            }
        }
    }

    bool filmGrain() {
        StdVideoAV1FilmGrain& g = f.grain;
        if (!h.flags.film_grain_params_present || (!f.show && !f.showable)) return true;
        p.flags.apply_grain = r.bit();
        if (!p.flags.apply_grain) return true;
        const uint16_t seed = uint16_t(r.u(16));
        if (p.frame_type == STD_VIDEO_AV1_FRAME_TYPE_INTER && !r.flag()) {
            const uint8_t from = uint8_t(r.u(3));
            if (std::find(std::begin(f.references), std::end(f.references), int(from)) == std::end(f.references)) return false;
            g = refs[from].grain;
            g.flags.update_grain = 0;
            g.film_grain_params_ref_idx = from;
            g.grain_seed = seed;
            return true;
        }
        g.flags.update_grain = 1;
        g.grain_seed = seed;
        const auto points = [&](uint8_t& count, uint8_t* values, uint8_t* scalings, int most) {
            count = uint8_t(r.u(4));
            if (count > most) return false;
            for (int i = 0; i < count; ++i) {
                values[i] = uint8_t(r.u(8));
                scalings[i] = uint8_t(r.u(8));
            }
            return true;
        };
        const bool mono = seq.color.flags.mono_chrome;
        if (!points(g.num_y_points, g.point_y_value, g.point_y_scaling, STD_VIDEO_AV1_MAX_NUM_Y_POINTS)) return false;
        if (!mono) g.flags.chroma_scaling_from_luma = r.bit();
        const bool fromLuma = g.flags.chroma_scaling_from_luma;
        if (!mono && !fromLuma && !(seq.color.subsampling_x && seq.color.subsampling_y && g.num_y_points == 0)) {
            if (!points(g.num_cb_points, g.point_cb_value, g.point_cb_scaling, STD_VIDEO_AV1_MAX_NUM_CB_POINTS) ||
                !points(g.num_cr_points, g.point_cr_value, g.point_cr_scaling, STD_VIDEO_AV1_MAX_NUM_CR_POINTS))
                return false;
        }
        g.grain_scaling_minus_8 = uint8_t(r.u(2));
        g.ar_coeff_lag = uint8_t(r.u(2));
        const int luma = 2 * g.ar_coeff_lag * (g.ar_coeff_lag + 1), chroma = g.num_y_points ? luma + 1 : luma;
        if (g.num_y_points)
            for (int i = 0; i < luma; ++i) g.ar_coeffs_y_plus_128[i] = int8_t(uint8_t(r.u(8)));
        if (fromLuma || g.num_cb_points)
            for (int i = 0; i < chroma; ++i) g.ar_coeffs_cb_plus_128[i] = int8_t(uint8_t(r.u(8)));
        if (fromLuma || g.num_cr_points)
            for (int i = 0; i < chroma; ++i) g.ar_coeffs_cr_plus_128[i] = int8_t(uint8_t(r.u(8)));
        g.ar_coeff_shift_minus_6 = uint8_t(r.u(2));
        g.grain_scale_shift = uint8_t(r.u(2));
        if (g.num_cb_points) {
            g.cb_mult = uint8_t(r.u(8));
            g.cb_luma_mult = uint8_t(r.u(8));
            g.cb_offset = uint16_t(r.u(9));
        }
        if (g.num_cr_points) {
            g.cr_mult = uint8_t(r.u(8));
            g.cr_luma_mult = uint8_t(r.u(8));
            g.cr_offset = uint16_t(r.u(9));
        }
        g.flags.overlap_flag = r.bit();
        g.flags.clip_to_restricted_range = r.bit();
        return true;
    }

    BitReader r;
    const Obu& obu_;
    const Av1Sequence& seq;
    const StdVideoAV1SequenceHeader& h;
    const Av1Reference (&refs)[kPlaces];
    Av1Frame& f;
    StdVideoDecodeAV1PictureInfo& p;
};

} // namespace

void Av1Frame::link() {
    tiles.pMiColStarts = columnStarts;
    tiles.pMiRowStarts = rowStarts;
    tiles.pWidthInSbsMinus1 = widthsMinus1;
    tiles.pHeightInSbsMinus1 = heightsMinus1;
    picture.pTileInfo = &tiles;
    picture.pQuantization = &quantization;
    picture.pSegmentation = &segmentation;
    picture.pLoopFilter = &loopFilter;
    picture.pCDEF = &cdef;
    picture.pLoopRestoration = &restoration;
    picture.pGlobalMotion = &motion;
    picture.pFilmGrain = picture.flags.apply_grain ? &grain : nullptr;
}

Av1Reference Av1Frame::reference() const {
    Av1Reference k;
    k.valid = true;
    k.showable = showable;
    k.frameType = uint8_t(picture.frame_type);
    k.frameId = picture.current_frame_id;
    k.upscaledWidth = upscaledWidth;
    k.height = height;
    k.renderWidth = renderWidth;
    k.renderHeight = renderHeight;
    k.orderHint = picture.OrderHint;
    std::copy_n(picture.OrderHints, 8, k.orderHints);
    k.signBias = signBias;
    k.keepsCdfs = picture.flags.disable_frame_end_update_cdf;
    k.segmented = picture.flags.segmentation_enabled;
    std::copy_n(loopFilter.loop_filter_ref_deltas, 8, k.refDeltas);
    std::copy_n(loopFilter.loop_filter_mode_deltas, 2, k.modeDeltas);
    k.segmentation = segmentation;
    k.motion = motion;
    k.grain = grain;
    return k;
}

HeaderResult readFrameHeader(std::span<const uint8_t> payload, const Obu& obu, const Av1Sequence& sequence,
                             const Av1Reference (&references)[STD_VIDEO_AV1_NUM_REF_FRAMES], Av1Frame& out) {
    out = {};
    return Reader(payload, obu, sequence, references, out).read();
}

} // namespace bro::video::hw

#endif
