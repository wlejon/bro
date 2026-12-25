#pragma once

#include "dynamics/world.h"
#include "engine/audio_materials.h"
#include "engine/audio_replay.h"

#include <cstdint>
#include <vector>

namespace bro::engine {

// Cached 3D continuum (Lamb spheroidal PDE) and 27-node triquadratic hexahedral
// FEM pairwise impact solver + multi-stage fracture/debris cascade synthesizer
// for offline / animated-film audio rendering (`bro.audio.renderReplay`).
class AudioPairCache {
public:
    struct PairImpactSpec {
        uint16_t bodyMatId = 0;
        uint16_t partnerMatId = 0xFFFFu; // 0xFFFFu = default rigid concrete floor
        dynamics::BodyShape shape = dynamics::BodyShape::Box;
        float sizeMetres = 1.0f;
        float massKg = 1.0f;
        float speedMps = 2.4f;
        float contactHardness = -1.0f;
        uint32_t variantSeed = 1;
        int sampleRate = 48000;
    };

    // Synthesize (or fetch from thread-safe cache) a calibrated mono impact waveform
    // at 1 m reference scale (pre-`referenceGain(bodyMatId)`), combining cached 64-mode
    // 3D continuum/FEM contact-and-modal radiation with material-specific nonlinear
    // buckling shimmer (sheet_metal) or granular mineral micro-crush (masonry).
    // Returns empty if the body is static (massKg <= 0) or unsuitable for continuum solve.
    static std::vector<float> renderPairImpact(const AudioMaterialLibrary& materials,
                                               const PairImpactSpec& spec,
                                               float magnitude);

    // Expand a single structural fracture excitation into a deterministic multi-stage
    // destruction narrative (pre-stress crackle, primary structural snap, staggered
    // smaller splinter/cleavage snaps, and settling shard/rubble debris impacts).
    static std::vector<RecordedExcitation> expandFractureCascade(const AudioMaterialLibrary& materials,
                                                                 const RecordedExcitation& ev,
                                                                 uint32_t sequenceSalt);

    static void clear();
    static size_t size();
};

} // namespace bro::engine
