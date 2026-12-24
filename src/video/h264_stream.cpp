// H.264 (ITU-T H.264): parameter sets, slice headers, and which pictures are
// kept, made from which, and shown when. Frames and macroblock-adaptive ones;
// not streams whose pictures are single fields.

#include "video/bitstream.h"
#include "video/coded_picture.h"

#include "util/log.h"

#include <algorithm>
#include <array>
#include <climits>
#include <optional>

namespace bro::video {
namespace {

void readScalingLists(BitReader& r, int count, StdVideoH264ScalingLists& out) {
    for (int i = 0; i < count; ++i) {
        if (!r.flag()) continue;
        out.scaling_list_present_mask |= uint16_t(1u << i);
        uint8_t* const list = i < 6 ? out.ScalingList4x4[i] : out.ScalingList8x8[i - 6];
        int last = 8, next = 8;
        for (int j = 0; j < (i < 6 ? 16 : 64); ++j) {
            if (next != 0) {
                next = (last + r.se() + 256) % 256;
                if (j == 0 && next == 0) out.use_default_scaling_matrix_mask |= uint16_t(1u << i);
            }
            list[j] = uint8_t(next == 0 ? last : next);
            last = list[j];
        }
    }
}

StdVideoH264LevelIdc levelOf(int idc) {
    switch (idc) {
        case 9: case 10: return STD_VIDEO_H264_LEVEL_IDC_1_0;
        case 11: return STD_VIDEO_H264_LEVEL_IDC_1_1;
        case 12: return STD_VIDEO_H264_LEVEL_IDC_1_2;
        case 13: return STD_VIDEO_H264_LEVEL_IDC_1_3;
        case 20: return STD_VIDEO_H264_LEVEL_IDC_2_0;
        case 21: return STD_VIDEO_H264_LEVEL_IDC_2_1;
        case 22: return STD_VIDEO_H264_LEVEL_IDC_2_2;
        case 30: return STD_VIDEO_H264_LEVEL_IDC_3_0;
        case 31: return STD_VIDEO_H264_LEVEL_IDC_3_1;
        case 32: return STD_VIDEO_H264_LEVEL_IDC_3_2;
        case 40: return STD_VIDEO_H264_LEVEL_IDC_4_0;
        case 41: return STD_VIDEO_H264_LEVEL_IDC_4_1;
        case 42: return STD_VIDEO_H264_LEVEL_IDC_4_2;
        case 50: return STD_VIDEO_H264_LEVEL_IDC_5_0;
        case 51: return STD_VIDEO_H264_LEVEL_IDC_5_1;
        case 52: return STD_VIDEO_H264_LEVEL_IDC_5_2;
        case 60: return STD_VIDEO_H264_LEVEL_IDC_6_0;
        case 61: return STD_VIDEO_H264_LEVEL_IDC_6_1;
        default: return STD_VIDEO_H264_LEVEL_IDC_6_2;
    }
}

// Table A-1's MaxDpbMbs.
int maxDpbMacroblocks(int idc) {
    if (idc <= 10) return 396;
    if (idc == 11) return 900;
    if (idc <= 20) return 2376;
    if (idc == 21) return 4752;
    if (idc <= 30) return 8100;
    if (idc == 31) return 18000;
    if (idc == 32) return 20480;
    if (idc <= 41) return 32768;
    if (idc == 42) return 34816;
    if (idc == 50) return 110400;
    if (idc <= 52) return 184320;
    return 696320;
}

struct Sps {
    std::vector<uint8_t> raw;
    StdVideoH264SequenceParameterSet std{};
    StdVideoH264ScalingLists lists{};
    StdVideoH264SequenceParameterSetVui vui{};
    std::array<int32_t, 255> offsets{};
    int levelIdc = 0;
    PictureColour colour;
    int reorder = -1;   // -1: not said

    int widthMbs() const { return int(std.pic_width_in_mbs_minus1) + 1; }
    int heightMbs() const { return (int(std.pic_height_in_map_units_minus1) + 1) * (std.flags.frame_mbs_only_flag ? 1 : 2); }

    // How many pictures may be held back for their order.
    int held() const {
        if (reorder >= 0) return reorder;
        if (std.pic_order_cnt_type == STD_VIDEO_H264_POC_TYPE_2) return 0;
        const int idc = int(std.profile_idc);
        if (std.flags.constraint_set3_flag && (idc == 44 || idc == 86 || idc == 100 || idc == 110 || idc == 122 || idc == 244)) return 0;
        return std::clamp(maxDpbMacroblocks(levelIdc) / (widthMbs() * heightMbs()), 1, 16);
    }

