#pragma once

#include "dynamics/world.h"
#include "dynamics/solid.h"
#include "engine/audio_timeline.h"

#include <cstdint>
#include <unordered_map>
#include <vector>

namespace bro::engine {

class WorldAudio;

// Bridges bound `dynamics::World` (Box3D + Structure) and `dynamics::Solid`
// instances into `WorldAudio` automatically: maps hits, continuous sliding and
// rolling contacts, and structural fractures into physically scaled excitations
// with pairwise contact hardness and persistent body-to-emitter identity.
class DynamicsAudioBridge {
public:
    void bindWorld(dynamics::World* world, uint32_t clockId = AudioTimeline::kEngineClockId);
    void unbindWorld(WorldAudio* audio, dynamics::World* world);
    void bindSolid(dynamics::Solid* solid, uint32_t clockId = AudioTimeline::kEngineClockId);
    void unbindSolid(WorldAudio* audio, dynamics::Solid* solid);

    void tick(WorldAudio& audio, double simTimeSec, float dtSec);

    std::vector<dynamics::World*> boundWorlds() const;

private:
    struct BoundWorld {
        dynamics::World* world = nullptr;
        uint32_t clockId = AudioTimeline::kEngineClockId;
        uint64_t lastStepCount = 0;
        std::unordered_map<uint32_t, uint32_t> bodyToEmitter;
        std::unordered_map<uint32_t, bool> hadContinuous;
    };

    struct BoundSolid {
        dynamics::Solid* solid = nullptr;
        uint32_t clockId = AudioTimeline::kEngineClockId;
        uint64_t lastStepCount = 0;
        std::unordered_map<uint32_t, uint32_t> bodyToEmitter;
        std::unordered_map<uint32_t, bool> hadContinuous;
    };

    uint32_t ensureWorldEmitter(WorldAudio& audio, BoundWorld& bw, uint32_t body);
    uint32_t ensureSolidEmitter(WorldAudio& audio, BoundSolid& bs, uint32_t body);
    void tickWorld(WorldAudio& audio, BoundWorld& bw, double simTimeSec);
    void tickSolid(WorldAudio& audio, BoundSolid& bs, double simTimeSec);

    std::vector<BoundWorld> worlds_;
    std::vector<BoundSolid> solids_;
    std::vector<dynamics::ContactState> contactScratch_;
};

} // namespace bro::engine
