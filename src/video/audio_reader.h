#pragma once

#include "video/audio_decoder.h"
#include "video/media_source.h"

#include <memory>
#include <vector>

namespace broaudio { class StreamResampler; }

namespace bro::video {

/// A track's sound as one unbroken run at the rate and channels asked for,
/// whatever the decoder gives. It begins exactly where it was asked to: what a
/// codec puts before the start, and what a container gives before a seek's
/// target, is decoded and dropped. Where packets are missing, damaged or late
/// there is silence of their length, so the sound stays with the picture.
class AudioReader {
public:
    /// `rate` 0: the track's own. `mostChannels` 0: as many as it has. More
    /// than two into two are mixed as ITU-R BS.775 has it. Null when nothing in
    /// the track's first packets can be decoded.
    static std::unique_ptr<AudioReader> open(std::unique_ptr<MediaSource> source, std::unique_ptr<AudioDecoder> decoder,
                                             const TrackInfo& track, uint32_t rate, uint32_t mostChannels);
    ~AudioReader();

    uint32_t sampleRate() const { return rate_; }
    uint32_t channels() const;

    enum class Got { Sound, NotYet, End };
    /// The next stretch, up to a quarter of a second, in place of what `out` had.
    /// NotYet: the source has no packet at the moment (MediaSource::packetReady).
    Got read(std::vector<float>& out);

    void seek(TimeNs at);

    /// Another track heard with this one, opened for the same rate: read() gives
    /// their sum, in the most channels any has, until the longest of them ends.
    void join(std::unique_ptr<AudioReader> other);

private:
    AudioReader() = default;
    /// One of those that are mixed, and what it gave that is not mixed yet.
    struct Part {
        std::unique_ptr<AudioReader> reader;   // null for this one itself
        std::vector<float> have;
        uint32_t channels = 0;
        bool ended = false;
    };
    std::vector<Part> parts_;   // empty while there is nothing to mix
    Got readOwn(std::vector<float>& out);
    Got readMixed(std::vector<float>& out);
    void seekOwn(TimeNs at);
    bool next(bool& waiting);
    void put(const std::vector<float>& samples, std::vector<float>& out);

    std::unique_ptr<MediaSource> source_;
    std::unique_ptr<AudioDecoder> decoder_;
    std::unique_ptr<broaudio::StreamResampler> resampler_;   // null where the rates are one
    uint32_t track_ = 0;
    uint32_t rate_ = 0, channels_ = 0;
    uint32_t ownRate_ = 0;
    TimeNs length_ = 0;           // the track's; 0 where it does not say

    AudioFrame frame_;            // what is held, at the track's rate and our channels
    bool held_ = false;
    int64_t silence_ = 0;         // frames of it to come before what is held
    TimeNs from_ = 0;             // where the sound was asked to begin
    int64_t given_ = 0;           // frames since then, at the track's rate
    bool begun_ = false;
    bool ended_ = false;
};

} // namespace bro::video
