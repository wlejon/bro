#include "render/vulkan_external_buffer.h"

#include "render/vulkan_compute.h"
#include "render/vulkan_context.h"
#include "render/vulkan_descriptor_check.h"
#include "render/vulkan_util.h"
#include "util/log.h"

#include <algorithm>
#include <atomic>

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

std::atomic<uint64_t> g_nextExternalBufId{1};

VkDeviceSize roundUpBridgeSize(VkDeviceSize n) {
    constexpr VkDeviceSize kAlign = 4096;
    const VkDeviceSize minSz = std::max<VkDeviceSize>(n, kAlign);
    return (minSz + kAlign - 1) & ~(kAlign - 1);
}

}  // namespace

bool VulkanExternalBridgeBuffer::ensure(VulkanContext& ctx, VkDeviceSize minBytes) {
    if (!ctx.isValid() || !ctx.hasExternalMemory()) return false;
#if !defined(__linux__) && !defined(_WIN32)
    (void)minBytes;
    return false;
#else
    if (buffer_ != VK_NULL_HANDLE && device_ == ctx.device() && size_ >= minBytes) {
        return true;
    }
    destroy();

    const VkDevice dev = ctx.device();
    const VkDeviceSize reqBytes = roundUpBridgeSize(minBytes);

#if defined(_WIN32)
    constexpr VkExternalMemoryHandleTypeFlagBits kHandleType =
        VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT;
    auto getWin32Fn = reinterpret_cast<PFN_vkGetMemoryWin32HandleKHR>(
        vkGetDeviceProcAddr(dev, "vkGetMemoryWin32HandleKHR"));
    if (!getWin32Fn) return false;
#else
    constexpr VkExternalMemoryHandleTypeFlagBits kHandleType =
        VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
    auto getFdFn = reinterpret_cast<PFN_vkGetMemoryFdKHR>(
        vkGetDeviceProcAddr(dev, "vkGetMemoryFdKHR"));
    if (!getFdFn) return false;
#endif

    VkExternalMemoryBufferCreateInfo extBufInfo{};
    extBufInfo.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO;
    extBufInfo.handleTypes = kHandleType;

    VkBufferCreateInfo bci{};
    bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bci.pNext = &extBufInfo;
    bci.size = reqBytes;
    bci.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

    VkBuffer buf = VK_NULL_HANDLE;
    if (createBufferNoted(dev, bci, buf) != VK_SUCCESS) {
        LOG_ERROR("Vulkan: failed to create a %zu-byte external buffer", static_cast<size_t>(bci.size));
        return false;
    }

    VkMemoryRequirements req{};
    vkGetBufferMemoryRequirements(dev, buf, &req);
    const uint32_t memType = ctx.findMemoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (memType == VulkanContext::kNoMemoryType) {
        vkDestroyBuffer(dev, buf, nullptr);
        return false;
    }

    // Re-create the buffer at exact allocation size if alignment enlarged req.size
    // so importer's VkMemoryRequirements match ext.size_bytes cleanly.
    const VkDeviceSize allocSize = std::max(reqBytes, req.size);
    if (allocSize > reqBytes) {
        vkDestroyBuffer(dev, buf, nullptr);
        bci.size = allocSize;
        if (createBufferNoted(dev, bci, buf) != VK_SUCCESS) {
            LOG_ERROR("Vulkan: failed to create a %zu-byte external buffer", static_cast<size_t>(bci.size));
            return false;
        }
        vkGetBufferMemoryRequirements(dev, buf, &req);
    }

    VkMemoryDedicatedAllocateInfo dedInfo{};
    dedInfo.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO;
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
        return false;
    }
    if (vkBindBufferMemory(dev, buf, mem, 0) != VK_SUCCESS) {
        vkFreeMemory(dev, mem, nullptr);
        vkDestroyBuffer(dev, buf, nullptr);
        return false;
    }

#if defined(_WIN32)
    VkMemoryGetWin32HandleInfoKHR getInfo{};
    getInfo.sType = VK_STRUCTURE_TYPE_MEMORY_GET_WIN32_HANDLE_INFO_KHR;
    getInfo.memory = mem;
    getInfo.handleType = kHandleType;
    HANDLE handle = nullptr;
    if (getWin32Fn(dev, &getInfo, &handle) != VK_SUCCESS || !handle) {
        vkFreeMemory(dev, mem, nullptr);
        vkDestroyBuffer(dev, buf, nullptr);
        return false;
    }
    win32Handle_ = handle;
#else
    VkMemoryGetFdInfoKHR getInfo{};
    getInfo.sType = VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR;
    getInfo.memory = mem;
    getInfo.handleType = kHandleType;
    int fd = -1;
    if (getFdFn(dev, &getInfo, &fd) != VK_SUCCESS || fd < 0) {
        vkFreeMemory(dev, mem, nullptr);
        vkDestroyBuffer(dev, buf, nullptr);
        return false;
    }
    fd_ = fd;
#endif

    device_ = dev;
    buffer_ = buf;
    memory_ = mem;
    size_ = mai.allocationSize;
    id_ = g_nextExternalBufId.fetch_add(1, std::memory_order_relaxed);
    return true;
#endif
}

void VulkanExternalBridgeBuffer::destroy() {
    if (id_ != 0 && onRelease_) {
        onRelease_(id_);
    }
    id_ = 0;
#if defined(_WIN32)
    if (win32Handle_) {
        CloseHandle(static_cast<HANDLE>(win32Handle_));
        win32Handle_ = nullptr;
    }
#elif defined(__linux__)
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }
#endif
    if (device_ != VK_NULL_HANDLE) {
        if (buffer_ != VK_NULL_HANDLE) vkDestroyBuffer(device_, buffer_, nullptr);
        if (memory_ != VK_NULL_HANDLE) vkFreeMemory(device_, memory_, nullptr);
    }
    device_ = VK_NULL_HANDLE;
    buffer_ = VK_NULL_HANDLE;
    memory_ = VK_NULL_HANDLE;
    size_ = 0;
}

bool VulkanExternalBridgeBuffer::copyBuffersSync(VulkanContext& ctx, VkBuffer src, VkDeviceSize srcOffset,
                                                 VkBuffer dst, VkDeviceSize dstOffset, VkDeviceSize size) {
    ctx.compute().flush();
    VkCommandBuffer cmd = ctx.beginSingleTimeCommands();
    if (cmd == VK_NULL_HANDLE) return false;
    cmdBufferBarrier(cmd, src, srcOffset, size,
                     VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                     VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_MEMORY_READ_BIT,
                     VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
    VkBufferCopy region{};
    region.srcOffset = srcOffset;
    region.dstOffset = dstOffset;
    region.size = size;
    vkCmdCopyBuffer(cmd, src, dst, 1, &region);
    cmdBufferBarrier(cmd, dst, dstOffset, size,
                     VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                     VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                     VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT);
    ctx.endSingleTimeCommands(cmd);
    return true;
}

}  // namespace bro::render
