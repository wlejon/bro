#include "video/audio_decoder.h"
#include "video/media_backend.h"
#include "video/page_stream.h"
#include "video/video_decoder.h"

#include "broaudio/dsp/stream_resampler.h"

#include <algorithm>
#include <utility>

namespace bro::video {

namespace {

constexpr TimeNs kNear = 500'000'000;        // as PageStream::holds has it
constexpr TimeNs kSoundLead = 500'000'000;   // what a sound decoder is given before a seek's target

} // namespace

/// One player's way through a PageStream. It waits, packetReady() being false,
/// where nothing has been appended yet, and goes on once it has been.
class PageSource final : public MediaSource {
public:
    explicit PageSource(std::shared_ptr<PageStream> stream) : stream_(std::move(stream)), infos_(stream_->tracks()) {
        for (const TrackInfo& t : infos_) places_.push_back({t.id});
    }

    const std::vector<TrackInfo>& tracks() const override { return infos_; }

    bool packetReady() const override {
        std::lock_guard<std::mutex> lock(stream_->mutex_);
        bool waiting = false;
        for (const Place& p : places_) {
            if (!p.active) continue;
            const Next n = nextOf(p);
            if (n.state == State::Ready) return true;
            waiting = waiting || n.state == State::Waiting;
        }
        return !waiting;
    }

    bool readPacket(MediaPacket& out) override {
        std::lock_guard<std::mutex> lock(stream_->mutex_);
        Place* from = nullptr;
        PageStream::Frames::const_iterator frame;
        for (Place& p : places_) {
            if (!p.active) continue;
            const Next n = nextOf(p);
            if (n.state != State::Ready || (from && n.frame->first >= frame->first)) continue;
            from = &p;
            frame = n.frame;
        }
        if (!from) return false;
        out = frame->second.packet;
        from->placed = true;
        from->last = frame->first;
        from->end = frame->first.first + out.duration;
        return true;
    }

    bool seekTo(TimeNs pts) override {
        std::lock_guard<std::mutex> lock(stream_->mutex_);
        for (Place& p : places_) {
            p.placed = false;
            p.wanted = std::max<TimeNs>(0, pts);
        }
        return true;
    }

    void setActiveTracks(const std::vector<uint32_t>& ids) override {
        std::lock_guard<std::mutex> lock(stream_->mutex_);
        for (Place& p : places_) p.active = std::find(ids.begin(), ids.end(), p.track) != ids.end();
    }

private:
    struct Place {
        uint32_t track = 0;
        bool active = true;
        bool placed = false;        // `last` was given; else it is to start at `wanted`
        TimeNs wanted = -1;         // negative: at the first there is
        PageStream::Key last{};
        TimeNs end = 0;             // when the one after `last` is decoded
    };
    enum class State { Ready, Waiting, Over };
    struct Next {
        State state = State::Over;
        PageStream::Frames::const_iterator frame{};
    };

    Next nextOf(const Place& p) const {
        const Next none{stream_->ended_ ? State::Over : State::Waiting, {}};
        PageStream::Track* t = nullptr;
        for (auto& [id, b] : stream_->buffers_)
            for (PageStream::Track& one : b.tracks)
                if (one.info->id == p.track) t = &one;
        if (!t) return {State::Over, {}};
        if (t->frames.empty()) return none;
        return p.placed ? after(p, *t, none) : start(p, *t, none);
    }

    Next after(const Place& p, const PageStream::Track& t, const Next& none) const {
        // One made from pictures that were not given is passed over, to the next key.
        auto it = t.frames.upper_bound(p.last);
        while (it != t.frames.end() && !it->second.packet.keyframe && it->second.before != p.last.second) ++it;
        if (it == t.frames.end()) return none;
        const TimeNs slack = std::max<TimeNs>(2 * t.longest, 50'000'000);
        if (!stream_->ended_ && it->first.first > p.end + slack) return none;   // what is between may still come
        return {State::Ready, it};
    }

    Next start(const Place& p, PageStream::Track& t, const Next& none) const {
        TimeNs from = 0, target = -1;
        if (p.wanted >= 0) {
            const std::vector<StreamRange>& ranges = stream_->rangesOf(t);
            const StreamRange* in = nullptr;
            for (const StreamRange& r : ranges)
                if (!in && p.wanted < r.end && (stream_->ended_ || p.wanted >= r.start - kNear)) in = &r;
            if (!in && stream_->ended_ && !ranges.empty()) in = &ranges.back();
            if (!in) return none;
            from = in->start;
            target = std::clamp(p.wanted, in->start, std::max(in->start, in->end - 1));
            if (t.info->kind == TrackKind::Audio) target = std::max(from, target - kSoundLead);
        }
        auto best = t.frames.end();
        for (auto it = t.frames.begin(); it != t.frames.end(); ++it) {
            const MediaPacket& packet = it->second.packet;
            if (!packet.keyframe || std::max<TimeNs>(0, packet.pts) < from) continue;
            if (best != t.frames.end() && packet.pts > target) break;
            best = it;
            if (target < 0) break;
        }
        if (best == t.frames.end()) return none;
        return {State::Ready, best};
    }

