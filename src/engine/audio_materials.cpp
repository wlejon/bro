#include "engine/audio_materials.h"

#include "util/log.h"
#include <broaudio/ear/ear.h>

#include <algorithm>
#include <cmath>
#include <complex>

namespace bro::engine {

namespace {

// Archetype 0: Modal (steel, wood, plastic, bells) — 8 inharmonic modes +
// Hertzian strike nonlinearity + stick-slip chattering slide + roll + fracture.
const char* kModalBodyGraphJson = R"({
    "nodes": {
        "imp": { "type": "excite", "channel": "impact", "attack": 0.0004, "decay": 0.0035 },
        "sl":  { "type": "excite", "channel": "slide",  "attack": 0.015,  "decay": 0.05 },
        "rl":  { "type": "excite", "channel": "roll",   "attack": 0.025,  "decay": 0.08 },
        "fr":  { "type": "excite", "channel": "fracture", "attack": 0.0003, "decay": 0.05 },
        "nw":  { "type": "noise", "color": "white" },
        "np":  { "type": "noise", "color": "pink" },
        "impBurst": { "type": "mul", "a": "nw", "b": "imp" },
        "impLp":    { "type": "filter", "mode": "lowpass", "input": "impBurst", "cutoff": 3000, "q": 0.85 },
        "impMix":   { "type": "mix", "inputs": [
            { "node": "impLp", "weight": 0.85 },
            { "node": "imp",   "weight": 0.35 }
        ] },
        "impShp":   { "type": "shaper", "mode": "tanh", "input": "impMix", "drive": 1.35 },
        "hit":      { "type": "excite", "channel": "impact", "attack": 0.00002, "decay": 0.0002 },
        "hitLp":    { "type": "filter", "mode": "lowpass", "input": "hit", "cutoff": 3000, "q": 0.85 },
        "resIn":    { "type": "mix", "inputs": [
            { "node": "hitLp",  "weight": 0.3 },
            { "node": "impShp", "weight": 0.1 },
            { "node": "imp",    "weight": 0.4 }
        ] },
        "impTr":    { "type": "mix", "inputs": [
            { "node": "hitLp",  "weight": 0.3 },
            { "node": "impLp",  "weight": 0.6 }
        ] },
        "res": { "type": "resonator", "input": "resIn", "freq": 420, "modes": [
            { "ratio": 1.00, "decay": 0.22, "gain": 0.65 },
            { "ratio": 1.58, "decay": 0.16, "gain": 0.48 },
            { "ratio": 2.31, "decay": 0.11, "gain": 0.34 },
            { "ratio": 3.12, "decay": 0.08, "gain": 0.24 },
            { "ratio": 4.08, "decay": 0.055, "gain": 0.16 },
            { "ratio": 5.21, "decay": 0.035, "gain": 0.10 },
            { "ratio": 6.48, "decay": 0.024, "gain": 0.07 },
            { "ratio": 7.85, "decay": 0.016, "gain": 0.045 }
        ] },
        "slImp": { "type": "impulses", "shape": "decay", "rate": 65, "jitter": 0.85, "length": 0.004, "ampJitter": 0.7 },
        "slTex": { "type": "mix", "inputs": [
            { "node": "np",    "weight": 0.72 },
            { "node": "slImp", "weight": 0.45 }
        ] },
        "slSrc": { "type": "mul", "a": "slTex", "b": "sl" },
        "slBp":  { "type": "filter", "mode": "bandpass", "input": "slSrc", "cutoff": 1400, "q": 2.0 },
        "rlSrc": { "type": "mul", "a": "np", "b": "rl" },
        "rlLp":  { "type": "filter", "mode": "lowpass", "input": "rlSrc", "cutoff": 240, "q": 1.1 },
        "frSrc": { "type": "mul", "a": "nw", "b": "fr" },
        "frBp":  { "type": "filter", "mode": "bandpass", "input": "frSrc", "cutoff": 2400, "q": 1.3 },
        "stopV":  { "type": "excite", "channel": "impact", "attack": 0.0005, "decay": 0.01 },
        "stopLp": { "type": "filter", "mode": "lowpass", "input": "stopV", "cutoff": 2000, "q": 0.5 },
        "stopHp": { "type": "filter", "mode": "highpass", "input": "stopLp", "cutoff": 160, "q": 0.6 },
        "out": { "type": "mix", "inputs": [
            { "node": "res",   "weight": 0.75 },
            { "node": "impTr", "weight": 0.45 },
            { "node": "slBp",  "weight": 0.55 },
            { "node": "rlLp",  "weight": 0.55 },
            { "node": "frBp",  "weight": 0.70 },
            { "node": "stopHp", "weight": 0.0 }
        ] }
    },
    "output": "out"
})";

