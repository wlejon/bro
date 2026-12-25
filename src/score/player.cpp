#include "score/player.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace bro::score {

namespace {

constexpr float kPi = 3.14159265358979f;
constexpr float kSilence = 1e-5f;       // -100 dB
constexpr double kTailSeconds = 4;      // of the room, after the last voice

float fromDb(float db) { return std::pow(10.0f, db * 0.05f); }
float square(float x) { return x * x; }

float concave(float x) {
    if (x >= 1.0f) return 1.0f;
    return std::clamp(-40.0f / 96.0f * std::log10(1.0f - x), 0.0f, 1.0f);
}

float shape(float x, const ModInput& in) {
    if (in.falling) x = 1.0f - x;
    float sign = 1.0f;
    if (in.bipolar) {
        x = 2.0f * x - 1.0f;
        if (in.curve == ModCurve::Linear) return x;
        if (x < 0) sign = -1.0f, x = -x;
    }
    switch (in.curve) {
        case ModCurve::Linear: return x;
        case ModCurve::Concave: return sign * concave(x);
        case ModCurve::Convex: return sign * (1.0f - concave(1.0f - x));
        case ModCurve::Switch: return in.bipolar ? sign : x >= 0.5f ? 1.0f : 0.0f;
    }
    return x;
}

// Four points about a place between b and c.
inline float hermite(float a, float b, float c, float d, float t) {
    const float c1 = 0.5f * (c - a);
    const float c2 = a - 2.5f * b + 2.0f * c - 0.5f * d;
    const float c3 = 0.5f * (d - a) + 1.5f * (b - c);
    return ((c3 * t + c2) * t + c1) * t + b;
}

// Reads `frames` frames of a sample from `at` on, in steps of `step`; false
// once it has ended. `out` is one or two planes.
template <typename S>
bool readSample(const S* data, float scale, int channels, const Region& r, bool looping, double& at, double step,
                float* const* out, int frames) {
    const int64_t end = looping ? r.loopEnd : r.end;
    const double loopLength = static_cast<double>(r.loopEnd) - r.loopStart;
    const auto get = [&](int64_t i, int ch) -> float {
        if (i < r.start) i = r.start;
        if (looping && i >= r.loopEnd) i -= static_cast<int64_t>(loopLength);
        if (i >= r.end) return 0.0f;
        return static_cast<float>(data[i * channels + ch]);
    };
    for (int f = 0; f < frames; ++f) {
        if (looping) {
            if (at >= r.loopEnd) at = r.loopStart + std::fmod(at - r.loopStart, loopLength);
        } else if (at >= static_cast<double>(end)) {
            for (int ch = 0; ch < channels; ++ch) std::fill(out[ch] + f, out[ch] + frames, 0.0f);
            return false;
        }
        const auto i = static_cast<int64_t>(at);
        const float t = static_cast<float>(at - static_cast<double>(i));
        if (i > r.start && i + 2 < end) {
            for (int ch = 0; ch < channels; ++ch) {
                const S* p = data + i * channels + ch;
                out[ch][f] = scale * hermite(static_cast<float>(p[-channels]), static_cast<float>(p[0]), static_cast<float>(p[channels]),
                                             static_cast<float>(p[2 * channels]), t);
            }
        } else {
            for (int ch = 0; ch < channels; ++ch)
                out[ch][f] = scale * hermite(get(i - 1, ch), get(i, ch), get(i + 1, ch), get(i + 2, ch), t);
        }
        at += step;
    }
    return true;
}

}  // namespace

void Instrument::finish() {
    for (auto& k : byKey) k.clear();
    for (uint32_t i = 0; i < regions.size(); ++i) {
        const int low = std::clamp(static_cast<int>(regions[i].lowKey), 0, 127);
        const int high = std::clamp(static_cast<int>(regions[i].highKey), -1, 127);
        for (int k = low; k <= high; ++k) byKey[static_cast<size_t>(k)].push_back(i);
    }
}

