#pragma once

#include "dynamics/event_tap.h"
#include "dynamics/world.h"
#include "engine/audio_timeline.h"

#include <cstdint>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace bro::engine {

class WorldAudio;

// Bridges bound `dynamics::World` (Box3D + Structure) instances into
// `WorldAudio` automatically: maps hits, continuous sliding and rolling
// contacts, and structural fractures into physically scaled excitations with
// pairwise contact hardness and persistent body-to-emitter identity.
//
// A bound world has its event tap on (dynamics/event_tap.h), so the events of
// every step since the last frame are heard, not only the last step's. Each is
// stamped on the bound clock: the clock's drawn time less how long before the
// world's newest step the event's step ended.
class DynamicsAudioBridge {
public:
    void bindWorld(dynamics::World* world, uint32_t clockId = AudioTimeline::kEngineClockId);
    void unbindWorld(WorldAudio* audio, dynamics::World* world);

    void tick(WorldAudio& audio);

    std::vector<dynamics::World*> boundWorlds() const;

private:
    struct BoundWorld {
        dynamics::World* world = nullptr;
        uint32_t clockId = AudioTimeline::kEngineClockId;
        uint64_t lastStepCount = 0;
        std::unordered_map<uint32_t, uint32_t> bodyToEmitter;
        std::unordered_set<uint32_t> hadContinuous;
    };

    uint32_t ensureWorldEmitter(WorldAudio& audio, BoundWorld& bw, uint32_t body);
    void tickWorld(WorldAudio& audio, BoundWorld& bw);

    std::vector<BoundWorld> worlds_;
    std::vector<dynamics::ContactState> contactScratch_;
    dynamics::WorldEvents worldEvents_;
};

} // namespace bro::engine
