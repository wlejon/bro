#pragma once

// What the camera was sent in a render, draw by draw: instances and
// triangles after the GPU's own culling (perf.drawCounts()). A culled or
// GPU-counted draw's instances are known only to the commands the GPU wrote
// (PassDrawCounts), so once asked for, each render copies those out as it
// ends. Nothing is recorded before the first call, and nothing waits until
// the counts are read.

#include "scene/vulkan/frame/scene_vk_allocator.h"

#include <vulkan/vulkan.h>

#include <cstdint>
#include <vector>

namespace bro::scene::vk {

struct SceneFrame;
class SceneVkDevice;

class SceneDrawStats {
public:
    struct Draw {
        uint32_t nodeId = 0;
        uint32_t level = 0;        // which of the node's draws: its level of detail, the finest 0
        uint32_t triangles = 0;    // of one instance
        uint64_t instances = 0;
        bool translucent = false;
    };

    /// Every scene's renders from now on are counted (process-wide).
    static void enable();

    /// Copy this render's counts out, its passes all recorded.
    void record(SceneFrame& frame);
    void submitted(uint64_t ticket) { if (recorded_) ticket_ = ticket; }
    /// The last counted render's draws, waiting for it; false before one.
    bool read(SceneVkDevice& device, std::vector<Draw>& out);
    void cleanup(SceneVkAllocator& allocator) { allocator.destroyBuffer(buffer_); }

private:
    static constexpr uint32_t kNone = ~0u;
    struct Entry {
        Draw draw;                   // its instances, when no command says
        uint32_t words[2] = {kNone, kNone};   // the commands' instance counts in buffer_
    };
    std::vector<Entry> entries_;
    SceneVkBuffer buffer_;
    uint64_t ticket_ = 0;
    bool recorded_ = false;
};

}  // namespace bro::scene::vk
