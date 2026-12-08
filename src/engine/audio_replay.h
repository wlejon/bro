#pragma once

#include "dynamics/world.h"
#include "engine/audio_materials.h"

#include <cstdint>
#include <string>
#include <vector>

namespace bro::engine {

enum class AudioExciteKind : uint8_t {
    Impact = 0,
    Slide = 1,
    Roll = 2,
    Fracture = 3,
    Blast = 4,
};

struct RecordedExcitation {
    double simTime = 0.0;
    uint32_t emitterId = 0;
    uint16_t materialId = 0;
    dynamics::BodyShape shape = dynamics::BodyShape::Box;
    AudioExciteKind kind = AudioExciteKind::Impact;
    float sizeMetres = 1.0f;
    float massKg = 0.0f;
    float magnitude = 0.0f;
    float contactHardness = -1.0f;
    float position[3] = {0.0f, 0.0f, 0.0f};
    float velocity[3] = {0.0f, 0.0f, 0.0f};
};

struct ReplayCapture {
    double startSimTime = 0.0;
    float listenerPos[3] = {0.0f, 0.0f, 0.0f};
    std::vector<RecordedExcitation> events;
};

struct ReplayRenderOptions {
    double durationSec = 2.0;
    int sampleRate = 48000;
    float listenerPos[3] = {0.0f, 0.0f, 0.0f};
    float speedOfSound = 343.0f;
    float refDistance = 2.0f;
    bool useListenerOverride = false;
    bool compiled = true;
};

// Deterministically renders a captured excitation stream offline to mono PCM
// at `opts.sampleRate`, honouring physical size laws, pairwise contact hardness,
// distance attenuation, and distance / c air propagation delay. Bit-identical
// across repeated runs.
std::vector<float> renderExcitationReplay(const AudioMaterialLibrary& materials,
                                          const ReplayCapture& capture,
                                          const ReplayRenderOptions& opts);

} // namespace bro::engine