Player::Player(int sampleRate, uint32_t seed)
    : rate_(std::clamp(sampleRate, 8000, 384000)), fadeStep_(static_cast<float>(kChunk) / (0.008f * static_cast<float>(rate_))),
      ring_(kRing), random_(seed ? seed : 1), voices_(kSampleVoices), graphs_(kGraphVoices), channels_(kChannels) {
    reverb_.init(rate_);
    reverb_.mix = 1.0f;
    for (Channel& c : channels_) resetChannel(c);
}

Player::~Player() = default;

// ---- the control thread ------------------------------------------------------

uint64_t Player::frameAt(double seconds) const {
    return seconds > 0 ? static_cast<uint64_t>(std::min(seconds, 1e7) * rate_ + 0.5) : 0;
}

void Player::sweep() {
    std::erase_if(graphNotes_, [](const std::unique_ptr<GraphNote>& g) { return g->done.load(std::memory_order_acquire); });
}

bool Player::push(const Event& e) {
    const uint32_t w = written_.load(std::memory_order_relaxed);
    if (w - read_.load(std::memory_order_acquire) >= kRing) return false;
    ring_[w & (kRing - 1)] = e;
    written_.store(w + 1, std::memory_order_release);
    return true;
}

bool Player::program(double at, int channel, std::shared_ptr<const Instrument> instrument) {
    Event e;
    e.type = Event::Program;
    e.channel = static_cast<uint8_t>(std::clamp(channel, 0, kChannels - 1));
    e.frame = frameAt(at);
    e.pointer = instrument.get();
    if (!push(e)) return false;
    if (instrument && std::find(instruments_.begin(), instruments_.end(), instrument) == instruments_.end())
        instruments_.push_back(std::move(instrument));
    return true;
}

bool Player::noteOn(double at, int channel, uint32_t note, float key, float velocity) {
    Event e;
    e.type = Event::NoteOn;
    e.channel = static_cast<uint8_t>(std::clamp(channel, 0, kChannels - 1));
    e.frame = frameAt(at);
    e.note = note;
    e.a = std::clamp(key, 0.0f, 127.0f);
    e.b = std::clamp(velocity, 1.0f, 127.0f);
    return push(e);
}

bool Player::graphOn(double at, int channel, uint32_t note, std::shared_ptr<const broaudio::SynthGraph> graph,
                     const broaudio::SynthTrigger& trigger, float gain) {
    sweep();
    if (written_.load(std::memory_order_relaxed) - read_.load(std::memory_order_acquire) >= kRing) return false;
    auto g = std::make_unique<GraphNote>();
    g->voice = std::make_unique<broaudio::SynthVoice>(std::move(graph), rate_, trigger);
    Event e;
    e.type = Event::GraphOn;
    e.channel = static_cast<uint8_t>(std::clamp(channel, 0, kChannels - 1));
    e.frame = frameAt(at);
    e.note = note;
    e.a = gain;
    e.pointer = g.get();
    graphNotes_.push_back(std::move(g));
    return push(e);
}

bool Player::noteOff(double at, int channel, uint32_t note) {
    Event e;
    e.type = Event::NoteOff;
    e.channel = static_cast<uint8_t>(std::clamp(channel, 0, kChannels - 1));
    e.frame = frameAt(at);
    e.note = note;
    return push(e);
}

bool Player::controller(double at, int channel, int number, float value) {
    Event e;
    e.type = Event::Controller;
    e.channel = static_cast<uint8_t>(std::clamp(channel, 0, kChannels - 1));
    e.number = static_cast<uint8_t>(std::clamp(number, 0, 127));
    e.frame = frameAt(at);
    e.a = std::clamp(value, 0.0f, 127.0f);
    return push(e);
}

bool Player::bend(double at, int channel, float semitones) {
    Event e;
    e.type = Event::Bend;
    e.channel = static_cast<uint8_t>(std::clamp(channel, 0, kChannels - 1));
    e.frame = frameAt(at);
    e.a = std::clamp(semitones, -48.0f, 48.0f);
    return push(e);
}

