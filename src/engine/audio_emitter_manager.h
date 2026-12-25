#pragma once

#include "dynamics/world.h"
#include "engine/audio_materials.h"
#include "engine/audio_replay.h"
#include "engine/audio_timeline.h"

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace broaudio { class Engine; }

namespace bro::engine {

class DynamicsAudioBridge;
class WorldAcoustics;

struct AudioBudgetConfig {
    int maxRealVoices = 48;
    int maxClusterVoices = 12;
    float cpuBudgetShare = 0.25f;
    float clusterCellSize = 12.0f;
    float clusterDistanceM = 35.0f;
    float maxAudibleDistanceM = 400.0f;
};

struct WorldAudioStats {
    int activeVoices = 0;
    int virtualEmitters = 0;
    int clusteredVoices = 0;
    int totalEmitters = 0;
    int droppedExcitations = 0;
    int pooledSlots = 0;
    int promotedFromVirtual = 0;
    double estimatedCpuLoad = 0.0;
    int busImpacts = 0;
    int busContinuous = 0;
    int busFracture = 0;
    int busClusters = 0;
    int busReverb = 0;
};

struct EmitterDesc {
    std::string material = "concrete";
    float sizeMetres = 1.0f;
    float massKg = 1.0f;
    bool explicitMass = false;
    dynamics::BodyShape shape = dynamics::BodyShape::Box;
    float position[3] = {0.0f, 0.0f, 0.0f};
    float velocity[3] = {0.0f, 0.0f, 0.0f};
    uint32_t clockId = AudioTimeline::kEngineClockId;
    // A contact point heard briefly (a hit on a floor, a fracture, a GPU record without a
    // body): removed 5 s after it falls quiet, and shared, so a burst of them is a few
    // emitters, not one an event (see createEmitter).
    bool autoPrune = false;
};

struct EmitterExciteInput {
    AudioExciteKind kind = AudioExciteKind::Impact;
    float magnitude = 0.0f;
    double simTime = -1.0;        // < 0 uses current clock sim time
    float contactHardness = -1.0f; // < 0 uses emitter's own material hardness (or pairwise if partnerMaterialId set)
    uint16_t partnerMaterialId = 0xFFFFu;
    float impactSpeed = 0.0f;
    bool partnerAlreadyVoiced = false;
    bool hasPoint = false;
    float point[3] = {0.0f, 0.0f, 0.0f};
};

// Engine-owned world audio manager: emitter registry, pooled persistent synth
// voices, audibility ranking, CPU cost budgeting, analytic virtualization,
// regional texture clustering, dynamics bridge, and deterministic replay.
class WorldAudio {
public:
    WorldAudio();
    ~WorldAudio();
    WorldAudio(const WorldAudio&) = delete;
    WorldAudio& operator=(const WorldAudio&) = delete;

    AudioMaterialLibrary& materials() noexcept { return materials_; }
    const AudioMaterialLibrary& materials() const noexcept { return materials_; }

    DynamicsAudioBridge& dynamicsBridge() noexcept { return *dynamics_; }
    const DynamicsAudioBridge& dynamicsBridge() const noexcept { return *dynamics_; }
    WorldAcoustics& acoustics() noexcept { return *acoustics_; }
    const WorldAcoustics& acoustics() const noexcept { return *acoustics_; }

    // Listener pose (updated from SceneAudioSync / broaudio::Engine).
    void setListenerPose(const float pos[3], const float fwd[3], const float up[3], const float vel[3]);
    void listenerPosition(float out[3]) const noexcept;
    void listenerPose(float pos[3], float fwd[3], float up[3]) const noexcept;

    // What is loudest right now, from the last tick's audibility ranking: up
    // to eight emitters, where they are, how loud (0 - 1) and what they are
    // made of. The viewer's sound indicators (engine/captions.h) show these.
    struct HeardSound {
        float pos[3] = {0, 0, 0};
        float level = 0.0f;
        std::string material;
    };
    const std::vector<HeardSound>& heard() const noexcept { return heard_; }

    // Emitters. An autoPrune desc returns the autoPrune emitter already made for the same
    // material, clock, shape and half-octave of size whose position lies in the same
    // kContactCellM cell, if there is one, rather than making another.
    static constexpr float kContactCellM = 1.0f;
    uint32_t createEmitter(const EmitterDesc& desc);
    void destroyEmitter(uint32_t emitterId);
    bool hasEmitter(uint32_t emitterId) const;
    void setEmitterPose(uint32_t emitterId, const float pos[3], const float vel[3]);
    void setEmitterMaterial(uint32_t emitterId, std::string_view materialName);
    void setEmitterGeometry(uint32_t emitterId, float sizeMetres, dynamics::BodyShape shape,
                            float massKg, bool explicitMass = true);
    void setEmitterOcclusion(uint32_t emitterId, float occlusion);
    void setEmitterReverbSend(uint32_t emitterId, float sendAmount);
    float emitterOcclusion(uint32_t emitterId) const;
    float emitterReverbSend(uint32_t emitterId) const;
    void exciteEmitter(uint32_t emitterId, const EmitterExciteInput& input);

    // Direct regional cluster injection (used by GPU compaction & CPU overflow).
    void submitClusterEnergy(uint16_t materialId, const float pos[3],
                             float energy, float eventCount, float meanSizeM);

    // Budget configuration & telemetry
    void setBudget(const AudioBudgetConfig& cfg);
    const AudioBudgetConfig& budget() const noexcept { return budget_; }
    WorldAudioStats stats() const noexcept { return stats_; }
    void setSpatialHrtf(bool enabled, broaudio::Engine* audio);
    bool spatialHrtf() const noexcept { return hrtfEnabled_; }