// Archetype 1: Masonry (concrete, stone, asphalt, earth) — granular noise crunch
// + nonlinear sub-bass thump + heavily damped modes (zero drum ring!) + multi-stage
// stochastic crackle spray on fracture.
const char* kMasonryBodyGraphJson = R"({
    "nodes": {
        "imp": { "type": "excite", "channel": "impact", "attack": 0.0004, "decay": 0.012 },
        "sl":  { "type": "excite", "channel": "slide",  "attack": 0.018,  "decay": 0.055 },
        "rl":  { "type": "excite", "channel": "roll",   "attack": 0.025,  "decay": 0.09 },
        "fr":  { "type": "excite", "channel": "fracture", "attack": 0.0005, "decay": 0.18 },
        "nw":  { "type": "noise", "color": "white" },
        "np":  { "type": "noise", "color": "pink" },
        "nb":  { "type": "noise", "color": "brown" },
        "impImp":   { "type": "impulses", "shape": "decay", "rate": 150, "jitter": 0.9, "length": 0.0045, "ampJitter": 0.75 },
        "impTex":   { "type": "mix", "inputs": [
            { "node": "np",     "weight": 0.85 },
            { "node": "impImp", "weight": 0.65 }
        ] },
        "impBurst": { "type": "mul", "a": "impTex", "b": "imp" },
        "impLp":    { "type": "filter", "mode": "lowpass", "input": "impBurst", "cutoff": 2400, "q": 0.7 },
        "hit":      { "type": "excite", "channel": "impact", "attack": 0.00002, "decay": 0.0002 },
        "hitLp":    { "type": "filter", "mode": "lowpass", "input": "hit", "cutoff": 2400, "q": 0.7 },
        "resIn":    { "type": "mix", "inputs": [
            { "node": "hitLp", "weight": 0.3 },
            { "node": "impLp", "weight": 0.1 }
        ] },
        "subSrc":   { "type": "mix", "inputs": [ { "node": "hit", "weight": 0.5 } ] },
        "subLp":    { "type": "filter", "mode": "lowpass", "input": "subSrc", "cutoff": 160, "q": 0.8 },
        "subShp":   { "type": "shaper", "mode": "tanh", "input": "subLp", "drive": 2.2 },
        "subHp":    { "type": "filter", "mode": "highpass", "input": "subShp", "cutoff": 32, "q": 0.707 },
        "res": { "type": "resonator", "input": "resIn", "freq": 280, "modes": [
            { "ratio": 1.00, "decay": 0.045, "gain": 0.50 },
            { "ratio": 1.48, "decay": 0.032, "gain": 0.38 },
            { "ratio": 2.13, "decay": 0.024, "gain": 0.28 },
            { "ratio": 2.89, "decay": 0.018, "gain": 0.20 },
            { "ratio": 3.74, "decay": 0.014, "gain": 0.14 },
            { "ratio": 4.82, "decay": 0.011, "gain": 0.10 },
            { "ratio": 5.95, "decay": 0.009, "gain": 0.07 },
            { "ratio": 7.20, "decay": 0.007, "gain": 0.05 }
        ] },
        "frImp":  { "type": "impulses", "shape": "decay", "rate": 90, "jitter": 0.92, "length": 0.006, "ampJitter": 0.8 },
        "frGate": { "type": "mul", "a": "fr", "b": "frImp" },
        "frRaw":  { "type": "mul", "a": "nw", "b": "frGate" },
        "frBp":   { "type": "filter", "mode": "bandpass", "input": "frRaw", "cutoff": 1900, "q": 0.95 },
        "frSub":  { "type": "mul", "a": "nb", "b": "fr" },
        "frLow":  { "type": "filter", "mode": "lowpass", "input": "frSub", "cutoff": 220, "q": 0.8 },
        "slSrc":  { "type": "mul", "a": "np", "b": "sl" },
        "slBp":   { "type": "filter", "mode": "bandpass", "input": "slSrc", "cutoff": 1200, "q": 1.2 },
        "rlSrc":  { "type": "mul", "a": "nb", "b": "rl" },
        "rlLp":   { "type": "filter", "mode": "lowpass", "input": "rlSrc", "cutoff": 190, "q": 0.9 },
        "stopV":  { "type": "excite", "channel": "impact", "attack": 0.0005, "decay": 0.01 },
        "stopLp": { "type": "filter", "mode": "lowpass", "input": "stopV", "cutoff": 2000, "q": 0.5 },
        "stopHp": { "type": "filter", "mode": "highpass", "input": "stopLp", "cutoff": 160, "q": 0.6 },
        "out": { "type": "mix", "inputs": [
            { "node": "res",    "weight": 0.18 },
            { "node": "impLp",  "weight": 0.90 },
            { "node": "slBp",   "weight": 0.60 },
            { "node": "rlLp",   "weight": 0.65 },
            { "node": "frBp",   "weight": 1.15 },
            { "node": "subHp",  "weight": 0.85 },
            { "node": "frLow",  "weight": 0.70 },
            { "node": "stopHp", "weight": 0.0 }
        ] }
    },
    "output": "out"
})";

// Archetype 2: Sheet (sheet_metal) — 8 dense close Chladni plate modes + nonlinear
// wave-folding buckling shimmer that brightens strongly on hard strikes.
const char* kSheetBodyGraphJson = R"({
    "nodes": {
        "imp": { "type": "excite", "channel": "impact", "attack": 0.0003, "decay": 0.004 },
        "sl":  { "type": "excite", "channel": "slide",  "attack": 0.012,  "decay": 0.045 },
        "rl":  { "type": "excite", "channel": "roll",   "attack": 0.020,  "decay": 0.07 },
        "fr":  { "type": "excite", "channel": "fracture", "attack": 0.0003, "decay": 0.08 },
        "nw":  { "type": "noise", "color": "white" },
        "np":  { "type": "noise", "color": "pink" },
        "impBurst": { "type": "mul", "a": "nw", "b": "imp" },
        "impLp":    { "type": "filter", "mode": "lowpass", "input": "impBurst", "cutoff": 6500, "q": 0.9 },
        "hit":      { "type": "excite", "channel": "impact", "attack": 0.00002, "decay": 0.0002 },
        "hitLp":    { "type": "filter", "mode": "lowpass", "input": "hit", "cutoff": 6500, "q": 0.9 },
        "resIn":    { "type": "mix", "inputs": [
            { "node": "hitLp", "weight": 0.3 },
            { "node": "impLp", "weight": 0.1 },
            { "node": "imp",   "weight": 0.45 }
        ] },
        "res": { "type": "resonator", "input": "resIn", "freq": 310, "gain": 0.08, "modes": [
            { "ratio": 1.00, "decay": 0.52, "gain": 0.72 },
            { "ratio": 1.24, "decay": 0.46, "gain": 0.64 },
            { "ratio": 1.59, "decay": 0.40, "gain": 0.56 },
            { "ratio": 2.04, "decay": 0.34, "gain": 0.48 },
            { "ratio": 2.61, "decay": 0.28, "gain": 0.40 },
            { "ratio": 3.32, "decay": 0.23, "gain": 0.32 },
            { "ratio": 4.18, "decay": 0.18, "gain": 0.24 },
            { "ratio": 5.26, "decay": 0.14, "gain": 0.18 }
        ] },
        "resGate": { "type": "shaper", "mode": "tanh", "input": "res", "drive": 1.1 },
        "resSq":   { "type": "mul", "a": "resGate", "b": "resGate" },
        "shFold":  { "type": "shaper", "mode": "fold", "input": "res", "drive": 2.2 },
        "shMod":   { "type": "mul", "a": "shFold", "b": "resSq" },
        "shHp":   { "type": "filter", "mode": "highpass", "input": "shMod", "cutoff": 1400, "q": 0.75 },
        "slSrc":  { "type": "mul", "a": "np", "b": "sl" },
        "slBp":   { "type": "filter", "mode": "bandpass", "input": "slSrc", "cutoff": 2600, "q": 3.2 },
        "rlSrc":  { "type": "mul", "a": "np", "b": "rl" },
        "rlLp":   { "type": "filter", "mode": "lowpass", "input": "rlSrc", "cutoff": 340, "q": 1.2 },
        "frSrc":  { "type": "mul", "a": "nw", "b": "fr" },
        "frBp":   { "type": "filter", "mode": "bandpass", "input": "frSrc", "cutoff": 3800, "q": 1.6 },
        "stopV":  { "type": "excite", "channel": "impact", "attack": 0.0005, "decay": 0.01 },
        "stopLp": { "type": "filter", "mode": "lowpass", "input": "stopV", "cutoff": 2000, "q": 0.5 },
        "stopHp": { "type": "filter", "mode": "highpass", "input": "stopLp", "cutoff": 160, "q": 0.6 },
        "out": { "type": "mix", "inputs": [
            { "node": "res",   "weight": 0.65 },
            { "node": "impLp", "weight": 0.12 },
            { "node": "slBp",  "weight": 0.55 },
            { "node": "rlLp",  "weight": 0.45 },
            { "node": "frBp",  "weight": 0.80 },
            { "node": "shHp",  "weight": 3.20 },
            { "node": "stopHp", "weight": 0.0 }
        ] }
    },
    "output": "out"
})";

