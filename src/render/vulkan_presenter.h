#pragma once

#include "render/vulkan_context.h"
#include "render/vulkan_swapchain.h"

#include <cstdint>
#include <map>
#include <vector>

class SkSurface;

namespace bro::render {

class VulkanDmabufImporter;
class KmsDirectPresenter;

/// What a readback holds: RGBA8, or a video encoder's NV12 or P010
/// (VulkanPresenter::requestVideoReadback).
enum class ReadbackFormat : uint8_t { Rgba, Nv12, P010 };

/// A CPU layer of a PresentFrame: 32-bit premultiplied pixels.
struct PresentPixels {
    const void* pixels = nullptr;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t stride = 0;   // row bytes; 0 = width * 4
    bool bgra = false;     // byte order
    explicit operator bool() const { return pixels && width > 0 && height > 0; }
};

/// A GPU image of a PresentFrame (a 3D scene's output, a WebGL canvas, a
/// Skia layer), drawn into `dst` in target pixels — scaled when the sizes
/// differ — and cut to `clip`; then `above`, the CPU layer of everything
/// composited after it, at the target's top-left.
///
/// An image with a `view` (sampled usage) is sampled in place — moved to
/// SHADER_READ_ONLY_OPTIMAL for the frame when `layout` is another, and back
/// after; any other (8-bit RGBA/BGRA) is first copied into a texture of the
/// presenter's.
struct PresentImage {
    VkImage image = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkImageLayout layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;  // restored afterwards
    uint32_t width = 0;
    uint32_t height = 0;
    float dstX = 0.0f, dstY = 0.0f, dstW = 0.0f, dstH = 0.0f;
    bool clipped = false;
    VkRect2D clip{};  // when clipped
    /// The image holds BT.2100 PQ (a scene's HDR output), not sRGB: see
    /// VulkanPresenter::setHdr.
    bool pq = false;
    /// Drawn at this opacity (a placed promoted element's).
    float alpha = 1.0f;

    PresentPixels above;

    /// `image` 1:1 at the target's top-left.
    static PresentImage at1to1(VkImage image, VkImageLayout layout, uint32_t width, uint32_t height) {
        PresentImage out;
        out.image = image;
        out.layout = layout;
        out.width = width;
        out.height = height;
        out.dstW = static_cast<float>(width);
        out.dstH = static_cast<float>(height);
        return out;
    }
    explicit operator bool() const { return image != VK_NULL_HANDLE && width > 0 && height > 0; }
};

/// The viewer's adjustments to the finished frame (engine/video_output.cpp
/// builds them from the graphics.picture.* settings), applied as it is put
/// on screen (shaders/present.bk's present_picture_frag), in this order: a
/// sharpening of the frame's own pixels; `color`, a matrix on linear light
/// (white balance, saturation, a colour-vision filter); then on the
/// display's signal the gamma, the contrast about mid grey, the brightness
/// added, and an inversion.
struct PictureAdjust {
    float color[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};  // rows
    float brightness = 0.0f;   // added to the signal (-0.5 - 0.5)
    float contrast = 1.0f;     // about mid grey
    float gamma = 1.0f;        // the signal raised to 1/gamma (above 1 lifts the shadows)
    float sharpen = 0.0f;      // 0 - 1
    bool invert = false;
    // Flash reduction (vulkan_presenter_flash.cpp): how fast the frame's mean
    // relative luminance may rise, per second; a frame brighter than that is
    // dimmed to it. 0 = off.
    float flashRise = 0.0f;
    // Motion comfort, drawn only while a 3D scene draws (setComfort): the
    // edges darkened by up to `vignette` (0 - 0.9) as the camera turns or
    // moves, or always, and a dot (1) or cross (2) at the centre for the eye
    // to rest on, `dotSize` device px across its core.
    float vignette = 0.0f;
    bool vignetteAlways = false;
    int centerDot = 0;
    float dotSize = 4.0f;

