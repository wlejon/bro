// H.265 (ITU-T H.265): slice headers, and which pictures are kept, made from
// which, and shown when. Its first layer alone.

#include "video/h265_parameters.h"

#include "util/log.h"

#include <algorithm>
#include <bit>
#include <climits>
#include <optional>

namespace bro::video {
namespace {

using namespace h265;

int bitsFor(uint32_t values) { return values > 1 ? int(std::bit_width(values - 1)) : 0; }

struct SliceHeader {
    int type = 0, temporal = 0;   // the unit's
    bool first = false, noOutputOfPrior = false, dependent = false;
    uint32_t pps = 0;
    bool shown = true;
    uint32_t pocLsb = 0;
    bool setOfSps = false;
    int setBits = 0;
    ShortTermSet shortTerm;
    struct LongTerm {
        int32_t poc;    // or its low bits
        bool whole, used;
    };
    std::vector<LongTerm> longTerm;
    std::vector<int32_t> back;   // for each of them, how many wraps of the low bits ago, where `whole`

    bool idr() const { return type == 19 || type == 20; }
    bool bla() const { return type >= 16 && type <= 18; }
    bool irap() const { return type >= 16 && type <= 23; }
    bool rasl() const { return type == 8 || type == 9; }
    bool leading() const { return type >= 6 && type <= 9; }
};

class H265Stream final : public CodecStream {
public:
    explicit H265Stream(PictureSink& sink) : sink_(sink) {}

    bool nal(std::span<const uint8_t> unit, TimeNs pts) override {
        if (unit.size() < 2) return true;
        const int type = unit[0] >> 1 & 63, layer = (unit[0] & 1) << 5 | unit[1] >> 3;
        if (layer != 0) return true;
        if (unit.size() < 3 && type != 36 && type != 37) return true;
        if (type < 32) return type <= 9 || (type >= 16 && type <= 21) ? slice(unit, pts) : true;
        switch (type) {
            case 32: return take(vpss_, Vps::read(unit), [](const Vps& v) { return v.std.vps_video_parameter_set_id; });
            case 33: return take(spss_, Sps::read(unit), [](const Sps& v) { return v.std.sps_seq_parameter_set_id; });
            case 34: return take(ppss_, Pps::read(unit), [](const Pps& v) { return v.std.pps_pic_parameter_set_id; });
            case 35: return endPicture();
            case 36:
            case 37: {   // the end of a sequence, or of the stream
                const bool ok = endPicture();
                afresh_ = true;
                return ok;
            }
            default: return true;
        }
    }

    bool endPicture() override {
        if (!open_) return true;
        open_ = false;
        pictureNext_.pStdPictureInfo = &info_;
        pictureNext_.sliceSegmentCount = uint32_t(slices_.size());
        pictureNext_.pSliceSegmentOffsets = slices_.data();
        picture_.next = &pictureNext_;
        const uint64_t id = ++lastId_;
        if (!sink_.decode(picture_, id)) {
            needsKey_ = true;
            return false;
        }
        frames_.push_back({picture_.into.slot, info_.PicOrderCntVal, false, id});
        if (show_) order_.add(info_.PicOrderCntVal, id);
        else sink_.drop(id);
        showWhatMust(false);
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
        needsKey_ = afresh_ = true;
    }

    bool needsKeyframe() const override { return needsKey_; }

private:
    struct Kept {
        int slot;
        int32_t poc;
        bool longTerm;
        uint64_t id;
    };

    // C.5.2: which pictures wait no longer, with one about to come or just in.
    void showWhatMust(bool coming) {
        const auto& waiting = order_.waiting();
        const auto must = [&] {
            if (waiting.empty()) return false;
            if (int(waiting.size()) > sps_->held()) return true;
            const int most = sps_->latency();
            if (most > 0 && std::any_of(waiting.begin(), waiting.end(), [&](const auto& w) { return w.passed >= most; })) return true;
            const auto alone = std::count_if(waiting.begin(), waiting.end(), [&](const auto& w) {
                return std::none_of(frames_.begin(), frames_.end(), [&](const Kept& k) { return k.id == w.id; });
            });
            return coming && int(frames_.size()) + int(alone) > sps_->kept();
        };
        while (must()) order_.showFirst(sink_);
    }