    static std::unique_ptr<Sps> read(std::span<const uint8_t> unit) {
        auto s = std::make_unique<Sps>();
        s->raw.assign(unit.begin(), unit.end());
        const std::vector<uint8_t> bytes = unescapeNal(unit.subspan(1));
        BitReader r(bytes);
        StdVideoH264SequenceParameterSet& p = s->std;
        const int profile = int(r.u(8));
        p.profile_idc = StdVideoH264ProfileIdc(profile);
        p.flags.constraint_set0_flag = r.bit();
        p.flags.constraint_set1_flag = r.bit();
        p.flags.constraint_set2_flag = r.bit();
        p.flags.constraint_set3_flag = r.bit();
        p.flags.constraint_set4_flag = r.bit();
        p.flags.constraint_set5_flag = r.bit();
        r.u(2);
        s->levelIdc = int(r.u(8));
        p.level_idc = levelOf(s->levelIdc);
        const uint32_t id = r.ue();
        if (id > 31) return nullptr;
        p.seq_parameter_set_id = uint8_t(id);
        p.chroma_format_idc = STD_VIDEO_H264_CHROMA_FORMAT_IDC_420;
        for (const int high : {100, 110, 122, 244, 44, 83, 86, 118, 128, 138, 139, 134, 135}) {
            if (profile != high) continue;
            p.chroma_format_idc = StdVideoH264ChromaFormatIdc(r.ue());
            if (p.chroma_format_idc == STD_VIDEO_H264_CHROMA_FORMAT_IDC_444) p.flags.separate_colour_plane_flag = r.bit();
            p.bit_depth_luma_minus8 = uint8_t(r.ue());
            p.bit_depth_chroma_minus8 = uint8_t(r.ue());
            p.flags.qpprime_y_zero_transform_bypass_flag = r.bit();
            p.flags.seq_scaling_matrix_present_flag = r.bit();
            if (p.flags.seq_scaling_matrix_present_flag)
                readScalingLists(r, p.chroma_format_idc == STD_VIDEO_H264_CHROMA_FORMAT_IDC_444 ? 12 : 8, s->lists);
        }
        p.log2_max_frame_num_minus4 = uint8_t(r.ue());
        p.pic_order_cnt_type = StdVideoH264PocType(r.ue());
        if (p.pic_order_cnt_type == STD_VIDEO_H264_POC_TYPE_0) {
            p.log2_max_pic_order_cnt_lsb_minus4 = uint8_t(r.ue());
        } else if (p.pic_order_cnt_type == STD_VIDEO_H264_POC_TYPE_1) {
            p.flags.delta_pic_order_always_zero_flag = r.bit();
            p.offset_for_non_ref_pic = r.se();
            p.offset_for_top_to_bottom_field = r.se();
            const uint32_t n = r.ue();
            if (n > 255) return nullptr;
            p.num_ref_frames_in_pic_order_cnt_cycle = uint8_t(n);
            for (uint32_t i = 0; i < n; ++i) s->offsets[i] = r.se();
        }
        p.max_num_ref_frames = uint8_t(std::min<uint32_t>(r.ue(), 16));
        p.flags.gaps_in_frame_num_value_allowed_flag = r.bit();
        p.pic_width_in_mbs_minus1 = r.ue();
        p.pic_height_in_map_units_minus1 = r.ue();
        p.flags.frame_mbs_only_flag = r.bit();
        if (!p.flags.frame_mbs_only_flag) p.flags.mb_adaptive_frame_field_flag = r.bit();
        p.flags.direct_8x8_inference_flag = r.bit();
        p.flags.frame_cropping_flag = r.bit();
        if (p.flags.frame_cropping_flag) {
            p.frame_crop_left_offset = r.ue();
            p.frame_crop_right_offset = r.ue();
            p.frame_crop_top_offset = r.ue();
            p.frame_crop_bottom_offset = r.ue();
        }
        if (!r.ok() || p.pic_width_in_mbs_minus1 > 1023 || p.pic_height_in_map_units_minus1 > 1023 ||
            p.pic_order_cnt_type > STD_VIDEO_H264_POC_TYPE_2 || p.log2_max_frame_num_minus4 > 12 ||
            p.log2_max_pic_order_cnt_lsb_minus4 > 12)
            return nullptr;
        // What the usability information says is for whoever shows the pictures;
        // decoding needs none of it, so the device is not told of it.
        if (r.flag()) s->readVui(r);
        p.pOffsetForRefFrame = s->offsets.data();
        if (p.flags.seq_scaling_matrix_present_flag) p.pScalingLists = &s->lists;
        return s;
    }

    static void skipHrd(BitReader& r) {
        const uint32_t n = r.ue() + 1;
        r.u(8);
        for (uint32_t i = 0; i < n && r.ok(); ++i) {
            r.ue();
            r.ue();
            r.bit();
        }
        r.u(20);
    }