    bool comfort() const { return vignette > 0.0f || centerDot > 0; }
    bool active() const {
        static constexpr float kIdentity[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
        for (int i = 0; i < 9; ++i)
            if (color[i] != kIdentity[i]) return true;
        return brightness != 0.0f || contrast != 1.0f || gamma != 1.0f || sharpen > 0.0f || invert ||
               flashRise > 0.0f;
    }
};

/// One frame for VulkanPresenter::present, bottom to top: CPU pixels below
/// (the UI under the first GPU image, or the whole frame), then each GPU
/// image with the CPU layer above it. CPU layers sit 1:1 at the target's
/// top-left; everything over `below` blends with premultiplied alpha.
/// Whatever no layer covers is `clearColor`.
struct PresentFrame {
    PresentPixels below;
    std::vector<PresentImage> images;

    float clearColor[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    /// Offscreen: the target size. 0 = what the layers cover.
    uint32_t width = 0;
    uint32_t height = 0;

    bool hasImages() const { return !images.empty(); }
};

/// Puts finished frames on screen (windowed: a VulkanSwapchain) or into an
/// offscreen image that can be read back (headless).
///
/// Every frame is one command buffer from the context's VulkanFrames ring and
/// one submission through its VulkanQueue: per-frame staging comes from the
/// ring's upload arena, the textures the blended layers are drawn from are
/// per frame slot, and their descriptor sets are fresh per-frame allocations,
/// so nothing the GPU may still be reading is ever rewritten. Resized
/// resources are retired through the ring's deferred destruction, never a
/// device wait.
class VulkanPresenter {
public:
    /// Windowed: present to `swapchain`.
    VulkanPresenter(VulkanContext& context, VulkanSwapchain& swapchain);
    /// Offscreen: present into an image readable with readbackPixels().
    explicit VulkanPresenter(VulkanContext& context);

    ~VulkanPresenter();

    VulkanPresenter(const VulkanPresenter&) = delete;
    VulkanPresenter& operator=(const VulkanPresenter&) = delete;

    bool init();

    /// Present one frame. Windowed, a minimized window presents nothing and
    /// returns true. Offscreen, the frame is also copied into the readback
    /// buffer in the same submission.
    bool present(const PresentFrame& frame);

    /// Convenience wrappers over present(): a surface or pixels as the whole
    /// frame, or an image with an optional surface over it.
    bool presentSurface(SkSurface* surface);
    bool presentPixels(const void* pixels, uint32_t width, uint32_t height,
                       uint32_t stride = 0, bool isBgra = false);
    bool presentImage(VkImage image, uint32_t width, uint32_t height,
                      VkImageLayout currentLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                      SkSurface* overlaySurface = nullptr);

    /// The pixels of an 8-bit RGBA/BGRA surface as a PresentPixels layer
    /// (empty for any other kind of surface).
    static PresentPixels surfaceLayer(SkSurface* surface);

    /// Windowed: also copy each presented swapchain image into the readback
    /// buffer, in the frame's own submission, so readbackPixels() returns
    /// what was put on screen (where the surface lets swapchain images be
    /// read). Test harnesses and a remote viewer (bro.remote) only: it costs
    /// a copy per frame.
    void setCapturePresents(bool capture) { capturePresents_ = capture; }
    bool capturePresents() const { return capturePresents_; }

    /// Wait for the last present's readback and return its pixels (RGBA8,
    /// tightly packed). Offscreen every present is read back; windowed only
    /// those captured (setCapturePresents). False if there is none.
    bool readbackPixels(std::vector<uint8_t>& outPixels, uint32_t& outWidth, uint32_t& outHeight);

