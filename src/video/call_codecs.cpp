#include "video/call_codecs.h"

#include "video/codec_works.h"
#include "video/video_decoder.h"

#include <opus/opus.h>

#include <algorithm>
#include <cmath>
#include <string>
#include <utility>

namespace bro::video {

namespace {

class CallVideo final : public CodecWork {
public:
    CallVideo(bool vp8, double scaleDown, CallSending out)
        : vp8_(vp8), scale_(std::isfinite(scaleDown) ? std::max(scaleDown, 1.0) : 1.0), out_(std::move(out)) {}

    bool run(CodecJob& job, const CodecSink&, std::string& error) override {
        if (job.kind != CodecJob::Kind::Picture || !job.picture || !out_.ready()) return true;
        const int64_t apart = job.timestampUs - last_;
        if (last_ && apart > 0) usual_ += (static_cast<double>(std::min<int64_t>(apart, 1'000'000)) - usual_) * 0.1;
        last_ = job.timestampUs;

        const int kbps = std::max(out_.kbps(), 30);
        chooseSize(*job.picture, kbps, job.timestampUs);
        const double by = scale_ * kSmaller[step_];
        const int width = std::max(2, static_cast<int>(std::lround(job.picture->width / by)) & ~1);
        const int height = std::max(2, static_cast<int>(std::lround(job.picture->height / by)) & ~1);
        if (!encoder_ || width != width_ || height != height_) {
            VpxSettings s;
            s.vp8 = vp8_;
            s.width = width_ = width;
            s.height = height_ = height;
            s.fps = 1e6 / usual_;
            s.bitrateKbps = kbps_ = kbps;
            s.constantRate = true;
            encoder_ = VpxEncoder::create(s, error);
            if (!encoder_) return false;
        } else if (std::abs(kbps - kbps_) * 20 > kbps_) {
            encoder_->setBitrate(kbps_ = kbps);
        }
        std::vector<EncodedPacket> packets;
        if (!encoder_->encode(*job.picture, job.timestampUs, static_cast<int64_t>(usual_), out_.wantsKey(), packets, error))
            return false;
        for (EncodedPacket& p : packets) out_.packet(std::move(p));
        return true;
    }

private:
    static constexpr double kSmaller[] = {1.0, 1.5, 2.0, 3.0, 4.0};
    static constexpr int kLast = 4;
    static constexpr double kPoor = 0.02, kGood = 0.045;   // bits for a pixel of a picture

    // Few bits show better in fewer pixels. Up again only after some seconds,
    // for each change of size costs a key picture.
    void chooseSize(const Picture& p, int kbps, int64_t now) {
        const double pixels = static_cast<double>(p.width) * p.height / (scale_ * scale_);
        if (pixels < 1) return;
        const double each = kbps * 1000.0 * usual_ / 1e6 / pixels;
        const auto bitsAt = [&](int step) { return each * kSmaller[step] * kSmaller[step]; };
        while (step_ < kLast && bitsAt(step_) < kPoor && pixels / (kSmaller[step_] * kSmaller[step_]) > 40'000) {
            ++step_;
            changed_ = now;
        }
        if (step_ > 0 && bitsAt(step_ - 1) > kGood && now - changed_ > 5'000'000) {
            --step_;
            changed_ = now;
        }
    }

    bool vp8_;
    double scale_;
    CallSending out_;
    std::unique_ptr<VpxEncoder> encoder_;
    int width_ = 0, height_ = 0, kbps_ = 0, step_ = 0;
    int64_t last_ = 0, changed_ = 0;
    double usual_ = 33'333;   // from one picture to the next
};

class CallSoundEncode final : public CodecWork {
public:
    CallSoundEncode(int bitrate, CallSending out) : bitrate_(bitrate), out_(std::move(out)) {}

