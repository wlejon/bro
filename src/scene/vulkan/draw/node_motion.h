#pragma once

// Where each mesh node (and each bone of a skinned one) put its points last
// render, so that temporal antialiasing can follow what moves of itself: a
// node walked over the ground, a skinned body's legs. The vertex stages read
// it as draw/mesh.bk's bones_then.

#include <bromath/mat.h>
#include <vulkan/vulkan.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace bro::scene::vk {

struct SceneFrame;

class NodeMotion {
public:
    /// Note where node `nodeId` is this render: `world`, times each of
    /// `bones` skinning matrices (column-major; 0 for a node without any).
    /// True when it was drawn last render and has moved since. `then` is
    /// given its last render's matrices, relative to this view's eye, three
    /// rows each: this render's own where it has none.
    bool note(const SceneFrame& frame, uint32_t nodeId, const bromath::Mat4& world, const float* palette,
              size_t bones, std::vector<float>& then);

private:
    struct Record {
        uint32_t render = 0;
        bool moved = false;
        std::array<double, 3> origin{};
        std::vector<float> now;    // absolute world, 3 rows a matrix, as of `render`
        std::vector<float> then;   // the same the render before, about the same origin
    };
    std::unordered_map<uint32_t, Record> records_;   // by node id
    uint32_t pruned_ = 0;                            // the render records_ was last cleared of old nodes
};

}  // namespace bro::scene::vk
