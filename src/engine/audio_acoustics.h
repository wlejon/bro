#pragma once

#include "scene/rt_query_types.h"

#include <broaudio/spatial/spatial_chain.h>

#include <array>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace broaudio { class Engine; }

namespace bro::engine {

class SceneAudioSync;
class WorldAudio;

enum class AcousticEnvironment : uint8_t {
    Open = 0,
    StreetCanyon = 1,
    Interior = 2,
    Canopy = 3,
};

struct AcousticsConfig {
    bool enabled = true;
    int rayBudgetPerFrame = 96;
    float reflectionGain = 1.0f;
    float reverbGain = 1.0f;
    float maxReflectionDistanceM = 40.0f;
};

struct AcousticsStats {
    bool enabled = true;
    AcousticEnvironment environment = AcousticEnvironment::Open;
    float reverbSend = 0.06f;
    float roofShelter = 0.0f;
    float rt60Sec = 0.28f;
    float roomSize = 0.20f;
    float hfDamping = 0.45f;
    float meanFreePathM = 0.0f;
    float enclosure = 0.0f;
    uint64_t geometryGen = 0;
    int raysCastLastFrame = 0;
    int activeReflectionTaps = 0;
    float meanOcclusion = 0.0f;
    int diffractedEmitters = 0;
    float meanDiffractionDeltaM = 0.0f;
};

struct AcousticRayHit {
    bool hit = false;
    float distance = 0.0f;
    float normal[3] = {0.0f, 1.0f, 0.0f};
    float transmission = 0.0f;   // 0 = opaque solid, 0..1 = acoustic pass-through (glass/foliage)
    float absorptionMid = 0.15f; // mid-band surface absorption coefficient [0..1]
    float absorptionHf = 0.25f;  // high-frequency surface absorption coefficient [0..1]
};

struct PointAcousticsResult {
    float distance = 0.0f;
    float occlusion = 0.0f;
    bool diffracted = false;
    float diffractionDeltaM = 0.0f;
    int tapCount = 0;
    std::array<broaudio::EarlyReflectionTap, broaudio::kMaxEarlyReflections> taps{};
};

struct EnvironmentProbeResult {
    AcousticEnvironment environment = AcousticEnvironment::Open;
    float reverbSend = 0.06f;
    float roofShelter = 0.0f;
    float rt60Sec = 0.28f;
    float roomSize = 0.20f;
    float hfDamping = 0.45f;
    float meanFreePathM = 0.0f;
    float enclosure = 0.0f;
};

// Coarse 3D occupancy grid (e.g. synced from a GPU simulation) for world
// occlusion and reflection ray queries alongside SceneGraph BVHs & Box3D.
struct AcousticOccupancyGrid {
    float origin[3] = {0.0f, 0.0f, 0.0f};
    float cellSize = 1.0f;
    int dims[3] = {0, 0, 0};
    std::vector<uint8_t> cells; // non-zero = occupied
    bool valid() const noexcept {
        return cellSize > 0.0f && dims[0] > 0 && dims[1] > 0 && dims[2] > 0 &&
               cells.size() >= static_cast<size_t>(dims[0]) * dims[1] * dims[2];
    }
};

// World acoustics solver: budgeted multi-ray graded occlusion + Kurze-Anderson
// diffraction across Scene BVHs / VoxelWorld / GaussianSplat / Box3D / occupancy grid,
// bounce-to-listener validated early reflections with surface material absorption,
// and spherical Eyring/Sabine RT60 environment reverb coupling.
class WorldAcoustics {
public:
    static constexpr int kEnvProbeCount = 16;

    void setConfig(const AcousticsConfig& cfg) noexcept { cfg_ = cfg; }
    const AcousticsConfig& config() const noexcept { return cfg_; }
    const AcousticsStats& stats() const noexcept { return stats_; }

    void setSceneAudioSync(SceneAudioSync* sync) noexcept { sceneAudioSync_ = sync; }
    void setOccupancyGrid(const AcousticOccupancyGrid& grid);
    void clearOccupancyGrid();

    // Unified world raycast across active SceneGraph, bound dynamics::Worlds,
    // and optional 3D occupancy grid.
    AcousticRayHit raycast(const WorldAudio& worldAudio,
                           const float origin[3],
                           const float dir[3],
                           float maxDist) const;

