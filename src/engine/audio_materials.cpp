#include "engine/audio_materials.h"

#include <broaudio/ear/ear.h>

#include <algorithm>
#include <cmath>

namespace bro::engine {

namespace {

const char* kCanonicalBodyGraphJson = R"({
    "nodes": {
        "imp": { "type": "excite", "channel": "impact", "attack": 0.0005, "decay": 0.004 },
        "sl":  { "type": "excite", "channel": "slide",  "attack": 0.015,  "decay": 0.05 },
        "rl":  { "type": "excite", "channel": "roll",   "attack": 0.025,  "decay": 0.08 },
        "fr":  { "type": "excite", "channel": "fracture", "attack": 0.0003, "decay": 0.03 },
        "nw":  { "type": "noise", "color": "white" },
        "np":  { "type": "noise", "color": "pink" },
        "impBurst": { "type": "mul", "a": "nw", "b": "imp" },
        "impLp":    { "type": "filter", "mode": "lowpass", "input": "impBurst", "cutoff": 3000, "q": 0.85 },
        "resIn":    { "type": "mix", "inputs": [
            { "node": "impLp", "weight": 0.85 },
            { "node": "imp",   "weight": 0.35 }
        ] },
        "res": { "type": "resonator", "input": "resIn", "freq": 420, "modes": [
            { "ratio": 1.00, "decay": 0.22, "gain": 0.65 },
            { "ratio": 1.58, "decay": 0.16, "gain": 0.48 },
            { "ratio": 2.31, "decay": 0.11, "gain": 0.34 },
            { "ratio": 3.12, "decay": 0.08, "gain": 0.24 },
            { "ratio": 4.08, "decay": 0.055, "gain": 0.16 },
            { "ratio": 5.21, "decay": 0.035, "gain": 0.10 }
        ] },
        "slSrc": { "type": "mul", "a": "np", "b": "sl" },
        "slBp":  { "type": "filter", "mode": "bandpass", "input": "slSrc", "cutoff": 1400, "q": 2.0 },
        "rlSrc": { "type": "mul", "a": "np", "b": "rl" },
        "rlLp":  { "type": "filter", "mode": "lowpass", "input": "rlSrc", "cutoff": 240, "q": 1.1 },
        "frSrc": { "type": "mul", "a": "nw", "b": "fr" },
        "frBp":  { "type": "filter", "mode": "bandpass", "input": "frSrc", "cutoff": 2400, "q": 1.3 },
        "out": { "type": "mix", "inputs": [
            { "node": "res",   "weight": 0.75 },
            { "node": "impLp", "weight": 0.45 },
            { "node": "slBp",  "weight": 0.55 },
            { "node": "rlLp",  "weight": 0.55 },
            { "node": "frBp",  "weight": 0.70 }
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

std::array<float, kMaterialModeCount> shapeRatioMultipliers(dynamics::BodyShape shape) {
    switch (shape) {
    case dynamics::BodyShape::Slab:
        // Thin plate Chladni-like modes: denser mid/high partials.
        return {0.88f, 1.32f, 1.85f, 2.52f, 3.24f, 4.18f};
    case dynamics::BodyShape::Rod:
        // Free-free Euler-Bernoulli bar modes: 1, 2.756, 5.404, ...
        return {1.00f, 1.74f, 2.34f, 2.86f, 3.35f, 3.85f};
    case dynamics::BodyShape::Sphere:
        // Compact sphere: higher fundamental and wider harmonic spacing.
        return {1.18f, 1.56f, 2.12f, 2.68f, 3.32f, 4.05f};
    case dynamics::BodyShape::Capsule:
        return {1.05f, 1.62f, 2.24f, 2.95f, 3.62f, 4.35f};
    case dynamics::BodyShape::Mesh:
        return {0.92f, 1.44f, 2.02f, 2.76f, 3.55f, 4.42f};
    case dynamics::BodyShape::Box:
    default:
        return {1.00f, 1.00f, 1.00f, 1.00f, 1.00f, 1.00f};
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
    bodyGraph_ = broaudio::SynthGraph::fromJson(kCanonicalBodyGraphJson);
    clusterGraph_ = broaudio::SynthGraph::fromJson(kCanonicalClusterGraphJson);
    if (bodyGraph_) bodyGraph_->requestKernels();
    if (clusterGraph_) clusterGraph_->requestKernels();
    initBuiltins();
}

void AudioMaterialLibrary::initBuiltins() {
    // 0: concrete (default)
    AudioMaterialDesc concrete;
    concrete.name = "concrete";
    concrete.hardness = 0.78f;
    concrete.density = 2400.0f;
    concrete.baseFreqHz = 280.0f;
    concrete.damping = 0.78f;
    concrete.loudnessDb = 0.0f;
    concrete.modalWeight = 0.55f;
    concrete.transientWeight = 0.65f;
    concrete.transientCutoffHz = 2600.0f;
    concrete.scrapeCutoffHz = 1250.0f;
    concrete.scrapeQ = 1.6f;
    concrete.rollCutoffHz = 210.0f;
    concrete.fractureCutoffHz = 2100.0f;
    concrete.modeRatios = {1.00f, 1.48f, 2.13f, 2.89f, 3.74f, 4.82f};
    concrete.modeDecays = {0.13f, 0.09f, 0.065f, 0.045f, 0.03f, 0.02f};
    concrete.modeGains  = {0.62f, 0.44f, 0.30f, 0.20f, 0.13f, 0.08f};
    registerMaterial(concrete);

    // 1: stone
    AudioMaterialDesc stone = concrete;
    stone.name = "stone";
    stone.hardness = 0.86f;
    stone.density = 2700.0f;
    stone.baseFreqHz = 360.0f;
    stone.damping = 0.68f;
    stone.transientCutoffHz = 3600.0f;
    stone.scrapeCutoffHz = 1700.0f;
    stone.fractureCutoffHz = 2800.0f;
    stone.modeDecays = {0.17f, 0.12f, 0.085f, 0.06f, 0.04f, 0.025f};
    registerMaterial(stone);

    // 2: steel (long ringing inharmonic modes)
    AudioMaterialDesc steel;
    steel.name = "steel";
    steel.hardness = 0.96f;
    steel.density = 7850.0f;
    steel.baseFreqHz = 540.0f;
    steel.damping = 0.16f;
    steel.loudnessDb = 2.0f;
    steel.modalWeight = 0.95f;
    steel.transientWeight = 0.45f;
    steel.transientCutoffHz = 8200.0f;
    steel.scrapeCutoffHz = 3200.0f;
    steel.scrapeQ = 3.2f;
    steel.rollCutoffHz = 380.0f;
    steel.fractureCutoffHz = 4200.0f;
    steel.modeRatios = {1.00f, 2.756f, 4.18f, 5.404f, 6.92f, 8.93f};
    steel.modeDecays = {0.95f, 0.72f, 0.54f, 0.40f, 0.28f, 0.19f};
    steel.modeGains  = {0.72f, 0.56f, 0.44f, 0.32f, 0.22f, 0.15f};
    registerMaterial(steel);

    // 3: sheet_metal (bright dense metallic rattle)
    AudioMaterialDesc sheet = steel;
    sheet.name = "sheet_metal";
    sheet.hardness = 0.88f;
    sheet.density = 7800.0f;
    sheet.baseFreqHz = 310.0f;
    sheet.damping = 0.34f;
    sheet.transientCutoffHz = 6800.0f;
    sheet.scrapeCutoffHz = 2600.0f;
    sheet.modeRatios = {1.00f, 1.41f, 2.08f, 2.88f, 3.92f, 5.34f};
    sheet.modeDecays = {0.52f, 0.41f, 0.32f, 0.24f, 0.17f, 0.12f};
    registerMaterial(sheet);

    // 4: glass (very bright, crisp crystalline modes & shatter)
    AudioMaterialDesc glass;
    glass.name = "glass";
    glass.hardness = 0.94f;
    glass.density = 2500.0f;
    glass.baseFreqHz = 1150.0f;
    glass.damping = 0.24f;
    glass.loudnessDb = 1.0f;
    glass.modalWeight = 0.90f;
    glass.transientWeight = 0.50f;
    glass.transientCutoffHz = 11000.0f;
    glass.scrapeCutoffHz = 4500.0f;
    glass.scrapeQ = 4.0f;
    glass.rollCutoffHz = 650.0f;
    glass.fractureCutoffHz = 6400.0f;
    glass.modeRatios = {1.00f, 2.32f, 3.85f, 5.42f, 7.15f, 9.20f};
    glass.modeDecays = {0.58f, 0.42f, 0.30f, 0.22f, 0.15f, 0.10f};
    glass.modeGains  = {0.68f, 0.54f, 0.40f, 0.30f, 0.20f, 0.14f};
    registerMaterial(glass);

    // 5: wood (warm hollow resonant knock)
    AudioMaterialDesc wood;
    wood.name = "wood";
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
    wood.modeRatios = {1.00f, 1.62f, 2.48f, 3.41f, 4.55f, 5.80f};
    wood.modeDecays = {0.16f, 0.11f, 0.07f, 0.045f, 0.028f, 0.018f};
    wood.modeGains  = {0.72f, 0.48f, 0.30f, 0.18f, 0.10f, 0.06f};
    registerMaterial(wood);

    // 6: asphalt
    AudioMaterialDesc asphalt = concrete;
    asphalt.name = "asphalt";
    asphalt.hardness = 0.68f;
    asphalt.density = 2300.0f;
    asphalt.baseFreqHz = 210.0f;
    asphalt.damping = 0.85f;
    asphalt.transientCutoffHz = 1900.0f;
    asphalt.scrapeCutoffHz = 1050.0f;
    asphalt.modeDecays = {0.09f, 0.065f, 0.045f, 0.03f, 0.02f, 0.014f};
    registerMaterial(asphalt);

    // 7: earth (heavily damped low thud + granular noise)
    AudioMaterialDesc earth;
    earth.name = "earth";
    earth.hardness = 0.18f;
    earth.density = 1600.0f;
    earth.baseFreqHz = 115.0f;
    earth.damping = 0.94f;
    earth.loudnessDb = -3.0f;
    earth.modalWeight = 0.30f;
    earth.transientWeight = 0.85f;
    earth.transientCutoffHz = 620.0f;
    earth.scrapeCutoffHz = 540.0f;
    earth.scrapeQ = 0.9f;
    earth.rollCutoffHz = 130.0f;
    earth.fractureCutoffHz = 750.0f;
    earth.modeRatios = {1.00f, 1.38f, 1.88f, 2.45f, 3.12f, 3.90f};
    earth.modeDecays = {0.07f, 0.045f, 0.03f, 0.02f, 0.015f, 0.01f};
    earth.modeGains  = {0.65f, 0.35f, 0.20f, 0.12f, 0.07f, 0.04f};
    registerMaterial(earth);

    // 8: plastic (soft contact, hollow damped thwack)
    AudioMaterialDesc plastic;
    plastic.name = "plastic";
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
    plastic.modeRatios = {1.00f, 1.72f, 2.65f, 3.68f, 4.90f, 6.10f};
    plastic.modeDecays = {0.11f, 0.075f, 0.05f, 0.032f, 0.02f, 0.014f};
    plastic.modeGains  = {0.68f, 0.44f, 0.28f, 0.18f, 0.11f, 0.07f};
    registerMaterial(plastic);
}

uint16_t AudioMaterialLibrary::registerMaterial(const AudioMaterialDesc& desc) {
    if (desc.name.empty()) return 0;
    auto it = byName_.find(desc.name);
    if (it != byName_.end()) {
        materials_[it->second] = desc;
        calibrated_[it->second] = 0;
        refGain_[it->second] = 1.0f;
        return it->second;
    }
    const uint16_t id = static_cast<uint16_t>(materials_.size());
    materials_.push_back(desc);
    refGain_.push_back(1.0f);
    calibrated_.push_back(0);
    byName_[desc.name] = id;
    return id;
}

uint16_t AudioMaterialLibrary::findOrDefault(std::string_view name) const {
    if (name.empty()) return 0;
    auto it = byName_.find(std::string(name));
    return it != byName_.end() ? it->second : 0;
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

void AudioMaterialLibrary::ensureCalibrated(uint16_t id) const {
    if (id >= materials_.size() || calibrated_[id]) return;
    calibrated_[id] = 1;
    if (!bodyGraph_) return;
    broaudio::SynthRenderOptions ro;
    ro.sampleRate = 48000;
    ro.maxSeconds = 0.45;
    ro.compiled = false;
    ro.trigger = buildBodyTrigger(id, 1.0f, dynamics::BodyShape::Box, materials_[id].hardness, 1);
    ro.excitations = {{0.005, 0, broaudio::SynthExciteMode::Impulse, 1.0f}};
    const std::vector<float> pcm = broaudio::renderSynth(bodyGraph_, ro);
    if (pcm.empty()) return;
    broaudio::ear::Clip clip;
    clip.samples = pcm;
    clip.sampleRate = 48000;
    clip.channels = 1;
    const auto meas = broaudio::ear::measure(clip);
    const float refDb = std::isfinite(meas.loudness)
                            ? static_cast<float>(meas.loudness)
                            : (meas.rmsDb > -90.0 ? static_cast<float>(meas.rmsDb) : -24.0f);
    // Normalize reference 1.0 m hit at magnitude 1.0 toward -18 LUFS + material loudnessDb.
    const float targetDb = -18.0f + materials_[id].loudnessDb;
    const float diffDb = std::clamp(targetDb - refDb, -24.0f, 24.0f);
    refGain_[id] = std::pow(10.0f, diffDb / 20.0f);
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
    // Acoustic impedance proxy Z ~ sqrt(density * hardness); softer / lighter body absorbs more motion.
    const float zA = std::sqrt(std::max(10.0f, A.density) * hA);
    const float zB = std::sqrt(std::max(10.0f, B.density) * hB);
    const float invZ = 1.0f / std::max(1e-3f, (1.0f / zA) + (1.0f / zB));
    out.energyShareA = std::clamp((1.0f / zA) * invZ, 0.15f, 0.85f);
    out.energyShareB = 1.0f - out.energyShareA;
    // Contact duration lengthens sharply for soft impacts (Hertzian contact law).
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
    return std::clamp(m.modeDecays[0] * decayScale, 0.02f, 6.0f);
}

broaudio::SynthTrigger AudioMaterialLibrary::buildBodyTrigger(uint16_t materialId,
                                                              float sizeMetres,
                                                              dynamics::BodyShape shape,
                                                              float contactHardness,
                                                              uint32_t seed) const {
    broaudio::SynthTrigger t;
    t.seed = seed;
    t.jitter = false;
    if (!bodyGraph_) return t;

    const AudioMaterialDesc& m = get(materialId);
    const float sz = std::clamp(sizeMetres, 0.05f, 16.0f);
    // Size laws: f ~ 1 / L^0.95, decay ~ L^0.75.
    const float freq = std::clamp(m.baseFreqHz / std::pow(sz, 0.95f), 28.0f, 9500.0f);
    const float decayScale = std::pow(sz, 0.75f);
    const float H = contactHardness >= 0.0f ? std::clamp(contactHardness, 0.02f, 1.0f)
                                            : std::clamp(m.hardness, 0.02f, 1.0f);

    const float impAttack = std::clamp(0.00015f + 0.0045f * std::pow(1.0f - H, 2.0f), 0.00015f, 0.008f);
    const float impDecay = std::clamp(0.0018f + 0.012f * (1.0f - H) * std::sqrt(sz), 0.0015f, 0.035f);
    const float transientCut = std::clamp(m.transientCutoffHz * (0.20f + 1.15f * H * H) / std::pow(sz, 0.35f),
                                          220.0f, 14000.0f);

    const auto& g = *bodyGraph_;
    pushParam(g, t, "imp.attack", impAttack);
    pushParam(g, t, "imp.decay", impDecay);
    pushParam(g, t, "impLp.cutoff", transientCut);
    pushParam(g, t, "res.freq", freq);

    const auto shapeMul = shapeRatioMultipliers(shape);
    for (int i = 0; i < kMaterialModeCount; ++i) {
        const float ratio = m.modeRatios[static_cast<size_t>(i)] * shapeMul[static_cast<size_t>(i)];
        // High modes are excited less strongly by soft strikers.
        const float modeBright = i == 0 ? 1.0f : std::pow(0.35f + 0.65f * H, static_cast<float>(i) * 0.55f);
        const float decay = std::clamp(m.modeDecays[static_cast<size_t>(i)] * decayScale, 0.006f, 8.0f);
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

    pushParam(g, t, "out.inputs.0.weight", m.modalWeight);
    pushParam(g, t, "out.inputs.1.weight", m.transientWeight);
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
