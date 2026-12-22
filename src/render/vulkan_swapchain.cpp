#include "render/vulkan_swapchain.h"
#include "render/vulkan_context.h"
#include "platform/window.h"
#include "util/log.h"
#include "util/time.h"

#include <algorithm>
#include <limits>

namespace bro::render {

namespace {

// Enough acquire semaphores that, with frames in flight bounding how far the
// CPU runs ahead, picking the next one never has to wait in practice.
constexpr size_t kAcquireSemaphores = VulkanFrames::kFramesInFlight + 2;

VkSemaphore createBinarySemaphore(VkDevice device) {
    VkSemaphoreCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    VkSemaphore sem = VK_NULL_HANDLE;
    if (vkCreateSemaphore(device, &info, nullptr, &sem) != VK_SUCCESS) return VK_NULL_HANDLE;
    return sem;
}

} // namespace

// Opaque windows take OPAQUE (or whatever a surface without it offers);
// transparent ones take PRE_MULTIPLIED, the frames being premultiplied end
// to end, else INHERIT, where the window system's own alpha setup (an ARGB
// X11 visual) decides and premultiplied is what those compositors assume.
// POST_MULTIPLIED would show premultiplied frames darkened at their edges.
VkCompositeAlphaFlagBitsKHR VulkanSwapchain::chooseCompositeAlpha(VkCompositeAlphaFlagsKHR supported,
                                                                  bool transparent) {
    if (transparent) {
        for (VkCompositeAlphaFlagBitsKHR a : {VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR,
                                              VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR}) {
            if (supported & a) return a;
        }
    }
    if (supported & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR) return VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    for (VkCompositeAlphaFlagBitsKHR a : {VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR,
                                          VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR,
                                          VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR}) {
        if (supported & a) return a;
    }
    return VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
}

VulkanSwapchain::VulkanSwapchain(VulkanContext& context, platform::Window* window, bool vsync)
    : context_(context), window_(window), wantVsync_(vsync), vsync_(vsync)
{
}

VulkanSwapchain::~VulkanSwapchain() {
    cleanup();
}

bool VulkanSwapchain::init() {
    if (!createSurface()) {
        LOG_ERROR("VulkanSwapchain: Failed to create window surface");
        return false;
    }
    if (!context_.canPresentTo(surface_)) {
        LOG_ERROR("VulkanSwapchain: the device's present queue family cannot present to this window");
        cleanup();
        return false;
    }

    acquireSlots_.resize(kAcquireSemaphores);
    for (auto& slot : acquireSlots_) {
        slot.semaphore = createBinarySemaphore(context_.device());
        if (slot.semaphore == VK_NULL_HANDLE) {
            LOG_ERROR("VulkanSwapchain: Failed to create acquire semaphores");
            cleanup();
            return false;
        }
    }

    if (!recreate()) {
        LOG_ERROR("VulkanSwapchain: Failed to create swapchain");
        cleanup();
        return false;
    }

    LOG_INFO("VulkanSwapchain: Initialized (%ux%u, format %d, %zu images, vsync=%s)",
             extent_.width, extent_.height, imageFormat_, images_.size(), vsync_ ? "on" : "off");
    return true;
}

// Hand the current swapchain's views and present semaphores to the frame ring
// to destroy once the GPU has finished the frames that used them; the
// swapchain itself goes the same way (recreate() passes it as oldSwapchain
// first). The frame ring's ticket covers the submissions, not the presents:
// a present semaphore is waited on by vkQueuePresentKHR, and with no present
// fence (VK_EXT_swapchain_maintenance1, not used) nothing says when that wait
// is done but the present queue going idle. So retiring waits for it, once
// per resize or recreate, never per frame.
void VulkanSwapchain::RetiredSwapchainObjects::destroy() {
    if (device == VK_NULL_HANDLE) return;
    for (VkImageView v : views) vkDestroyImageView(device, v, nullptr);
    for (VkSemaphore s : sems) vkDestroySemaphore(device, s, nullptr);
    if (swapchain != VK_NULL_HANDLE) vkDestroySwapchainKHR(device, swapchain, nullptr);
    views.clear();
    sems.clear();
    swapchain = VK_NULL_HANDLE;
}

void VulkanSwapchain::retireSwapchainObjects() {
    VkDevice device = context_.device();
    auto retired = std::make_shared<RetiredSwapchainObjects>();
    retired->device = device;
    retired->views = std::move(imageViews_);
    retired->sems = std::move(presentSemaphores_);
    retired->swapchain = swapchain_;
    imageViews_.clear();
    presentSemaphores_.clear();
    images_.clear();
    swapchain_ = VK_NULL_HANDLE;
    pendingPresents_.clear();
    if (!retired->sems.empty() && device != VK_NULL_HANDLE) {
        context_.queue().waitPresentIdle();
    }
    retiredSwapchains_.erase(
        std::remove_if(retiredSwapchains_.begin(), retiredSwapchains_.end(),
                       [](const std::weak_ptr<RetiredSwapchainObjects>& w) { return w.expired(); }),
        retiredSwapchains_.end());
    retiredSwapchains_.push_back(retired);
    context_.frames().defer([retired = std::move(retired)]() { retired->destroy(); });
}

void VulkanSwapchain::cleanup() {
    VkDevice device = context_.device();
    if (device != VK_NULL_HANDLE) {
        context_.queue().drain();
        context_.queue().waitPresentIdle();
        context_.queue().waitIdle();
        context_.queue().drain();
        // Flush any previously retired swapchains BEFORE vkDestroySurfaceKHR below
        // (VUID-vkDestroySurfaceKHR-surface-01266), even if VulkanFrames has an
        // active frame in use or serial_ == 0 where reclaimCompleted() keeps pending_.
        context_.frames().reclaimCompleted(/*wait=*/true);
        for (auto& weak : retiredSwapchains_) {
            if (auto retired = weak.lock()) retired->destroy();
        }
        retiredSwapchains_.clear();
        for (VkImageView v : imageViews_) vkDestroyImageView(device, v, nullptr);
        for (VkSemaphore s : presentSemaphores_) vkDestroySemaphore(device, s, nullptr);
        for (auto& slot : acquireSlots_)
            if (slot.semaphore != VK_NULL_HANDLE) vkDestroySemaphore(device, slot.semaphore, nullptr);
        if (swapchain_ != VK_NULL_HANDLE) vkDestroySwapchainKHR(device, swapchain_, nullptr);
    }
    imageViews_.clear();
    presentSemaphores_.clear();
    acquireSlots_.clear();
    images_.clear();
    swapchain_ = VK_NULL_HANDLE;

    if (surface_ != VK_NULL_HANDLE && context_.instance() != VK_NULL_HANDLE) {
        vkDestroySurfaceKHR(context_.instance(), surface_, nullptr);
        surface_ = VK_NULL_HANDLE;
    }
}

bool VulkanSwapchain::createSurface() {
    if (!window_ || context_.instance() == VK_NULL_HANDLE) return false;
    return window_->createVulkanSurface(context_.instance(), &surface_);
}

bool VulkanSwapchain::windowPixelSize(uint32_t& w, uint32_t& h) const {
    int pw = 0, ph = 0;
    window_->getSizeInPixels(pw, ph);
    // A hidden or minimized window shows nothing; presenting to it can block.
    const bool unseen = window_->isMinimized() || window_->isHidden();
    w = static_cast<uint32_t>(std::max(pw, 0));
    h = static_cast<uint32_t>(std::max(ph, 0));
    return !unseen && w > 0 && h > 0;
}

SwapchainSupportDetails VulkanSwapchain::querySwapchainSupport(VkPhysicalDevice device, VkSurfaceKHR surface) {
    SwapchainSupportDetails details;
    vkGetPhysicalDeviceSurfaceCapabilitiesKHR(device, surface, &details.capabilities);

    uint32_t formatCount = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(device, surface, &formatCount, nullptr);
    if (formatCount != 0) {
        details.formats.resize(formatCount);
        vkGetPhysicalDeviceSurfaceFormatsKHR(device, surface, &formatCount, details.formats.data());
    }

    uint32_t presentModeCount = 0;
    vkGetPhysicalDeviceSurfacePresentModesKHR(device, surface, &presentModeCount, nullptr);
    if (presentModeCount != 0) {
        details.presentModes.resize(presentModeCount);
        vkGetPhysicalDeviceSurfacePresentModesKHR(device, surface, &presentModeCount, details.presentModes.data());
    }

    return details;
}

VkSurfaceFormatKHR VulkanSwapchain::chooseSwapSurfaceFormat(const std::vector<VkSurfaceFormatKHR>& availableFormats) {
    // UNORM, not SRGB: the frames bro presents are already sRGB-encoded.
    for (const auto& availableFormat : availableFormats) {
        if ((availableFormat.format == VK_FORMAT_B8G8R8A8_UNORM ||
             availableFormat.format == VK_FORMAT_R8G8B8A8_UNORM) &&
            availableFormat.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
            return availableFormat;
        }
    }
    return availableFormats[0];
}

VkPresentModeKHR VulkanSwapchain::chooseSwapPresentMode(const std::vector<VkPresentModeKHR>& availablePresentModes) {
    if (!wantVsync_) {
        for (const auto& mode : availablePresentModes) {
            if (mode == VK_PRESENT_MODE_MAILBOX_KHR) return mode;
        }
        for (const auto& mode : availablePresentModes) {
            if (mode == VK_PRESENT_MODE_IMMEDIATE_KHR) return mode;
        }
        return VK_PRESENT_MODE_FIFO_KHR;
    }
    // A window that paces its own frames (Wayland frame callbacks) only
    // presents when the compositor wants a frame: MAILBOX then adds no wait,
    // where FIFO would hold a frame begun early for input until the
    // compositor's next one.
    if (window_ && window_->pacesPresents()) {
        for (const auto& mode : availablePresentModes) {
            if (mode == VK_PRESENT_MODE_MAILBOX_KHR) return mode;
        }
    }
    // Vsync is adaptive where the surface offers it: a frame that misses the
    // interval presents at once (and may tear) rather than waiting a whole
    // extra one. FIFO, the strict form, is the one every surface has.
    for (const auto& mode : availablePresentModes) {
        if (mode == VK_PRESENT_MODE_FIFO_RELAXED_KHR) return mode;
    }
    return VK_PRESENT_MODE_FIFO_KHR;
}

VkExtent2D VulkanSwapchain::chooseSwapExtent(const VkSurfaceCapabilitiesKHR& capabilities, uint32_t width, uint32_t height) {
    if (capabilities.currentExtent.width != std::numeric_limits<uint32_t>::max()) {
        return capabilities.currentExtent;
    }

    VkExtent2D actualExtent = {width, height};
    actualExtent.width = std::clamp(actualExtent.width,
                                    capabilities.minImageExtent.width,
                                    capabilities.maxImageExtent.width);
    actualExtent.height = std::clamp(actualExtent.height,
                                     capabilities.minImageExtent.height,
                                     capabilities.maxImageExtent.height);
    return actualExtent;
}

bool VulkanSwapchain::recreate() {
    uint32_t winW = 0, winH = 0;
    windowPixelSize(winW, winH);

    SwapchainSupportDetails support = querySwapchainSupport(context_.physicalDevice(), surface_);
    if (support.formats.empty()) {
        LOG_ERROR("VulkanSwapchain: the surface reports no formats");
        return false;
    }
    const VkSurfaceCapabilitiesKHR& caps = support.capabilities;
    VkExtent2D extent = chooseSwapExtent(caps, winW, winH);
    if (extent.width == 0 || extent.height == 0) return false;  // minimized: try again later
    if (!(caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT)) {
        LOG_ERROR("VulkanSwapchain: the surface does not support TRANSFER_DST swapchain images");
        return false;
    }

    VkSurfaceFormatKHR surfaceFormat = chooseSwapSurfaceFormat(support.formats);
    VkPresentModeKHR presentMode = chooseSwapPresentMode(support.presentModes);

    uint32_t imageCount = caps.minImageCount + 1;
    if (caps.maxImageCount > 0 && imageCount > caps.maxImageCount) imageCount = caps.maxImageCount;

    const bool wantAlpha = window_ && window_->isTransparent();
    const VkCompositeAlphaFlagBitsKHR compositeAlpha = chooseCompositeAlpha(caps.supportedCompositeAlpha, wantAlpha);
    if (wantAlpha && swapchain_ == VK_NULL_HANDLE) {
        if (compositesWithAlpha(compositeAlpha))
            LOG_INFO("VulkanSwapchain: transparent window, composite alpha %s",
                     compositeAlpha == VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR ? "premultiplied" : "inherited");
        else
            LOG_WARN("VulkanSwapchain: transparent window, but the surface offers no premultiplied "
                     "composite alpha (supported 0x%x): it presents opaque",
                     static_cast<unsigned>(caps.supportedCompositeAlpha));
    }

    VkSwapchainCreateInfoKHR createInfo{};
    createInfo.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
    createInfo.surface = surface_;
    createInfo.minImageCount = imageCount;
    createInfo.imageFormat = surfaceFormat.format;
    createInfo.imageColorSpace = surfaceFormat.colorSpace;
    createInfo.imageExtent = extent;
    createInfo.imageArrayLayers = 1;
    createInfo.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    // Readable where the surface allows it, so a presented frame can be
    // captured (VulkanPresenter::setCapturePresents).
    if (caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT)
        createInfo.imageUsage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;

    const auto& indices = context_.queueFamilies();
    uint32_t queueFamilyIndices[] = {
        static_cast<uint32_t>(indices.graphicsFamily),
        static_cast<uint32_t>(indices.presentFamily)
    };
    if (indices.graphicsFamily != indices.presentFamily) {
        createInfo.imageSharingMode = VK_SHARING_MODE_CONCURRENT;
        createInfo.queueFamilyIndexCount = 2;
        createInfo.pQueueFamilyIndices = queueFamilyIndices;
    } else {
        createInfo.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    }

    createInfo.preTransform = caps.currentTransform;
    createInfo.compositeAlpha = compositeAlpha;
    createInfo.presentMode = presentMode;
    createInfo.clipped = VK_TRUE;
    createInfo.oldSwapchain = swapchain_;

    VkDevice device = context_.device();
    VkSwapchainKHR newSwapchain = VK_NULL_HANDLE;
    VkResult res = vkCreateSwapchainKHR(device, &createInfo, nullptr, &newSwapchain);
    if (res != VK_SUCCESS) {
        LOG_ERROR("VulkanSwapchain: vkCreateSwapchainKHR failed (%d)", res);
        return false;
    }
    if (swapchain_ != VK_NULL_HANDLE) retireSwapchainObjects();

    uint32_t actualImageCount = 0;
    vkGetSwapchainImagesKHR(device, newSwapchain, &actualImageCount, nullptr);
    std::vector<VkImage> newImages(actualImageCount);
    if (actualImageCount == 0 ||
        vkGetSwapchainImagesKHR(device, newSwapchain, &actualImageCount, newImages.data()) != VK_SUCCESS) {
        LOG_ERROR("VulkanSwapchain: Failed querying swapchain images");
        vkDestroySwapchainKHR(device, newSwapchain, nullptr);
        needsRecreate_ = true;
        return false;
    }

    std::vector<VkImageView> newViews(newImages.size(), VK_NULL_HANDLE);
    std::vector<VkSemaphore> newSemaphores(newImages.size(), VK_NULL_HANDLE);
    auto destroyPartial = [&] {
        for (VkImageView v : newViews) {
            if (v != VK_NULL_HANDLE) vkDestroyImageView(device, v, nullptr);
        }
        for (VkSemaphore s : newSemaphores) {
            if (s != VK_NULL_HANDLE) vkDestroySemaphore(device, s, nullptr);
        }
        vkDestroySwapchainKHR(device, newSwapchain, nullptr);
        needsRecreate_ = true;
    };
    for (size_t i = 0; i < newImages.size(); ++i) {
        VkImageViewCreateInfo viewInfo{};
        viewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        viewInfo.image = newImages[i];
        viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
        viewInfo.format = surfaceFormat.format;
        viewInfo.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        if (vkCreateImageView(device, &viewInfo, nullptr, &newViews[i]) != VK_SUCCESS) {
            LOG_ERROR("VulkanSwapchain: Failed to create swapchain image views");
            destroyPartial();
            return false;
        }
        newSemaphores[i] = createBinarySemaphore(device);
        if (newSemaphores[i] == VK_NULL_HANDLE) {
            LOG_ERROR("VulkanSwapchain: Failed to create present semaphores");
            destroyPartial();
            return false;
        }
    }

    swapchain_ = newSwapchain;
    images_ = std::move(newImages);
    imageViews_ = std::move(newViews);
    presentSemaphores_ = std::move(newSemaphores);
    imageFormat_ = surfaceFormat.format;
    readable_ = (createInfo.imageUsage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) != 0;
    presentMode_ = presentMode;
    compositeAlpha_ = compositeAlpha;
    extent_ = extent;
    vsync_ = wantVsync_;
    needsRecreate_ = false;
    return true;
}

SwapchainResult VulkanSwapchain::acquire(uint32_t& outImageIndex) {
    // The swapchain is the host's again once the last present on it is made
    // (presents run on the queue's thread).
    context_.queue().waitPresented();
    pollCompletedPresents();
    if (presentStale_.exchange(false, std::memory_order_relaxed)) needsRecreate_ = true;
    uint32_t winW = 0, winH = 0;
    if (!windowPixelSize(winW, winH)) return SwapchainResult::Minimized;
    if (swapchain_ == VK_NULL_HANDLE || needsRecreate_ || vsync_ != wantVsync_ ||
        winW != extent_.width || winH != extent_.height) {
        if (!recreate()) {
            // A zero extent from the surface is a minimize race, not an error.
            return swapchain_ == VK_NULL_HANDLE ? SwapchainResult::Error : SwapchainResult::Minimized;
        }
    }

    for (int attempt = 0; attempt < 2; ++attempt) {
        acquireCursor_ = (acquireCursor_ + 1) % acquireSlots_.size();
        AcquireSlot& slot = acquireSlots_[acquireCursor_];
        context_.queue().wait(slot.ticket);
        context_.queue().waitSubmitted(slot.ticket);

        // Bounded: a window system that stops answering (a Wayland compositor
        // that went away under the window) would otherwise hold the frame
        // loop in here for good, deaf to input, quit and SIGTERM alike.
        VkResult result = vkAcquireNextImageKHR(context_.device(), swapchain_, kAcquireTimeoutNs,
                                                slot.semaphore, VK_NULL_HANDLE, &outImageIndex);
        if (result == VK_SUCCESS) {
            acquireTimeouts_ = 0;
            return SwapchainResult::Success;
        }
        if (result == VK_TIMEOUT || result == VK_NOT_READY) {
            // The semaphore was not signalled and is not pending: the slot is
            // reusable. Nothing to present this frame; the loop goes on.
            if (acquireTimeouts_++ == 0)
                LOG_WARN("VulkanSwapchain: no image within %llu ms; skipping frames until one is free",
                         static_cast<unsigned long long>(kAcquireTimeoutNs / 1000000));
            return SwapchainResult::Minimized;
        }
        if (result == VK_SUBOPTIMAL_KHR) {
            needsRecreate_ = true;  // usable now; rebuilt at the next acquire
            return SwapchainResult::Suboptimal;
        }
        if (result != VK_ERROR_OUT_OF_DATE_KHR) {
            LOG_ERROR("VulkanSwapchain: vkAcquireNextImageKHR returned %d", result);
            return SwapchainResult::Error;
        }
        needsRecreate_ = true;
        if (!recreate()) {
            return swapchain_ == VK_NULL_HANDLE ? SwapchainResult::Error : SwapchainResult::Minimized;
        }
    }
    return SwapchainResult::OutOfDate;
}

SwapchainResult VulkanSwapchain::present(uint32_t imageIndex, uint64_t ticket) {
    acquireSlots_[acquireCursor_].ticket = ticket;

    VkPresentInfoKHR presentInfo{};
    presentInfo.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
    presentInfo.waitSemaphoreCount = 1;
    presentInfo.pWaitSemaphores = &presentSemaphores_[imageIndex];
    presentInfo.swapchainCount = 1;
    presentInfo.pSwapchains = &swapchain_;
    presentInfo.pImageIndices = &imageIndex;

#ifdef VK_KHR_PRESENT_ID_EXTENSION_NAME
    uint64_t pid = 0;
    VkPresentIdKHR presentIdInfo{};
    const bool trackPresentId = context_.presentWaitSupported() && (!window_ || !window_->reportsPresentation());
    if (trackPresentId) {
        pid = nextPresentId_++;
        presentIdInfo.sType = VK_STRUCTURE_TYPE_PRESENT_ID_KHR;
        presentIdInfo.swapchainCount = 1;
        presentIdInfo.pPresentIds = &pid;
        presentInfo.pNext = &presentIdInfo;
    }
#endif

    // A window system that reports presentation (Wayland presentation-time)
    // asks about the commit this present makes.
    if (window_) window_->beforePresent(presentTag_);
    // Made on the queue's thread; an out-of-date or suboptimal swapchain is
    // rebuilt at the next acquire, which waits for this present first.
    VkResult result = context_.queue().present(presentInfo, [this](VkResult r) {
        if (r == VK_ERROR_OUT_OF_DATE_KHR || r == VK_SUBOPTIMAL_KHR)
            presentStale_.store(true, std::memory_order_relaxed);
        else if (r != VK_SUCCESS)
            LOG_ERROR("VulkanSwapchain: vkQueuePresentKHR returned %d", r);
    });
    if (result != VK_SUCCESS) {
        LOG_ERROR("VulkanSwapchain: vkQueuePresentKHR returned %d", result);
        return SwapchainResult::Error;
    }
#ifdef VK_KHR_PRESENT_ID_EXTENSION_NAME
    if (trackPresentId && pid != 0) {
        if (pendingPresents_.size() > 16) pendingPresents_.erase(pendingPresents_.begin());
        pendingPresents_.push_back({pid, presentTag_});
    }
#endif
    return SwapchainResult::Success;
}

void VulkanSwapchain::abandonAcquire(uint64_t ticket) {
    if (!acquireSlots_.empty()) {
        AcquireSlot& slot = acquireSlots_[acquireCursor_];
        if (ticket == 0 && slot.semaphore != VK_NULL_HANDLE && !context_.queue().isDeviceLost()) {
            // No submission consumed `slot.semaphore`, which may be signaled by
            // vkAcquireNextImageKHR (VUID-vkAcquireNextImageKHR-semaphore-01779).
            // Submit an empty wait batch so the signal is cleanly consumed and
            // synchronized before the semaphore is ever reused or destroyed.
            ticket = context_.queue().submit(
                QueueSubmit{{}, {{slot.semaphore, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0}}, {}});
        }
        if (ticket != 0) {
            slot.ticket = ticket;
        } else {
            // Queue could not consume `slot.semaphore` (e.g. device lost): install
            // a fresh unsignaled binary semaphore and defer old destruction.
            VkDevice device = context_.device();
            VkSemaphore oldSem = slot.semaphore;
            VkSemaphore freshSem = (device != VK_NULL_HANDLE) ? createBinarySemaphore(device) : VK_NULL_HANDLE;
            if (freshSem != VK_NULL_HANDLE) {
                slot.semaphore = freshSem;
                slot.ticket = 0;
                if (oldSem != VK_NULL_HANDLE) {
                    context_.frames().defer([device, oldSem]() { vkDestroySemaphore(device, oldSem, nullptr); });
                }
            } else {
                slot.ticket = context_.queue().retireTicket();
            }
        }
    }
    needsRecreate_ = true;
}

void VulkanSwapchain::pollCompletedPresents() {
    if (pendingPresents_.empty() || swapchain_ == VK_NULL_HANDLE || !context_.presentWaitSupported()) return;
    auto waitFn = context_.waitForPresentFn();
    if (!waitFn) return;
    const double nowMs = util::currentTimeMs();
    while (!pendingPresents_.empty()) {
        const PendingPresent& front = pendingPresents_.front();
        VkResult r = waitFn(context_.device(), swapchain_, front.presentId, 0);
        if (r == VK_SUCCESS) {
            completedPresents_.push_back({front.tag, front.presentId, nowMs});
            pendingPresents_.erase(pendingPresents_.begin());
        } else {
            break;
        }
    }
}

// (Those acquire() found: between frames a present may still be on the queue's
// thread, which then has the swapchain to itself.)
std::vector<VulkanSwapchain::CompletedPresent> VulkanSwapchain::takeCompletedPresents() {
    std::vector<CompletedPresent> out;
    out.swap(completedPresents_);
    return out;
}

} // namespace bro::render
