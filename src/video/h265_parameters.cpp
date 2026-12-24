#include "video/h265_parameters.h"

#include <algorithm>
#include <cstring>

namespace bro::video::h265 {
namespace {

StdVideoH265LevelIdc levelOf(uint32_t idc) {
    constexpr uint32_t kLevels[] = {30, 60, 63, 90, 93, 120, 123, 150, 153, 156, 180, 183, 186};
    for (size_t i = 0; i < std::size(kLevels); ++i)
        if (idc <= kLevels[i]) return StdVideoH265LevelIdc(i);
    return STD_VIDEO_H265_LEVEL_IDC_6_2;
}

void readProfileTierLevel(BitReader& r, int subLayersMinus1, StdVideoH265ProfileTierLevel& out) {
    r.u(2);
    out.flags.general_tier_flag = r.bit();
    uint32_t profile = r.u(5);
    const uint32_t alsoOf = r.u(32);
    if (profile == 0 || profile == 3) profile = alsoOf >> 30 & 1 ? 1 : alsoOf >> 29 & 1 ? 2 : 1;
    out.general_profile_idc = StdVideoH265ProfileIdc(profile);
    out.flags.general_progressive_source_flag = r.bit();
    out.flags.general_interlaced_source_flag = r.bit();
    out.flags.general_non_packed_constraint_flag = r.bit();
    out.flags.general_frame_only_constraint_flag = r.bit();
    r.skip(44);
    out.general_level_idc = levelOf(r.u(8));
    bool profiles[8]{}, levels[8]{};
    for (int i = 0; i < subLayersMinus1; ++i) {
        profiles[i] = r.flag();
        levels[i] = r.flag();
    }
    if (subLayersMinus1 > 0) r.skip(size_t(8 - subLayersMinus1) * 2);
    for (int i = 0; i < subLayersMinus1; ++i) r.skip((profiles[i] ? 88u : 0u) + (levels[i] ? 8u : 0u));
}

void readBuffering(BitReader& r, int top, bool each, StdVideoH265DecPicBufMgr& out) {
    for (int i = each ? 0 : top; i <= top; ++i) {
        out.max_dec_pic_buffering_minus1[i] = uint8_t(std::min<uint32_t>(r.ue(), 15));
        out.max_num_reorder_pics[i] = uint8_t(std::min<uint32_t>(r.ue(), 15));
        out.max_latency_increase_plus1[i] = r.ue();
    }
    for (int i = 0; !each && i < top; ++i) {
        out.max_dec_pic_buffering_minus1[i] = out.max_dec_pic_buffering_minus1[top];
        out.max_num_reorder_pics[i] = out.max_num_reorder_pics[top];
        out.max_latency_increase_plus1[i] = out.max_latency_increase_plus1[top];
    }
}

// Table 7-6.
constexpr uint8_t kIntra[64] = {16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 17, 16, 17, 16, 17, 18, 17, 18, 18, 17, 18, 21,
                                19, 20, 21, 20, 19, 21, 24, 22, 22, 24, 24, 22, 22, 24, 25, 25, 27, 30, 27, 25, 25, 29,
                                31, 35, 35, 31, 29, 36, 41, 44, 41, 36, 47, 54, 54, 47, 65, 70, 65, 88, 88, 115};
constexpr uint8_t kInter[64] = {16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 17, 17, 17, 17, 17, 18, 18, 18, 18, 18, 18, 20,
                                20, 20, 20, 20, 20, 20, 24, 24, 24, 24, 24, 24, 24, 24, 25, 25, 25, 25, 25, 25, 25, 28,
                                28, 28, 28, 28, 28, 33, 33, 33, 33, 33, 41, 41, 41, 41, 54, 54, 54, 71, 71, 91};

struct List {
    uint8_t* values;
    uint8_t* first;   // the coefficient at the corner, told apart from 16x16 up
    int count;
};
// Matrices are numbered 0 to 5 at every size; at 32x32 only 0 and 3 are there.
List listOf(StdVideoH265ScalingLists& l, int size, int matrix) {
    switch (size) {
        case 0: return {l.ScalingList4x4[matrix], nullptr, 16};
        case 1: return {l.ScalingList8x8[matrix], nullptr, 64};
        case 2: return {l.ScalingList16x16[matrix], &l.ScalingListDCCoef16x16[matrix], 64};
        default: return {l.ScalingList32x32[matrix / 3], &l.ScalingListDCCoef32x32[matrix / 3], 64};
    }
}
void setDefault(StdVideoH265ScalingLists& l, int size, int matrix) {
    const List to = listOf(l, size, matrix);
    if (size == 0) std::memset(to.values, 16, 16);
    else std::memcpy(to.values, matrix < 3 ? kIntra : kInter, 64);
    if (to.first) *to.first = 16;
}
void setDefaults(StdVideoH265ScalingLists& l) {
    for (int size = 0; size < 4; ++size)
        for (int m = 0; m < 6; m += size == 3 ? 3 : 1) setDefault(l, size, m);
}

void readScalingLists(BitReader& r, StdVideoH265ScalingLists& l) {
    for (int size = 0; size < 4; ++size) {
        const int step = size == 3 ? 3 : 1;
        for (int m = 0; m < 6; m += step) {
            const List to = listOf(l, size, m);
            if (!r.flag()) {
                const int back = int(std::min<uint32_t>(r.ue(), 6)) * step;
                if (back == 0 || back > m) {
                    setDefault(l, size, m);
                } else {
                    const List from = listOf(l, size, m - back);
                    std::memcpy(to.values, from.values, size_t(to.count));
                    if (to.first) *to.first = *from.first;
                }
                continue;
            }
            int next = 8;
            if (to.first) {
                next = (r.se() + 8) & 255;
                *to.first = uint8_t(next);
            }
            for (int i = 0; i < to.count; ++i) {
                next = (next + r.se() + 256) & 255;
                to.values[i] = uint8_t(next);
            }
        }
    }
}

void skipHrd(BitReader& r, int top) {
    const bool nal = r.flag(), vcl = r.flag();
    bool parts = false;
    if (nal || vcl) {
        parts = r.flag();
        if (parts) r.u(19);
        r.u(8);
        if (parts) r.u(4);
        r.u(15);
    }
    for (int i = 0; i <= top; ++i) {
        const bool fixedAtAll = r.flag(), fixed = fixedAtAll || r.flag();
        bool lowDelay = false;
        uint32_t count = 1;
        if (fixed) r.ue();
        else lowDelay = r.flag();
        if (!lowDelay) count = r.ue() + 1;
        for (int k = 0; k < int(nal) + int(vcl); ++k) {
            for (uint32_t j = 0; j < count && r.ok(); ++j) {
                r.ue();
                r.ue();
                if (parts) {
                    r.ue();
                    r.ue();
                }
                r.bit();
            }
        }
    }
}

} // namespace

bool ShortTermSet::read(BitReader& r, int index, const std::vector<ShortTermSet>& sets, bool own, ShortTermSet& out) {
    out = {};
    StdVideoH265ShortTermRefPicSet& s = out.std;
    if (index > 0 && r.flag()) {
        s.flags.inter_ref_pic_set_prediction_flag = 1;
        if (own) s.delta_idx_minus1 = r.ue();
        s.flags.delta_rps_sign = r.bit();
        s.abs_delta_rps_minus1 = uint16_t(r.ue());
        const int64_t from = int64_t(index) - 1 - int64_t(s.delta_idx_minus1);
        if (from < 0) return false;
        const ShortTermSet& ref = sets[size_t(from)];
        const int32_t shift = (s.flags.delta_rps_sign ? -1 : 1) * (int32_t(s.abs_delta_rps_minus1) + 1);
        const int n = ref.entries(), negative = int(ref.before.size());
        out.referenceEntries = n;
        for (int j = 0; j <= n; ++j) {
            const bool used = r.flag(), taken = used || r.flag();
            s.used_by_curr_pic_flag |= uint16_t(used << j);
            s.use_delta_flag |= uint16_t(taken << j);
        }
        auto take = [&](int j, int32_t delta, bool wantAfter) {
            const int32_t d = delta + shift;
            if ((wantAfter ? d > 0 : d < 0) && s.use_delta_flag >> j & 1)
                (wantAfter ? out.after : out.before).push_back({d, (s.used_by_curr_pic_flag >> j & 1) != 0});
        };
        for (int j = int(ref.after.size()) - 1; j >= 0; --j) take(negative + j, ref.after[size_t(j)].delta, false);
        take(n, 0, false);
        for (int j = 0; j < negative; ++j) take(j, ref.before[size_t(j)].delta, false);
        for (int j = negative - 1; j >= 0; --j) take(j, ref.before[size_t(j)].delta, true);
        take(n, 0, true);
        for (int j = 0; j < int(ref.after.size()); ++j) take(negative + j, ref.after[size_t(j)].delta, true);
    } else {
        const uint32_t negative = r.ue(), positive = r.ue();
        if (negative > 16 || positive > 16 || negative + positive > 16) return false;
        int32_t d = 0;
        for (uint32_t i = 0; i < negative; ++i) {
            d -= int32_t(r.ue()) + 1;
            out.before.push_back({d, r.flag()});
        }
        d = 0;
        for (uint32_t i = 0; i < positive; ++i) {
            d += int32_t(r.ue()) + 1;
            out.after.push_back({d, r.flag()});
        }
    }
    if (!r.ok() || out.entries() > 16) return false;
    s.num_negative_pics = uint8_t(out.before.size());
    s.num_positive_pics = uint8_t(out.after.size());
    int32_t was = 0;
    for (size_t i = 0; i < out.before.size(); ++i) {
        s.delta_poc_s0_minus1[i] = uint16_t(was - out.before[i].delta - 1);
        s.used_by_curr_pic_s0_flag |= uint16_t(out.before[i].used << i);
        was = out.before[i].delta;
    }
    was = 0;
    for (size_t i = 0; i < out.after.size(); ++i) {
        s.delta_poc_s1_minus1[i] = uint16_t(out.after[i].delta - was - 1);
        s.used_by_curr_pic_s1_flag |= uint16_t(out.after[i].used << i);
        was = out.after[i].delta;
    }
    return true;
}

std::unique_ptr<Vps> Vps::read(std::span<const uint8_t> unit) {
    auto s = std::make_unique<Vps>();
    s->raw.assign(unit.begin(), unit.end());
    const std::vector<uint8_t> bytes = unescapeNal(unit.subspan(2));
    BitReader r(bytes);
    s->std.vps_video_parameter_set_id = uint8_t(r.u(4));
    r.u(8);
    const int top = int(r.u(3));
    if (top > 6) return nullptr;
    s->std.vps_max_sub_layers_minus1 = uint8_t(top);
    s->std.flags.vps_temporal_id_nesting_flag = r.bit();
    r.u(16);
    readProfileTierLevel(r, top, s->level);
    s->std.flags.vps_sub_layer_ordering_info_present_flag = r.bit();
    readBuffering(r, top, s->std.flags.vps_sub_layer_ordering_info_present_flag, s->buffering);
    if (!r.ok()) return nullptr;
    s->std.pProfileTierLevel = &s->level;
    s->std.pDecPicBufMgr = &s->buffering;
    return s;
}

std::unique_ptr<Sps> Sps::read(std::span<const uint8_t> unit) {
    auto s = std::make_unique<Sps>();
    s->raw.assign(unit.begin(), unit.end());
    const std::vector<uint8_t> bytes = unescapeNal(unit.subspan(2));
    BitReader r(bytes);
    StdVideoH265SequenceParameterSet& p = s->std;
    p.sps_video_parameter_set_id = uint8_t(r.u(4));
    const int top = int(r.u(3));
    if (top > 6) return nullptr;
    p.sps_max_sub_layers_minus1 = uint8_t(top);
    p.flags.sps_temporal_id_nesting_flag = r.bit();
    readProfileTierLevel(r, top, s->level);
    const uint32_t id = r.ue();
    if (id > 15) return nullptr;
    p.sps_seq_parameter_set_id = uint8_t(id);
    p.chroma_format_idc = StdVideoH265ChromaFormatIdc(r.ue());
    if (p.chroma_format_idc > STD_VIDEO_H265_CHROMA_FORMAT_IDC_444) return nullptr;
    if (p.chroma_format_idc == STD_VIDEO_H265_CHROMA_FORMAT_IDC_444) p.flags.separate_colour_plane_flag = r.bit();
    p.pic_width_in_luma_samples = r.ue();
    p.pic_height_in_luma_samples = r.ue();
    p.flags.conformance_window_flag = r.bit();
    if (p.flags.conformance_window_flag) {
        p.conf_win_left_offset = r.ue();
        p.conf_win_right_offset = r.ue();
        p.conf_win_top_offset = r.ue();
        p.conf_win_bottom_offset = r.ue();
    }
    p.bit_depth_luma_minus8 = uint8_t(r.ue());
    p.bit_depth_chroma_minus8 = uint8_t(r.ue());
    p.log2_max_pic_order_cnt_lsb_minus4 = uint8_t(r.ue());
    p.flags.sps_sub_layer_ordering_info_present_flag = r.bit();
    readBuffering(r, top, p.flags.sps_sub_layer_ordering_info_present_flag, s->buffering);
    p.log2_min_luma_coding_block_size_minus3 = uint8_t(r.ue());
    p.log2_diff_max_min_luma_coding_block_size = uint8_t(r.ue());
    p.log2_min_luma_transform_block_size_minus2 = uint8_t(r.ue());
    p.log2_diff_max_min_luma_transform_block_size = uint8_t(r.ue());
    p.max_transform_hierarchy_depth_inter = uint8_t(r.ue());
    p.max_transform_hierarchy_depth_intra = uint8_t(r.ue());
    if (!r.ok() || p.pic_width_in_luma_samples == 0 || p.pic_width_in_luma_samples > 16384 || p.pic_height_in_luma_samples == 0 ||
        p.pic_height_in_luma_samples > 16384 || p.log2_max_pic_order_cnt_lsb_minus4 > 12 || p.log2_min_luma_coding_block_size_minus3 > 3 ||
        p.log2_diff_max_min_luma_coding_block_size > 3)
        return nullptr;
    p.flags.scaling_list_enabled_flag = r.bit();
    if (p.flags.scaling_list_enabled_flag) {
        setDefaults(s->lists);
        p.flags.sps_scaling_list_data_present_flag = r.bit();
        if (p.flags.sps_scaling_list_data_present_flag) readScalingLists(r, s->lists);
        p.pScalingLists = &s->lists;
    }
    p.flags.amp_enabled_flag = r.bit();
    p.flags.sample_adaptive_offset_enabled_flag = r.bit();
    p.flags.pcm_enabled_flag = r.bit();
    if (p.flags.pcm_enabled_flag) {
        p.pcm_sample_bit_depth_luma_minus1 = uint8_t(r.u(4));
        p.pcm_sample_bit_depth_chroma_minus1 = uint8_t(r.u(4));
        p.log2_min_pcm_luma_coding_block_size_minus3 = uint8_t(r.ue());
        p.log2_diff_max_min_pcm_luma_coding_block_size = uint8_t(r.ue());
        p.flags.pcm_loop_filter_disabled_flag = r.bit();
    }
    const uint32_t sets = r.ue();
    if (sets > 64) return nullptr;
    p.num_short_term_ref_pic_sets = uint8_t(sets);
    for (uint32_t i = 0; i < sets; ++i) {
        ShortTermSet set;
        if (!ShortTermSet::read(r, int(i), s->shortTerm, false, set)) return nullptr;
        s->stdShortTerm.push_back(set.std);
        s->shortTerm.push_back(std::move(set));
    }
    p.flags.long_term_ref_pics_present_flag = r.bit();
    if (p.flags.long_term_ref_pics_present_flag) {
        const uint32_t n = r.ue();
        if (n > 32) return nullptr;
        p.num_long_term_ref_pics_sps = uint8_t(n);
        for (uint32_t i = 0; i < n; ++i) {
            s->longTerm.lt_ref_pic_poc_lsb_sps[i] = r.u(p.log2_max_pic_order_cnt_lsb_minus4 + 4);
            s->longTerm.used_by_curr_pic_lt_sps_flag |= r.bit() << i;
        }
        p.pLongTermRefPicsSps = &s->longTerm;
    }
    p.flags.sps_temporal_mvp_enabled_flag = r.bit();
    p.flags.strong_intra_smoothing_enabled_flag = r.bit();
    // Read past, for what comes after it; decoding needs none of it.
    if (r.flag()) s->readVui(r);
    p.flags.sps_extension_present_flag = r.bit();
    if (p.flags.sps_extension_present_flag) {
        p.flags.sps_range_extension_flag = r.bit();
        r.u(7);
        if (p.flags.sps_range_extension_flag) {
            p.flags.transform_skip_rotation_enabled_flag = r.bit();
            p.flags.transform_skip_context_enabled_flag = r.bit();
            p.flags.implicit_rdpcm_enabled_flag = r.bit();
            p.flags.explicit_rdpcm_enabled_flag = r.bit();
            p.flags.extended_precision_processing_flag = r.bit();
            p.flags.intra_smoothing_disabled_flag = r.bit();
            p.flags.high_precision_offsets_enabled_flag = r.bit();
            p.flags.persistent_rice_adaptation_enabled_flag = r.bit();
            p.flags.cabac_bypass_alignment_enabled_flag = r.bit();
        }
    }
    if (!r.ok()) return nullptr;
    p.pProfileTierLevel = &s->level;
    p.pDecPicBufMgr = &s->buffering;
    p.pShortTermRefPicSet = s->stdShortTerm.data();
    return s;
}

void Sps::readVui(BitReader& r) {
    if (r.flag() && r.u(8) == 255) r.u(32);
    if (r.flag()) r.bit();
    if (r.flag()) {
        r.u(3);
        colour.fullRange = r.flag();
        if (r.flag()) {
            colour.primaries = uint8_t(r.u(8));
            colour.transfer = uint8_t(r.u(8));
            colour.matrix = uint8_t(r.u(8));
        }
    }
    if (r.flag()) {
        r.ue();
        r.ue();
    }
    r.u(3);
    if (r.flag())
        for (int i = 0; i < 4; ++i) r.ue();
    if (r.flag()) {
        r.u(32);
        r.u(32);
        if (r.flag()) r.ue();
        if (r.flag()) skipHrd(r, top());
    }
    if (r.flag()) {
        r.u(3);
        for (int i = 0; i < 5; ++i) r.ue();
    }
}

std::unique_ptr<Pps> Pps::read(std::span<const uint8_t> unit) {
    auto s = std::make_unique<Pps>();
    s->raw.assign(unit.begin(), unit.end());
    const std::vector<uint8_t> bytes = unescapeNal(unit.subspan(2));
    BitReader r(bytes);
    StdVideoH265PictureParameterSet& p = s->std;
    const uint32_t id = r.ue(), spsId = r.ue();
    if (id > 63 || spsId > 15) return nullptr;
    p.pps_pic_parameter_set_id = uint8_t(id);
    p.pps_seq_parameter_set_id = uint8_t(spsId);
    p.flags.dependent_slice_segments_enabled_flag = r.bit();
    p.flags.output_flag_present_flag = r.bit();
    p.num_extra_slice_header_bits = uint8_t(r.u(3));
    p.flags.sign_data_hiding_enabled_flag = r.bit();
    p.flags.cabac_init_present_flag = r.bit();
    p.num_ref_idx_l0_default_active_minus1 = uint8_t(r.ue());
    p.num_ref_idx_l1_default_active_minus1 = uint8_t(r.ue());
    p.init_qp_minus26 = int8_t(r.se());
    p.flags.constrained_intra_pred_flag = r.bit();
    p.flags.transform_skip_enabled_flag = r.bit();
    p.flags.cu_qp_delta_enabled_flag = r.bit();
    if (p.flags.cu_qp_delta_enabled_flag) p.diff_cu_qp_delta_depth = uint8_t(r.ue());
    p.pps_cb_qp_offset = int8_t(r.se());
    p.pps_cr_qp_offset = int8_t(r.se());
    p.flags.pps_slice_chroma_qp_offsets_present_flag = r.bit();
    p.flags.weighted_pred_flag = r.bit();
    p.flags.weighted_bipred_flag = r.bit();
    p.flags.transquant_bypass_enabled_flag = r.bit();
    p.flags.tiles_enabled_flag = r.bit();
    p.flags.entropy_coding_sync_enabled_flag = r.bit();
    p.flags.uniform_spacing_flag = 1;
    p.flags.loop_filter_across_tiles_enabled_flag = 1;
    if (p.flags.tiles_enabled_flag) {
        const uint32_t columns = r.ue(), rows = r.ue();
        if (columns >= STD_VIDEO_H265_CHROMA_QP_OFFSET_TILE_COLS_LIST_SIZE + 1 || rows >= STD_VIDEO_H265_CHROMA_QP_OFFSET_TILE_ROWS_LIST_SIZE + 1)
            return nullptr;
        p.num_tile_columns_minus1 = uint8_t(columns);
        p.num_tile_rows_minus1 = uint8_t(rows);
        p.flags.uniform_spacing_flag = r.bit();
        if (!p.flags.uniform_spacing_flag) {
            for (uint32_t i = 0; i < columns; ++i) p.column_width_minus1[i] = uint16_t(r.ue());
            for (uint32_t i = 0; i < rows; ++i) p.row_height_minus1[i] = uint16_t(r.ue());
        }
        p.flags.loop_filter_across_tiles_enabled_flag = r.bit();
    }
    p.flags.pps_loop_filter_across_slices_enabled_flag = r.bit();
    p.flags.deblocking_filter_control_present_flag = r.bit();
    if (p.flags.deblocking_filter_control_present_flag) {
        p.flags.deblocking_filter_override_enabled_flag = r.bit();
        p.flags.pps_deblocking_filter_disabled_flag = r.bit();
        if (!p.flags.pps_deblocking_filter_disabled_flag) {
            p.pps_beta_offset_div2 = int8_t(r.se());
            p.pps_tc_offset_div2 = int8_t(r.se());
        }
    }
    p.flags.pps_scaling_list_data_present_flag = r.bit();
    if (p.flags.pps_scaling_list_data_present_flag) {
        setDefaults(s->lists);
        readScalingLists(r, s->lists);
        p.pScalingLists = &s->lists;
    }
    p.flags.lists_modification_present_flag = r.bit();
    p.log2_parallel_merge_level_minus2 = uint8_t(r.ue());
    p.flags.slice_segment_header_extension_present_flag = r.bit();
    p.flags.pps_extension_present_flag = r.bit();
    if (p.flags.pps_extension_present_flag) {
        p.flags.pps_range_extension_flag = r.bit();
        r.u(7);
        if (p.flags.pps_range_extension_flag) {
            if (p.flags.transform_skip_enabled_flag) p.log2_max_transform_skip_block_size_minus2 = uint8_t(r.ue());
            p.flags.cross_component_prediction_enabled_flag = r.bit();
            p.flags.chroma_qp_offset_list_enabled_flag = r.bit();
            if (p.flags.chroma_qp_offset_list_enabled_flag) {
                p.diff_cu_chroma_qp_offset_depth = uint8_t(r.ue());
                const uint32_t n = r.ue();
                if (n > 5) return nullptr;
                p.chroma_qp_offset_list_len_minus1 = uint8_t(n);
                for (uint32_t i = 0; i <= n; ++i) {
                    p.cb_qp_offset_list[i] = int8_t(r.se());
                    p.cr_qp_offset_list[i] = int8_t(r.se());
                }
            }
            p.log2_sao_offset_scale_luma = uint8_t(r.ue());
            p.log2_sao_offset_scale_chroma = uint8_t(r.ue());
        }
    }
    return r.ok() ? std::move(s) : nullptr;
}

void Pps::fit(const Sps& sps) {
    std.sps_video_parameter_set_id = sps.std.sps_video_parameter_set_id;
    if (!std.flags.tiles_enabled_flag || !std.flags.uniform_spacing_flag) return;
    auto share = [](int blocks, int n, uint16_t* out, int room) {
        for (int i = 0; i < n && i < room; ++i) out[i] = uint16_t(std::max((i + 1) * blocks / n - i * blocks / n - 1, 0));
    };
    share(sps.blocksWide(), std.num_tile_columns_minus1 + 1, std.column_width_minus1, STD_VIDEO_H265_CHROMA_QP_OFFSET_TILE_COLS_LIST_SIZE);
    share(sps.blocksHigh(), std.num_tile_rows_minus1 + 1, std.row_height_minus1, STD_VIDEO_H265_CHROMA_QP_OFFSET_TILE_ROWS_LIST_SIZE);
}

} // namespace bro::video::h265
