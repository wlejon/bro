#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

namespace broaudio {
class Engine;
class StreamResampler;
}

namespace bro::layout {

/// Sound that comes as it is made (a MediaStream's track), played a few
/// hundredths of a second behind. It runs a few thousandths faster or slower so
/// that this stays so, whatever the clocks of the machines, and no longer than
/// what comes is uneven: no more than the
/// resampler is told to, and without a step. Where the sound stops coming it is
/// faded out, and in again where it goes on.
///
/// put() is for one thread, which may be any but the audio callback's; the rest
/// is for the page's. The callback itself only reads the engine's ring.
class LiveSound {
public:
    /// `leadSeconds` to begin with, and never less than `leastSeconds`.
    LiveSound(broaudio::Engine& engine, double leadSeconds, double leastSeconds);
    ~LiveSound();
    LiveSound(const LiveSound&) = delete;
    LiveSound& operator=(const LiveSound&) = delete;

    /// Interleaved; more than two channels are heard as their first two.
    void put(const float* samples, size_t frames, int channels, int rate);

    /// Once a frame.
    void tick();
    void setLevel(float gain, float pan, int bus);
    void setEnabled(bool enabled) { enabled_ = enabled; }

    /// Nothing is heard after it. put() does nothing then.
    void close();
    bool closed();

    /// What went to the speakers since the beginning, in seconds.
    struct Played {
        double seconds = 0;   // with what was made up
        double waited = 0;    // from put() until it is heard, over all of them
        double madeUp = 0;    // silence, where what comes next was late
        uint64_t gaps = 0;    // times that was so
    };
    Played played();

private:
    void count(uint64_t underrun, double there, double seconds);

    void learn(double there, double seconds);
    void begin();
    void push(const float* stereo, size_t frames);
    void rest();

    std::mutex mutex_;   // the feeder's and the page's: never the callback's
    broaudio::Engine& engine_;
    int id_ = -1;
    int engineRate_ = 48000;
    double lead_;        // frames there should be when more come
    const double least_;
    const size_t edge_;  // frames held back
    double low_ = 0, lowWas_ = 0, window_ = 0;   // the fewest there were, of late and before; seconds
    std::chrono::steady_clock::time_point came_{};
    double fill_ = 0;    // that there are, over the last half second
    bool running_ = false;
    Played played_;
    std::optional<uint64_t> starved_;   // frames, by the last put()
    int fadeIn_ = 0;
    int rate_ = 0;
    std::unique_ptr<broaudio::StreamResampler> resampler_;
    std::vector<float> stereo_, out_;
    std::vector<float> tail_;   // the last samples, held back to be faded if none follow

    bool enabled_ = true;
    float gain_ = -1.0f, pan_ = 0.0f;
    int bus_ = 0;
};

} // namespace bro::layout
