// What a peer connection encodes and decodes: between the network's thread and
// the codecs' (video/call_codecs.h).

#include "bronze_host/host_rtc.h"

#include "layout/live_sound.h"
#include "net/rtc/transport/jitter_buffer.h"
#include "video/call_codecs.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace bro::bronze_host {

using net::Micros;
using namespace net::rtc;

namespace {
constexpr Micros kNoWake = std::numeric_limits<Micros>::max();
constexpr size_t kMostCollected = 48000 * 2;   // samples: a second
constexpr uint64_t kMostBehind = 45;           // frames the decoder has not come to
}  // namespace

// --- Sound received ---

struct RtcSoundReceiver::Decoding {
    AudioJitterBuffer buffer;
    std::unique_ptr<video::CallSound> decoder = video::CallSound::create();
    uint64_t samples = 0, concealed = 0;
    double energy = 0, seconds = 0, level = 0;
    std::vector<std::shared_ptr<layout::LiveSound>> to;   // while one packet is given
};

RtcSoundReceiver::RtcSoundReceiver() : decoding_(std::make_unique<Decoding>()) {}
RtcSoundReceiver::~RtcSoundReceiver() = default;

void RtcSoundReceiver::packet(const RtpCodec& codec, const RtpPacket& packet, Micros now) {
    if (!codec.isNamed("opus") || packet.payload.empty()) return;
    heard_.fetch_add(1, std::memory_order_relaxed);
    decoding_->buffer.insert(packet.sequence, packet.timestamp, packet.payload, now);
}

void RtcSoundReceiver::tick(Micros now) {
    Decoding& d = *decoding_;
    while (auto next = d.buffer.next(now)) {
        if (!d.decoder) continue;
        const bool here = next->kind == AudioJitterBuffer::Output::Kind::Packet;
        const std::vector<float>& s = here ? d.decoder->decode(next->payload.data(), next->payload.size()) : d.decoder->conceal();
        if (s.empty()) continue;
        const size_t frames = s.size() / 2;
        d.samples += frames;
        if (!here) d.concealed += frames;
        double sum = 0, most = 0;
        for (const float v : s) {
            sum += static_cast<double>(v) * v;
            most = std::max(most, std::fabs(static_cast<double>(v)));
        }
        const double length = static_cast<double>(frames) / video::CallSound::kRate;
        d.energy += sum / static_cast<double>(s.size()) * length;
        d.seconds += length;
        d.level = std::min(most, 1.0);

        {
            const std::lock_guard<std::mutex> lock(mutex_);
            for (const auto& weak : sounds_)
                if (auto sound = weak.lock()) d.to.push_back(std::move(sound));
            if (collecting_ && samples_.size() < kMostCollected) samples_.insert(samples_.end(), s.begin(), s.end());
        }
        for (const auto& sound : d.to) sound->put(s.data(), frames, 2, video::CallSound::kRate);
        d.to.clear();
    }
}

Micros RtcSoundReceiver::wake() const { return decoding_->buffer.wake(); }

void RtcSoundReceiver::stats(StatRow& row) const {
    const Decoding& d = *decoding_;
    const JitterStats& j = d.buffer.stats();
    row.add("totalSamplesReceived", static_cast<double>(d.samples));
    row.add("concealedSamples", static_cast<double>(d.concealed));
    row.add("packetsDiscarded", static_cast<double>(j.late));
    row.add("jitterBufferTargetDelay", static_cast<double>(j.delay) / 1e6 * static_cast<double>(d.samples));
    row.add("jitterBufferEmittedCount", static_cast<double>(d.samples));
    row.add("audioLevel", d.level);
    row.add("totalAudioEnergy", d.energy);
    row.add("totalSamplesDuration", d.seconds);
}

void RtcSoundReceiver::attach(const std::shared_ptr<layout::LiveSound>& sound) {
    const std::lock_guard<std::mutex> lock(mutex_);
    std::erase_if(sounds_, [](const auto& w) { return w.expired(); });
    sounds_.push_back(sound);
}

void RtcSoundReceiver::detach(const layout::LiveSound* sound) {
    const std::lock_guard<std::mutex> lock(mutex_);
    std::erase_if(sounds_, [sound](const auto& w) {
        const auto s = w.lock();
        return !s || s.get() == sound;
    });
}

void RtcSoundReceiver::collect(bool on) {
    const std::lock_guard<std::mutex> lock(mutex_);
    if (on != collecting_) samples_.clear();
    collecting_ = on;
}

std::vector<float> RtcSoundReceiver::collected() {
    const std::lock_guard<std::mutex> lock(mutex_);
    return std::exchange(samples_, {});
}

// --- Pictures received ---

struct RtcPictureReceiver::Shown {
    explicit Shown(std::function<void()> w) : wake(std::move(w)) {}
    std::mutex mutex;
    video::PictureRef picture;
    bool fresh = false;
    uint64_t decoded = 0;
    std::atomic<bool> lost{false};   // the decoder needs a whole picture
    std::function<void()> wake;
};

RtcPictureReceiver::RtcPictureReceiver(std::function<void()> wake) : shown_(std::make_shared<Shown>(std::move(wake))) {}
RtcPictureReceiver::~RtcPictureReceiver() = default;