    template <class T, size_t N, class IdOf>
    bool take(std::array<std::unique_ptr<T>, N>& sets, std::unique_ptr<T> s, IdOf&& idOf) {
        if (!s) return false;
        auto& at = sets[idOf(*s)];
        if (at && at->raw == s->raw) return true;
        endPicture();
        if constexpr (std::is_same_v<T, Sps>)
            if (sps_ == at.get()) sps_ = nullptr;
        at = std::move(s);
        setsChanged_ = true;
        return true;
    }

    std::optional<SliceHeader> readHeader(std::span<const uint8_t> unit) const {
        const std::vector<uint8_t> bytes = unescapeNal(unit.subspan(2), 1024);
        BitReader r(bytes);
        SliceHeader h;
        h.type = unit[0] >> 1 & 63;
        h.temporal = (unit[1] & 7) - 1;
        h.first = r.flag();
        if (h.irap()) h.noOutputOfPrior = r.flag();
        h.pps = r.ue();
        if (h.pps > 63 || !ppss_[h.pps]) return std::nullopt;
        const StdVideoH265PictureParameterSet& pps = ppss_[h.pps]->std;
        const Sps* const s = spss_[pps.pps_seq_parameter_set_id].get();
        if (!s) return std::nullopt;
        if (!h.first) {
            if (pps.flags.dependent_slice_segments_enabled_flag) h.dependent = r.flag();
            return h;   // the picture's first says the rest
        }
        const StdVideoH265SequenceParameterSet& sps = s->std;
        r.u(pps.num_extra_slice_header_bits);
        r.ue();
        if (pps.flags.output_flag_present_flag) h.shown = r.flag();
        if (sps.flags.separate_colour_plane_flag) r.u(2);
        if (h.idr()) return r.ok() ? std::optional(std::move(h)) : std::nullopt;
        const int lsbBits = sps.log2_max_pic_order_cnt_lsb_minus4 + 4;
        h.pocLsb = r.u(lsbBits);
        h.setOfSps = r.flag();
        const int sets = int(s->shortTerm.size());
        if (!h.setOfSps) {
            const size_t from = r.position();
            if (!ShortTermSet::read(r, sets, s->shortTerm, true, h.shortTerm)) return std::nullopt;
            h.setBits = int(r.position() - from);
        } else {
            const uint32_t i = r.u(bitsFor(uint32_t(sets)));
            if (int(i) >= sets) return std::nullopt;
            h.shortTerm = s->shortTerm[i];
        }
        if (sps.flags.long_term_ref_pics_present_flag) {
            const uint32_t ofSps = sps.num_long_term_ref_pics_sps ? r.ue() : 0, own = r.ue();
            if (ofSps + own > 32) return std::nullopt;
            int32_t back = 0;
            for (uint32_t i = 0; i < ofSps + own; ++i) {
                SliceHeader::LongTerm l{};
                if (i < ofSps) {
                    const uint32_t k = r.u(bitsFor(sps.num_long_term_ref_pics_sps));
                    l.poc = int32_t(s->longTerm.lt_ref_pic_poc_lsb_sps[k]);
                    l.used = s->longTerm.used_by_curr_pic_lt_sps_flag >> k & 1;
                } else {
                    l.poc = int32_t(r.u(lsbBits));
                    l.used = r.flag();
                }
                l.whole = r.flag();
                if (i == 0 || i == ofSps) back = 0;
                if (l.whole) back += int32_t(r.ue());
                h.longTerm.push_back(l);
                h.back.push_back(back);
            }
        }
        if (!r.ok()) return std::nullopt;
        return h;
    }

    bool slice(std::span<const uint8_t> unit, TimeNs pts) {
        if (unit[2] & 0x80) endPicture();   // the first of a picture
        else if (!open_) return true;       // of one passed over
        const std::optional<SliceHeader> h = readHeader(unit);
        if (!h) return false;
        if (h->first) {
            if (const int r = startPicture(*h, pts); r != 1) return r == 0;
        }
        slices_.push_back(uint32_t(picture_.bytes.size()));
        picture_.bytes.insert(picture_.bytes.end(), {0, 0, 1});
        picture_.bytes.insert(picture_.bytes.end(), unit.begin(), unit.end());
        return true;
    }

