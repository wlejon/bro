#pragma once

#include "video/media_writer.h"

#include <cstdint>
#include <vector>

namespace bro::video {

enum class Mp4Layout {
    Plain,        // the header after what it describes: no byte is written twice
    FastStart,    // the header first, for a player that reads the file as it comes
    Fragmented,   // a piece at a time, each with its own header: a stream's, and whole up to wherever it is cut short
};

/// Writes MP4: AV1, VP9, VP8, H.264 and H.265 (with their length prefixes),
/// Opus, AAC, MP3 and FLAC, with colours, HDR grade, rotation, and an edit
/// list for a codec's own sound at the start.
///
/// A packet's `dts` is said, and lies no earlier than that of the one before
/// it on its track; `duration` counts for a track's last.
class Mp4Writer final : public MediaWriter {
public:
    Mp4Writer(std::vector<WriterTrack> tracks, Mp4Layout layout);

    void add(const MediaPacket& packet) override;
    /// Of a fragmented file what there is; of another nothing before finish().
    std::vector<uint8_t> take() override;
    bool finish(TimeNs length) override;

private:
    struct Sample {
        uint64_t offset = 0;
        int64_t dts = 0;         // in the track's timescale
        int32_t shown = 0;       // later than dts by this
        uint32_t size = 0;
        int64_t lasts = 0;       // as its packet said, 0: not
        bool key = false;
    };
    struct Run {
        uint32_t scale = 48000;
        std::vector<Sample> samples;       // of the whole file, or of the fragment being made
        std::vector<uint8_t> data;         // the fragment's
        int64_t discard = 0;               // of the end of the last sample
        int64_t step = 0;                  // how long the latest sample lasted
        std::vector<uint8_t> config;       // the box in its sample entry that says the codec's
    };

    void begin();
    void describe(size_t i, const std::vector<uint8_t>& first);
    /// How long sample `i` lasts, in its track's timescale.
    int64_t lasts(size_t track, size_t i) const;
    int64_t mediaLength(size_t track) const;

    std::vector<uint8_t> movie(uint64_t shift, bool wide);
    void trackBox(std::vector<uint8_t>& out, size_t i, uint64_t shift, bool wide);
    void entryBox(std::vector<uint8_t>& out, size_t i) const;
    void tables(std::vector<uint8_t>& out, size_t i, uint64_t shift, bool wide) const;
    void flushFragment();

    Mp4Layout layout_;
    std::vector<Run> runs_;           // beside tracks_
    uint64_t moovAt_ = 0, mdatAt_ = 0, lengthAt_ = 0;
    int64_t fragmentBegan_ = 0;       // ns
    uint32_t fragments_ = 0;
    bool begun_ = false, finished_ = false;
};

} // namespace bro::video
