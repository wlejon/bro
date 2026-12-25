#pragma once

// A decode session on the device's video queue: the pictures it keeps to make
// others from, and a copy of each picture that is shown, to be drawn from. What
// to decode is said by the codec's stream (av1_stream, vp9_stream).

#include "render/device_planes.h"
#include "util/yuv_to_rgb.h"

#include <vulkan/vulkan.h>

#include <cstdint>
#include <memory>
#include <span>
#include <vector>

namespace bro::render { class VulkanContext; }

namespace bro::video::hw {

/// The pictures kept at once: the eight that AV1 and VP9 can refer to, and the
/// one being made.
constexpr int kSlots = 9;

struct SessionWants {
    VkVideoCodecOperationFlagBitsKHR codec{};
    const void* profile = nullptr;      // VkVideoDecodeAV1ProfileInfoKHR and the like; outlives the session
    void* capabilities = nullptr;       // VkVideoDecodeAV1CapabilitiesKHR and the like
    const void* parameters = nullptr;   // VkVideoDecodeAV1SessionParametersCreateInfoKHR; null: the codec has none
    int width = 0, height = 0;          // of the largest picture
    int depth = 8;
    int references = 0;                 // one picture is made from, at most
    bool grain = false;                 // pictures can be shown otherwise than they are kept
};

struct SlotPicture {
    int slot = -1;
    const void* next = nullptr;   // VkVideoDecodeAV1DpbSlotInfoKHR and the like
};

struct CodedFrame {
    std::span<const uint8_t> bytes;
    const void* next = nullptr;            // VkVideoDecodeAV1PictureInfoKHR and the like
    int width = 0, height = 0;
    SlotPicture into;
    std::vector<SlotPicture> references;   // each slot once
    bool grain = false;                    // what is shown has grain on it, what is kept does not
    bool shown = true;                     // now or later: it is copied out
    util::YuvColour colour;
};

class Session {
public:
    /// Null, having said why, when the device does not take such a stream.
    static std::unique_ptr<Session> open(render::VulkanContext& vulkan, std::shared_ptr<render::DevicePlanesPool> pictures,
                                         const SessionWants& wants);
    ~Session();
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;

    int width() const { return int(extent_.width); }
    int height() const { return int(extent_.height); }
    int depth() const { return depth_; }
    bool takes(int width, int height) const;

    /// Sends a frame to be decoded, and gives the picture it will be in `out`
    /// where it is shown. False: it could not be, and the session is of no more use.
    bool decode(const CodedFrame& frame, std::shared_ptr<render::DevicePlanes>& out);

private:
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
        bool load(VkInstance instance, VkDevice device);
    };
    struct Image {
        VkImage image = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        std::vector<VkImageView> views;   // one a layer
    };
    // A frame on its way through the device.
    struct Job {
        VkCommandPool pool = VK_NULL_HANDLE, copyPool = VK_NULL_HANDLE;
        VkCommandBuffer cmd = VK_NULL_HANDLE, copyCmd = VK_NULL_HANDLE;
        VkBuffer buffer = VK_NULL_HANDLE;   // the coded bytes
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkDeviceSize size = 0;
        uint8_t* bytes = nullptr;
        Image target;   // where the picture to show is not the one kept
        uint64_t ticket = 0, copyTicket = 0;
    };
    static constexpr size_t kJobs = 4;

    Session(render::VulkanContext& vulkan, std::shared_ptr<render::DevicePlanesPool> pictures);
    bool begin(const SessionWants& wants);
    bool offered(VkImageUsageFlags usage) const;
    bool bindMemory();
    bool makePool(uint32_t family, VkCommandPool& pool, VkCommandBuffer& cmd) const;
    bool makeImage(Image& image, VkImageUsageFlags usage, uint32_t layers) const;
    void free(Image& image) const;
    void freeBytes(Job& job) const;
    bool wait(Job& job);
    bool fill(Job& job, std::span<const uint8_t> bytes);
    bool record(Job& job, const CodedFrame& frame, const render::DevicePlanes* out);
    static void copy(VkCommandBuffer cmd, VkImage from, uint32_t layer, const render::DevicePlanes& to);
    VkVideoPictureResourceInfoKHR resource(VkImageView view, VkExtent2D extent) const;

    render::VulkanContext& vulkan_;
    std::shared_ptr<render::DevicePlanesPool> pictures_;
    VkDevice device_;
    render::VulkanQueue& queue_;
    render::VulkanQueue* copyQueue_;   // null: the video queue copies
    Functions fn_;

    VkVideoProfileInfoKHR profile_{};
    VkVideoProfileListInfoKHR profiles_{};
    VkVideoCapabilitiesKHR caps_{};
    VkFormat format_ = VK_FORMAT_UNDEFINED;
    VkExtent2D extent_{};
    int depth_ = 8;
    bool apart_ = false;   // the device never shows the pictures it keeps
    VkVideoSessionKHR session_ = VK_NULL_HANDLE;
    VkVideoSessionParametersKHR parameters_ = VK_NULL_HANDLE;
    std::vector<VkDeviceMemory> sessionMemory_;
    Image kept_;   // a layer a slot
    VkImageLayout layouts_[kSlots]{};
    VkExtent2D sizes_[kSlots]{};
    bool first_ = true;

    Job jobs_[kJobs];
    size_t nextJob_ = 0;
    VkDeviceSize range_ = 0;
    uint64_t lastCopy_ = 0;   // on the copying queue, from the pictures kept
};

} // namespace bro::video::hw