bool Player::finish(double at) {
    Event e;
    e.type = Event::Finish;
    e.frame = frameAt(at);
    return push(e);
}

void Player::clear() {
    clearTo_.store(written_.load(std::memory_order_relaxed), std::memory_order_relaxed);
    clears_.fetch_add(1, std::memory_order_release);
    sweep();
}

void Player::setReverb(float room, float damping, float level) {
    room_.store(std::clamp(room, 0.0f, 1.0f), std::memory_order_relaxed);
    damping_.store(std::clamp(damping, 0.0f, 1.0f), std::memory_order_relaxed);
    reverbLevel_.store(std::clamp(level, 0.0f, 4.0f), std::memory_order_relaxed);
}

void Player::setMix(int channel, float level, float shift) {
    if (channel < 0 || channel >= kChannels) return;
    mix_[channel].level.store(std::clamp(level, 0.0f, 8.0f), std::memory_order_relaxed);
    mix_[channel].shift.store(std::clamp(shift, -2.0f, 2.0f), std::memory_order_relaxed);
}

// ---- events, on the audio thread ----------------------------------------------

float Player::random() noexcept {
    random_ ^= random_ << 13;
    random_ ^= random_ >> 17;
    random_ ^= random_ << 5;
    return static_cast<float>(random_ >> 8) * (1.0f / 16777216.0f);
}

void Player::resetChannel(Channel& c) noexcept {
    const Instrument* keep = c.instrument;
    c = Channel{};
    c.instrument = keep;
    c.controllers[7] = c.controllers[11] = 127;
    c.controllers[10] = 64;
    c.controllers[91] = 40;
    c.lastSwitch = keep ? keep->firstSwitch : -1;
    updateChannel(c);
}

void Player::updateChannel(Channel& c) noexcept {
    c.gain = square(c.controllers[7] / 127.0f) * square(c.controllers[11] / 127.0f);
    c.pan = std::clamp((c.controllers[10] - 64.0f) / 63.0f, -1.0f, 1.0f);
    c.send = c.controllers[91] / 127.0f;
}

void Player::take(uint64_t now) noexcept {
    uint32_t r = read_.load(std::memory_order_relaxed);
    if (const uint32_t k = clears_.load(std::memory_order_acquire); k != clearsSeen_) {
        clearsSeen_ = k;
        const uint32_t to = clearTo_.load(std::memory_order_relaxed);
        for (; static_cast<int32_t>(to - r) > 0; ++r) {
            const Event& e = ring_[r & (kRing - 1)];
            if (e.type == Event::GraphOn)
                const_cast<GraphNote*>(static_cast<const GraphNote*>(e.pointer))->done.store(true, std::memory_order_release);
        }
        silenceAll();
        for (Channel& c : channels_) resetChannel(c);
        finishing_ = false;
    }
    // Read after the clear, so that it is never behind where that led.
    const uint32_t w = written_.load(std::memory_order_acquire);
    for (; r != w; ++r) {
        const Event& e = ring_[r & (kRing - 1)];
        if (e.frame > now) break;
        apply(e);
    }
    read_.store(r, std::memory_order_release);
}

void Player::apply(const Event& e) noexcept {
    Channel& c = channels_[e.channel];
    switch (e.type) {
        case Event::Program:
            c.instrument = static_cast<const Instrument*>(e.pointer);
            c.lastSwitch = c.instrument ? c.instrument->firstSwitch : -1;
            break;
        case Event::NoteOn: start(e); break;
        case Event::GraphOn: startGraph(e); break;
        case Event::NoteOff:
            if (c.sounding) --c.sounding;
            for (GraphVoice& v : graphs_)
                if (v.note && v.id == e.note && v.channel == e.channel && !v.released) {
                    if (c.pedal) v.held = true;
                    else release(v);
                }
            if (c.pedal) {
                for (Voice& v : voices_)
                    if (v.region && v.note == e.note && v.channel == e.channel && !v.released) v.held = true;
            } else {
                releaseNote(e.channel, e.note);
            }
            break;
        case Event::Controller:
            c.controllers[e.number] = e.a;
            updateChannel(c);
            if (e.number == 64) {
                const bool down = e.a >= 64;
                if (c.pedal && !down) letGo(e.channel);
                c.pedal = down;
            }
            break;
        case Event::Bend: c.bend = e.a; break;
        case Event::Finish: finishing_ = true; break;
    }
}

