#pragma once

#include "video/media_bytes.h"
#include "video/media_source.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace bro::video {

class Mp4Boxes;

/// Reads the ISO base media family: .mp4, .m4v, .m4a, .mov, .3gp, whole or in
/// fragments (moof).
///
/// Tracks are described as the file has them: codecPrivate is the payload of
/// avcC, hvcC, av1C or vpcC, an AAC track's AudioSpecificConfig, an OpusHead.
/// Packets are the file's samples, H.264 and H.265 with their length prefixes;
/// PCM, where a sample is one frame of sound, comes in runs of up to 4096.
/// Each track's come in decode order, the tracks beside one another by time;
/// `pts` is when it is shown, with composition offsets and the edit list
/// applied. What an edit leaves out before its start is still delivered, for
/// what comes after is made from it, and has a `pts` below 0.
///
/// An edit list is read as a wait and then one run of the media, which is what
/// cameras write; of a longer one the first run is played and lastError() says so.
///
/// Encrypted tracks are listed with a codec of Other, and lastError() says so.
///
/// Single-threaded by contract: construct and drive from one thread.
class Mp4Demuxer final : public MediaSource {
public:
    /// False, with lastError() empty, for a file of another kind; with a
    /// reason for one of this kind that cannot be read. True with lastError()
    /// set for one that plays with something left out.
    bool open(const std::string& path);
    bool open(std::unique_ptr<MediaBytes> bytes);

    /// Of a stream that comes a piece at a time: its movie header (the body of
    /// moov), and then the packets of each fragment. `moof` is the body of the
    /// one that lies at `moofAt` of `bytes`, which has its data too.
    bool begin(const std::vector<uint8_t>& moov);
    void fragment(const std::vector<uint8_t>& moof, uint64_t moofAt, std::unique_ptr<MediaBytes> bytes, std::vector<MediaPacket>& out);
    /// How long the movie header says it all is; 0 when it does not.
    TimeNs movieDuration() const { return movieNs_; }

    const std::vector<TrackInfo>& tracks() const override { return infos_; }
    const MediaRemarks& remarks() const override { return remarks_; }
    bool readPacket(MediaPacket& out) override;
    /// To the last key frame shown at or before `pts` of the first active
    /// video track, and every other active track to where that is shown; sound
    /// half a second before it, for its decoder to have settled by then.
    bool seekTo(TimeNs pts) override;
    void setActiveTracks(const std::vector<uint32_t>& trackIds) override;

    const std::string& lastError() const { return lastError_; }

private:
    struct Sample {
        uint64_t offset = 0;
        int64_t dts = 0;       // in the track's timescale, as is what follows
        int32_t shown = 0;     // later than dts by this
        uint32_t size = 0;
        uint32_t duration = 0;
        bool key = true;
    };
    struct Track {
        TrackInfo info;
        uint32_t timescale = 1;
        int64_t mediaDuration = 0;
        std::vector<Sample> samples;
        size_t next = 0;
        bool active = true;
        // The edit list: the media's `editStart` is shown at `waitNs`.
        int64_t editStart = 0;
        TimeNs waitNs = 0;
        TimeNs editDurationNs = 0;   // 0: to the end
        uint32_t frameBytes = 0;     // PCM: of all its channels
        // What a fragment's samples are where it does not say (trex).
        uint32_t fragDuration = 0, fragSize = 0, fragFlags = 0;
        int64_t fragEnd = 0;

        TimeNs at(const Sample& s) const;
        TimeNs decodedAt(const Sample& s) const;
    };
    using Boxes = Mp4Boxes;
    struct Box;

    bool read(uint64_t at, void* into, size_t n) { return bytes_ && bytes_->read(at, into, n); }
    bool readBox(const Box& box, std::vector<uint8_t>& into);
    bool topBox(uint64_t at, Box& box);
    bool movie(const std::vector<uint8_t>& moov);
    void track(Boxes trak, const int32_t* movieMatrix, uint32_t movieScale);
    bool sampleTables(Boxes stbl, Track& t);
    void sampleEntry(Boxes stsd, Track& t);
    void soundEntry(Boxes entry, uint32_t type, Track& t);
    bool pcmRuns(Boxes stbl, uint32_t frames, Track& t);
    void editList(Boxes elst, uint32_t movieScale, Track& t);
    void padding(Boxes meta);
    bool replicated(const Track& t);
    void fragment(const std::vector<uint8_t>& moof, uint64_t moofAt);
    void finish();

    std::unique_ptr<MediaBytes> bytes_;
    uint64_t size_ = 0;
    TimeNs movieNs_ = 0;
    MediaRemarks remarks_;
    std::vector<Track> tracks_;
    std::vector<TrackInfo> infos_;
    std::string lastError_;
};

} // namespace bro::video