    std::shared_ptr<PageStream> stream_;
    std::vector<TrackInfo> infos_;
    std::vector<Place> places_;
};

namespace {

bool sameStream(const TrackInfo& a, const TrackInfo& b) {
    return a.codec == b.codec && a.width == b.width && a.height == b.height && a.sampleRate == b.sampleRate && a.channels == b.channels &&
           a.colour == b.colour && a.codecPrivate == b.codecPrivate;
}

/// Decodes a track whose description changes under way: each has a decoder of its own.
class SwitchingVideo final : public VideoDecoder {
public:
    SwitchingVideo(TrackInfo track, std::unique_ptr<VideoDecoder> decoder)
        : track_(std::make_shared<TrackInfo>(std::move(track))), decoder_(std::move(decoder)) {}

    bool decode(const MediaPacket& p) override {
        if (p.described && p.described != track_) {
            if (!sameStream(*p.described, *track_)) {
                if (decoder_) decoder_->drain();
                before_ = std::move(decoder_);   // until its last pictures were taken
                decoder_ = createVideoDecoder(*p.described);
                if (decoder_) decoder_->keepOnDevice(onDevice_);
            }
            track_ = p.described;
        }
        const bool ok = decoder_ && decoder_->decode(p);
        return ok || before_;
    }
    bool nextFrame(VideoFrame& out) override {
        if (before_) {
            if (before_->nextFrame(out)) return true;
            before_.reset();
        }
        return decoder_ && decoder_->nextFrame(out);
    }
    void flush() override {
        before_.reset();
        if (decoder_) decoder_->flush();
    }
    void drain() override {
        if (decoder_) decoder_->drain();
    }
    bool needsKeyframe() const override { return decoder_ && decoder_->needsKeyframe(); }
    void keepOnDevice(bool keep) override {
        onDevice_ = keep;
        if (decoder_) decoder_->keepOnDevice(keep);
    }

private:
    std::shared_ptr<const TrackInfo> track_;
    std::unique_ptr<VideoDecoder> decoder_, before_;
    bool onDevice_ = false;
};

/// The same of sound, at the rate it began with.
class SwitchingAudio final : public AudioDecoder {
public:
    SwitchingAudio(TrackInfo track, std::unique_ptr<AudioDecoder> decoder)
        : track_(std::make_shared<TrackInfo>(std::move(track))), decoder_(std::move(decoder)) {}

    bool decode(const MediaPacket& p, AudioFrame& out) override {
        if (p.described && p.described != track_) {
            if (!sameStream(*p.described, *track_)) decoder_ = createAudioDecoder(*p.described);
            track_ = p.described;
        }
        if (!decoder_ || !decoder_->decode(p, out)) return false;
        if (out.samples.empty() || !out.channels || !out.sampleRate) return true;
        if (!rate_) rate_ = out.sampleRate;
        if (out.sampleRate == rate_) {
            resampler_.reset();
            return true;
        }
        if (!resampler_ || from_ != out.sampleRate || channels_ != out.channels) {
            from_ = out.sampleRate;
            channels_ = out.channels;
            resampler_ = broaudio::StreamResampler::create(static_cast<int>(channels_), static_cast<int>(from_), static_cast<int>(rate_));
            if (!resampler_) return false;
        }
        resampler_->put(out.samples.data(), static_cast<int>(out.samples.size() / channels_));
        const int ready = resampler_->available();
        out.samples.resize(static_cast<size_t>(ready) * channels_);
        const int got = resampler_->get(out.samples.data(), ready);
        out.samples.resize(static_cast<size_t>(got) * channels_);
        out.sampleRate = rate_;
        return true;
    }
    void flush() override {
        if (decoder_) decoder_->flush();
        if (resampler_) resampler_->clear();
    }

private:
    std::shared_ptr<const TrackInfo> track_;
    std::unique_ptr<AudioDecoder> decoder_;
    std::unique_ptr<broaudio::StreamResampler> resampler_;
    uint32_t rate_ = 0, from_ = 0, channels_ = 0;
};

} // namespace

MediaBackend pageStreamBackend() {
    MediaBackend b;
    b.name = "page stream";
    b.open = [](const std::string& path) -> std::unique_ptr<MediaSource> {
        if (path.rfind("bro-page-stream:", 0) != 0) return nullptr;
        auto stream = PageStream::find(path);
        if (!stream) return nullptr;
        return std::make_unique<PageSource>(std::move(stream));
    };
    b.makeVideoDecoder = [](const TrackInfo& t) -> std::unique_ptr<VideoDecoder> {
        auto d = createVideoDecoder(t);
        if (!d) return nullptr;
        return std::make_unique<SwitchingVideo>(t, std::move(d));
    };
    b.makeAudioDecoder = [](const TrackInfo& t) -> std::unique_ptr<AudioDecoder> {
        auto d = createAudioDecoder(t);
        if (!d) return nullptr;
        return std::make_unique<SwitchingAudio>(t, std::move(d));
    };
    return b;
}

} // namespace bro::video