    bool run(CodecJob& job, const CodecSink&, std::string& error) override {
        if (job.kind != CodecJob::Kind::Sound || !job.channels || !job.rate) return true;
        if (!encoder_ || rate_ != job.rate || channels_ != job.channels) {
            rate_ = job.rate;
            channels_ = job.channels;
            encoder_ = OpusStream::create(static_cast<int>(rate_), static_cast<int>(channels_), bitrate_, error);
            if (!encoder_) return false;
        }
        std::vector<EncodedPacket> packets;
        if (!encoder_->put(job.samples.data(), job.samples.size() / channels_, job.timestampUs, packets, error)) return false;
        if (!out_.ready()) return true;
        for (EncodedPacket& p : packets) out_.packet(std::move(p));
        return true;
    }

private:
    int bitrate_;
    CallSending out_;
    uint32_t rate_ = 0, channels_ = 0;
    std::unique_ptr<OpusStream> encoder_;
};

class CallPictures final : public CodecWork {
public:
    CallPictures(Codec codec, std::function<void(PictureRef, int64_t)> picture, std::function<void()> lost)
        : codec_(codec), picture_(std::move(picture)), lost_(std::move(lost)) {}

    bool run(CodecJob& job, const CodecSink& sink, std::string& error) override {
        if (job.kind != CodecJob::Kind::Chunk || (astray_ && !job.key)) return true;
        if (!decoder_ && !(decoder_ = createVpxDecoder(codec_, true))) {
            error = "nothing here decodes this codec";
            return false;
        }
        MediaPacket packet;
        packet.codec = codec_;
        packet.keyframe = job.key;
        packet.pts = job.timestampUs * 1000;
        packet.data = std::make_shared<std::vector<uint8_t>>(std::move(job.bytes));
        astray_ = !decoder_->decode(packet) || decoder_->needsKeyframe();
        VideoFrame f;
        while (!sink.stopping() && decoder_->nextFrame(f))
            if (!astray_) picture_(pictureOfFrame(f), f.pts / 1000);
        if (astray_) {
            decoder_.reset();
            lost_();
        }
        return true;
    }

private:
    Codec codec_;
    std::function<void(PictureRef, int64_t)> picture_;
    std::function<void()> lost_;
    std::unique_ptr<VideoDecoder> decoder_;
    bool astray_ = false;
};

class Sound final : public CallSound {
public:
    ~Sound() override {
        if (dec_) opus_decoder_destroy(dec_);
    }
    bool begin() {
        int e = 0;
        dec_ = opus_decoder_create(kRate, 2, &e);
        return dec_ && e == OPUS_OK;
    }
    const std::vector<float>& decode(const uint8_t* packet, size_t size) override {
        return run(size ? packet : nullptr, size, kRate * 120 / 1000);
    }
    const std::vector<float>& conceal() override { return run(nullptr, 0, last_); }

private:
    const std::vector<float>& run(const uint8_t* packet, size_t size, int most) {
        if (!packet) most = last_;
        samples_.resize(static_cast<size_t>(most) * 2);
        const int n = opus_decode_float(dec_, packet, static_cast<opus_int32>(size), samples_.data(), most, 0);
        samples_.resize(static_cast<size_t>(std::max(n, 0)) * 2);
        if (n > 0) last_ = n;
        return samples_;
    }

    OpusDecoder* dec_ = nullptr;
    int last_ = kRate / 50;
    std::vector<float> samples_;
};

} // namespace

std::unique_ptr<CodecWork> callVideoWork(bool vp8, double scaleDown, CallSending out) {
    return std::make_unique<CallVideo>(vp8, scaleDown, std::move(out));
}

std::unique_ptr<CodecWork> callSoundWork(int bitrate, CallSending out) {
    return std::make_unique<CallSoundEncode>(bitrate, std::move(out));
}

std::unique_ptr<CodecWork> callPicturesWork(Codec codec, std::function<void(PictureRef, int64_t)> picture,
                                            std::function<void()> lost) {
    return std::make_unique<CallPictures>(codec, std::move(picture), std::move(lost));
}

std::unique_ptr<CallSound> CallSound::create() {
    auto s = std::make_unique<Sound>();
    if (!s->begin()) return nullptr;
    return s;
}

} // namespace bro::video
