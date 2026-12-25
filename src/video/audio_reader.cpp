#include "video/audio_reader.h"

#include "broaudio/dsp/stream_resampler.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace bro::video {

namespace {

// Containers round their times, WebM to a millisecond. Within this a packet
// follows the one before it; past it something is missing.
constexpr TimeNs kApart = 50'000'000;
constexpr int kProbes = 32;

/// `frame` in `channels`, in place.
void remix(AudioFrame& frame, uint32_t channels) {
    const uint32_t from = frame.channels;
    if (from == channels || from == 0) return;
    const size_t n = frame.samples.size() / from;
    std::vector<float> to(n * channels, 0.0f);
    if (channels == 2 && from > 2) {
        // Left, right, centre, low, then pairs behind and beside; without a
        // low one where there are three, four or five.
        constexpr float kPart = 0.70710678f;
        const bool low = from >= 6;
        for (size_t i = 0; i < n; ++i) {
            const float* s = frame.samples.data() + i * from;
            float l = s[0] + kPart * s[2], r = s[1] + kPart * s[2];
            uint32_t c = low ? 4 : 3;
            for (; c + 1 < from; c += 2) {
                l += kPart * s[c];
                r += kPart * s[c + 1];
            }
            if (c < from) {   // one alone, in the middle behind
                l += 0.5f * s[c];
                r += 0.5f * s[c];
            }
            to[2 * i] = l;
            to[2 * i + 1] = r;
        }
    } else {
        for (size_t i = 0; i < n; ++i)
            for (uint32_t c = 0; c < channels; ++c)
                to[i * channels + c] = from == 1 ? (c < 2 ? frame.samples[i] : 0.0f) : c < from ? frame.samples[i * from + c] : 0.0f;
        if (channels == 1)
            for (size_t i = 0; i < n; ++i) {
                float sum = 0;
                for (uint32_t c = 0; c < from; ++c) sum += frame.samples[i * from + c];
                to[i] = sum / static_cast<float>(from);
            }
    }
    frame.samples = std::move(to);
    frame.channels = channels;
}

} // namespace

AudioReader::~AudioReader() = default;

std::unique_ptr<AudioReader> AudioReader::open(std::unique_ptr<MediaSource> source, std::unique_ptr<AudioDecoder> decoder,
                                               const TrackInfo& track, uint32_t rate, uint32_t mostChannels) {
    if (!source || !decoder) return nullptr;
    std::unique_ptr<AudioReader> r(new AudioReader);
    r->track_ = track.id;
    r->length_ = track.durationNs;
    source->setActiveTracks({track.id});

    // A stream may be of another rate and other channels than its container
    // says (HE-AAC): the first of its sound tells.
    MediaPacket packet;
    AudioFrame first;
    for (int i = 0; i < kProbes && first.samples.empty(); ++i) {
        if (!source->readPacket(packet)) break;
        if (packet.trackId != track.id) continue;
        if (!decoder->decode(packet, first)) first.samples.clear();
    }
    if (first.samples.empty() || !first.sampleRate || !first.channels) return nullptr;
    r->ownRate_ = first.sampleRate;
    r->rate_ = rate ? rate : first.sampleRate;
    r->channels_ = mostChannels ? std::min(mostChannels, first.channels) : first.channels;
    if (r->rate_ != r->ownRate_) {
        r->resampler_ = broaudio::StreamResampler::create(static_cast<int>(r->channels_), static_cast<int>(r->ownRate_), static_cast<int>(r->rate_));
        if (!r->resampler_) return nullptr;
    }
    r->source_ = std::move(source);
    r->decoder_ = std::move(decoder);
    r->seek(0);
    return r;
}

void AudioReader::seekOwn(TimeNs at) {
    from_ = std::max<TimeNs>(0, at);
    source_->seekTo(from_);
    decoder_->flush();
    if (resampler_) resampler_->clear();
    held_ = begun_ = ended_ = false;
    silence_ = given_ = 0;
}

