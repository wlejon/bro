#pragma once

#include <vulkan/vulkan.h>
#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>

namespace bro::platform { class Window; }

namespace bro::render {

class VulkanContext;

/// Result of swapchain acquire and present operations.
enum class SwapchainResult {
    Success,
    Suboptimal,
    OutOfDate,
    Minimized,  // the window is minimized, hidden or empty: nothing to present this frame
    Error,
};

/// Surface capabilities, supported surface formats, and present modes.
struct SwapchainSupportDetails {
    VkSurfaceCapabilitiesKHR capabilities{};
    std::vector<VkSurfaceFormatKHR> formats;
    std::vector<VkPresentModeKHR> presentModes;
};

/// The swapchain of one platform window.
///
/// The swapchain follows the window: acquire() recreates it when the window's
/// pixel size, the surface, or the vsync preference changed, and reports
/// Minimized (presenting nothing) while the window is minimized, hidden or
/// has no pixels. Old
/// swapchains, views and semaphores are retired through the context's frame
/// ring rather than a device wait.
///
/// Synchronisation: each acquire uses a semaphore from a small ring, reused
/// once the submission that waited on it (its ticket, given to present()) has
/// completed; the semaphore a submission signals for presentation belongs to
/// the swapchain image, so it is only reused once that image is acquired again.
/// CPU/GPU frame pacing is VulkanFrames' job, so there are no fences here.
class VulkanSwapchain {
public:
    VulkanSwapchain(VulkanContext& context, platform::Window* window, bool vsync = true);
    ~VulkanSwapchain();

    VulkanSwapchain(const VulkanSwapchain&) = delete;
    VulkanSwapchain& operator=(const VulkanSwapchain&) = delete;

    /// Create the surface and the first swapchain.
    bool init();

    /// FIFO when true; MAILBOX (or IMMEDIATE) when false. Applied at the next acquire.
    void setVSync(bool vsync) { wantVsync_ = vsync; }
    bool vsync() const { return wantVsync_; }

    /// Acquire the next image. On Success/Suboptimal, `outImageIndex` is valid
    /// and acquireSemaphore() is the semaphore the acquisition signals; the
    /// caller must submit work that waits on it and then call present().
    SwapchainResult acquire(uint32_t& outImageIndex);
    VkSemaphore acquireSemaphore() const { return acquireSlots_[acquireCursor_].semaphore; }

    /// The semaphore the submission rendering image `imageIndex` signals and
    /// present() waits on.
    VkSemaphore presentSemaphore(uint32_t imageIndex) const { return presentSemaphores_[imageIndex]; }

    /// Present `imageIndex`. `ticket` is the queue ticket of the submission that
    /// waited on acquireSemaphore() and signalled presentSemaphore(imageIndex).
    SwapchainResult present(uint32_t imageIndex, uint64_t ticket);
    /// Record that a previously acquired image could not be presented: `ticket`
    /// is the submission that consumed acquireSemaphore(); forces recreation on
    /// the next acquire so the unpresented image is cleanly retired.
    void abandonAcquire(uint64_t ticket);
    /// The tag the next present hands Window::beforePresent (the engine's
    /// frame number), for matching presentation reports to frames.
    void setPresentTag(uint64_t tag) { presentTag_ = tag; }
    /// Completed presents observed via VK_KHR_present_wait (non-blocking poll).
    struct CompletedPresent {
        uint64_t tag = 0;
        uint64_t presentId = 0;
        double completedMs = 0.0;
    };
    std::vector<CompletedPresent> takeCompletedPresents();
    /// Number of presented frames still awaiting completion (estimated swapchain depth).
    uint32_t pendingPresentDepth() const { return static_cast<uint32_t>(pendingPresents_.size()); }

