#include "video/call_sound_encoder.h"

#include "broaudio/dsp/stream_resampler.h"

#include <opus/opus.h>

#include <algorithm>
#include <cstdlib>
#include <string>
#include <utility>

namespace bro::video {

namespace {

constexpr int kRate = 48000;
// A packet is 10 ms, for the wait; 20 where its headers would be too much, or
// much is lost.
constexpr int kShort = kRate / 100, kLong = kRate / 50;
constexpr int kShortKbps = 24, kShortLoss = 10;
constexpr int64_t kGap = 200'000;   // µs: sound that was stopped meanwhile
constexpr size_t kNothing = 2;      // bytes of a packet that says "as before"

class CallOpus final : public CodecWork {
public:
    CallOpus(bool speech, CallSoundOut out) : speech_(speech), out_(std::move(out)) {}
    ~CallOpus() override {
        if (enc_) opus_encoder_destroy(enc_);
    }

    bool run(CodecJob& job, const CodecSink&, std::string& error) override {
        if (job.kind != CodecJob::Kind::Sound || !job.channels || !job.rate) return true;
        if ((!enc_ || rate_ != job.rate || channels_ != job.channels) && !begin(job.rate, job.channels, error)) return false;
        const int64_t frames = static_cast<int64_t>(job.samples.size() / channels_);
        const int64_t due = origin_ + (given_ + static_cast<int64_t>(held_.size() / channels_)) * 1'000'000 / kRate;
        if (!begun_ || std::abs(job.timestampUs - due) > kGap) {
            begun_ = true;
            origin_ = job.timestampUs;
            given_ = 0;
            held_.clear();
            if (resampler_) resampler_->clear();
        }
        if (resampler_) {
            resampler_->put(job.samples.data(), static_cast<int>(frames));
            if (const int n = resampler_->available(); n > 0) {
                const size_t at = held_.size();
                held_.resize(at + static_cast<size_t>(n) * channels_);
                held_.resize(at + static_cast<size_t>(std::max(resampler_->get(held_.data() + at, n), 0)) * channels_);
            }
        } else {
            held_.insert(held_.end(), job.samples.begin(), job.samples.end());
        }
        return encode(error);
    }

private:
    bool begin(uint32_t rate, uint32_t channels, std::string& error) {
        if (channels > 2 || rate < 1000 || rate > 384000) {
            error = "a call takes one or two channels, not " + std::to_string(channels) + " at " + std::to_string(rate) + " Hz";
            return false;
        }
        if (enc_) opus_encoder_destroy(enc_);
        int e = 0;
        enc_ = opus_encoder_create(kRate, static_cast<int>(channels), speech_ ? OPUS_APPLICATION_VOIP : OPUS_APPLICATION_AUDIO, &e);
        if (!enc_ || e != OPUS_OK) {
            enc_ = nullptr;
            error = std::string("Opus: ") + opus_strerror(e);
            return false;
        }
        rate_ = rate;
        channels_ = channels;
        kbps_ = loss_ = dtx_ = -1;
        begun_ = false;
        resampler_ = rate == kRate ? nullptr
                                   : broaudio::StreamResampler::create(static_cast<int>(channels), static_cast<int>(rate), kRate);
        return true;
    }

    // Tells it what has changed.
    void advise() {
        if (const int kbps = std::clamp(out_.kbps(), 6, 510); kbps != kbps_) {
            kbps_ = kbps;
            opus_encoder_ctl(enc_, OPUS_SET_BITRATE(kbps * 1000));
        }
        // In steps, or it would change with every report.
        const int lost = std::clamp(out_.lossPercent(), 0, 40), loss = lost == 0 ? 0 : (lost + 4) / 5 * 5;
        if (loss != loss_) {
            loss_ = loss;
            opus_encoder_ctl(enc_, OPUS_SET_INBAND_FEC(loss > 0 ? 1 : 0));
            opus_encoder_ctl(enc_, OPUS_SET_PACKET_LOSS_PERC(loss));
        }
        if (const int dtx = speech_ && out_.dtx() ? 1 : 0; dtx != dtx_) {
            dtx_ = dtx;
            opus_encoder_ctl(enc_, OPUS_SET_DTX(dtx));
        }
    }

    bool encode(std::string& error) {
        const int packet = out_.kbps() >= kShortKbps && out_.lossPercent() < kShortLoss ? kShort : kLong;
        const size_t each = static_cast<size_t>(packet) * channels_;
        const bool wanted = out_.ready() && out_.kbps() > 0;
        size_t at = 0;
        for (; at + each <= held_.size(); at += each, given_ += packet) {
            if (!wanted) continue;
            advise();
            EncodedPacket e;
            e.bytes.resize(4000);
            const int n = opus_encode_float(enc_, held_.data() + at, packet, e.bytes.data(), static_cast<opus_int32>(e.bytes.size()));
            if (n < 0) {
                error = std::string("Opus: ") + opus_strerror(n);
                return false;
            }
            if (static_cast<size_t>(n) <= kNothing) continue;
            e.bytes.resize(static_cast<size_t>(n));
            e.timestampUs = origin_ + given_ * 1'000'000 / kRate;
            e.durationUs = int64_t{packet} * 1'000'000 / kRate;
            e.key = true;
            out_.packet(std::move(e));
        }
        held_.erase(held_.begin(), held_.begin() + static_cast<std::ptrdiff_t>(at));
        return true;
    }

    bool speech_;
    CallSoundOut out_;
    OpusEncoder* enc_ = nullptr;
    std::unique_ptr<broaudio::StreamResampler> resampler_;   // null at 48 kHz
    std::vector<float> held_;
    uint32_t rate_ = 0, channels_ = 0;
    int kbps_ = -1, loss_ = -1, dtx_ = -1;   // as it was told
    bool begun_ = false;
    int64_t origin_ = 0, given_ = 0;         // µs, and frames since then
};

} // namespace

std::unique_ptr<CodecWork> callOpusWork(bool speech, CallSoundOut out) {
    return std::make_unique<CallOpus>(speech, std::move(out));
}

} // namespace bro::video