// Archetype 3: Brittle (glass) — 8 high-Q crystalline modes + dedicated 4-mode
// high-frequency shard cascade resonator excited by decaying fracture impulses.
const char* kBrittleBodyGraphJson = R"({
    "nodes": {
        "imp": { "type": "excite", "channel": "impact", "attack": 0.00018, "decay": 0.0022 },
        "sl":  { "type": "excite", "channel": "slide",  "attack": 0.010,   "decay": 0.04 },
        "rl":  { "type": "excite", "channel": "roll",   "attack": 0.020,   "decay": 0.06 },
        "fr":  { "type": "excite", "channel": "fracture", "attack": 0.0002, "decay": 0.26 },
        "nw":  { "type": "noise", "color": "white" },
        "np":  { "type": "noise", "color": "pink" },
        "impBurst": { "type": "mul", "a": "nw", "b": "imp" },
        "impLp":    { "type": "filter", "mode": "lowpass", "input": "impBurst", "cutoff": 11000, "q": 0.9 },
        "hit":      { "type": "excite", "channel": "impact", "attack": 0.00002, "decay": 0.0002 },
        "hitLp":    { "type": "filter", "mode": "lowpass", "input": "hit", "cutoff": 11000, "q": 0.9 },
        "resIn":    { "type": "mix", "inputs": [
            { "node": "hitLp", "weight": 0.3 },
            { "node": "impLp", "weight": 0.1 },
            { "node": "imp",   "weight": 0.35 }
        ] },
        "res": { "type": "resonator", "input": "resIn", "freq": 1150, "modes": [
            { "ratio": 1.00, "decay": 0.58, "gain": 0.68 },
            { "ratio": 2.32, "decay": 0.42, "gain": 0.54 },
            { "ratio": 3.85, "decay": 0.30, "gain": 0.40 },
            { "ratio": 5.42, "decay": 0.22, "gain": 0.30 },
            { "ratio": 7.15, "decay": 0.15, "gain": 0.20 },
            { "ratio": 9.20, "decay": 0.10, "gain": 0.14 },
            { "ratio": 11.4, "decay": 0.07, "gain": 0.09 },
            { "ratio": 13.8, "decay": 0.05, "gain": 0.06 }
        ] },
        "frImp":    { "type": "impulses", "shape": "decay", "rate": 135, "jitter": 0.9, "length": 0.0025, "ampJitter": 0.8 },
        "frGate":   { "type": "mul", "a": "fr", "b": "frImp" },
        "frBurst":  { "type": "mul", "a": "nw", "b": "frGate" },
        "shardIn":  { "type": "mix", "inputs": [
            { "node": "frBurst", "weight": 0.75 },
            { "node": "frGate",  "weight": 0.55 }
        ] },
        "shardRes": { "type": "resonator", "input": "shardIn", "freq": 2900, "modes": [
            { "ratio": 1.00, "decay": 0.085, "gain": 0.65 },
            { "ratio": 1.47, "decay": 0.062, "gain": 0.55 },
            { "ratio": 2.18, "decay": 0.045, "gain": 0.44 },
            { "ratio": 2.94, "decay": 0.032, "gain": 0.34 }
        ] },
        "frBp":     { "type": "filter", "mode": "bandpass", "input": "frBurst", "cutoff": 6400, "q": 1.4 },
        "slSrc":    { "type": "mul", "a": "np", "b": "sl" },
        "slBp":     { "type": "filter", "mode": "bandpass", "input": "slSrc", "cutoff": 4500, "q": 4.0 },
        "rlSrc":    { "type": "mul", "a": "np", "b": "rl" },
        "rlLp":     { "type": "filter", "mode": "lowpass", "input": "rlSrc", "cutoff": 650, "q": 1.2 },
        "stopV":    { "type": "excite", "channel": "impact", "attack": 0.0005, "decay": 0.01 },
        "stopLp":   { "type": "filter", "mode": "lowpass", "input": "stopV", "cutoff": 2000, "q": 0.5 },
        "stopHp":   { "type": "filter", "mode": "highpass", "input": "stopLp", "cutoff": 160, "q": 0.6 },
        "out": { "type": "mix", "inputs": [
            { "node": "res",      "weight": 0.88 },
            { "node": "impLp",    "weight": 0.45 },
            { "node": "slBp",     "weight": 0.50 },
            { "node": "rlLp",     "weight": 0.40 },
            { "node": "frBp",     "weight": 0.45 },
            { "node": "shardRes", "weight": 0.95 },
            { "node": "stopHp",   "weight": 0.0 }
        ] }
    },
    "output": "out"
})";

const char* kCanonicalClusterGraphJson = R"({
    "nodes": {
        "cr":  { "type": "impulses", "shape": "decay", "rate": 24, "jitter": 0.85, "length": 0.008, "ampJitter": 0.7 },
        "n":   { "type": "noise", "color": "pink" },
        "gr":  { "type": "mul", "a": "n", "b": "cr" },
        "bp":  { "type": "filter", "mode": "bandpass", "input": "gr", "cutoff": 950, "q": 1.3 },
        "bed": { "type": "filter", "mode": "lowpass", "input": "n", "cutoff": 320, "q": 0.85 },
        "out": { "type": "mix", "inputs": [
            { "node": "bp",  "weight": 0.85 },
            { "node": "bed", "weight": 0.18 }
        ] }
    },
    "output": "out"
})";

// The synth's pink noise (Paul Kellet's filter on uniform noise, times 0.11) against
// its white noise, in amplitude at `hz` (48 kHz).
float pinkGain(float hz) {
    const double w = 2.0 * 3.14159265358979 * hz / 48000.0;
    const std::complex<double> zi = std::polar(1.0, -w);  // z^-1
    const double a[6] = {0.99886, 0.99332, 0.96900, 0.86650, 0.55000, -0.7616};
    const double b[6] = {0.0555179, 0.0750759, 0.1538520, 0.3104856, 0.5329522, -0.0168980};
    std::complex<double> h = 0.5362 + 0.115926 * zi;
    for (int i = 0; i < 6; ++i) h += b[i] / (1.0 - a[i] * zi);
    return static_cast<float>(0.11 * std::abs(h));
}

std::array<float, kMaterialModeCount> shapeRatioMultipliers(dynamics::BodyShape shape) {
    switch (shape) {
    case dynamics::BodyShape::Slab:
        return {0.88f, 1.32f, 1.85f, 2.52f, 3.24f, 4.18f, 5.10f, 6.12f};
    case dynamics::BodyShape::Rod:
        return {1.00f, 1.74f, 2.34f, 2.86f, 3.35f, 3.85f, 4.42f, 5.05f};
    case dynamics::BodyShape::Sphere:
        return {1.18f, 1.56f, 2.12f, 2.68f, 3.32f, 4.05f, 4.86f, 5.75f};
    case dynamics::BodyShape::Capsule:
        return {1.05f, 1.62f, 2.24f, 2.95f, 3.62f, 4.35f, 5.15f, 6.02f};
    case dynamics::BodyShape::Mesh:
        return {0.92f, 1.44f, 2.02f, 2.76f, 3.55f, 4.42f, 5.34f, 6.32f};
    case dynamics::BodyShape::Box:
    default:
        return {1.00f, 1.00f, 1.00f, 1.00f, 1.00f, 1.00f, 1.00f, 1.00f};
    }
}

