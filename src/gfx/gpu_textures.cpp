// The GPU's textures: making them, a picture's pixels put into one, and letting
// them go when the queue has finished with them.

#include "gfx/gpu_core.h"

#include "render/device_planes.h"
#include "render/vulkan_context.h"
#include "render/vulkan_util.h"
#include "util/log.h"

#include <cstring>

namespace bro::gfx {

using namespace std::chrono_literals;

namespace {

// How long what nobody draws with is kept.
constexpr auto kIdle = 2s;
// And a video's frame, of which there is another every few ms.
constexpr auto kIdleVideo = 100ms;

size_t bytesOf(const Texture& t) {
    const size_t base = size_t(t.width()) * size_t(t.height()) * texelBytes(t.format());
    return t.levels() > 1 ? base * 4 / 3 : base;
}

uint32_t levelsFor(int w, int h) {
    uint32_t n = 1;
    for (int m = std::max(w, h); m > 1; m >>= 1) ++n;
    return n;
}

} // namespace

size_t texelBytes(VkFormat format) {
    switch (format) {
        case VK_FORMAT_R8_UNORM: return 1;
        case VK_FORMAT_R16_UNORM: return 2;
        case VK_FORMAT_R16G16B16A16_SFLOAT: return 8;
        default: return 4;
    }
}

void copyRows(VkCommandBuffer cmd, VkBuffer from, const Texture& to, int row, int rows) {
    const VkDeviceSize texel = texelBytes(to.format());
    VkBufferImageCopy copy{};
    copy.bufferOffset = VkDeviceSize(row) * VkDeviceSize(to.width()) * texel;
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageOffset = {0, row, 0};
    copy.imageExtent = {uint32_t(to.width()), uint32_t(rows), 1};
    vkCmdCopyBufferToImage(cmd, from, to.image(), VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
}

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
                      VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                          VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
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
    if (!image.i420() && !image.device() && !image.halves() && !image.pixels()) return nullptr;
    std::unique_lock lock(mutex);
    uint64_t key = image.id() | (mipmaps ? kWithLevels : 0);
    for (uint64_t k : {image.id() | kWithLevels, image.id()}) {
        if (k == image.id() && mipmaps) break;
        auto it = pictures.find(k);
        if (it == pictures.end()) continue;
        if (it->second.state == Picture::State::Asked) {   // not begun: sooner done here than waited for
            key = k;
            break;
        }
        made.wait(lock, [&] {
            it = pictures.find(k);
            return it == pictures.end() || it->second.state != Picture::State::Making;
        });
        if (it == pictures.end()) break;
        it->second.used = std::max(it->second.used, Clock::now());
        return it->second.texture;
    }
    const bool video = image.i420() || image.device();
    pictures[key] = {nullptr, Picture::State::Making, Clock::now(), video, image.owner(), image.owner() != nullptr};
    lock.unlock();
    auto t = makePicture(image, key & kWithLevels ? levelsFor(image.width(), image.height()) : 1, false);
    lock.lock();
    pictures[key] = {t, Picture::State::Done, Clock::now(), video, image.owner(), image.owner() != nullptr};
    made.notify_all();
    return t;
}

// The picture's texture, its pixels on the way to it: to be there before what
// is submitted next, or (`ahead`) copied by now, beside the frames.
std::shared_ptr<Texture> GpuCore::makePicture(const Image& image, uint32_t levels, bool ahead) {
    if (image.halves()) return makeHalves(image, levels, ahead);
    const int w = image.width(), h = image.height();
    const uint8_t* const i420 = image.i420();
    const int cw = (w + 1) / 2, ch = (h + 1) / 2;   // of a video's U and V
    const bool deep = image.colour().bytes() == 2;
    constexpr VkImageUsageFlags kCopied =
        VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    Upload u;
    if (image.device()) {
        // Every DevicePicture is one of a render::DevicePlanesPool's.
        u.device = std::static_pointer_cast<const render::DevicePlanes>(image.device());
        if (!u.device->drawable()) return nullptr;
        u.colour = image.colour();
        std::lock_guard lock(mutex);
        auto t = u.texture = make(w, h, VK_FORMAT_R8G8B8A8_UNORM, levels, kCopied | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
        if (t) uploads.push_back(std::move(u));
        else LOG_ERROR("gfx: no texture for a %dx%d picture", w, h);
        return t;
    }
    {
        std::lock_guard lock(mutex);
        u.texture = make(w, h, VK_FORMAT_R8G8B8A8_UNORM, levels,
                         kCopied | (levels > 1 || i420 ? VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT : 0));
        if (i420) u.planes = make(2 * cw, h + ch, deep ? VK_FORMAT_R16_UNORM : VK_FORMAT_R8_UNORM, 1, kCopied);
    }
    if (!u.texture || (i420 && !u.planes)) {
        LOG_ERROR("gfx: no texture for a %dx%d picture", w, h);
        return nullptr;
    }
    // The pixels are copied without the lock: a big picture takes a while.
    const size_t pixels = size_t(w) * size_t(h);
    const size_t each = deep ? 2 : 1;               // a sample of a video's
    const size_t bytes = i420 ? size_t(2 * cw) * size_t(h + ch) * each : pixels * 4;
    if (!buffer(u.from, bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) {
        return nullptr;
    }
    uint8_t* to = static_cast<uint8_t*>(u.from.mapped);
    if (i420) {
        u.colour = image.colour();
        const size_t row = size_t(2 * cw) * each, luma = size_t(w) * each, chroma = size_t(cw) * each;
        for (int y = 0; y < h; ++y) std::memcpy(to + row * size_t(y), i420 + luma * size_t(y), luma);
        to += row * size_t(h);
        for (const uint8_t* plane : {i420 + pixels * each, i420 + pixels * each + chroma * size_t(ch)}) {
            for (int y = 0; y < ch; ++y) std::memcpy(to + row * size_t(y), plane + chroma * size_t(y), chroma);
            to += chroma;
        }
    } else if (image.premultiplied()) {
        std::memcpy(to, image.pixels(), bytes);
    } else {
        premultiply(image.pixels(), to, pixels);
    }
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

// One pass over all of a level.
void GpuCore::over(Slot& s, VkPipeline p, VkImageView to, int width, int height, VkDescriptorSet from,
                   const float (&push)[4]) {
    vkCmdBindPipeline(s.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
    vkCmdBindDescriptorSets(s.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 1, 1, &from, 0, nullptr);
    VkRenderingAttachmentInfo color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    color.imageView = to;
    color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    color.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    VkRenderingInfo rendering{VK_STRUCTURE_TYPE_RENDERING_INFO};
    rendering.renderArea = {{0, 0}, {uint32_t(width), uint32_t(height)}};
    rendering.layerCount = 1;
    rendering.colorAttachmentCount = 1;
    rendering.pColorAttachments = &color;
    vkCmdBeginRendering(s.cmd, &rendering);
    const VkViewport viewport{0, 0, float(width), float(height), 0, 1};
    vkCmdSetViewport(s.cmd, 0, 1, &viewport);
    vkCmdSetScissor(s.cmd, 0, 1, &rendering.renderArea);
    vkCmdPushConstants(s.cmd, layout, kStages, 0, sizeof push, push);
    vkCmdDraw(s.cmd, 3, 1, 0, 0);
    vkCmdEndRendering(s.cmd);
}

// A video's planes, just copied or the decoder's own, to the colours of the
// first level, which is left as a copy to it would leave it.
bool GpuCore::fromPlanes(Slot& s, const Upload& u) {
    const Texture& t = *u.texture;
    if (u.planes)
        render::cmdTransitionImage(s.cmd, u.planes->image(), render::colorRange(), VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                   VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    const VkPipeline p = pipeline(GpuStage::Video, GpuMix::Replace, t.format());
    VkImageView view = VK_NULL_HANDLE;
    VkImageViewCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    info.image = t.image();
    info.viewType = VK_IMAGE_VIEW_TYPE_2D;
    info.format = t.format();
    info.subresourceRange = render::colorRange();
    if (p == VK_NULL_HANDLE || vkCreateImageView(vulkan->device(), &info, nullptr, &view) != VK_SUCCESS) return false;
    s.views.push_back(view);
    render::cmdTransitionImage(s.cmd, t.image(), render::colorRange(), VK_IMAGE_LAYOUT_UNDEFINED,
                               VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    const util::YuvColour& c = u.colour;
    const int kind = int(c.matrix) + 4 * int(c.transfer) + (c.full ? 16 : 0) + (c.wide ? 32 : 0) + (u.device ? 64 : 0);
    const VkImageView first = u.device ? u.device->luma().view : u.planes->view();
    const VkImageView second = u.device ? u.device->chroma().view : first;
    over(s, p, view, t.width(), t.height(), images(s, first, second),
         {float(t.width()), float(t.height()), float(kind), float(c.depth)});
    render::cmdTransitionImage(s.cmd, t.image(), render::colorRange(), VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    return true;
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
    int w = t.width(), h = t.height();
    for (uint32_t k = 1; k < t.levels(); ++k) {
        const int nw = std::max(1, w / 2), nh = std::max(1, h / 2);
        render::cmdTransitionImage(s.cmd, t.image(), level(k), VK_IMAGE_LAYOUT_UNDEFINED, kDrawn);
        over(s, p, views[k], nw, nh, images(s, views[k - 1], views[k - 1]), {float(nw), float(nh), float(w), float(h)});
        render::cmdTransitionImage(s.cmd, t.image(), level(k), kDrawn, kRead);
        w = nw, h = nh;
    }
}

uint64_t GpuCore::flushUploads() {
    if (uploads.empty()) return 0;
    std::unique_ptr<Slot> s = slot();
    if (!s) return 0;
    render::QueueSubmit batch;
    for (const Upload& u : uploads) {
        const Texture& t = *u.texture;
        const Texture& to = u.planes ? *u.planes : t;
        constexpr VkImageLayout kTo = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        if (u.device) {
            batch.waits.push_back(u.device->ready());   // for its decoding
        } else if (u.copied) {
            // From the upload queue's family to this one's, as copyAhead() let
            // it go. The semaphore is signalled by now; it puts the two in order.
            render::ImageBarrier b;
            b.image = to.image();
            b.range = render::colorRange(to.levels());
            b.oldLayout = b.newLayout = kTo;
            b.srcQueueFamily = uint32_t(vulkan->queueFamilies().transferFamily);
            b.dstQueueFamily = uint32_t(vulkan->queueFamilies().graphicsFamily);
            b.srcStages = b.dstStages = VK_PIPELINE_STAGE_TRANSFER_BIT;
            b.dstAccess = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
            render::cmdImageBarrier(s->cmd, b);
            render::SemaphoreWait done;
            done.semaphore = vulkan->uploadQueue()->timeline();
            done.stages = VK_PIPELINE_STAGE_TRANSFER_BIT;
            done.value = u.copied;
            batch.waits.push_back(done);
        } else {
            if (u.row == 0) {
                render::cmdTransitionImage(s->cmd, to.image(), render::colorRange(to.levels()), VK_IMAGE_LAYOUT_UNDEFINED, kTo);
            }
            copyRows(s->cmd, u.from.buffer, to, u.row, to.height() - u.row);
        }
        if ((u.planes || u.device) && !fromPlanes(*s, u)) {
            LOG_ERROR("gfx: a video's frame cannot be drawn");
            render::cmdTransitionImage(s->cmd, t.image(), render::colorRange(t.levels()), VK_IMAGE_LAYOUT_UNDEFINED, kTo);
        }
        smaller(*s, t);
    }
    vkEndCommandBuffer(s->cmd);
    batch.commandBuffers.push_back(s->cmd);
    s->ticket = vulkan->queue().submit(batch);
    const uint64_t ticket = s->ticket;
    slots.push_back(std::move(s));
    for (const Upload& u : uploads)
        if (u.from.buffer != VK_NULL_HANDLE) retire(VK_NULL_HANDLE, VK_NULL_HANDLE, 0, u.from);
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

Gpu::Memory GpuCore::memory() {
    Gpu::Memory m;
    std::lock_guard lock(mutex);
    if (!vulkan) return m;
    for (const Texture* t : live) m.textures += bytesOf(*t);
    for (const auto& [id, p] : pictures)
        if (p.texture) m.pictures += bytesOf(*p.texture);
    m.textures -= std::min(m.textures, m.pictures);
    m.buffers = bufferBytes;
    m.live = int(live.size());
    const render::VulkanAllocatorStats pool = vulkan->memoryPool().stats();
    m.poolHostVisible = pool.hostVisibleBytes;
    m.poolDeviceOnly = pool.deviceOnlyBytes;
    m.poolAllocations = pool.activeAllocationCount;
    m.poolBlocks = pool.activeBlockCount;
    m.poolDedicated = pool.dedicatedAllocationCount;
    m.uploadQueue = vulkan->uploadQueue() != nullptr;
    return m;
}

Gpu::Memory Gpu::memory() const { return core_->memory(); }

void Gpu::collect() {
    // What goes takes the lock itself on its way out.
    std::vector<std::shared_ptr<const Texture>> gone;
    std::lock_guard<std::mutex> hold(sweep_);
    {
        std::lock_guard lock(core_->mutex);
        core_->collect();
        const auto now = GpuCore::Clock::now();
        if (now - core_->swept < 100ms) return;
        core_->swept = now;
        std::erase_if(core_->slots, [&](const std::unique_ptr<GpuCore::Slot>& s) {
            if (now - s->used < kIdle || !core_->vulkan->queue().isComplete(s->ticket)) return false;
            core_->destroy(*s);
            return true;
        });
        std::erase_if(core_->spares, [&](GpuCore::Spare& s) {
            if (s.texture.use_count() != 1 || now - s.used < kIdle) return false;
            gone.push_back(std::move(s.texture));
            return true;
        });
        std::erase_if(core_->pictures, [&](auto& e) {
            const GpuCore::Picture& p = e.second;
            const bool over = p.owned && p.owner.expired();
            // One somebody holds (a Preload) is wanted.
            if (p.state != GpuCore::Picture::State::Done || p.texture.use_count() > 1 ||
                (!over && now - p.used < (p.video ? kIdleVideo : kIdle))) {
                return false;
            }
            gone.push_back(std::move(e.second.texture));
            return true;
        });
    }
}

TextureRef Gpu::textureOf(const Image& image, bool mipmaps) { return core_->textureOf(image, mipmaps); }

} // namespace bro::gfx
