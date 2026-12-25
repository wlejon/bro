#pragma once

#include "video/media_writer.h"

#include <cstdint>
#include <vector>

namespace bro::video {

/// Writes WebM: VideoEncoder's files and MediaRecorder's recordings. (With a
/// codec WebM does not have, the same is Matroska and says so.)
///
/// It is written front to back, a cluster at a time, and is a stream's as it
/// stands: what take() gives can be played at once. finish() goes back, where
/// nothing was taken, to say how long it is and where its index lies.
class WebmWriter final : public MediaWriter {
public:
    explicit WebmWriter(std::vector<WriterTrack> tracks) : MediaWriter(std::move(tracks)) {}

    void add(const MediaPacket& packet) override;
    std::vector<uint8_t> take() override;
    bool finish(TimeNs length) override;

private:
    struct Cue {
        int64_t ms = 0;
        uint64_t at = 0;       // of its cluster, from the segment's start
    };
    void begin();
    void endCluster();
    std::vector<uint8_t> trackEntries() const;

    std::vector<uint8_t> cluster_;   // the blocks of the one being written
    std::vector<Cue> cues_;
    int64_t clusterMs_ = 0;
    uint64_t segment_ = 0;           // where the segment's body begins
    uint64_t cuePlace_ = 0;          // where the index's place is to be said
    uint64_t durationPlace_ = 0;
    bool begun_ = false, open_ = false, taken_ = false;
};

} // namespace bro::video
