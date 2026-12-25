#include "video/codec_works.h"

#include "video/audio_reader.h"
#include "video/media_backend.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <deque>
#include <utility>

namespace bro::video {

namespace {

CodecOutput chunkOf(EncodedPacket&& p) {
    CodecOutput out;
    out.kind = CodecOutput::Kind::Chunk;
    out.bytes = std::move(p.bytes);
    out.timestampUs = p.timestampUs;
    out.durationUs = p.durationUs;
    out.key = p.key;
    return out;
}

class VideoEncode final : public CodecWork {
public:
    explicit VideoEncode(const VpxSettings& s) : settings_(s) {}
    bool run(CodecJob& job, const CodecSink& sink, std::string& error) override {
        if (job.kind != CodecJob::Kind::Picture || !job.picture) return true;
        if (!encoder_ && !(encoder_ = VpxEncoder::create(settings_, error))) return false;
        std::vector<EncodedPacket> packets;
        if (!encoder_->encode(*job.picture, job.timestampUs, job.durationUs, job.key, packets, error)) return false;
        for (EncodedPacket& p : packets) sink.give(chunkOf(std::move(p)));
        return true;
    }

private:
    VpxSettings settings_;
    std::unique_ptr<VpxEncoder> encoder_;
};

class AudioEncode final : public CodecWork {
public:
    explicit AudioEncode(const OpusSettings& s) : settings_(s) {}
    bool run(CodecJob& job, const CodecSink& sink, std::string& error) override {
        if (!encoder_ && !(encoder_ = OpusStream::create(settings_, error))) return false;
        std::vector<EncodedPacket> packets;
        if (job.kind == CodecJob::Kind::Sound) {
            const size_t frames = job.samples.size() / static_cast<size_t>(settings_.channels);
            if (!encoder_->put(job.samples.data(), frames, job.timestampUs, packets, error)) return false;
        } else if (job.kind == CodecJob::Kind::Flush) {
            if (!encoder_->finish(packets, error)) return false;
        }
        for (EncodedPacket& p : packets) {
            CodecOutput out = chunkOf(std::move(p));
            if (!described_) out.description = encoder_->head();
            described_ = true;
            sink.give(std::move(out));
        }
        return true;
    }

private:
    OpusSettings settings_;
    bool described_ = false;
    std::unique_ptr<OpusStream> encoder_;
};

}  // namespace

PictureRef pictureOfFrame(const VideoFrame& f) {
    auto p = std::make_shared<Picture>();
    p->width = static_cast<int>(f.width);
    p->height = static_cast<int>(f.height);
    p->format = PictureFormat::I420;
    p->colour = f.colour;
    p->bytes.resize(pictureBytes(p->format, p->width, p->height, p->colour.depth));
    PicturePlane planes[4];
    picturePlanes(p->format, p->width, p->height, planes, p->colour.depth);
    const uint8_t* from[3] = {f.y, f.u, f.v};
    const int stride[3] = {f.strideY, f.strideU, f.strideV};
    for (int i = 0; i < 3; ++i)
        for (int row = 0; row < planes[i].rows; ++row)
            std::memcpy(p->bytes.data() + planes[i].offset + static_cast<size_t>(row) * planes[i].rowBytes,
                        from[i] + static_cast<std::ptrdiff_t>(row) * stride[i], static_cast<size_t>(planes[i].rowBytes));
    return p;
}

namespace {

class VideoDecode final : public CodecWork {
public:
    explicit VideoDecode(TrackInfo track) : track_(std::move(track)) {}
    bool run(CodecJob& job, const CodecSink& sink, std::string& error) override {
        if (!decoder_ && !(decoder_ = createVideoDecoder(track_))) {
            error = "nothing here decodes this codec";
            return false;
        }
        if (job.kind == CodecJob::Kind::Chunk) {
            if (job.bytes.empty()) {
                error = "a chunk is empty";
                return false;
            }
            lengths_.push_back({job.timestampUs, job.durationUs});
            if (lengths_.size() > 256) lengths_.pop_front();
            MediaPacket packet;
            packet.codec = track_.codec;
            packet.keyframe = job.key;
            packet.pts = job.timestampUs * 1000;
            packet.duration = std::max<int64_t>(job.durationUs, 0) * 1000;
            packet.data = std::make_shared<std::vector<uint8_t>>(std::move(job.bytes));
            if (!decoder_->decode(packet)) {
                error = "a chunk could not be decoded";
                return false;
            }
            giveFrames(sink);
        } else if (job.kind == CodecJob::Kind::Flush) {
            decoder_->drain();
            giveFrames(sink);
            decoder_->flush();
            lengths_.clear();
        }
        return true;
    }

private:
    void giveFrames(const CodecSink& sink) {
        VideoFrame f;
        while (!sink.stopping() && decoder_->nextFrame(f)) {
            CodecOutput out;
            out.kind = CodecOutput::Kind::Picture;
            out.picture = pictureOfFrame(f);
            out.timestampUs = f.pts / 1000;
            out.durationUs = -1;
            const auto it = std::find_if(lengths_.begin(), lengths_.end(),
                                         [&](const auto& l) { return l.first == out.timestampUs; });
            if (it != lengths_.end()) {
                out.durationUs = it->second;
                lengths_.erase(it);
            }
            sink.give(std::move(out));
        }
    }

