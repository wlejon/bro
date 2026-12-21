#pragma once

// An animal's body from tapered volumes: each a cone with round ends from a
// to b (anywhere: a muscle sits off its bone), swelling toward its middle by
// `mid`, its section `flat` wide for its height and fuller below its axis
// than above by `down` / `up`, from round to square by `square`; run
// together where they meet (a soft union of their distance fields, each
// part as softly as its own `melt`), less what
// the `cut` parts carve out of it (an eye's socket, a flank's hollow), and
// surfaced as one mesh (a vertex in each grid cell the surface crosses, at
// the mean of its edge crossings), skinned to the bones whose flesh lies
// nearest each vertex.
//
// A part's section is in its own frame: across it (`flat`) is level and
// square to it, its up square to that; a part near upright (a leg) has its
// up forward, so a leg's `up` is its front and `down` its back.

#include <bromath/vec.h>

#include <cstdint>
#include <vector>

namespace bro::scene::creature {

struct FleshPart {
    bromath::Vec3 a{0, 0, 0}, b{0, 0, 0};
    float ra = 0.0f, rb = 0.0f;
    float flat = 1.0f;   // how wide it is for its height (1: round)
    float flatb = 0.0f;  // the same at b, running evenly from one to the other (0: as `flat`)
    float mid = -1.0f;   // its radius halfway (m), swelling to it (< 0: a straight taper)
    float up = 1.0f;     // how far its section reaches above its axis, for its radius
    float down = 1.0f;   // and below it
    float square = 0.0f; // its section from round (0) to a box with rounded corners (1): a head's flat sides, a cannon, a hoof
    float melt = 0.0f;   // how softly it runs into the rest (m; 0: the body's melt)
    int run = 0;         // parts of one run (not 0) end to end are one volume: joined with no swelling where they meet
    bool cut = false;    // carved out of the rest, not added to it
    int bone = 0;
};

struct FleshOptions {
    float cell = 0.0125f;   // the surface's grain (m)
    float melt = 0.011f;    // how softly parts run together (m)
    float share = 0.026f;   // how far from a bone's own flesh it still holds (m)
    // Each bone's parent (-1 for a root), when given: a vertex is then held only by the bone that holds it most and
    // that bone's own line, its ancestors within two links and its children, so a limb never takes a hold across the
    // gap to another (a left paw's skin is not carried by the right paw beside it). Empty: every bone near enough.
    std::vector<int> parents;
};

struct FleshMesh {
    std::vector<float> positions, normals;   // xyz per vertex
    std::vector<uint32_t> indices;
    std::vector<float> weights;              // 4 per vertex
    std::vector<uint32_t> bones;             // 4 per vertex
};

/// False when there are no parts or the grid would pass `maxCells`.
bool buildFlesh(const std::vector<FleshPart>& parts, const FleshOptions& opts, FleshMesh& out,
                size_t maxCells = size_t(64) << 20);

} // namespace bro::scene::creature
