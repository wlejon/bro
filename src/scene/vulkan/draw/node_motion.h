#pragma once

// Where each mesh node (and each bone of a skinned one) put its points last
// render, so that temporal antialiasing can follow what moves of itself: a
// node walked over the ground, a skinned body's legs, a flock's birds. The
// vertex stages read it as draw/mesh.bk's bones_then and instances_then.

#include <bromath/mat.h>
#include <vulkan/vulkan.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

namespace bro::render {
class ComputeBuffer;
}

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

    /// Note an instanced node's `count` rows (16 floats each) this render.
    /// True when as many were drawn last render and any has changed since:
    /// `then` is given them as they were.
    bool note(const SceneFrame& frame, uint32_t nodeId, const float* rows, size_t count, std::vector<float>& then);

    /// The same where a kernel wrote the rows: the buffer drawn last render,
    /// if as many were drawn from another than `rows`; null where they are
    /// the same, or were not drawn then.
    const render::ComputeBuffer* note(const SceneFrame& frame, uint32_t nodeId,
                                      const std::shared_ptr<render::ComputeBuffer>& rows, size_t count);

private:
    struct Written {
        uint32_t render = 0;
        size_t count = 0;
        std::shared_ptr<render::ComputeBuffer> now, then;
    };
    struct Record {
        uint32_t render = 0;
        bool moved = false;
        std::array<double, 3> origin{};
        std::vector<float> now;    // absolute world, 3 rows a matrix, as of `render`
        std::vector<float> then;   // the same the render before, about the same origin
    };
    void prune(uint32_t render);

    std::unordered_map<uint32_t, Record> records_;   // by node id
    std::unordered_map<uint32_t, Record> rows_;      // instanced nodes' rows, the same
    std::unordered_map<uint32_t, Written> written_;  // and those in kernels' buffers
    uint32_t pruned_ = 0;                            // the render they were last cleared of old nodes
};

}  // namespace bro::scene::vk
