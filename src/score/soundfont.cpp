// SoundFont 2.04, and SoundFont 3, which is the same with each sample an Ogg
// Vorbis file. Everything is read out of the file's bytes, bounds checked;
// samples stay in place (sf2) or are decoded when a preset first wants them.

#include "broaudio/io/audio_file.h"
#include "score/instrument.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <map>

namespace bro::score {

namespace {

enum Gen : int {
    kStart = 0, kEnd = 1, kLoopStart = 2, kLoopEnd = 3, kStartCoarse = 4, kLfoPitch = 5, kVibPitch = 6, kEnvPitch = 7, kCutoff = 8,
    kResonance = 9, kLfoCutoff = 10, kEnvCutoff = 11, kEndCoarse = 12, kLfoGain = 13, kPan = 17, kLfoDelay = 21, kLfoRate = 22,
    kVibDelay = 23, kVibRate = 24, kModDelay = 25, kModAttack = 26, kModHold = 27, kModDecay = 28, kModSustain = 29, kModRelease = 30,
    kAmpDelay = 33, kAmpAttack = 34, kAmpHold = 35, kAmpDecay = 36, kAmpSustain = 37, kAmpRelease = 38, kKeyToHold = 39, kKeyToDecay = 40,
    kInstrument = 41, kKeyRange = 43, kVelRange = 44, kLoopStartCoarse = 45, kFixedKey = 46, kFixedVelocity = 47, kAttenuation = 48,
    kLoopEndCoarse = 50, kCoarseTune = 51, kFineTune = 52, kSampleId = 53, kSampleModes = 54, kScaleTuning = 56, kExclusive = 57,
    kRootKey = 58, kGenCount = 61
};

struct Bytes {
    const uint8_t* p = nullptr;
    size_t n = 0;
    uint16_t u16(size_t at) const { return at + 2 <= n ? static_cast<uint16_t>(p[at] | p[at + 1] << 8) : uint16_t{0}; }
    int16_t s16(size_t at) const { return static_cast<int16_t>(u16(at)); }
    uint32_t u32(size_t at) const { return static_cast<uint32_t>(u16(at)) | static_cast<uint32_t>(u16(at + 2)) << 16; }
    std::string text(size_t at, size_t length) const {
        std::string s;
        for (size_t i = at; i < at + length && i < n && p[i]; ++i) s += p[i] < 128 && p[i] >= 32 ? static_cast<char>(p[i]) : '?';
        while (!s.empty() && s.back() == ' ') s.pop_back();
        return s;
    }
};

struct RawMod {
    uint16_t source = 0, dest = 0, scale = 0;
    int16_t amount = 0;
    bool same(const RawMod& o) const { return source == o.source && dest == o.dest && scale == o.scale; }
};

struct Zone {
    int16_t gen[kGenCount] = {};
    bool set[kGenCount] = {};
    int lowKey = 0, highKey = 127, lowVelocity = 0, highVelocity = 127;
    std::vector<RawMod> mods;
};

float seconds(int timecents) { return timecents <= -11000 ? 0.0f : std::exp2(static_cast<float>(timecents) / 1200.0f); }
float hertz(int cents) { return 8.176f * std::exp2(static_cast<float>(cents) / 1200.0f); }

bool input(uint16_t raw, ModInput& in) {
    const int index = raw & 127;
    if (raw & 128) in.source = static_cast<uint8_t>(index);
    else if (index == 0) in.source = kModOne;
    else if (index == 2) in.source = kModVelocity;
    else if (index == 3) in.source = kModKey;
    else if (index == 10 || index == 13) in.source = kModPressure;
    else if (index == 14) in.source = kModBend;
    else return false;
    in.falling = raw & 256;
    in.bipolar = raw & 512;
    const int curve = raw >> 10;
    if (curve > 3) return false;
    in.curve = static_cast<ModCurve>(curve);
    return true;
}

bool destination(int gen, float amount, Modulator& m) {
    m.amount = amount;
    switch (gen) {
        case kAttenuation: m.dest = ModDest::Gain; m.amount = -amount / 10; return true;
        case kPan: m.dest = ModDest::Pan; m.amount = amount / 500; return true;
        case kCutoff: m.dest = ModDest::Cutoff; return true;
        case kResonance: m.dest = ModDest::Resonance; m.amount = amount / 10; return true;
        case kLfoPitch: m.dest = ModDest::LfoPitch; return true;
        case kVibPitch: m.dest = ModDest::VibratoPitch; return true;
        case kEnvPitch: m.dest = ModDest::EnvPitch; return true;
        case kLfoCutoff: m.dest = ModDest::LfoCutoff; return true;
        case kEnvCutoff: m.dest = ModDest::EnvCutoff; return true;
        case kLfoGain: m.dest = ModDest::LfoGain; m.amount = amount / 10; return true;
        case kFineTune: m.dest = ModDest::Pitch; return true;
        case kCoarseTune: m.dest = ModDest::Pitch; m.amount = amount * 100; return true;
        default: return false;
    }
}

}  // namespace

struct SoundFont::Data {
    std::shared_ptr<const std::vector<uint8_t>> file;
    Bytes samples, phdr, pbag, pmod, pgen, inst, ibag, imod, igen, shdr;
    std::map<uint32_t, std::shared_ptr<const Sample>> decoded;

