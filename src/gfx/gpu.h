#pragma once

// Draws DisplayLists into textures with the GPU (shaders/draw.bk): one
// pipeline of rectangles whose shapes, paints and masks the fragment stage
// reads from a buffer, so nothing is tessellated, and no glyph or mask is kept
// in an atlas.
//
// Threads. Any thread may draw. What a list becomes is worked out, and its
// commands recorded, by the caller without a lock; one is held only to hand out
// textures and pipelines and while pictures are uploaded.
//
// Between submissions every texture is in SHADER_READ_ONLY_OPTIMAL, so whatever
// else samples one (the compositor, a scene) does so in place. Work on the one
// graphics queue happens in the order it is submitted; a caller that hands a
// texture on does so after draw() has returned.

#include "gfx/display_list.h"

#include <vulkan/vulkan.h>

#include <atomic>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <unordered_map>
#include <vector>

namespace bro::render { class VulkanContext; }

namespace bro::gfx {

struct GpuCore;

/// An image on the GPU, colours multiplied by alpha. Destroyed once the queue
/// has finished everything submitted before the last reference went.
class Texture {
public:
    ~Texture();
    Texture(const Texture&) = delete;
    Texture& operator=(const Texture&) = delete;

    int width() const { return width_; }
    int height() const { return height_; }
    VkImage image() const { return image_; }
    VkImageView view() const { return view_; }
    VkFormat format() const { return format_; }
    uint32_t levels() const { return levels_; }

    /// Someone else's image, which `keep` holds and which is in
    /// SHADER_READ_ONLY_OPTIMAL whenever a list that reads it is submitted.
    static std::shared_ptr<const Texture> borrow(VkImage image, VkImageView view, VkFormat format, int width, int height,
                                                 std::shared_ptr<const void> keep);

private:
    friend class Gpu;
    friend struct GpuCore;
    Texture() = default;

    std::shared_ptr<GpuCore> core_;   // null for a borrowed one
    std::shared_ptr<const void> keep_;
    VkImage image_ = VK_NULL_HANDLE;
    VkImageView view_ = VK_NULL_HANDLE;
    VkFormat format_ = VK_FORMAT_R8G8B8A8_UNORM;
    int width_ = 0, height_ = 0;
    uint32_t levels_ = 1;
    uint64_t alloc_ = 0;
    mutable std::shared_ptr<const Texture> chain_;   // itself with its smaller levels, once asked for
};
using TextureRef = std::shared_ptr<const Texture>;

/// A picture on its way to the GPU ahead of being drawn; holding it keeps it there.
class Preload {
public:
    /// Whether it can be drawn without waiting for it.
    bool settled() const { return settled_.load(std::memory_order_acquire); }

private:
    friend struct GpuCore;
    ImageRef image_;            // until its pixels have been copied
    TextureRef texture_;        // once settled; null if it could not be
    std::atomic<bool> settled_{false};
};
using PreloadRef = std::shared_ptr<const Preload>;

/// As big as this, a picture is worth asking for before it is drawn.
constexpr int64_t kWorthPreloading = 512 * 512;

class Gpu {
public:
    /// Null, logged, where the device cannot.
    static std::unique_ptr<Gpu> make(render::VulkanContext& vulkan);
    ~Gpu();
    Gpu(const Gpu&) = delete;
    Gpu& operator=(const Gpu&) = delete;

    render::VulkanContext& vulkan() const;

    /// A texture to draw on, transparent; `wide`: of half floats, for lists whose
    /// format is. Null when there is no memory for it.
    TextureRef target(int width, int height, bool wide = false);

    struct Part {
        const DisplayList* list;
        TextureRef to;
        IRect only{};   // no pixel outside this is touched; empty: all of it
    };
    /// Each list on top of what its texture holds, submitted together. The
    /// queue's ticket, 0 when nothing was drawn.
    uint64_t draw(std::span<const Part> parts);
    uint64_t draw(const DisplayList& list, const TextureRef& to) {
        const Part part{&list, to};
        return draw({&part, 1});
    }

    struct Write {
        const uint8_t* rgba;   // colours multiplied by alpha; of a wide target, half floats
        size_t stride;         // in bytes
        IRect to;
    };
    /// Pixels in place of a target's, one after another, submitted together.
    /// They have been copied when it returns. 0 when nothing was written.
    uint64_t write(const TextureRef& to, std::span<const Write> writes);

    /// The picture's pixels as a texture, uploaded before whatever is
    /// submitted next and kept for as long as lists go on drawing it; a big one
    /// is best asked for ahead of that: preload().
    TextureRef textureOf(const Image& image, bool mipmaps);

    /// Puts the picture on the first Gpu made and still there, from a thread of
    /// its own and beside the frames being drawn: over PCIe a 24 MP picture
    /// takes tens of ms, which the frame that first shows it would wait for.
    /// Drawn before that is done, it is waited for. The main loop is woken when
    /// it is (util::wakeMainLoop). Any thread; null where there is no Gpu.
    static PreloadRef preload(ImageRef image);

    /// `r` of what the texture holds once everything submitted is done, RGBA8.
    bool read(const Texture& from, const IRect& r, uint8_t* rgba, size_t stride);
    /// The same of a wide one, in half floats; `stride` is in bytes.
    bool readHalves(const Texture& from, const IRect& r, uint16_t* rgba, size_t stride);
    /// A texture of its own with what `from` holds now.
    TextureRef copy(const Texture& from, const IRect& r);

    /// Lets go of what the GPU has finished with and what has not been used
    /// for a while. Drawing does so by itself.
    void collect();

    struct Memory {
        size_t textures = 0;       // bytes, the pictures' own aside
        size_t pictures = 0;
        size_t buffers = 0;
        int live = 0;              // textures not yet destroyed
        // Of the device's own pool, which all of bro draws from.
        size_t poolHostVisible = 0, poolDeviceOnly = 0, poolAllocations = 0, poolBlocks = 0, poolDedicated = 0;
        bool uploadQueue = false;  // preload() copies beside the frames
    };
    Memory memory() const;
    /// Of the one preload() goes to; none without it.
    static std::optional<Memory> firstMemory();

private:
    Gpu() = default;
    std::shared_ptr<GpuCore> core_;
    std::mutex sweep_;
};

} // namespace bro::gfx
