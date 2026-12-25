#pragma once

#include "dynamics/world.h"
#include "engine/audio_materials.h"

#include <cstdint>
#include <string>
#include <vector>

namespace bro::engine {

class WorldAudio;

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
    uint16_t partnerMaterialId = 0xFFFFu;
    dynamics::BodyShape shape = dynamics::BodyShape::Box;
    AudioExciteKind kind = AudioExciteKind::Impact;
    float sizeMetres = 1.0f;
    float massKg = 0.0f;
    bool explicitMass = false;
    float magnitude = 0.0f;
    float contactHardness = -1.0f;
    float impactSpeed = 0.0f;
    float position[3] = {0.0f, 0.0f, 0.0f};
    float velocity[3] = {0.0f, 0.0f, 0.0f};
};

struct ReplayCapture {
    double startSimTime = 0.0;
    float listenerPos[3] = {0.0f, 0.0f, 0.0f};
    std::vector<RecordedExcitation> events;
};

enum class ReplayQualityMode : uint8_t {
    Auto = 0,     // Cached 3D continuum/FEM for dynamic massed bodies + multi-stage fracture cascades
    Film = 1,     // Force cached 3D continuum/FEM on all non-static impacts + fracture cascades
    Realtime = 2, // Strictly realtime 16-mode SynthGraph voices
};

struct ReplayRenderOptions {
    double durationSec = 2.0;
    int sampleRate = 48000;
    int channels = 1; // 1 = mono (default), 2 = stereo binaural HRTF
    float listenerPos[3] = {0.0f, 0.0f, 0.0f};
    float listenerFwd[3] = {0.0f, 0.0f, -1.0f};
    float listenerUp[3] = {0.0f, 1.0f, 0.0f};
    float speedOfSound = 343.0f;
    float refDistance = 2.0f;
    bool useListenerOverride = false;
    bool compiled = true;
    bool acoustics = false;
    ReplayQualityMode quality = ReplayQualityMode::Auto;
    const WorldAudio* worldAudio = nullptr;
};

// Deterministically renders a captured excitation stream offline to mono or
// interleaved stereo binaural PCM at `opts.sampleRate`, honouring physical
// size laws, pairwise contact hardness, distance attenuation, distance / c
// propagation delay, and optional world-acoustics occlusion + HRTF cues.
std::vector<float> renderExcitationReplay(const AudioMaterialLibrary& materials,
                                          const ReplayCapture& capture,
                                          const ReplayRenderOptions& opts);

} // namespace bro::engine