void pushParam(const broaudio::SynthGraph& g, broaudio::SynthTrigger& t, const char* name, float val) {
    const int idx = g.paramIndex(name);
    if (idx < 0) return;
    const auto& info = g.params()[static_cast<size_t>(idx)];
    t.overrides.emplace_back(idx, std::clamp(val, info.lo, info.hi));
}

} // namespace

AudioMaterialLibrary::AudioMaterialLibrary() {
    bodyGraphs_[static_cast<size_t>(AudioMaterialArchetype::Modal)] =
        broaudio::SynthGraph::fromJson(kModalBodyGraphJson);
    bodyGraphs_[static_cast<size_t>(AudioMaterialArchetype::Masonry)] =
        broaudio::SynthGraph::fromJson(kMasonryBodyGraphJson);
    bodyGraphs_[static_cast<size_t>(AudioMaterialArchetype::Sheet)] =
        broaudio::SynthGraph::fromJson(kSheetBodyGraphJson);
    bodyGraphs_[static_cast<size_t>(AudioMaterialArchetype::Brittle)] =
        broaudio::SynthGraph::fromJson(kBrittleBodyGraphJson);
    clusterGraph_ = broaudio::SynthGraph::fromJson(kCanonicalClusterGraphJson);
    for (auto& g : bodyGraphs_) {
        if (g) g->requestKernels();
    }
    if (clusterGraph_) clusterGraph_->requestKernels();
    initBuiltins();
}

const std::shared_ptr<const broaudio::SynthGraph>&
AudioMaterialLibrary::bodyGraph(AudioMaterialArchetype arch) const noexcept {
    const size_t idx = static_cast<size_t>(arch);
    return idx < bodyGraphs_.size() ? bodyGraphs_[idx] : bodyGraphs_[0];
}

const std::shared_ptr<const broaudio::SynthGraph>&
AudioMaterialLibrary::bodyGraphForMaterial(uint16_t materialId) const noexcept {
    return bodyGraph(get(materialId).archetype);
}

