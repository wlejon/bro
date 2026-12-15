// ComputeBuffers shared zero-copy with brotensor: dedicated exportable
// external memory (Vulkan / CUDA tensors), and host-visible mapped memory
// (CPU tensors).

#include "render/vulkan_compute.h"
#include "render/vulkan_context.h"
#include "render/vulkan_descriptor_check.h"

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
#else
#include <sys/mman.h>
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
    if (size > std::numeric_limits<VkDeviceSize>::max() - (64ull * 1024)) {
        if (error) *error = "ComputeBuffer export size overflow";
        return nullptr;
    }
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

    const uint32_t families[2] = {
        static_cast<uint32_t>(context_->queueFamilies().graphicsFamily),
        static_cast<uint32_t>(context_->queueFamilies().computeFamily),
    };
    VkBufferCreateInfo bci{};
    bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bci.pNext = &extBufInfo;
    bci.size = reqBytes;
    bci.usage = usage;
    bci.sharingMode = async() ? VK_SHARING_MODE_CONCURRENT : VK_SHARING_MODE_EXCLUSIVE;
    if (async()) {
        bci.queueFamilyIndexCount = 2;
        bci.pQueueFamilyIndices = families;
    }

    VkBuffer buf = VK_NULL_HANDLE;
    if (createBufferNoted(dev, bci, buf) != VK_SUCCESS) {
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
        if (createBufferNoted(dev, bci, buf) != VK_SUCCESS) {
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

std::shared_ptr<ComputeBuffer> VulkanCompute::createHostImportedBuffer(VkDeviceSize size, std::string* error) {
#if defined(_WIN32)
    (void)size;
    if (error) *error = "host memory import is unavailable on this platform";
    return nullptr;
#else
    if (!available() || !context_ || !context_->hasExternalMemoryHost()) {
        if (error) *error = "host memory import is unavailable on this device";
        return nullptr;
    }
    const VkDevice dev = context_->device();
    auto getHostProps = reinterpret_cast<PFN_vkGetMemoryHostPointerPropertiesEXT>(
        vkGetDeviceProcAddr(dev, "vkGetMemoryHostPointerPropertiesEXT"));
    if (!getHostProps) {
        if (error) *error = "vkGetMemoryHostPointerPropertiesEXT unavailable";
        return nullptr;
    }
    // Whole pages, at the import's alignment (and the CPU's page, which Metal
    // needs to wrap the same pages).
    const VkDeviceSize align = std::max<VkDeviceSize>(
        {context_->hostPointerAlignment(), static_cast<VkDeviceSize>(::getpagesize()), 256});
    if (size > std::numeric_limits<VkDeviceSize>::max() - align) {
        if (error) *error = "ComputeBuffer host-import size overflow";
        return nullptr;
    }
    const VkDeviceSize bytes = std::max<VkDeviceSize>(align, (size + align - 1) / align * align);
    void* host = ::mmap(nullptr, static_cast<size_t>(bytes), PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (host == MAP_FAILED) {
        if (error) *error = "could not map " + std::to_string(bytes) + " bytes of host memory";
        return nullptr;
    }
    if (reinterpret_cast<uintptr_t>(host) % align != 0) {
        ::munmap(host, static_cast<size_t>(bytes));
        if (error) *error = "host memory is not aligned for import";
        return nullptr;
    }
    constexpr VkExternalMemoryHandleTypeFlagBits kHandleType =
        VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT;
    VkMemoryHostPointerPropertiesEXT hostProps{VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT};
    if (getHostProps(dev, kHandleType, host, &hostProps) != VK_SUCCESS || hostProps.memoryTypeBits == 0) {
        ::munmap(host, static_cast<size_t>(bytes));
        if (error) *error = "the device cannot import this host memory";
        return nullptr;
    }

    VkBufferUsageFlags usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT |
                               VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                               VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
                               VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
    if (context_->hasRayQuery()) {
        usage |= VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR;
    }
    VkExternalMemoryBufferCreateInfo extBufInfo{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO};
    extBufInfo.handleTypes = kHandleType;
    const uint32_t families[2] = {
        static_cast<uint32_t>(context_->queueFamilies().graphicsFamily),
        static_cast<uint32_t>(context_->queueFamilies().computeFamily),
    };
    VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bci.pNext = &extBufInfo;
    bci.size = bytes;
    bci.usage = usage;
    bci.sharingMode = async() ? VK_SHARING_MODE_CONCURRENT : VK_SHARING_MODE_EXCLUSIVE;
    if (async()) {
        bci.queueFamilyIndexCount = 2;
        bci.pQueueFamilyIndices = families;
    }
    VkBuffer buf = VK_NULL_HANDLE;
    if (vkCreateBuffer(dev, &bci, nullptr, &buf) != VK_SUCCESS) {
        ::munmap(host, static_cast<size_t>(bytes));
        if (error) *error = "vkCreateBuffer failed for a host-imported ComputeBuffer";
        return nullptr;
    }
    VkMemoryRequirements req{};
    vkGetBufferMemoryRequirements(dev, buf, &req);
    const uint32_t typeBits = req.memoryTypeBits & hostProps.memoryTypeBits;
    uint32_t memType = VulkanContext::kNoMemoryType;
    if (typeBits != 0) {
        memType = context_->findMemoryType(typeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                                         VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    }
    if (memType == VulkanContext::kNoMemoryType || req.size > bytes) {
        vkDestroyBuffer(dev, buf, nullptr);
        ::munmap(host, static_cast<size_t>(bytes));
        if (error) *error = "no coherent memory type imports this host memory";
        return nullptr;
    }

    VkMemoryAllocateFlagsInfo flagsInfo{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO};
    flagsInfo.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
    VkImportMemoryHostPointerInfoEXT importInfo{VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT};
    importInfo.pNext = &flagsInfo;
    importInfo.handleType = kHandleType;
    importInfo.pHostPointer = host;
    VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    mai.pNext = &importInfo;
    mai.allocationSize = bytes;
    mai.memoryTypeIndex = memType;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    if (vkAllocateMemory(dev, &mai, nullptr, &mem) != VK_SUCCESS) {
        vkDestroyBuffer(dev, buf, nullptr);
        ::munmap(host, static_cast<size_t>(bytes));
        if (error) *error = "vkAllocateMemory failed importing host memory";
        return nullptr;
    }
    if (vkBindBufferMemory(dev, buf, mem, 0) != VK_SUCCESS) {
        vkFreeMemory(dev, mem, nullptr);
        vkDestroyBuffer(dev, buf, nullptr);
        ::munmap(host, static_cast<size_t>(bytes));
        if (error) *error = "vkBindBufferMemory failed for a host-imported ComputeBuffer";
        return nullptr;
    }

    auto exp = std::make_unique<ExportedComputeBufferInfo>();
    exp->id = g_nextExportedComputeId.fetch_add(1, std::memory_order_relaxed);
    exp->memory = mem;
    exp->allocBytes = bytes;
    exp->hostPtr = host;
    exp->hostBytes = static_cast<size_t>(bytes);
    std::memcpy(exp->deviceUuid, context_->deviceUUID(), 16);

    std::shared_ptr<ComputeBuffer> b(new ComputeBuffer());
    b->owner_ = owner_;
    b->buffer_ = buf;
    b->allocId_ = 0;
    b->address_ = context_->bufferAddress(buf);
    b->size_ = size;
    b->capacity_ = bytes;
    b->mapped_ = host;
    b->exported_ = std::move(exp);
    owner_->buffers.insert(b.get());
    return b;  // (Anonymous pages read zero.)
#endif
}

std::shared_ptr<ComputeBuffer> VulkanCompute::createMappedBuffer(VkDeviceSize size, std::string* error) {
    if (!available() || !context_) {
        if (error) *error = "the GPU device cannot reach buffers by address";
        return nullptr;
    }
    constexpr VkDeviceSize kGranule = 256;
    if (size > ~VkDeviceSize{0} - kGranule) {
        if (error) *error = "could not allocate a GPU buffer of that size";
        return nullptr;
    }
    const VkDeviceSize capacity = std::max(kGranule, (size + kGranule - 1) / kGranule * kGranule);
    VkBufferUsageFlags usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT |
                               VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                               VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
                               VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
    if (context_->hasRayQuery()) {
        usage |= VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR;
    }
    std::shared_ptr<ComputeBuffer> b(new ComputeBuffer());
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkDeviceSize offset = 0;
    void* mapped = nullptr;
    if (!context_->createBuffer(capacity, usage,
                                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                                b->buffer_, memory, offset, b->allocId_, mapped, async()) ||
        !mapped) {
        if (b->buffer_ != VK_NULL_HANDLE) context_->destroyBuffer(b->buffer_, b->allocId_);
        b->buffer_ = VK_NULL_HANDLE;
        b->allocId_ = 0;
        if (error) *error = "could not allocate a " + std::to_string(capacity) + "-byte host-visible GPU buffer";
        return nullptr;
    }
    std::memset(mapped, 0, static_cast<size_t>(capacity));
    b->owner_ = owner_;
    b->address_ = context_->bufferAddress(b->buffer_);
    b->size_ = size;
    b->capacity_ = capacity;
    b->mapped_ = mapped;
    owner_->buffers.insert(b.get());
    return b;
}

}  // namespace bro::render
