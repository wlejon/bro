#include "video/call_codecs.h"

#include "video/codec_works.h"
#include "video/video_decoder.h"

#include <opus/opus.h>

#include <algorithm>
#include <string>
#include <utility>

namespace bro::video {

namespace {

std::unique_ptr<VideoDecoder> callDecoder(Codec codec) {
    if (codec == Codec::VP8 || codec == Codec::VP9) return createVpxDecoder(codec, true);
    if (codec == Codec::AV1) return createCallAv1Decoder();
    TrackInfo track;
    track.codec = codec;
    return createVideoDecoder(track);
}

class CallPictures final : public CodecWork {
public:
    CallPictures(Codec codec, std::function<void(PictureRef, int64_t)> picture, std::function<void()> lost)
        : codec_(codec), picture_(std::move(picture)), lost_(std::move(lost)) {}

    bool run(CodecJob& job, const CodecSink& sink, std::string& error) override {
        if (job.kind != CodecJob::Kind::Chunk || (astray_ && !job.key)) return true;
        if (!decoder_ && !(decoder_ = callDecoder(codec_))) {
            error = "nothing here decodes this codec";
            return false;
        }
        MediaPacket packet;
        packet.codec = codec_;
        packet.keyframe = job.key;
        packet.pts = job.timestampUs * 1000;
        packet.data = std::make_shared<std::vector<uint8_t>>(std::move(job.bytes));
        astray_ = !decoder_->decode(packet) || decoder_->needsKeyframe();
        // In a call pictures come in the order they are shown in: none is
        // held back until a later one says so.
        if (codec_ == Codec::H264) decoder_->drain();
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
    const std::vector<float>& recover(const uint8_t* next, size_t size) override { return run(next, size, last_, true); }

private:
    const std::vector<float>& run(const uint8_t* packet, size_t size, int most, bool before = false) {
        if (!packet) most = last_;
        samples_.resize(static_cast<size_t>(most) * 2);
        const int n = opus_decode_float(dec_, packet, static_cast<opus_int32>(size), samples_.data(), most, before ? 1 : 0);
        samples_.resize(static_cast<size_t>(std::max(n, 0)) * 2);
        if (n > 0) last_ = n;
        return samples_;
    }

    OpusDecoder* dec_ = nullptr;
    int last_ = kRate / 50;
    std::vector<float> samples_;
};

} // namespace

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