    // The emitters that hold a voice now (WorldAcoustics casts its rays for these).
    struct VoicedTarget {
        uint32_t emitterId = 0;
        int playbackId = -1;
        float pos[3] = {0, 0, 0};
        float sizeMetres = 1.0f;
    };
    std::vector<VoicedTarget> voicedTargets() const;

    // Deterministic capture & replay
    void startCapture(double startSimTime);
    ReplayCapture stopCapture();
    bool capturing() const noexcept { return capturing_; }

    // The sim time `clockId` draws now: a registered clock's published time, else the
    // engine clock's (as of the last tick). Excitations without a simTime take it.
    double clockNow(uint32_t clockId) const;

    // Per-frame engine tick (called from Engine::frame and headless pump).
    void tick(broaudio::Engine* audio, AudioTimeline& timeline, double simTimeSec, float dtSec);

    // The audio engine was replaced (headless runFrames({ realAudio })): every playback and
    // bus id held is the old engine's. Forget them; emitters stay and take new voices.
    void audioEngineReplaced();

    // Release all audio playbacks on engine teardown.
    void shutdown(broaudio::Engine* audio);

private:
    struct PendingExcite {
        AudioExciteKind kind = AudioExciteKind::Impact;
        float magnitude = 0.0f;
        double simTime = 0.0;
        float contactHardness = -1.0f;
    };

    struct Emitter {
        uint32_t id = 0;
        uint16_t materialId = 0;
        dynamics::BodyShape shape = dynamics::BodyShape::Box;
        float sizeMetres = 1.0f;
        float massKg = 1.0f;
        bool explicitMass = false;
        float pos[3] = {0, 0, 0};
        float vel[3] = {0, 0, 0};
        float occlusion = 0.0f;
        float reverbSend = 0.0f;
        float virtualEnergy = 0.0f;
        float continuousSlide = 0.0f;
        float continuousRoll = 0.0f;
        float lastContactHardness = -1.0f;
        uint16_t lastPartnerMaterialId = 0xFFFFu;
        int voiceSlot = -1;
        uint32_t clockId = AudioTimeline::kEngineClockId;
        bool autoPrune = false;
        uint64_t contactKey = 0; // its key in contactEmitters_ (autoPrune only)
        double lastActiveSec = 0.0;
        std::vector<PendingExcite> pending;
    };

    struct VoiceSlot {
        int playbackId = -1;
        uint32_t ownerEmitterId = 0;
        AudioMaterialArchetype archetype = AudioMaterialArchetype::Modal;
        uint16_t configuredMat = 0xFFFFu;
        uint16_t configuredPartnerMat = 0xFFFFu;
        dynamics::BodyShape configuredShape = dynamics::BodyShape::Box;
        float configuredSize = -1.0f;
        float configuredHardness = -2.0f;
        float configuredMass = -1.0f;
        uint32_t configuredRev = 0;
        bool farTier = false;
        bool muted = true;
    };

    struct ClusterCell {
        uint16_t materialId = 0;
        int32_t cx = 0, cy = 0, cz = 0;
        float posSum[3] = {0, 0, 0};
        float energy = 0.0f;
        float rateAccum = 0.0f;
        float sizeAccum = 0.0f;
        float weightSum = 0.0f;
        int playbackId = -1;
        float smoothedGain = 0.0f;
    };

    void ensureBuses(broaudio::Engine* audio);
    int spawnArchetypeVoice(broaudio::Engine* audio, AudioMaterialArchetype arch, uint32_t seed);
    int acquireVoiceSlot(broaudio::Engine* audio, AudioMaterialArchetype arch, bool wantFar);
    void configureSlotForEmitter(broaudio::Engine* audio, VoiceSlot& slot, const Emitter& e,
                                 float hardness, bool snapState);
    void updateClusters(broaudio::Engine* audio, float dtSec);
    // Fade out and give back `e`'s voice slot, if it holds one.
    void releaseVoice(broaudio::Engine* audio, Emitter& e);

    AudioMaterialLibrary materials_;
    std::unique_ptr<DynamicsAudioBridge> dynamics_;
    std::unique_ptr<WorldAcoustics> acoustics_;
    AudioBudgetConfig budget_;
    WorldAudioStats stats_;

    float listenerPos_[3] = {0, 0, 0};
    float listenerFwd_[3] = {0, 0, -1};
    float listenerUp_[3] = {0, 1, 0};
    float listenerVel_[3] = {0, 0, 0};
    std::vector<HeardSound> heard_;

    uint32_t nextEmitterId_ = 1;
    std::unordered_map<uint32_t, Emitter> emitters_;
    // autoPrune emitters by contactKey, a hash of material, clock, shape, size and cell
    // (a hit is checked against the emitter's own material, clock and shape).
    std::unordered_map<uint64_t, uint32_t> contactEmitters_;
    void eraseEmitter(std::unordered_map<uint32_t, Emitter>::iterator it);
    std::vector<VoiceSlot> voicePool_;
    std::unordered_map<uint64_t, ClusterCell> clusters_;
    std::vector<int> freeClusterPbs_;

    bool busesInit_ = false;
    bool hrtfEnabled_ = true;
    bool capturing_ = false;
    ReplayCapture capture_;
    double lastSimTime_ = 0.0;
    const AudioTimeline* timeline_ = nullptr; // the engine's, from the first tick
};

} // namespace bro::engine
