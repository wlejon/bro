// Vulkan Video decoding: a session on the device's decoding queue, the
// pictures it keeps to make others from, and each picture copied out for
// whoever shows it. What to decode comes from a CodecStream.

#include "video/vulkan_decoder.h"

#include "video/bitstream.h"
#include "video/coded_picture.h"

#include "render/vulkan_context.h"
#include "render/vulkan_util.h"
#include "util/log.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <deque>
#include <map>
#include <optional>
#include <type_traits>

namespace bro::video {
namespace {

std::atomic<render::VulkanContext*> g_device{nullptr};

struct Functions {
    PFN_vkGetPhysicalDeviceVideoCapabilitiesKHR capabilities = nullptr;
    PFN_vkGetPhysicalDeviceVideoFormatPropertiesKHR formats = nullptr;
    PFN_vkCreateVideoSessionKHR createSession = nullptr;
    PFN_vkDestroyVideoSessionKHR destroySession = nullptr;
    PFN_vkGetVideoSessionMemoryRequirementsKHR memoryRequirements = nullptr;
    PFN_vkBindVideoSessionMemoryKHR bindMemory = nullptr;
    PFN_vkCreateVideoSessionParametersKHR createParameters = nullptr;
    PFN_vkDestroyVideoSessionParametersKHR destroyParameters = nullptr;
    PFN_vkCmdBeginVideoCodingKHR begin = nullptr;
    PFN_vkCmdControlVideoCodingKHR control = nullptr;
    PFN_vkCmdDecodeVideoKHR decode = nullptr;
    PFN_vkCmdEndVideoCodingKHR end = nullptr;

    bool load(VkInstance instance, VkDevice device) {
        bool ok = true;
        auto of = [&](auto& fn, PFN_vkVoidFunction p) {
            fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(p);
            ok = ok && fn;
        };
        of(capabilities, vkGetInstanceProcAddr(instance, "vkGetPhysicalDeviceVideoCapabilitiesKHR"));
        of(formats, vkGetInstanceProcAddr(instance, "vkGetPhysicalDeviceVideoFormatPropertiesKHR"));
        of(createSession, vkGetDeviceProcAddr(device, "vkCreateVideoSessionKHR"));
        of(destroySession, vkGetDeviceProcAddr(device, "vkDestroyVideoSessionKHR"));
        of(memoryRequirements, vkGetDeviceProcAddr(device, "vkGetVideoSessionMemoryRequirementsKHR"));
        of(bindMemory, vkGetDeviceProcAddr(device, "vkBindVideoSessionMemoryKHR"));
        of(createParameters, vkGetDeviceProcAddr(device, "vkCreateVideoSessionParametersKHR"));
        of(destroyParameters, vkGetDeviceProcAddr(device, "vkDestroyVideoSessionParametersKHR"));
        of(begin, vkGetDeviceProcAddr(device, "vkCmdBeginVideoCodingKHR"));
        of(control, vkGetDeviceProcAddr(device, "vkCmdControlVideoCodingKHR"));
        of(decode, vkGetDeviceProcAddr(device, "vkCmdDecodeVideoKHR"));
        of(end, vkGetDeviceProcAddr(device, "vkCmdEndVideoCodingKHR"));
        return ok;
    }
};

template <class T>
T alignUp(T v, T to) {
    return to ? (v + to - 1) / to * to : v;
}

constexpr size_t kJobs = 4;   // pictures on their way through the device at once

class VulkanDecoder final : public VideoDecoder, PictureSink {
public:
    VulkanDecoder(render::VulkanContext& vulkan, Codec codec, const PictureColour& container)
        : vk_(vulkan), container_(container), device_(vulkan.device()), queue_(*vulkan.videoQueue()) {
        stream_ = codec == Codec::H264 ? createH264Stream(*this) : createH265Stream(*this);
    }

    ~VulkanDecoder() override {
        endSession();
        for (Output& o : outputs_) free(o.buffer);
        for (Job& j : jobs_) {
            free(j.bits);
            if (j.pool) vkDestroyCommandPool(device_, j.pool, nullptr);
            if (j.copyPool) vkDestroyCommandPool(device_, j.copyPool, nullptr);
        }
    }