void AudioMaterialLibrary::initBuiltins() {
    // 0: concrete (Masonry — dry granular crunch + heavy low thud + crackle fracture)
    AudioMaterialDesc concrete;
    concrete.name = "concrete";
    concrete.archetype = AudioMaterialArchetype::Masonry;
    concrete.hardness = 0.78f;
    concrete.density = 2400.0f;
    concrete.baseFreqHz = 260.0f;
    concrete.damping = 0.84f;
    concrete.loudnessDb = 0.0f;
    concrete.modalWeight = 0.16f;
    concrete.transientWeight = 0.92f;
    concrete.transientCutoffHz = 2600.0f;
    concrete.scrapeCutoffHz = 1250.0f;
    concrete.scrapeQ = 1.4f;
    concrete.rollCutoffHz = 195.0f;
    concrete.fractureCutoffHz = 2100.0f;
    concrete.nonlinearity = 0.45f;
    concrete.crackleRateHz = 95.0f;
    concrete.modeRatios = {1.00f, 1.48f, 2.13f, 2.89f, 3.74f, 4.82f, 5.95f, 7.20f};
    concrete.modeDecays = {0.045f, 0.032f, 0.024f, 0.018f, 0.014f, 0.011f, 0.009f, 0.007f};
    concrete.modeGains  = {0.50f, 0.38f, 0.28f, 0.20f, 0.14f, 0.10f, 0.07f, 0.05f};
    registerMaterial(concrete);

    // 1: stone (Masonry — harder, crisper granite crack + dry crunch)
    AudioMaterialDesc stone = concrete;
    stone.name = "stone";
    stone.hardness = 0.86f;
    stone.density = 2700.0f;
    stone.baseFreqHz = 340.0f;
    stone.damping = 0.76f;
    stone.modalWeight = 0.22f;
    stone.transientCutoffHz = 3600.0f;
    stone.scrapeCutoffHz = 1700.0f;
    stone.fractureCutoffHz = 2800.0f;
    stone.crackleRateHz = 110.0f;
    // Granite: a moving stone is heard stopping (fit to bro.ear.reference drops of 0.16
    // and 0.68 m spheres onto concrete).
    stone.youngPa = 5.0e10f;
    stone.yieldPa = 1.2e8f;
    stone.stopWeight = 0.2f;
    stone.modeDecays = {0.055f, 0.040f, 0.028f, 0.020f, 0.015f, 0.012f, 0.009f, 0.007f};
    registerMaterial(stone);

    // 2: steel (Modal — long ringing inharmonic bar/slab modes)
    AudioMaterialDesc steel;
    steel.name = "steel";
    steel.archetype = AudioMaterialArchetype::Modal;
    steel.hardness = 0.96f;
    steel.density = 7850.0f;
    steel.baseFreqHz = 540.0f;
    steel.damping = 0.16f;
    steel.loudnessDb = 2.0f;
    steel.modalWeight = 0.95f;
    steel.transientWeight = 0.42f;
    steel.transientCutoffHz = 8200.0f;
    steel.scrapeCutoffHz = 3200.0f;
    steel.scrapeQ = 3.2f;
    steel.rollCutoffHz = 380.0f;
    steel.fractureCutoffHz = 4200.0f;
    steel.nonlinearity = 0.28f;
    steel.modeRatios = {1.00f, 2.756f, 4.18f, 5.404f, 6.92f, 8.93f, 11.2f, 13.8f};
    steel.modeDecays = {0.95f, 0.72f, 0.54f, 0.40f, 0.28f, 0.19f, 0.13f, 0.09f};
    steel.modeGains  = {0.72f, 0.56f, 0.44f, 0.32f, 0.22f, 0.15f, 0.10f, 0.07f};
    // A solid steel body is heard stopping (fit to bro.ear.reference steel spheres of
    // 0.2 and 0.6 m; the floor's concrete yields first).
    steel.youngPa = 2.0e11f;
    steel.stopWeight = 0.09f;
    registerMaterial(steel);

    // 3: sheet_metal (Sheet — dense Chladni plate + nonlinear buckling shimmer)
    AudioMaterialDesc sheet = steel;
    sheet.name = "sheet_metal";
    sheet.stopWeight = 0.0f; // hollow: its panels ring, it does not stop as a solid
    sheet.archetype = AudioMaterialArchetype::Sheet;
    sheet.hardness = 0.88f;
    sheet.density = 7800.0f;
    sheet.baseFreqHz = 310.0f;
    sheet.damping = 0.34f;
    sheet.modalWeight = 0.65f;
    sheet.transientWeight = 0.12f;
    sheet.transientCutoffHz = 6800.0f;
    sheet.scrapeCutoffHz = 2600.0f;
    sheet.nonlinearity = 0.85f;
    sheet.modeRatios = {1.00f, 1.24f, 1.59f, 2.04f, 2.61f, 3.32f, 4.18f, 5.26f};
    sheet.modeDecays = {0.52f, 0.46f, 0.40f, 0.34f, 0.28f, 0.23f, 0.18f, 0.14f};
    sheet.modeGains  = {0.72f, 0.64f, 0.56f, 0.48f, 0.40f, 0.32f, 0.24f, 0.18f};
    registerMaterial(sheet);

    // 4: glass (Brittle — high-Q crystal modes + shard cascade on fracture)
    AudioMaterialDesc glass;
    glass.name = "glass";
    glass.archetype = AudioMaterialArchetype::Brittle;
    glass.hardness = 0.94f;
    glass.density = 2500.0f;
    glass.baseFreqHz = 1150.0f;
    glass.damping = 0.24f;
    glass.loudnessDb = 1.0f;
    glass.modalWeight = 0.88f;
    glass.transientWeight = 0.45f;
    glass.transientCutoffHz = 11000.0f;
    glass.scrapeCutoffHz = 4500.0f;
    glass.scrapeQ = 4.0f;
    glass.rollCutoffHz = 650.0f;
    glass.fractureCutoffHz = 6400.0f;
    glass.crackleRateHz = 135.0f;
    glass.modeRatios = {1.00f, 2.32f, 3.85f, 5.42f, 7.15f, 9.20f, 11.4f, 13.8f};
    glass.modeDecays = {0.58f, 0.42f, 0.30f, 0.22f, 0.15f, 0.10f, 0.07f, 0.05f};
    glass.modeGains  = {0.68f, 0.54f, 0.40f, 0.30f, 0.20f, 0.14f, 0.09f, 0.06f};
    // A solid glass body is heard stopping (fit to reference glass spheres, 0.2 and 0.6 m).
    glass.youngPa = 7.0e10f;
    glass.stopWeight = 0.6f;
    registerMaterial(glass);

    // 5: wood (Modal — warm hollow resonant knock)
    AudioMaterialDesc wood;
    wood.name = "wood";
    wood.archetype = AudioMaterialArchetype::Modal;
    wood.hardness = 0.45f;
    wood.density = 700.0f;
    wood.baseFreqHz = 320.0f;
    wood.damping = 0.62f;
    wood.loudnessDb = -1.0f;
    wood.modalWeight = 0.72f;
    wood.transientWeight = 0.42f;
    wood.transientCutoffHz = 2200.0f;
    wood.scrapeCutoffHz = 950.0f;
    wood.scrapeQ = 1.8f;
    wood.rollCutoffHz = 190.0f;
    wood.fractureCutoffHz = 1800.0f;
    wood.nonlinearity = 0.20f;
    wood.modeRatios = {1.00f, 1.62f, 2.48f, 3.41f, 4.55f, 5.80f, 7.15f, 8.60f};
    wood.modeDecays = {0.16f, 0.11f, 0.07f, 0.045f, 0.028f, 0.018f, 0.012f, 0.008f};
    wood.modeGains  = {0.72f, 0.48f, 0.30f, 0.18f, 0.10f, 0.06f, 0.035f, 0.02f};
    // A solid block of oak is heard stopping, crushing past 30 MPa (fit to reference oak
    // spheres, 0.2 and 0.6 m).
    wood.youngPa = 1.25e10f;
    wood.yieldPa = 3.0e7f;
    wood.stopWeight = 0.12f;
    registerMaterial(wood);

    // 6: asphalt (Masonry — dark gravelly thud)
    AudioMaterialDesc asphalt = concrete;
    asphalt.name = "asphalt";
    asphalt.hardness = 0.68f;
    asphalt.density = 2300.0f;
    asphalt.baseFreqHz = 210.0f;
    asphalt.damping = 0.88f;
    asphalt.modalWeight = 0.10f;
    asphalt.transientCutoffHz = 1900.0f;
    asphalt.scrapeCutoffHz = 1050.0f;
    asphalt.modeDecays = {0.032f, 0.022f, 0.016f, 0.012f, 0.009f, 0.007f, 0.006f, 0.005f};
    registerMaterial(asphalt);

    // 7: earth (Masonry — heavily damped low thud + granular dirt)
    AudioMaterialDesc earth = concrete;
    earth.name = "earth";
    earth.hardness = 0.18f;
    earth.density = 1600.0f;
    earth.baseFreqHz = 115.0f;
    earth.damping = 0.95f;
    earth.loudnessDb = -3.0f;
    earth.modalWeight = 0.05f;
    earth.transientWeight = 0.95f;
    earth.transientCutoffHz = 620.0f;
    earth.scrapeCutoffHz = 540.0f;
    earth.scrapeQ = 0.9f;
    earth.rollCutoffHz = 130.0f;
    earth.fractureCutoffHz = 750.0f;
    earth.crackleRateHz = 65.0f;
    earth.modeDecays = {0.024f, 0.016f, 0.012f, 0.009f, 0.007f, 0.006f, 0.005f, 0.004f};
    registerMaterial(earth);

    // 8: plastic (Modal — soft contact, hollow damped thwack)
    AudioMaterialDesc plastic;
    plastic.name = "plastic";
    plastic.archetype = AudioMaterialArchetype::Modal;
    plastic.hardness = 0.22f;
    plastic.density = 1050.0f;
    plastic.baseFreqHz = 480.0f;
    plastic.damping = 0.72f;
    plastic.loudnessDb = -2.0f;
    plastic.modalWeight = 0.62f;
    plastic.transientWeight = 0.45f;
    plastic.transientCutoffHz = 1400.0f;
    plastic.scrapeCutoffHz = 1150.0f;
    plastic.scrapeQ = 1.5f;
    plastic.rollCutoffHz = 220.0f;
    plastic.fractureCutoffHz = 2200.0f;
    plastic.nonlinearity = 0.15f;
    plastic.modeRatios = {1.00f, 1.72f, 2.65f, 3.68f, 4.90f, 6.10f, 7.45f, 8.90f};
    plastic.modeDecays = {0.11f, 0.075f, 0.05f, 0.032f, 0.02f, 0.014f, 0.010f, 0.007f};
    plastic.modeGains  = {0.68f, 0.44f, 0.28f, 0.18f, 0.11f, 0.07f, 0.045f, 0.03f};
    registerMaterial(plastic);
}

uint16_t AudioMaterialLibrary::registerMaterial(const AudioMaterialDesc& desc) {
    if (desc.name.empty()) return 0;
    auto it = byName_.find(desc.name);
    if (it != byName_.end()) {
        materials_[it->second] = desc;
        ++revision_[it->second];
        startCalibration(it->second);
        return it->second;
    }
    const uint16_t id = static_cast<uint16_t>(materials_.size());
    materials_.push_back(desc);
    refGain_.push_back(1.0f);
    calibrated_.push_back(0);
    revision_.push_back(0);
    pendingGain_.emplace_back();
    byName_[desc.name] = id;
    startCalibration(id);
    return id;
}