    static void read(Zone& z, const Bytes& bags, const Bytes& gens, const Bytes& mods, size_t bag) {
        const size_t g0 = bags.u16(bag * 4), g1 = std::min<size_t>(bags.u16(bag * 4 + 4), gens.n / 4);
        for (size_t g = g0; g < g1; ++g) {
            const int op = gens.u16(g * 4);
            if (op == kKeyRange || op == kVelRange) {
                const uint16_t v = gens.u16(g * 4 + 2);
                (op == kKeyRange ? z.lowKey : z.lowVelocity) = v & 255;
                (op == kKeyRange ? z.highKey : z.highVelocity) = v >> 8;
            } else if (op < kGenCount) {
                z.gen[op] = gens.s16(g * 4 + 2);
                z.set[op] = true;
            }
        }
        const size_t m0 = bags.u16(bag * 4 + 2), m1 = std::min<size_t>(bags.u16(bag * 4 + 6), mods.n / 10);
        for (size_t m = m0; m < m1; ++m) {
            RawMod r;
            r.source = mods.u16(m * 10);
            r.dest = mods.u16(m * 10 + 2);
            r.amount = mods.s16(m * 10 + 4);
            r.scale = mods.u16(m * 10 + 6);
            const auto at = std::find_if(z.mods.begin(), z.mods.end(), [&](const RawMod& o) { return o.same(r); });
            if (at == z.mods.end()) z.mods.push_back(r);
            else *at = r;
        }
    }

    // The zones of bags [from, to), each over the global one, which is a first
    // zone that names no `target`.
    static std::vector<Zone> zones(const Bytes& bags, const Bytes& gens, const Bytes& mods, size_t from, size_t to, int target, const Zone& base) {
        std::vector<Zone> out;
        Zone global = base;
        to = std::min(to, bags.n / 4 ? bags.n / 4 - 1 : 0);
        for (size_t b = from; b < to; ++b) {
            Zone z = global;
            read(z, bags, gens, mods, b);
            if (z.set[target]) out.push_back(std::move(z));
            else if (b == from) global = std::move(z);
        }
        return out;
    }

