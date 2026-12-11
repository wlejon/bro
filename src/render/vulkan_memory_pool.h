#pragma once

#include <vulkan/vulkan.h>
#include <cstdint>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace bro::render {

/// What an allocation holds. Each kind has blocks of its own: a buffer may
/// not lie beside an optimal image without regard to bufferImageGranularity;
/// and an image that is drawn into is not bound beside one the GPU may be
/// writing as a transfer. With the two in one block, a frame's blits into a
/// texture's mips have faulted on NVIDIA's driver ("a bad write" inside a
/// live image, the device lost) as a target was made beside it: about one
/// load in forty of a scene that refills textures each frame, and none in 110
/// with them apart. Why is not known; BRO_VK_ADDRESSES=1 says what a fault
/// lay in.
enum class VulkanMemoryUse : uint32_t { Buffer = 0, Texture = 1, Target = 2 };

/// The kind for an image of these usages.
inline VulkanMemoryUse memoryUseOf(VkImageUsageFlags usage) {
    constexpr VkImageUsageFlags kDrawn = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    return (usage & kDrawn) != 0 ? VulkanMemoryUse::Target : VulkanMemoryUse::Texture;
}

struct VulkanFreeRange {
    VkDeviceSize offset = 0;
    VkDeviceSize size = 0;
};

struct VulkanMemoryBlock {
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkDeviceSize size = 0;
    uint32_t memoryTypeIndex = 0;
    VkMemoryPropertyFlags properties = 0;
    bool isHostVisible = false;
    void* mappedBase = nullptr;
    std::vector<VulkanFreeRange> freeRanges;
    size_t activeAllocations = 0;
};

struct VulkanAllocRecord {
    uint64_t id = 0;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkDeviceSize offset = 0;
    VkDeviceSize size = 0;
    void* mappedData = nullptr;
    bool isDedicated = false;
    bool isHostVisible = false;
    uint32_t poolKey = 0;
    VulkanMemoryBlock* blockPtr = nullptr;
};

struct VulkanBlockPool {
    std::vector<std::unique_ptr<VulkanMemoryBlock>> blocks;
};

/// Statistics for Vulkan memory sub-allocations and pooled blocks.
struct VulkanAllocatorStats {
    size_t totalAllocatedBytes = 0;
    size_t activeBlockCount = 0;
    size_t activeAllocationCount = 0;
    size_t dedicatedAllocationCount = 0;
    // VkDeviceMemory held, by whether it is mapped into the process (host
    // visible: the process's own committed memory) or not.
    size_t hostVisibleBytes = 0;
    size_t deviceOnlyBytes = 0;
};

/// High-performance chunked block sub-allocator for Vulkan buffers and images.
/// Pools allocations into 16 MB VkDeviceMemory chunks to prevent exceeding maxMemoryAllocationCount.
class VulkanMemoryPool {
public:
    static constexpr VkDeviceSize kDefaultBlockSize = 16 * 1024 * 1024ULL;
    /// The alignment of a sub-allocated buffer of this size or more (allocate()).
    static constexpr VkDeviceSize kBufferPage = 64 * 1024ULL;
    static constexpr VkDeviceSize kDedicatedThreshold = 8 * 1024 * 1024ULL;

    VulkanMemoryPool() = default;
    ~VulkanMemoryPool() = default;

    VulkanMemoryPool(const VulkanMemoryPool&) = delete;
    VulkanMemoryPool& operator=(const VulkanMemoryPool&) = delete;

    void cleanup(VkDevice device);

    bool allocate(VkDevice device, VkDeviceSize size, VkDeviceSize alignment,
                  uint32_t memoryTypeIndex, VkMemoryPropertyFlags properties, VulkanMemoryUse use,
                  uint64_t& outId, VkDeviceMemory& outMemory,
                  VkDeviceSize& outOffset, void*& outMappedData);

    void free(VkDevice device, uint64_t allocId);

    VulkanAllocatorStats stats() const;

    /// Buffer memory is allocated with VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT
    /// (the device has bufferDeviceAddress enabled). Set before the first
    /// allocation.
    void setBufferDeviceAddress(bool on) { bufferDeviceAddress_ = on; }

private:
    bool bufferDeviceAddress_ = false;
    mutable std::mutex mutex_;
    uint64_t nextAllocId_ = 0;
    std::unordered_map<uint32_t, VulkanBlockPool> pools_;
    std::unordered_map<uint64_t, VulkanAllocRecord> allocations_;
};

} // namespace bro::render
