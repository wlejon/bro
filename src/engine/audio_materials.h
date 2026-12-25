#pragma once

#include "dynamics/world.h"
#include <broaudio/synth/synth_graph.h>

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <future>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace bro::engine {

constexpr int kMaterialModeCount = 8;

enum class AudioMaterialArchetype : uint8_t {
    Modal = 0,   // steel, wood, plastic: 8-mode resonator + strike nonlinearity + stick-slip
    Masonry = 1, // concrete, stone, asphalt, earth: granular crunch + sub thump + crackle fracture
    Sheet = 2,   // sheet_metal: dense Chladni modes + nonlinear fold shimmer
    Brittle = 3, // glass: high-Q crystalline modes + shard cascade fracture resonator
    Count = 4,
};

// Physical acoustic description of a material. Every built-in and registered
// material maps onto one of 4 branchless SynthGraph archetypes so all voices
// of an archetype share a compiled 8-wide SIMD kernel.
struct AudioMaterialDesc {
    std::string name;
    AudioMaterialArchetype archetype = AudioMaterialArchetype::Modal;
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
    float nonlinearity = 0.25f;     // strike saturation / sheet fold drive
    float crackleRateHz = 85.0f;    // fracture micro-event impulse rate (Hz)
    float youngPa = 3.0e10f;        // Young's modulus: with a body's mass and size, how long a strike's contact lasts
    float yieldPa = 0.0f;           // contact pressure past which the material crushes or flows (0 = stays elastic)
    float lossFactor = 0.0f;        // structural loss factor eta (t60 = 2.2 / (eta * f)); 0 uses modeDecays directly
    float stopWeight = 0.0f;        // share of the sound a moving body makes by stopping (the contact force's change)
    std::array<float, kMaterialModeCount> modeRatios = {1.0f, 1.58f, 2.31f, 3.12f, 4.08f, 5.21f, 6.48f, 7.85f};
    std::array<float, kMaterialModeCount> modeDecays = {0.22f, 0.16f, 0.11f, 0.08f, 0.055f, 0.035f, 0.024f, 0.016f};
    std::array<float, kMaterialModeCount> modeGains  = {0.65f, 0.48f, 0.34f, 0.24f, 0.16f, 0.10f, 0.07f, 0.045f};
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

    // Register or override a material by name; returns its stable uint16_t id. Its loudness
    // calibration starts on a thread of its own, so the first strike need not wait for it.
    uint16_t registerMaterial(const AudioMaterialDesc& desc);
    // The id of `name`; an unknown name is material 0 (concrete), warned of once.
    uint16_t findOrDefault(std::string_view name) const;
    // Bumped each time the material is registered again (a voice set from it is stale).
    uint32_t revision(uint16_t id) const noexcept { return id < revision_.size() ? revision_[id] : 0; }
    const AudioMaterialDesc& get(uint16_t id) const;
    size_t count() const noexcept { return materials_.size(); }
    std::vector<std::string> names() const;

    // Canonical shared graphs per archetype (precompiled once per process).
    const std::shared_ptr<const broaudio::SynthGraph>& bodyGraph() const noexcept { return bodyGraphs_[0]; }
    const std::shared_ptr<const broaudio::SynthGraph>& bodyGraph(AudioMaterialArchetype arch) const noexcept;
    const std::shared_ptr<const broaudio::SynthGraph>& bodyGraphForMaterial(uint16_t materialId) const noexcept;
    const std::shared_ptr<const broaudio::SynthGraph>& clusterGraph() const noexcept { return clusterGraph_; }

    // Reference LUFS gain correction so calibrated materials hit consistent loudness at 1 m.
    float referenceGain(uint16_t materialId) const;

    // Build per-emitter SynthTrigger overrides applying size laws, shape class modal
    // ratios, and optional pairwise contact hardness. `massKg` is the body's mass, 0
    // for a static body (which makes no stopping sound).
    broaudio::SynthTrigger buildBodyTrigger(uint16_t materialId,
                                            float sizeMetres,
                                            dynamics::BodyShape shape,
                                            float contactHardness = -1.0f,
                                            uint32_t seed = 1,
                                            float massKg = 0.0f,
                                            bool levelled = true,
                                            uint16_t partnerMaterialId = 0xFFFFu) const;

    // Whether a body of this material, shape and mass is heard stopping: a compact
    // body (sphere, box, capsule) with mass, of a material with stopWeight > 0.
    bool hearsStop(uint16_t materialId, dynamics::BodyShape shape, float massKg) const;

    // A stop voice's level against its static voice: measured from the material's first
    // stop over sizes and masses (StopLevels), so a body heard stopping is as loud as the same
    // body static, whatever its mass. buildBodyTrigger applies it unless !levelled.
    struct StopLevels {
        static constexpr int kSizes = 8;   // 0.05 m, doubling to 6.4 m
        static constexpr int kMasses = 5;  // 0.001 .. 10x the solid's mass, by decades
        std::array<float, kSizes * kMasses> gain{};
        bool valid = false;
    };
    float stopMakeup(uint16_t materialId, float sizeMetres, float massKg) const;
    // Start measuring a material's StopLevels ahead of its first stop.
    void prepareStops(uint16_t materialId) const;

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
    void startCalibration(uint16_t id);

    std::array<std::shared_ptr<const broaudio::SynthGraph>,
               static_cast<size_t>(AudioMaterialArchetype::Count)> bodyGraphs_;
    std::shared_ptr<const broaudio::SynthGraph> clusterGraph_;
    std::vector<AudioMaterialDesc> materials_;
    mutable std::vector<float> refGain_;
    mutable std::vector<uint8_t> calibrated_;
    std::vector<std::shared_future<float>> pendingGain_;
    mutable std::vector<StopLevels> stopLevels_;
    mutable std::vector<uint8_t> stopLevelsReady_;
    mutable std::vector<std::shared_future<StopLevels>> pendingStopLevels_;
    void resetStopLevels(uint16_t id);
    void startStopLevels(uint16_t id) const; // on the material's first stop
    // A make-up measured for one (size, mass) cell while the table is still being
    // measured, keyed by material and quarter-octave size and quarter-decade mass.
    mutable std::unordered_map<uint64_t, float> stopDirect_;
    float stopMakeupDirect(uint16_t id, float sizeMetres, float massKg) const;
    std::vector<uint32_t> revision_;
    std::unordered_map<std::string, uint16_t> byName_;
    mutable std::unordered_set<std::string> warnedUnknown_;
};

} // namespace bro::engine
