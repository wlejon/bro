// Dedicated exportable external-memory ComputeBuffer allocation for zero-copy
// VRAM sharing between bro::render::VulkanCompute and brotensor (Vulkan / CUDA).

#include "render/vulkan_compute.h"
#include "render/vulkan_context.h"

#include <algorithm>
#include <atomic>
#include <cstring>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <vulkan/vulkan_win32.h>
#elif defined(__linux__)
#include <unistd.h>
#endif

namespace bro::render {

namespace {

std::atomic<uint64_t> g_nextExportedComputeId{0x80000000ULL};

VkDeviceSize roundUpExportSize(VkDeviceSize n) {
    constexpr VkDeviceSize kAlign = 4096;
    const VkDeviceSize minSz = std::max<VkDeviceSize>(n, kAlign);
    return (minSz + kAlign - 1) & ~(kAlign - 1);
}

}  // namespace

std::shared_ptr<ComputeBuffer> VulkanCompute::createExportedBuffer(VkDeviceSize size, std::string* error) {
    if (!available() || !context_ || !context_->hasExternalMemory()) {
        if (error) *error = "external GPU memory export is unavailable on this device";
        return nullptr;
    }
#if !defined(__linux__) && !defined(_WIN32)
    (void)size;
    if (error) *error = "external GPU memory export is unsupported on this platform";
    return nullptr;
#else
    if (!background_ && owner_->deferredBytes >= (32ull * 1024 * 1024)) reclaim();
    const VkDevice dev = context_->device();
    const VkDeviceSize reqBytes = roundUpExportSize(size);

#if defined(_WIN32)
    constexpr VkExternalMemoryHandleTypeFlagBits kHandleType =
        VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT;
    auto getWin32Fn = reinterpret_cast<PFN_vkGetMemoryWin32HandleKHR>(
        vkGetDeviceProcAddr(dev, "vkGetMemoryWin32HandleKHR"));
    if (!getWin32Fn) {
        if (error) *error = "vkGetMemoryWin32HandleKHR unavailable";
        return nullptr;
    }
#else
    constexpr VkExternalMemoryHandleTypeFlagBits kHandleType =
        VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
    auto getFdFn = reinterpret_cast<PFN_vkGetMemoryFdKHR>(
        vkGetDeviceProcAddr(dev, "vkGetMemoryFdKHR"));
    if (!getFdFn) {
        if (error) *error = "vkGetMemoryFdKHR unavailable";
        return nullptr;
    }
#endif

    VkBufferUsageFlags usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT |
                               VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                               VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
                               VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
    if (context_->hasRayQuery()) {
        usage |= VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR;
    }

    VkExternalMemoryBufferCreateInfo extBufInfo{};
    extBufInfo.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO;
    extBufInfo.handleTypes = kHandleType;

    VkBufferCreateInfo bci{};
    bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bci.pNext = &extBufInfo;
    bci.size = reqBytes;
    bci.usage = usage;
    bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

    VkBuffer buf = VK_NULL_HANDLE;
    if (vkCreateBuffer(dev, &bci, nullptr, &buf) != VK_SUCCESS) {
        if (error) *error = "vkCreateBuffer failed for exported ComputeBuffer";
        return nullptr;
    }

    VkMemoryRequirements req{};
    vkGetBufferMemoryRequirements(dev, buf, &req);
    const uint32_t memType = context_->findMemoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (memType == VulkanContext::kNoMemoryType) {
        vkDestroyBuffer(dev, buf, nullptr);
        if (error) *error = "no device-local memory type for exported ComputeBuffer";
        return nullptr;
    }

    const VkDeviceSize allocSize = std::max(reqBytes, req.size);
    if (allocSize > reqBytes) {
        vkDestroyBuffer(dev, buf, nullptr);
        bci.size = allocSize;
        if (vkCreateBuffer(dev, &bci, nullptr, &buf) != VK_SUCCESS) {
            if (error) *error = "vkCreateBuffer resize failed for exported ComputeBuffer";
            return nullptr;
        }
        vkGetBufferMemoryRequirements(dev, buf, &req);
    }

    VkMemoryAllocateFlagsInfo flagsInfo{};
    flagsInfo.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO;
    flagsInfo.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;

    VkMemoryDedicatedAllocateInfo dedInfo{};
    dedInfo.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO;
    dedInfo.pNext = &flagsInfo;
    dedInfo.buffer = buf;

    VkExportMemoryAllocateInfo exportInfo{};
    exportInfo.sType = VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO;
    exportInfo.pNext = &dedInfo;
    exportInfo.handleTypes = kHandleType;

    VkMemoryAllocateInfo mai{};
    mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.pNext = &exportInfo;
    mai.allocationSize = std::max(allocSize, req.size);
    mai.memoryTypeIndex = memType;

    VkDeviceMemory mem = VK_NULL_HANDLE;
    if (vkAllocateMemory(dev, &mai, nullptr, &mem) != VK_SUCCESS) {
        vkDestroyBuffer(dev, buf, nullptr);
        if (error) *error = "vkAllocateMemory failed for exported ComputeBuffer";
        return nullptr;
    }
    if (vkBindBufferMemory(dev, buf, mem, 0) != VK_SUCCESS) {
        vkFreeMemory(dev, mem, nullptr);
        vkDestroyBuffer(dev, buf, nullptr);
        if (error) *error = "vkBindBufferMemory failed for exported ComputeBuffer";
        return nullptr;
    }

    auto exp = std::make_unique<ExportedComputeBufferInfo>();
#if defined(_WIN32)
    VkMemoryGetWin32HandleInfoKHR getInfo{};
    getInfo.sType = VK_STRUCTURE_TYPE_MEMORY_GET_WIN32_HANDLE_INFO_KHR;
    getInfo.memory = mem;
    getInfo.handleType = kHandleType;
    HANDLE handle = nullptr;
    if (getWin32Fn(dev, &getInfo, &handle) != VK_SUCCESS || !handle) {
        vkFreeMemory(dev, mem, nullptr);
        vkDestroyBuffer(dev, buf, nullptr);
        if (error) *error = "vkGetMemoryWin32HandleKHR failed";
        return nullptr;
    }
    exp->win32Handle = handle;
#else
    VkMemoryGetFdInfoKHR getInfo{};
    getInfo.sType = VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR;
    getInfo.memory = mem;
    getInfo.handleType = kHandleType;
    int fd = -1;
    if (getFdFn(dev, &getInfo, &fd) != VK_SUCCESS || fd < 0) {
        vkFreeMemory(dev, mem, nullptr);
        vkDestroyBuffer(dev, buf, nullptr);
        if (error) *error = "vkGetMemoryFdKHR failed";
        return nullptr;
    }
    exp->fd = fd;
#endif
    exp->id = g_nextExportedComputeId.fetch_add(1, std::memory_order_relaxed);
    exp->memory = mem;
    exp->allocBytes = mai.allocationSize;
    std::memcpy(exp->deviceUuid, context_->deviceUUID(), 16);

    std::shared_ptr<ComputeBuffer> b(new ComputeBuffer());
    b->owner_ = owner_;
    b->buffer_ = buf;
    b->allocId_ = 0;
    b->address_ = context_->bufferAddress(buf);
    b->size_ = size;
    b->capacity_ = mai.allocationSize;
    b->exported_ = std::move(exp);
    owner_->buffers.insert(b.get());

    const ComputeAccess fill{b->address_, b->capacity_, true};
    if (VkCommandBuffer cmd = commands({&fill, 1}); cmd != VK_NULL_HANDLE) {
        vkCmdFillBuffer(cmd, b->buffer_, 0, VK_WHOLE_SIZE, 0);
    }
    return b;
#endif
}

}  // namespace bro::render