    void readVui(BitReader& r) {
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
        if (r.flag()) {
            r.u(32);
            r.u(32);
            r.bit();
        }
        const bool nal = r.flag();
        if (nal) skipHrd(r);
        const bool vcl = r.flag();
        if (vcl) skipHrd(r);
        if (nal || vcl) r.bit();
        r.bit();
        if (!r.flag()) return;
        r.bit();
        r.ue();
        r.ue();
        r.ue();
        r.ue();
        const uint32_t n = r.ue();
        r.ue();
        if (r.ok() && n <= 16) reorder = int(n);
    }
};

constexpr int kExtended = 88;   // the profile

struct Pps {
    std::vector<uint8_t> raw;
    StdVideoH264PictureParameterSet std{};
    StdVideoH264ScalingLists lists{};
    bool sliceGroups = false;   // not decoded, and not read past them

    template <class SpsOf>
    static std::unique_ptr<Pps> read(std::span<const uint8_t> unit, SpsOf&& spsOf) {
        auto s = std::make_unique<Pps>();
        s->raw.assign(unit.begin(), unit.end());
        const std::vector<uint8_t> bytes = unescapeNal(unit.subspan(1));
        BitReader r(bytes);
        StdVideoH264PictureParameterSet& p = s->std;
        const uint32_t id = r.ue(), spsId = r.ue();
        if (id > 255 || spsId > 31) return nullptr;
        p.pic_parameter_set_id = uint8_t(id);
        p.seq_parameter_set_id = uint8_t(spsId);
        p.flags.entropy_coding_mode_flag = r.bit();
        p.flags.bottom_field_pic_order_in_frame_present_flag = r.bit();
        if (r.ue() != 0) {   // Baseline's and Extended's alone
            s->sliceGroups = true;
            return s;
        }
        p.num_ref_idx_l0_default_active_minus1 = uint8_t(r.ue());
        p.num_ref_idx_l1_default_active_minus1 = uint8_t(r.ue());
        p.flags.weighted_pred_flag = r.bit();
        p.weighted_bipred_idc = StdVideoH264WeightedBipredIdc(r.u(2));
        p.pic_init_qp_minus26 = int8_t(r.se());
        p.pic_init_qs_minus26 = int8_t(r.se());
        p.chroma_qp_index_offset = p.second_chroma_qp_index_offset = int8_t(r.se());
        p.flags.deblocking_filter_control_present_flag = r.bit();
        p.flags.constrained_intra_pred_flag = r.bit();
        p.flags.redundant_pic_cnt_present_flag = r.bit();
        if (r.moreData()) {
            p.flags.transform_8x8_mode_flag = r.bit();
            p.flags.pic_scaling_matrix_present_flag = r.bit();
            if (p.flags.pic_scaling_matrix_present_flag) {
                const Sps* sps = spsOf(spsId);
                const bool full = sps && sps->std.chroma_format_idc == STD_VIDEO_H264_CHROMA_FORMAT_IDC_444;
                readScalingLists(r, 6 + (p.flags.transform_8x8_mode_flag ? (full ? 6 : 2) : 0), s->lists);
                p.pScalingLists = &s->lists;
            }
            p.second_chroma_qp_index_offset = int8_t(r.se());
        }
        return r.ok() ? std::move(s) : nullptr;
    }
};

struct SliceHeader {
    struct Marking {
        int op;
        uint32_t a, b;
    };
    int nalType = 0, refIdc = 0;
    uint32_t firstMb = 0;
    int type = 0;   // 0 P, 1 B, 2 I, 3 SP, 4 SI
    uint32_t pps = 0;
    uint32_t frameNum = 0, idrPicId = 0;
    bool field = false;
    uint32_t pocLsb = 0;
    int32_t deltaPocBottom = 0, deltaPoc[2] = {};
    uint32_t redundant = 0;
    bool longTermIdr = false, adaptive = false;
    std::vector<Marking> markings;

    bool idr() const { return nalType == 5; }
    // First of a new picture (7.4.1.2.4).
    bool startsPicture(const SliceHeader& was) const {
        return frameNum != was.frameNum || pps != was.pps || (refIdc == 0) != (was.refIdc == 0) || pocLsb != was.pocLsb ||
               deltaPocBottom != was.deltaPocBottom || deltaPoc[0] != was.deltaPoc[0] || deltaPoc[1] != was.deltaPoc[1] ||
               idr() != was.idr() || (idr() && idrPicId != was.idrPicId);
    }
};

class H264Stream final : public CodecStream {
public:
    explicit H264Stream(PictureSink& sink) : sink_(sink) {}

