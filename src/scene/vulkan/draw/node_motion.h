#pragma once

// Where each mesh node (and each bone of a skinned one) put its points last
// render, so that temporal antialiasing can follow what moves of itself: a
// node walked over the ground, a skinned body's legs, a flock's birds. The
// vertex stages read it as draw/mesh.bk's bones_then and instances_then.

#include "scene/vulkan/frame/scene_vk_allocator.h"

#include <bromath/mat.h>
#include <vulkan/vulkan.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace bro::render {
class ComputeBuffer;
}

namespace bro::scene::vk {

struct SceneFrame;
struct SceneGpu;

class NodeMotion {
public:
    void cleanup(SceneGpu& gpu);
    /// A render begins: what was not drawn in the last goes (now and then).
    void beginRender(uint32_t render, SceneGpu& gpu) { prune(render, &gpu); }

    /// Record queued end-of-frame GPU snapshots (previous-frame vertex / instance buffers).
    void recordCopies(VkCommandBuffer cmd);

    /// Note where node `nodeId` is this render: `world`, times each of
    /// `bones` skinning matrices (column-major; 0 for a node without any).
    /// True when it was drawn last render and has moved since. `then` is
    /// given its last render's matrices, relative to this view's eye, three
    /// rows each: this render's own where it has none.
    bool note(const SceneFrame& frame, uint32_t nodeId, const bromath::Mat4& world, const float* palette,
              size_t bones, std::vector<float>& then, bool alwaysWriteThen = false);

    /// Note a GPU-streamed vertex buffer (`MeshNode::externalVertexBuffer`) for
    /// `nodeId`. Returns the previous-frame snapshot `VkBuffer` (or null on the
    /// first frame) and fills `then` with last render's camera-relative model rows.
    VkBuffer noteGpuVertices(SceneFrame& frame, uint32_t nodeId, VkBuffer currentVb, VkDeviceSize bytes,
                             const bromath::Mat4& world, std::vector<float>& then);

    /// Note an instanced node's `count` rows (16 floats each) this render,
    /// `generation` being how often they have been written: rows of the same
    /// one have not moved, and are not read.
    /// True when as many were drawn last render and any has changed since:
    /// `then` is given them as they were.
    bool note(const SceneFrame& frame, uint32_t nodeId, const float* rows, size_t count, uint64_t generation,
              std::vector<float>& then);

    /// The same where a kernel wrote the rows: returns the previous-frame
    /// `VkBuffer` (either a swapped double-buffer or a GPU snapshot when the
    /// same `ComputeBuffer` is overwritten in place).
    VkBuffer noteInstanceBuffer(SceneFrame& frame, uint32_t nodeId,
                                const std::shared_ptr<render::ComputeBuffer>& rows, size_t count);

    /// Note a storage buffer a vertex hook places its vertices from (shared by
    /// as many nodes as read it). Returns a snapshot of it as the last render
    /// had it, or null where no hook read it then.
    VkBuffer noteHookBuffer(SceneFrame& frame, VkBuffer buffer, VkDeviceSize bytes);

private:
    struct Written {
        uint32_t render = 0;
        size_t count = 0;
        std::shared_ptr<render::ComputeBuffer> now, then;
    };
    struct GpuHistory {
        uint32_t render = 0;
        uint32_t queuedRender = 0;
        VkDeviceSize bytes = 0;
        SceneVkBuffer snapshot;
        bool valid = false;
        bool followed = false;   // it held the render before's as of `render`
    };
    using GpuHistories = std::unordered_map<uint64_t, GpuHistory>;
    struct PendingCopy {
        VkBuffer src = VK_NULL_HANDLE;
        VkBuffer dst = VK_NULL_HANDLE;
        VkDeviceSize bytes = 0;
    };
    struct Record {
        uint32_t render = 0;
        bool moved = false;
        uint64_t generation = 0;   // of an instanced node's rows, as of `render`
        std::array<double, 3> origin{};
        std::vector<float> now;    // absolute world, 3 rows a matrix, as of `render`
        std::vector<float> then;   // the same the render before, about the same origin
    };
    void prune(uint32_t render, SceneGpu* gpu = nullptr);
    VkBuffer snapshotGpuBuffer(SceneFrame& frame, GpuHistories& map, uint64_t key, VkBuffer src, VkDeviceSize bytes);

    std::unordered_map<uint32_t, Record> records_;       // by node id
    std::unordered_map<uint32_t, Record> rows_;          // instanced nodes' rows, the same
    std::unordered_map<uint32_t, Written> written_;      // and those in kernels' buffers
    GpuHistories gpuVerts_;                              // previous-frame snapshots of external VBs, by node id
    GpuHistories gpuRows_;                               // and of in-place instance rows
    GpuHistories gpuHooks_;                              // and of vertex hooks' buffers, by buffer
    std::vector<PendingCopy> pendingCopies_;
    std::mutex snapshots_;                               // the three above and the copies: nodes noted on lanes share them
    uint32_t pruned_ = 0;                                // the render they were last cleared of old nodes
};

}  // namespace bro::scene::vk