    // Deterministic point acoustics evaluation (occlusion + diffraction +
    // bounce-to-listener validated early reflections), shared with offline replay.
    PointAcousticsResult evaluatePointAcoustics(const WorldAudio& worldAudio,
                                                const float lPos[3],
                                                const float lRight[3],
                                                const float pos[3],
                                                float sizeMetres,
                                                float speedOfSound,
                                                float sampleRate) const;

    // Deterministic 16-ray spherical room probe at `lPos` (Eyring/Sabine RT60 + enclosure).
    EnvironmentProbeResult probeEnvironmentAt(const WorldAudio& worldAudio,
                                              const float lPos[3]) const;

    // Tick budgeted occlusion, validated early reflections, and dynamic room reverb.
    void tick(WorldAudio& worldAudio, broaudio::Engine* audio, float dtSec);

    void reset();

private:
    struct EmitterAcousticState {
        float occlusion = 0.0f;
        bool initialized = false;
        int tapCount = 0;
        bool diffracted = false;
        float diffractionDeltaM = 0.0f;
    };

    struct GpuTargetCache {
        std::array<AcousticRayHit, 4> aperture{};
        std::array<AcousticRayHit, 16> bypass{};
        std::array<AcousticRayHit, 6> refl{};
        float apexes[8][3] = {};
        float lPos[3] = {};
        float pos[3] = {};
        float dist = 0.0f;
        float margin = 0.08f;
        bool valid = false;
    };
    struct PendingGpuTarget {
        uint64_t key = 0;
        int rayOffset = 0;
        float apexes[8][3] = {};
        float lPos[3] = {};
        float pos[3] = {};
        float dist = 0.0f;
        float margin = 0.08f;
    };
    struct PendingGpuBatch {
        uint64_t batchId = 0;
        uint64_t geometryGen = 0;
        std::vector<PendingGpuTarget> targets;
    };

    AcousticRayHit raycastOccupancy(const float origin[3], const float dir[3], float maxDist) const;
    AcousticRayHit raycastDynAndOcc(const WorldAudio& worldAudio, const float origin[3],
                                    const float dir[3], float maxDist) const;
    float evalTargetOcclusion(const WorldAudio& worldAudio,
                              const GpuTargetCache* gc,
                              const float lPos[3],
                              const float pos[3],
                              float sizeMetres,
                              int& raysUsed,
                              int rayBudget,
                              bool& outDiffracted,
                              float& outDiffDeltaM,
                              float& outDist) const;
    int evalTargetReflections(const WorldAudio& worldAudio,
                              const GpuTargetCache* gc,
                              const float lPos[3],
                              const float lRight[3],
                              const float pos[3],
                              float dist,
                              float sizeMetres,
                              float speedOfSound,
                              float sampleRate,
                              int& raysUsed,
                              broaudio::EarlyReflectionTap outTaps[broaudio::kMaxEarlyReflections]) const;

    uint64_t computeSceneGeometryGen() const;
    void invalidateGeometryCache();
    void pollGpuAcoustics();
    void queueGpuAcoustics(const WorldAudio& worldAudio, broaudio::Engine* audio,
                           const float lPos[3], float maxR, uint64_t geomGen);
    void updateEnvironment(const WorldAudio& worldAudio, broaudio::Engine* audio,
                           float dtSec, int& raysUsed);

    SceneAudioSync* sceneAudioSync_ = nullptr;
    AcousticsConfig cfg_;
    AcousticsStats stats_;
    AcousticOccupancyGrid grid_;
    std::unordered_map<uint32_t, EmitterAcousticState> emitterState_;
    std::unordered_map<int, EmitterAcousticState> playbackState_;
    size_t rrCursor_ = 0;
    size_t gpuRrCursor_ = 0;
    uint64_t lastGeometryGen_ = 0;
    float smoothedReverbSend_ = 0.06f;
    float smoothedRt60_ = 0.28f;
    float smoothedRoomSize_ = 0.20f;
    float smoothedHfDamping_ = 0.45f;
    bool envInitialized_ = false;
    bool gpuEnvReady_ = false;
    std::array<AcousticRayHit, kEnvProbeCount> gpuEnvHits_{};
    std::unordered_map<uint64_t, GpuTargetCache> gpuTargetHits_;
    std::vector<PendingGpuBatch> pendingGpuBatches_;
};

} // namespace bro::engine
