#pragma once

// What a sampled instrument is once it is loaded, whichever format it came
// from (soundfont.cpp, or js/score_play.js through native_score.cpp): regions
// of the keyboard and of velocity, each a sample with its envelopes, filter,
// oscillators and modulators. Immutable while it plays, so the audio thread
// reads it without a lock (player.h).

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace bro::score {

/// PCM, in one of two forms, owned elsewhere (a whole SoundFont's block) or here.
struct Sample {
    const int16_t* s16 = nullptr;
    const float* f32 = nullptr;
    uint32_t frames = 0;
    int channels = 1;
    double rate = 44100;
    std::shared_ptr<const void> owner;
};

/// Times in seconds. The attack is a straight line; the decay and the release
/// fall evenly in decibels, and are the time 100 dB would take. A linear one
/// (a modulation envelope) falls in a straight line.
struct Envelope {
    float delay = 0, attack = 0, hold = 0, decay = 0, sustain = 1, release = 0.01f;
};

enum class ModDest : uint8_t { Gain, Pitch, Cutoff, Resonance, Pan, VibratoPitch, LfoPitch, LfoCutoff, LfoGain, EnvPitch, EnvCutoff };

/// A source is a controller (0..127) or one of these.
enum ModSource : uint8_t { kModVelocity = 128, kModKey, kModPressure, kModBend, kModOne };
enum class ModCurve : uint8_t { Linear, Concave, Convex, Switch };

struct ModInput {
    uint8_t source = kModOne;
    ModCurve curve = ModCurve::Linear;
    bool bipolar = false, falling = false;
};
struct Modulator {
    ModInput in, scale;
    float amount = 0;  // dB, cents, or -1..1 for a pan
    ModDest dest = ModDest::Gain;
};

struct ControllerGate {
    uint8_t controller = 0;
    float low = 0, high = 127;
};

enum class LoopMode : uint8_t { None, Forever, WhileHeld, OneShot };
enum class Trigger : uint8_t { Attack, Release, First, Legato };
enum class FilterType : uint8_t { None, LowPass, HighPass, BandPass };

struct Region {
    std::shared_ptr<const Sample> sample;

    float lowKey = 0, highKey = 127, lowVelocity = 0, highVelocity = 127;
    // Velocities over which it fades in and out, for layers that cross.
    float fadeInLow = 0, fadeInHigh = 0, fadeOutLow = 127, fadeOutHigh = 127;
    float rootKey = 60, keyTrack = 100, tune = 0;  // cents
    float gain = 0;                                // dB
    float pan = 0;                                 // -1..1
    float velocityTrack = 1;                       // how much of the level is the velocity's
    uint32_t start = 0, end = 0, loopStart = 0, loopEnd = 0;
    LoopMode loop = LoopMode::None;

    Envelope amp, mod{0, 0, 0, 0, 0, 0.01f};
    float holdPerKey = 0, decayPerKey = 0;  // octaves of time for each key above 60
    float modToPitch = 0, modToCutoff = 0;
    float vibratoDelay = 0, vibratoRate = 0, vibratoPitch = 0, wheelVibrato = 50;
    float lfoDelay = 0, lfoRate = 0, lfoPitch = 0, lfoCutoff = 0, lfoGain = 0;

    FilterType filter = FilterType::None;
    float cutoff = 20000, resonance = 0;  // Hz, dB
    float cutoffKeyTrack = 0, cutoffVelocity = 0;

    Trigger trigger = Trigger::Attack;
    float releaseDecay = 0;  // dB a second held, of a release sample
    float turns = 1, turn = 1;  // round robin: the turn-th of `turns` strokes
    float lowRandom = 0, highRandom = 1;
    float group = 0, silencedBy = 0;
    float switchLow = -1, switchHigh = -1, switchKey = -1;
    std::vector<ControllerGate> gates;
    std::vector<Modulator> modulators;
};

struct Instrument {
    std::string name;
    std::vector<Region> regions;
    int firstSwitch = -1;  // the key switch chosen before one is played
    std::array<std::vector<uint32_t>, 128> byKey;

    /// Call once the regions are in; indexes them by key.
    void finish();
};

/// A SoundFont 2 or 3 file. Its presets are made into instruments one at a time.
class SoundFont {
public:
    struct Preset {
        std::string name;
        int bank = 0, program = 0;
    };
    /// Null, with `err`, when the bytes are not a SoundFont.
    static std::shared_ptr<SoundFont> open(std::vector<uint8_t> bytes, std::string& err);

    const std::string& name() const { return name_; }
    const std::vector<Preset>& presets() const { return presets_; }
    /// Null, with `err`, for no such preset or samples that do not decode.
    std::shared_ptr<const Instrument> instrument(size_t preset, std::string& err);

private:
    struct Data;
    std::shared_ptr<Data> d_;
    std::string name_;
    std::vector<Preset> presets_;
};

}  // namespace bro::score