void Player::start(const Event& e) noexcept {
    Channel& c = channels_[e.channel];
    if (!c.instrument) return;
    const int key = static_cast<int>(e.a + 0.5f);
    for (const Region& r : c.instrument->regions)
        if (r.switchLow >= 0 && key >= r.switchLow && key <= r.switchHigh) {
            c.lastSwitch = key;
            break;
        }
    startRegions(e.channel, e.note, e.a, e.b, false, 0);
    ++c.strokes[std::clamp(key, 0, 127)];
    ++c.sounding;
}

void Player::startRegions(int channel, uint32_t note, float key, float velocity, bool releasing, float heldFor) noexcept {
    Channel& c = channels_[static_cast<size_t>(channel)];
    if (!c.instrument) return;
    const int k = std::clamp(static_cast<int>(key + 0.5f), 0, 127);
    const float dice = random();
    for (const uint32_t index : c.instrument->byKey[static_cast<size_t>(k)]) {
        const Region& r = c.instrument->regions[index];
        if (!r.sample || (r.trigger == Trigger::Release) != releasing) continue;
        if (velocity < r.lowVelocity || velocity > r.highVelocity) continue;
        if (r.trigger == Trigger::First && c.sounding) continue;
        if (r.trigger == Trigger::Legato && !c.sounding) continue;
        if (dice < r.lowRandom || dice >= r.highRandom) continue;
        if (r.switchKey >= 0 && c.lastSwitch != static_cast<int>(r.switchKey)) continue;
        if (r.turns > 1) {
            // A release sample follows the stroke it ends.
            const int stroke = c.strokes[k] - (releasing ? 1 : 0);
            if (stroke % static_cast<int>(r.turns) != static_cast<int>(r.turn) - 1) continue;
        }
        bool open = true;
        for (const ControllerGate& g : r.gates) open = open && c.controllers[g.controller & 127] >= g.low && c.controllers[g.controller & 127] <= g.high;
        if (!open) continue;

        if (r.group != 0)
            for (Voice& v : voices_)
                if (v.region && v.channel == channel && v.note != note && v.region->silencedBy == r.group) v.dying = true;

        Voice& v = freeVoice();
        v = Voice{};
        v.region = &r;
        v.note = note;
        v.channel = static_cast<uint8_t>(channel);
        v.key = key;
        v.velocity = velocity;
        v.born = clock_;
        v.at = r.start;
        float level = fromDb(r.gain - r.releaseDecay * heldFor);
        const float byVelocity = square(velocity / 127.0f);
        level *= r.velocityTrack >= 0 ? 1.0f + r.velocityTrack * (byVelocity - 1.0f) : 1.0f + r.velocityTrack * byVelocity;
        if (velocity < r.fadeInHigh) level *= std::sqrt(std::clamp((velocity - r.fadeInLow) / std::max(1.0f, r.fadeInHigh - r.fadeInLow), 0.0f, 1.0f));
        if (velocity > r.fadeOutLow) level *= std::sqrt(std::clamp((r.fadeOutHigh - velocity) / std::max(1.0f, r.fadeOutHigh - r.fadeOutLow), 0.0f, 1.0f));
        v.level = level;
        v.amp = r.amp;
        v.mod = r.mod;
        if (r.holdPerKey != 0 || r.decayPerKey != 0) {
            v.amp.hold *= std::exp2(r.holdPerKey * (key - 60.0f));
            v.amp.decay *= std::exp2(r.decayPerKey * (key - 60.0f));
        }
        // A release sample is let go as it begins: its envelope is its length.
        if (releasing && r.loop == LoopMode::None) v.released = true;
    }
}

