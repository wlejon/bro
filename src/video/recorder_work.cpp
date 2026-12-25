#include "video/codec_works.h"
#include "video/webm_writer.h"

#include <algorithm>
#include <deque>
#include <memory>
#include <utility>
#include <vector>

namespace bro::video {

namespace {

constexpr uint32_t kPictures = 1, kSounds = 2;   // the tracks
constexpr int64_t kRate = 48000;
constexpr int64_t kLoose = 60000;     // us: sound this far from its time is still where it belongs
constexpr int64_t kLate = 1000000;    // us one track may be behind the other before it is not waited for

class Recorder final : public CodecWork {
public:
    explicit Recorder(const RecorderSettings& s) : s_(s) {}

    bool run(CodecJob& job, const CodecSink& sink, std::string& error) override {
        switch (job.kind) {
            case CodecJob::Kind::Picture: return !s_.video || picture(job.picture, job.timestampUs, error);
            case CodecJob::Kind::Sound: return !s_.audio || sound(job, error);
            case CodecJob::Kind::Chunk: return true;
            case CodecJob::Kind::Flush: break;
        }
        if (job.last && !end(job.timestampUs, error)) return false;
        mux(job.last);
        CodecOutput out;
        out.kind = CodecOutput::Kind::Chunk;
        out.token = job.token;
        if (writer_ && job.last) writer_->finish(std::max(job.timestampUs, end_) * 1000);
        if (writer_) out.bytes = writer_->take();
        sink.give(std::move(out));
        return true;
    }

private:
    bool picture(const PictureRef& p, int64_t at, std::string& error) {
        if (!p) return true;
        if (!video_) {
            VpxSettings v;
            v.vp8 = s_.vp8;
            v.width = p->width;
            v.height = p->height;
            v.bitrateKbps = s_.videoBitrate > 0 ? std::max(1, s_.videoBitrate / 1000) : 0;
            v.keyEvery = 150;
            if (!(video_ = VpxEncoder::create(v, error))) return false;
            width_ = p->width;
            height_ = p->height;
        }
        at = std::max(at, videoAt_ + 1000);   // a block's time is in milliseconds
        // Sound that does not come is silence: the file cannot wait for it.
        if (s_.audio && soundEnd() < at - kLate && !silence(at - kLate / 2, error)) return false;
        std::vector<EncodedPacket> packets;
        if (!video_->encode(*p, at, 0, false, packets, error)) return false;
        videoAt_ = at;
        shown_ = p;
        for (EncodedPacket& e : packets) pictures_.push_back(std::move(e));
        mux(false);
        return true;
    }

    int64_t soundEnd() const { return frames_ * 1000000 / kRate; }

    bool beginSound(int channels, std::string& error) {
        if (audio_) return true;
        channels_ = channels;
        audio_ = OpusStream::create(static_cast<int>(kRate), channels, s_.audioBitrate, error);
        return audio_ != nullptr;
    }

    bool put(const float* samples, size_t frames, std::string& error) {
        std::vector<EncodedPacket> packets;
        if (!audio_->put(samples, frames, 0, packets, error)) return false;
        frames_ += static_cast<int64_t>(frames);
        for (EncodedPacket& e : packets) sounds_.push_back(std::move(e));
        return true;
    }

    bool silence(int64_t until, std::string& error) {
        if (!beginSound(2, error)) return false;
        const std::vector<float> none(static_cast<size_t>(kRate / 10 * channels_), 0.0f);
        for (int64_t left = until * kRate / 1000000 - frames_; left > 0;) {
            const int64_t n = std::min(left, kRate / 10);
            if (!put(none.data(), static_cast<size_t>(n), error)) return false;
            left -= n;
        }
        return true;
    }

    bool sound(const CodecJob& job, std::string& error) {
        const auto from = static_cast<int>(job.channels);
        if (from < 1 || job.rate != kRate) return true;
        if (!beginSound(from > 1 ? 2 : 1, error)) return false;
        const size_t frames = job.samples.size() / static_cast<size_t>(from);
        size_t skip = 0;
        const int64_t off = job.timestampUs - soundEnd();
        if (off > kLoose) {
            if (!silence(job.timestampUs, error)) return false;
        } else if (off < -kLoose) {
            skip = std::min(frames, static_cast<size_t>(-off * kRate / 1000000));
        }
        if (skip == frames) return true;
        const float* s = job.samples.data() + skip * from;
        const size_t n = frames - skip;
        bool ok = false;
        if (from == channels_) {
            ok = put(s, n, error);
        } else {
            std::vector<float> as(n * static_cast<size_t>(channels_));
            for (size_t i = 0; i < n; ++i) {
                const float* f = s + i * static_cast<size_t>(from);
                if (channels_ == 1) {
                    as[i] = 0.5f * (f[0] + f[1]);
                } else {
                    as[2 * i] = f[0];
                    as[2 * i + 1] = f[from > 1 ? 1 : 0];
                }
            }
            ok = put(as.data(), n, error);
        }
        if (ok) mux(false);
        return ok;
    }