uint16_t AudioMaterialLibrary::findOrDefault(std::string_view name) const {
    if (name.empty()) return 0;
    std::string key(name);
    auto it = byName_.find(key);
    if (it != byName_.end()) return it->second;
    if (warnedUnknown_.insert(key).second) {
        LOG_WARN("bro.audio: unknown material '%s' sounds as '%s'", key.c_str(), materials_[0].name.c_str());
    }
    return 0;
}

const AudioMaterialDesc& AudioMaterialLibrary::get(uint16_t id) const {
    return id < materials_.size() ? materials_[id] : materials_[0];
}

std::vector<std::string> AudioMaterialLibrary::names() const {
    std::vector<std::string> out;
    out.reserve(materials_.size());
    for (const auto& m : materials_) out.push_back(m.name);
    return out;
}

namespace {

// The gain that brings a 1 m box of the material, struck once, to -18 LUFS plus its
// loudnessDb at 1 m, held under the master limiter. Reads nothing shared but `graph`.
float measureReferenceGain(std::shared_ptr<const broaudio::SynthGraph> graph,
                           broaudio::SynthTrigger trigger, float loudnessDb) {
    if (!graph) return 1.0f;
    broaudio::SynthRenderOptions ro;
    ro.sampleRate = 48000;
    ro.maxSeconds = 0.45;
    ro.compiled = false;
    ro.trigger = std::move(trigger);
    ro.excitations = {{0.005, 0, broaudio::SynthExciteMode::Impulse, 1.0f}};
    const std::vector<float> pcm = broaudio::renderSynth(graph, ro);
    if (pcm.empty()) return 1.0f;
    broaudio::ear::Clip clip;
    clip.samples = pcm;
    clip.sampleRate = 48000;
    clip.channels = 1;
    const auto meas = broaudio::ear::measure(clip);
    const float refDb = std::isfinite(meas.loudness)
                            ? static_cast<float>(meas.loudness)
                            : (meas.rmsDb > -90.0 ? static_cast<float>(meas.rmsDb) : -24.0f);
    // The measured correction is bounded (a graph measured far off is not trusted past
    // 24 dB); the material's own offset applies whole, so a very low one silences it.
    const float diffDb = std::clamp(-18.0f - refDb, -24.0f, 24.0f) + loudnessDb;
    float gain = std::pow(10.0f, diffDb / 20.0f);
    // Preserve headroom below the -6 dBFS (0.5012) master safety limiter so clean
    // impacts stay uncrushed and the limiter acts strictly as an extreme safety net.
    float peak = 0.0f;
    for (float s : pcm) peak = std::max(peak, std::fabs(s));
    if (peak > 1e-4f) {
        const float maxGain = 0.42f / peak;
        if (gain > maxGain) gain = maxGain;
    }
    return gain;
}

} // namespace

void AudioMaterialLibrary::startCalibration(uint16_t id) {
    calibrated_[id] = 0;
    refGain_[id] = 1.0f;
    pendingGain_[id] = std::async(std::launch::async, measureReferenceGain, bodyGraphForMaterial(id),
                                  buildBodyTrigger(id, 1.0f, dynamics::BodyShape::Box, materials_[id].hardness, 1),
                                  materials_[id].loudnessDb)
                           .share();
}

void AudioMaterialLibrary::ensureCalibrated(uint16_t id) const {
    if (id >= materials_.size() || calibrated_[id]) return;
    calibrated_[id] = 1;
    if (pendingGain_[id].valid()) {
        refGain_[id] = pendingGain_[id].get(); // done long since, unless struck as registered
        return;
    }
    refGain_[id] = measureReferenceGain(bodyGraphForMaterial(id),
                                        buildBodyTrigger(id, 1.0f, dynamics::BodyShape::Box, materials_[id].hardness, 1),
                                        materials_[id].loudnessDb);
}

float AudioMaterialLibrary::referenceGain(uint16_t materialId) const {
    const uint16_t id = materialId < materials_.size() ? materialId : 0;
    ensureCalibrated(id);
    return refGain_[id];
}

ContactPairAcoustics AudioMaterialLibrary::contactPair(uint16_t matA, uint16_t matB) const {
    const AudioMaterialDesc& A = get(matA);
    const AudioMaterialDesc& B = get(matB);
    ContactPairAcoustics out;
    const float hA = std::clamp(A.hardness, 0.02f, 1.0f);
    const float hB = std::clamp(B.hardness, 0.02f, 1.0f);
    out.effectiveHardness = (2.0f * hA * hB) / (hA + hB);
    const float zA = std::sqrt(std::max(10.0f, A.density) * hA);
    const float zB = std::sqrt(std::max(10.0f, B.density) * hB);
    const float invZ = 1.0f / std::max(1e-3f, (1.0f / zA) + (1.0f / zB));
    out.energyShareA = std::clamp((1.0f / zA) * invZ, 0.15f, 0.85f);
    out.energyShareB = 1.0f - out.energyShareA;
    out.impactAttackSec = std::clamp(0.00015f + 0.0045f * std::pow(1.0f - out.effectiveHardness, 2.0f), 0.00015f, 0.008f);
    const float baseCut = std::min(A.transientCutoffHz, B.transientCutoffHz);
    out.transientCutoffHz = std::clamp(baseCut * (0.22f + 1.15f * out.effectiveHardness * out.effectiveHardness),
                                       260.0f, 14000.0f);
    return out;
}

float AudioMaterialLibrary::characteristicDecaySec(uint16_t materialId, float sizeMetres) const {
    const AudioMaterialDesc& m = get(materialId);
    const float sz = std::clamp(sizeMetres, 0.05f, 16.0f);
    const float decayScale = std::pow(sz, 0.75f);
    float base = m.modeDecays[0] * decayScale;
    if (m.archetype == AudioMaterialArchetype::Masonry) base = std::max(base, 0.18f);
    if (m.archetype == AudioMaterialArchetype::Brittle) base = std::max(base, 0.28f);
    return std::clamp(base, 0.02f, 6.0f);
}

