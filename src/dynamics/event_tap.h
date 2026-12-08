#pragma once

// The events of every step since they were last taken. hits(), fractures() and a Solid's
// contactEvents() hold only the last step's; a reader that looks once a frame (the audio
// bridge) misses the rest when a frame steps the world more than once. A tap, once turned
// on, keeps them all with the time each step ended at, until taken.

#include "dynamics/solid.h"
#include "dynamics/structure.h"
#include "dynamics/world.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace bro::dynamics {

struct TappedHit {
    Hit hit;
    double time = 0.0;  // the world's simTime() at the end of the step that made it
};

struct TappedFracture {
    FractureInfo info;
    std::string material;  // the structure's, as it was when the step ended
    double time = 0.0;
};

struct WorldEvents {
    std::vector<TappedHit> hits;
    std::vector<TappedFracture> fractures;
    std::uint64_t dropped = 0;  // past the tap's cap, since the last take
};

struct TappedSolidContact {
    SolidContactEvent ev;
    double time = 0.0;
};

struct TappedSolidBreak {
    SolidBreakEvent ev;
    double time = 0.0;
};

struct SolidEvents {
    std::vector<TappedSolidContact> contacts;
    std::vector<TappedSolidBreak> breaks;
    std::uint64_t dropped = 0;
};

// Kept per world or solid. Its vectors are written by the step (on the stepping thread for
// World::stepAsync) and read only once the step is joined.
struct WorldTap {
    static constexpr std::size_t kMaxHits = 16384;
    static constexpr std::size_t kMaxFractures = 4096;
    bool on = false;
    WorldEvents events;
};

struct SolidTap {
    static constexpr std::size_t kMaxContacts = 16384;
    static constexpr std::size_t kMaxBreaks = 4096;
    bool on = false;
    SolidEvents events;
};

}  // namespace bro::dynamics
