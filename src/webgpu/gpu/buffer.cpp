#include "webgpu/gpu/resources.h"

#include "render/vulkan_context.h"
#include "render/vulkan_util.h"

#include <algorithm>
#include <cstring>
#include <limits>
#include <new>

namespace bro::webgpu {

namespace {

constexpr VkMemoryPropertyFlags kHost =
    VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;

std::string checkBuffer(const GPUDevice& device, const BufferDescriptor& d) {
    if (d.usage == 0 || (d.usage & ~BufferUsage::All) != 0) return "the usage is not a combination of GPUBufferUsage";
    if ((d.usage & BufferUsage::MapRead) && (d.usage & ~(BufferUsage::MapRead | BufferUsage::CopyDst)))
        return "MAP_READ goes only with COPY_DST";
    if ((d.usage & BufferUsage::MapWrite) && (d.usage & ~(BufferUsage::MapWrite | BufferUsage::CopySrc)))
        return "MAP_WRITE goes only with COPY_SRC";
    if (d.size > device.limits().maxBufferSize)
        return "its " + std::to_string(d.size) + " bytes are more than maxBufferSize (" +
               std::to_string(device.limits().maxBufferSize) + ")";
    return {};
}

VkBufferUsageFlags vkBufferUsage(uint32_t usage) {
    // Always a copy's destination: it is cleared before its first read.
    VkBufferUsageFlags vk = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    if (usage & BufferUsage::CopySrc) vk |= VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    if (usage & BufferUsage::Index) vk |= VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
    if (usage & BufferUsage::Vertex) vk |= VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
    if (usage & BufferUsage::Uniform) vk |= VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
    if (usage & BufferUsage::Storage) vk |= VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    // Indirect arguments are copied out to be checked (IndirectKernel).
    if (usage & BufferUsage::Indirect) vk |= VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    // A resolve's ticks become nanoseconds in place (TimestampKernel).
    if (usage & BufferUsage::QueryResolve) vk |= VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    return vk;
}

} // namespace

GPUBuffer::GPUBuffer(std::shared_ptr<GPUDevice> dev, const BufferDescriptor& d)
    : GPUObject(std::move(dev), "Buffer", d.label), size_(d.size), usage_(d.usage) {
    if (device().lost()) return;
    if (std::string why = checkBuffer(device(), d); !why.empty()) {
        device().validationError("createBuffer: " + describe() + ": " + why);
        return;
    }
    // Room for a whole word at the end (a clear is in words), and something
    // to bind when it is empty.
    allocated_ = std::max<uint64_t>(4, (size_ + 3) & ~uint64_t{3});
    const bool mappable = (usage_ & (BufferUsage::MapRead | BufferUsage::MapWrite)) != 0;
    render::VulkanContext& context = device().context();
    VkMemoryPropertyFlags memory = mappable ? kHost : VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    if ((usage_ & BufferUsage::MapRead) &&
        render::findMemoryType(context.memoryProperties(), ~0u, kHost | VK_MEMORY_PROPERTY_HOST_CACHED_BIT))
        memory |= VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
    VkDeviceMemory vkMemory = VK_NULL_HANDLE;
    VkDeviceSize offset = 0;
    void* mapped = nullptr;
    if (!context.createBuffer(allocated_, vkBufferUsage(usage_), memory, buffer_, vkMemory, offset, allocId_, mapped)) {
        buffer_ = VK_NULL_HANDLE;
        allocId_ = 0;
        device().error(ErrorFilter::OutOfMemory,
                       "createBuffer: no memory for " + describe() + ", " + std::to_string(size_) + " bytes");
        return;
    }
    if (mappable) {
        host_ = mapped;
        std::memset(host_, 0, static_cast<size_t>(allocated_));
        needsClear_ = false;
    }
    setValid(true);
}

GPUBuffer::~GPUBuffer() { releaseNative(); }

void GPUBuffer::releaseNative() {
    endPendingMap(PromiseStatus::AbortError, "the buffer was destroyed before it was mapped");
    releaseStaging();
    if (mapState_ == BufferMapState::Mapped && !shadow_) {
        mapState_ = BufferMapState::Unmapped;
        ranges_.clear();
    }
    if (buffer_ != VK_NULL_HANDLE) {
        render::VulkanContext* context = &device().context();
        device().defer([context, buffer = buffer_, alloc = allocId_] { context->destroyBuffer(buffer, alloc); });
    }
    buffer_ = VK_NULL_HANDLE;
    allocId_ = 0;
    host_ = nullptr;
}

void GPUBuffer::releaseStaging() {
    if (staging_ == VK_NULL_HANDLE) return;
    render::VulkanContext* context = &device().context();
    device().defer([context, buffer = staging_, alloc = stagingAlloc_] { context->destroyBuffer(buffer, alloc); });
    staging_ = VK_NULL_HANDLE;
    stagingAlloc_ = 0;
    stagingHost_ = nullptr;
}

bool GPUBuffer::mappedAtCreation() {
    if (!valid()) {
        // The script still gets memory to write; it goes nowhere.
        if (size_ > std::numeric_limits<size_t>::max() / 2) return false;
        const size_t bytes = std::max<size_t>(1, static_cast<size_t>(size_));
        shadow_.reset(new (std::nothrow) uint8_t[bytes]());
        if (!shadow_) return false;
    } else if (!host_) {
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkDeviceSize offset = 0;
        if (!device().context().createBuffer(allocated_, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, kHost, staging_, memory,
                                             offset, stagingAlloc_, stagingHost_) ||
            !stagingHost_) {
            releaseStaging();
            return false;
        }
        std::memset(stagingHost_, 0, static_cast<size_t>(allocated_));
    }
    mapState_ = BufferMapState::Mapped;
    mapMode_ = MapMode::Write;
    mapOffset_ = 0;
    mapSize_ = size_;
    return true;
}

void GPUBuffer::mapAsync(uint32_t mode, uint64_t offset, std::optional<uint64_t> size, MapCallback done) {
    const uint64_t bytes = size ? *size : (offset < size_ ? size_ - offset : 0);
    std::string why;
    if (device().lost()) {
        done(PromiseStatus::AbortError, "the device is lost");
        return;
    }
    if (mapState_ != BufferMapState::Unmapped) why = "it is " + std::string(nameOf(mapState_)) + " already";
    else if (!valid()) why = "it is invalid";
    else if (destroyed_) why = "it is destroyed";
    else if (mode != MapMode::Read && mode != MapMode::Write) why = "the mode is not READ or WRITE";
    else if (mode == MapMode::Read && !(usage_ & BufferUsage::MapRead)) why = "it was made without MAP_READ";
    else if (mode == MapMode::Write && !(usage_ & BufferUsage::MapWrite)) why = "it was made without MAP_WRITE";
    else if (offset % 8 != 0) why = "the offset is not a multiple of 8";
    else if (bytes % 4 != 0) why = "the size is not a multiple of 4";
    else if (offset > size_ || bytes > size_ - offset) why = "the range runs past its end";
    if (!why.empty()) {
        why = "mapAsync: " + describe() + ": " + why;
        device().validationError(why);
        done(PromiseStatus::OperationError, why);
        return;
    }
    mapState_ = BufferMapState::Pending;
    mapMode_ = mode;
    mapOffset_ = offset;
    mapSize_ = bytes;
    pendingMap_ = std::move(done);
    const uint64_t serial = ++mapSerial_;
    const uint64_t ticket = device().queue()->flush();
    // Held until then: the promise ends whether or not anything else holds the buffer.
    auto self = std::static_pointer_cast<GPUBuffer>(shared_from_this());
    device().whenComplete(ticket, [self, serial](bool ok) { self->finishMap(serial, ok); });
}

void GPUBuffer::finishMap(uint64_t serial, bool ok) {
    if (mapState_ != BufferMapState::Pending || serial != mapSerial_) return;
    if (!ok) {
        endPendingMap(PromiseStatus::AbortError, "the device was lost before the buffer was mapped");
        return;
    }
    mapState_ = BufferMapState::Mapped;
    ranges_.clear();
    MapCallback done = std::move(pendingMap_);
    pendingMap_ = nullptr;
    if (done) done(PromiseStatus::Resolved, {});
}

void GPUBuffer::endPendingMap(PromiseStatus status, const std::string& message) {
    if (mapState_ != BufferMapState::Pending) return;
    mapState_ = BufferMapState::Unmapped;
    MapCallback done = std::move(pendingMap_);
    pendingMap_ = nullptr;
    if (done) done(status, message);
}

GPUBuffer::MappedRange GPUBuffer::getMappedRange(uint64_t offset, std::optional<uint64_t> size, std::string* thrown) {
    const uint64_t bytes = size ? *size : (offset < size_ ? size_ - offset : 0);
    uint8_t* base = host_         ? static_cast<uint8_t*>(host_)
                    : stagingHost_ ? static_cast<uint8_t*>(stagingHost_)
                                   : shadow_.get();
    const char* why = nullptr;
    if (mapState_ != BufferMapState::Mapped || !base) why = "the buffer is not mapped";
    else if (offset % 8 != 0) why = "the offset is not a multiple of 8";
    else if (bytes % 4 != 0) why = "the size is not a multiple of 4";
    else if (offset < mapOffset_ || offset - mapOffset_ > mapSize_ || bytes > mapSize_ - (offset - mapOffset_))
        why = "the range is not within the mapped one";
    else
        for (const auto& [begin, end] : ranges_)
            if (offset < end && begin < offset + bytes) why = "the range overlaps one already taken";
    if (why) {
        if (thrown) *thrown = "getMappedRange: " + describe() + ": " + why;
        return {};
    }
    ranges_.emplace_back(offset, offset + bytes);
    return {base + offset, bytes};
}

void GPUBuffer::unmap() {
    if (mapState_ == BufferMapState::Pending) {
        endPendingMap(PromiseStatus::AbortError, "the buffer was unmapped before it was mapped");
        return;
    }
    if (mapState_ != BufferMapState::Mapped) return;
    mapState_ = BufferMapState::Unmapped;
    ranges_.clear();
    shadow_.reset();
    if (staging_ == VK_NULL_HANDLE) return;
    if (!destroyed_ && size_ > 0) {
        if (VkCommandBuffer cmd = device().queue()->commands(); cmd != VK_NULL_HANDLE) {
            BarrierBatch barriers;
            barriers.buffer(state_, {VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, true});
            barriers.flush(cmd);
            const VkBufferCopy copy{0, 0, allocated_};
            vkCmdCopyBuffer(cmd, staging_, buffer_, 1, &copy);
            needsClear_ = false;
        }
    }
    releaseStaging();
}

void GPUBuffer::destroy() {
    if (destroyed_) return;
    destroyed_ = true;
    unmap();
    releaseNative();
}

} // namespace bro::webgpu