    bool nal(std::span<const uint8_t> unit, TimeNs pts) override {
        const int type = unit[0] & 31;
        switch (type) {
            case 1:
            case 5: return slice(unit, pts);
            case 7: return takeSps(unit);
            case 8: return takePps(unit);
            case 9:
            case 11: return endPicture();
            case 10:
                endPicture();
                needsKey_ = true;
                return true;
            default: return true;
        }
    }

    bool endPicture() override {
        if (!open_) return true;
        open_ = false;
        info_.flags.is_intra = intra_;
        if (!intra_ && picture_.references.empty()) {
            needsKey_ = true;
            return false;
        }
        picture_.next = &pictureNext_;
        pictureNext_.pStdPictureInfo = &info_;
        pictureNext_.sliceCount = uint32_t(slices_.size());
        pictureNext_.pSliceOffsets = slices_.data();
        const uint64_t id = ++lastId_;
        if (!sink_.decode(picture_, id)) {
            needsKey_ = true;
            return false;
        }
        const bool unmarkedAll = head_.refIdc != 0 && mark();
        if (unmarkedAll) order_.showDownTo(0, sink_);
        const bool leading = startPoc_ && poc() < *startPoc_;
        if (leading) sink_.drop(id);
        else order_.add(poc(), id);
        order_.showDownTo(size_t(sps_->held()), sink_);
        return true;
    }

    void drain() override {
        endPicture();
        order_.showDownTo(0, sink_);
    }

    void reset() override {
        open_ = false;
        order_.dropAll(sink_);
        frames_.clear();
        needsKey_ = true;
        startPoc_.reset();
    }

    bool needsKeyframe() const override { return needsKey_; }

private:
    // A picture kept to make others from.
    struct Kept {
        int slot = -1;           // -1: one that never came (a gap in the numbers)
        uint32_t frameNum = 0;
        int32_t longIndex = -1;  // -1: short-term
        int32_t top = 0, bottom = 0;
    };

    bool takeSps(std::span<const uint8_t> unit) {
        auto s = Sps::read(unit);
        if (!s) return false;
        auto& at = spss_[s->std.seq_parameter_set_id];
        if (at && at->raw == s->raw) return true;
        endPicture();
        if (sps_ == at.get()) sps_ = nullptr;
        at = std::move(s);
        for (auto& pps : ppss_)
            if (pps) pps = readPps(pps->raw);
        setsChanged_ = true;
        return true;
    }
    std::unique_ptr<Pps> readPps(std::span<const uint8_t> unit) {
        return Pps::read(unit, [&](uint32_t id) { return spss_[id].get(); });
    }
    bool takePps(std::span<const uint8_t> unit) {
        auto s = readPps(unit);
        if (!s) return false;
        auto& at = ppss_[s->std.pic_parameter_set_id];
        if (at && at->raw == s->raw) return true;
        endPicture();
        at = std::move(s);
        setsChanged_ = true;
        return true;
    }

