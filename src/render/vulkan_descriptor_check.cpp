#include "render/vulkan_descriptor_check.h"

#include "util/log.h"

#include <algorithm>
#include <atomic>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace bro::render {
namespace {

struct Registry {
    std::mutex mutex;
    std::unordered_map<VkBuffer, VkDeviceSize> sizes;
    std::unordered_set<VkBuffer> warned;
    std::atomic<VkDeviceSize> maxStorage{0}, maxUniform{0};   // (read without the lock)
};

Registry& registry() {
    static Registry* r = new Registry();   // (never destroyed: buffers outlive statics at exit)
    return *r;
}

bool isStorage(VkDescriptorType t) {
    return t == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER || t == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC;
}
bool isUniform(VkDescriptorType t) {
    return t == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER || t == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
}

} // namespace

void descriptorCheckSetLimits(VkDeviceSize maxStorageRange, VkDeviceSize maxUniformRange) {
    auto& r = registry();
    std::lock_guard<std::mutex> lock(r.mutex);
    r.maxStorage = std::min(maxStorageRange, kStorageLengthRange);
    r.maxUniform = maxUniformRange;
}

void descriptorCheckNoteBuffer(VkBuffer buffer, VkDeviceSize size) {
    if (buffer == VK_NULL_HANDLE) return;
    auto& r = registry();
    std::lock_guard<std::mutex> lock(r.mutex);
    r.sizes[buffer] = size;
    r.warned.erase(buffer);
}

VkResult createBufferNoted(VkDevice device, const VkBufferCreateInfo& info, VkBuffer& buffer) {
    const VkResult res = vkCreateBuffer(device, &info, nullptr, &buffer);
    if (res == VK_SUCCESS) descriptorCheckNoteBuffer(buffer, info.size);
    return res;
}

void descriptorCheckForgetBuffer(VkBuffer buffer) {
    if (buffer == VK_NULL_HANDLE) return;
    auto& r = registry();
    std::lock_guard<std::mutex> lock(r.mutex);
    r.sizes.erase(buffer);
    r.warned.erase(buffer);
}

void updateDescriptorSetsChecked(VkDevice device, uint32_t count, const VkWriteDescriptorSet* writes) {
    if (count == 0) return;
    // The writes whose buffer infos need clamping, copied only when one does.
    std::vector<VkWriteDescriptorSet> patched;
    std::vector<std::vector<VkDescriptorBufferInfo>> infos;
    {
        auto& r = registry();
        // Taken at the first write whose buffer must be looked up: one that states its range, within
        // the limit, needs none, and nearly all of a frame's do.
        std::unique_lock<std::mutex> lock(r.mutex, std::defer_lock);
        for (uint32_t i = 0; i < count; ++i) {
            const VkWriteDescriptorSet& w = writes[i];
            const bool storage = isStorage(w.descriptorType), uniform = isUniform(w.descriptorType);
            if ((!storage && !uniform) || !w.pBufferInfo) continue;
            const VkDeviceSize limit = storage ? r.maxStorage : r.maxUniform;
            if (limit == 0) continue;
            for (uint32_t e = 0; e < w.descriptorCount; ++e) {
                const VkDescriptorBufferInfo& b = w.pBufferInfo[e];
                VkDeviceSize range = b.range;
                if (range != VK_WHOLE_SIZE && range <= limit) continue;
                if (!lock.owns_lock()) lock.lock();
                VkDeviceSize size = 0;
                if (const auto it = r.sizes.find(b.buffer); it != r.sizes.end()) size = it->second;
                if (range == VK_WHOLE_SIZE) {
                    if (size == 0) continue;   // (a buffer the engine did not create)
                    range = size > b.offset ? size - b.offset : 0;
                }
                if (range <= limit) continue;
                if (r.warned.insert(b.buffer).second) {
                    LOG_ERROR("Vulkan: a %s binding (binding %u) of %llu bytes at offset %llu, of a %llu-byte buffer, "
                              "is wider than the %llu bytes a shader can bind and read the length of; "
                              "clamped to it, the rest is unreachable",
                              storage ? "storage buffer" : "uniform buffer", w.dstBinding,
                              (unsigned long long)range, (unsigned long long)b.offset,
                              (unsigned long long)size, (unsigned long long)limit);
                }
                if (patched.empty()) patched.assign(writes, writes + count);
                if (infos.empty()) infos.resize(count);
                auto& mine = infos[i];
                if (mine.empty()) {
                    mine.assign(w.pBufferInfo, w.pBufferInfo + w.descriptorCount);
                    patched[i].pBufferInfo = mine.data();
                }
                mine[e].range = limit & ~VkDeviceSize(15);
            }
        }
    }
    vkUpdateDescriptorSets(device, count, patched.empty() ? writes : patched.data(), 0, nullptr);
}

} // namespace bro::render
