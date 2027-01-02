#include "scene/vulkan/draw/node_motion.h"
#include "scene/vulkan/frame/scene_aside.h"

#include "render/vulkan_compute.h"
#include "scene/vulkan/frame/scene_frame.h"
#include "scene/vulkan/frame/scene_vk_device.h"

#include <cstring>

namespace bro::scene::vk {

namespace {

constexpr size_t kRows = 12;           // floats a matrix: three rows
constexpr uint32_t kPruneEvery = 256;  // renders

void writeRows(const bromath::Mat4& m, float* out) {
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 4; ++c) out[r * 4 + c] = m.at(r, c);
}

void deferDestroyBuffer(SceneGpu& gpu, SceneVkBuffer& buf) {
    gpu.allocator.destroyBuffer(buf);
}

}  // namespace

void NodeMotion::cleanup(SceneGpu& gpu) {
    for (GpuHistories* held : {&gpuVerts_, &gpuRows_, &gpuHooks_}) {
        for (auto& [_, h] : *held) gpu.allocator.destroyBuffer(h.snapshot);
        held->clear();
    }
    pendingCopies_.clear();
    records_.clear();
    rows_.clear();
    written_.clear();
}

void NodeMotion::recordCopies(VkCommandBuffer cmd) {
    if (pendingCopies_.empty()) return;
    VkMemoryBarrier pre{};
    pre.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    pre.srcAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT;
    pre.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd,
                         VK_PIPELINE_STAGE_VERTEX_INPUT_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT,
                         VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &pre, 0, nullptr, 0, nullptr);

    for (const PendingCopy& c : pendingCopies_) {
        if (c.src == VK_NULL_HANDLE || c.dst == VK_NULL_HANDLE || c.bytes == 0) continue;
        VkBufferCopy region{0, 0, c.bytes};
        vkCmdCopyBuffer(cmd, c.src, c.dst, 1, &region);
    }

    VkMemoryBarrier post{};
    post.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    post.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    post.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    // (Compute too: the next frame's kernels write what was just copied from.)
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         0, 1, &post, 0, nullptr, 0, nullptr);
    pendingCopies_.clear();
}

void NodeMotion::prune(uint32_t render, SceneGpu* gpu) {
    if (render - pruned_ < kPruneEvery) return;
    for (auto* held : {&records_, &rows_})
        std::erase_if(*held, [&](const auto& r) { return render - r.second.render > 1; });
    std::erase_if(written_, [&](const auto& r) { return render - r.second.render > 1; });
    if (gpu) {
        auto pruneGpu = [&](GpuHistories& m) {
            for (auto it = m.begin(); it != m.end();) {
                if (render - it->second.render > 1) {
                    deferDestroyBuffer(*gpu, it->second.snapshot);
                    it = m.erase(it);
                } else {
                    ++it;
                }
            }
        };
        pruneGpu(gpuVerts_);
        pruneGpu(gpuRows_);
        pruneGpu(gpuHooks_);
    }
    pruned_ = render;
}

VkBuffer NodeMotion::snapshotGpuBuffer(SceneFrame& frame, GpuHistories& map, uint64_t key, VkBuffer src,
                                       VkDeviceSize bytes) {
    if (src == VK_NULL_HANDLE || bytes == 0) return VK_NULL_HANDLE;
    const uint32_t render = frame.view.frameIndex;
    prune(render, &frame.gpu);
    std::lock_guard<std::mutex> lock(snapshots_);
    const auto known = map.find(key);
    if ((known == map.end() || !known->second.snapshot.isValid() || known->second.bytes != bytes) && aside::refuse())
        return VK_NULL_HANDLE;
    GpuHistory& h = known != map.end() ? known->second : map[key];
    if (!h.snapshot.isValid() || h.bytes != bytes) {
        deferDestroyBuffer(frame.gpu, h.snapshot);
        const VkBufferUsageFlags usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        if (!frame.gpu.allocator.createBuffer(bytes, usage, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, h.snapshot)) {
            h.valid = false;
            h.bytes = 0;
            return VK_NULL_HANDLE;
        }
        h.bytes = bytes;
        h.valid = false;
    }
    // (Asked again in the same render, by another node or pass, it answers the same.)
    if (!h.valid || h.queuedRender != render) {
        h.followed = h.valid && (render - h.render == 1);
        pendingCopies_.push_back({src, h.snapshot.buffer, bytes});
        h.queuedRender = render;
        h.render = render;
        h.valid = true;
    }
    return h.followed ? h.snapshot.buffer : VK_NULL_HANDLE;
}

VkBuffer NodeMotion::noteHookBuffer(SceneFrame& frame, VkBuffer buffer, VkDeviceSize bytes) {
    uint64_t key = 0;
    static_assert(sizeof(buffer) <= sizeof(key));
    std::memcpy(&key, &buffer, sizeof(buffer));
    return snapshotGpuBuffer(frame, gpuHooks_, key, buffer, bytes);
}