void Player::startGraph(const Event& e) noexcept {
    auto* note = const_cast<GraphNote*>(static_cast<const GraphNote*>(e.pointer));
    GraphVoice* best = nullptr;
    for (GraphVoice& v : graphs_) {
        if (!v.note) {
            best = &v;
            break;
        }
        // None is free: the one let go longest ago, or the oldest.
        if (!best || (v.released && !best->released) || (v.released == best->released && v.born < best->born)) best = &v;
    }
    if (best->note) best->note->done.store(true, std::memory_order_release);
    *best = GraphVoice{};
    best->note = note;
    best->id = e.note;
    best->channel = e.channel;
    best->gain = e.a;
    best->born = clock_;
    ++channels_[e.channel].sounding;
}

Player::Voice& Player::freeVoice() noexcept {
    Voice* best = nullptr;
    for (Voice& v : voices_) {
        if (!v.region) return v;
        if (!best || (v.released && !best->released) || (v.released == best->released && v.born < best->born)) best = &v;
    }
    return *best;
}

void Player::release(Voice& v) noexcept {
    v.released = true;
    v.held = false;
    if (v.region->loop == LoopMode::OneShot) return;
    if (v.ampState.stage < EnvelopeState::Release) v.ampState.stage = EnvelopeState::Release;
    if (v.modState.stage < EnvelopeState::Release) v.modState.stage = EnvelopeState::Release;
}

void Player::release(GraphVoice& v) noexcept {
    v.released = true;
    v.held = false;
    v.note->voice->release();
}

void Player::releaseNote(int channel, uint32_t note) noexcept {
    float key = -1, velocity = 0, seconds = 0;
    for (Voice& v : voices_) {
        if (!v.region || v.note != note || v.channel != channel || v.released) continue;
        key = v.key;
        velocity = v.velocity;
        seconds = std::max(seconds, v.seconds);
        release(v);
    }
    if (key >= 0) startRegions(channel, note, key, velocity, true, seconds);
}

void Player::letGo(int channel) noexcept {
    for (GraphVoice& v : graphs_)
        if (v.note && v.held && v.channel == channel) release(v);
    for (size_t i = 0; i < voices_.size(); ++i)
        if (voices_[i].region && voices_[i].held && voices_[i].channel == channel) releaseNote(channel, voices_[i].note);
}

void Player::silenceAll() noexcept {
    for (Voice& v : voices_) v.dying = true;
    for (GraphVoice& v : graphs_) v.dying = true;
}

// ---- sound ---------------------------------------------------------------------

void Player::advance(EnvelopeState& s, const Envelope& e, float seconds, bool linear) noexcept {
    // Several stages may pass within one chunk.
    for (int guard = 0; guard < 6; ++guard) {
        const auto wait = [&](float length, EnvelopeState::Stage next) {
            const float left = length - s.time;
            if (left > seconds) {
                s.time += seconds;
                return true;
            }
            seconds -= std::max(0.0f, left);
            s.time = 0;
            s.stage = next;
            return false;
        };
        const auto fall = [&](float length, float to) {
            if (length <= 0) return true;
            if (linear) s.level -= seconds / length;
            else s.level *= fromDb(-100.0f * seconds / length);
            return s.level <= to;
        };
        switch (s.stage) {
            case EnvelopeState::Delay:
                if (wait(e.delay, EnvelopeState::Attack)) return;
                break;
            case EnvelopeState::Attack:
                if (wait(e.attack, EnvelopeState::Hold)) {
                    s.level = s.time / e.attack;
                    return;
                }
                s.level = 1;
                break;
            case EnvelopeState::Hold:
                if (wait(e.hold, EnvelopeState::Decay)) return;
                break;
            case EnvelopeState::Decay:
                if (!fall(e.decay, e.sustain)) return;
                s.level = e.sustain;
                s.stage = !linear && e.sustain <= kSilence ? EnvelopeState::Done : EnvelopeState::Sustain;
                return;
            case EnvelopeState::Sustain: return;
            case EnvelopeState::Release:
                if (!fall(std::max(e.release, 0.004f), linear ? 0.0f : kSilence)) return;
                s.level = 0;
                s.stage = EnvelopeState::Done;
                return;
            case EnvelopeState::Done: s.level = 0; return;
        }
    }
}

