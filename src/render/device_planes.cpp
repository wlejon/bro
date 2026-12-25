#include "render/device_planes.h"

#include "render/vulkan_context.h"
#include "render/vulkan_util.h"
#include "util/log.h"

#include <algorithm>
#include <cstring>
#include <optional>

namespace bro::render {

using namespace std::chrono_literals;

namespace {
// How long an image nobody takes is kept while there are decoders.
constexpr auto kIdle = 2s;
} // namespace

VkDeviceMemory allocateAlone(const VulkanContext& vulkan, const VkMemoryRequirements& need, VkMemoryPropertyFlags wanted, VkImage only) {
    const VkPhysicalDeviceMemoryProperties& props = vulkan.memoryProperties();
    std::optional<uint32_t> type;
    if (wanted) {
        type = findMemoryType(props, need.memoryTypeBits, wanted | VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
        if (!type) type = findMemoryType(props, need.memoryTypeBits, wanted);
    } else {
        type = findMemoryType(props, need.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (!type) type = findMemoryType(props, need.memoryTypeBits, 0);
    }
    if (!type) return VK_NULL_HANDLE;
    VkMemoryDedicatedAllocateInfo dedicated{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
    dedicated.image = only;
    VkMemoryAllocateInfo info{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    if (only) info.pNext = &dedicated;
    info.allocationSize = need.size;
    info.memoryTypeIndex = *type;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    return vkAllocateMemory(vulkan.device(), &info, nullptr, &memory) == VK_SUCCESS ? memory : VK_NULL_HANDLE;
}

DevicePlanes::~DevicePlanes() {
    if (pool_) pool_->give(*this);
}

std::vector<uint8_t> DevicePlanes::read() const { return pool_->read(*this); }

DevicePlanesPool::DevicePlanesPool(VulkanContext& vulkan) : vulkan_(&vulkan) {
    const auto& families = vulkan.queueFamilies();
    const VulkanVideoDecode& video = vulkan.videoDecode();
    if (!video.copies) {
        // Beside the drawing where there is a queue for that: on the graphics
        // queue, what is drawn after a picture would wait for its decoding.
        copyQueue_ = vulkan.asyncComputeQueue();
        copyFamily_ = uint32_t(copyQueue_ ? families.computeFamily : families.graphicsFamily);
        if (!copyQueue_) copyQueue_ = &vulkan.queue();
    }
    families_.push_back(uint32_t(families.graphicsFamily));
    const uint32_t other = copyQueue_ ? copyFamily_ : uint32_t(video.family);
    if (other != families_[0]) families_.push_back(other);
}

DevicePlanesPool::~DevicePlanesPool() { close(); }

void DevicePlanesPool::join() {
    std::lock_guard lock(mutex_);
    ++users_;
}

void DevicePlanesPool::leave() {
    std::lock_guard lock(mutex_);
    --users_;
    sweep();
}

bool DevicePlanesPool::make(DevicePlanes::Plane& plane, int width, int height, VkFormat format) {
    const VkDevice device = vulkan_->device();
    VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = format;
    info.extent = {uint32_t(width), uint32_t(height), 1};
    info.mipLevels = info.arrayLayers = 1;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (families_.size() > 1) {
        info.sharingMode = VK_SHARING_MODE_CONCURRENT;
        info.queueFamilyIndexCount = uint32_t(families_.size());
        info.pQueueFamilyIndices = families_.data();
    }
    if (vkCreateImage(device, &info, nullptr, &plane.image) != VK_SUCCESS) {
        plane = {};
        return false;
    }
    VkMemoryRequirements need{};
    vkGetImageMemoryRequirements(device, plane.image, &need);
    plane.memory = allocateAlone(*vulkan_, need, 0, plane.image);
    VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    view.image = plane.image;
    view.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view.format = format;
    view.subresourceRange = colorRange();
    if (!plane.memory || vkBindImageMemory(device, plane.image, plane.memory, 0) != VK_SUCCESS ||
        vkCreateImageView(device, &view, nullptr, &plane.view) != VK_SUCCESS) {
        destroy(plane);
        return false;
    }
    return true;
}

void DevicePlanesPool::destroy(DevicePlanes::Plane& plane) {
    const VkDevice device = vulkan_->device();
    if (plane.view) vkDestroyImageView(device, plane.view, nullptr);
    if (plane.image) vkDestroyImage(device, plane.image, nullptr);
    if (plane.memory) vkFreeMemory(device, plane.memory, nullptr);
    plane = {};
}

bool DevicePlanesPool::done(const Idle& i) const {
    return (!i.maker || i.maker->isComplete(i.made)) && vulkan_->queue().isComplete(i.drawn);
}

void DevicePlanesPool::sweep() {
    if (!vulkan_) return;
    const auto now = Clock::now();
    std::erase_if(idle_, [&](Idle& i) {
        if ((users_ > 0 && now - i.since < kIdle) || !done(i)) return false;
        destroy(i.luma);
        destroy(i.chroma);
        return true;
    });
}

std::shared_ptr<DevicePlanes> DevicePlanesPool::take(int width, int height, const util::YuvColour& colour) {
    std::shared_ptr<DevicePlanes> out(new DevicePlanes);
    out->width_ = width;
    out->height_ = height;
    out->colour_ = colour;
    const bool deep = colour.bytes() == 2;
    std::lock_guard lock(mutex_);
    if (!vulkan_) return nullptr;
    const auto spare = std::find_if(idle_.begin(), idle_.end(), [&](const Idle& i) {
        return i.width == width && i.height == height && i.deep == deep && done(i);
    });
    if (spare != idle_.end()) {
        out->luma_ = spare->luma;
        out->chroma_ = spare->chroma;
        idle_.erase(spare);
    } else {
        if (!make(out->luma_, width, height, deep ? VK_FORMAT_R16_UNORM : VK_FORMAT_R8_UNORM)) return nullptr;
        if (!make(out->chroma_, (width + 1) / 2, (height + 1) / 2, deep ? VK_FORMAT_R16G16_UNORM : VK_FORMAT_R8G8_UNORM)) {
            destroy(out->luma_);
            return nullptr;
        }
    }
    held_.push_back(out.get());
    out->pool_ = shared_from_this();   // from here on it gives them back itself
    sweep();
    return out;
}

void DevicePlanesPool::give(DevicePlanes& p) {
    std::lock_guard lock(mutex_);
    std::erase(held_, &p);
    if (!vulkan_) return;
    idle_.push_back({p.luma_, p.chroma_, p.width_, p.height_, p.colour_.bytes() == 2, p.maker_, p.ticket_,
                     vulkan_->queue().retireTicket(), Clock::now()});
    sweep();
}

void DevicePlanesPool::close() {
    std::scoped_lock lock(reading_, mutex_);
    if (!vulkan_) return;
    vulkan_->queue().waitIdle();
    for (const Idle& i : idle_)
        if (i.maker) i.maker->wait(i.made);
    for (Idle& i : idle_) {
        destroy(i.luma);
        destroy(i.chroma);
    }
    idle_.clear();
    for (DevicePlanes* p : held_) {
        if (p->maker_) p->maker_->wait(p->ticket_);
        destroy(p->luma_);
        destroy(p->chroma_);
        p->maker_ = nullptr;
    }
    if (buffer_) vulkan_->destroyBuffer(buffer_, bufferAlloc_);
    buffer_ = VK_NULL_HANDLE;
    size_ = 0;
    vulkan_ = nullptr;
}

std::vector<uint8_t> DevicePlanesPool::read(const DevicePlanes& p) {
    std::lock_guard one(reading_);
    if (!vulkan_ || !p.drawable() || !p.maker_->wait(p.ticket_)) return {};
    const size_t w = size_t(p.width_), h = size_t(p.height_), cw = (w + 1) / 2, ch = (h + 1) / 2, b = size_t(p.colour_.bytes());
    const size_t chromaAt = (w * h * b + 15) & ~size_t(15), size = chromaAt + cw * ch * 2 * b;
    if (size_ < size) {
        if (buffer_) vulkan_->destroyBuffer(buffer_, bufferAlloc_);
        buffer_ = VK_NULL_HANDLE;
        size_ = 0;
        VkMemoryPropertyFlags memory = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        if (findMemoryType(vulkan_->memoryProperties(), ~0u, memory | VK_MEMORY_PROPERTY_HOST_CACHED_BIT)) memory |= VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
        VkDeviceMemory at = VK_NULL_HANDLE;
        VkDeviceSize offset = 0;
        if (!vulkan_->createBuffer(size, VK_BUFFER_USAGE_TRANSFER_DST_BIT, memory, buffer_, at, offset, bufferAlloc_, bytes_)) {
            buffer_ = VK_NULL_HANDLE;
            return {};
        }
        size_ = size;
    }
    const bool copied = vulkan_->queue().submitImmediate([&](VkCommandBuffer cmd) {
        const auto copy = [&](const DevicePlanes::Plane& from, size_t offset, size_t width, size_t height) {
            cmdTransitionImage(cmd, from.image, colorRange(), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
            VkBufferImageCopy region{};
            region.bufferOffset = offset;
            region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            region.imageExtent = {uint32_t(width), uint32_t(height), 1};
            vkCmdCopyImageToBuffer(cmd, from.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buffer_, 1, &region);
            cmdTransitionImage(cmd, from.image, colorRange(), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        };
        copy(p.luma_, 0, w, h);
        copy(p.chroma_, chromaAt, cw, ch);
        cmdBufferBarrier(cmd, buffer_, 0, VK_WHOLE_SIZE, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                         VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
    });
    if (!copied) {
        LOG_ERROR("video: a %dx%d picture could not be read back", p.width_, p.height_);
        return {};
    }

    std::vector<uint8_t> out((w * h + cw * ch * 2) * b);
    const uint8_t* const from = static_cast<const uint8_t*>(bytes_);
    const size_t samples = cw * ch;
    if (b == 1) {
        std::memcpy(out.data(), from, w * h);
        const uint8_t* uv = from + chromaAt;
        uint8_t* const u = out.data() + w * h;
        uint8_t* const v = u + samples;
        for (size_t i = 0; i < samples; ++i) {
            u[i] = uv[2 * i];
            v[i] = uv[2 * i + 1];
        }
    } else {
        const int down = 16 - p.colour_.depth;
        const uint16_t* y = reinterpret_cast<const uint16_t*>(from);
        const uint16_t* uv = reinterpret_cast<const uint16_t*>(from + chromaAt);
        uint16_t* const to = reinterpret_cast<uint16_t*>(out.data());
        uint16_t* const u = to + w * h;
        uint16_t* const v = u + samples;
        for (size_t i = 0; i < w * h; ++i) to[i] = uint16_t(y[i] >> down);
        for (size_t i = 0; i < samples; ++i) {
            u[i] = uint16_t(uv[2 * i] >> down);
            v[i] = uint16_t(uv[2 * i + 1] >> down);
        }
    }
    return out;
}

} // namespace bro::render
