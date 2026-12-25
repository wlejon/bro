#pragma once

// AV1's headers, read into what Vulkan Video takes them as: OBUs, the sequence
// header and the frame header, with the state frames leave for later ones.

#include "video/media_source.h"

#include <vulkan/vulkan.h>

#ifdef VK_KHR_video_decode_av1

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace bro::video::hw {

struct Obu {
    enum Type { Sequence = 1, TemporalDelimiter = 2, FrameHeader = 3, TileGroup = 4, Metadata = 5, Frame = 6, RedundantFrameHeader = 7, TileList = 8, Padding = 15 };
    int type = 0;
    bool extended = false;
    int temporal = 0, spatial = 0;
    size_t at = 0;          // its header, in the packet
    size_t payloadAt = 0;
    size_t end = 0;
};

/// The OBU at `at`, which moves past it. False at the end, or where it is broken (`at` is then not the end).
bool nextObu(std::span<const uint8_t> packet, size_t& at, Obu& out);

struct Av1Sequence {
    StdVideoAV1SequenceHeader header{};
    StdVideoAV1ColorConfig color{};
    StdVideoAV1TimingInfo timing{};
    bool decoderModel = false;
    int removalTimeBits = 0, presentationTimeBits = 0;
    struct OperatingPoint {
        int idc = 0;
        bool decoderModel = false;
    };
    std::vector<OperatingPoint> points;

    int orderHintBits() const { return header.flags.enable_order_hint ? header.order_hint_bits_minus_1 + 1 : 0; }
    int frameIdBits() const { return header.additional_frame_id_length_minus_1 + header.delta_frame_id_length_minus_2 + 3; }
    int width() const { return header.max_frame_width_minus_1 + 1; }
    int height() const { return header.max_frame_height_minus_1 + 1; }
    PictureColour colour() const;
    /// The header with its pointers to the other parts, as they are here.
    StdVideoAV1SequenceHeader linked() const;
};

/// False when it is broken.
bool readSequence(std::span<const uint8_t> payload, Av1Sequence& out);

/// What a frame leaves in the places it refreshes.
struct Av1Reference {
    bool valid = false;
    bool showable = false;
    uint8_t frameType = 0;
    uint32_t frameId = 0;
    int upscaledWidth = 0, height = 0, renderWidth = 0, renderHeight = 0;
    uint8_t orderHint = 0;
    uint8_t orderHints[STD_VIDEO_AV1_NUM_REF_FRAMES]{};
    uint8_t signBias = 0;
    bool keepsCdfs = false;         // disable_frame_end_update_cdf
    bool segmented = false;
    int8_t refDeltas[STD_VIDEO_AV1_TOTAL_REFS_PER_FRAME]{};
    int8_t modeDeltas[STD_VIDEO_AV1_LOOP_FILTER_ADJUSTMENTS]{};
    StdVideoAV1Segmentation segmentation{};
    StdVideoAV1GlobalMotion motion{};
    StdVideoAV1FilmGrain grain{};
};

struct Av1Frame {
    StdVideoDecodeAV1PictureInfo picture{};
    StdVideoAV1TileInfo tiles{};
    StdVideoAV1Quantization quantization{};
    StdVideoAV1Segmentation segmentation{};
    StdVideoAV1LoopFilter loopFilter{};
    StdVideoAV1CDEF cdef{};
    StdVideoAV1LoopRestoration restoration{};
    StdVideoAV1GlobalMotion motion{};
    StdVideoAV1FilmGrain grain{};
    uint16_t columnStarts[STD_VIDEO_AV1_MAX_TILE_COLS + 1]{}, rowStarts[STD_VIDEO_AV1_MAX_TILE_ROWS + 1]{};
    uint16_t widthsMinus1[STD_VIDEO_AV1_MAX_TILE_COLS]{}, heightsMinus1[STD_VIDEO_AV1_MAX_TILE_ROWS]{};
    int columnsLog2 = 0, rowsLog2 = 0;

    bool showExisting = false;
    int existing = 0;             // the place it is in
    bool show = false, showable = false;
    int references[STD_VIDEO_AV1_REFS_PER_FRAME]{};   // places, by name from LAST on
    int upscaledWidth = 0, frameWidth = 0, height = 0, renderWidth = 0, renderHeight = 0;
    uint8_t signBias = 0;
    size_t bits = 0;              // the header is long

    bool intra() const {
        return picture.frame_type == STD_VIDEO_AV1_FRAME_TYPE_KEY || picture.frame_type == STD_VIDEO_AV1_FRAME_TYPE_INTRA_ONLY;
    }
    int tileCount() const { return tiles.TileCols * tiles.TileRows; }
    /// Points the picture at its parts, where they are now.
    void link();
    Av1Reference reference() const;
};

enum class HeaderResult {
    Ok,
    Missing,   // made from a frame that is not there; what it refreshes is known, and nothing after that
    Broken,    // or of a kind that is not read here
};

HeaderResult readFrameHeader(std::span<const uint8_t> payload, const Obu& obu, const Av1Sequence& sequence,
                             const Av1Reference (&references)[STD_VIDEO_AV1_NUM_REF_FRAMES], Av1Frame& out);

/// The tiles of a tile group: where each is in the packet, and how long.
struct Av1Tiles {
    std::vector<uint32_t> offsets, sizes;
};

/// The group whose header starts at `at` and which ends at `end`, its tiles
/// added to those before. False when it is broken or not the next one.
bool readTileGroup(std::span<const uint8_t> packet, size_t at, size_t end, const Av1Frame& frame, Av1Tiles& tiles);

} // namespace bro::video::hw

#endif