    bool activate(const Sps& s) {
        if (sps_ != &s) {
            order_.showDownTo(0, sink_);
            frames_.clear();
            const int depth = s.std.bit_depth_luma_minus8 + 8;
            if (s.std.chroma_format_idc != STD_VIDEO_H265_CHROMA_FORMAT_IDC_420 || s.std.bit_depth_chroma_minus8 + 8 != depth) {
                LOG_WARN("video: H.265 with chroma format %d and %d bits is not decoded", int(s.std.chroma_format_idc), depth);
                return false;
            }
            profile_ = {VK_STRUCTURE_TYPE_VIDEO_DECODE_H265_PROFILE_INFO_KHR};
            const StdVideoH265ProfileIdc said = s.level.general_profile_idc;
            profile_.stdProfileIdc = said >= STD_VIDEO_H265_PROFILE_IDC_FORMAT_RANGE_EXTENSIONS ? said
                                     : depth == 8                                              ? STD_VIDEO_H265_PROFILE_IDC_MAIN
                                                                                               : STD_VIDEO_H265_PROFILE_IDC_MAIN_10;
            SequenceInfo info;
            info.codec = VK_VIDEO_CODEC_OPERATION_DECODE_H265_BIT_KHR;
            info.profileNext = &profile_;
            // Coded in whole smallest blocks.
            const int block = 8 << s.std.log2_min_luma_coding_block_size_minus3;
            info.codedWidth = (int(s.std.pic_width_in_luma_samples) + block - 1) / block * block;
            info.codedHeight = (int(s.std.pic_height_in_luma_samples) + block - 1) / block * block;
            info.cropX = int(s.std.conf_win_left_offset) * 2;
            info.cropY = int(s.std.conf_win_top_offset) * 2;
            info.width = int(s.std.pic_width_in_luma_samples) - info.cropX - int(s.std.conf_win_right_offset) * 2;
            info.height = int(s.std.pic_height_in_luma_samples) - info.cropY - int(s.std.conf_win_bottom_offset) * 2;
            info.bitDepth = depth;
            info.references = std::max(1, s.kept());
            info.slots = info.references + 1;
            info.colour = s.colour;
            if (info.width <= 0 || info.height <= 0 || !sink_.begin(info)) return false;
            sps_ = &s;
            slotCount_ = info.slots;
            setsChanged_ = true;
        }
        if (setsChanged_) {
            stdVps_.clear();
            stdSps_.clear();
            stdPps_.clear();
            for (const auto& v : vpss_)
                if (v) stdVps_.push_back(v->std);
            for (const auto& v : spss_)
                if (v && vpss_[v->std.sps_video_parameter_set_id]) stdSps_.push_back(v->std);
            for (const auto& v : ppss_) {
                const Sps* const of = v ? spss_[v->std.pps_seq_parameter_set_id].get() : nullptr;
                if (!of || !vpss_[of->std.sps_video_parameter_set_id]) continue;
                v->fit(*of);
                stdPps_.push_back(v->std);
            }
            setsAdd_ = {VK_STRUCTURE_TYPE_VIDEO_DECODE_H265_SESSION_PARAMETERS_ADD_INFO_KHR, nullptr,
                        uint32_t(stdVps_.size()), stdVps_.data(), uint32_t(stdSps_.size()), stdSps_.data(),
                        uint32_t(stdPps_.size()), stdPps_.data()};
            sets_ = {VK_STRUCTURE_TYPE_VIDEO_DECODE_H265_SESSION_PARAMETERS_CREATE_INFO_KHR, nullptr,
                     uint32_t(stdVps_.size()), uint32_t(stdSps_.size()), uint32_t(stdPps_.size()), &setsAdd_};
            ParameterSets sets{&sets_, {}};
            if (const auto& v = vpss_[s.std.sps_video_parameter_set_id]) sets.units.push_back(v->raw);
            sets.units.push_back(s.raw);
            for (const auto& v : ppss_)
                if (v && v->std.pps_seq_parameter_set_id == s.std.sps_seq_parameter_set_id) sets.units.push_back(v->raw);
            if (!sink_.parameters(sets)) return false;
            setsChanged_ = false;
        }
        return true;
    }

