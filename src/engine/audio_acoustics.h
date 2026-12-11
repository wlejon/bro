#pragma once

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace broaudio { class Engine; }

namespace bro::engine {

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
    float transmission = 0.0f;  // 0 = opaque solid, 0..1 = acoustic pass-through (glass/foliage)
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

// World acoustics solver: budgeted multi-ray graded occlusion across Scene
// BVHs + bound dynamics Worlds + optional occupancy grid, image-source early
// reflections (up to 4 taps per voiced emitter), and environment reverb send.
class WorldAcoustics {
public:
    void setConfig(const AcousticsConfig& cfg) noexcept { cfg_ = cfg; }
    const AcousticsConfig& config() const noexcept { return cfg_; }
    const AcousticsStats& stats() const noexcept { return stats_; }

    void setOccupancyGrid(const AcousticOccupancyGrid& grid);
    void clearOccupancyGrid();

    // Unified world raycast across active SceneGraph, bound dynamics::Worlds,
    // and optional 3D occupancy grid.
    AcousticRayHit raycast(const WorldAudio& worldAudio,
                           const float origin[3],
                           const float dir[3],
                           float maxDist) const;

    // Tick budgeted occlusion, early reflections, and environment reverb sends.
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

    AcousticRayHit raycastOccupancy(const float origin[3], const float dir[3], float maxDist) const;
    void updateEnvironment(const WorldAudio& worldAudio, float dtSec, int& raysUsed);

    AcousticsConfig cfg_;
    AcousticsStats stats_;
    AcousticOccupancyGrid grid_;
    std::unordered_map<uint32_t, EmitterAcousticState> emitterState_;
    std::unordered_map<int, EmitterAcousticState> playbackState_;
    size_t rrCursor_ = 0;
    float smoothedReverbSend_ = 0.06f;
    bool envInitialized_ = false;
};

} // namespace bro::engine