    /// The last present's readback, not waited for: its buffer is set aside
    /// with its ticket (the next present copies into another), and the id it
    /// returns reads it later, once the GPU is done, while later frames run.
    /// 0 when there is no readback to hold. A capture the caller keeps one
    /// frame behind (a recording) costs no wait on its own frame.
    uint64_t holdReadback();
    /// Wait for a held readback and return its pixels (RGBA8, tightly packed,
    /// or the video format `*format` says: see requestVideoReadback); its
    /// buffer goes back to be reused. False for an unknown id.
    bool takeHeldReadback(uint64_t id, std::vector<uint8_t>& outPixels, uint32_t& outWidth, uint32_t& outHeight,
                          ReadbackFormat* format = nullptr);
    /// Offscreen: read the next present back as a hardware video encoder's
    /// input, converted on the GPU before the copy: NV12 (BT.709 limited
    /// range, Y then interleaved CbCr) from an SDR target, a width a multiple
    /// of 4 and a height of 2; P010 (BT.2020 PQ, 10 bits in 16) from an HDR
    /// one (setHdr), even sizes. Otherwise RGBA, as always. For that one
    /// present: readbackPixels refuses it, a held readback of it says which.
    /// False withdraws a request no present took.
    void requestVideoReadback(bool on = true) { videoNext_ = on; }

    /// Offscreen: composite into an HDR target (RGBA16F holding BT.2100 PQ:
    /// BT.2020 primaries, the ST 2084 curve, SDR white at 203 nits), where an
    /// HDR layer (PresentImage::pq, a scene's HDR output) keeps its range
    /// and the SDR layers (the UI) are carried to PQ. Readbacks stay RGBA8
    /// sRGB, HDR clipped at SDR white, but for the P010 video readback.
    /// Windowed the swapchain is SDR whatever this says: an HDR layer is
    /// carried back to sRGB as it is drawn.
    void setHdr(bool on) { hdr_ = on; }
    bool hdr() const { return hdr_; }

    /// The viewer's picture over every frame from here (the whole window:
    /// the page, the scenes, the panels); a neutral one costs nothing.
    void setPicture(const PictureAdjust& p) { picture_ = p; }
    const PictureAdjust& picture() const { return picture_; }
    /// Flash reduction lets a brighter frame up only over presents. Each
    /// measure is read back (without waiting) and flashSettling() is true
    /// while the last one read showed the frame still dimmed, or a frame
    /// that changed (flashOwe) has not been read yet: the engine presents an
    /// unchanged frame again rather than holding it, else it stays dimmed.
    void flashOwe() { flashOwed_ = flashSerial_ + 1; }
    bool flashSettling();
    /// This frame's 3D state for the picture's motion comfort: whether a
    /// scene draws, and how hard its camera moves (0 - 1).
    void setComfort(bool scene3d, float motion) { comfortScene_ = scene3d; comfortMotion_ = motion; }
    /// Whether this frame goes through the picture pass.
    bool pictured() const { return picture_.active() || (comfortScene_ && picture_.comfort()); }

    /// The GPU time of the newest finished present: `totalMs` putting the
    /// frame's layers on the target, through the picture pass when there is
    /// one, and `pictureMs` that pass's own part (0 with a neutral picture).
    /// -1 each until a present has finished, or where the GPU has no
    /// timestamps. Never waits.
    struct PresentTiming { double totalMs = -1.0, pictureMs = -1.0; };
    PresentTiming presentTiming();
    /// Give a held readback back unread.
    void dropHeldReadback(uint64_t id);
    /// The last read-back present's queue ticket (0: none). It grows with
    /// every captured present, so a change means readbackPixels() has a new
    /// frame (the control socket's windowed `record` polls it).
    uint64_t readbackSerial() const { return readbackTicket_; }

    bool isHeadless() const;
    VulkanSwapchain* swapchain() const { return swapchain_; }

    /// Size of the last presented frame (the swapchain extent when windowed).
    uint32_t width() const { return width_; }
    uint32_t height() const { return height_; }

    VkImage offscreenImage() const { return offscreen_.image; }
    VkImageView offscreenView() const { return offscreen_.view; }