    TrackInfo track_;
    std::unique_ptr<VideoDecoder> decoder_;
    std::deque<std::pair<int64_t, int64_t>> lengths_;   // the chunks still inside: their times, and how long
};

class AudioDecode final : public CodecWork {
public:
    explicit AudioDecode(TrackInfo track) : track_(std::move(track)) {}
    explicit AudioDecode(std::unique_ptr<AudioDecoder> decoder) : decoder_(std::move(decoder)) {}
    bool run(CodecJob& job, const CodecSink& sink, std::string& error) override {
        if (!decoder_ && !(decoder_ = createAudioDecoder(track_))) {
            error = "nothing here decodes this codec";
            return false;
        }
        if (job.kind == CodecJob::Kind::Flush) decoder_->flush();
        if (job.kind != CodecJob::Kind::Chunk) return true;
        if (job.bytes.empty()) {
            error = "a chunk is empty";
            return false;
        }
        MediaPacket packet;
        packet.codec = track_.codec;
        packet.kind = TrackKind::Audio;
        packet.keyframe = true;
        packet.pts = job.timestampUs * 1000;
        packet.duration = std::max<int64_t>(job.durationUs, 0) * 1000;
        packet.data = std::make_shared<std::vector<uint8_t>>(std::move(job.bytes));
        AudioFrame frame;
        if (!decoder_->decode(packet, frame)) {
            error = "a chunk could not be decoded";
            return false;
        }
        if (frame.samples.empty() || !frame.channels || !frame.sampleRate) return true;
        CodecOutput out;
        out.kind = CodecOutput::Kind::Sound;
        out.rate = frame.sampleRate;
        out.channels = frame.channels;
        out.timestampUs = frame.pts / 1000;
        out.durationUs = static_cast<int64_t>(frame.samples.size() / frame.channels) * 1000000 / frame.sampleRate;
        out.samples = std::move(frame.samples);
        sink.give(std::move(out));
        return true;
    }

private:
    TrackInfo track_;
    std::unique_ptr<AudioDecoder> decoder_;
};

class FileSound final : public CodecWork {
public:
    FileSound(std::string path, std::shared_ptr<const void> keep) : path_(std::move(path)), keep_(std::move(keep)) {}

