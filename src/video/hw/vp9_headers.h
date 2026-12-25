#pragma once

// VP9's uncompressed frame header, read into what Vulkan Video takes it as,
// and the frames of a superframe.

#include "video/media_source.h"

#include <vulkan/vulkan.h>

#ifdef VK_KHR_video_decode_vp9

#include <cstdint>
#include <span>
#include <vector>

namespace bro::video::hw {

/// The frames in a packet: those its index tells of, or the whole of it.
std::vector<std::span<const uint8_t>> framesOf(std::span<const uint8_t> packet);

struct Vp9Size {
    int width = 0, height = 0;
    bool operator==(const Vp9Size&) const = default;
};

struct Vp9Frame {
    StdVideoDecodeVP9PictureInfo picture{};
    StdVideoVP9ColorConfig color{};
    StdVideoVP9LoopFilter loopFilter{};
    StdVideoVP9Segmentation segmentation{};
    bool showExisting = false;
    int existing = 0;                 // the place it is in
    int references[STD_VIDEO_VP9_REFS_PER_FRAME]{};   // places: LAST, GOLDEN, ALTREF
    Vp9Size size;
    uint32_t headerBytes = 0, compressedBytes = 0;

    bool key() const { return picture.frame_type == STD_VIDEO_VP9_FRAME_TYPE_KEY; }
    bool intra() const { return key() || picture.flags.intra_only; }
    /// Points the picture at its parts, where they are now.
    void link();
};

/// Reads headers in turn, and keeps what one leaves for the next.
class Vp9Headers {
public:
    enum class Result {
        Ok,
        Missing,   // made from a frame that is not there; what it refreshes is known, and nothing after that
        Broken,
    };
    /// `places`: the sizes of the frames that are kept, none for those that are not.
    Result read(std::span<const uint8_t> frame, const Vp9Size (&places)[STD_VIDEO_VP9_NUM_REF_FRAMES], Vp9Frame& out);
    /// The colours of the stream, by its last header that said.
    PictureColour colour() const;
    void reset() { *this = {}; }

private:
    StdVideoVP9ColorConfig color_{};
    StdVideoVP9LoopFilter loopFilter_{};       // its deltas
    StdVideoVP9Segmentation segmentation_{};
    Vp9Size last_;                             // of the frame before
    bool lastShown_ = false, lastIntraOnly_ = false;
};

} // namespace bro::video::hw

#endif