    /// DMA-BUF client buffer importer and KMS direct presenter. Both types are
    /// defined only on Linux; on other platforms these return null.
#ifdef __linux__
    VulkanDmabufImporter* dmabufImporter() { return dmabufImporter_.get(); }
    const VulkanDmabufImporter* dmabufImporter() const { return dmabufImporter_.get(); }
    KmsDirectPresenter* kmsDirectPresenter() { return kmsPresenter_.get(); }
    const KmsDirectPresenter* kmsDirectPresenter() const { return kmsPresenter_.get(); }
#else
    VulkanDmabufImporter* dmabufImporter() { return nullptr; }
    const VulkanDmabufImporter* dmabufImporter() const { return nullptr; }
    KmsDirectPresenter* kmsDirectPresenter() { return nullptr; }
    const KmsDirectPresenter* kmsDirectPresenter() const { return nullptr; }
#endif

    /// Enable direct KMS scanout if a DRM master fd is available
    bool enableKmsScanout(int drmFd);

    /// Initialize KMS display modesetting and scanout presentation
    bool initKms(int drmFd);

private:
    friend class KmsDirectPresenter;
    struct Image {
        VkImage image = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkDeviceSize offset = 0;
        uint64_t allocId = 0;
        VkImageView view = VK_NULL_HANDLE;
        VkFormat format = VK_FORMAT_UNDEFINED;
        uint32_t width = 0;
        uint32_t height = 0;
        uint64_t lastUseSerial = 0;
    };
    struct Target {
        VkImage image;
        VkImageView view;
        VkFormat format;
        uint32_t width;
        uint32_t height;
        bool pq = false;  // holds BT.2100 PQ (the HDR offscreen target)
    };
    // A texture blended onto the target: drawn into `dst` (target pixels),
    // cut to `scissor`, carried between transfers (present.bk's PresentPush).
    struct BlendDraw {
        VkDescriptorSet set = VK_NULL_HANDLE;
        VkViewport dst{};
        VkRect2D scissor{};
        int32_t transfer = 0;
        float alpha = 1.0f;
    };
    // present.bk's transfer for a layer that `pq` or not onto `target`.
    static int32_t transferOnto(bool pq, const Target& target) {
        return pq == target.pq ? 0 : target.pq ? 1 : 2;
    }

    // vulkan_presenter.cpp
    bool presentToSwapchain(const PresentFrame& frame);
    bool presentOffscreen(const PresentFrame& frame);
    bool presentToKms(const PresentFrame& frame);
    bool recordFrame(VkCommandBuffer cmd, const PresentFrame& frame, const Target& target,
                     VkPipelineStageFlags acquireStages, VkImageLayout& targetLayout);
    bool recordLayers(VkCommandBuffer cmd, const PresentFrame& frame, const Target& target,
                      VkImageLayout& targetLayout);
    bool ensureImage(Image& img, uint32_t width, uint32_t height, VkFormat format, VkImageUsageFlags usage);
    void retireImage(Image& img);
    void destroyImageNow(Image& img);
    bool ensureReadbackBuffer(VkDeviceSize size);
    bool recordReadback(VkCommandBuffer cmd, const Target& target, VkImageLayout& layout);
    // The video readbacks (shaders/rgba_to_nv12.bk: NV12 from an SDR target,
    // P010 from an HDR one), recorded in place of the RGBA copy; the
    // pipelines made on first use.
    bool recordVideoReadback(VkCommandBuffer cmd, const Target& target, VkImageLayout& layout);
    bool ensureVideoPipelines();
    void destroyVideoPipelines();
    // The HDR target's RGBA readback: carried to sRGB into sdrOffscreen_,
    // which is read back.
    bool recordSdrReadback(VkCommandBuffer cmd, const Target& target, VkImageLayout& layout);
    void cleanup();

    // vulkan_presenter_blend.cpp
    bool initBlendResources();
    void destroyBlendResources();
    VkPipeline blendPipeline(VkFormat targetFormat);
    VkPipeline createPresentPipeline(VkFormat targetFormat, const char* frag, VkPipelineLayout layout, bool blended);