VkBuffer NodeMotion::noteGpuVertices(SceneFrame& frame, uint32_t nodeId, VkBuffer currentVb, VkDeviceSize bytes,
                                     const bromath::Mat4& world, std::vector<float>& then) {
    note(frame, nodeId, world, nullptr, 0, then, true);
    return snapshotGpuBuffer(frame, gpuVerts_, nodeId, currentVb, bytes);
}

VkBuffer NodeMotion::noteInstanceBuffer(SceneFrame& frame, uint32_t nodeId,
                                        const std::shared_ptr<render::ComputeBuffer>& rows, size_t count) {
    if (!rows || !rows->buffer() || count == 0) return VK_NULL_HANDLE;
    const uint32_t render = frame.view.frameIndex;
    prune(render, &frame.gpu);
    const auto known = written_.find(nodeId);
    if (known == written_.end() && aside::refuse()) return VK_NULL_HANDLE;
    Written& rec = known != written_.end() ? known->second : written_[nodeId];
    bool sameInPlace = false;
    if (!rec.now || rec.render != render) {
        const bool consecutive = rec.now && render - rec.render == 1 && rec.count == count;
        if (consecutive && rec.now != rows) {
            rec.then = std::move(rec.now);
        } else {
            sameInPlace = (rec.now == rows) || !rec.now;
            rec.then = nullptr;
        }
        rec.now = rows;
        rec.count = count;
        rec.render = render;
    } else if (!rec.then) {
        sameInPlace = true;
    }
    if (rec.then && rec.then->buffer()) return rec.then->buffer();
    if (sameInPlace) {
        const VkDeviceSize bytes = static_cast<VkDeviceSize>(count) * 16u * sizeof(float);
        if (rows->size() >= bytes) {
            return snapshotGpuBuffer(frame, gpuRows_, nodeId, rows->buffer(), bytes);
        }
    }
    return VK_NULL_HANDLE;
}

bool NodeMotion::note(const SceneFrame& frame, uint32_t nodeId, const float* rows, size_t count, uint64_t generation,
                      std::vector<float>& then) {
    const uint32_t render = frame.view.frameIndex;
    prune(render);
    const auto known = rows_.find(nodeId);
    if (known == rows_.end() && aside::refuse()) return false;
    Record& rec = known != rows_.end() ? known->second : rows_[nodeId];
    const size_t floats = count * 16;
    if (rec.render != render && rec.generation == generation && !rec.now.empty() && rec.now.size() == floats) {
        rec.moved = false;
        rec.render = render;
    } else if (rec.now.empty() || rec.render != render) {
        const bool known = !rec.now.empty() && render - rec.render == 1 && rec.now.size() == floats;
        std::swap(rec.now, rec.then);
        rec.now.assign(rows, rows + floats);
        rec.generation = generation;
        rec.moved = known && std::memcmp(rec.then.data(), rec.now.data(), floats * sizeof(float)) != 0;
        rec.render = render;
    }
    if (rec.moved) then = rec.then;
    return rec.moved;
}

bool NodeMotion::note(const SceneFrame& frame, uint32_t nodeId, const bromath::Mat4& world, const float* palette,
                      size_t bones, std::vector<float>& then, bool alwaysWriteThen) {
    const uint32_t render = frame.view.frameIndex;
    prune(render);

    const auto found = records_.find(nodeId);
    if (found == records_.end() && aside::refuse()) return false;
    Record& rec = found != records_.end() ? found->second : records_[nodeId];
    const size_t floats = (bones ? bones : 1) * kRows;
    const bool fresh = rec.now.empty();
    if (fresh || rec.render != render) {
        // Two renders apart (hidden between, or just made): it came from nowhere.
        const bool known = !fresh && render - rec.render == 1 && rec.now.size() == floats;
        std::swap(rec.now, rec.then);
        rec.now.resize(floats);
        if (bones) {
            for (size_t b = 0; b < bones; ++b) {
                bromath::Mat4 m;
                std::memcpy(m.data, palette + b * 16, sizeof(m.data));
                writeRows(bromath::mmul(world, m), rec.now.data() + b * kRows);
            }
        } else {
            writeRows(world, rec.now.data());
        }
        if (known) {
            // The world's origin may have been moved under everything.
            for (int a = 0; a < 3; ++a) {
                const float shift = static_cast<float>(rec.origin[a] - frame.view.origin[a]);
                if (shift == 0.0f) continue;
                for (size_t i = 0; i < floats; i += kRows) rec.then[i + a * 4 + 3] += shift;
            }
        } else {
            rec.then = rec.now;
        }
        rec.moved = known && std::memcmp(rec.then.data(), rec.now.data(), floats * sizeof(float)) != 0;
        rec.render = render;
        rec.origin = frame.view.origin;
    }
    if (!rec.moved && !bones && !alwaysWriteThen) return false;
    then = rec.then;
    const float eye[3] = {frame.view.eye.x, frame.view.eye.y, frame.view.eye.z};
    for (size_t i = 0; i < then.size(); i += kRows)
        for (int a = 0; a < 3; ++a) then[i + a * 4 + 3] -= eye[a];
    return rec.moved || alwaysWriteThen;
}

}  // namespace bro::scene::vk
