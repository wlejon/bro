#pragma once

#include <vulkan/vulkan.h>

#include <cstdint>
#include <functional>

namespace bro::render {

class VulkanContext;

/// Device-local Vulkan buffer allocated with exportable external memory
/// (OPAQUE_FD on Linux, OPAQUE_WIN32 on Windows) for zero-CPU-staging
/// device-to-device copies with sibling GPU runtimes (e.g. brotensor Vulkan/CUDA).
class VulkanExternalBridgeBuffer {
public:
    VulkanExternalBridgeBuffer() = default;
    ~VulkanExternalBridgeBuffer() { destroy(); }

    VulkanExternalBridgeBuffer(const VulkanExternalBridgeBuffer&) = delete;
    VulkanExternalBridgeBuffer& operator=(const VulkanExternalBridgeBuffer&) = delete;

    /// Set optional hook invoked with `id()` right before the buffer is freed
    /// so importers can drop cached handles before the memory disappears.
    void setOnRelease(std::function<void(uint64_t)> fn) { onRelease_ = std::move(fn); }

    /// Ensure an exported buffer of at least `minBytes` exists on `ctx`.
    /// Reuses the current allocation when `ctx.device()` matches and `size() >= minBytes`.
    bool ensure(VulkanContext& ctx, VkDeviceSize minBytes);

    /// Release Vulkan buffer, memory, and exported OS handle.
    void destroy();

    bool isValid() const { return buffer_ != VK_NULL_HANDLE; }
    VkDevice ownerDevice() const { return device_; }
    VkBuffer buffer() const { return buffer_; }
    VkDeviceSize size() const { return size_; }
    uint64_t id() const { return id_; }
    int fd() const { return fd_; }
    void* win32Handle() const { return win32Handle_; }

    /// Flush pending compute work, record a synchronized VkBuffer copy, and wait.
    static bool copyBuffersSync(VulkanContext& ctx, VkBuffer src, VkDeviceSize srcOffset,
                                VkBuffer dst, VkDeviceSize dstOffset, VkDeviceSize size);

private:
    VkDevice device_ = VK_NULL_HANDLE;
    VkBuffer buffer_ = VK_NULL_HANDLE;
    VkDeviceMemory memory_ = VK_NULL_HANDLE;
    VkDeviceSize size_ = 0;
    uint64_t id_ = 0;
    int fd_ = -1;
    void* win32Handle_ = nullptr;
    std::function<void(uint64_t)> onRelease_;
};

}  // namespace bro::render