/// Takes the next packet that has sound past the start. False at the end, or
/// with `waiting` when the source has none yet.
bool AudioReader::next(bool& waiting) {
    MediaPacket packet;
    for (;;) {
        if (!source_->packetReady()) {
            waiting = true;
            return false;
        }
        if (!source_->readPacket(packet)) return false;
        if (packet.trackId != track_) continue;
        if (!decoder_->decode(packet, frame_) || frame_.samples.empty() || frame_.sampleRate != ownRate_) continue;
        remix(frame_, channels_);

        const auto frames = [&](TimeNs t) { return static_cast<int64_t>(std::llround(static_cast<double>(t) * ownRate_ / 1e9)); };
        int64_t n = static_cast<int64_t>(frame_.samples.size() / channels_);
        // A track's last packet is filled up past the track's end.
        if (length_ > 0) n = std::min(n, frames(length_ - frame_.pts));
        const int64_t late = frames(frame_.pts - from_) - given_;   // where it is, from where we are
        int64_t drop = 0;
        if (!begun_) drop = std::max<int64_t>(0, -late);
        else if (late < -frames(kApart)) drop = -late;
        if (drop >= n) continue;
        silence_ = begun_ ? (late > frames(kApart) ? late : 0) : std::max<int64_t>(0, late);
        frame_.samples.resize(static_cast<size_t>(n) * channels_);
        frame_.samples.erase(frame_.samples.begin(), frame_.samples.begin() + static_cast<ptrdiff_t>(drop * channels_));
        given_ += silence_ + n - drop;
        begun_ = held_ = true;
        return true;
    }
}

void AudioReader::put(const std::vector<float>& samples, std::vector<float>& out) {
    if (!resampler_) {
        out.insert(out.end(), samples.begin(), samples.end());
        return;
    }
    resampler_->put(samples.data(), static_cast<int>(samples.size() / channels_));
    const int ready = resampler_->available();
    const size_t at = out.size();
    out.resize(at + static_cast<size_t>(ready) * channels_);
    const int got = resampler_->get(out.data() + at, ready);
    out.resize(at + static_cast<size_t>(got) * channels_);
}

void AudioReader::join(std::unique_ptr<AudioReader> other) {
    if (!other || other->rate_ != rate_) return;
    if (parts_.empty()) parts_.push_back({nullptr, {}, channels_, false});
    parts_.push_back({std::move(other), {}, 0, false});
    parts_.back().channels = parts_.back().reader->channels_;
}

uint32_t AudioReader::channels() const {
    uint32_t most = channels_;
    for (const Part& p : parts_) most = std::max(most, p.channels);
    return most;
}

void AudioReader::seek(TimeNs at) {
    seekOwn(at);
    for (Part& p : parts_) {
        if (p.reader) p.reader->seek(at);
        p.have.clear();
        p.ended = false;
    }
}

AudioReader::Got AudioReader::read(std::vector<float>& out) { return parts_.empty() ? readOwn(out) : readMixed(out); }

/// As much as all of them have that have not ended.
AudioReader::Got AudioReader::readMixed(std::vector<float>& out) {
    out.clear();
    const size_t enough = rate_ / 50;
    size_t most = 0, ready = SIZE_MAX;
    std::vector<float> got;
    for (Part& p : parts_) {
        while (!p.ended && p.have.size() / p.channels < enough) {
            const Got what = p.reader ? p.reader->read(got) : readOwn(got);
            if (what == Got::NotYet) break;
            p.ended = what == Got::End;
            if (!p.ended) p.have.insert(p.have.end(), got.begin(), got.end());
        }
        const size_t frames = p.have.size() / p.channels;
        most = std::max(most, frames);
        if (!p.ended) ready = std::min(ready, frames);
    }
    if (ready == SIZE_MAX) ready = most;   // all have ended
    if (!ready) return std::all_of(parts_.begin(), parts_.end(), [](const Part& p) { return p.ended; }) ? Got::End : Got::NotYet;

    const uint32_t channels = this->channels();
    out.assign(ready * channels, 0.0f);
    for (Part& p : parts_) {
        const size_t n = std::min(ready, p.have.size() / p.channels);
        for (size_t i = 0; i < n; ++i)
            for (uint32_t c = 0; c < channels; ++c) {
                // One channel is heard on both sides.
                if (p.channels == 1 ? c < 2 : c < p.channels) out[i * channels + c] += p.have[i * p.channels + (p.channels == 1 ? 0 : c)];
            }
        p.have.erase(p.have.begin(), p.have.begin() + static_cast<ptrdiff_t>(n * p.channels));
    }
    return Got::Sound;
}

AudioReader::Got AudioReader::readOwn(std::vector<float>& out) {
    out.clear();
    while (out.empty()) {
        if (silence_ > 0) {
            const int64_t n = std::min<int64_t>(silence_, ownRate_ / 4);
            silence_ -= n;
            put(std::vector<float>(static_cast<size_t>(n) * channels_, 0.0f), out);
            continue;
        }
        if (held_) {
            held_ = false;
            put(frame_.samples, out);
            continue;
        }
        if (ended_) return Got::End;
        bool waiting = false;
        if (next(waiting)) continue;
        if (waiting) return Got::NotYet;
        ended_ = true;
        if (resampler_) {   // what the filter still holds
            resampler_->flush();
            put({}, out);
        }
    }
    return Got::Sound;
}

} // namespace bro::video
