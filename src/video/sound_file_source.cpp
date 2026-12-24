#include "video/sound_file_source.h"

#include "video/audio_decoder.h"

#include "broaudio/io/audio_stream.h"

#include <bit>
#include <cmath>

namespace bro::video {

namespace {

constexpr int kPacketFrames = 4096;

class SoundFileSource final : public MediaSource {
public:
    bool open(const std::string& path) {
        if (!file_.open(path.c_str()) || file_.channels() <= 0 || file_.sampleRate() <= 0) return false;
        TrackInfo t;
        t.id = 1;
        t.kind = TrackKind::Audio;
        t.codec = Codec::PCM;
        t.sampleRate = static_cast<uint32_t>(file_.sampleRate());
        t.channels = static_cast<uint32_t>(file_.channels());
        t.codecPrivate = PcmFormat{32, true, std::endian::native == std::endian::big, false}.bytes();
        t.durationNs = timeOf(file_.totalFrames());
        tracks_.push_back(std::move(t));
        return true;
    }

    const std::vector<TrackInfo>& tracks() const override { return tracks_; }

    bool readPacket(MediaPacket& out) override {
        const size_t frame = static_cast<size_t>(file_.channels()) * sizeof(float);
        auto data = std::make_shared<std::vector<uint8_t>>(kPacketFrames * frame);
        const int got = file_.readFrames(reinterpret_cast<float*>(data->data()), kPacketFrames);
        if (got <= 0) return false;
        data->resize(static_cast<size_t>(got) * frame);
        out = MediaPacket{};
        out.trackId = 1;
        out.codec = Codec::PCM;
        out.kind = TrackKind::Audio;
        out.keyframe = true;
        out.pts = timeOf(at_);
        out.duration = timeOf(at_ + static_cast<uint64_t>(got)) - out.pts;
        out.data = std::move(data);
        at_ += static_cast<uint64_t>(got);
        return true;
    }

    bool seekTo(TimeNs pts) override {
        const auto frame = static_cast<uint64_t>(std::max<TimeNs>(0, pts) / 1e9 * file_.sampleRate());
        if (frame == at_) return true;
        if (frame > 0 && file_.seekToFrame(frame)) {
            at_ = frame;
            return true;
        }
        // From the start, then: the reader drops what comes before the place asked for.
        if (!file_.seekToStart()) return false;
        at_ = 0;
        return true;
    }

private:
    TimeNs timeOf(uint64_t frame) const {
        return static_cast<TimeNs>(std::llround(static_cast<double>(frame) * 1e9 / file_.sampleRate()));
    }

    broaudio::AudioFileStream file_;
    std::vector<TrackInfo> tracks_;
    uint64_t at_ = 0;
};

} // namespace

std::unique_ptr<MediaSource> openSoundFile(const std::string& path) {
    auto source = std::make_unique<SoundFileSource>();
    if (!source->open(path)) return nullptr;
    return source;
}

} // namespace bro::video