broaudio::SynthTrigger AudioMaterialLibrary::buildBodyTrigger(uint16_t materialId,
                                                              float sizeMetres,
                                                              dynamics::BodyShape shape,
                                                              float contactHardness,
                                                              uint32_t seed,
                                                              float massKg) const {
    broaudio::SynthTrigger t;
    t.seed = seed;
    t.jitter = false;
    const auto& graph = bodyGraphForMaterial(materialId);
    if (!graph) return t;

    const AudioMaterialDesc& m = get(materialId);
    const float sz = std::clamp(sizeMetres, 0.05f, 16.0f);
    const float decayScale = std::pow(sz, 0.75f);
    const float H = contactHardness >= 0.0f ? std::clamp(contactHardness, 0.02f, 1.0f)
                                            : std::clamp(m.hardness, 0.02f, 1.0f);

    // A moving body that strikes is heard mostly stopping (stopWeight > 0 and a mass):
    // then the contact time sets its click's length and brightness, and its modes may
    // ring up to 16 kHz (a pebble's lowest mode is that high). The contact is a sphere
    // of this size and mass meeting concrete (30 GPa) at 3 m/s: Hertz's while it stays
    // elastic; past the yield pressure (yieldPa, or the floor's 120 MPa if lower) it
    // loads as a linear spring of stiffness pi * py * R (Thornton) for a quarter period,
    // and unloads elastically.
    // Only a compact body (sphere, box, capsule) meets the floor with its whole mass behind
    // the contact; a slab, rod or mesh strikes with an edge or a span that rings.
    const bool compact = shape == dynamics::BodyShape::Sphere || shape == dynamics::BodyShape::Box ||
                         shape == dynamics::BodyShape::Capsule;
    const bool stopHeard = massKg > 0.0f && m.stopWeight > 0.0f && compact;
    float contact = 0.0f;
    if (stopHeard) {
        const float R = 0.5f * sz;
        const float es = 1.0f / ((1.0f - 0.25f * 0.25f) / std::max(1e6f, m.youngPa) + (1.0f - 0.2f * 0.2f) / 3.0e10f);
        contact = 2.868f * std::pow(massKg * massKg / (R * es * es * 3.0f), 0.2f);
        // The concrete floor itself crushes past 120 MPa, whatever strikes it.
        const float py = m.yieldPa > 0.0f ? std::min(m.yieldPa, 1.2e8f) : 1.2e8f;
        {
            const float plastic = 1.5707963f * std::sqrt(massKg / (3.1415927f * py * R));
            contact = std::max(contact, plastic + 0.4f * contact);
        }
        contact = std::clamp(contact, 0.0001f, 0.05f);
    }
    // A compact body's lowest mode is a solid's: about 0.845 of its shear wave speed
    // (Poisson 0.25) over its size (a granite sphere: 2300 Hz m); others keep baseFreqHz.
    const float freq = stopHeard
        ? std::clamp(0.845f * std::sqrt(std::max(1e6f, m.youngPa) / (2.5f * std::max(100.0f, m.density))) / sz, 28.0f, 16000.0f)
        : std::clamp(m.baseFreqHz / std::pow(sz, 0.95f), 28.0f, 9500.0f);

    const float impAttack = std::clamp(0.00015f + 0.0045f * std::pow(1.0f - H, 2.0f), 0.00015f, 0.008f);
    const float baseImpDecay = m.archetype == AudioMaterialArchetype::Masonry ? 0.010f : 0.0018f;
    // A heard stop's click lasts a few contacts and is as bright as the contact is short
    // (transientCutoffHz is then its corner for a 1 ms contact).
    const float impDecay = stopHeard
        ? std::clamp(8.0f * contact, 0.0015f, 0.045f)
        : std::clamp(baseImpDecay + 0.012f * (1.0f - H) * std::sqrt(sz), 0.0015f, 0.045f);
    const float transientCut = stopHeard
        ? std::clamp(m.transientCutoffHz * 0.001f / contact, 220.0f, 14000.0f)
        : std::clamp(m.transientCutoffHz * (0.20f + 1.15f * H * H) / std::pow(sz, 0.35f), 220.0f, 14000.0f);

    const auto& g = *graph;
    pushParam(g, t, "imp.attack", impAttack);
    pushParam(g, t, "imp.decay", impDecay);
    pushParam(g, t, "impLp.cutoff", transientCut);
    pushParam(g, t, "res.freq", freq);

    // The modes ring from the contact force: a pulse, the same on every hit, through
    // the transient's lowpass (its own corner an octave above it). A noise burst of
    // the impact's length (weight 0.85, uniform noise of sd 0.577) gave each mode
    // this energy on average, but as a draw with two degrees of freedom: one seed's
    // hit came out 10 dB louder than another's. The pulse carries that average
    // energy (matched below its corner at 48 kHz: A tau sr = 0.49 sqrt(sr D / 2));
    // a quieter burst stays for texture.
    const float hitTau = std::clamp(1.0f / (6.2831853f * 2.0f * transientCut), 0.00002f, 0.001f);
    pushParam(g, t, "hit.decay", hitTau);
    // Masonry's burst was pink noise and sheet's modes feed a fold that multiplies
    // their highs, so the pulse that replaces their bursts is darker there.
    const bool darkHit = m.archetype == AudioMaterialArchetype::Masonry || m.archetype == AudioMaterialArchetype::Sheet;
    pushParam(g, t, "hitLp.cutoff", (darkHit ? 0.4f : 0.7f) * transientCut);
    // (Sheet's fold grows faster than its drive, so its pulse is matched lower.)
    float hitArea = (m.archetype == AudioMaterialArchetype::Sheet ? 0.25f : 0.49f) *
                    std::sqrt(impDecay / (2.0f * 48000.0f));
    if (m.archetype == AudioMaterialArchetype::Masonry) {
        // Masonry's burst was pink noise (weight 0.85) plus crackle grains (weight
        // 0.65, rate lambda, amplitude 1 - 0.75 u so mean square 0.4375, each a decay
        // of time constant L = 4.5 ms / 6.9): their mean energy at the lowest mode.
        const float pink = 0.49f * pinkGain(freq);
        const float lambda = std::clamp(m.crackleRateHz * 1.4f, 40.0f, 260.0f);
        const float L = 0.0045f / 6.9078f;
        const float wL = 6.2831853f * freq * L;
        const float grains = 0.65f * 0.65f * lambda * 0.4375f * L * L / (1.0f + wL * wL);
        hitArea = std::sqrt(impDecay / 2.0f * (pink * pink / 48000.0f + grains));
    }
    pushParam(g, t, "resIn.inputs.0.weight", hitArea / hitTau);
    // The modal graph's directly heard click: 64% of the burst's energy as the pulse,
    // 36% left as noise (burst sd 0.577, weight 0.6).
    pushParam(g, t, "impTr.inputs.0.weight", 0.8f * 0.577f * std::sqrt(impDecay / (2.0f * 48000.0f)) / hitTau);
    // Masonry's thump is the same pulse through its own lowpass, at the energy the
    // brown-noise burst it replaces passed through it (that noise's value at the
    // moment of the hit was a random offset, so the thump was a draw too). The
    // noise (sd 0.46, corner 15 Hz) lies almost wholly under the lowpass, spread
    // over about 1.1 fc: A tau = 0.46 sqrt(D / (4.4 fc)).
    const float subCut = std::clamp(freq * 0.62f, 70.0f, 320.0f);
    // The masonry sub-thump stands in for a body's weight landing; a body whose stopping is
    // heard has that sound from its own mass and size instead.
    pushParam(g, t, "subSrc.inputs.0.weight",
              stopHeard ? 0.0f : 0.46f * std::sqrt(impDecay / (4.4f * subCut)) / hitTau);

    // The stop: the body's velocity reverses over the contact time, and a sphere
    // radiates that velocity change as a dipole: in proportion to the velocity above
    // ka = 1 (c / (2 pi R)), falling away 12 dB an octave below it (a second-order
    // highpass there). On a rigid floor its image moves the other way, so below about
    // c / (2 pi 1.4 R) the pair is a quadrupole and falls 6 dB an octave more: the
    // excite node's own decay, a one-pole highpass of the step, at that corner. The
    // step rises as an S over the contact: the node's smoothing and a critically damped
    // lowpass, each of time constant a fifth of the contact.
    if (stopHeard) {
        constexpr float k60 = 6.9078f; // an excite node's times are to -60 dB
        constexpr float twoPi = 6.2831853f;
        const float R = 0.5f * sz;
        const float kaHz = std::clamp(343.0f / (twoPi * R), 20.0f, 4000.0f);
        const float rise = 0.2f * contact;
        pushParam(g, t, "stopV.attack", k60 * rise);
        pushParam(g, t, "stopV.decay", k60 * (1.4f * R / 343.0f));
        pushParam(g, t, "stopLp.cutoff", std::min(20000.0f, 1.0f / (twoPi * rise)));
        pushParam(g, t, "stopHp.cutoff", kaHz);
        // The stop is each graph's last output input.
        const char* stopIn = m.archetype == AudioMaterialArchetype::Masonry ? "out.inputs.7.weight"
                           : m.archetype == AudioMaterialArchetype::Modal   ? "out.inputs.5.weight"
                                                                             : "out.inputs.6.weight";
        pushParam(g, t, stopIn, m.stopWeight);
    }

    const auto shapeMul = shapeRatioMultipliers(shape);
    for (int i = 0; i < kMaterialModeCount; ++i) {
        const float ratio = m.modeRatios[static_cast<size_t>(i)] * shapeMul[static_cast<size_t>(i)];
        const float modeBright = i == 0 ? 1.0f : std::pow(0.35f + 0.65f * H, static_cast<float>(i) * 0.55f);
        const float decay = std::clamp(m.modeDecays[static_cast<size_t>(i)] * decayScale, 0.004f, 8.0f);
        const float gain = m.modeGains[static_cast<size_t>(i)] * modeBright;

        const std::string pfx = "res.modes." + std::to_string(i);
        pushParam(g, t, (pfx + ".ratio").c_str(), ratio);
        pushParam(g, t, (pfx + ".decay").c_str(), decay);
        pushParam(g, t, (pfx + ".gain").c_str(), gain);
    }

    pushParam(g, t, "slBp.cutoff", std::clamp(m.scrapeCutoffHz / std::pow(sz, 0.3f), 180.0f, 9000.0f));
    pushParam(g, t, "slBp.q", m.scrapeQ);
    pushParam(g, t, "rlLp.cutoff", std::clamp(m.rollCutoffHz / std::pow(sz, 0.35f), 60.0f, 2000.0f));
    pushParam(g, t, "frBp.cutoff", std::clamp(m.fractureCutoffHz / std::pow(sz, 0.25f), 300.0f, 11000.0f));

    // A contact lasting T excites a mode at f as its force's spectrum there, about
    // 1 / (1 + (2 f T)^2): a stone's modes, many periods within its contact, barely ring.
    // The click is weighed the same way at its own corner.
    const float fT = stopHeard ? 2.0f * freq * contact : 0.0f;
    const float cT = stopHeard ? 2.0f * transientCut * contact : 0.0f;
    pushParam(g, t, "out.inputs.0.weight", m.modalWeight / (1.0f + fT * fT));
    pushParam(g, t, "out.inputs.1.weight", m.transientWeight / (1.0f + cT * cT));

    // Archetype-specific synthesis controls (ignored cleanly where not present).
    const float nl = std::clamp(m.nonlinearity, 0.0f, 4.0f);
    switch (m.archetype) {
    case AudioMaterialArchetype::Modal:
        pushParam(g, t, "impShp.drive", 1.0f + 1.8f * nl * (0.4f + 0.6f * H));
        pushParam(g, t, "slImp.rate", std::clamp(45.0f + 55.0f * H, 20.0f, 140.0f));
        break;
    case AudioMaterialArchetype::Masonry:
        pushParam(g, t, "subLp.cutoff", subCut);
        pushParam(g, t, "subShp.drive", 1.2f + 2.4f * nl);
        pushParam(g, t, "impImp.rate", std::clamp(m.crackleRateHz * 1.4f, 40.0f, 260.0f));
        pushParam(g, t, "frImp.rate", std::clamp(m.crackleRateHz / std::pow(sz, 0.2f), 30.0f, 220.0f));
        pushParam(g, t, "fr.decay", std::clamp(0.14f + 0.08f * std::sqrt(sz), 0.08f, 0.45f));
        break;
    case AudioMaterialArchetype::Sheet:
        pushParam(g, t, "shFold.drive", 0.8f + 1.8f * nl);
        pushParam(g, t, "shHp.cutoff", std::clamp(freq * 4.2f, 650.0f, 3400.0f));
        break;
    case AudioMaterialArchetype::Brittle:
        pushParam(g, t, "frImp.rate", std::clamp(m.crackleRateHz / std::pow(sz, 0.15f), 50.0f, 260.0f));
        pushParam(g, t, "shardRes.freq", std::clamp(2900.0f / std::pow(sz, 0.3f), 1800.0f, 5200.0f));
        break;
    default:
        break;
    }
    return t;
}

