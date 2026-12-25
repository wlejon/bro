#include "layout/live_sound.h"

#include "broaudio/dsp/stream_resampler.h"
#include "broaudio/engine.h"

#include <algorithm>

namespace bro::layout {

namespace {
constexpr size_t kEdge = 240;            // frames of a fade
constexpr double kMostLeadSeconds = 0.12;
constexpr double kMostTrim = 0.004;
}  // namespace

LiveSound::LiveSound(broaudio::Engine& engine, double leadSeconds) : engine_(engine) {
    engineRate_ = std::max(engine.sampleRate(), 8000);
    lead_ = leadSeconds * engineRate_;
    id_ = engine.createStream(2, engineRate_);
}

LiveSound::~LiveSound() { close(); }

void LiveSound::close() {
    const std::lock_guard<std::mutex> lock(mutex_);
    if (id_ >= 0) engine_.closeStream(id_);
    id_ = -1;
}

bool LiveSound::closed() {
    const std::lock_guard<std::mutex> lock(mutex_);
    return id_ < 0;
}

void LiveSound::push(const float* stereo, size_t frames) {
    if (frames) engine_.pushStreamSamples(id_, stereo, static_cast<int>(frames * 2));
}

// With the lead as silence, and a fade.
void LiveSound::begin() {
    const std::vector<float> silence(static_cast<size_t>(lead_) * 2, 0.0f);
    push(silence.data(), silence.size() / 2);
    fill_ = lead_;
    fadeIn_ = static_cast<int>(kEdge);
    running_ = true;
}

void LiveSound::rest() {
    const size_t frames = tail_.size() / 2;
    for (size_t i = 0; i < frames; ++i) {
        const float g = 1.0f - static_cast<float>(i + 1) / static_cast<float>(frames);
        tail_[i * 2] *= g;
        tail_[i * 2 + 1] *= g;
    }
    push(tail_.data(), frames);
    tail_.clear();
    running_ = false;
    if (resampler_) resampler_->clear();
}

LiveSound::Played LiveSound::played() {
    const std::lock_guard<std::mutex> lock(mutex_);
    return played_;
}

void LiveSound::count(uint64_t underrun, double there, double seconds) {
    // Without any for longer than a second there was nothing to be played.
    const uint64_t late = starved_ && underrun > *starved_ ? underrun - *starved_ : 0;
    if (late > 0 && late < static_cast<uint64_t>(engineRate_)) {
        const double made = static_cast<double>(late) / engineRate_;
        ++played_.gaps;
        played_.madeUp += made;
        played_.seconds += made;
    }
    starved_ = underrun;
    played_.seconds += seconds;
    played_.waited += seconds * (there / engineRate_ + engine_.outputLatencySeconds());
}

void LiveSound::put(const float* samples, size_t frames, int channels, int rate) {
    const std::lock_guard<std::mutex> lock(mutex_);
    if (id_ < 0 || !samples || !frames || channels < 1 || rate < 1000) return;
    if (!resampler_ || rate != rate_) {
        resampler_ = broaudio::StreamResampler::create(2, rate, engineRate_, rate);
        rate_ = rate;
        if (!resampler_) return;
    }

    const broaudio::StreamStats stats = engine_.getStreamStats(id_);
    const auto there = static_cast<double>(stats.bufferedFrames);
    if (running_ && stats.bufferedFrames == 0) {
        // It ran dry: what comes is less even than was allowed for.
        rest();
        lead_ = std::min(lead_ * 1.3, kMostLeadSeconds * engineRate_);
    }
    if (!running_) begin();
    else fill_ += (there - fill_) * 0.05;
    count(stats.underrunFrames, there > 0 ? there : lead_,static_cast<double>(frames) / rate);
    const double off = (fill_ - lead_) / lead_;
    // Far behind (the page or the machine stood still) it catches up audibly, but soon.
    resampler_->setTrim(off > 4.0 ? 1.03 : 1.0 + std::clamp(off * kMostTrim, -kMostTrim, kMostTrim));

    stereo_.resize(frames * 2);
    const auto step = static_cast<size_t>(channels);
    for (size_t i = 0; i < frames; ++i) {
        stereo_[i * 2] = samples[i * step];
        stereo_[i * 2 + 1] = samples[i * step + (channels > 1 ? 1 : 0)];
    }
    resampler_->put(stereo_.data(), static_cast<int>(frames));

    const int ready = std::max(resampler_->available(), 0);
    out_.assign(tail_.begin(), tail_.end());
    const size_t held = out_.size();
    out_.resize(held + static_cast<size_t>(ready) * 2);
    const int got = std::max(resampler_->get(out_.data() + held, ready), 0);
    out_.resize(held + static_cast<size_t>(got) * 2);
    for (size_t i = held / 2; fadeIn_ > 0 && i < out_.size() / 2; ++i, --fadeIn_) {
        const float g = 1.0f - static_cast<float>(fadeIn_) / static_cast<float>(kEdge);
        out_[i * 2] *= g;
        out_[i * 2 + 1] *= g;
    }
    const size_t total = out_.size() / 2, keep = std::min(total, kEdge);
    push(out_.data(), total - keep);
    tail_.assign(out_.end() - static_cast<std::ptrdiff_t>(keep * 2), out_.end());
}

void LiveSound::tick() {
    const std::lock_guard<std::mutex> lock(mutex_);
    if (id_ < 0 || !running_) return;
    if (static_cast<double>(engine_.getStreamStats(id_).bufferedFrames) < lead_ * 0.7) rest();
}

void LiveSound::setLevel(float gain, float pan, int bus) {
    if (!enabled_) gain = 0.0f;
    const std::lock_guard<std::mutex> lock(mutex_);
    if (id_ < 0) return;
    if (gain != gain_) engine_.setPlaybackGain(id_, gain, gain_ < 0.0f ? 0.0f : 0.02f);
    if (pan != pan_) engine_.setPlaybackPan(id_, pan);
    if (bus != bus_) engine_.setPlaybackBus(id_, bus);
    gain_ = gain;
    pan_ = pan;
    bus_ = bus;
}

} // namespace bro::layout