    // 1 begun, 0 passed over, -1 not to be decoded.
    int startPicture(const SliceHeader& h, TimeNs pts) {
        if (needsKey_ && !h.irap()) return 0;
        const Pps& pps = *ppss_[h.pps];
        const Sps& sps = *spss_[pps.std.pps_seq_parameter_set_id];
        // Nothing before such a picture is made anything of after it (NoRaslOutputFlag).
        const bool clean = h.irap() && (h.idr() || h.bla() || afresh_ || needsKey_);
        if (h.irap()) skipRasl_ = clean;
        if (h.rasl() && skipRasl_) return 0;
        if (clean) {
            // (Always so for the CRA picture.)
            if (h.noOutputOfPrior || (!h.idr() && !h.bla())) order_.dropAll(sink_);
            else order_.showDownTo(0, sink_);
            frames_.clear();
        }
        if (!activate(sps)) return -1;
        needsKey_ = afresh_ = false;

        // 8.3.1.
        const int32_t max = 1 << (sps.std.log2_max_pic_order_cnt_lsb_minus4 + 4), lsb = int32_t(h.pocLsb);
        int32_t msb = 0;
        if (!clean) {
            const int32_t wasLsb = prevPoc_ & (max - 1), wasMsb = prevPoc_ - wasLsb;
            msb = lsb < wasLsb && wasLsb - lsb >= max / 2 ? wasMsb + max : lsb > wasLsb && lsb - wasLsb > max / 2 ? wasMsb - max : wasMsb;
        }
        const int32_t poc = msb + lsb;
        const bool sublayerNonReference = h.type < 16 && h.type % 2 == 0;
        if (h.temporal == 0 && !h.leading() && !sublayerNonReference) prevPoc_ = poc;

        info_ = {};
        info_.flags.IrapPicFlag = h.irap();
        info_.flags.IdrPicFlag = h.idr();
        info_.flags.IsReference = 1;
        info_.flags.short_term_ref_pic_set_sps_flag = h.setOfSps;
        info_.sps_video_parameter_set_id = sps.std.sps_video_parameter_set_id;
        info_.pps_seq_parameter_set_id = sps.std.sps_seq_parameter_set_id;
        info_.pps_pic_parameter_set_id = pps.std.pps_pic_parameter_set_id;
        info_.NumDeltaPocsOfRefRpsIdx = h.setOfSps ? 0 : uint8_t(h.shortTerm.referenceEntries);
        info_.PicOrderCntVal = poc;
        info_.NumBitsForSTRefPicSetInSlice = uint16_t(h.setBits);
        if (!references(h, poc, max)) {
            needsKey_ = true;
            return -1;
        }

        showWhatMust(true);

        picture_.bytes.clear();
        slices_.clear();
        picture_.pts = pts;
        show_ = h.shown;
        open_ = true;
        return 1;
    }

