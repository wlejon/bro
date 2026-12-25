#include "webgpu/gpu/device.h"

#include "render/vulkan_context.h"
#include "webgpu/gpu/commands.h"
#include "webgpu/gpu/copies.h"
#include "webgpu/gpu/executor.h"

#include <algorithm>
#include <cstring>

namespace bro::webgpu {

namespace {
constexpr Access kCopyWrite{VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, true};
}

GPUQueue::GPUQueue(GPUDevice& device) : device_(device) {}
GPUQueue::~GPUQueue() { flush(); }

VkCommandBuffer GPUQueue::commands() {
    if (device_.lost()) return VK_NULL_HANDLE;
    if (open_ == VK_NULL_HANDLE) open_ = device_.context().frames().beginCommands();
    return open_;
}

uint64_t GPUQueue::flush() {
    if (open_ != VK_NULL_HANDLE) {
        const VkCommandBuffer cmd = open_;
        open_ = VK_NULL_HANDLE;
        if (const uint64_t ticket = device_.context().frames().submit(cmd)) lastTicket_ = ticket;
    }
    return lastTicket_;
}

bool GPUQueue::checkSubmit(const std::vector<std::shared_ptr<GPUCommandBuffer>>& buffers) {
    std::string why;
    for (size_t i = 0; i < buffers.size() && why.empty(); ++i) {
        if (!device_.usable(buffers[i].get(), "a command buffer", why)) break;
        const GPUCommandBuffer& c = *buffers[i];
        if (c.submitted() || std::find(buffers.begin(), buffers.begin() + static_cast<std::ptrdiff_t>(i), buffers[i]) !=
                                 buffers.begin() + static_cast<std::ptrdiff_t>(i)) {
            why = c.describe() + " was submitted already";
            break;
        }
        for (const GPUBuffer* b : c.list().buffers) {
            if (b->destroyed()) why = b->describe() + " is destroyed";
            else if (b->mapState() != BufferMapState::Unmapped)
                why = b->describe() + " is " + (b->mapState() == BufferMapState::Mapped ? "mapped" : "being mapped");
        }
        for (const GPUTexture* t : c.list().textures)
            if (t->destroyed()) why = t->describe() + " is destroyed";
        for (const GPUQuerySet* q : c.list().querySets)
            if (q->destroyed()) why = q->describe() + " is destroyed";
    }
    if (why.empty()) return true;
    device_.validationError("submit: " + why);
    return false;
}

void GPUQueue::submit(const std::vector<std::shared_ptr<GPUCommandBuffer>>& buffers) {
    if (device_.lost()) return;
    const bool good = checkSubmit(buffers);
    if (good) {
        if (const VkCommandBuffer cmd = commands(); cmd != VK_NULL_HANDLE) {
            CommandExecutor executor(device_, cmd);
            for (const auto& c : buffers) executor.run(c->list());
            executor.finish();
        }
        flush();
    }
    for (const auto& c : buffers) {
        if (!c) continue;
        c->setSubmitted();
        c->release();
    }
}

void GPUQueue::onSubmittedWorkDone(std::function<void(PromiseStatus)> done) {
    device_.whenComplete(flush(), [done = std::move(done)](bool) { done(PromiseStatus::Resolved); });
}

bool GPUQueue::writeBuffer(const std::shared_ptr<GPUBuffer>& buffer, uint64_t offset, const void* data, size_t size,
                           std::string* thrown) {
    if (size % 4 != 0) {
        if (thrown) *thrown = "writeBuffer: the size is not a multiple of 4";
        return false;
    }
    if (device_.lost()) return true;
    std::string why;
    if (device_.usable(buffer.get(), "the buffer", why)) {
        if (buffer->destroyed()) why = buffer->describe() + " is destroyed";
        else if (buffer->mapState() != BufferMapState::Unmapped) why = buffer->describe() + " is mapped";
        else if (!(buffer->usage() & BufferUsage::CopyDst)) why = buffer->describe() + " was made without COPY_DST";
        else if (offset % 4 != 0) why = "the offset is not a multiple of 4";
        else if (offset > buffer->size() || size > buffer->size() - offset) why = "it runs past the buffer's end";
    }
    if (!why.empty()) {
        device_.validationError("writeBuffer: " + why);
        return true;
    }
    if (size == 0) return true;
    const render::UploadSlice from = device_.context().frames().allocUpload(size, 4);
    const VkCommandBuffer cmd = from ? commands() : VK_NULL_HANDLE;
    if (cmd == VK_NULL_HANDLE) {
        device_.error(ErrorFilter::OutOfMemory, "writeBuffer: no memory for " + std::to_string(size) + " bytes");
        return true;
    }
    std::memcpy(from.mapped, data, size);
    ResourceRecorder resources(device_, cmd);
    resources.useBuffer(*buffer, kCopyWrite, offset == 0 && size == buffer->size());
    resources.flush();
    const VkBufferCopy region{from.offset, offset, size};
    vkCmdCopyBuffer(cmd, from.buffer, buffer->vk(), 1, &region);
    // (Mapped once this is done, the CPU is to see it.)
    if (buffer->usage() & BufferUsage::MapRead) {
        resources.useBuffer(*buffer, {VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT, false});
        resources.flush();
    }
    return true;
}

void GPUQueue::writeTexture(const TexelCopyTextureInfo& destination, const void* data, size_t dataSize,
                            const TexelCopyBufferLayout& layout, const Extent3D& size) {
    if (device_.lost()) return;
    std::string why = checkLinearTextureCopy(device_, destination, size, TextureUsage::CopyDst, true);
    if (why.empty() && destination.texture->destroyed()) why = destination.texture->describe() + " is destroyed";
    LinearSize linear;
    if (why.empty()) {
        linear = checkLinearLayout(layout, dataSize, destination, size, true);
        why = linear.error;
    }
    if (!why.empty()) {
        device_.validationError("writeTexture: " + why);
        return;
    }
    if (isEmpty(size)) return;

    const uint64_t rowBytes = linear.rowBytes, imageBytes = rowBytes * linear.rows;
    const render::UploadSlice to =
        device_.context().frames().allocUpload(imageBytes * size.depthOrArrayLayers, 16);
    const VkCommandBuffer cmd = to ? commands() : VK_NULL_HANDLE;
    if (cmd == VK_NULL_HANDLE) {
        device_.error(ErrorFilter::OutOfMemory, "writeTexture: no memory for the data");
        return;
    }
    // Packed tight on the way: the script's rows may be padded any way.
    const uint64_t fromRow = layout.bytesPerRow.value_or(linear.rowBytes);
    const uint64_t fromImage = fromRow * layout.rowsPerImage.value_or(linear.rows);
    const auto* source = static_cast<const uint8_t*>(data) + layout.offset;
    auto* target = static_cast<uint8_t*>(to.mapped);
    for (uint32_t z = 0; z < size.depthOrArrayLayers; ++z) {
        if (fromRow == rowBytes) {
            std::memcpy(target + z * imageBytes, source + z * fromImage, static_cast<size_t>(imageBytes));
            continue;
        }
        for (uint32_t y = 0; y < linear.rows; ++y)
            std::memcpy(target + z * imageBytes + y * rowBytes, source + z * fromImage + y * fromRow,
                        static_cast<size_t>(rowBytes));
    }
    const TextureCopy copy = textureCopy(destination);
    ResourceRecorder resources(device_, cmd);
    resources.useTexture(*destination.texture, rangeOf(copy, size), VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, kCopyWrite,
                         coversWhole(copy, size));
    resources.flush();
    const VkBufferImageCopy region = vkRegion(copy, size, to.offset, 0, 0, true);
    vkCmdCopyBufferToImage(cmd, to.buffer, destination.texture->image()->vk(), VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1,
                           &region);
}

} // namespace bro::webgpu
