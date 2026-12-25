// The decoders of a peer connection: sound through broaudio's playout, which
// closes the gaps, and pictures through a FrameBuffer, which waits for them.

#include "bronze_host/host_rtc_codecs.h"

#include "broaudio/voice_playout.h"
#include "layout/live_sound.h"
#include "video/call_codecs.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <tuple>
#include <utility>

namespace bro::bronze_host {

using net::Micros;
using namespace net::rtc;

namespace {

constexpr Micros kNoWake = std::numeric_limits<Micros>::max();
constexpr size_t kMostCollected = 48000 * 2;   // samples: a second
constexpr uint64_t kMostBehind = 45;           // pictures the decoder has not come to

video::Codec decoderOf(VideoPayload kind) {
    switch (kind) {
        case VideoPayload::Vp8: break;
        case VideoPayload::Vp9: return video::Codec::VP9;
        case VideoPayload::H264: return video::Codec::H264;
        case VideoPayload::Av1: return video::Codec::AV1;
    }
    return video::Codec::VP8;
}

class OpusPackets final : public broaudio::PacketDecoder {
public:
    int decode(const uint8_t* packet, size_t size, float* out) override { return sound_ ? copy(sound_->decode(packet, size), out) : 0; }
    int recover(const uint8_t* next, size_t size, int, float* out) override { return sound_ ? copy(sound_->recover(next, size), out) : 0; }
    int conceal(int, float* out) override { return sound_ ? copy(sound_->conceal(), out) : 0; }

private:
    static int copy(const std::vector<float>& s, float* out) {
        const size_t n = std::min(s.size(), size_t{kMostFrames} * 2);
        std::copy_n(s.data(), n, out);
        return static_cast<int>(n / 2);
    }
    std::unique_ptr<video::CallSound> sound_ = video::CallSound::create();
};

constexpr Micros kStepUs = 10'000;
constexpr Micros kStoodStill = 500'000;
constexpr int kSilentSteps = 200;   // given after the last sound: a pause is no new beginning to who plays it

}  // namespace

// --- Both ---

constexpr size_t kMostSources = 32;
constexpr Micros kSourceLasts = 10'000'000;
constexpr double kMostExtra = 0.8;   // seconds, VoicePlayout's

void RtcReceiver::note(const RtpPacket& packet, Micros now) {
    const auto put = [&](std::vector<From>& all, uint32_t source) {
        std::erase_if(all, [&](const From& f) { return f.source == source || now - f.at > kSourceLasts; });
        if (all.size() >= kMostSources) all.pop_back();
        all.insert(all.begin(), {source, packet.timestamp, now});
    };
    const std::lock_guard<std::mutex> lock(fromMutex_);
    put(from_[0], packet.ssrc);
    for (const uint32_t source : packet.csrcs) put(from_[1], source);
}

std::vector<RtcReceiver::From> RtcReceiver::sources(bool contributing) const {
    const std::lock_guard<std::mutex> lock(fromMutex_);
    return from_[contributing ? 1 : 0];
}

void RtcReceiver::setTap(std::shared_ptr<FrameTap> tap, bool video, std::function<void()> wakeNetwork) {
    std::shared_ptr<Back> back = tap ? std::make_shared<Back>() : nullptr;
    std::shared_ptr<FrameTap> before;
    {
        const std::lock_guard<std::mutex> lock(tapMutex_);
        before = std::exchange(tap_, tap);
        back_ = back;
    }
    if (before) before->detach();
    if (tap) {
        const auto write = [back, wakeNetwork](TappedFrame f) {
            {
                const std::lock_guard<std::mutex> lock(back->mutex);
                back->frames.push_back(std::move(f));
            }
            wakeNetwork();
        };
        const auto askKey = [back, wakeNetwork](const std::optional<std::string>&) -> std::optional<uint8_t> {
            back->keyAsked = true;
            wakeNetwork();
            return uint8_t{0};
        };
        tap->attach(FrameTap::Side::Receiver, video, write, askKey);
    }
    tapChanged_ = true;
}

std::shared_ptr<FrameTap> RtcReceiver::tap() const {
    const std::lock_guard<std::mutex> lock(tapMutex_);
    return tap_;
}

std::vector<TappedFrame> RtcReceiver::back() {
    std::shared_ptr<Back> from;
    {
        const std::lock_guard<std::mutex> lock(tapMutex_);
        from = back_;
    }
    if (!from) return {};
    const std::lock_guard<std::mutex> lock(from->mutex);
    return std::exchange(from->frames, {});
}

bool RtcReceiver::keyAsked() {
    const std::lock_guard<std::mutex> lock(tapMutex_);
    return back_ && back_->keyAsked.exchange(false);
}

// --- Sound ---

struct RtcSoundReceiver::Decoding {
    double asked = 0, extra = 0;   // seconds: waitLonger()'s, and what the playout was told
    OpusPackets decoder;
    broaudio::VoicePlayout playout{decoder};
    std::array<float, broaudio::VoicePlayout::kStep * 2> step;
    Micros next = 0;          // when it is pulled again
    int silent = kSilentSteps;
    double waited = 0, wanted = 0;   // seconds, over all samples
    double energy = 0, seconds = 0, level = 0;
    std::vector<std::shared_ptr<layout::LiveSound>> to;   // while one packet is given
};

RtcSoundReceiver::RtcSoundReceiver() : decoding_(std::make_unique<Decoding>()) {}
RtcSoundReceiver::~RtcSoundReceiver() = default;

void RtcSoundReceiver::packet(const RtpCodec& codec, const RtpPacket& packet, Micros now) {
    if (!codec.isNamed("opus") || packet.payload.empty()) return;
    heard_.fetch_add(1, std::memory_order_relaxed);
    note(packet, now);
    const std::shared_ptr<FrameTap> through = tap();
    if (!through) return play(packet.sequence, packet.timestamp, packet.payload, now);
    TappedFrame f;
    f.frame.codec = "opus";
    f.frame.bytes.assign(packet.payload.begin(), packet.payload.end());
    f.frame.key = true;
    f.ssrc = packet.ssrc;
    f.timestamp = packet.timestamp;
    f.payloadType = packet.payloadType;
    f.csrcs = packet.csrcs;
    f.sequence = packet.sequence;
    f.at = now;
    through->put(std::move(f));
}

void RtcSoundReceiver::play(uint16_t sequence, uint32_t timestamp, ByteView opus, Micros now) {
    Decoding& d = *decoding_;
    if (d.playout.idle() && d.silent >= kSilentSteps) d.next = now;
    d.playout.insert(sequence, timestamp, opus.data(), opus.size(), now);
}

void RtcSoundReceiver::tick(Micros now) {
    for (const TappedFrame& f : back())
        if (f.sequence && !f.frame.bytes.empty()) play(*f.sequence, f.timestamp, f.frame.bytes, now);
    Decoding& d = *decoding_;
    const std::array<float, broaudio::VoicePlayout::kStep * 2>& s = d.step;
    constexpr size_t frames = broaudio::VoicePlayout::kStep;
    if (now - d.next > kStoodStill) d.next = now;
    if (wake() > now) return;
    for (; wake() <= now; d.next += kStepUs) {
        // By when it was due, not by when this thread came to it.
        const bool plays = d.playout.pull(d.step.data(), d.next);
        d.silent = plays ? 0 : std::min(d.silent + 1, kSilentSteps);
        if (d.silent >= kSilentSteps) {
            d.level = 0;
            continue;
        }
        if (plays) {
            d.waited += d.playout.stats().delaySeconds * frames;
            d.wanted += d.playout.stats().targetSeconds * frames;
        }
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
    level_.store(d.level, std::memory_order_relaxed);
    // Of what the page wants at least, the network's own wait is a part.
    const double network = d.playout.stats().targetSeconds - d.extra;
    const double least = static_cast<double>(least_.load(std::memory_order_relaxed)) / 1e6;
    const double extra = std::clamp(std::max(d.asked, least - network), 0.0, kMostExtra);
    if (std::fabs(extra - d.extra) < 0.002) return;
    d.extra = extra;
    d.playout.waitLonger(extra);
}

Micros RtcSoundReceiver::wake() const {
    const Decoding& d = *decoding_;
    return d.playout.idle() && d.silent >= kSilentSteps ? kNoWake : d.next;
}

std::optional<MediaSink::Timing> RtcSoundReceiver::timing() const {
    Timing t;
    t.at = decoding_->playout.dueUs(&t.timestamp);
    if (t.at == 0 || decoding_->silent >= kSilentSteps) return std::nullopt;
    return t;
}

void RtcSoundReceiver::waitLonger(Micros extra) { decoding_->asked = static_cast<double>(extra) / 1e6; }

void RtcSoundReceiver::stats(StatRow& row) const {
    const Decoding& d = *decoding_;
    const broaudio::VoicePlayoutStats& p = d.playout.stats();
    row.add("totalSamplesReceived", static_cast<double>(p.made));
    row.add("concealedSamples", static_cast<double>(p.concealed));
    row.add("concealmentEvents", static_cast<double>(p.bridges));
    row.add("insertedSamplesForDeceleration", static_cast<double>(p.stretched));
    row.add("removedSamplesForAcceleration", static_cast<double>(p.shortened));
    row.add("packetsDiscarded", static_cast<double>(p.late));
    row.add("jitterBufferDelay", d.waited);
    row.add("jitterBufferTargetDelay", d.wanted);
    row.add("jitterBufferEmittedCount", static_cast<double>(p.made));
    row.add("audioLevel", d.level);
    row.add("totalAudioEnergy", d.energy);
    row.add("totalSamplesDuration", d.seconds);
}

// Of the first that plays it, when there are several.
std::optional<StatRow> RtcSoundReceiver::playout() const {
    std::shared_ptr<layout::LiveSound> sound;
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        for (size_t i = 0; i < sounds_.size() && !sound; ++i) sound = sounds_[i].lock();
    }
    if (!sound) return std::nullopt;
    const layout::LiveSound::Played p = sound->played();
    StatRow row{"media-playout", "", {}};
    row.addText("kind", "audio");
    row.add("synthesizedSamplesDuration", p.madeUp);
    row.add("synthesizedSamplesEvents", static_cast<double>(p.gaps));
    row.add("totalSamplesDuration", p.seconds);
    row.add("totalSamplesCount", std::round(p.seconds * video::CallSound::kRate));
    row.add("totalPlayoutDelay", p.waited * video::CallSound::kRate);
    return row;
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

// --- Pictures ---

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
    const VideoPayload kind = videoPayloadOf(codec);
    if (!codec.isNamed(payloadName(kind))) return;
    heard_.fetch_add(1, std::memory_order_relaxed);
    note(packet, now);
    if (kind_ != kind) {
        kind_ = kind;
        buffer_ = std::make_unique<FrameBuffer>(kind);
        buffer_->waitLonger(applied_);
        decoder_ = std::make_unique<video::CodecSession>(video::callPicturesWork(
            decoderOf(kind),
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
    ssrc_ = packet.ssrc;
    payloadType_ = packet.payloadType;
    csrcs_ = packet.csrcs;
    buffer_->insert(packet, now);
}

void RtcPictureReceiver::toTap(FrameTap& tap, WholePicture whole, Micros now) {
    TappedFrame f;
    if (whole.key) {
        if (const auto size = keyFrameSize(*kind_, whole.bytes)) std::tie(width_, height_) = *size;
        f.needs.emplace();
    } else if (whole.number && !whole.layered) {
        f.needs = std::vector<uint16_t>{static_cast<uint16_t>((*whole.number - 1) & 0x7FFF)};
    }
    if (whole.number) f.number = static_cast<uint16_t>(*whole.number & 0x7FFF);
    f.width = width_;
    f.height = height_;
    f.ssrc = ssrc_;
    f.payloadType = payloadType_;
    f.csrcs = csrcs_;
    f.timestamp = whole.timestamp;
    f.at = now;
    f.frame.codec = payloadName(*kind_);
    f.frame.key = whole.key;
    f.frame.layers.temporal = whole.temporal;
    f.frame.bytes = std::move(whole.bytes);
    tap.put(std::move(f));
}

void RtcPictureReceiver::decode(ByteBuffer bytes, uint32_t timestamp, bool key) {
    video::CodecJob job;
    job.kind = video::CodecJob::Kind::Chunk;
    job.bytes = std::move(bytes);
    job.timestampUs = static_cast<int64_t>(timestamp) * 100 / 9;
    job.key = key;
    decoder_->post(std::move(job));
    ++given_;
}

void RtcPictureReceiver::tick(Micros now) {
    if (!buffer_) return;
    if (const Micros extra = std::max(extra_, least_.load(std::memory_order_relaxed)); extra != applied_) {
        applied_ = extra;
        buffer_->waitLonger(extra);
    }
    done_ += decoder_->take().size();   // one for each job
    if (shown_->lost.exchange(false)) buffer_->lost();
    if (tapChanged()) {
        // Who takes them over begins with a whole picture.
        buffer_->lost();
        missed_ = false;
    }
    for (TappedFrame& f : back()) {
        if (f.frame.key) missed_ = false;
        else if (f.gap && !missed_) {
            missed_ = true;
            buffer_->lost();
        }
        if (!missed_ && !f.frame.bytes.empty()) decode(std::move(f.frame.bytes), f.timestamp, f.frame.key);
    }
    const std::shared_ptr<FrameTap> through = tap();
    while (auto whole = buffer_->next(now)) {
        if (through) {
            toTap(*through, std::move(*whole), now);
            continue;
        }
        if (given_ - done_ > kMostBehind) {
            // The machine cannot keep up: on from the next whole picture.
            buffer_->lost();
            break;
        }
        decode(std::move(whole->bytes), whole->timestamp, whole->key);
    }
}

Micros RtcPictureReceiver::wake() const { return buffer_ ? buffer_->wake() : kNoWake; }

bool RtcPictureReceiver::wantsKeyFrame(Micros now) {
    const bool asked = keyAsked();
    return (buffer_ && buffer_->wantsKeyFrame(now)) || asked;
}

std::optional<MediaSink::Timing> RtcPictureReceiver::timing() const {
    const auto newest = buffer_ ? buffer_->newest() : std::nullopt;
    const auto at = newest ? buffer_->dueOf(*newest) : std::nullopt;
    if (!at) return std::nullopt;
    return Timing{*newest, *at};
}

void RtcPictureReceiver::waitLonger(Micros extra) { extra_ = extra; }

void RtcPictureReceiver::stats(StatRow& row) const {
    if (buffer_) {
        const FrameBufferStats& b = buffer_->stats();
        row.add("framesReceived", static_cast<double>(b.received));
        row.add("framesDropped", static_cast<double>(b.dropped));
        row.add("keyFramesDecoded", static_cast<double>(b.keys));
        row.add("jitterBufferDelay", b.waited);
        row.add("jitterBufferTargetDelay", static_cast<double>(b.target) / 1e6 * static_cast<double>(b.given));
        row.add("jitterBufferEmittedCount", static_cast<double>(b.given));
        row.add("freezeCount", static_cast<double>(b.freezes));
        row.add("totalFreezesDuration", b.frozen);
    }
    const std::lock_guard<std::mutex> lock(shown_->mutex);
    row.add("framesDecoded", static_cast<double>(shown_->decoded));
    if (!shown_->picture) return;
    row.add("frameWidth", shown_->picture->width);
    row.add("frameHeight", shown_->picture->height);
}

video::PictureRef RtcPictureReceiver::picture(bool again) {
    const std::lock_guard<std::mutex> lock(shown_->mutex);
    if (!std::exchange(shown_->fresh, false) && !again) return nullptr;
    return shown_->picture;
}

}  // namespace bro::bronze_host