    // 8.3.2: the pictures it is made from, and what is kept after it.
    bool references(const SliceHeader& h, int32_t poc, int32_t max) {
        std::fill(std::begin(info_.RefPicSetStCurrBefore), std::end(info_.RefPicSetStCurrBefore), uint8_t(0xff));
        std::fill(std::begin(info_.RefPicSetStCurrAfter), std::end(info_.RefPicSetStCurrAfter), uint8_t(0xff));
        std::fill(std::begin(info_.RefPicSetLtCurr), std::end(info_.RefPicSetLtCurr), uint8_t(0xff));
        std::vector<Kept> keep, active;
        // One lost on the way is stood in for by the nearest there is.
        auto standIn = [&](int32_t wanted) -> const Kept* {
            const Kept* best = nullptr;
            for (const Kept& k : frames_)
                if (!best || std::abs(int64_t(k.poc) - wanted) < std::abs(int64_t(best->poc) - wanted)) best = &k;
            return best;
        };
        auto put = [&](const Kept* found, int32_t wanted, bool used, bool longTerm, uint8_t (&list)[8], int& n) {
            if (found) {
                Kept k = *found;
                k.longTerm = longTerm;
                if (std::none_of(keep.begin(), keep.end(), [&](const Kept& o) { return o.slot == k.slot; })) keep.push_back(k);
            }
            if (!used) return true;
            if (!found) found = standIn(wanted);
            if (!found || n >= 8) return false;
            list[n++] = uint8_t(found->slot);
            Kept k = *found;
            k.longTerm = longTerm;
            if (std::none_of(active.begin(), active.end(), [&](const Kept& o) { return o.slot == k.slot; })) active.push_back(k);
            return true;
        };
        int before = 0, after = 0, longs = 0;
        bool ok = true;
        for (size_t i = 0; i < h.longTerm.size(); ++i) {
            const SliceHeader::LongTerm& l = h.longTerm[i];
            const int32_t wanted = l.whole ? poc - h.back[i] * max - (poc & (max - 1)) + l.poc : l.poc;
            const Kept* found = nullptr;
            for (const Kept& k : frames_)
                if ((l.whole ? k.poc : k.poc & (max - 1)) == wanted) found = &k;
            ok = put(found, wanted, l.used, true, info_.RefPicSetLtCurr, longs) && ok;
        }
        auto shorts = [&](const std::vector<ShortTermSet::Entry>& entries, uint8_t (&list)[8], int& n) {
            for (const auto& e : entries) {
                const Kept* found = nullptr;
                for (const Kept& k : frames_)
                    if (!k.longTerm && k.poc == poc + e.delta) found = &k;
                ok = put(found, poc + e.delta, e.used, false, list, n) && ok;
            }
        };
        if (!h.idr()) {
            shorts(h.shortTerm.before, info_.RefPicSetStCurrBefore, before);
            shorts(h.shortTerm.after, info_.RefPicSetStCurrAfter, after);
        }
        if (!ok) return false;

        picture_.references.clear();
        refInfos_.assign(active.size() + 1, {});
        refNexts_.assign(active.size() + 1, {VK_STRUCTURE_TYPE_VIDEO_DECODE_H265_DPB_SLOT_INFO_KHR});
        for (size_t i = 0; i < refNexts_.size(); ++i) refNexts_[i].pStdReferenceInfo = &refInfos_[i];
        uint32_t used = 0;
        for (size_t i = 0; i < active.size(); ++i) {
            refInfos_[i].flags.used_for_long_term_reference = active[i].longTerm;
            refInfos_[i].PicOrderCntVal = active[i].poc;
            picture_.references.push_back({active[i].slot, &refNexts_[i]});
            used |= 1u << active[i].slot;
        }
        refInfos_.back().PicOrderCntVal = poc;
        frames_ = std::move(keep);
        for (const Kept& k : frames_) used |= 1u << k.slot;
        int slot = 0;
        while (slot < slotCount_ && used >> slot & 1) ++slot;
        if (slot == slotCount_) return false;
        picture_.into = {slot, &refNexts_.back()};
        return true;
    }

    PictureSink& sink_;
    std::array<std::unique_ptr<Vps>, 16> vpss_;
    std::array<std::unique_ptr<Sps>, 16> spss_;
    std::array<std::unique_ptr<Pps>, 64> ppss_;
    const Sps* sps_ = nullptr;   // the one in force
    bool setsChanged_ = false;
    std::vector<StdVideoH265VideoParameterSet> stdVps_;
    std::vector<StdVideoH265SequenceParameterSet> stdSps_;
    std::vector<StdVideoH265PictureParameterSet> stdPps_;
    VkVideoDecodeH265SessionParametersAddInfoKHR setsAdd_{};
    VkVideoDecodeH265SessionParametersCreateInfoKHR sets_{};
    VkVideoDecodeH265ProfileInfoKHR profile_{};

    bool needsKey_ = true;
    bool afresh_ = true;      // what comes next starts a sequence
    bool skipRasl_ = false;   // pictures made from some before the last key picture are not there to be made
    int32_t prevPoc_ = 0;
    std::vector<Kept> frames_;
    int slotCount_ = 1;
    ShowOrder order_;
    uint64_t lastId_ = 0;

    // The picture being gathered.
    bool open_ = false, show_ = true;
    CodedPicture picture_;
    std::vector<uint32_t> slices_;
    StdVideoDecodeH265PictureInfo info_{};
    VkVideoDecodeH265PictureInfoKHR pictureNext_{VK_STRUCTURE_TYPE_VIDEO_DECODE_H265_PICTURE_INFO_KHR};
    std::vector<StdVideoDecodeH265ReferenceInfo> refInfos_;
    std::vector<VkVideoDecodeH265DpbSlotInfoKHR> refNexts_;
};

} // namespace

std::unique_ptr<CodecStream> createH265Stream(PictureSink& sink) { return std::make_unique<H265Stream>(sink); }

} // namespace bro::video