    /// The recording is `length` long: the picture shown last lasts until then, and so does the sound.
    bool end(int64_t length, std::string& error) {
        if (shown_ && length - videoAt_ > 50000) {
            const PictureRef last = shown_;
            if (!picture(last, length - 33000, error)) return false;
        }
        if (s_.audio && !s_.video && !beginSound(2, error)) return false;   // nothing was heard: that long a silence
        if (audio_) {
            if (length - soundEnd() > kLoose && !silence(length, error)) return false;
            std::vector<EncodedPacket> packets;
            if (!audio_->finish(packets, error)) return false;
            for (EncodedPacket& e : packets) sounds_.push_back(std::move(e));
        }
        return true;
    }

    /// The packets there are, in the order of their times, as far as neither
    /// track can still come with an earlier one.
    void mux(bool all) {
        if (!writer_) {
            const bool ready = (!s_.video || video_) && (!s_.audio || audio_);
            if (!ready && !(all && (video_ || audio_))) return;
            std::vector<WriterTrack> tracks;
            if (video_) {
                WriterTrack t;
                t.info.id = kPictures;
                t.info.codec = s_.vp8 ? Codec::VP8 : Codec::VP9;
                t.info.width = static_cast<uint32_t>(width_);
                t.info.height = static_cast<uint32_t>(height_);
                t.info.colour = {1, 1, 1, false};   // BT.709, 16 to 235 (video/picture.h, encodedColour)
                tracks.push_back(std::move(t));
            }
            if (audio_) {
                WriterTrack t;
                t.info.id = kSounds;
                t.info.kind = TrackKind::Audio;
                t.info.codec = Codec::Opus;
                t.info.sampleRate = static_cast<uint32_t>(audio_->rate());
                t.info.channels = static_cast<uint32_t>(channels_);
                t.info.codecPrivate = audio_->head();
                t.delay = audio_->delayNs();
                tracks.push_back(std::move(t));
            }
            writer_ = std::make_unique<WebmWriter>(std::move(tracks));
        }
        while (!pictures_.empty() || !sounds_.empty()) {
            bool video = !pictures_.empty();
            if (video && !sounds_.empty()) {
                video = pictures_.front().timestampUs <= sounds_.front().timestampUs;
            } else if (!all) {
                const int64_t at = video ? pictures_.front().timestampUs : sounds_.front().timestampUs;
                const int64_t newest = video ? pictures_.back().timestampUs : sounds_.back().timestampUs;
                const bool alone = video ? !audio_ : !video_;
                if (!alone && newest - at < kLate) return;
            }
            auto& from = video ? pictures_ : sounds_;
            EncodedPacket p = std::move(from.front());
            from.pop_front();
            muxed_ = std::max(muxed_, p.timestampUs);
            MediaPacket packet;
            packet.trackId = video ? kPictures : kSounds;
            packet.kind = video ? TrackKind::Video : TrackKind::Audio;
            packet.keyframe = p.key;
            packet.pts = packet.dts = muxed_ * 1000;
            packet.discard = p.discardNs;
            packet.data = std::make_shared<std::vector<uint8_t>>(std::move(p.bytes));
            writer_->add(packet);
            end_ = std::max(end_, muxed_ + p.durationUs - p.discardNs / 1000);
        }
    }

    RecorderSettings s_;
    std::unique_ptr<VpxEncoder> video_;
    std::unique_ptr<OpusStream> audio_;
    std::unique_ptr<WebmWriter> writer_;
    std::deque<EncodedPacket> pictures_, sounds_;
    PictureRef shown_;
    int width_ = 0, height_ = 0, channels_ = 0;
    int64_t videoAt_ = -1000;
    int64_t frames_ = 0;             // of sound so far
    int64_t muxed_ = 0, end_ = 0;    // us
};

} // namespace

std::unique_ptr<CodecWork> recorderWork(const RecorderSettings& settings) { return std::make_unique<Recorder>(settings); }

} // namespace bro::video