    bool run(CodecJob& job, const CodecSink& sink, std::string& error) override {
        if (job.kind != CodecJob::Kind::Sound) return true;
        if (!reader_ && !open()) {
            error = "the sound of " + path_ + " cannot be read";
            return false;
        }
        const int64_t from = job.mediaUs * kRate / 1000000;
        const auto want = static_cast<size_t>(std::clamp<int64_t>(job.durationUs * kRate / 1000000, 0, 10 * kRate));
        // A stretch that follows the last goes on from it, though rounding or
        // the element's clock put it a little off.
        if (from < at_ - kRate / 10 || from > at_ + kRate / 10) {
            reader_->seek(job.mediaUs * 1000);
            held_.clear();
            at_ = from;
        }
        const size_t channels = reader_->channels();
        while (held_.size() < want * channels && !sink.stopping()) {
            const AudioReader::Got got = reader_->read(more_);
            if (got != AudioReader::Got::Sound) break;
            held_.insert(held_.end(), more_.begin(), more_.end());
        }
        const size_t have = std::min(want, held_.size() / channels);
        if (!have) return true;

        CodecOutput out;
        out.kind = CodecOutput::Kind::Sound;
        out.rate = kRate;
        out.channels = 2;
        out.timestampUs = job.timestampUs;
        const double speed = std::abs(job.speed - 1.0) < 0.01 ? 1.0 : std::clamp(job.speed, 0.05, 20.0);
        const auto frames = static_cast<size_t>(static_cast<double>(have) / speed);
        out.samples.resize(frames * 2);
        for (size_t i = 0; i < frames; ++i) {
            const double x = static_cast<double>(i) * speed;
            const size_t a = std::min(static_cast<size_t>(x), have - 1), b = std::min(a + 1, have - 1);
            const auto f = static_cast<float>(x - static_cast<double>(a));
            for (size_t c = 0; c < 2; ++c) {
                const size_t s = std::min(c, channels - 1);
                out.samples[i * 2 + c] = held_[a * channels + s] * (1.0f - f) + held_[b * channels + s] * f;
            }
        }
        out.durationUs = static_cast<int64_t>(frames) * 1000000 / kRate;
        held_.erase(held_.begin(), held_.begin() + static_cast<std::ptrdiff_t>(have * channels));
        at_ += static_cast<int64_t>(have);
        sink.give(std::move(out));
        return true;
    }

private:
    static constexpr int64_t kRate = 48000;

    bool open() {
        for (const MediaBackend& backend : mediaBackends()) {
            if (!backend.open || !backend.makeAudioDecoder) continue;
            auto source = backend.open(path_);
            if (!source) continue;
            const std::vector<TrackInfo> tracks = source->tracks();
            for (const TrackInfo& t : tracks) {
                if (t.kind != TrackKind::Audio) continue;
                auto decoder = backend.makeAudioDecoder(t);
                if (!decoder) continue;
                reader_ = AudioReader::open(std::move(source), std::move(decoder), t, static_cast<uint32_t>(kRate), 2);
                return reader_ != nullptr;
            }
        }
        return false;
    }

    std::string path_;
    std::shared_ptr<const void> keep_;
    std::unique_ptr<AudioReader> reader_;
    std::vector<float> held_, more_;
    int64_t at_ = 0;   // where in the file held_ begins, in frames
};

} // namespace

std::unique_ptr<CodecWork> videoEncodeWork(const VpxSettings& settings) { return std::make_unique<VideoEncode>(settings); }
std::unique_ptr<CodecWork> audioEncodeWork(const OpusSettings& settings) { return std::make_unique<AudioEncode>(settings); }
std::unique_ptr<CodecWork> videoDecodeWork(TrackInfo track) { return std::make_unique<VideoDecode>(std::move(track)); }
std::unique_ptr<CodecWork> audioDecodeWork(TrackInfo track) { return std::make_unique<AudioDecode>(std::move(track)); }
std::unique_ptr<CodecWork> audioDecodeWork(std::unique_ptr<AudioDecoder> decoder) {
    return std::make_unique<AudioDecode>(std::move(decoder));
}
std::unique_ptr<CodecWork> fileSoundWork(std::string path, std::shared_ptr<const void> keep) {
    return std::make_unique<FileSound>(std::move(path), std::move(keep));
}

} // namespace bro::video