void RtcPictureReceiver::packet(const RtpCodec& codec, const RtpPacket& packet, Micros now) {
    const bool vp9 = codec.isNamed("VP9");
    if (!vp9 && !codec.isNamed("VP8")) return;
    heard_.fetch_add(1, std::memory_order_relaxed);
    const VideoPayload kind = vp9 ? VideoPayload::Vp9 : VideoPayload::Vp8;
    if (kind_ != kind) {
        kind_ = kind;
        assembler_ = std::make_unique<FrameAssembler>(kind);
        decoder_ = std::make_unique<video::CodecSession>(video::callPicturesWork(
            vp9 ? video::Codec::VP9 : video::Codec::VP8,
            [shown = shown_](video::PictureRef picture, int64_t) {
                {
                    const std::lock_guard<std::mutex> lock(shown->mutex);
                    shown->picture = std::move(picture);
                    shown->fresh = true;
                    ++shown->decoded;
                }
                if (shown->wake) shown->wake();
            },
            [shown = shown_] { shown->lost = true; }));
        given_ = done_ = 0;
    }
    assembler_->insert(packet, now);
}

void RtcPictureReceiver::tick(Micros now) {
    if (!assembler_) return;
    done_ += decoder_->take().size();   // one for each job
    if (shown_->lost.exchange(false)) assembler_->lost();
    while (auto frame = assembler_->next(now)) {
        if (given_ - done_ > kMostBehind) {
            // The machine cannot keep up: on from the next whole picture.
            assembler_->lost();
            break;
        }
        video::CodecJob job;
        job.kind = video::CodecJob::Kind::Chunk;
        job.bytes = std::move(frame->bytes);
        job.timestampUs = static_cast<int64_t>(frame->timestamp) * 100 / 9;
        job.key = frame->key;
        decoder_->post(std::move(job));
        ++given_;
    }
}

Micros RtcPictureReceiver::wake() const { return assembler_ ? assembler_->wake() : kNoWake; }

bool RtcPictureReceiver::wantsKeyFrame(Micros now) { return assembler_ && assembler_->wantsKeyFrame(now); }

void RtcPictureReceiver::stats(StatRow& row) const {
    const std::lock_guard<std::mutex> lock(shown_->mutex);
    row.add("framesDecoded", static_cast<double>(shown_->decoded));
    row.add("framesReceived", static_cast<double>(given_));
    row.add("framesDropped", assembler_ ? static_cast<double>(assembler_->dropped()) : 0.0);
    if (!shown_->picture) return;
    row.add("frameWidth", shown_->picture->width);
    row.add("frameHeight", shown_->picture->height);
}

video::PictureRef RtcPictureReceiver::picture(bool again) {
    const std::lock_guard<std::mutex> lock(shown_->mutex);
    if (!std::exchange(shown_->fresh, false) && !again) return nullptr;
    return shown_->picture;
}

// --- Sent ---

RtcSending::RtcSending(std::shared_ptr<MediaSender> out, const std::string& codec, int bitrate, double scaleDown)
    : out_(std::move(out)) {
    const std::shared_ptr<SendAdvice> advice = out_->advice;
    const bool sound = codec == "opus";
    video::CallSending sending;
    sending.ready = [advice] { return advice->ready.load(); };
    sending.wantsKey = [advice] { return advice->keyFrame.exchange(false); };
    sending.kbps = [advice] { return std::min(advice->kbps.load(), advice->mostKbps.load()); };
    sending.packet = [out = out_, codec](video::EncodedPacket&& p) {
        out->send({codec, std::move(p.bytes), p.timestampUs, p.key});
    };
    if (sound) {
        encoder_ = std::make_unique<video::CodecSession>(video::callSoundWork(bitrate, std::move(sending)));
        return;
    }
    advice->mostKbps = bitrate > 0 ? std::max(bitrate / 1000, 30) : 2500;
    advice->keyFrame = true;
    encoder_ = std::make_unique<video::CodecSession>(video::callVideoWork(codec == "VP8", scaleDown, std::move(sending)));
}

RtcSending::~RtcSending() = default;

void RtcSending::picture(video::PictureRef picture, int64_t timestampUs) {
    last_ = std::move(picture);
    // An encoder that cannot keep up gets fewer, not older ones.
    ahead_ -= encoder_->take().size();   // one for each job
    if (ahead_ > 2 || timestampUs <= at_) return;
    ++ahead_;
    at_ = timestampUs;
    video::CodecJob job;
    job.kind = video::CodecJob::Kind::Picture;
    job.picture = last_;
    job.timestampUs = timestampUs;
    encoder_->post(std::move(job));
}

void RtcSending::sound(std::vector<float> samples, int64_t timestampUs, uint32_t rate, uint32_t channels) {
    encoder_->take();
    if (encoder_->busy()) return;
    video::CodecJob job;
    job.kind = video::CodecJob::Kind::Sound;
    job.samples = std::move(samples);
    job.timestampUs = timestampUs;
    job.rate = rate;
    job.channels = channels;
    encoder_->post(std::move(job));
}

void RtcSending::tick(int64_t nowUs) {
    if (!last_ || !out_->advice->ready) return;
    const int64_t since = nowUs - at_;
    if (since > 1'000'000 || (since > 200'000 && out_->advice->keyFrame)) picture(last_, nowUs);
}

}  // namespace bro::bronze_host