    VkSurfaceKHR surface() const { return surface_; }
    VkSwapchainKHR swapchain() const { return swapchain_; }
    VkExtent2D extent() const { return extent_; }
    VkFormat imageFormat() const { return imageFormat_; }
    /// Whether the images can be copied from (TRANSFER_SRC).
    bool readable() const { return readable_; }
    uint32_t imageCount() const { return static_cast<uint32_t>(images_.size()); }
    VkPresentModeKHR presentMode() const { return presentMode_; }
    /// How the window system composites the images: OPAQUE for an ordinary
    /// window; PRE_MULTIPLIED (or INHERIT) for a transparent one
    /// (Window::isTransparent) whose surface offers it.
    VkCompositeAlphaFlagBitsKHR compositeAlpha() const { return compositeAlpha_; }
    /// Whether the frames' alpha reaches the desktop compositor.
    bool transparent() const { return compositesWithAlpha(compositeAlpha_); }
    static bool compositesWithAlpha(VkCompositeAlphaFlagBitsKHR a) {
        return a == VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR || a == VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR;
    }
    /// The composite alpha for a surface that supports `supported`.
    static VkCompositeAlphaFlagBitsKHR chooseCompositeAlpha(VkCompositeAlphaFlagsKHR supported, bool transparent);

    VkImage image(uint32_t index) const { return images_[index]; }
    VkImageView imageView(uint32_t index) const { return imageViews_[index]; }

    static SwapchainSupportDetails querySwapchainSupport(VkPhysicalDevice device, VkSurfaceKHR surface);

private:
    struct AcquireSlot {
        VkSemaphore semaphore = VK_NULL_HANDLE;
        uint64_t ticket = 0;  // submission that waited on it; reusable once complete
    };
    struct RetiredSwapchainObjects {
        VkDevice device = VK_NULL_HANDLE;
        std::vector<VkImageView> views;
        std::vector<VkSemaphore> sems;
        VkSwapchainKHR swapchain = VK_NULL_HANDLE;
        void destroy();
    };
    std::vector<std::weak_ptr<RetiredSwapchainObjects>> retiredSwapchains_;

    bool createSurface();
    bool recreate();
    bool windowPixelSize(uint32_t& w, uint32_t& h) const;
    void retireSwapchainObjects();
    void cleanup();

    VkSurfaceFormatKHR chooseSwapSurfaceFormat(const std::vector<VkSurfaceFormatKHR>& availableFormats);
    VkPresentModeKHR chooseSwapPresentMode(const std::vector<VkPresentModeKHR>& availablePresentModes);
    VkExtent2D chooseSwapExtent(const VkSurfaceCapabilitiesKHR& capabilities, uint32_t width, uint32_t height);

    VulkanContext& context_;
    platform::Window* window_ = nullptr;
    bool wantVsync_ = true;
    bool vsync_ = true;          // the mode the current swapchain was made with
    bool needsRecreate_ = false;
    std::atomic<bool> presentStale_{false};  // a present came back out of date / suboptimal
    uint64_t presentTag_ = 0;

    VkSurfaceKHR surface_ = VK_NULL_HANDLE;
    VkSwapchainKHR swapchain_ = VK_NULL_HANDLE;
    VkFormat imageFormat_ = VK_FORMAT_UNDEFINED;
    bool readable_ = false;
    VkPresentModeKHR presentMode_ = VK_PRESENT_MODE_FIFO_KHR;
    VkCompositeAlphaFlagBitsKHR compositeAlpha_ = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    VkExtent2D extent_{};

    std::vector<VkImage> images_;
    std::vector<VkImageView> imageViews_;
    std::vector<VkSemaphore> presentSemaphores_;  // one per image

    std::vector<AcquireSlot> acquireSlots_;
    size_t acquireCursor_ = 0;
    // How long acquire() waits for an image before skipping the frame.
    static constexpr uint64_t kAcquireTimeoutNs = 1'000'000'000ull;
    uint32_t acquireTimeouts_ = 0;  // in a row, for logging the first

    // VK_KHR_present_id / present_wait tracking (when window doesn't natively report presentation).
    struct PendingPresent {
        uint64_t presentId = 0;
        uint64_t tag = 0;
    };
    uint64_t nextPresentId_ = 1;
    std::vector<PendingPresent> pendingPresents_;
    std::vector<CompletedPresent> completedPresents_;
    void pollCompletedPresents();
};

} // namespace bro::render
