#pragma once

#include "video/media_bytes.h"
#include "video/media_source.h"
#include "video/webm_format.h"

#include <cstdint>
#include <deque>
#include <memory>
#include <string>
#include <vector>

namespace bro::video {

/// Reads WebM and Matroska: whole files, recordings cut short, and those of
/// elements whose sizes were never written.
///
/// Packets come in the file's order, each frame of a lace one of its own. A
/// place in the file that makes no sense is passed over to the next cluster.
/// A seek goes by the file's index (Cues); without one, by its clusters, whose
/// places are found once, when first asked for.
///
/// Encrypted tracks, and those compressed by more than a common start left
/// off, are listed with a codec of Other, and lastError() says so.
///
/// Single-threaded by contract: construct and drive from one thread.
class WebMDemuxer final : public MediaSource {
public:
    /// False, with lastError() empty, for a file of another kind; with a
    /// reason for one of this kind that cannot be read.
    bool open(const std::string& path);
    bool open(std::unique_ptr<MediaBytes> bytes);

    const std::vector<TrackInfo>& tracks() const override { return infos_; }
    bool readPacket(MediaPacket& out) override;
    /// To the last key frame at or before `pts` of the first video track.
    bool seekTo(TimeNs pts) override;
    void setActiveTracks(const std::vector<uint32_t>& trackIds) override;
    const MediaRemarks& remarks() const override { return header_.remarks; }

    const std::string& lastError() const { return lastError_; }

private:
    struct Cue {
        TimeNs time = 0;
        uint32_t track = 0;
        uint64_t at = 0;            // of the cluster, in the file
    };
    struct Cluster {
        TimeNs time = 0;
        uint64_t at = 0;
    };

    bool head(uint64_t at, uint64_t end, mkv::Head& out);
    bool load(uint64_t at, const mkv::Head& h, std::vector<uint8_t>& into);
    void take(uint32_t id, const std::vector<uint8_t>& bytes);
    void readCues(mkv::Element cues);
    bool wanted(uint32_t id) const;
    bool active(uint32_t track) const;
    /// Reads on by an element. False at the end.
    bool step();
    /// Out of what makes no sense, to the next cluster. False when there is none.
    bool recover();
    uint64_t clusterFrom(uint64_t at);
    void enter(uint64_t at);
    void findClusters();
    void measure();
    /// Whether `cluster` has a key frame of `track` at or before `pts`.
    bool hasKey(const Cluster& cluster, uint32_t track, TimeNs pts);

    std::unique_ptr<MediaBytes> bytes_;
    WebmHeader header_;
    std::vector<TrackInfo> infos_;
    std::vector<uint32_t> active_;
    bool all_ = true;                 // setActiveTracks was not called

    uint64_t segment_ = 0, end_ = 0;  // the segment's first byte within, and its end
    uint64_t first_ = 0;              // the first cluster
    std::vector<Cue> cues_;
    std::vector<Cluster> clusters_;
    bool clustersFound_ = false;
    std::vector<uint32_t> taken_;     // the ids of what was read of the header

    uint64_t pos_ = 0;
    uint64_t clusterEnd_ = 0;         // 0: outside of one
    bool openCluster_ = false;        // one of no known size
    int64_t clusterTicks_ = 0;
    std::deque<MediaPacket> ready_;
    uint32_t awaitsKey_ = 0;          // a track of which nothing is given before a key frame

    std::string lastError_;
};

} // namespace bro::video
