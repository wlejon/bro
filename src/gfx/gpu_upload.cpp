// Pictures put on the GPU ahead of being drawn (Gpu::preload), from a thread of
// their own.
//
// The copy keeps off the frames' queue. Over a PCIe link a 24 MP copy is tens of
// ms of GPU time (15-35 ms on a x16 link; 60-130 ms on a x4 one, or after the GPU
// sat idle long enough for its link to train down), and on the graphics queue
// every frame submitted after it would finish after it. Where the device has a
// transfer family apart from graphics (a discrete GPU's copy engine), the copy
// goes to VulkanContext::uploadQueue() and is waited for here; the graphics queue
// then takes the image over and makes the smaller levels, a millisecond or two.
// Without such a family (unified memory, where the copy is short) it goes in
// bands of rows, each a submission of its own, and frames run between them.

#include "gfx/gpu_core.h"

#include "render/vulkan_context.h"
#include "render/vulkan_util.h"
#include "util/log.h"
#include "util/main_loop_wake.h"

namespace bro::gfx {

using namespace std::chrono_literals;

namespace {

// On MoltenVK (M2 Pro) a 24 MP copy in one held the queue for 6-7 ms.
constexpr VkDeviceSize kBand = VkDeviceSize(16) << 20;
// How long a picture that was asked for and is held by nobody waits to be drawn.
constexpr auto kUnclaimed = 10s;

std::mutex g_firstMutex;
std::weak_ptr<GpuCore> g_first;   // where preload() goes

std::shared_ptr<GpuCore> first() {
    std::lock_guard lock(g_firstMutex);
    return g_first.lock();
}

} // namespace

void GpuCore::takeUploads() {
    std::lock_guard lock(g_firstMutex);
    if (g_first.expired()) g_first = weak_from_this();
}

void GpuCore::stopUploads() {
    {
        std::lock_guard lock(g_firstMutex);
        if (g_first.lock().get() == this) g_first.reset();
    }
    std::deque<std::shared_ptr<Preload>> left;
    {
        std::lock_guard lock(mutex);
        stop = true;
        left.swap(preloads);
    }
    asked.notify_all();
    if (uploader.joinable()) uploader.join();
    for (auto& p : left) p->settled_.store(true, std::memory_order_release);
}

PreloadRef GpuCore::preload(ImageRef image) {
    std::lock_guard lock(mutex);
    if (stop || !image || image->texture() || image->i420() || image->device()) return nullptr;
    for (const auto& p : preloads)
        if (p->image_ && p->image_->id() == image->id()) return p;
    auto p = std::make_shared<Preload>();
    Picture& picture = pictures[image->id() | kWithLevels];
    if (picture.texture) {
        p->texture_ = picture.texture;
        p->settled_.store(true, std::memory_order_release);
        return p;
    }
    if (picture.state == Picture::State::Done) picture = {nullptr, Picture::State::Asked, Clock::now(), false, image->owner(), image->owner() != nullptr};
    p->image_ = std::move(image);
    preloads.push_back(p);
    if (!uploader.joinable()) uploader = std::thread([this] { uploadLoop(); });
    asked.notify_one();
    return p;
}

void GpuCore::uploadLoop() {
    std::unique_lock lock(mutex);
    for (;;) {
        asked.wait(lock, [&] { return stop || !preloads.empty(); });
        if (stop) return;
        const std::shared_ptr<Preload> p = preloads.front();
        const ImageRef image = p->image_;
        const uint64_t key = image->id() | kWithLevels;
        auto it = pictures.find(key);
        if (it != pictures.end() && it->second.state == Picture::State::Asked) {
            it->second.state = Picture::State::Making;
            lock.unlock();
            uint32_t levels = 1;
            for (int m = std::max(image->width(), image->height()); m > 1; m >>= 1) ++levels;
            auto t = makePicture(*image, levels, true);
            lock.lock();
            pictures[key] = {t, Picture::State::Done, Clock::now() + kUnclaimed, false, image->owner(), image->owner() != nullptr};
            made.notify_all();
        } else {
            // A draw came first and is making it.
            made.wait(lock, [&] {
                it = pictures.find(key);
                return stop || it == pictures.end() || it->second.state != Picture::State::Making;
            });
        }
        if (it = pictures.find(key); it != pictures.end()) p->texture_ = it->second.texture;
        std::erase(preloads, p);
        p->image_.reset();
        p->settled_.store(true, std::memory_order_release);
        lock.unlock();
        // A canvas that held its drawing back for this shows it next frame.
        util::wakeMainLoop();
        lock.lock();
    }
}

// The pixels of `u` to its texture. False, having let go of the buffer, when
// that cannot be done.
bool GpuCore::copyAhead(Upload& u) {
    VkDevice device = vulkan->device();
    const Texture& t = *u.texture;
    render::VulkanQueue* const copies = vulkan->uploadQueue();
    auto letGo = [&] {
        std::lock_guard lock(mutex);
        retire(VK_NULL_HANDLE, VK_NULL_HANDLE, 0, u.from);
        u.from = {};
    };
    if (!copies) {
        const int rows = int(std::max<VkDeviceSize>(1, kBand / (VkDeviceSize(t.width()) * texelBytes(t.format()))));
        while (t.height() - u.row > rows) {
            uint64_t ticket = 0;
            {
                std::lock_guard lock(mutex);
                std::unique_ptr<Slot> s = slot();
                if (s) {
                    if (u.row == 0) {
                        render::cmdTransitionImage(s->cmd, t.image(), render::colorRange(t.levels()), VK_IMAGE_LAYOUT_UNDEFINED,
                                                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
                    }
                    copyRows(s->cmd, u.from.buffer, t, u.row, rows);
                    vkEndCommandBuffer(s->cmd);
                    render::QueueSubmit batch;
                    batch.commandBuffers.push_back(s->cmd);
                    ticket = s->ticket = vulkan->queue().submit(batch);
                    slots.push_back(std::move(s));
                }
            }
            if (ticket == 0 || !vulkan->queue().wait(ticket)) {
                letGo();
                return false;
            }
            u.row += rows;
        }
        return true;
    }

    const auto family = uint32_t(vulkan->queueFamilies().transferFamily);
    VkCommandPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    poolInfo.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
    poolInfo.queueFamilyIndex = family;
    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    bool ok = vkCreateCommandPool(device, &poolInfo, nullptr, &pool) == VK_SUCCESS;
    if (ok) {
        VkCommandBufferAllocateInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        info.commandPool = pool;
        info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        info.commandBufferCount = 1;
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        ok = vkAllocateCommandBuffers(device, &info, &cmd) == VK_SUCCESS && vkBeginCommandBuffer(cmd, &begin) == VK_SUCCESS;
    }
    if (ok) {
        render::ImageBarrier b;
        b.image = t.image();
        b.range = render::colorRange(t.levels());
        b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        b.srcStages = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
        b.dstStages = VK_PIPELINE_STAGE_TRANSFER_BIT;
        b.dstAccess = VK_ACCESS_TRANSFER_WRITE_BIT;
        render::cmdImageBarrier(cmd, b);
        copyRows(cmd, u.from.buffer, t, 0, t.height());
        // Let go of, for the graphics queue to take (flushUploads).
        b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        b.srcQueueFamily = family;
        b.dstQueueFamily = uint32_t(vulkan->queueFamilies().graphicsFamily);
        b.srcStages = VK_PIPELINE_STAGE_TRANSFER_BIT;
        b.srcAccess = VK_ACCESS_TRANSFER_WRITE_BIT;
        b.dstStages = VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT;
        b.dstAccess = 0;
        render::cmdImageBarrier(cmd, b);
        ok = vkEndCommandBuffer(cmd) == VK_SUCCESS;
    }
    if (ok) {
        render::QueueSubmit batch;
        batch.commandBuffers.push_back(cmd);
        const uint64_t ticket = copies->submit(batch);
        ok = ticket != 0 && copies->wait(ticket);
        if (ticket != 0) {
            if (!ok) copies->waitIdle();   // nothing may still read what goes below
            copies->waitSubmitted(ticket);
        }
        u.copied = ticket;
    }
    if (pool != VK_NULL_HANDLE) vkDestroyCommandPool(device, pool, nullptr);
    letGo();
    if (!ok) LOG_ERROR("gfx: a picture could not be copied to the GPU ahead of time");
    return ok;
}

PreloadRef Gpu::preload(ImageRef image) {
    const std::shared_ptr<GpuCore> core = first();
    // One larger than a texture is drawn in parts.
    if (!image || image->width() > Image::kMostSide || image->height() > Image::kMostSide) return nullptr;
    return core ? core->preload(std::move(image)) : nullptr;
}

std::optional<Gpu::Memory> Gpu::firstMemory() {
    const std::shared_ptr<GpuCore> core = first();
    if (!core) return std::nullopt;
    return core->memory();
}

} // namespace bro::gfx