float Player::modulation(const Voice& v, const Channel& c, ModDest dest) const noexcept {
    float sum = 0;
    const auto value = [&](const ModInput& in) {
        float x = 1;
        if (in.source < 128) x = c.controllers[in.source] / 127.0f;
        else if (in.source == kModVelocity) x = v.velocity / 127.0f;
        else if (in.source == kModKey) x = v.key / 127.0f;
        else if (in.source == kModPressure) x = c.pressure / 127.0f;
        else if (in.source == kModBend) x = std::clamp(c.bend / 4.0f + 0.5f, 0.0f, 1.0f);
        else return 1.0f;
        return shape(x, in);
    };
    for (const Modulator& m : v.region->modulators)
        if (m.dest == dest) sum += m.amount * value(m.in) * value(m.scale);
    return sum;
}

void Player::mixVoice(Voice& v, float* left, float* right, int frames) noexcept {
    const Region& r = *v.region;
    const Channel& c = channels_[v.channel];
    const Sample& s = *r.sample;
    const float dt = static_cast<float>(frames) / static_cast<float>(rate_);
    const bool modulated = !r.modulators.empty();
    const auto by = [&](ModDest d) { return modulated ? modulation(v, c, d) : 0.0f; };

    advance(v.ampState, v.amp, dt, false);
    advance(v.modState, v.mod, dt, true);
    v.seconds += dt;
    const float env = v.modState.level;
    float vibrato = 0, lfo = 0;
    if (v.seconds > r.vibratoDelay) {
        v.vibratoPhase += (r.vibratoRate > 0 ? r.vibratoRate : 5.5f) * dt;
        v.vibratoPhase -= std::floor(v.vibratoPhase);
        vibrato = std::sin(2 * kPi * v.vibratoPhase);
    }
    if (r.lfoRate > 0 && v.seconds > r.lfoDelay) {
        v.lfoPhase += r.lfoRate * dt;
        v.lfoPhase -= std::floor(v.lfoPhase);
        lfo = std::sin(2 * kPi * v.lfoPhase);
    }

    const float cents = (v.key - r.rootKey) * r.keyTrack + r.tune + c.bend * 100.0f + env * (r.modToPitch + by(ModDest::EnvPitch)) +
                        vibrato * (r.vibratoPitch + r.wheelVibrato * c.controllers[1] / 127.0f + by(ModDest::VibratoPitch)) +
                        lfo * (r.lfoPitch + by(ModDest::LfoPitch)) + by(ModDest::Pitch);
    const double step = s.rate / rate_ * std::exp2(static_cast<double>(cents) / 1200.0);

    float gain = v.level * v.ampState.level * c.gain * mix_[v.channel].level.load(std::memory_order_relaxed);
    if (modulated || r.lfoGain != 0) gain *= fromDb(by(ModDest::Gain) + lfo * (r.lfoGain + by(ModDest::LfoGain)));
    if (v.dying) gain = 0;
    const float pan = std::clamp(r.pan + c.pan + mix_[v.channel].shift.load(std::memory_order_relaxed) + by(ModDest::Pan), -1.0f, 1.0f);
    float toLeft, toRight;
    if (s.channels == 2) {
        toLeft = gain * std::min(1.0f, 1.0f - pan);
        toRight = gain * std::min(1.0f, 1.0f + pan);
    } else {
        toLeft = gain * std::cos((pan + 1.0f) * kPi / 4);
        toRight = gain * std::sin((pan + 1.0f) * kPi / 4);
    }
    if (!v.primed) {
        v.primed = true;
        if (r.amp.attack <= 0 && r.amp.delay <= 0) v.left = toLeft, v.right = toRight;
    }

    float plane[2][kChunk];
    float* const out[2] = {plane[0], plane[1]};
    const bool looping = r.loopEnd > r.loopStart + 1 && (r.loop == LoopMode::Forever || (r.loop == LoopMode::WhileHeld && !v.released));
    const bool more = s.s16 ? readSample(s.s16, 1.0f / 32768.0f, s.channels, r, looping, v.at, step, out, frames)
                            : readSample(s.f32, 1.0f, s.channels, r, looping, v.at, step, out, frames);

    if (r.filter != FilterType::None) {
        const float move = r.cutoffKeyTrack * (v.key - 60.0f) + r.cutoffVelocity * v.velocity / 127.0f + env * (r.modToCutoff + by(ModDest::EnvCutoff)) +
                           lfo * (r.lfoCutoff + by(ModDest::LfoCutoff)) + by(ModDest::Cutoff);
        const float hz = std::clamp(r.cutoff * std::exp2(move / 1200.0f), 10.0f, 0.45f * static_cast<float>(rate_));
        if (r.filter != FilterType::LowPass || hz < 18000.0f) {
            const float g = std::tan(kPi * hz / static_cast<float>(rate_));
            const float k = 1.0f / std::max(0.3f, 0.707f * fromDb(r.resonance + by(ModDest::Resonance)));
            const float a1 = 1.0f / (1.0f + g * (g + k)), a2 = g * a1, a3 = g * a2;
            for (int ch = 0; ch < s.channels; ++ch) {
                Filter f = v.filter[ch];
                for (int i = 0; i < frames; ++i) {
                    const float x = plane[ch][i], v3 = x - f.low;
                    const float band = a1 * f.band + a2 * v3, low = f.low + a2 * f.band + a3 * v3;
                    f.band = 2.0f * band - f.band;
                    f.low = 2.0f * low - f.low;
                    plane[ch][i] = r.filter == FilterType::LowPass ? low : r.filter == FilterType::BandPass ? k * band : x - k * band - low;
                }
                if (std::fabs(f.low) < 1e-20f) f.low = 0;
                if (std::fabs(f.band) < 1e-20f) f.band = 0;
                v.filter[ch] = f;
            }
        }
    }

    const float* second = s.channels == 2 ? plane[1] : plane[0];
    // A voice that is cut short takes 8 ms, not one chunk.
    float dl = (toLeft - v.left) / static_cast<float>(frames), dr = (toRight - v.right) / static_cast<float>(frames);
    if (v.dying) {
        const float share = std::min(1.0f, fadeStep_ * static_cast<float>(frames) / kChunk) / static_cast<float>(frames);
        dl = -v.left * share;
        dr = -v.right * share;
    }
    for (int i = 0; i < frames; ++i) {
        v.left += dl;
        v.right += dr;
        const float l = plane[0][i] * v.left, rr = second[i] * v.right;
        left[i] += l;
        right[i] += rr;
        wet_[i * 2] += l * c.send;
        wet_[i * 2 + 1] += rr * c.send;
    }
    const bool gone = v.dying && std::fabs(v.left) + std::fabs(v.right) < 1e-4f;
    if (!more || gone || v.ampState.stage == EnvelopeState::Done) v.region = nullptr;
}

