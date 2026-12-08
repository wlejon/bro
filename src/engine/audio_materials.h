#pragma once

#include "dynamics/world.h"
#include <broaudio/synth/synth_graph.h>

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace bro::engine {

constexpr int kMaterialModeCount = 6;

// Physical acoustic description of a material. Every built-in and registered
// material maps onto the canonical excitation-driven SynthGraph shape so one
// compiled kernel (and Stage 4 SIMD batching) serves all bodies.
struct AudioMaterialDesc {
    std::string name;
    float hardness = 0.6f;          // 0..1: shapes contact attack & transient brightness
    float density = 2400.0f;        // kg/m^3: sets mechanical impedance (admittance split)
    float baseFreqHz = 420.0f;      // fundamental resonance at 1.0 m characteristic size
    float damping = 0.5f;           // 0..1: higher = shorter modal ring
    float loudnessDb = 0.0f;        // relative acoustic radiation efficiency (dB)
    float modalWeight = 0.75f;      // resonator share vs broadband transient
    float transientWeight = 0.45f;  // direct broadband impact click/thud share
    float transientCutoffHz = 2800.0f;
    float scrapeCutoffHz = 1400.0f;
    float scrapeQ = 2.0f;
    float rollCutoffHz = 240.0f;
    float fractureCutoffHz = 2400.0f;
    std::array<float, kMaterialModeCount> modeRatios = {1.0f, 1.58f, 2.31f, 3.12f, 4.08f, 5.21f};
    std::array<float, kMaterialModeCount> modeDecays = {0.22f, 0.16f, 0.11f, 0.08f, 0.055f, 0.035f};
    std::array<float, kMaterialModeCount> modeGains  = {0.65f, 0.48f, 0.34f, 0.24f, 0.16f, 0.10f};
};

// Pairwise physical contact solution between materials A and B.
struct ContactPairAcoustics {
    float effectiveHardness = 0.5f;   // harmonic mean 2*hA*hB / (hA + hB)
    float energyShareA = 0.5f;        // fraction of contact energy entering body A
    float energyShareB = 0.5f;        // fraction of contact energy entering body B
    float transientCutoffHz = 2000.0f;
    float impactAttackSec = 0.0006f;
};

class AudioMaterialLibrary {
public:
    AudioMaterialLibrary();

    // Register or override a material by name; returns its stable uint16_t id.
    uint16_t registerMaterial(const AudioMaterialDesc& desc);
    uint16_t findOrDefault(std::string_view name) const;
    const AudioMaterialDesc& get(uint16_t id) const;
    size_t count() const noexcept { return materials_.size(); }
    std::vector<std::string> names() const;

    // Canonical shared graphs (precompiled once per process).
    const std::shared_ptr<const broaudio::SynthGraph>& bodyGraph() const noexcept { return bodyGraph_; }
    const std::shared_ptr<const broaudio::SynthGraph>& clusterGraph() const noexcept { return clusterGraph_; }

    // Reference LUFS gain correction so calibrated materials hit consistent loudness at 1 m.
    float referenceGain(uint16_t materialId) const;

    // Build per-emitter SynthTrigger overrides applying size laws, shape class modal
    // ratios, and optional pairwise contact hardness.
    broaudio::SynthTrigger buildBodyTrigger(uint16_t materialId,
                                            float sizeMetres,
                                            dynamics::BodyShape shape,
                                            float contactHardness = -1.0f,
                                            uint32_t seed = 1) const;

    // Build cluster texture trigger from material, rate (events/s), mean size, and spread.
    broaudio::SynthTrigger buildClusterTrigger(uint16_t materialId,
                                               float eventRateHz,
                                               float energy,
                                               float meanSizeM,
                                               uint32_t seed = 1) const;

    // Pairwise contact hardness & admittance energy split.
    ContactPairAcoustics contactPair(uint16_t matA, uint16_t matB) const;

    // Characteristic modal decay time (seconds) for analytic virtualization.
    float characteristicDecaySec(uint16_t materialId, float sizeMetres) const;

private:
    void initBuiltins();
    void ensureCalibrated(uint16_t id) const;

    std::shared_ptr<const broaudio::SynthGraph> bodyGraph_;
    std::shared_ptr<const broaudio::SynthGraph> clusterGraph_;
    std::vector<AudioMaterialDesc> materials_;
    mutable std::vector<float> refGain_;
    mutable std::vector<uint8_t> calibrated_;
    std::unordered_map<std::string, uint16_t> byName_;
};

} // namespace bro::engine
