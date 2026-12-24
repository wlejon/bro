#pragma once

// H.265's parameter sets (ITU-T H.265, 7.3.2), as Vulkan Video takes them.

#include "video/bitstream.h"
#include "video/coded_picture.h"

#include <array>
#include <memory>

namespace bro::video::h265 {

/// Which earlier pictures one is made from, and which later ones still need:
/// by how far their order counts are from its own (7.4.8).
struct ShortTermSet {
    struct Entry {
        int32_t delta;
        bool used;   // by this picture
    };
    std::vector<Entry> before, after;   // nearest first
    StdVideoH265ShortTermRefPicSet std{};
    int referenceEntries = 0;   // of the set it is told by its difference from

    int entries() const { return int(before.size() + after.size()); }
    /// The set numbered `index`, of `sets` told before it; a slice's own when index is their count.
    static bool read(BitReader& r, int index, const std::vector<ShortTermSet>& sets, bool own, ShortTermSet& out);
};

struct Vps {
    std::vector<uint8_t> raw;
    StdVideoH265VideoParameterSet std{};
    StdVideoH265DecPicBufMgr buffering{};
    StdVideoH265ProfileTierLevel level{};
    static std::unique_ptr<Vps> read(std::span<const uint8_t> unit);
};

struct Sps {
    std::vector<uint8_t> raw;
    StdVideoH265SequenceParameterSet std{};
    StdVideoH265DecPicBufMgr buffering{};
    StdVideoH265ProfileTierLevel level{};
    StdVideoH265ScalingLists lists{};
    std::vector<ShortTermSet> shortTerm;
    std::vector<StdVideoH265ShortTermRefPicSet> stdShortTerm;
    StdVideoH265LongTermRefPicsSps longTerm{};
    PictureColour colour;

    int top() const { return std.sps_max_sub_layers_minus1; }
    int kept() const { return buffering.max_dec_pic_buffering_minus1[top()]; }   // besides the one being made
    int held() const { return buffering.max_num_reorder_pics[top()]; }
    int latency() const {   // pictures one may wait through; 0: any number
        const uint32_t more = buffering.max_latency_increase_plus1[top()];
        return more ? held() + int(more) - 1 : 0;
    }
    int blockSize() const { return 1 << (std.log2_min_luma_coding_block_size_minus3 + 3 + std.log2_diff_max_min_luma_coding_block_size); }
    int blocksWide() const { return (int(std.pic_width_in_luma_samples) + blockSize() - 1) / blockSize(); }
    int blocksHigh() const { return (int(std.pic_height_in_luma_samples) + blockSize() - 1) / blockSize(); }
    static std::unique_ptr<Sps> read(std::span<const uint8_t> unit);

private:
    void readVui(BitReader& r);
};

struct Pps {
    std::vector<uint8_t> raw;
    StdVideoH265PictureParameterSet std{};
    StdVideoH265ScalingLists lists{};
    /// What is not said there follows from the sequence it is for: fit() before use.
    static std::unique_ptr<Pps> read(std::span<const uint8_t> unit);
    void fit(const Sps& sps);
};

} // namespace bro::video::h265