void Player::mixGraph(GraphVoice& v, float* left, float* right, int frames) noexcept {
    const Channel& c = channels_[v.channel];
    float mono[kChunk];
    v.note->voice->render(mono, frames, true);
    const Mix& m = mix_[v.channel];
    const float gain = v.gain * c.gain * m.level.load(std::memory_order_relaxed);
    const float pan = std::clamp(c.pan + m.shift.load(std::memory_order_relaxed), -1.0f, 1.0f);
    const float toLeft = gain * std::cos((pan + 1.0f) * kPi / 4), toRight = gain * std::sin((pan + 1.0f) * kPi / 4);
    if (!v.primed) v.primed = true, v.left = toLeft, v.right = toRight;
    float dl = (toLeft - v.left) / static_cast<float>(frames), dr = (toRight - v.right) / static_cast<float>(frames);
    if (v.dying) {
        const float share = std::min(1.0f, fadeStep_ * static_cast<float>(frames) / kChunk) / static_cast<float>(frames);
        dl = -v.left * share;
        dr = -v.right * share;
    }
    for (int i = 0; i < frames; ++i) {
        v.left += dl;
        v.right += dr;
        const float l = mono[i] * v.left, r = mono[i] * v.right;
        left[i] += l;
        right[i] += r;
        wet_[i * 2] += l * c.send;
        wet_[i * 2 + 1] += r * c.send;
    }
    const bool gone = v.dying && std::fabs(v.left) + std::fabs(v.right) < 1e-4f;
    if (gone || v.note->voice->finished()) {
        v.note->done.store(true, std::memory_order_release);
        v.note = nullptr;
    }
}

