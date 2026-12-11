#include "scene/vulkan/draw/scene_draw_stats.h"

#include "render/vulkan_context.h"
#include "render/vulkan_util.h"
#include "scene/vulkan/draw/scene_mesh_drawer.h"
#include "scene/vulkan/frame/scene_frame.h"
#include "scene/vulkan/frame/scene_vk_device.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <unordered_map>

namespace bro::scene::vk {

namespace {
std::atomic<bool> g_counting{false};
}

void SceneDrawStats::enable() { g_counting.store(true, std::memory_order_relaxed); }

void SceneDrawStats::record(SceneFrame& frame) {
    recorded_ = false;
    if (!g_counting.load(std::memory_order_relaxed)) return;
    struct Copy { VkBuffer from; VkDeviceSize at; };
    std::vector<Copy> copies;
    entries_.clear();
    std::unordered_map<uint32_t, uint32_t> levels;
    const auto add = [&](const std::vector<uint32_t>& list, bool translucent) {
        for (const uint32_t i : list) {
            const MeshDraw& d = frame.lists.meshes[i];
            Entry e;
            e.draw.nodeId = d.nodeId;
            e.draw.level = levels[d.nodeId]++;
            e.draw.triangles = d.indexCount / 3;
            e.draw.translucent = translucent;
            const auto take = [&](VkBuffer from, VkDeviceSize command, int slot) {
                e.words[slot] = static_cast<uint32_t>(copies.size());
                copies.push_back({from, command + offsetof(VkDrawIndexedIndirectCommand, instanceCount)});
            };
            if (d.culledIn(0)) {
                take(d.cullViews->commands, d.cullViews->command[0], 0);
                if (d.culledIn(InstanceCullViews::kLate))
                    take(d.cullViews->commands, d.cullViews->command[InstanceCullViews::kLate], 1);
            } else if (d.emptyIn(0)) {
                e.draw.instances = 0;
            } else if (d.indirect) {
                take(d.indirect, d.indirectOffset, 0);
            } else {
                e.draw.instances = d.instanceCount;
            }
            entries_.push_back(e);
        }
    };
    add(frame.lists.opaque, false);
    add(frame.lists.translucent, true);
    add(frame.lists.fleeting, true);
    add(frame.lists.overlay, false);

    const VkDeviceSize bytes = std::max<VkDeviceSize>(copies.size() * 4, 4);
    if (buffer_.size < bytes) {
        SceneVkAllocator& allocator = frame.gpu.allocator;
        allocator.destroyBuffer(buffer_);
        if (!allocator.createBuffer(bytes * 2, VK_BUFFER_USAGE_TRANSFER_DST_BIT, allocator.readbackMemory(), buffer_))
            return;
    }
    // (The draws have read the commands; the late cull wrote the last of them.)
    VkMemoryBarrier before{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    before.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    before.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    vkCmdPipelineBarrier(frame.cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                         VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &before, 0, nullptr, 0, nullptr);
    for (size_t i = 0; i < copies.size(); ++i) {
        const VkBufferCopy region{copies[i].at, i * 4, 4};
        vkCmdCopyBuffer(frame.cmd, copies[i].from, buffer_.buffer, 1, &region);
    }
    render::cmdBufferBarrier(frame.cmd, buffer_.buffer, 0, VK_WHOLE_SIZE, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
    recorded_ = true;
}

bool SceneDrawStats::read(SceneVkDevice& device, std::vector<Draw>& out) {
    if (!recorded_ || ticket_ == 0 || !buffer_.mappedData || !device.context().queue().wait(ticket_)) return false;
    const auto* words = static_cast<const uint32_t*>(buffer_.mappedData);
    for (const Entry& e : entries_) {
        Draw d = e.draw;
        for (const uint32_t w : e.words)
            if (w != kNone) d.instances += words[w];
        out.push_back(d);
    }
    return true;
}

}  // namespace bro::scene::vk
