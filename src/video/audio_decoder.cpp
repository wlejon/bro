#include "video/audio_decoder.h"

#include "video/media_source.h"

#include "broaudio/codec/aac_decoder.h"
#include "util/log.h"

#include <opus/opus.h>

#include <bit>

namespace bro::video {

namespace {

class OpusAudioDecoder final : public AudioDecoder {
public:
    OpusAudioDecoder(uint32_t sampleRate, uint32_t channels)
        : sampleRate_(sampleRate), channels_(channels) {}

    ~OpusAudioDecoder() override {
        if (dec_) opus_decoder_destroy(dec_);
    }

    bool init() {
        if (sampleRate_ == 0 || sampleRate_ > 384000 || channels_ == 0 || channels_ > 8) {
            return false;
        }
        int err = 0;
        dec_ = opus_decoder_create(static_cast<opus_int32>(sampleRate_),
                                   static_cast<int>(channels_), &err);
        return err == OPUS_OK && dec_ != nullptr;
    }

    bool decode(const MediaPacket& pkt, AudioFrame& out) override {
        if (!dec_ && !init()) return false;
        if (!pkt.data || pkt.data->empty()) return false;

        // Opus packets are at most 120 ms; at 48 kHz that's 5760 samples per
        // channel. Allocate the max to avoid a second decode attempt.
        constexpr int kMaxFramesPerChannel = 5760;
        out.samples.resize(static_cast<size_t>(kMaxFramesPerChannel) * channels_);

        const int decoded = opus_decode_float(
            dec_,
            pkt.data->data(),
            static_cast<opus_int32>(pkt.data->size()),
            out.samples.data(),
            kMaxFramesPerChannel,
            /*decode_fec=*/0);
        if (decoded < 0) {
            out.samples.clear();
            return false;
        }

        out.samples.resize(static_cast<size_t>(decoded) * channels_);
        out.sampleRate = sampleRate_;
        out.channels = channels_;
        out.pts = pkt.pts;
        return true;
    }

private:
    uint32_t sampleRate_;
    uint32_t channels_;
    OpusDecoder* dec_ = nullptr;
};

class AacAudioDecoder final : public AudioDecoder {
public:
    explicit AacAudioDecoder(std::unique_ptr<broaudio::AacDecoder> dec) : dec_(std::move(dec)) {}

    bool decode(const MediaPacket& pkt, AudioFrame& out) override {
        out.samples.clear();
        if (!pkt.data || !dec_->decode(pkt.data->data(), pkt.data->size(), out.samples)) return false;
        out.sampleRate = static_cast<uint32_t>(dec_->sampleRate());
        out.channels = static_cast<uint32_t>(dec_->channels());
        out.pts = pkt.pts;
        return true;
    }

    void flush() override { dec_->reset(); }

private:
    std::unique_ptr<broaudio::AacDecoder> dec_;
};

class PcmDecoder final : public AudioDecoder {
public:
    PcmDecoder(PcmFormat format, uint32_t sampleRate, uint32_t channels)
        : format_(format), sampleRate_(sampleRate), channels_(channels) {}

    bool decode(const MediaPacket& pkt, AudioFrame& out) override {
        if (!pkt.data) return false;
        const size_t each = format_.bits / 8u, n = pkt.data->size() / (each * channels_) * channels_;
        out.sampleRate = sampleRate_;
        out.channels = channels_;
        out.pts = pkt.pts;
        out.samples.resize(n);
        const uint8_t* p = pkt.data->data();
        for (size_t i = 0; i < n; ++i, p += each) {
            uint64_t v = 0;   // its bytes, the first of them highest
            for (size_t b = 0; b < each; ++b) v = v << 8 | p[format_.bigEndian ? b : each - 1 - b];
            if (format_.floats) {
                out.samples[i] = each == 4 ? std::bit_cast<float>(static_cast<uint32_t>(v))
                                           : static_cast<float>(std::bit_cast<double>(v));
            } else {
                uint32_t top = static_cast<uint32_t>(v << (32 - format_.bits));
                if (format_.offset) top ^= 0x80000000u;
                out.samples[i] = static_cast<float>(static_cast<int32_t>(top)) * (1.0f / 2147483648.0f);
            }
        }
        return n > 0;
    }

private:
    PcmFormat format_;
    uint32_t sampleRate_, channels_;
};

} // namespace

std::unique_ptr<AudioDecoder> createOpusDecoder(uint32_t sampleRate, uint32_t channels) {
    return std::make_unique<OpusAudioDecoder>(sampleRate, channels);
}

std::unique_ptr<AudioDecoder> createAacDecoder(const std::vector<uint8_t>& config) {
    std::string error;
    auto dec = broaudio::AacDecoder::create(config.data(), config.size(), &error);
    if (!dec) {
        LOG_WARN("video: the sound is not decoded: %s", error.c_str());
        return nullptr;
    }
    return std::make_unique<AacAudioDecoder>(std::move(dec));
}

bool isPlayableAac(std::string_view codec) {
    // MPEG-4's object types 2, 5 and 29, and MPEG-2's low complexity profile.
    for (const std::string_view known : {"mp4a.40.2", "mp4a.40.02", "mp4a.40.5", "mp4a.40.05", "mp4a.40.29", "mp4a.67", "aac"})
        if (codec == known) return true;
    return false;
}

std::unique_ptr<AudioDecoder> createAudioDecoder(const TrackInfo& track) {
    switch (track.codec) {
        case Codec::Opus: return createOpusDecoder(track.sampleRate, track.channels);
        case Codec::AAC: return createAacDecoder(track.codecPrivate);
        case Codec::PCM: {
            const PcmFormat format = PcmFormat::from(track.codecPrivate);
            if (!format.valid() || track.channels == 0) return nullptr;
            return std::make_unique<PcmDecoder>(format, track.sampleRate, track.channels);
        }
        default: return nullptr;
    }
}

} // namespace bro::video
