#include "video/hw/session.h"

#include "render/vulkan_context.h"
#include "render/vulkan_util.h"
#include "util/log.h"

#include <algorithm>
#include <cstring>
#include <type_traits>

namespace bro::video::hw {
namespace {

constexpr VkPipelineStageFlags2 kDecodes = VK_PIPELINE_STAGE_2_VIDEO_DECODE_BIT_KHR;
constexpr VkAccessFlags2 kReads = VK_ACCESS_2_VIDEO_DECODE_READ_BIT_KHR, kWrites = VK_ACCESS_2_VIDEO_DECODE_WRITE_BIT_KHR;
constexpr VkImageUsageFlags kShown = VK_IMAGE_USAGE_VIDEO_DECODE_DST_BIT_KHR | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;

template <class T>
T alignUp(T v, T to) {
    return to ? (v + to - 1) / to * to : v;
}

VkImageMemoryBarrier2 barrier(VkImage image, uint32_t layer, VkImageLayout from, VkImageLayout to, VkPipelineStageFlags2 srcStage,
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

void barriers(VkCommandBuffer cmd, std::span<const VkImageMemoryBarrier2> images) {
    VkDependencyInfo d{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    d.imageMemoryBarrierCount = uint32_t(images.size());
    d.pImageMemoryBarriers = images.data();
    vkCmdPipelineBarrier2(cmd, &d);
}

} // namespace

bool Session::Functions::load(VkInstance instance, VkDevice device) {
    bool ok = true;
    const auto of = [&](auto& fn, PFN_vkVoidFunction p) {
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

Session::Session(render::VulkanContext& vulkan, std::shared_ptr<render::DevicePlanesPool> pictures)
    : vulkan_(vulkan), pictures_(std::move(pictures)), device_(vulkan.device()), queue_(*vulkan.videoQueue()),
      copyQueue_(pictures_->copyQueue()) {
    pictures_->join();
}

Session::~Session() {
    for (Job& j : jobs_) {
        wait(j);
        free(j.target);
        freeBytes(j);
        if (j.pool) vkDestroyCommandPool(device_, j.pool, nullptr);
        if (j.copyPool) vkDestroyCommandPool(device_, j.copyPool, nullptr);
    }
    free(kept_);
    if (parameters_) fn_.destroyParameters(device_, parameters_, nullptr);
    if (session_) fn_.destroySession(device_, session_, nullptr);
    for (const VkDeviceMemory m : sessionMemory_) vkFreeMemory(device_, m, nullptr);
    pictures_->leave();
}

std::unique_ptr<Session> Session::open(render::VulkanContext& vulkan, std::shared_ptr<render::DevicePlanesPool> pictures,
                                       const SessionWants& wants) {
    std::unique_ptr<Session> s(new Session(vulkan, std::move(pictures)));
    if (!s->fn_.load(vulkan.instance(), vulkan.device()) || !s->begin(wants)) return nullptr;
    return s;
}

bool Session::takes(int width, int height) const {
    return width >= int(caps_.minCodedExtent.width) && height >= int(caps_.minCodedExtent.height) &&
           width <= int(extent_.width) && height <= int(extent_.height);
}

bool Session::begin(const SessionWants& wants) {
    depth_ = wants.depth;
    profile_ = {VK_STRUCTURE_TYPE_VIDEO_PROFILE_INFO_KHR, wants.profile};
    profile_.videoCodecOperation = wants.codec;
    profile_.chromaSubsampling = VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR;
    profile_.lumaBitDepth = profile_.chromaBitDepth =
        wants.depth == 8 ? VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR : VK_VIDEO_COMPONENT_BIT_DEPTH_10_BIT_KHR;
    profiles_ = {VK_STRUCTURE_TYPE_VIDEO_PROFILE_LIST_INFO_KHR, nullptr, 1, &profile_};

    VkVideoDecodeCapabilitiesKHR decodeCaps{VK_STRUCTURE_TYPE_VIDEO_DECODE_CAPABILITIES_KHR, wants.capabilities};
    caps_ = {VK_STRUCTURE_TYPE_VIDEO_CAPABILITIES_KHR, &decodeCaps};
    const VkResult asked = fn_.capabilities(vulkan_.physicalDevice(), &profile_, &caps_);
    caps_.pNext = nullptr;
    if (asked != VK_SUCCESS) {
        LOG_INFO("video: this GPU does not decode a stream of this kind (%d bits%s, %d)", wants.depth, wants.grain ? ", film grain" : "", int(asked));
        return false;
    }
    if (wants.width < int(caps_.minCodedExtent.width) || wants.height < int(caps_.minCodedExtent.height) ||
        wants.width > int(caps_.maxCodedExtent.width) || wants.height > int(caps_.maxCodedExtent.height)) {
        LOG_INFO("video: this GPU decodes from %ux%u to %ux%u, not %dx%d", caps_.minCodedExtent.width, caps_.minCodedExtent.height,
                 caps_.maxCodedExtent.width, caps_.maxCodedExtent.height, wants.width, wants.height);
        return false;
    }
    if (caps_.maxDpbSlots < uint32_t(kSlots) || caps_.maxActiveReferencePictures < uint32_t(wants.references)) {
        LOG_INFO("video: this GPU keeps %u pictures and decodes from %u at once, fewer than the stream may ask for", caps_.maxDpbSlots,
                 caps_.maxActiveReferencePictures);
        return false;
    }
    apart_ = !(decodeCaps.flags & VK_VIDEO_DECODE_CAPABILITY_DPB_AND_OUTPUT_COINCIDE_BIT_KHR);
    format_ = wants.depth == 8 ? VK_FORMAT_G8_B8R8_2PLANE_420_UNORM : VK_FORMAT_G10X6_B10X6R10X6_2PLANE_420_UNORM_3PACK16;
    const VkImageUsageFlags kept = VK_IMAGE_USAGE_VIDEO_DECODE_DPB_BIT_KHR | (apart_ ? 0 : kShown);
    if (!offered(kept) || ((apart_ || wants.grain) && !offered(kShown))) {
        LOG_INFO("video: this GPU does not decode to a format that can be copied");
        return false;
    }

    extent_ = {uint32_t(wants.width), uint32_t(wants.height)};
    VkVideoSessionCreateInfoKHR create{VK_STRUCTURE_TYPE_VIDEO_SESSION_CREATE_INFO_KHR};
    create.queueFamilyIndex = uint32_t(vulkan_.videoDecode().family);
    create.pVideoProfile = &profile_;
    create.pictureFormat = create.referencePictureFormat = format_;
    create.maxCodedExtent = extent_;
    create.maxDpbSlots = uint32_t(kSlots);
    create.maxActiveReferencePictures = uint32_t(wants.references);
    create.pStdHeaderVersion = &caps_.stdHeaderVersion;
    if (fn_.createSession(device_, &create, nullptr, &session_) != VK_SUCCESS) {
        session_ = VK_NULL_HANDLE;
        LOG_WARN("video: the GPU has no decode session to give");
        return false;
    }
    if (!bindMemory() || !makeImage(kept_, kept, uint32_t(kSlots))) {
        LOG_WARN("video: no memory on the GPU to decode %dx%d with", wants.width, wants.height);
        return false;
    }
    if (wants.parameters) {
        VkVideoSessionParametersCreateInfoKHR info{VK_STRUCTURE_TYPE_VIDEO_SESSION_PARAMETERS_CREATE_INFO_KHR, wants.parameters};
        info.videoSession = session_;
        if (fn_.createParameters(device_, &info, nullptr, &parameters_) != VK_SUCCESS) {
            parameters_ = VK_NULL_HANDLE;
            LOG_WARN("video: the GPU refused the stream's parameters");
            return false;
        }
    }
    for (Job& j : jobs_) {
        if (!makePool(uint32_t(vulkan_.videoDecode().family), j.pool, j.cmd)) return false;
        if (copyQueue_ && !makePool(pictures_->copyFamily(), j.copyPool, j.copyCmd)) return false;
    }
    std::fill(std::begin(layouts_), std::end(layouts_), VK_IMAGE_LAYOUT_UNDEFINED);
    std::fill(std::begin(sizes_), std::end(sizes_), extent_);
    return true;
}

bool Session::offered(VkImageUsageFlags usage) const {
    VkPhysicalDeviceVideoFormatInfoKHR info{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VIDEO_FORMAT_INFO_KHR, &profiles_, usage};
    uint32_t n = 0;
    if (fn_.formats(vulkan_.physicalDevice(), &info, &n, nullptr) != VK_SUCCESS || n == 0) return false;
    std::vector<VkVideoFormatPropertiesKHR> list(n, {VK_STRUCTURE_TYPE_VIDEO_FORMAT_PROPERTIES_KHR});
    fn_.formats(vulkan_.physicalDevice(), &info, &n, list.data());
    return std::any_of(list.begin(), list.end(), [&](const VkVideoFormatPropertiesKHR& f) {
        return f.format == format_ && f.imageTiling == VK_IMAGE_TILING_OPTIMAL;
    });
}

bool Session::bindMemory() {
    uint32_t n = 0;
    fn_.memoryRequirements(device_, session_, &n, nullptr);
    std::vector<VkVideoSessionMemoryRequirementsKHR> needs(n, {VK_STRUCTURE_TYPE_VIDEO_SESSION_MEMORY_REQUIREMENTS_KHR});
    fn_.memoryRequirements(device_, session_, &n, needs.data());
    std::vector<VkBindVideoSessionMemoryInfoKHR> binds;
    for (const auto& need : needs) {
        const VkDeviceMemory m = render::allocateAlone(vulkan_, need.memoryRequirements, 0, VK_NULL_HANDLE);
        if (!m) return false;
        sessionMemory_.push_back(m);
        binds.push_back({VK_STRUCTURE_TYPE_BIND_VIDEO_SESSION_MEMORY_INFO_KHR, nullptr, need.memoryBindIndex, m, 0, need.memoryRequirements.size});
    }
    return binds.empty() || fn_.bindMemory(device_, session_, uint32_t(binds.size()), binds.data()) == VK_SUCCESS;
}

bool Session::makePool(uint32_t family, VkCommandPool& pool, VkCommandBuffer& cmd) const {
    VkCommandPoolCreateInfo info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    info.queueFamilyIndex = family;
    if (vkCreateCommandPool(device_, &info, nullptr, &pool) != VK_SUCCESS) return false;
    VkCommandBufferAllocateInfo a{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    a.commandPool = pool;
    a.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    a.commandBufferCount = 1;
    return vkAllocateCommandBuffers(device_, &a, &cmd) == VK_SUCCESS;
}

bool Session::makeImage(Image& i, VkImageUsageFlags usage, uint32_t layers) const {
    const uint32_t families[] = {uint32_t(vulkan_.videoDecode().family), pictures_->copyFamily()};
    VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, &profiles_};
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = format_;
    // Even, as a format of halved planes has to be.
    info.extent = {alignUp(alignUp(extent_.width, caps_.pictureAccessGranularity.width), 2u),
                   alignUp(alignUp(extent_.height, caps_.pictureAccessGranularity.height), 2u), 1};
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
    if (vkCreateImage(device_, &info, nullptr, &i.image) != VK_SUCCESS) {
        i.image = VK_NULL_HANDLE;
        return false;
    }
    VkMemoryRequirements need{};
    vkGetImageMemoryRequirements(device_, i.image, &need);
    i.memory = render::allocateAlone(vulkan_, need, 0, i.image);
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

void Session::free(Image& i) const {
    for (const VkImageView v : i.views) vkDestroyImageView(device_, v, nullptr);
    if (i.image) vkDestroyImage(device_, i.image, nullptr);
    if (i.memory) vkFreeMemory(device_, i.memory, nullptr);
    i = {};
}

void Session::freeBytes(Job& j) const {
    if (j.buffer) vkDestroyBuffer(device_, j.buffer, nullptr);
    if (j.memory) vkFreeMemory(device_, j.memory, nullptr);
    j.buffer = VK_NULL_HANDLE;
    j.memory = VK_NULL_HANDLE;
    j.bytes = nullptr;
    j.size = 0;
}

bool Session::wait(Job& j) {
    const bool ok = (!j.ticket || queue_.wait(j.ticket)) && (!j.copyTicket || copyQueue_->wait(j.copyTicket));
    if (j.ticket) queue_.waitSubmitted(j.ticket);
    if (j.copyTicket) copyQueue_->waitSubmitted(j.copyTicket);
    j.ticket = j.copyTicket = 0;
    return ok;
}

bool Session::fill(Job& j, std::span<const uint8_t> bytes) {
    range_ = alignUp<VkDeviceSize>(bytes.size(), caps_.minBitstreamBufferSizeAlignment);
    if (j.size < range_) {
        freeBytes(j);
        VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, &profiles_};
        info.size = alignUp<VkDeviceSize>(range_ * 3 / 2, 65536);
        info.usage = VK_BUFFER_USAGE_VIDEO_DECODE_SRC_BIT_KHR;
        if (vkCreateBuffer(device_, &info, nullptr, &j.buffer) != VK_SUCCESS) {
            j.buffer = VK_NULL_HANDLE;
            return false;
        }
        VkMemoryRequirements need{};
        vkGetBufferMemoryRequirements(device_, j.buffer, &need);
        j.memory = render::allocateAlone(vulkan_, need, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, VK_NULL_HANDLE);
        void* at = nullptr;
        if (!j.memory || vkBindBufferMemory(device_, j.buffer, j.memory, 0) != VK_SUCCESS ||
            vkMapMemory(device_, j.memory, 0, VK_WHOLE_SIZE, 0, &at) != VK_SUCCESS) {
            freeBytes(j);
            return false;
        }
        j.bytes = static_cast<uint8_t*>(at);
        j.size = info.size;
    }
    std::memcpy(j.bytes, bytes.data(), bytes.size());
    std::memset(j.bytes + bytes.size(), 0, size_t(range_) - bytes.size());
    return true;
}

VkVideoPictureResourceInfoKHR Session::resource(VkImageView view, VkExtent2D extent) const {
    VkVideoPictureResourceInfoKHR r{VK_STRUCTURE_TYPE_VIDEO_PICTURE_RESOURCE_INFO_KHR};
    r.codedExtent = extent;
    r.imageViewBinding = view;
    return r;
}

bool Session::decode(const CodedFrame& frame, std::shared_ptr<render::DevicePlanes>& out) {
    out.reset();
    if (frame.bytes.empty() || frame.into.slot < 0 || frame.into.slot >= kSlots || !takes(frame.width, frame.height)) return false;
    Job& job = jobs_[nextJob_++ % kJobs];
    if (!wait(job) || !fill(job, frame.bytes)) return false;
    std::shared_ptr<render::DevicePlanes> picture;
    if (frame.shown) {
        picture = pictures_->take(frame.width, frame.height, frame.colour);
        if (!picture) return false;
    }
    sizes_[frame.into.slot] = {uint32_t(frame.width), uint32_t(frame.height)};
    if (!record(job, frame, picture.get())) return false;

    render::QueueSubmit batch;
    batch.commandBuffers.push_back(job.cmd);
    if (lastCopy_) batch.waits.push_back({copyQueue_->timeline(), VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, lastCopy_});
    job.ticket = queue_.submit(batch);
    if (!job.ticket) return false;
    if (picture && copyQueue_) {
        render::QueueSubmit copying;
        copying.commandBuffers.push_back(job.copyCmd);
        copying.waits.push_back({queue_.timeline(), VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, job.ticket});
        lastCopy_ = job.copyTicket = copyQueue_->submit(copying);
        if (!job.copyTicket) return false;
        picture->madeBy(*copyQueue_, job.copyTicket);
    } else if (picture) {
        picture->madeBy(queue_, job.ticket);
    }
    out = std::move(picture);
    return true;
}

bool Session::record(Job& job, const CodedFrame& frame, const render::DevicePlanes* out) {
    const bool apart = apart_ || frame.grain;
    if (apart && !job.target.image && !makeImage(job.target, kShown, 1)) return false;
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (vkResetCommandPool(device_, job.pool, 0) != VK_SUCCESS || vkBeginCommandBuffer(job.cmd, &begin) != VK_SUCCESS) return false;

    // The pictures kept, to where the decoder reads them, after what wrote them.
    std::vector<VkImageMemoryBarrier2> before;
    before.reserve(kSlots + 1);
    for (uint32_t l = 0; l < uint32_t(kSlots); ++l) {
        const bool there = layouts_[l] == VK_IMAGE_LAYOUT_VIDEO_DECODE_DPB_KHR;
        before.push_back(barrier(kept_.image, l, layouts_[l], VK_IMAGE_LAYOUT_VIDEO_DECODE_DPB_KHR,
                                 there ? kDecodes : VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, there ? kWrites : 0, kDecodes, kReads | kWrites));
        layouts_[l] = VK_IMAGE_LAYOUT_VIDEO_DECODE_DPB_KHR;
    }
    if (apart)
        before.push_back(barrier(job.target.image, 0, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_VIDEO_DECODE_DST_KHR,
                                 VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, 0, kDecodes, kWrites));
    barriers(job.cmd, before);

    const size_t n = frame.references.size();
    std::vector<VkVideoPictureResourceInfoKHR> resources;
    resources.reserve(n + 1);
    std::vector<VkVideoReferenceSlotInfoKHR> slots;
    slots.reserve(n + 1);
    const auto add = [&](const SlotPicture& p) {
        resources.push_back(resource(kept_.views[size_t(p.slot)], sizes_[p.slot]));
        slots.push_back({VK_STRUCTURE_TYPE_VIDEO_REFERENCE_SLOT_INFO_KHR, p.next, p.slot, &resources.back()});
    };
    for (const SlotPicture& p : frame.references) add(p);
    add(frame.into);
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
    VkVideoDecodeInfoKHR decode{VK_STRUCTURE_TYPE_VIDEO_DECODE_INFO_KHR, frame.next};
    decode.srcBuffer = job.buffer;
    decode.srcBufferRange = range_;
    decode.dstPictureResource = apart ? resource(job.target.views[0], sizes_[frame.into.slot]) : resources.back();
    decode.pSetupReferenceSlot = &into;
    decode.referenceSlotCount = uint32_t(n);
    decode.pReferenceSlots = n ? slots.data() : nullptr;
    fn_.decode(job.cmd, &decode);
    VkVideoEndCodingInfoKHR end{VK_STRUCTURE_TYPE_VIDEO_END_CODING_INFO_KHR};
    fn_.end(job.cmd, &end);
    if (!out) return vkEndCommandBuffer(job.cmd) == VK_SUCCESS;

    const VkImage from = apart ? job.target.image : kept_.image;
    const uint32_t layer = apart ? 0 : uint32_t(frame.into.slot);
    const VkImageMemoryBarrier2 read =
        barrier(from, layer, apart ? VK_IMAGE_LAYOUT_VIDEO_DECODE_DST_KHR : VK_IMAGE_LAYOUT_VIDEO_DECODE_DPB_KHR,
                VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, kDecodes, kWrites,
                copyQueue_ ? VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT : VK_PIPELINE_STAGE_2_COPY_BIT, copyQueue_ ? 0 : VK_ACCESS_2_TRANSFER_READ_BIT);
    barriers(job.cmd, {&read, 1});
    if (!apart) layouts_[layer] = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;

    if (!copyQueue_) {
        copy(job.cmd, from, layer, *out);
        return vkEndCommandBuffer(job.cmd) == VK_SUCCESS;
    }
    if (vkEndCommandBuffer(job.cmd) != VK_SUCCESS || vkResetCommandPool(device_, job.copyPool, 0) != VK_SUCCESS ||
        vkBeginCommandBuffer(job.copyCmd, &begin) != VK_SUCCESS)
        return false;
    copy(job.copyCmd, from, layer, *out);
    return vkEndCommandBuffer(job.copyCmd) == VK_SUCCESS;
}

// Both planes, left for shaders to read. The timeline's signal, which whoever
// draws them waits for, makes the writes visible there.
void Session::copy(VkCommandBuffer cmd, VkImage from, uint32_t layer, const render::DevicePlanes& to) {
    const VkImage images[2] = {to.luma().image, to.chroma().image};
    VkImageMemoryBarrier2 b[2];
    for (int i = 0; i < 2; ++i)
        b[i] = barrier(images[i], 0, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, 0,
                       VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
    barriers(cmd, b);
    const uint32_t w = uint32_t(to.width()), h = uint32_t(to.height());
    const VkExtent3D sizes[2] = {{w, h, 1}, {(w + 1) / 2, (h + 1) / 2, 1}};
    const VkImageAspectFlags planes[2] = {VK_IMAGE_ASPECT_PLANE_0_BIT, VK_IMAGE_ASPECT_PLANE_1_BIT};
    for (int i = 0; i < 2; ++i) {
        VkImageCopy region{};
        region.srcSubresource = {planes[i], 0, layer, 1};
        region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.extent = sizes[i];
        vkCmdCopyImage(cmd, from, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, images[i], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    }
    for (int i = 0; i < 2; ++i)
        b[i] = barrier(images[i], 0, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_COPY_BIT,
                       VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, 0);
    barriers(cmd, b);
}

} // namespace bro::video::hw
