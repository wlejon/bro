// The GPU's textures: making them, a picture's pixels put into one, and letting
// them go when the queue has finished with them.

#include "gfx/gpu_core.h"

#include "render/vulkan_context.h"
#include "render/vulkan_util.h"
#include "util/log.h"

#include <cstring>

namespace bro::gfx {

using namespace std::chrono_literals;

namespace {

constexpr uint64_t kWithLevels = uint64_t(1) << 63;
// How long what nobody draws with is kept.
constexpr auto kIdle = 2s;

size_t bytesOf(const Texture& t) {
    const size_t texel = t.format() == VK_FORMAT_R16G16B16A16_SFLOAT ? 8 : 4;
    const size_t base = size_t(t.width()) * size_t(t.height()) * texel;
    return t.levels() > 1 ? base * 4 / 3 : base;
}

uint32_t levelsFor(int w, int h) {
    uint32_t n = 1;
    for (int m = std::max(w, h); m > 1; m >>= 1) ++n;
    return n;
}

void premultiply(const uint8_t* from, uint8_t* to, size_t pixels) {
    for (size_t k = 0; k < pixels; ++k, from += 4, to += 4) {
        uint32_t v;
        std::memcpy(&v, from, 4);
        const uint32_t a = v >> 24;
        if (a != 255) {
            // Two channels at a time, each (c a + 127) / 255.
            uint32_t rb = (v & 0xff00ff) * a + 0x800080;
            uint32_t g = ((v >> 8) & 0xff) * a + 0x80;
            rb = ((rb + ((rb >> 8) & 0xff00ff)) >> 8) & 0xff00ff;
            g = ((g + (g >> 8)) >> 8) & 0xff;
            v = rb | g << 8 | a << 24;
        }
        std::memcpy(to, &v, 4);
    }
}

} // namespace

Texture::~Texture() {
    if (!core_) return;
    std::lock_guard lock(core_->mutex);
    core_->live.erase(this);
    if (image_ != VK_NULL_HANDLE) core_->retire(image_, view_, alloc_, {});
}

TextureRef Texture::borrow(VkImage image, VkImageView view, VkFormat format, int width, int height,
                           std::shared_ptr<const void> keep) {
    std::shared_ptr<Texture> t(new Texture);
    t->image_ = image;
    t->view_ = view;
    t->format_ = format;
    t->width_ = width;
    t->height_ = height;
    t->keep_ = std::move(keep);
    return t;
}

void GpuCore::retire(VkImage image, VkImageView view, uint64_t imageAlloc, const Buffer& b) {
    if (!vulkan) return;
    bufferBytes -= size_t(b.size);
    retired.push_back({image, view, imageAlloc, b.buffer, b.alloc, vulkan->queue().retireTicket()});
}

std::shared_ptr<Texture> GpuCore::make(int width, int height, VkFormat format, uint32_t levels, VkImageUsageFlags usage) {
    const int most = int(vulkan->deviceProperties().limits.maxImageDimension2D);
    if (width <= 0 || height <= 0 || width > most || height > most) return nullptr;
    std::shared_ptr<Texture> t(new Texture);
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkDeviceSize offset = 0;
    if (!vulkan->createImage(uint32_t(width), uint32_t(height), format, VK_IMAGE_TILING_OPTIMAL, usage,
                             VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, t->image_, memory, offset, t->alloc_, levels)) {
        return nullptr;
    }
    t->format_ = format;
    t->width_ = width;
    t->height_ = height;
    t->levels_ = levels;
    VkImageViewCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    info.image = t->image_;
    info.viewType = VK_IMAGE_VIEW_TYPE_2D;
    info.format = format;
    info.subresourceRange = render::colorRange(levels);
    if (vkCreateImageView(vulkan->device(), &info, nullptr, &t->view_) != VK_SUCCESS) {
        vulkan->destroyImage(t->image_, t->alloc_);
        t->image_ = VK_NULL_HANDLE;
        return nullptr;
    }
    t->core_ = shared_from_this();
    live.insert(t.get());
    return t;
}

TextureRef GpuCore::takeSpare(VkFormat format, int width, int height) {
    Spare* best = nullptr;
    for (Spare& s : spares) {
        const Texture& t = *s.texture;
        if (s.texture.use_count() != 1 || t.format() != format || t.width() < width || t.height() < height) continue;
        if (!best || size_t(t.width()) * size_t(t.height()) < size_t(best->texture->width()) * size_t(best->texture->height())) {
            best = &s;
        }
    }
    // One far too large is left for what needs it.
    if (best && size_t(best->texture->width()) * size_t(best->texture->height()) >
                    4 * size_t(width + 64) * size_t(height + 64)) {
        best = nullptr;
    }
    if (!best) {
        auto up = [](int v) { return (v + 63) & ~63; };
        const int most = int(vulkan->deviceProperties().limits.maxImageDimension2D);
        auto t = make(std::min(up(width), std::max(width, most)), std::min(up(height), std::max(height, most)), format, 1,
                      VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
        if (!t) return nullptr;
        spares.push_back({std::move(t), {}});
        best = &spares.back();
    }
    best->used = Clock::now();
    return best->texture;
}

bool GpuCore::buffer(Buffer& b, VkDeviceSize size, VkBufferUsageFlags usage, VkMemoryPropertyFlags memory) {
    VkDeviceMemory m = VK_NULL_HANDLE;
    VkDeviceSize offset = 0;
    b = {};
    if (!vulkan->createBuffer(size, usage, memory, b.buffer, m, offset, b.alloc, b.mapped)) {
        b = {};
        return false;
    }
    b.size = size;
    return true;
}

TextureRef GpuCore::textureOf(const Image& image, bool mipmaps) {
    if (const TextureRef& t = image.texture()) {
        if (!mipmaps || t->levels() > 1 || !t->core_) return t;
        // A chain of its own, made once: a picture does not change.
        std::unique_lock lock(mutex);
        if (t->chain_) return t->chain_;
        const uint32_t levels = levelsFor(t->width(), t->height());
        auto out = make(t->width(), t->height(), t->format(), levels,
                        VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
        std::unique_ptr<Slot> s = out ? slot() : nullptr;
        if (!s) return t;
        render::cmdTransitionImage(s->cmd, t->image(), render::colorRange(), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                                   VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        render::cmdTransitionImage(s->cmd, out->image(), render::colorRange(levels), VK_IMAGE_LAYOUT_UNDEFINED,
                                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        VkImageCopy copy{};
        copy.srcSubresource = copy.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy.extent = {uint32_t(t->width()), uint32_t(t->height()), 1};
        vkCmdCopyImage(s->cmd, t->image(), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, out->image(),
                       VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
        render::cmdTransitionImage(s->cmd, t->image(), render::colorRange(), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                   VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        smaller(*s, *out);
        vkEndCommandBuffer(s->cmd);
        render::QueueSubmit batch;
        batch.commandBuffers.push_back(s->cmd);
        s->ticket = vulkan->queue().submit(batch);
        slots.push_back(std::move(s));
        t->chain_ = out;
        return out;
    }
    if (!image.pixels()) return nullptr;
    std::unique_lock lock(mutex);
    for (uint64_t key : {image.id() | kWithLevels, image.id()}) {
        if (key == image.id() && mipmaps) break;
        auto it = pictures.find(key);
        if (it == pictures.end()) continue;
        made.wait(lock, [&] {
            it = pictures.find(key);
            return it == pictures.end() || !it->second.making;
        });
        if (it == pictures.end()) break;
        it->second.used = Clock::now();
        return it->second.texture;
    }
    const uint64_t key = image.id() | (mipmaps ? kWithLevels : 0);
    pictures[key] = {nullptr, true, Clock::now()};
    const uint32_t levels = mipmaps ? levelsFor(image.width(), image.height()) : 1;
    auto t = make(image.width(), image.height(), VK_FORMAT_R8G8B8A8_UNORM, levels,
                  VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                      (levels > 1 ? VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT : 0));
    if (!t) LOG_ERROR("gfx: no texture for a %dx%d picture", image.width(), image.height());
    // The pixels are copied without the lock: a big picture takes a while.
    lock.unlock();
    Buffer from;
    const size_t pixels = size_t(image.width()) * size_t(image.height());
    if (t && buffer(from, pixels * 4, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                    VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) {
        if (image.premultiplied()) std::memcpy(from.mapped, image.pixels(), pixels * 4);
        else premultiply(image.pixels(), static_cast<uint8_t*>(from.mapped), pixels);
    } else {
        t.reset();
    }
    lock.lock();
    bufferBytes += size_t(from.size);
    if (t) uploads.push_back({t, from});
    pictures[key] = {t, false, Clock::now()};
    made.notify_all();
    return t;
}

// The levels below the first, each half the one above (shaders/smaller.bk).
// The first has just been copied to; every level is left to be read by shaders.
void GpuCore::smaller(Slot& s, const Texture& t) {
    constexpr VkImageLayout kCopied = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, kRead = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                            kDrawn = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    auto level = [](uint32_t k, uint32_t n = 1) { return VkImageSubresourceRange{VK_IMAGE_ASPECT_COLOR_BIT, k, n, 0, 1}; };
    const VkPipeline p = t.levels() > 1 ? pipeline(GpuStage::Smaller, GpuMix::Replace, t.format()) : VK_NULL_HANDLE;
    std::vector<VkImageView> views(p != VK_NULL_HANDLE ? t.levels() : 0);
    bool can = p != VK_NULL_HANDLE;
    for (uint32_t k = 0; k < views.size() && can; ++k) {
        VkImageViewCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        info.image = t.image();
        info.viewType = VK_IMAGE_VIEW_TYPE_2D;
        info.format = t.format();
        info.subresourceRange = level(k);
        can = vkCreateImageView(vulkan->device(), &info, nullptr, &views[k]) == VK_SUCCESS;
        if (can) s.views.push_back(views[k]);
    }
    if (!can) {
        if (t.levels() > 1) LOG_ERROR("gfx: a picture's smaller levels cannot be made");
        render::cmdTransitionImage(s.cmd, t.image(), level(0, t.levels()), kCopied, kRead);
        return;
    }
    render::cmdTransitionImage(s.cmd, t.image(), level(0), kCopied, kRead);
    vkCmdBindPipeline(s.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
    int w = t.width(), h = t.height();
    for (uint32_t k = 1; k < t.levels(); ++k) {
        const int nw = std::max(1, w / 2), nh = std::max(1, h / 2);
        render::cmdTransitionImage(s.cmd, t.image(), level(k), VK_IMAGE_LAYOUT_UNDEFINED, kDrawn);
        const VkDescriptorSet from = images(s, views[k - 1], views[k - 1]);
        vkCmdBindDescriptorSets(s.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 1, 1, &from, 0, nullptr);
        VkRenderingAttachmentInfo color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        color.imageView = views[k];
        color.imageLayout = kDrawn;
        color.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        VkRenderingInfo rendering{VK_STRUCTURE_TYPE_RENDERING_INFO};
        rendering.renderArea = {{0, 0}, {uint32_t(nw), uint32_t(nh)}};
        rendering.layerCount = 1;
        rendering.colorAttachmentCount = 1;
        rendering.pColorAttachments = &color;
        vkCmdBeginRendering(s.cmd, &rendering);
        const VkViewport viewport{0, 0, float(nw), float(nh), 0, 1};
        vkCmdSetViewport(s.cmd, 0, 1, &viewport);
        vkCmdSetScissor(s.cmd, 0, 1, &rendering.renderArea);
        const float push[4] = {float(nw), float(nh), float(w), float(h)};
        vkCmdPushConstants(s.cmd, layout, kStages, 0, sizeof push, push);
        vkCmdDraw(s.cmd, 3, 1, 0, 0);
        vkCmdEndRendering(s.cmd);
        render::cmdTransitionImage(s.cmd, t.image(), level(k), kDrawn, kRead);
        w = nw, h = nh;
    }
}

uint64_t GpuCore::flushUploads() {
    if (uploads.empty()) return 0;
    std::unique_ptr<Slot> s = slot();
    if (!s) return 0;
    for (const Upload& u : uploads) {
        const Texture& t = *u.texture;
        render::cmdTransitionImage(s->cmd, t.image(), render::colorRange(t.levels()), VK_IMAGE_LAYOUT_UNDEFINED,
                                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        VkBufferImageCopy copy{};
        copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy.imageExtent = {uint32_t(t.width()), uint32_t(t.height()), 1};
        vkCmdCopyBufferToImage(s->cmd, u.from.buffer, t.image(), VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
        smaller(*s, t);
    }
    vkEndCommandBuffer(s->cmd);
    render::QueueSubmit batch;
    batch.commandBuffers.push_back(s->cmd);
    s->ticket = vulkan->queue().submit(batch);
    const uint64_t ticket = s->ticket;
    slots.push_back(std::move(s));
    for (const Upload& u : uploads) retire(VK_NULL_HANDLE, VK_NULL_HANDLE, 0, u.from);
    uploads.clear();
    return ticket;
}

void GpuCore::collect() {
    render::VulkanQueue& queue = vulkan->queue();
    std::erase_if(retired, [&](const Retired& r) {
        if (!queue.isComplete(r.ticket)) return false;
        if (r.view != VK_NULL_HANDLE) vkDestroyImageView(vulkan->device(), r.view, nullptr);
        if (r.image != VK_NULL_HANDLE) vulkan->destroyImage(r.image, r.imageAlloc);
        if (r.buffer != VK_NULL_HANDLE) vulkan->destroyBuffer(r.buffer, r.bufferAlloc);
        return true;
    });
}

Gpu::Memory Gpu::memory() const {
    Memory m;
    std::lock_guard lock(core_->mutex);
    for (const Texture* t : core_->live) m.textures += bytesOf(*t);
    for (const auto& [id, p] : core_->pictures)
        if (p.texture) m.pictures += bytesOf(*p.texture);
    m.textures -= std::min(m.textures, m.pictures);
    m.buffers = core_->bufferBytes;
    m.live = int(core_->live.size());
    return m;
}

void Gpu::collect() {
    // What goes takes the lock itself on its way out.
    std::vector<std::shared_ptr<const Texture>> gone;
    std::lock_guard<std::mutex> hold(sweep_);
    {
        std::lock_guard lock(core_->mutex);
        core_->collect();
        const auto now = GpuCore::Clock::now();
        if (now - core_->swept < 250ms) return;
        core_->swept = now;
        std::erase_if(core_->spares, [&](GpuCore::Spare& s) {
            if (s.texture.use_count() != 1 || now - s.used < kIdle) return false;
            gone.push_back(std::move(s.texture));
            return true;
        });
        std::erase_if(core_->pictures, [&](auto& e) {
            if (e.second.making || now - e.second.used < kIdle) return false;
            gone.push_back(std::move(e.second.texture));
            return true;
        });
    }
}

TextureRef Gpu::textureOf(const Image& image, bool mipmaps) { return core_->textureOf(image, mipmaps); }

} // namespace bro::gfx
