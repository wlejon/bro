#include "render/vulkan_presenter.h"
#include "render/kernel_shader.h"
#include "render/pixel_convert.h"
#include "render/vulkan_descriptor_check.h"
#include "render/vulkan_util.h"
#include "util/log.h"

#ifdef __linux__
#include "render/vulkan_dmabuf_importer.h"
#include "render/kms_direct_presenter.h"
#endif

#include <include/core/SkColorType.h>
#include <include/core/SkPixmap.h>
#include <include/core/SkSurface.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>
#include <utility>

namespace bro::render {

namespace {

// Clip `layer` to the target and stage it in the target's byte order.
bool stageLayer(VulkanFrames& frames, const PresentPixels& layer, uint32_t targetW, uint32_t targetH,
                bool targetBgra, VkBuffer& buffer, VkBufferImageCopy& region) {
    const uint32_t w = std::min(layer.width, targetW);
    const uint32_t h = std::min(layer.height, targetH);
    UploadSlice staging = frames.allocUpload(static_cast<VkDeviceSize>(w) * h * 4);
    if (!staging) return false;
    copyPixels32(staging.mapped, static_cast<size_t>(w) * 4, layer.pixels,
                 layer.stride ? layer.stride : static_cast<size_t>(layer.width) * 4,
                 w, h, layer.bgra != targetBgra);
    buffer = staging.buffer;
    region = VkBufferImageCopy{};
    region.bufferOffset = staging.offset;
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {w, h, 1};
    return true;
}

void transferWriteBarrier(VkCommandBuffer cmd, VkImage image) {
    ImageBarrier waw;
    waw.image = image;
    waw.oldLayout = waw.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    waw.srcStages = waw.dstStages = VK_PIPELINE_STAGE_TRANSFER_BIT;
    waw.srcAccess = waw.dstAccess = VK_ACCESS_TRANSFER_WRITE_BIT;
    cmdImageBarrier(cmd, waw);
}

} // namespace

PresentPixels VulkanPresenter::surfaceLayer(SkSurface* surface) {
    PresentPixels layer;
    SkPixmap pixmap;
    if (!surface || !surface->peekPixels(&pixmap)) return layer;
    if (pixmap.colorType() != kBGRA_8888_SkColorType && pixmap.colorType() != kRGBA_8888_SkColorType) {
        LOG_ERROR("VulkanPresenter: unsupported surface color type %d", pixmap.colorType());
        return layer;
    }
    layer.pixels = pixmap.addr();
    layer.width = static_cast<uint32_t>(pixmap.width());
    layer.height = static_cast<uint32_t>(pixmap.height());
    layer.stride = static_cast<uint32_t>(pixmap.rowBytes());
    layer.bgra = pixmap.colorType() == kBGRA_8888_SkColorType;
    return layer;
}

VulkanPresenter::VulkanPresenter(VulkanContext& context, VulkanSwapchain& swapchain)
    : context_(context), swapchain_(&swapchain)
{
}

VulkanPresenter::VulkanPresenter(VulkanContext& context)
    : context_(context), swapchain_(nullptr)
{
}

VulkanPresenter::~VulkanPresenter() {
    cleanup();
}

bool VulkanPresenter::init() {
    if (swapchain_) {
        width_ = swapchain_->extent().width;
        height_ = swapchain_->extent().height;
    }
#ifdef __linux__
    dmabufImporter_ = std::make_unique<VulkanDmabufImporter>(context_);
    dmabufImporter_->init();
    kmsPresenter_ = std::make_unique<KmsDirectPresenter>();
#endif
    return initBlendResources();
}

bool VulkanPresenter::enableKmsScanout(int drmFd) {
#ifdef __linux__
    if (!kmsPresenter_) {
        kmsPresenter_ = std::make_unique<KmsDirectPresenter>();
    }
    return kmsPresenter_->init(drmFd);
#else
    (void)drmFd;
    return false;
#endif
}

bool VulkanPresenter::initKms(int drmFd) {
#ifdef __linux__
    if (!kmsPresenter_) {
        kmsPresenter_ = std::make_unique<KmsDirectPresenter>();
    }
    if (!kmsPresenter_->init(drmFd)) return false;
    if (!kmsPresenter_->initScanoutBuffers(context_)) {
        LOG_WARN("VulkanPresenter: initScanoutBuffers failed on DRM fd %d", drmFd);
    }
    width_ = kmsPresenter_->width();
    height_ = kmsPresenter_->height();
    return kmsPresenter_->isActive();
#else
    (void)drmFd;
    return false;
#endif
}

bool VulkanPresenter::isHeadless() const {
#ifdef __linux__
    if (kmsPresenter_ && kmsPresenter_->isActive()) return false;
#endif
    return swapchain_ == nullptr;
}

void VulkanPresenter::cleanup() {
    if (context_.device() == VK_NULL_HANDLE) return;
    context_.queue().waitIdle();
    destroyPictureResources();
    destroyTiming();
    destroyBlendResources();
    destroyVideoPipelines();
    destroyImageNow(offscreen_);
    destroyImageNow(sdrOffscreen_);
    if (readbackBuffer_ != VK_NULL_HANDLE) context_.destroyBuffer(readbackBuffer_, readbackAllocId_);
    readbackBuffer_ = VK_NULL_HANDLE;
    readbackAllocId_ = 0;
    readbackMapped_ = nullptr;
    readbackSize_ = 0;
    readbackTicket_ = 0;
    for (auto& [id, held] : heldReadbacks_) context_.destroyBuffer(held.buf.buffer, held.buf.allocId);
    heldReadbacks_.clear();
    for (auto& spare : spareReadbacks_) context_.destroyBuffer(spare.buffer, spare.allocId);
    spareReadbacks_.clear();
}

bool VulkanPresenter::ensureImage(Image& img, uint32_t width, uint32_t height, VkFormat format,
                                  VkImageUsageFlags usage) {
    if (img.image != VK_NULL_HANDLE && img.width == width && img.height == height && img.format == format)
        return true;
    retireImage(img);

    if (!context_.createImage(width, height, format, VK_IMAGE_TILING_OPTIMAL, usage,
                              VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
                              img.image, img.memory, img.offset, img.allocId)) {
        LOG_ERROR("VulkanPresenter: failed to create a %ux%u image", width, height);
        return false;
    }
    VkImageViewCreateInfo viewInfo{};
    viewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    viewInfo.image = img.image;
    viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
    viewInfo.format = format;
    viewInfo.subresourceRange = colorRange();
    if (vkCreateImageView(context_.device(), &viewInfo, nullptr, &img.view) != VK_SUCCESS) {
        LOG_ERROR("VulkanPresenter: failed to create an image view");
        destroyImageNow(img);
        return false;
    }
    img.format = format;
    img.width = width;
    img.height = height;
    img.lastUseSerial = 0;
    return true;
}

// Release an image the GPU may still be using: destroyed once the frames
// submitted so far have completed.
void VulkanPresenter::retireImage(Image& img) {
    if (img.image == VK_NULL_HANDLE && img.view == VK_NULL_HANDLE) return;
    VulkanContext* ctx = &context_;
    Image dead = img;
    context_.frames().defer([ctx, dead]() {
        if (dead.view != VK_NULL_HANDLE) vkDestroyImageView(ctx->device(), dead.view, nullptr);
        ctx->destroyImage(dead.image, dead.allocId);
    });
    img = Image{};
}

void VulkanPresenter::destroyImageNow(Image& img) {
    if (img.view != VK_NULL_HANDLE) vkDestroyImageView(context_.device(), img.view, nullptr);
    if (img.image != VK_NULL_HANDLE || img.allocId != 0) context_.destroyImage(img.image, img.allocId);
    img = Image{};
}

bool VulkanPresenter::ensureReadbackBuffer(VkDeviceSize size) {
    if (readbackBuffer_ != VK_NULL_HANDLE && readbackSize_ >= size) return true;
    // A buffer a held readback gave back, big enough: no allocation.
    if (readbackBuffer_ == VK_NULL_HANDLE) {
        for (size_t i = 0; i < spareReadbacks_.size(); ++i) {
            if (spareReadbacks_[i].size < size) continue;
            const ReadbackBuffer b = spareReadbacks_[i];
            spareReadbacks_.erase(spareReadbacks_.begin() + static_cast<std::ptrdiff_t>(i));
            readbackBuffer_ = b.buffer;
            readbackMemory_ = b.memory;
            readbackOffset_ = b.offset;
            readbackAllocId_ = b.allocId;
            readbackMapped_ = b.mapped;
            readbackSize_ = b.size;
            return true;
        }
        // Drop undersized spares when growing so resizing does not accumulate dead staging buffers.
        VulkanContext* ctx = &context_;
        for (const auto& dead : spareReadbacks_) {
            VkBuffer buf = dead.buffer;
            uint64_t id = dead.allocId;
            context_.frames().defer([ctx, buf, id]() { ctx->destroyBuffer(buf, id); });
        }
        spareReadbacks_.clear();
    }
    if (readbackBuffer_ != VK_NULL_HANDLE) {
        VulkanContext* ctx = &context_;
        VkBuffer buf = readbackBuffer_;
        uint64_t id = readbackAllocId_;
        context_.frames().defer([ctx, buf, id]() { ctx->destroyBuffer(buf, id); });
    }
    readbackBuffer_ = VK_NULL_HANDLE;
    readbackAllocId_ = 0;
    readbackMapped_ = nullptr;
    readbackSize_ = size;
    // Cached host memory reads back at memcpy speed. Plain coherent memory is
    // write-combined, or on a resizable-BAR device VRAM read across the bus:
    // a 1080p capture (frame and readback) took ~41 ms on an RTX 4090, ~4 ms
    // from cached memory.
    const bool made =
        context_.createBuffer(size, VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                              VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT |
                                  VK_MEMORY_PROPERTY_HOST_CACHED_BIT,
                              readbackBuffer_, readbackMemory_, readbackOffset_, readbackAllocId_,
                              readbackMapped_) ||
        context_.createBuffer(size, VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                              VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                              readbackBuffer_, readbackMemory_, readbackOffset_, readbackAllocId_,
                              readbackMapped_);
    if (!made || !readbackMapped_) {
        LOG_ERROR("VulkanPresenter: failed to create the readback buffer");
        readbackSize_ = 0;
        return false;
    }
    return true;
}

bool VulkanPresenter::present(const PresentFrame& frame) {
    // An empty frame is just the clear color, given a size to clear.
    if (!frame.below && !frame.hasImages() && !swapchain_ && (frame.width == 0 || frame.height == 0)) return false;
#ifdef __linux__
    if (kmsPresenter_ && kmsPresenter_->isActive()) {
        return presentToKms(frame);
    }
#endif
    return swapchain_ ? presentToSwapchain(frame) : presentOffscreen(frame);
}

bool VulkanPresenter::presentToKms(const PresentFrame& frame) {
#ifdef __linux__
    if (!kmsPresenter_ || !kmsPresenter_->isActive()) return false;
    return kmsPresenter_->presentComposited(context_, *this, frame);
#else
    (void)frame;
    return false;
#endif
}

// Record the frame into `target`, reporting the layout it is left in
// (TRANSFER_DST, or COLOR_ATTACHMENT after blending) for the caller to move
// on from — also when recording fails part-way. `acquireStages` are the stages
// a prior user of the target (the swapchain acquire, the last readback) is
// ordered against.
//
// Images sampled in place were last written by their producer's earlier
// submission; they are made readable here (moved to SHADER_READ_ONLY when
// their producer left them in another layout) and handed back in the layout
// they came in, whatever happens in between.
static bool isFirstImageBase(const PresentFrame& frame, bool targetPq) {
    if (frame.below || frame.images.empty()) return false;
    const bool clearIsTransparent = frame.clearColor[0] == 0.0f && frame.clearColor[1] == 0.0f &&
                                    frame.clearColor[2] == 0.0f && frame.clearColor[3] == 0.0f;
    if (!clearIsTransparent) return false;
    const PresentImage& first = frame.images.front();
    return first && !first.clipped && first.alpha == 1.0f && first.pq == targetPq &&
           first.dstX == 0.0f && first.dstY == 0.0f &&
           first.dstW == static_cast<float>(first.width) &&
           first.dstH == static_cast<float>(first.height);
}

bool VulkanPresenter::recordFrame(VkCommandBuffer cmd, const PresentFrame& frame, const Target& target,
                                  VkPipelineStageFlags acquireStages, VkImageLayout& targetLayout) {
    ImageBarrier toDst;
    toDst.image = target.image;
    toDst.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    toDst.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    toDst.srcStages = acquireStages;
    toDst.dstStages = VK_PIPELINE_STAGE_TRANSFER_BIT;
    toDst.dstAccess = VK_ACCESS_TRANSFER_WRITE_BIT;
    cmdImageBarrier(cmd, toDst);
    targetLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;

    // Check whether images[0] will be blitted directly as the frame base without
    // being sampled elsewhere in frame.images: if so, skip the intermediate
    // SHADER_READ_ONLY_OPTIMAL round-trip and transition directly to TRANSFER_SRC.
    const PresentImage* first = frame.images.empty() ? nullptr : &frame.images.front();
    const bool imageIsBase = isFirstImageBase(frame, target.pq);
    bool baseOnlyBlit = imageIsBase;
    if (baseOnlyBlit) {
        for (size_t i = 1; i < frame.images.size(); ++i) {
            if (frame.images[i] && frame.images[i].image == first->image) {
                baseOnlyBlit = false;
                break;
            }
        }
    }

    std::vector<VkImage> transitionedImages;
    transitionedImages.reserve(frame.images.size());
    for (size_t i = 0; i < frame.images.size(); ++i) {
        const PresentImage& image = frame.images[i];
        if (!image || image.view == VK_NULL_HANDLE) continue;
        if (i == 0 && baseOnlyBlit) continue;
        if (std::find(transitionedImages.begin(), transitionedImages.end(), image.image) != transitionedImages.end())
            continue;
        transitionedImages.push_back(image.image);
        ImageBarrier acquire;
        acquire.image = image.image;
        acquire.oldLayout = image.layout;
        acquire.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        acquire.srcStages = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
        acquire.srcAccess = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT |
                            VK_ACCESS_SHADER_WRITE_BIT;
        acquire.dstStages = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
        acquire.dstAccess = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT;
        cmdImageBarrier(cmd, acquire);
    }

    const bool recorded = recordLayers(cmd, frame, target, targetLayout);

    transitionedImages.clear();
    for (size_t i = 0; i < frame.images.size(); ++i) {
        const PresentImage& image = frame.images[i];
        if (!image || image.view == VK_NULL_HANDLE || image.layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)
            continue;
        if (i == 0 && baseOnlyBlit) continue;
        if (std::find(transitionedImages.begin(), transitionedImages.end(), image.image) != transitionedImages.end())
            continue;
        transitionedImages.push_back(image.image);
        ImageBarrier release;
        release.image = image.image;
        release.oldLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        release.newLayout = image.layout;
        release.srcStages = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
        release.dstStages = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
        release.dstAccess = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
        cmdImageBarrier(cmd, release);
    }
    return recorded;
}

// The layers of recordFrame, onto the target in TRANSFER_DST.
bool VulkanPresenter::recordLayers(VkCommandBuffer cmd, const PresentFrame& frame, const Target& target,
                                   VkImageLayout& targetLayout) {
    // The base is the layer below, or else the first image copied straight
    // in when it lands 1:1 at the top-left uncut — a copy only equals
    // blending it when what it would blend over is transparent.
    const PresentImage* first = frame.images.empty() ? nullptr : &frame.images.front();
    // (A copy carries no transfer: an image is a base only in the target's
    // own, and on a PQ target the layer below is blended, carried to PQ.)
    const bool imageIsBase = isFirstImageBase(frame, target.pq);
    const bool belowCopied = frame.below && !target.pq;
    const uint32_t baseW = belowCopied ? frame.below.width : imageIsBase ? first->width : 0;
    const uint32_t baseH = belowCopied ? frame.below.height : imageIsBase ? first->height : 0;
    if (baseW < target.width || baseH < target.height) {
        VkClearColorValue clear{};
        std::memcpy(clear.float32, frame.clearColor, sizeof(clear.float32));
        const VkImageSubresourceRange range = colorRange();
        vkCmdClearColorImage(cmd, target.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &clear, 1, &range);
        transferWriteBarrier(cmd, target.image);
    }

    if (belowCopied) {
        VkBuffer buffer = VK_NULL_HANDLE;
        VkBufferImageCopy region{};
        if (!stageLayer(context_.frames(), frame.below, target.width, target.height,
                        isBgraFormat(target.format), buffer, region))
            return false;
        vkCmdCopyBufferToImage(cmd, buffer, target.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    }

    if (imageIsBase) {
        const uint32_t w = std::min(first->width, target.width);
        const uint32_t h = std::min(first->height, target.height);
        bool alsoSampled = false;
        for (size_t i = 1; i < frame.images.size(); ++i) {
            if (frame.images[i] && frame.images[i].image == first->image) {
                alsoSampled = true;
                break;
            }
        }
        // Where recordFrame left it: SHADER_READ_ONLY if also sampled, else as it came.
        const VkImageLayout layout =
            (first->view != VK_NULL_HANDLE && alsoSampled) ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : first->layout;
        if (layout != VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL || !alsoSampled) {
            ImageBarrier toSrc;
            toSrc.image = first->image;
            toSrc.oldLayout = layout;
            toSrc.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            toSrc.srcStages = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
            toSrc.srcAccess = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT |
                              VK_ACCESS_SHADER_WRITE_BIT;
            toSrc.dstStages = VK_PIPELINE_STAGE_TRANSFER_BIT;
            toSrc.dstAccess = VK_ACCESS_TRANSFER_READ_BIT;
            cmdImageBarrier(cmd, toSrc);
        }
        VkImageBlit blit{};
        blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        blit.srcOffsets[1] = {static_cast<int32_t>(w), static_cast<int32_t>(h), 1};
        blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        blit.dstOffsets[1] = {static_cast<int32_t>(w), static_cast<int32_t>(h), 1};
        vkCmdBlitImage(cmd, first->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                       target.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_NEAREST);
        if (layout != VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL) {
            ImageBarrier fromSrc;
            fromSrc.image = first->image;
            fromSrc.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            fromSrc.newLayout = layout;
            fromSrc.srcStages = VK_PIPELINE_STAGE_TRANSFER_BIT;
            fromSrc.dstStages = alsoSampled ? VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT
                                            : VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
            fromSrc.dstAccess = alsoSampled ? VK_ACCESS_SHADER_READ_BIT
                                            : (VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT);
            cmdImageBarrier(cmd, fromSrc);
        }
    }

    // Blended layers, in order: each image (but a base one), then the CPU
    // layer above it. Every copy and upload is recorded before the one pass
    // that draws them.
    std::vector<BlendDraw> draws;
    draws.reserve(frame.images.size() * 2 + 1);
    // (Its texture is the one after every image's above layer.)
    if (frame.below && !belowCopied &&
        !uploadLayerTexture(cmd, frame.below, frame.images.size(), target, draws.emplace_back()))
        return false;
    for (size_t i = 0; i < frame.images.size(); ++i) {
        const PresentImage& image = frame.images[i];
        if (image && !(i == 0 && imageIsBase)) {
            BlendDraw& draw = draws.emplace_back();
            const bool described = image.view != VK_NULL_HANDLE ? describeInPlace(image, target, draw)
                                                                 : copyImageTexture(cmd, image, i, target, draw);
            if (!described) return false;
        }
        if (image.above) {
            if (!uploadLayerTexture(cmd, image.above, i, target, draws.emplace_back())) return false;
        }
    }
    if (draws.empty()) return true;

    // Blending reads what the transfers above wrote.
    cmdTransitionImage(cmd, target.image, colorRange(), VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                       VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    targetLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    recordBlendDraws(cmd, target, draws);
    return true;
}

bool VulkanPresenter::presentToSwapchain(const PresentFrame& frame) {
    auto& frames = context_.frames();
    frames.ensureFrame();

    uint32_t imageIndex = 0;
    SwapchainResult acquired = swapchain_->acquire(imageIndex);
    if (acquired == SwapchainResult::Minimized) return true;
    if (acquired != SwapchainResult::Success && acquired != SwapchainResult::Suboptimal) return false;

    width_ = swapchain_->extent().width;
    height_ = swapchain_->extent().height;
    const Target target{swapchain_->image(imageIndex), swapchain_->imageView(imageIndex),
                        swapchain_->imageFormat(), width_, height_};

    // The acquire semaphore is waited on at the first stage that touches the
    // image; the layout transition is ordered after it through the same stages.
    constexpr VkPipelineStageFlags kAcquireStages =
        VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;

    VkCommandBuffer cmd = frames.beginCommands();
    if (cmd == VK_NULL_HANDLE) {
        // Consume the signalled acquire semaphore and force swapchain recreation
        // so neither the semaphore nor the acquired image is left dangling.
        const uint64_t t = context_.queue().submit(
            QueueSubmit{{}, {{swapchain_->acquireSemaphore(), kAcquireStages, 0}}, {}});
        swapchain_->abandonAcquire(t);
        return false;
    }
    VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
    const bool recorded = recordPresented(cmd, frame, target, kAcquireStages, layout);
    const uint32_t prevRbW = readbackW_, prevRbH = readbackH_;
    const bool prevRbBgra = readbackBgra_;
    const bool capture = recorded && capturePresents_ && swapchain_->readable() && recordReadback(cmd, target, layout);

    // Whatever the recording left the image in, it ends ready to present: a
    // failed recording is still submitted, to consume the acquire semaphore.
    cmdTransitionImage(cmd, target.image, colorRange(), layout, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);

    const uint64_t ticket = frames.submit(
        cmd, {{swapchain_->acquireSemaphore(), kAcquireStages, 0}},
        {{swapchain_->presentSemaphore(imageIndex), 0}});
    submittedTiming(ticket);
    submittedFlash(ticket);
    if (ticket == 0) {
        swapchain_->abandonAcquire(0);
        if (capture) {
            readbackW_ = prevRbW;
            readbackH_ = prevRbH;
            readbackBgra_ = prevRbBgra;
            readbackTicket_ = 0;
        }
        return false;
    }
    if (capture) readbackTicket_ = ticket;
    const SwapchainResult presented = swapchain_->present(imageIndex, ticket);
    return recorded && presented != SwapchainResult::Error;
}

bool VulkanPresenter::presentOffscreen(const PresentFrame& frame) {
    auto& frames = context_.frames();
    frames.ensureFrame();

    // The target is the frame the CPU layers make up; a frame of GPU images
    // alone covers them all.
    uint32_t w = frame.below ? frame.below.width : 0u;
    uint32_t h = frame.below ? frame.below.height : 0u;
    for (const PresentImage& image : frame.images) {
        if (!image.above) continue;
        w = std::max(w, image.above.width);
        h = std::max(h, image.above.height);
    }
    if (frame.width > 0 && frame.height > 0) {
        w = frame.width;
        h = frame.height;
    } else if (w == 0 || h == 0) {
        for (const PresentImage& image : frame.images) {
            if (!image) continue;
            w = std::max(w, static_cast<uint32_t>(std::ceil(std::max(0.0f, image.dstX + image.dstW))));
            h = std::max(h, static_cast<uint32_t>(std::ceil(std::max(0.0f, image.dstY + image.dstH))));
        }
    }
    if (w == 0 || h == 0) return false;
    constexpr VkImageUsageFlags kUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                         VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    readbackTicket_ = 0;
    const VkFormat format = hdr_ ? VK_FORMAT_R16G16B16A16_SFLOAT : VK_FORMAT_R8G8B8A8_UNORM;
    if (!ensureImage(offscreen_, w, h, format, kUsage)) return false;
    width_ = w;
    height_ = h;
    const Target target{offscreen_.image, offscreen_.view, offscreen_.format, w, h, hdr_};

    VkCommandBuffer cmd = frames.beginCommands();
    if (cmd == VK_NULL_HANDLE) return false;
    // The previous present's readback read this image: the copy (TRANSFER),
    // the video conversion (COMPUTE), or the HDR target's carry to sRGB
    // (FRAGMENT).
    VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
    const bool video = std::exchange(videoNext_, false) && !videoFailed_ && w % (hdr_ ? 2 : 4) == 0 && h % 2 == 0;
    bool recorded = recordPresented(cmd, frame, target,
                                VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
                                    VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                                layout);
    if (recorded) {
        if (video && ensureVideoPipelines()) recorded = recordVideoReadback(cmd, target, layout);
        else if (hdr_) recorded = recordSdrReadback(cmd, target, layout);
        else recorded = recordReadback(cmd, target, layout);
    }

    const uint64_t ticket = frames.submit(cmd);
    submittedTiming(ticket);
    submittedFlash(ticket);
    if (ticket == 0 || !recorded) return false;
    readbackTicket_ = ticket;
    return true;
}

// Copy the recorded frame into the readback buffer, in the same command
// buffer; `layout` (the target's, as recording left it) becomes TRANSFER_SRC.
bool VulkanPresenter::recordReadback(VkCommandBuffer cmd, const Target& target, VkImageLayout& layout) {
    const VkDeviceSize bytes = static_cast<VkDeviceSize>(target.width) * target.height * 4;
    if (!ensureReadbackBuffer(bytes)) return false;
    cmdTransitionImage(cmd, target.image, colorRange(), layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    layout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;

    // One readback buffer serves every present, and the previous frame's copy
    // (or NV12 conversion) into it may still be in flight (frames in flight):
    // order this copy after every write of either submitted before it.
    VkBufferMemoryBarrier afterPrevious{};
    afterPrevious.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
    afterPrevious.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    afterPrevious.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    afterPrevious.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    afterPrevious.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    afterPrevious.buffer = readbackBuffer_;
    afterPrevious.size = bytes;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
                         0, nullptr, 1, &afterPrevious, 0, nullptr);

    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {target.width, target.height, 1};
    vkCmdCopyImageToBuffer(cmd, target.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readbackBuffer_, 1, &region);

    VkBufferMemoryBarrier toHost{};
    toHost.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
    toHost.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    toHost.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    toHost.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    toHost.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    toHost.buffer = readbackBuffer_;
    toHost.size = bytes;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0,
                         0, nullptr, 1, &toHost, 0, nullptr);
    readbackW_ = target.width;
    readbackH_ = target.height;
    readbackBgra_ = isBgraFormat(target.format);
    readbackFormat_ = ReadbackFormat::Rgba;
    return true;
}

namespace {
struct Nv12Push {
    int32_t width, height, wordsPerRow, pad;
};
}  // namespace

bool VulkanPresenter::ensureVideoPipelines() {
    if (nv12Pipeline_ != VK_NULL_HANDLE && p010Pipeline_ != VK_NULL_HANDLE) return true;
    if (videoFailed_) return false;
    videoFailed_ = true;  // until they are made
    VkDevice dev = context_.device();
    std::string log;
    const KernelShader shaders[2] = {
        renderKernelShader(RenderKernelSource::RgbaToNv12, "rgba_to_nv12_comp", &log),
        renderKernelShader(RenderKernelSource::RgbaToNv12, "pq_to_p010_comp", &log)};
    if (!shaders[0] || !shaders[1]) {
        LOG_WARN("VulkanPresenter: the video readback shaders do not compile: %s", log.c_str());
        return false;
    }
    VkSamplerCreateInfo si{};
    si.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    si.magFilter = VK_FILTER_NEAREST;
    si.minFilter = VK_FILTER_NEAREST;
    si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    videoSampler_ = context_.sampler(si);
    if (videoSampler_ == VK_NULL_HANDLE) return false;

    VkDescriptorSetLayoutBinding bindings[2]{};
    for (uint32_t i = 0; i < 2; ++i) {
        bindings[i].binding = i;
        bindings[i].descriptorCount = 1;
        bindings[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
        bindings[i].descriptorType = i == 0 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    }
    VkDescriptorSetLayoutCreateInfo li{};
    li.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    li.bindingCount = 2;
    li.pBindings = bindings;
    if (videoSetLayout_ == VK_NULL_HANDLE &&
        vkCreateDescriptorSetLayout(dev, &li, nullptr, &videoSetLayout_) != VK_SUCCESS) {
        videoSetLayout_ = VK_NULL_HANDLE;
        return false;
    }
    VkPushConstantRange pcr{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(Nv12Push)};
    VkPipelineLayoutCreateInfo pli{};
    pli.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    pli.setLayoutCount = 1;
    pli.pSetLayouts = &videoSetLayout_;
    pli.pushConstantRangeCount = 1;
    pli.pPushConstantRanges = &pcr;
    if (videoPipelineLayout_ == VK_NULL_HANDLE &&
        vkCreatePipelineLayout(dev, &pli, nullptr, &videoPipelineLayout_) != VK_SUCCESS) {
        videoPipelineLayout_ = VK_NULL_HANDLE;
        return false;
    }
    VkPipeline* pipelines[2] = {&nv12Pipeline_, &p010Pipeline_};
    for (int i = 0; i < 2; ++i) {
        if (*pipelines[i] != VK_NULL_HANDLE) continue;
        VkShaderModuleCreateInfo mi{};
        mi.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
        mi.codeSize = shaders[i].spirv.size() * sizeof(uint32_t);
        mi.pCode = shaders[i].spirv.data();
        VkShaderModule module = VK_NULL_HANDLE;
        if (vkCreateShaderModule(dev, &mi, nullptr, &module) != VK_SUCCESS) return false;
        VkComputePipelineCreateInfo ci{};
        ci.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
        ci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        ci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        ci.stage.module = module;
        ci.stage.pName = shaders[i].entry.c_str();
        ci.layout = videoPipelineLayout_;
        const VkResult made =
            vkCreateComputePipelines(dev, context_.pipelineCache(), 1, &ci, nullptr, pipelines[i]);
        vkDestroyShaderModule(dev, module, nullptr);
        if (made != VK_SUCCESS) {
            LOG_WARN("VulkanPresenter: creating the video readback pipelines failed");
            *pipelines[i] = VK_NULL_HANDLE;
            return false;
        }
    }
    videoFailed_ = false;
    return true;
}

void VulkanPresenter::destroyVideoPipelines() {
    VkDevice dev = context_.device();
    for (VkPipeline* p : {&nv12Pipeline_, &p010Pipeline_}) {
        if (*p != VK_NULL_HANDLE) vkDestroyPipeline(dev, *p, nullptr);
        *p = VK_NULL_HANDLE;
    }
    if (videoPipelineLayout_ != VK_NULL_HANDLE) vkDestroyPipelineLayout(dev, videoPipelineLayout_, nullptr);
    if (videoSetLayout_ != VK_NULL_HANDLE) vkDestroyDescriptorSetLayout(dev, videoSetLayout_, nullptr);
    videoPipelineLayout_ = VK_NULL_HANDLE;
    videoSetLayout_ = VK_NULL_HANDLE;
    videoSampler_ = VK_NULL_HANDLE;
}

// The frame converted to NV12 (an SDR target) or P010 (an HDR one) by a
// compute pass writing the readback buffer itself; `layout` becomes
// SHADER_READ_ONLY.
bool VulkanPresenter::recordVideoReadback(VkCommandBuffer cmd, const Target& target, VkImageLayout& layout) {
    const bool p010 = target.pq;
    // NV12 is 1.5 bytes a pixel, P010 3.
    const VkDeviceSize pixels = static_cast<VkDeviceSize>(target.width) * target.height;
    const VkDeviceSize bytes = p010 ? pixels * 3 : pixels * 3 / 2;
    if (!ensureReadbackBuffer(bytes)) return false;
    VkDescriptorSet set = context_.frames().allocDescriptorSet(videoSetLayout_);
    if (set == VK_NULL_HANDLE) return false;
    cmdTransitionImage(cmd, target.image, colorRange(), layout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

    VkDescriptorImageInfo image{videoSampler_, target.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkDescriptorBufferInfo buf{readbackBuffer_, 0, bytes};
    VkWriteDescriptorSet writes[2]{};
    for (uint32_t i = 0; i < 2; ++i) {
        writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[i].dstSet = set;
        writes[i].dstBinding = i;
        writes[i].descriptorCount = 1;
    }
    writes[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    writes[0].pImageInfo = &image;
    writes[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    writes[1].pBufferInfo = &buf;
    updateDescriptorSetsChecked(context_.device(), 2, writes);

    // Any earlier write into this buffer (a copy or conversion still in flight).
    cmdBufferBarrier(cmd, readbackBuffer_, 0, bytes, VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                     VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                     VK_ACCESS_SHADER_WRITE_BIT);
    // NV12: a 4 x 2 block an invocation (a word of 8-bit Y a row); P010:
    // 2 x 2 (a word of 16-bit Y a row).
    const uint32_t blockW = p010 ? 2 : 4;
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, p010 ? p010Pipeline_ : nv12Pipeline_);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, videoPipelineLayout_, 0, 1, &set, 0, nullptr);
    const Nv12Push pc{static_cast<int32_t>(target.width), static_cast<int32_t>(target.height),
                      static_cast<int32_t>(target.width / blockW), 0};
    vkCmdPushConstants(cmd, videoPipelineLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
    vkCmdDispatch(cmd, (target.width / blockW + 15) / 16, (target.height / 2 + 15) / 16, 1);
    cmdBufferBarrier(cmd, readbackBuffer_, 0, bytes, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                     VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
    readbackW_ = target.width;
    readbackH_ = target.height;
    readbackBgra_ = false;
    readbackFormat_ = p010 ? ReadbackFormat::P010 : ReadbackFormat::Nv12;
    return true;
}

// The HDR target carried to sRGB (present.bk, transfer 2) into sdrOffscreen_
// and that copied out: what an RGBA readback of an HDR frame reads.
bool VulkanPresenter::recordSdrReadback(VkCommandBuffer cmd, const Target& target, VkImageLayout& layout) {
    constexpr VkImageUsageFlags kUsage =
        VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    if (!ensureImage(sdrOffscreen_, target.width, target.height, VK_FORMAT_R8G8B8A8_UNORM, kUsage)) return false;
    const Target sdr{sdrOffscreen_.image, sdrOffscreen_.view, sdrOffscreen_.format, target.width, target.height};
    cmdTransitionImage(cmd, target.image, colorRange(), layout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    // (The previous frame's copy out of it was a transfer read.)
    ImageBarrier toDraw;
    toDraw.image = sdr.image;
    toDraw.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    toDraw.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    toDraw.srcStages = VK_PIPELINE_STAGE_TRANSFER_BIT;
    toDraw.dstStages = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    toDraw.dstAccess = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    cmdImageBarrier(cmd, toDraw);
    std::vector<BlendDraw> draws(1);
    if (!describeTexture(target.view, blendSampler_, draws[0])) return false;
    draws[0].dst = {0.0f, 0.0f, static_cast<float>(target.width), static_cast<float>(target.height), 0.0f, 1.0f};
    draws[0].scissor = {{0, 0}, {target.width, target.height}};
    draws[0].transfer = transferOnto(true, sdr);
    recordBlendDraws(cmd, sdr, draws, /*clear=*/true);
    VkImageLayout sdrLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    return recordReadback(cmd, sdr, sdrLayout);
}

bool VulkanPresenter::readbackPixels(std::vector<uint8_t>& outPixels, uint32_t& outWidth, uint32_t& outHeight) {
    if (readbackTicket_ == 0 || !readbackMapped_ || readbackFormat_ != ReadbackFormat::Rgba) return false;
    if (!context_.queue().wait(readbackTicket_)) return false;
    const size_t rowBytes = static_cast<size_t>(readbackW_) * 4;
    outPixels.resize(rowBytes * readbackH_);
    copyPixels32(outPixels.data(), rowBytes, readbackMapped_, rowBytes, readbackW_, readbackH_, readbackBgra_);
    outWidth = readbackW_;
    outHeight = readbackH_;
    return true;
}

uint64_t VulkanPresenter::holdReadback() {
    if (readbackTicket_ == 0 || !readbackMapped_) return 0;
    HeldReadback held;
    held.buf = {readbackBuffer_, readbackMemory_, readbackOffset_, readbackAllocId_, readbackMapped_, readbackSize_};
    held.ticket = readbackTicket_;
    held.w = readbackW_;
    held.h = readbackH_;
    held.bgra = readbackBgra_;
    held.format = readbackFormat_;
    const uint64_t id = nextHeldReadback_++;
    heldReadbacks_.emplace_back(id, held);
    // The next present copies into another buffer (a spare, else a new one).
    readbackBuffer_ = VK_NULL_HANDLE;
    readbackMemory_ = VK_NULL_HANDLE;
    readbackOffset_ = 0;
    readbackAllocId_ = 0;
    readbackMapped_ = nullptr;
    readbackSize_ = 0;
    readbackTicket_ = 0;
    return id;
}

bool VulkanPresenter::takeHeldReadback(uint64_t id, std::vector<uint8_t>& outPixels, uint32_t& outWidth,
                                       uint32_t& outHeight, ReadbackFormat* format) {
    auto it = std::find_if(heldReadbacks_.begin(), heldReadbacks_.end(), [&](const auto& e) { return e.first == id; });
    if (it == heldReadbacks_.end()) return false;
    const HeldReadback held = it->second;
    heldReadbacks_.erase(it);
    const bool done = context_.queue().wait(held.ticket);
    if (format) *format = held.format;
    constexpr size_t kMaxSpareReadbacks = 4;
    auto recycleReadback = [&](const ReadbackBuffer& b) {
        if (spareReadbacks_.size() < kMaxSpareReadbacks) {
            spareReadbacks_.push_back(b);
        } else {
            VulkanContext* ctx = &context_;
            const VkBuffer buf = b.buffer;
            const uint64_t alloc = b.allocId;
            context_.frames().defer([ctx, buf, alloc]() { ctx->destroyBuffer(buf, alloc); });
        }
    };
    if (done && held.format != ReadbackFormat::Rgba) {
        // (The caller's vector keeps its capacity: no page faults a frame.)
        // NV12 is 1.5 bytes a pixel, P010 3.
        const size_t pixels = static_cast<size_t>(held.w) * held.h;
        const size_t bytes = held.format == ReadbackFormat::P010 ? pixels * 3 : pixels * 3 / 2;
        outPixels.resize(bytes);
        std::memcpy(outPixels.data(), held.buf.mapped, bytes);
        outWidth = held.w;
        outHeight = held.h;
        recycleReadback(held.buf);
    } else if (done) {
        const size_t rowBytes = static_cast<size_t>(held.w) * 4;
        outPixels.resize(rowBytes * held.h);
        copyPixels32(outPixels.data(), rowBytes, held.buf.mapped, rowBytes, held.w, held.h, held.bgra);
        outWidth = held.w;
        outHeight = held.h;
        recycleReadback(held.buf);
    } else {
        // (Not known to be finished with: retired once the frame ring is.)
        VulkanContext* ctx = &context_;
        const VkBuffer buf = held.buf.buffer;
        const uint64_t alloc = held.buf.allocId;
        context_.frames().defer([ctx, buf, alloc]() { ctx->destroyBuffer(buf, alloc); });
    }
    return done;
}

void VulkanPresenter::dropHeldReadback(uint64_t id) {
    auto it = std::find_if(heldReadbacks_.begin(), heldReadbacks_.end(), [&](const auto& e) { return e.first == id; });
    if (it == heldReadbacks_.end()) return;
    VulkanContext* ctx = &context_;
    const VkBuffer buf = it->second.buf.buffer;
    const uint64_t alloc = it->second.buf.allocId;
    heldReadbacks_.erase(it);
    context_.frames().defer([ctx, buf, alloc]() { ctx->destroyBuffer(buf, alloc); });
}

bool VulkanPresenter::presentSurface(SkSurface* surface) {
    PresentFrame frame;
    frame.below = surfaceLayer(surface);
    return present(frame);
}

bool VulkanPresenter::presentPixels(const void* pixels, uint32_t width, uint32_t height,
                                    uint32_t stride, bool isBgra) {
    PresentFrame frame;
    frame.below = PresentPixels{pixels, width, height, stride, isBgra};
    return present(frame);
}

bool VulkanPresenter::presentImage(VkImage image, uint32_t width, uint32_t height,
                                   VkImageLayout currentLayout, SkSurface* overlaySurface) {
    PresentFrame frame;
    PresentImage& layer = frame.images.emplace_back(PresentImage::at1to1(image, currentLayout, width, height));
    if (overlaySurface) layer.above = surfaceLayer(overlaySurface);
    return present(frame);
}

} // namespace bro::render