    // vulkan_presenter_picture.cpp: recordFrame, through the picture pass
    // when there is one (the frame drawn into pictureSrc_, then that drawn
    // onto the target adjusted).
    bool recordPresented(VkCommandBuffer cmd, const PresentFrame& frame, const Target& target,
                         VkPipelineStageFlags acquireStages, VkImageLayout& targetLayout);
    bool recordPictured(VkCommandBuffer cmd, const PresentFrame& frame, const Target& target,
                        VkPipelineStageFlags acquireStages, VkImageLayout& targetLayout, bool timed);
    void destroyPictureResources();
    // vulkan_presenter_flash.cpp: the frame in `frame` (shader-readable)
    // measured into this frame's flash state, which `stateSet` describes
    // (shader-readable when this returns true).
    bool recordFlash(VkCommandBuffer cmd, VkImageView frame, bool pq, VkDescriptorSet& stateSet);
    // The flash state for a frame that skips the measure (flashRise 0): any
    // shader-readable image, its gain unread.
    bool flashStateSet(VkCommandBuffer cmd, VkDescriptorSet& stateSet);
    bool ensureFlashState(VkCommandBuffer cmd);
    void destroyFlashResources();
    using TextureRing = std::vector<Image>[VulkanFrames::kFramesInFlight];
    Image* slotTexture(TextureRing& ring, size_t index, uint32_t width, uint32_t height, VkFormat format);
    bool uploadLayerTexture(VkCommandBuffer cmd, const PresentPixels& layer, size_t index, const Target& target,
                            BlendDraw& out);
    bool copyImageTexture(VkCommandBuffer cmd, const PresentImage& image, size_t index, const Target& target,
                          BlendDraw& out);
    bool describeTexture(VkImageView view, VkSampler sampler, BlendDraw& out);
    bool describeInPlace(const PresentImage& image, const Target& target, BlendDraw& out);
    void recordBlendDraws(VkCommandBuffer cmd, const Target& target, const std::vector<BlendDraw>& draws,
                          bool clear = false);

    VulkanContext& context_;
    VulkanSwapchain* swapchain_ = nullptr;  // null offscreen

    uint32_t width_ = 0;
    uint32_t height_ = 0;

    // Offscreen target, and the readback of the last (captured) present.
    Image offscreen_;
    VkBuffer readbackBuffer_ = VK_NULL_HANDLE;
    VkDeviceMemory readbackMemory_ = VK_NULL_HANDLE;
    VkDeviceSize readbackOffset_ = 0;
    uint64_t readbackAllocId_ = 0;
    void* readbackMapped_ = nullptr;
    VkDeviceSize readbackSize_ = 0;
    uint64_t readbackTicket_ = 0;  // 0 = nothing presented to read back
    uint32_t readbackW_ = 0;
    uint32_t readbackH_ = 0;
    bool readbackBgra_ = false;     // the read-back target's byte order
    ReadbackFormat readbackFormat_ = ReadbackFormat::Rgba;  // the last readback's
    bool videoNext_ = false;        // requestVideoReadback, for the next present
    bool videoFailed_ = false;      // its pipelines did not build: RGBA from then on
    bool hdr_ = false;              // setHdr
    Image sdrOffscreen_;            // the HDR target carried to sRGB, for an RGBA readback
    VkDescriptorSetLayout videoSetLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout videoPipelineLayout_ = VK_NULL_HANDLE;
    VkPipeline nv12Pipeline_ = VK_NULL_HANDLE;
    VkPipeline p010Pipeline_ = VK_NULL_HANDLE;
    VkSampler videoSampler_ = VK_NULL_HANDLE;  // the context's, not ours to destroy

    // Readbacks set aside by holdReadback (each its own buffer, ticket and
    // picture), and buffers given back by take/drop for the next present.
    struct ReadbackBuffer {
        VkBuffer buffer = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkDeviceSize offset = 0;
        uint64_t allocId = 0;
        void* mapped = nullptr;
        VkDeviceSize size = 0;
    };
    struct HeldReadback {
        ReadbackBuffer buf;
        uint64_t ticket = 0;
        uint32_t w = 0, h = 0;
        bool bgra = false;
        ReadbackFormat format = ReadbackFormat::Rgba;
    };
    std::vector<std::pair<uint64_t, HeldReadback>> heldReadbacks_;
    std::vector<ReadbackBuffer> spareReadbacks_;
    uint64_t nextHeldReadback_ = 1;
    bool capturePresents_ = false;