    std::optional<SliceHeader> readHeader(std::span<const uint8_t> unit) const {
        // (No header is longer: 32 references with weights for both lists are under 1 KB.)
        const std::vector<uint8_t> bytes = unescapeNal(unit.subspan(1), 2048);
        BitReader r(bytes);
        SliceHeader h;
        h.nalType = unit[0] & 31;
        h.refIdc = unit[0] >> 5 & 3;
        h.firstMb = r.ue();
        h.type = int(r.ue() % 5);
        h.pps = r.ue();
        if (h.pps > 255 || !ppss_[h.pps]) return std::nullopt;
        const StdVideoH264PictureParameterSet& pps = ppss_[h.pps]->std;
        if (!spss_[pps.seq_parameter_set_id]) return std::nullopt;
        const StdVideoH264SequenceParameterSet& sps = spss_[pps.seq_parameter_set_id]->std;
        if (sps.flags.separate_colour_plane_flag) r.u(2);
        h.frameNum = r.u(sps.log2_max_frame_num_minus4 + 4);
        if (!sps.flags.frame_mbs_only_flag) h.field = r.flag();
        if (h.field) return h;
        if (h.idr()) h.idrPicId = r.ue();
        if (sps.pic_order_cnt_type == STD_VIDEO_H264_POC_TYPE_0) {
            h.pocLsb = r.u(sps.log2_max_pic_order_cnt_lsb_minus4 + 4);
            if (pps.flags.bottom_field_pic_order_in_frame_present_flag) h.deltaPocBottom = r.se();
        } else if (sps.pic_order_cnt_type == STD_VIDEO_H264_POC_TYPE_1 && !sps.flags.delta_pic_order_always_zero_flag) {
            h.deltaPoc[0] = r.se();
            if (pps.flags.bottom_field_pic_order_in_frame_present_flag) h.deltaPoc[1] = r.se();
        }
        if (pps.flags.redundant_pic_cnt_present_flag) h.redundant = r.ue();
        const bool p = h.type == 0 || h.type == 3, b = h.type == 1;
        if (b) r.bit();
        uint32_t refs[2] = {pps.num_ref_idx_l0_default_active_minus1 + 1u, pps.num_ref_idx_l1_default_active_minus1 + 1u};
        if ((p || b) && r.flag()) {
            refs[0] = r.ue() + 1;
            if (b) refs[1] = r.ue() + 1;
        }
        if (refs[0] > 32 || refs[1] > 32) return std::nullopt;
        for (int list = 0; list < (b ? 2 : p ? 1 : 0); ++list) {
            if (!r.flag()) continue;
            while (r.ok() && r.ue() != 3) r.ue();
        }
        if ((pps.flags.weighted_pred_flag && p) || (pps.weighted_bipred_idc == 1 && b)) {
            const bool chroma = sps.chroma_format_idc != STD_VIDEO_H264_CHROMA_FORMAT_IDC_MONOCHROME && !sps.flags.separate_colour_plane_flag;
            r.ue();
            if (chroma) r.ue();
            for (int list = 0; list < (b ? 2 : 1); ++list) {
                for (uint32_t i = 0; i < refs[list]; ++i) {
                    if (r.flag()) {
                        r.se();
                        r.se();
                    }
                    if (chroma && r.flag())
                        for (int j = 0; j < 4; ++j) r.se();
                }
            }
        }
        if (h.refIdc != 0) {
            if (h.idr()) {
                r.bit();
                h.longTermIdr = r.flag();
            } else if ((h.adaptive = r.flag())) {
                while (r.ok()) {
                    SliceHeader::Marking m{int(r.ue()), 0, 0};
                    if (m.op == 0) break;
                    if (m.op != 5) m.a = r.ue();
                    if (m.op == 3) m.b = r.ue();
                    h.markings.push_back(m);
                }
            }
        }
        if (!r.ok()) return std::nullopt;
        return h;
    }

    bool slice(std::span<const uint8_t> unit, TimeNs pts) {
        const std::optional<SliceHeader> h = readHeader(unit);
        if (!h) return false;
        if (h->field) {
            if (!saidField_) LOG_WARN("video: H.264 coded field by field is not decoded");
            saidField_ = true;
            return false;
        }
        if (h->redundant) return true;
        if (open_ && h->startsPicture(head_)) endPicture();
        if (!open_ && !startPicture(*h, pts)) return false;
        slices_.push_back(uint32_t(picture_.bytes.size()));
        picture_.bytes.insert(picture_.bytes.end(), {0, 0, 1});
        picture_.bytes.insert(picture_.bytes.end(), unit.begin(), unit.end());
        intra_ = intra_ && (h->type == 2 || h->type == 4);
        return true;
    }

    int32_t poc() const { return std::min(info_.PicOrderCnt[0], info_.PicOrderCnt[1]); }

