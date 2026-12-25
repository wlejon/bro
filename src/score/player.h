#pragma once

// Plays timed events on sampled instruments (instrument.h) and on broaudio's
// synthesis voices: live, as a playback of the audio engine, or offline by
// calling render(). Both give the same samples.
//
// One control thread sends events in the order of their times, ahead of them;
// render() takes them from a ring and neither allocates, locks nor frees. What
// it is done with is freed by the control thread's next call.

#include "broaudio/clip/playback_source.h"
#include "broaudio/dsp/reverb.h"
#include "broaudio/synth/synth_graph.h"
#include "score/instrument.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>

namespace bro::score {

class Player final : public broaudio::PlaybackSource {
public:
    static constexpr int kChannels = 64;

    explicit Player(int sampleRate, uint32_t seed = 1);
    ~Player() override;

    // ---- the control thread. Times are in seconds of the player's own clock.
    // False when the ring is full: send the rest later.
    bool program(double at, int channel, std::shared_ptr<const Instrument> instrument);
    bool noteOn(double at, int channel, uint32_t note, float key, float velocity);
    /// A note of a synthesis graph; it holds until its noteOff.
    bool graphOn(double at, int channel, uint32_t note, std::shared_ptr<const broaudio::SynthGraph> graph,
                 const broaudio::SynthTrigger& trigger, float gain);
    bool noteOff(double at, int channel, uint32_t note);
    bool controller(double at, int channel, int number, float value);
    bool bend(double at, int channel, float semitones);
    /// After this, silence ends the playback.
    bool finish(double at);
    /// Drops what has not been played and fades what sounds.
    void clear();
    void setReverb(float room, float damping, float level);
    /// A mixer's hand on a channel, heard at once: `level` times what its
    /// controllers say, and `shift` added to its pan. It stays through clear().
    void setMix(int channel, float level, float shift);

    double position() const { return static_cast<double>(position_.load(std::memory_order_acquire)) / rate_; }
    int voices() const { return sounding_.load(std::memory_order_relaxed); }
    int sampleRate() const { return rate_; }

    // ---- the audio thread, or the caller when offline
    bool render(float* left, float* right, int frames) noexcept override;

private:
    static constexpr uint32_t kRing = 8192;  // a power of two
    static constexpr int kSampleVoices = 192, kGraphVoices = 192, kChunk = 64;

    // A synthesis voice on its way to the audio thread and back.
    struct GraphNote {
        std::unique_ptr<broaudio::SynthVoice> voice;
        std::atomic<bool> done{false};
    };
    struct Event {
        enum Type : uint8_t { Program, NoteOn, GraphOn, NoteOff, Controller, Bend, Finish } type = Finish;
        uint8_t channel = 0, number = 0;
        uint32_t note = 0;
        uint64_t frame = 0;
        float a = 0, b = 0;
        const void* pointer = nullptr;
    };
    struct EnvelopeState {
        enum Stage : uint8_t { Delay, Attack, Hold, Decay, Sustain, Release, Done } stage = Delay;
        float time = 0, level = 0;
    };
    struct Filter {
        float low = 0, band = 0;
    };
    struct Voice {
        const Region* region = nullptr;  // null: free
        uint32_t note = 0;
        uint8_t channel = 0;
        bool released = false, held = false, dying = false, primed = false;
        float key = 60, velocity = 100, level = 1;
        Envelope amp, mod;  // the region's, for this key
        EnvelopeState ampState, modState;
        double at = 0;
        float seconds = 0, vibratoPhase = 0, lfoPhase = 0;
        float left = 0, right = 0;  // gains the last chunk ended at
        Filter filter[2];
        uint64_t born = 0;
    };
    struct GraphVoice {
        GraphNote* note = nullptr;  // null: free
        uint32_t id = 0;
        uint8_t channel = 0;
        bool released = false, held = false, dying = false, primed = false;
        float gain = 1, left = 0, right = 0;
        uint64_t born = 0;
    };
    struct Channel {
        const Instrument* instrument = nullptr;
        float controllers[128] = {};
        float bend = 0, pressure = 0;
        float gain = 1, pan = 0, send = 0;
        int lastSwitch = -1;
        uint16_t strokes[128] = {};
        uint16_t sounding = 0;  // keys down
        bool pedal = false;
    };

    bool push(const Event& e);
    void sweep();
    uint64_t frameAt(double seconds) const;

    void take(uint64_t now) noexcept;
    void apply(const Event& e) noexcept;
    void start(const Event& e) noexcept;
    void startGraph(const Event& e) noexcept;
    void startRegions(int channel, uint32_t note, float key, float velocity, bool releasing, float heldFor) noexcept;
    void release(Voice& v) noexcept;
    void release(GraphVoice& v) noexcept;
    /// Every sampled voice of a note, and the samples its release sounds.
    void releaseNote(int channel, uint32_t note) noexcept;
    void letGo(int channel) noexcept;
    void silenceAll() noexcept;
    void resetChannel(Channel& c) noexcept;
    void updateChannel(Channel& c) noexcept;
    Voice& freeVoice() noexcept;
    float random() noexcept;

    int mix(float* left, float* right, int frames) noexcept;
    void mixVoice(Voice& v, float* left, float* right, int frames) noexcept;
    void mixGraph(GraphVoice& v, float* left, float* right, int frames) noexcept;
    static void advance(EnvelopeState& s, const Envelope& e, float seconds, bool linear) noexcept;
    float modulation(const Voice& v, const Channel& c, ModDest dest) const noexcept;

    const int rate_;
    const float fadeStep_;  // of a level, a chunk, when a voice is cut short

    // Control thread.
    std::vector<std::shared_ptr<const Instrument>> instruments_;
    std::vector<std::unique_ptr<GraphNote>> graphNotes_;

    // Between them.
    std::vector<Event> ring_;
    std::atomic<uint32_t> written_{0}, read_{0};
    std::atomic<uint32_t> clearTo_{0}, clears_{0};
    std::atomic<uint64_t> position_{0};
    std::atomic<int> sounding_{0};
    std::atomic<float> room_{0.8f}, damping_{0.45f}, reverbLevel_{0.35f};
    struct Mix {
        std::atomic<float> level{1.0f}, shift{0.0f};
    };
    Mix mix_[kChannels];

    // Audio thread.
    uint32_t clearsSeen_ = 0;
    uint64_t clock_ = 0, quietSince_ = 0;
    bool finishing_ = false;
    uint32_t random_;
    std::vector<Voice> voices_;
    std::vector<GraphVoice> graphs_;
    std::vector<Channel> channels_;
    broaudio::Reverb reverb_;
    float wet_[kChunk * 2] = {};
};

/// The loudest 100 ms of a graph's note, held for `hold` seconds, as a level
/// (RMS, the lows left out as an ear leaves them): instruments are brought to
/// one loudness by it.
float graphLevel(const std::shared_ptr<const broaudio::SynthGraph>& graph, const broaudio::SynthTrigger& trigger,
                 float hold);

}  // namespace bro::score