    bool init(Codec codec, std::span<const uint8_t> configuration) {
        if (!fn_.load(vk_.instance(), device_)) return false;
        copyQueue_ = vk_.videoDecode().copies ? nullptr : &vk_.queue();
        auto pool = [&](int family, VkCommandPool& p, VkCommandBuffer& c) {
            VkCommandPoolCreateInfo info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
            info.queueFamilyIndex = uint32_t(family);
            if (vkCreateCommandPool(device_, &info, nullptr, &p) != VK_SUCCESS) return false;
            VkCommandBufferAllocateInfo a{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
            a.commandPool = p;
            a.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
            a.commandBufferCount = 1;
            return vkAllocateCommandBuffers(device_, &a, &c) == VK_SUCCESS;
        };
        for (Job& j : jobs_) {
            if (!pool(vk_.videoDecode().family, j.pool, j.cmd)) return false;
            if (copyQueue_ && !pool(vk_.queueFamilies().graphicsFamily, j.copyPool, j.copyCmd)) return false;
        }
        return configuration.empty() || configure(codec, configuration);
    }

    bool decode(const MediaPacket& packet) override {
        if (!packet.data) return true;
        bool ok = true;
        auto each = [&](std::span<const uint8_t> unit) { ok = stream_->nal(unit, packet.pts) && ok; };
        if (lengthSize_) eachNalSized(*packet.data, lengthSize_, each);
        else eachNalAnnexB(*packet.data, each);
        ok = stream_->endPicture() && ok;
        // (A picture nothing can be made of is passed over, as after a jump.)
        return ok || !failed_;
    }

    bool nextFrame(VideoFrame& out) override {
        while (!showing_.empty()) {
            Output& o = outputs_[showing_.front()];
            showing_.pop_front();
            const bool ok = queueOf(o).wait(o.ticket);
            o.busy = false;
            if (!ok) continue;
            hand(o, out);
            return true;
        }
        return false;
    }

    void flush() override {
        stream_->reset();
        for (const size_t i : showing_) outputs_[i].busy = false;
        showing_.clear();
        failed_ = false;
    }
    void drain() override { stream_->drain(); }
    bool needsKeyframe() const override { return stream_->needsKeyframe(); }

private:
    struct Buffer {
        VkBuffer buffer = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkDeviceSize size = 0;
        uint8_t* bytes = nullptr;
    };
    struct Image {
        VkImage image = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        std::vector<VkImageView> views;   // one a layer
    };
    struct Job {
        VkCommandPool pool = VK_NULL_HANDLE, copyPool = VK_NULL_HANDLE;
        VkCommandBuffer cmd = VK_NULL_HANDLE, copyCmd = VK_NULL_HANDLE;
        Buffer bits;
        Image target;   // where the decoder does not put its pictures in the ones it keeps
        bool targetMade = false;
        uint64_t ticket = 0, copyTicket = 0;
    };
    // A picture on its way to being shown.
    struct Output {
        Buffer buffer;
        uint64_t ticket = 0;
        TimeNs pts = 0;
        int width = 0, height = 0, depth = 8;
        size_t chromaAt = 0;
        PictureColour colour;
        bool busy = false;
    };

    render::VulkanQueue& queueOf(const Output&) { return copyQueue_ ? *copyQueue_ : queue_; }

    bool configure(Codec codec, std::span<const uint8_t> c) {
        auto units = [&](size_t& at, int count) {
            for (int i = 0; i < count; ++i) {
                if (at + 2 > c.size()) return false;
                const size_t n = size_t(c[at]) << 8 | c[at + 1];
                at += 2;
                if (n == 0 || at + n > c.size()) return false;
                stream_->nal(c.subspan(at, n), 0);
                at += n;
            }
            return true;
        };
        if (codec == Codec::H264) {   // avcC
            if (c.size() < 7 || c[0] != 1) return false;
            lengthSize_ = (c[4] & 3) + 1;
            size_t at = 6;
            if (!units(at, c[5] & 31) || at >= c.size()) return false;
            const int pps = c[at++];
            return units(at, pps);
        }
        if (c.size() < 23 || c[0] != 1) return false;   // hvcC
        lengthSize_ = (c[21] & 3) + 1;
        size_t at = 23;
        for (int i = 0; i < c[22]; ++i) {
            if (at + 3 > c.size()) return false;
            const int count = c[at + 1] << 8 | c[at + 2];
            at += 3;
            if (!units(at, count)) return false;
        }
        return true;
    }

    // --- PictureSink ---

    bool begin(const SequenceInfo& info) override {
        endSession();
        failed_ = !beginSession(info);
        if (failed_) endSession();
        return !failed_;
    }

    bool parameters(const void* next) override {
        if (!session_) return false;
        waitJobs();
        if (parameters_) fn_.destroyParameters(device_, parameters_, nullptr);
        parameters_ = VK_NULL_HANDLE;
        VkVideoSessionParametersCreateInfoKHR info{VK_STRUCTURE_TYPE_VIDEO_SESSION_PARAMETERS_CREATE_INFO_KHR, next};
        info.videoSession = session_;
        const VkResult r = fn_.createParameters(device_, &info, nullptr, &parameters_);
        if (r != VK_SUCCESS) LOG_ERROR("video: the stream's parameters were refused (%d)", int(r));
        failed_ = r != VK_SUCCESS;
        return !failed_;
    }

    bool decode(const CodedPicture& picture, uint64_t id) override {
        if (!session_ || !parameters_) return false;
        Job& job = jobs_[nextJob_++ % kJobs];
        const size_t shown = takeOutput();
        Output& out = outputs_[shown];
        if (!wait(job) || !fill(job, picture.bytes) || !record(job, picture, out)) {
            out.busy = false;
            failed_ = true;
            return false;
        }
        render::QueueSubmit batch;
        batch.commandBuffers.push_back(job.cmd);
        if (copyQueue_ && lastCopy_) batch.waits.push_back({copyQueue_->timeline(), VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, lastCopy_});
        job.ticket = queue_.submit(batch);
        out.ticket = job.ticket;
        if (copyQueue_ && job.ticket) {
            render::QueueSubmit copy;
            copy.commandBuffers.push_back(job.copyCmd);
            copy.waits.push_back({queue_.timeline(), VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, job.ticket});
            out.ticket = lastCopy_ = job.copyTicket = copyQueue_->submit(copy);
        }
        if (!out.ticket) {
            out.busy = false;
            failed_ = true;
            return false;
        }
        out.pts = picture.pts;
        made_[id] = shown;
        return true;
    }

    void show(uint64_t id) override {
        if (const auto it = made_.find(id); it != made_.end()) {
            showing_.push_back(it->second);
            made_.erase(it);
        }
    }
    void drop(uint64_t id) override {
        if (const auto it = made_.find(id); it != made_.end()) {
            outputs_[it->second].busy = false;
            made_.erase(it);
        }
    }

    // --- The session ---

    bool beginSession(const SequenceInfo& info) {
        info_ = info;
        profile_ = {VK_STRUCTURE_TYPE_VIDEO_PROFILE_INFO_KHR, info.profileNext};
        profile_.videoCodecOperation = info.codec;
        profile_.chromaSubsampling = VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR;
        profile_.lumaBitDepth = profile_.chromaBitDepth = info.bitDepth == 8    ? VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR
                                                          : info.bitDepth == 10 ? VK_VIDEO_COMPONENT_BIT_DEPTH_10_BIT_KHR
                                                                                : VK_VIDEO_COMPONENT_BIT_DEPTH_12_BIT_KHR;
        profiles_ = {VK_STRUCTURE_TYPE_VIDEO_PROFILE_LIST_INFO_KHR, nullptr, 1, &profile_};

        VkVideoDecodeH264CapabilitiesKHR h264{VK_STRUCTURE_TYPE_VIDEO_DECODE_H264_CAPABILITIES_KHR};
        VkVideoDecodeH265CapabilitiesKHR h265{VK_STRUCTURE_TYPE_VIDEO_DECODE_H265_CAPABILITIES_KHR};
        VkVideoDecodeCapabilitiesKHR decodeCaps{VK_STRUCTURE_TYPE_VIDEO_DECODE_CAPABILITIES_KHR};
        decodeCaps.pNext = info.codec == VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR ? static_cast<void*>(&h264) : &h265;
        caps_ = {VK_STRUCTURE_TYPE_VIDEO_CAPABILITIES_KHR, &decodeCaps};
        const VkResult r = fn_.capabilities(vk_.physicalDevice(), &profile_, &caps_);
        if (r != VK_SUCCESS) {
            LOG_WARN("video: this GPU does not decode a stream of this kind (%d bits, %d)", info.bitDepth, int(r));
            return false;
        }
        if (info.codedWidth < int(caps_.minCodedExtent.width) || info.codedHeight < int(caps_.minCodedExtent.height)) {
            LOG_WARN("video: %dx%d is smaller than this GPU decodes (%ux%u)", info.codedWidth, info.codedHeight,
                     caps_.minCodedExtent.width, caps_.minCodedExtent.height);
            return false;
        }
        if (info.codedWidth > int(caps_.maxCodedExtent.width) || info.codedHeight > int(caps_.maxCodedExtent.height) ||
            info.slots > int(caps_.maxDpbSlots)) {
            LOG_WARN("video: %dx%d with %d pictures kept is more than this GPU decodes", info.codedWidth, info.codedHeight, info.slots);
            return false;
        }
        apart_ = !(decodeCaps.flags & VK_VIDEO_DECODE_CAPABILITY_DPB_AND_OUTPUT_COINCIDE_BIT_KHR);
        format_ = info.bitDepth == 8    ? VK_FORMAT_G8_B8R8_2PLANE_420_UNORM
                  : info.bitDepth == 10 ? VK_FORMAT_G10X6_B10X6R10X6_2PLANE_420_UNORM_3PACK16
                                        : VK_FORMAT_G12X4_B12X4R12X4_2PLANE_420_UNORM_3PACK16;
        const VkImageUsageFlags out = VK_IMAGE_USAGE_VIDEO_DECODE_DST_BIT_KHR | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        const VkImageUsageFlags kept = VK_IMAGE_USAGE_VIDEO_DECODE_DPB_BIT_KHR | (apart_ ? 0 : out);
        if (!offered(kept) || (apart_ && !offered(out))) {
            LOG_WARN("video: this GPU does not decode to a format that can be read");
            return false;
        }

        extent_ = {uint32_t(info.codedWidth), uint32_t(info.codedHeight)};
        VkVideoSessionCreateInfoKHR create{VK_STRUCTURE_TYPE_VIDEO_SESSION_CREATE_INFO_KHR};
        create.queueFamilyIndex = uint32_t(vk_.videoDecode().family);
        create.pVideoProfile = &profile_;
        create.pictureFormat = create.referencePictureFormat = format_;
        create.maxCodedExtent = extent_;
        // One more than there are for H.265: RADV (Mesa 26.3) sizes a 10-bit session's memory by this
        // for a picture less than the decoder reads, and the device is lost.
        const uint32_t spare = info.codec == VK_VIDEO_CODEC_OPERATION_DECODE_H265_BIT_KHR ? 1 : 0;
        create.maxDpbSlots = std::min(uint32_t(info.slots) + spare, caps_.maxDpbSlots);
        create.maxActiveReferencePictures = std::min(uint32_t(info.references), caps_.maxActiveReferencePictures);
        create.pStdHeaderVersion = &caps_.stdHeaderVersion;
        if (fn_.createSession(device_, &create, nullptr, &session_) != VK_SUCCESS) return false;
        if (!bindSession() || !make(kept_, kept, uint32_t(info.slots))) return false;
        layouts_.assign(size_t(info.slots), VK_IMAGE_LAYOUT_UNDEFINED);
        first_ = true;
        return true;
    }

    void endSession() {
        waitJobs();
        for (Job& j : jobs_) free(j.target);
        free(kept_);
        if (parameters_) fn_.destroyParameters(device_, parameters_, nullptr);
        if (session_) fn_.destroySession(device_, session_, nullptr);
        for (const VkDeviceMemory m : sessionMemory_) vkFreeMemory(device_, m, nullptr);
        sessionMemory_.clear();
        parameters_ = VK_NULL_HANDLE;
        session_ = VK_NULL_HANDLE;
    }

    bool offered(VkImageUsageFlags usage) const {
        VkPhysicalDeviceVideoFormatInfoKHR info{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VIDEO_FORMAT_INFO_KHR, &profiles_, usage};
        uint32_t n = 0;
        fn_.formats(vk_.physicalDevice(), &info, &n, nullptr);
        std::vector<VkVideoFormatPropertiesKHR> list(n, {VK_STRUCTURE_TYPE_VIDEO_FORMAT_PROPERTIES_KHR});
        if (n) fn_.formats(vk_.physicalDevice(), &info, &n, list.data());
        return std::any_of(list.begin(), list.end(), [&](const auto& f) {
            return f.format == format_ && f.imageTiling == VK_IMAGE_TILING_OPTIMAL;
        });
    }

    bool bindSession() {
        uint32_t n = 0;
        fn_.memoryRequirements(device_, session_, &n, nullptr);
        std::vector<VkVideoSessionMemoryRequirementsKHR> needs(n, {VK_STRUCTURE_TYPE_VIDEO_SESSION_MEMORY_REQUIREMENTS_KHR});
        fn_.memoryRequirements(device_, session_, &n, needs.data());
        std::vector<VkBindVideoSessionMemoryInfoKHR> binds;
        for (const auto& need : needs) {
            const VkDeviceMemory m = allocate(need.memoryRequirements, 0, VK_NULL_HANDLE);
            if (!m) return false;
            sessionMemory_.push_back(m);
            binds.push_back({VK_STRUCTURE_TYPE_BIND_VIDEO_SESSION_MEMORY_INFO_KHR, nullptr, need.memoryBindIndex, m, 0, need.memoryRequirements.size});
        }
        return fn_.bindMemory(device_, session_, uint32_t(binds.size()), binds.data()) == VK_SUCCESS;
    }

    // --- Memory ---

    // `wanted`: 0 for the device's own where the type allows it, else what the host needs.
    VkDeviceMemory allocate(const VkMemoryRequirements& need, VkMemoryPropertyFlags wanted, VkImage only) const {
        const VkPhysicalDeviceMemoryProperties& props = vk_.memoryProperties();
        std::optional<uint32_t> type;
        if (wanted) {
            type = render::findMemoryType(props, need.memoryTypeBits, wanted | VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
            if (!type) type = render::findMemoryType(props, need.memoryTypeBits, wanted);
        } else {
            type = render::findMemoryType(props, need.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
            if (!type) type = render::findMemoryType(props, need.memoryTypeBits, 0);
        }
        if (!type) return VK_NULL_HANDLE;
        VkMemoryDedicatedAllocateInfo dedicated{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, nullptr, only, VK_NULL_HANDLE};
        VkMemoryAllocateInfo info{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, only ? &dedicated : nullptr, need.size, *type};
        VkDeviceMemory m = VK_NULL_HANDLE;
        return vkAllocateMemory(device_, &info, nullptr, &m) == VK_SUCCESS ? m : VK_NULL_HANDLE;
    }

    bool make(Buffer& b, VkDeviceSize size, VkBufferUsageFlags usage) {
        if (b.size >= size) return true;
        free(b);
        VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        info.size = size;
        info.usage = usage;
        if (usage & VK_BUFFER_USAGE_VIDEO_DECODE_SRC_BIT_KHR) info.pNext = &profiles_;
        if (vkCreateBuffer(device_, &info, nullptr, &b.buffer) != VK_SUCCESS) return false;
        VkMemoryRequirements need{};
        vkGetBufferMemoryRequirements(device_, b.buffer, &need);
        b.memory = allocate(need, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, VK_NULL_HANDLE);
        void* at = nullptr;
        if (!b.memory || vkBindBufferMemory(device_, b.buffer, b.memory, 0) != VK_SUCCESS ||
            vkMapMemory(device_, b.memory, 0, VK_WHOLE_SIZE, 0, &at) != VK_SUCCESS) {
            free(b);
            return false;
        }
        b.bytes = static_cast<uint8_t*>(at);
        b.size = size;
        return true;
    }

    bool make(Image& i, VkImageUsageFlags usage, uint32_t layers) {
        const uint32_t families[] = {uint32_t(vk_.videoDecode().family), uint32_t(vk_.queueFamilies().graphicsFamily)};
        VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, &profiles_};
        info.imageType = VK_IMAGE_TYPE_2D;
        info.format = format_;
        info.extent = {alignUp(extent_.width, caps_.pictureAccessGranularity.width),
                       alignUp(extent_.height, caps_.pictureAccessGranularity.height), 1};
        info.mipLevels = 1;
        info.arrayLayers = layers;
        info.samples = VK_SAMPLE_COUNT_1_BIT;
        info.tiling = VK_IMAGE_TILING_OPTIMAL;
        info.usage = usage;
        if (copyQueue_ && (usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT)) {
            info.sharingMode = VK_SHARING_MODE_CONCURRENT;
            info.queueFamilyIndexCount = 2;
            info.pQueueFamilyIndices = families;
        }
        if (vkCreateImage(device_, &info, nullptr, &i.image) != VK_SUCCESS) return false;
        VkMemoryRequirements need{};
        vkGetImageMemoryRequirements(device_, i.image, &need);
        i.memory = allocate(need, 0, i.image);
        if (!i.memory || vkBindImageMemory(device_, i.image, i.memory, 0) != VK_SUCCESS) return false;
        for (uint32_t l = 0; l < layers; ++l) {
            VkImageViewCreateInfo v{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
            v.image = i.image;
            v.viewType = VK_IMAGE_VIEW_TYPE_2D;
            v.format = format_;
            v.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, l, 1};
            VkImageView view = VK_NULL_HANDLE;
            if (vkCreateImageView(device_, &v, nullptr, &view) != VK_SUCCESS) return false;
            i.views.push_back(view);
        }
        return true;
    }

    void free(Buffer& b) {
        if (b.buffer) vkDestroyBuffer(device_, b.buffer, nullptr);
        if (b.memory) vkFreeMemory(device_, b.memory, nullptr);
        b = {};
    }
    void free(Image& i) {
        for (const VkImageView v : i.views) vkDestroyImageView(device_, v, nullptr);
        if (i.image) vkDestroyImage(device_, i.image, nullptr);
        if (i.memory) vkFreeMemory(device_, i.memory, nullptr);
        i = {};
    }

    // --- A picture ---

    bool wait(Job& j) {
        const bool ok = (!j.ticket || queue_.wait(j.ticket)) && (!j.copyTicket || copyQueue_->wait(j.copyTicket));
        if (j.ticket) queue_.waitSubmitted(j.ticket);
        if (j.copyTicket) copyQueue_->waitSubmitted(j.copyTicket);
        j.ticket = j.copyTicket = 0;
        return ok;
    }
    void waitJobs() {
        for (Job& j : jobs_) wait(j);
    }

    size_t takeOutput() {
        size_t i = 0;
        while (i < outputs_.size() && outputs_[i].busy) ++i;
        if (i == outputs_.size()) outputs_.emplace_back();
        outputs_[i].busy = true;
        if (outputs_[i].ticket) queueOf(outputs_[i]).wait(outputs_[i].ticket);   // one dropped may still be written
        return i;
    }

    bool fill(Job& job, const std::vector<uint8_t>& bytes) {
        range_ = alignUp<VkDeviceSize>(bytes.size(), caps_.minBitstreamBufferSizeAlignment);
        if (job.bits.size < range_ && !make(job.bits, alignUp<VkDeviceSize>(range_ * 3 / 2, 65536), VK_BUFFER_USAGE_VIDEO_DECODE_SRC_BIT_KHR)) return false;
        std::memcpy(job.bits.bytes, bytes.data(), bytes.size());
        std::memset(job.bits.bytes + bytes.size(), 0, size_t(range_) - bytes.size());
        return true;
    }

    static VkImageMemoryBarrier2 barrier(VkImage image, uint32_t layer, VkImageLayout from, VkImageLayout to, VkPipelineStageFlags2 srcStage,
                                         VkAccessFlags2 src, VkPipelineStageFlags2 dstStage, VkAccessFlags2 dst) {
        VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
        b.srcStageMask = srcStage;
        b.srcAccessMask = src;
        b.dstStageMask = dstStage;
        b.dstAccessMask = dst;
        b.oldLayout = from;
        b.newLayout = to;
        b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = image;
        b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, layer, 1};
        return b;
    }
    static void barriers(VkCommandBuffer cmd, std::span<const VkImageMemoryBarrier2> images) {
        VkDependencyInfo d{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        d.imageMemoryBarrierCount = uint32_t(images.size());
        d.pImageMemoryBarriers = images.data();
        vkCmdPipelineBarrier2(cmd, &d);
    }

    VkVideoPictureResourceInfoKHR resource(VkImageView view) const {
        VkVideoPictureResourceInfoKHR r{VK_STRUCTURE_TYPE_VIDEO_PICTURE_RESOURCE_INFO_KHR};
        r.codedExtent = extent_;
        r.imageViewBinding = view;
        return r;
    }

    bool record(Job& job, const CodedPicture& picture, Output& out) {
        constexpr VkPipelineStageFlags2 kDecode = VK_PIPELINE_STAGE_2_VIDEO_DECODE_BIT_KHR;
        constexpr VkAccessFlags2 kReads = VK_ACCESS_2_VIDEO_DECODE_READ_BIT_KHR, kWrites = VK_ACCESS_2_VIDEO_DECODE_WRITE_BIT_KHR;
        if (apart_ && !job.target.image &&
            !make(job.target, VK_IMAGE_USAGE_VIDEO_DECODE_DST_BIT_KHR | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, 1))
            return false;
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        if (vkResetCommandPool(device_, job.pool, 0) != VK_SUCCESS || vkBeginCommandBuffer(job.cmd, &begin) != VK_SUCCESS) return false;

        // The pictures kept back to where the decoder reads them, after what wrote them.
        std::vector<VkImageMemoryBarrier2> before;
        for (uint32_t l = 0; l < layouts_.size(); ++l) {
            const bool ready = layouts_[l] == VK_IMAGE_LAYOUT_VIDEO_DECODE_DPB_KHR;
            before.push_back(barrier(kept_.image, l, layouts_[l], VK_IMAGE_LAYOUT_VIDEO_DECODE_DPB_KHR, ready ? kDecode : VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                                     ready ? kWrites : 0, kDecode, kReads | kWrites));
            layouts_[l] = VK_IMAGE_LAYOUT_VIDEO_DECODE_DPB_KHR;
        }
        if (apart_)
            before.push_back(barrier(job.target.image, 0, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_VIDEO_DECODE_DST_KHR,
                                     VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, 0, kDecode, kWrites));
        barriers(job.cmd, before);

        const size_t n = picture.references.size();
        std::vector<VkVideoPictureResourceInfoKHR> resources;
        resources.reserve(n + 1);
        std::vector<VkVideoReferenceSlotInfoKHR> slots;
        auto add = [&](const ReferencePicture& p) {
            resources.push_back(resource(kept_.views[size_t(p.slot)]));
            slots.push_back({VK_STRUCTURE_TYPE_VIDEO_REFERENCE_SLOT_INFO_KHR, p.next, p.slot, &resources.back()});
        };
        for (const ReferencePicture& p : picture.references) add(p);
        add(picture.into);
        const VkVideoReferenceSlotInfoKHR into = slots.back();
        slots.back().slotIndex = -1;   // what is there now is not to be read

        VkVideoBeginCodingInfoKHR coding{VK_STRUCTURE_TYPE_VIDEO_BEGIN_CODING_INFO_KHR};
        coding.videoSession = session_;
        coding.videoSessionParameters = parameters_;
        coding.referenceSlotCount = uint32_t(slots.size());
        coding.pReferenceSlots = slots.data();
        fn_.begin(job.cmd, &coding);
        if (first_) {
            VkVideoCodingControlInfoKHR control{VK_STRUCTURE_TYPE_VIDEO_CODING_CONTROL_INFO_KHR};
            control.flags = VK_VIDEO_CODING_CONTROL_RESET_BIT_KHR;
            fn_.control(job.cmd, &control);
            first_ = false;
        }
        VkVideoDecodeInfoKHR decode{VK_STRUCTURE_TYPE_VIDEO_DECODE_INFO_KHR, picture.next};
        decode.srcBuffer = job.bits.buffer;
        decode.srcBufferRange = range_;
        decode.dstPictureResource = apart_ ? resource(job.target.views[0]) : resources.back();
        decode.pSetupReferenceSlot = &into;
        decode.referenceSlotCount = uint32_t(n);
        decode.pReferenceSlots = slots.data();
        fn_.decode(job.cmd, &decode);
        VkVideoEndCodingInfoKHR end{VK_STRUCTURE_TYPE_VIDEO_END_CODING_INFO_KHR};
        fn_.end(job.cmd, &end);

        const VkImage from = apart_ ? job.target.image : kept_.image;
        const uint32_t layer = apart_ ? 0 : uint32_t(picture.into.slot);
        const VkImageMemoryBarrier2 read = barrier(from, layer, apart_ ? VK_IMAGE_LAYOUT_VIDEO_DECODE_DST_KHR : VK_IMAGE_LAYOUT_VIDEO_DECODE_DPB_KHR,
                                                   VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, kDecode, kWrites,
                                                   copyQueue_ ? VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT : VK_PIPELINE_STAGE_2_COPY_BIT,
                                                   copyQueue_ ? 0 : VK_ACCESS_2_TRANSFER_READ_BIT);
        barriers(job.cmd, {&read, 1});
        if (!apart_) layouts_[layer] = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;

        VkCommandBuffer copy = job.cmd;
        if (copyQueue_) {
            if (vkEndCommandBuffer(job.cmd) != VK_SUCCESS || vkResetCommandPool(device_, job.copyPool, 0) != VK_SUCCESS ||
                vkBeginCommandBuffer(job.copyCmd, &begin) != VK_SUCCESS)
                return false;
            copy = job.copyCmd;
        }
        return copyOut(copy, from, layer, out) && vkEndCommandBuffer(copy) == VK_SUCCESS;
    }

    bool copyOut(VkCommandBuffer cmd, VkImage from, uint32_t layer, Output& out) {
        out.width = info_.width;
        out.height = info_.height;
        out.colour = info_.colour;
        out.depth = info_.bitDepth;
        const size_t cw = size_t(info_.width + 1) / 2, ch = size_t(info_.height + 1) / 2, b = info_.bitDepth > 8 ? 2 : 1;
        out.chromaAt = alignUp<size_t>(size_t(info_.width) * size_t(info_.height) * b, 16);
        if (!make(out.buffer, out.chromaAt + cw * ch * 2 * b, VK_BUFFER_USAGE_TRANSFER_DST_BIT)) return false;
        VkBufferImageCopy regions[2]{};
        regions[0].imageSubresource = {VK_IMAGE_ASPECT_PLANE_0_BIT, 0, layer, 1};
        regions[0].imageOffset = {info_.cropX, info_.cropY, 0};
        regions[0].imageExtent = {uint32_t(info_.width), uint32_t(info_.height), 1};
        regions[1].bufferOffset = out.chromaAt;
        regions[1].imageSubresource = {VK_IMAGE_ASPECT_PLANE_1_BIT, 0, layer, 1};
        regions[1].imageOffset = {info_.cropX / 2, info_.cropY / 2, 0};
        regions[1].imageExtent = {uint32_t(cw), uint32_t(ch), 1};
        vkCmdCopyImageToBuffer(cmd, from, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, out.buffer.buffer, 2, regions);
        render::cmdBufferBarrier(cmd, out.buffer.buffer, 0, VK_WHOLE_SIZE, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                                 VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
        return true;
    }

    // As I420, which holds until the next call.
    void hand(const Output& o, VideoFrame& out) {
        out.colour = yuvColourOf(o.colour, container_, o.width, o.height, o.depth);
        const size_t w = size_t(o.width), h = size_t(o.height), cw = (w + 1) / 2, ch = (h + 1) / 2, b = size_t(out.colour.bytes());
        planes_.resize((w * h + cw * ch * 2) * b);
        uint8_t* const y = planes_.data();
        uint8_t* const u = y + w * h * b;
        uint8_t* const v = u + cw * ch * b;
        const auto take = [&]<class S>(S, int unused) {
            const S* const luma = reinterpret_cast<const S*>(o.buffer.bytes);
            const S* const uv = reinterpret_cast<const S*>(o.buffer.bytes + o.chromaAt);
            S* const to[3] = {reinterpret_cast<S*>(y), reinterpret_cast<S*>(u), reinterpret_cast<S*>(v)};
            if (unused == 0) std::memcpy(y, luma, w * h * b);
            else for (size_t i = 0; i < w * h; ++i) to[0][i] = S(luma[i] >> unused);
            for (size_t i = 0; i < cw * ch; ++i) {
                to[1][i] = S(uv[i * 2] >> unused);
                to[2][i] = S(uv[i * 2 + 1] >> unused);
            }
        };
        if (b == 1) take(uint8_t{}, 0);
        else take(uint16_t{}, 16 - o.depth);   // its bits are the high ones there
        out.width = uint32_t(w);
        out.height = uint32_t(h);
        out.pts = o.pts;
        out.y = y;
        out.u = u;
        out.v = v;
        out.strideY = int(w * b);
        out.strideU = out.strideV = int(cw * b);
        out.storage.reset();
    }

    render::VulkanContext& vk_;
    const PictureColour container_;
    VkDevice device_;
    render::VulkanQueue& queue_;
    render::VulkanQueue* copyQueue_ = nullptr;   // where pictures are copied when the decoding family cannot
    Functions fn_;
    std::unique_ptr<CodecStream> stream_;
    int lengthSize_ = 0;
    bool failed_ = false;

    SequenceInfo info_;
    VkVideoProfileInfoKHR profile_{};
    VkVideoProfileListInfoKHR profiles_{};
    VkVideoCapabilitiesKHR caps_{};
    VkFormat format_ = VK_FORMAT_UNDEFINED;
    VkExtent2D extent_{};
    bool apart_ = false;   // decoded into pictures other than those kept
    VkVideoSessionKHR session_ = VK_NULL_HANDLE;
    VkVideoSessionParametersKHR parameters_ = VK_NULL_HANDLE;
    std::vector<VkDeviceMemory> sessionMemory_;
    Image kept_;                            // a layer a slot
    std::vector<VkImageLayout> layouts_;    // of its layers
    bool first_ = true;

    Job jobs_[kJobs];
    size_t nextJob_ = 0;
    VkDeviceSize range_ = 0;
    uint64_t lastCopy_ = 0;
    std::deque<Output> outputs_;
    std::map<uint64_t, size_t> made_;   // by the stream's ids: not shown yet
    std::deque<size_t> showing_;
    std::vector<uint8_t> planes_;
};

} // namespace

void setVideoDevice(render::VulkanContext* vulkan) { g_device.store(vulkan); }

bool vulkanDecodes(Codec codec) {
    render::VulkanContext* const vulkan = g_device.load();
    if (!vulkan || !vulkan->videoQueue()) return false;
    const VkVideoCodecOperationFlagsKHR bit = codec == Codec::H264   ? VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR
                                              : codec == Codec::H265 ? VK_VIDEO_CODEC_OPERATION_DECODE_H265_BIT_KHR
                                                                     : 0;
    return (vulkan->videoDecode().codecs & bit) != 0;
}

std::unique_ptr<VideoDecoder> createVulkanDecoder(Codec codec, std::span<const uint8_t> configuration, const PictureColour& container) {
    if (!vulkanDecodes(codec)) return nullptr;
    render::VulkanContext* const vulkan = g_device.load();
    auto decoder = std::make_unique<VulkanDecoder>(*vulkan, codec, container);
    if (!decoder->init(codec, configuration)) return nullptr;
    return decoder;
}

} // namespace bro::video