broaudio::SynthTrigger AudioMaterialLibrary::buildClusterTrigger(uint16_t materialId,
                                                                 float eventRateHz,
                                                                 float energy,
                                                                 float meanSizeM,
                                                                 uint32_t seed) const {
    broaudio::SynthTrigger t;
    t.seed = seed;
    t.jitter = false;
    if (!clusterGraph_) return t;

    const AudioMaterialDesc& m = get(materialId);
    const float sz = std::clamp(meanSizeM, 0.08f, 10.0f);
    const auto& g = *clusterGraph_;
    pushParam(g, t, "cr.rate", std::clamp(eventRateHz, 1.0f, 220.0f));
    pushParam(g, t, "cr.length", std::clamp(0.004f + 0.012f * std::sqrt(sz), 0.002f, 0.06f));
    pushParam(g, t, "bp.cutoff", std::clamp(m.transientCutoffHz * 0.55f / std::pow(sz, 0.4f), 220.0f, 8000.0f));
    pushParam(g, t, "bp.q", std::clamp(0.9f + (1.0f - m.damping) * 2.5f, 0.8f, 4.0f));
    pushParam(g, t, "bed.cutoff", std::clamp(260.0f / std::pow(sz, 0.3f), 80.0f, 1200.0f));
    const float bedWeight = std::clamp(0.10f + 0.25f * std::min(1.0f, energy), 0.05f, 0.45f);
    pushParam(g, t, "out.inputs.1.weight", bedWeight);
    return t;
}

} // namespace bro::engine