    bool activate(const Sps& s) {
        if (sps_ != &s) {
            order_.showDownTo(0, sink_);
            frames_.clear();
            profile_ = {VK_STRUCTURE_TYPE_VIDEO_DECODE_H264_PROFILE_INFO_KHR};
            // Constrained Baseline and what is only High by its number are within High.
            profile_.stdProfileIdc = s.std.profile_idc == STD_VIDEO_H264_PROFILE_IDC_BASELINE ? STD_VIDEO_H264_PROFILE_IDC_MAIN
                                                                                               : s.std.profile_idc;
            profile_.pictureLayout = s.std.flags.frame_mbs_only_flag
                                         ? VK_VIDEO_DECODE_H264_PICTURE_LAYOUT_PROGRESSIVE_KHR
                                         : VK_VIDEO_DECODE_H264_PICTURE_LAYOUT_INTERLACED_INTERLEAVED_LINES_BIT_KHR;
            if (s.std.profile_idc == kExtended || s.std.chroma_format_idc != STD_VIDEO_H264_CHROMA_FORMAT_IDC_420 ||
                s.std.bit_depth_luma_minus8 != s.std.bit_depth_chroma_minus8) {
                LOG_WARN("video: H.264 of profile %d with chroma format %d is not decoded", int(s.std.profile_idc), int(s.std.chroma_format_idc));
                return false;
            }
            SequenceInfo info;
            info.codec = VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR;
            info.profileNext = &profile_;
            info.codedWidth = s.widthMbs() * 16;
            info.codedHeight = s.heightMbs() * 16;
            const int unitY = s.std.flags.frame_mbs_only_flag ? 2 : 4;
            info.cropX = int(s.std.frame_crop_left_offset) * 2;
            info.cropY = int(s.std.frame_crop_top_offset) * unitY;
            info.width = info.codedWidth - info.cropX - int(s.std.frame_crop_right_offset) * 2;
            info.height = info.codedHeight - info.cropY - int(s.std.frame_crop_bottom_offset) * unitY;
            info.bitDepth = s.std.bit_depth_luma_minus8 + 8;
            info.references = std::max<int>(1, s.std.max_num_ref_frames);
            info.slots = info.references + 1;
            info.colour = s.colour;
            if (info.width <= 0 || info.height <= 0 || !sink_.begin(info)) return false;
            sps_ = &s;
            slotCount_ = info.slots;
            setsChanged_ = true;
        }
        if (setsChanged_) {
            stdSps_.clear();
            stdPps_.clear();
            for (const auto& v : spss_)
                if (v) stdSps_.push_back(v->std);
            for (const auto& v : ppss_)
                if (v && !v->sliceGroups && spss_[v->std.seq_parameter_set_id]) stdPps_.push_back(v->std);
            setsAdd_ = {VK_STRUCTURE_TYPE_VIDEO_DECODE_H264_SESSION_PARAMETERS_ADD_INFO_KHR, nullptr,
                        uint32_t(stdSps_.size()), stdSps_.data(), uint32_t(stdPps_.size()), stdPps_.data()};
            sets_ = {VK_STRUCTURE_TYPE_VIDEO_DECODE_H264_SESSION_PARAMETERS_CREATE_INFO_KHR, nullptr,
                     uint32_t(stdSps_.size()), uint32_t(stdPps_.size()), &setsAdd_};
            ParameterSets sets{&sets_, {s.raw}};
            for (const auto& v : ppss_)
                if (v && !v->sliceGroups && v->std.seq_parameter_set_id == s.std.seq_parameter_set_id) sets.units.push_back(v->raw);
            if (!sink_.parameters(sets)) return false;
            setsChanged_ = false;
        }
        return true;
    }

    bool startPicture(const SliceHeader& h, TimeNs pts) {
        const bool intraSlice = h.type == 2 || h.type == 4;
        if (needsKey_ && !h.idr() && !intraSlice) return false;
        const Pps& pps = *ppss_[h.pps];
        const Sps& sps = *spss_[pps.std.seq_parameter_set_id];
        if (pps.sliceGroups) {
            LOG_WARN("video: H.264 with slice groups is not decoded");
            needsKey_ = true;
            return false;
        }
        if (h.idr() || needsKey_) {
            order_.showDownTo(0, sink_);
            frames_.clear();
        }
        if (!activate(sps)) return false;

        const uint32_t maxFrameNum = 1u << (sps.std.log2_max_frame_num_minus4 + 4);
        if (h.idr() || needsKey_) {
            prevFrameNum_ = prevRefFrameNum_ = h.frameNum;
            frameNumOffset_ = 0;
            prevPocMsb_ = prevPocLsb_ = 0;
        } else if (h.frameNum != prevRefFrameNum_ && h.frameNum != (prevRefFrameNum_ + 1) % maxFrameNum) {
            // Pictures left out on purpose, or lost: their numbers still push
            // older ones out (8.2.5.2).
            uint32_t n = (prevRefFrameNum_ + 1) % maxFrameNum;
            for (uint32_t i = 0; n != h.frameNum && i < 17 + maxFrameNum; ++i, n = (n + 1) % maxFrameNum) {
                if (n < prevFrameNum_) frameNumOffset_ += int32_t(maxFrameNum);
                prevFrameNum_ = prevRefFrameNum_ = n;
                slide(n, maxFrameNum);
                frames_.push_back({-1, n, -1, 0, 0});
            }
        }

        info_ = {};
        orderCount(h, sps, maxFrameNum);
        if (h.idr()) startPoc_.reset();
        else if (needsKey_) startPoc_ = poc();
        needsKey_ = false;

        info_.flags.IdrPicFlag = h.idr();
        info_.flags.is_reference = h.refIdc != 0;
        info_.seq_parameter_set_id = sps.std.seq_parameter_set_id;
        info_.pic_parameter_set_id = pps.std.pic_parameter_set_id;
        info_.frame_num = uint16_t(h.frameNum);
        info_.idr_pic_id = uint16_t(h.idrPicId);

        picture_.bytes.clear();
        slices_.clear();
        picture_.pts = pts;
        picture_.references.clear();
        // (Each description is pointed to: no growing while they are made.)
        refInfos_.assign(frames_.size() + 1, {});
        refNexts_.assign(frames_.size() + 1, {VK_STRUCTURE_TYPE_VIDEO_DECODE_H264_DPB_SLOT_INFO_KHR});
        uint32_t used = 0;
        for (size_t i = 0; i < frames_.size(); ++i) {
            const Kept& k = frames_[i];
            if (k.slot < 0) continue;
            used |= 1u << k.slot;
            StdVideoDecodeH264ReferenceInfo& ref = refInfos_[i];
            ref.flags.used_for_long_term_reference = k.longIndex >= 0;
            ref.FrameNum = uint16_t(k.longIndex >= 0 ? uint32_t(k.longIndex) : k.frameNum);
            ref.PicOrderCnt[0] = k.top;
            ref.PicOrderCnt[1] = k.bottom;
            refNexts_[i].pStdReferenceInfo = &ref;
            picture_.references.push_back({k.slot, &refNexts_[i]});
        }
        int slot = 0;
        while (slot < slotCount_ && used >> slot & 1) ++slot;
        if (slot == slotCount_) {
            needsKey_ = true;
            return false;
        }
        StdVideoDecodeH264ReferenceInfo& own = refInfos_.back();
        own.FrameNum = uint16_t(h.frameNum);
        own.PicOrderCnt[0] = info_.PicOrderCnt[0];
        own.PicOrderCnt[1] = info_.PicOrderCnt[1];
        refNexts_.back().pStdReferenceInfo = &own;
        picture_.into = {slot, &refNexts_.back()};
        head_ = h;
        intra_ = true;
        open_ = true;
        return true;
    }