    // Blended layers: per frame slot, the CPU layers' textures and the GPU
    // images' copies, by their place in the frame.
    TextureRing aboveTex_;
    TextureRing imageTex_;
    VkSampler blendSampler_ = VK_NULL_HANDLE;        // 1:1 draws
    VkSampler blendSamplerLinear_ = VK_NULL_HANDLE;  // scaled images
    VkDescriptorSetLayout blendSetLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout blendPipelineLayout_ = VK_NULL_HANDLE;
    std::map<VkFormat, VkPipeline> blendPipelines_;

    // The picture pass (setPicture).
    PictureAdjust picture_;
    bool comfortScene_ = false;
    float comfortMotion_ = 0.0f;
    Image pictureSrc_;
    VkPipelineLayout picturePipelineLayout_ = VK_NULL_HANDLE;
    std::map<VkFormat, VkPipeline> picturePipelines_;
    // Flash reduction: two 1x1 states, this frame's written from the last's.
    Image flashState_[2];
    int flashIndex_ = 0;
    bool flashPrimed_ = false;
    double flashLastMs_ = 0.0;
    // The measures read back (flashSettling): a slot of 4 halves for each
    // state, the submission that wrote it, and which measure it was.
    VkBuffer flashReadBuffer_ = VK_NULL_HANDLE;
    VkDeviceMemory flashReadMemory_ = VK_NULL_HANDLE;
    VkDeviceSize flashReadOffset_ = 0;
    uint64_t flashReadAllocId_ = 0;
    void* flashReadMapped_ = nullptr;
    uint64_t flashReadTicket_[2] = {0, 0};
    uint64_t flashReadSerial_[2] = {0, 0};
    uint64_t flashSerial_ = 0;   // measures recorded
    uint64_t flashOwed_ = 0;     // the first measure that shows the changed frame
    uint64_t flashSeen_ = 0;     // the newest measure read
    bool flashDimmed_ = false;   // that measure's frame was still dimmed
    int flashPendingSlot_ = -1;  // the slot this frame's measure was copied to
    void submittedFlash(uint64_t ticket);
    VkPipelineLayout flashPipelineLayout_ = VK_NULL_HANDLE;
    VkPipeline flashPipeline_ = VK_NULL_HANDLE;
    bool flashPipelineTried_ = false;

    // vulkan_presenter_timing.cpp: a ring of timestamp triples (start, the
    // layers on, end) around each recordPresented.
    static constexpr uint32_t kTimingSlots = 8;
    bool beginTiming(VkCommandBuffer cmd);
    void markTiming(VkCommandBuffer cmd, uint32_t stamp);
    void collectTiming();
    void destroyTiming();
    VkQueryPool timingPool_ = VK_NULL_HANDLE;
    double timestampNs_ = 0.0;            // 0 unknown, -1 none
    uint64_t timestampMask_ = 0;
    uint64_t timingFrame_ = 0;            // presents timed so far
    uint64_t timingWritten_[kTimingSlots] = {};   // the present (1-based) a slot holds, 0 none
    uint64_t timingTicket_[kTimingSlots] = {};    // its submission's ticket, 0 not submitted yet
    void submittedTiming(uint64_t ticket);
    uint32_t timingSlot_ = 0;             // the slot of the present being recorded
    uint64_t timingNewest_ = 0;
    PresentTiming timing_;

#ifdef __linux__
    std::unique_ptr<VulkanDmabufImporter> dmabufImporter_;
    std::unique_ptr<KmsDirectPresenter> kmsPresenter_;
#endif
};

} // namespace bro::render