int Player::mix(float* left, float* right, int frames) noexcept {
    std::memset(wet_, 0, sizeof(float) * 2 * static_cast<size_t>(frames));
    int count = 0;
    for (Voice& v : voices_)
        if (v.region) ++count, mixVoice(v, left, right, frames);
    for (GraphVoice& v : graphs_)
        if (v.note) ++count, mixGraph(v, left, right, frames);
    if (count) quietSince_ = clock_;
    const float level = reverbLevel_.load(std::memory_order_relaxed);
    if (level > 0 && static_cast<double>(clock_ - quietSince_) < kTailSeconds * rate_) {
        reverb_.roomSize = 0.7f + 0.28f * room_.load(std::memory_order_relaxed);
        reverb_.damping = damping_.load(std::memory_order_relaxed);
        reverb_.processStereo(wet_, frames);
        for (int i = 0; i < frames; ++i) {
            left[i] += wet_[i * 2] * level;
            right[i] += wet_[i * 2 + 1] * level;
        }
    }
    return count;
}

bool Player::render(float* left, float* right, int frames) noexcept {
    std::memset(left, 0, sizeof(float) * static_cast<size_t>(frames));
    std::memset(right, 0, sizeof(float) * static_cast<size_t>(frames));
    int count = 0;
    for (int done = 0; done < frames;) {
        take(clock_);
        int n = std::min(kChunk, frames - done);
        const uint32_t r = read_.load(std::memory_order_relaxed);
        if (r != written_.load(std::memory_order_acquire)) {
            const uint64_t next = ring_[r & (kRing - 1)].frame;
            if (next > clock_) n = static_cast<int>(std::min<uint64_t>(static_cast<uint64_t>(n), next - clock_));
        }
        count = mix(left + done, right + done, n);
        clock_ += static_cast<uint64_t>(n);
        done += n;
    }
    position_.store(clock_, std::memory_order_release);
    sounding_.store(count, std::memory_order_relaxed);
    return !(finishing_ && !count && static_cast<double>(clock_ - quietSince_) >= kTailSeconds * rate_);
}

float graphLevel(const std::shared_ptr<const broaudio::SynthGraph>& graph, const broaudio::SynthTrigger& trigger, float hold) {
    constexpr int kRate = 48000, kBlock = 480;
    broaudio::SynthVoice voice(graph, kRate, trigger);
    // One pole at 150 Hz takes off the lows.
    const float a = std::exp(-2 * kPi * 150.0f / kRate);
    float low = 0, out[kBlock], window[10] = {}, sum = 0, most = 0;
    const int blocks = std::clamp(static_cast<int>(hold * kRate / kBlock), 10, 500);
    for (int b = 0; b < blocks && !voice.finished(); ++b) {
        voice.render(out, kBlock, true);
        float energy = 0;
        for (const float x : out) {
            low = a * low + (1 - a) * x;
            energy += square(x - low);
        }
        sum += energy - window[b % 10];
        window[b % 10] = energy;
        most = std::max(most, sum);
    }
    return std::sqrt(most / (10.0f * kBlock));
}

}  // namespace bro::score