    // 8.2.1.
    void orderCount(const SliceHeader& h, const Sps& sps, uint32_t maxFrameNum) {
        int32_t& top = info_.PicOrderCnt[0];
        int32_t& bottom = info_.PicOrderCnt[1];
        if (sps.std.pic_order_cnt_type == STD_VIDEO_H264_POC_TYPE_0) {
            const int32_t max = 1 << (sps.std.log2_max_pic_order_cnt_lsb_minus4 + 4), lsb = int32_t(h.pocLsb);
            int32_t msb = prevPocMsb_;
            if (lsb < prevPocLsb_ && prevPocLsb_ - lsb >= max / 2) msb += max;
            else if (lsb > prevPocLsb_ && lsb - prevPocLsb_ > max / 2) msb -= max;
            top = msb + lsb;
            bottom = top + h.deltaPocBottom;
            if (h.refIdc != 0) {
                prevPocMsb_ = msb;
                prevPocLsb_ = lsb;
            }
            return;
        }
        if (!h.idr() && h.frameNum < prevFrameNum_) frameNumOffset_ += int32_t(maxFrameNum);
        prevFrameNum_ = h.frameNum;
        const int32_t number = frameNumOffset_ + int32_t(h.frameNum);
        if (sps.std.pic_order_cnt_type == STD_VIDEO_H264_POC_TYPE_2) {
            top = bottom = h.idr() ? 0 : 2 * number - (h.refIdc == 0 ? 1 : 0);
            return;
        }
        const int32_t cycle = sps.std.num_ref_frames_in_pic_order_cnt_cycle;
        int32_t absolute = cycle != 0 ? number : 0;
        if (h.refIdc == 0 && absolute > 0) --absolute;
        int32_t expected = 0;
        if (absolute > 0) {
            int32_t whole = 0;
            for (int i = 0; i < cycle; ++i) whole += sps.offsets[size_t(i)];
            expected = (absolute - 1) / cycle * whole;
            for (int i = 0; i <= (absolute - 1) % cycle; ++i) expected += sps.offsets[size_t(i)];
        }
        if (h.refIdc == 0) expected += sps.std.offset_for_non_ref_pic;
        top = expected + h.deltaPoc[0];
        bottom = top + sps.std.offset_for_top_to_bottom_field + h.deltaPoc[1];
    }

    // The oldest goes to make room for one more (8.2.5.3). `frameNum`: the picture being made's.
    void slide(uint32_t frameNum, uint32_t maxFrameNum) {
        while (!frames_.empty() && int(frames_.size()) >= std::max<int>(1, sps_->std.max_num_ref_frames)) {
            size_t oldest = SIZE_MAX;
            int64_t least = INT64_MAX;
            for (size_t i = 0; i < frames_.size(); ++i) {
                if (frames_[i].longIndex >= 0) continue;
                const int64_t n = number(frames_[i], frameNum, maxFrameNum);
                if (n < least) least = n, oldest = i;
            }
            if (oldest == SIZE_MAX) oldest = 0;
            frames_.erase(frames_.begin() + std::ptrdiff_t(oldest));
        }
    }
    static int64_t number(const Kept& k, uint32_t frameNum, uint32_t maxFrameNum) {
        return k.frameNum > frameNum ? int64_t(k.frameNum) - maxFrameNum : int64_t(k.frameNum);
    }

