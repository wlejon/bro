// Textures of half floats: a picture's put into one, and any texture's pixels
// brought back.

#include "gfx/gpu_core.h"

#include "render/vulkan_context.h"
#include "render/vulkan_util.h"
#include "util/log.h"

#include <cstring>

namespace bro::gfx {

// makePicture() of an image that has halves().
std::shared_ptr<Texture> GpuCore::makeHalves(const Image& image, uint32_t levels, bool ahead) {
    const int w = image.width(), h = image.height();
    Upload u;
    {
        std::lock_guard lock(mutex);
        u.texture = make(w, h, VK_FORMAT_R16G16B16A16_SFLOAT, levels,
                         VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                             (levels > 1 ? VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT : 0));
    }
    if (!u.texture) {
        LOG_ERROR("gfx: no texture for a %dx%d picture", w, h);
        return nullptr;
    }
    const size_t bytes = size_t(w) * size_t(h) * 8;
    if (!buffer(u.from, bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) {
        return nullptr;
    }
    std::memcpy(u.from.mapped, image.halves(), bytes);
    {
        std::lock_guard lock(mutex);
        bufferBytes += size_t(u.from.size);
    }
    auto t = u.texture;
    if (ahead && !copyAhead(u)) return nullptr;
    std::lock_guard lock(mutex);
    uploads.push_back(std::move(u));
    if (ahead) flushUploads();
    return t;
}

// `r` of a texture, as its format has its pixels, once all that was submitted is done.
bool GpuCore::readBack(const Texture& from, const IRect& r, void* out, size_t stride) {
    if (r.empty() || !IRect{0, 0, from.width(), from.height()}.contains(r) || from.image() == VK_NULL_HANDLE) return false;
    const size_t row = size_t(r.width()) * texelBytes(from.format());
    Buffer to;
    constexpr VkMemoryPropertyFlags kHost = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    // From memory the CPU caches: reading any other is many times slower.
    if (!buffer(to, row * size_t(r.height()), VK_BUFFER_USAGE_TRANSFER_DST_BIT, kHost | VK_MEMORY_PROPERTY_HOST_CACHED_BIT) &&
        !buffer(to, row * size_t(r.height()), VK_BUFFER_USAGE_TRANSFER_DST_BIT, kHost)) {
        return false;
    }
    std::unique_ptr<Slot> s;
    {
        std::lock_guard lock(mutex);
        s = slot();
    }
    bool ok = false;
    if (s) {
        const VkImageSubresourceRange all = render::colorRange();
        render::cmdTransitionImage(s->cmd, from.image(), all, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                                   VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        VkBufferImageCopy copy{};
        copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy.imageOffset = {r.left, r.top, 0};
        copy.imageExtent = {uint32_t(r.width()), uint32_t(r.height()), 1};
        vkCmdCopyImageToBuffer(s->cmd, from.image(), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, to.buffer, 1, &copy);
        render::cmdTransitionImage(s->cmd, from.image(), all, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                   VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        render::cmdBufferBarrier(s->cmd, to.buffer, 0, VK_WHOLE_SIZE, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                                 VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
        ok = vulkan->queue().wait(submit(std::move(s)));
        const uint8_t* p = static_cast<const uint8_t*>(to.mapped);
        for (int y = 0; ok && y < r.height(); ++y) std::memcpy(static_cast<uint8_t*>(out) + size_t(y) * stride, p + size_t(y) * row, row);
    }
    vulkan->destroyBuffer(to.buffer, to.alloc);
    return ok;
}

bool Gpu::readHalves(const Texture& from, const IRect& r, uint16_t* rgba, size_t stride) {
    return from.format() == VK_FORMAT_R16G16B16A16_SFLOAT && core_->readBack(from, r, rgba, stride);
}

} // namespace bro::gfx
