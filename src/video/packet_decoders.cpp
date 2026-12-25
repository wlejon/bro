#include "video/packet_decoders.h"

#include "dr_flac.h"
#include "dr_mp3.h"

#include <cstddef>
#include <utility>
#include <vector>

namespace bro::video {

namespace {

float ulaw(uint8_t code) {
    const int v = ~code & 0xff;
    const int magnitude = ((((v & 0x0f) << 3) + 0x84) << ((v >> 4) & 7)) - 0x84;
    return static_cast<float>(v & 0x80 ? -magnitude : magnitude) / 32768.0f;
}

float alaw(uint8_t code) {
    const int v = code ^ 0x55;
    const int exponent = (v >> 4) & 7;
    int magnitude = ((v & 0x0f) << 4) + 8;
    if (exponent) magnitude = (magnitude + 0x100) << (exponent - 1);
    return static_cast<float>(v & 0x80 ? magnitude : -magnitude) / 32768.0f;
}

class G711 final : public AudioDecoder {
public:
    G711(bool a, uint32_t rate, uint32_t channels) : rate_(rate), channels_(channels) {
        for (int i = 0; i < 256; ++i) table_[i] = a ? alaw(static_cast<uint8_t>(i)) : ulaw(static_cast<uint8_t>(i));
    }
    bool decode(const MediaPacket& packet, AudioFrame& out) override {
        if (!packet.data || !channels_) return false;
        out.sampleRate = rate_;
        out.channels = channels_;
        out.pts = packet.pts;
        const std::vector<uint8_t>& from = *packet.data;
        out.samples.resize(from.size() / channels_ * channels_);
        for (size_t i = 0; i < out.samples.size(); ++i) out.samples[i] = table_[from[i]];
        return true;
    }

private:
    uint32_t rate_, channels_;
    float table_[256] = {};
};

class Adts final : public AudioDecoder {
public:
    bool decode(const MediaPacket& packet, AudioFrame& out) override {
        if (!packet.data) return false;
        const std::vector<uint8_t>& b = *packet.data;
        if (b.size() < 7 || b[0] != 0xff || (b[1] & 0xf6) != 0xf0) return false;
        const size_t header = b[1] & 1 ? 7 : 9;
        const size_t length = static_cast<size_t>(b[3] & 3) << 11 | static_cast<size_t>(b[4]) << 3 | b[5] >> 5;
        if (length <= header || length > b.size() || (b[6] & 3)) return false;   // (one block of sound in each)
        const int object = (b[2] >> 6) + 1, rate = (b[2] >> 2) & 15, channels = (b[2] & 1) << 2 | b[3] >> 6;
        const std::vector<uint8_t> config = {static_cast<uint8_t>(object << 3 | rate >> 1),
                                             static_cast<uint8_t>((rate & 1) << 7 | channels << 3)};
        if (!decoder_ || config != config_) {
            decoder_ = createAacDecoder(config);
            config_ = config;
        }
        if (!decoder_) return false;
        MediaPacket raw = packet;
        raw.data = std::make_shared<std::vector<uint8_t>>(b.begin() + static_cast<std::ptrdiff_t>(header),
                                                          b.begin() + static_cast<std::ptrdiff_t>(length));
        return decoder_->decode(raw, out);
    }
    void flush() override {
        if (decoder_) decoder_->flush();
    }

private:
    std::unique_ptr<AudioDecoder> decoder_;
    std::vector<uint8_t> config_;
};

class Mp3 final : public AudioDecoder {
public:
    Mp3() { drmp3dec_init(&decoder_); }
    bool decode(const MediaPacket& packet, AudioFrame& out) override {
        if (!packet.data) return false;
        drmp3_int16 samples[DRMP3_MAX_SAMPLES_PER_FRAME] = {};
        drmp3dec_frame_info info = {};
        int frames = drmp3dec_decode_frame(&decoder_, packet.data->data(), static_cast<int>(packet.data->size()), samples, &info);
        if (!info.channels || !info.sample_rate) return false;   // (there is no frame in it)
        if (!frames) frames = info.layer == 1 ? 384 : info.layer == 3 && info.sample_rate < 32000 ? 576 : 1152;
        out.sampleRate = static_cast<uint32_t>(info.sample_rate);
        out.channels = static_cast<uint32_t>(info.channels);
        out.pts = packet.pts;
        out.samples.resize(static_cast<size_t>(frames) * out.channels);
        for (size_t i = 0; i < out.samples.size(); ++i) out.samples[i] = static_cast<float>(samples[i]) / 32768.0f;
        return true;
    }
    void flush() override { drmp3dec_init(&decoder_); }

private:
    drmp3dec decoder_ = {};
};

/// Each frame of FLAC stands alone: a packet behind the file's beginning is a file.
class Flac final : public AudioDecoder {
public:
    explicit Flac(std::vector<uint8_t> head) : head_(std::move(head)) {}
    bool decode(const MediaPacket& packet, AudioFrame& out) override {
        if (!packet.data) return false;
        std::vector<uint8_t> file = head_;
        file.insert(file.end(), packet.data->begin(), packet.data->end());
        const std::unique_ptr<drflac, void (*)(drflac*)> flac(drflac_open_memory(file.data(), file.size(), nullptr), drflac_close);
        if (!flac || !flac->channels) return false;
        out.sampleRate = flac->sampleRate;
        out.channels = flac->channels;
        out.pts = packet.pts;
        out.samples.clear();
        constexpr size_t kEach = 4096;
        for (size_t have = 0;;) {
            out.samples.resize((have + kEach) * out.channels);
            const auto got = static_cast<size_t>(drflac_read_pcm_frames_f32(flac.get(), kEach, out.samples.data() + have * out.channels));
            have += got;
            if (got == kEach) continue;
            out.samples.resize(have * out.channels);
            return have > 0;
        }
    }

private:
    std::vector<uint8_t> head_;
};

} // namespace

std::unique_ptr<AudioDecoder> createMp3Decoder() { return std::make_unique<Mp3>(); }

std::unique_ptr<AudioDecoder> createFlacDecoder(const std::vector<uint8_t>& d) {
    constexpr size_t kInfo = 34, kHead = 8 + kInfo;
    if (d.size() < kHead || d[0] != 'f' || d[1] != 'L' || d[2] != 'a' || d[3] != 'C' || (d[4] & 0x7f) != 0 || d[5] || d[6] || d[7] != kInfo)
        return nullptr;
    std::vector<uint8_t> head(d.begin(), d.begin() + static_cast<std::ptrdiff_t>(kHead));
    head[4] = 0x80;       // no other block follows
    head[21] &= 0xf0;     // nor does it say how long the whole is
    for (size_t i = 22; i < kHead; ++i) head[i] = 0;
    return std::make_unique<Flac>(std::move(head));
}

std::unique_ptr<AudioDecoder> createG711Decoder(bool alaw, uint32_t sampleRate, uint32_t channels) {
    return std::make_unique<G711>(alaw, sampleRate, channels);
}

std::unique_ptr<AudioDecoder> createAdtsDecoder() { return std::make_unique<Adts>(); }

} // namespace bro::video