    // The picture made joins those kept (8.2.5). True when it let go of all others.
    bool mark() {
        const uint32_t maxFrameNum = 1u << (sps_->std.log2_max_frame_num_minus4 + 4);
        Kept own{picture_.into.slot, head_.frameNum, -1, info_.PicOrderCnt[0], info_.PicOrderCnt[1]};
        bool all = false;
        prevRefFrameNum_ = head_.frameNum;
        if (head_.idr()) {
            frames_.clear();
            if (head_.longTermIdr) own.longIndex = 0;
        } else if (!head_.adaptive) {
            slide(head_.frameNum, maxFrameNum);
        } else {
            for (const SliceHeader::Marking& m : head_.markings) {
                const int64_t which = int64_t(head_.frameNum) - (int64_t(m.a) + 1);
                switch (m.op) {
                    case 1:
                        std::erase_if(frames_, [&](const Kept& k) { return k.longIndex < 0 && number(k, head_.frameNum, maxFrameNum) == which; });
                        break;
                    case 2: std::erase_if(frames_, [&](const Kept& k) { return k.longIndex == int32_t(m.a); }); break;
                    case 3:
                        std::erase_if(frames_, [&](const Kept& k) { return k.longIndex == int32_t(m.b); });
                        for (Kept& k : frames_)
                            if (k.longIndex < 0 && number(k, head_.frameNum, maxFrameNum) == which) k.longIndex = int32_t(m.b);
                        break;
                    case 4: std::erase_if(frames_, [&](const Kept& k) { return k.longIndex >= int32_t(m.a); }); break;
                    case 5:
                        frames_.clear();
                        all = true;
                        break;
                    case 6:
                        std::erase_if(frames_, [&](const Kept& k) { return k.longIndex == int32_t(m.a); });
                        own.longIndex = int32_t(m.a);
                        break;
                    default: break;
                }
            }
            if (all) {
                // From here on it counts as the first of a sequence (8.2.1).
                const int32_t least = poc();
                info_.PicOrderCnt[0] -= least;
                info_.PicOrderCnt[1] -= least;
                own.top = info_.PicOrderCnt[0];
                own.bottom = info_.PicOrderCnt[1];
                own.frameNum = 0;
                prevRefFrameNum_ = prevFrameNum_ = 0;
                frameNumOffset_ = 0;
                prevPocMsb_ = 0;
                prevPocLsb_ = own.top;
            }
            if (int(frames_.size()) >= std::max<int>(1, sps_->std.max_num_ref_frames)) slide(own.frameNum, maxFrameNum);
        }
        frames_.push_back(own);
        return all;
    }

    PictureSink& sink_;
    std::array<std::unique_ptr<Sps>, 32> spss_;
    std::array<std::unique_ptr<Pps>, 256> ppss_;
    const Sps* sps_ = nullptr;   // the one in force
    bool setsChanged_ = false;
    std::vector<StdVideoH264SequenceParameterSet> stdSps_;
    std::vector<StdVideoH264PictureParameterSet> stdPps_;
    VkVideoDecodeH264SessionParametersAddInfoKHR setsAdd_{};
    VkVideoDecodeH264SessionParametersCreateInfoKHR sets_{};
    VkVideoDecodeH264ProfileInfoKHR profile_{};

    bool needsKey_ = true, saidField_ = false;
    std::optional<int32_t> startPoc_;   // of an intra picture decoding began at: those before it lack what they are made from
    std::vector<Kept> frames_;
    int slotCount_ = 1;
    ShowOrder order_;
    uint64_t lastId_ = 0;

    uint32_t prevRefFrameNum_ = 0, prevFrameNum_ = 0;
    int32_t frameNumOffset_ = 0, prevPocMsb_ = 0, prevPocLsb_ = 0;

    // The picture being gathered.
    bool open_ = false, intra_ = true;
    SliceHeader head_;
    CodedPicture picture_;
    std::vector<uint32_t> slices_;
    StdVideoDecodeH264PictureInfo info_{};
    VkVideoDecodeH264PictureInfoKHR pictureNext_{VK_STRUCTURE_TYPE_VIDEO_DECODE_H264_PICTURE_INFO_KHR};
    std::vector<StdVideoDecodeH264ReferenceInfo> refInfos_;
    std::vector<VkVideoDecodeH264DpbSlotInfoKHR> refNexts_;
};

} // namespace

std::unique_ptr<CodecStream> createH264Stream(PictureSink& sink) { return std::make_unique<H264Stream>(sink); }

} // namespace bro::video