    std::shared_ptr<const Sample> sample(uint32_t id, std::string& err) {
        if (const auto it = decoded.find(id); it != decoded.end()) return it->second;
        const size_t h = size_t{id} * 46;
        const uint32_t start = shdr.u32(h + 20), end = shdr.u32(h + 24);
        const int type = shdr.u16(h + 44);
        auto s = std::make_shared<Sample>();
        if (type & 0x10) {
            if (start < end && end <= samples.n) {
                auto audio = std::make_shared<broaudio::AudioFileData>(broaudio::loadAudioFileFromMemory(samples.p + start, end - start));
                if (!audio->valid() || audio->channels > 2) {
                    err = "the sample '" + shdr.text(h, 20) + "' does not decode" + (audio->error.empty() ? "" : ": " + audio->error);
                    return nullptr;
                }
                s->f32 = audio->samples.data();
                s->channels = audio->channels;
                s->frames = static_cast<uint32_t>(audio->numFrames);
                s->rate = audio->sampleRate;
                s->owner = audio;
            }
        } else if (!(type & 0x8000) && start < end && size_t{end} * 2 <= samples.n) {
            s->s16 = reinterpret_cast<const int16_t*>(samples.p) + start;
            s->frames = end - start;
            s->rate = std::clamp<uint32_t>(shdr.u32(h + 36), 400, 384000);
            s->owner = file;
        }
        decoded[id] = s->frames ? s : nullptr;
        return decoded[id];
    }
};

std::shared_ptr<SoundFont> SoundFont::open(std::vector<uint8_t> bytes, std::string& err) {
    static_assert(std::endian::native == std::endian::little);
    auto d = std::make_shared<Data>();
    d->file = std::make_shared<const std::vector<uint8_t>>(std::move(bytes));
    const Bytes all{d->file->data(), d->file->size()};
    if (all.n < 12 || std::memcmp(all.p, "RIFF", 4) != 0 || std::memcmp(all.p + 8, "sfbk", 4) != 0) {
        err = "not a SoundFont file";
        return nullptr;
    }
    auto font = std::make_shared<SoundFont>();
    const std::map<std::string, Bytes*> wanted = {{"smpl", &d->samples}, {"phdr", &d->phdr}, {"pbag", &d->pbag}, {"pmod", &d->pmod}, {"pgen", &d->pgen},
                                                  {"inst", &d->inst},    {"ibag", &d->ibag}, {"imod", &d->imod}, {"igen", &d->igen}, {"shdr", &d->shdr}};
    for (size_t at = 12; at + 8 <= all.n;) {
        const std::string id(reinterpret_cast<const char*>(all.p + at), 4);
        const size_t size = std::min<size_t>(all.u32(at + 4), all.n - at - 8);
        if (id == "LIST") {
            at += 12;  // into it
            continue;
        }
        const Bytes chunk{all.p + at + 8, size};
        if (const auto w = wanted.find(id); w != wanted.end()) *w->second = chunk;
        else if (id == "INAM") font->name_ = chunk.text(0, size);
        at += 8 + size + (size & 1);
    }
    if (d->phdr.n < 76 || d->inst.n < 44 || d->shdr.n < 92 || !d->samples.n || reinterpret_cast<uintptr_t>(d->samples.p) % 2) {
        err = "the SoundFont has no presets, instruments or samples";
        return nullptr;
    }
    for (size_t p = 0; p + 1 < d->phdr.n / 38; ++p)
        font->presets_.push_back({d->phdr.text(p * 38, 20), d->phdr.u16(p * 38 + 22), d->phdr.u16(p * 38 + 20)});
    font->d_ = std::move(d);
    return font;
}

std::shared_ptr<const Instrument> SoundFont::instrument(size_t preset, std::string& err) {
    if (preset >= presets_.size()) {
        err = "there is no such preset";
        return nullptr;
    }
    Data& d = *d_;
    auto out = std::make_shared<Instrument>();
    out->name = presets_[preset].name;

    Zone defaults;
    for (const int g : {kLfoDelay, kVibDelay, kModDelay, kModAttack, kModHold, kModDecay, kModRelease, kAmpDelay, kAmpAttack, kAmpHold, kAmpDecay, kAmpRelease})
        defaults.gen[g] = -12000;
    defaults.gen[kCutoff] = 13500;
    defaults.gen[kScaleTuning] = 100;
    defaults.gen[kRootKey] = defaults.gen[kFixedKey] = defaults.gen[kFixedVelocity] = -1;
    // Of the standard's own modulators these two have a field of a region; the
    // volume, expression, pan and bend are the channel's.
    constexpr RawMod kByVelocity{0x0502, kAttenuation, 0, 960}, kByWheel{0x0081, kVibPitch, 0, 50};
    defaults.mods = {kByVelocity, kByWheel};

    const size_t h = preset * 38;
    for (const Zone& pz : Data::zones(d.pbag, d.pgen, d.pmod, d.phdr.u16(h + 24), d.phdr.u16(h + 38 + 24), kInstrument, Zone{})) {
        const size_t inst = static_cast<uint16_t>(pz.gen[kInstrument]);
        if (inst + 1 >= d.inst.n / 22) continue;
        for (const Zone& iz : Data::zones(d.ibag, d.igen, d.imod, d.inst.u16(inst * 22 + 20), d.inst.u16(inst * 22 + 42), kSampleId, defaults)) {
            const uint32_t id = static_cast<uint16_t>(iz.gen[kSampleId]);
            if (size_t{id} + 1 >= d.shdr.n / 46) continue;
            Region r;
            r.lowKey = static_cast<float>(std::max(pz.lowKey, iz.lowKey));
            r.highKey = static_cast<float>(std::min(pz.highKey, iz.highKey));
            r.lowVelocity = static_cast<float>(std::max(pz.lowVelocity, iz.lowVelocity));
            r.highVelocity = static_cast<float>(std::min(pz.highVelocity, iz.highVelocity));
            if (r.lowKey > r.highKey || r.lowVelocity > r.highVelocity) continue;
            r.sample = d.sample(id, err);
            if (!err.empty()) return nullptr;
            if (!r.sample) continue;

            const auto g = [&](int op) { return iz.gen[op] + pz.gen[op]; };
            const auto cents = [&](int op) { return static_cast<float>(g(op)); };
            const size_t sh = size_t{id} * 46;
            const bool packed = d.shdr.u16(sh + 44) & 0x10;
            const int64_t base = packed ? 0 : d.shdr.u32(sh + 20), frames = r.sample->frames;
            const auto place = [&](int64_t at, int fine, int coarse) {
                return static_cast<uint32_t>(std::clamp<int64_t>(at + iz.gen[fine] + int64_t{32768} * iz.gen[coarse], 0, frames));
            };
            r.start = place(0, kStart, kStartCoarse);
            r.end = place(frames, kEnd, kEndCoarse);
            r.loopStart = place(d.shdr.u32(sh + 28) - base, kLoopStart, kLoopStartCoarse);
            r.loopEnd = std::min(r.end, place(d.shdr.u32(sh + 32) - base, kLoopEnd, kLoopEndCoarse));
            const int mode = iz.gen[kSampleModes] & 3;
            r.loop = mode == 1 ? LoopMode::Forever : mode == 3 ? LoopMode::WhileHeld : LoopMode::None;

            const int pitch = d.shdr.p[sh + 40];
            r.rootKey = static_cast<float>(iz.gen[kRootKey] >= 0 ? iz.gen[kRootKey] : pitch > 127 ? 60 : pitch);
            r.keyTrack = cents(kScaleTuning);
            r.tune = 100 * cents(kCoarseTune) + cents(kFineTune) + static_cast<float>(static_cast<int8_t>(d.shdr.p[sh + 41]));
            if (iz.gen[kFixedKey] >= 0) {
                r.tune += (static_cast<float>(iz.gen[kFixedKey]) - r.rootKey) * r.keyTrack;
                r.keyTrack = 0;
            }
            // Players play an attenuation at 0.4 of what it says, as the first
            // hardware did and fonts are made for.
            r.gain = -0.04f * std::max(0.0f, cents(kAttenuation));
            r.pan = std::clamp(cents(kPan) / 500, -1.0f, 1.0f);

            r.amp = {seconds(g(kAmpDelay)), seconds(g(kAmpAttack)), seconds(g(kAmpHold)), seconds(g(kAmpDecay)),
                     std::pow(10.0f, -std::clamp(cents(kAmpSustain), 0.0f, 1440.0f) / 200), seconds(g(kAmpRelease))};
            r.mod = {seconds(g(kModDelay)), seconds(g(kModAttack)), seconds(g(kModHold)), seconds(g(kModDecay)),
                     1 - std::clamp(cents(kModSustain), 0.0f, 1000.0f) / 1000, seconds(g(kModRelease))};
            r.holdPerKey = -cents(kKeyToHold) / 1200;
            r.decayPerKey = -cents(kKeyToDecay) / 1200;
            r.modToPitch = cents(kEnvPitch);
            r.modToCutoff = cents(kEnvCutoff);
            r.vibratoDelay = seconds(g(kVibDelay));
            r.vibratoRate = hertz(g(kVibRate));
            r.vibratoPitch = cents(kVibPitch);
            r.lfoDelay = seconds(g(kLfoDelay));
            r.lfoRate = hertz(g(kLfoRate));
            r.lfoPitch = cents(kLfoPitch);
            r.lfoCutoff = cents(kLfoCutoff);
            r.lfoGain = cents(kLfoGain) / 10;
            r.cutoff = hertz(std::clamp(g(kCutoff), 1500, 13500));
            r.resonance = std::clamp(cents(kResonance), 0.0f, 960.0f) / 10;
            r.group = r.silencedBy = static_cast<float>(iz.gen[kExclusive]);

            r.velocityTrack = 0;
            r.wheelVibrato = 0;
            std::vector<RawMod> mods = iz.mods;
            mods.insert(mods.end(), pz.mods.begin(), pz.mods.end());
            for (const RawMod& raw : mods) {
                if (raw.same(kByVelocity)) {
                    r.velocityTrack += static_cast<float>(raw.amount) / 960;
                    continue;
                }
                if (raw.same(kByWheel)) {
                    r.wheelVibrato += raw.amount;
                    continue;
                }
                const int cc = raw.source & 128 ? raw.source & 127 : -1;
                if ((cc == 7 || cc == 11) && raw.dest == kAttenuation) continue;
                if (cc == 10 && raw.dest == kPan) continue;
                Modulator m;
                if (raw.amount && input(raw.source, m.in) && input(raw.scale, m.scale) && destination(raw.dest, raw.amount, m)) r.modulators.push_back(m);
            }
            if (iz.gen[kFixedVelocity] > 0) {
                r.gain += 40 * r.velocityTrack * std::log10(static_cast<float>(iz.gen[kFixedVelocity]) / 127);
                r.velocityTrack = 0;
            }
            const bool cutoffMoves = std::any_of(r.modulators.begin(), r.modulators.end(), [](const Modulator& m) { return m.dest == ModDest::Cutoff; });
            if (r.cutoff < 18000 || cutoffMoves || r.modToCutoff < 0) r.filter = FilterType::LowPass;
            out->regions.push_back(std::move(r));
        }
    }
    if (out->regions.empty()) {
        err = "the preset '" + out->name + "' has no samples";
        return nullptr;
    }
    out->finish();
    return out;
}

}  // namespace bro::score
