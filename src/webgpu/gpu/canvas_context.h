#pragma once

// GPUCanvasContext: the textures a canvas is drawn to, and the finished one
// for the 2D renderer.
//
// Two images take turns. getCurrentTexture() hands out the back one, cleared;
// frameEnd(), called once by the engine after a frame's scripts and before
// its compositing, makes it the front one and expires the GPUTexture (a later
// submit that uses it is a validation error, as in the standard). The front
// image stays valid, in SHADER_READ_ONLY_OPTIMAL and with its work submitted,
// until the next frameEnd() that has something new.

#include "webgpu/gpu/device.h"
#include "webgpu/gpu/resources.h"

#include "render/layer_image.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace bro::webgpu {

struct CanvasConfiguration {
    std::shared_ptr<GPUDevice> device;
    TextureFormat format = TextureFormat::Undefined;
    uint32_t usage = TextureUsage::RenderAttachment;
    std::vector<TextureFormat> viewFormats;
    PredefinedColorSpace colorSpace = PredefinedColorSpace::Srgb;
    CanvasAlphaMode alphaMode = CanvasAlphaMode::Opaque;
};

class GPUCanvasContext {
public:
    /// The size of the canvas's bitmap.
    GPUCanvasContext(render::VulkanContext& context, uint32_t width, uint32_t height);
    ~GPUCanvasContext();
    GPUCanvasContext(const GPUCanvasContext&) = delete;
    GPUCanvasContext& operator=(const GPUCanvasContext&) = delete;

    /// navigator.gpu.getPreferredCanvasFormat().
    static constexpr TextureFormat preferredFormat() { return TextureFormat::RGBA8Unorm; }

    /// False when the call throws a TypeError, its message in `thrown`.
    bool configure(const CanvasConfiguration& configuration, std::string* thrown = nullptr);
    void unconfigure();
    /// getConfiguration() (nullopt: null).
    const std::optional<CanvasConfiguration>& configuration() const { return configuration_; }
    /// The same texture until the frame ends. Null when not configured: the
    /// call throws an InvalidStateError.
    std::shared_ptr<GPUTexture> getCurrentTexture();

    // --- For the engine ---
    /// The canvas's width or height was set: it is blank again.
    void resize(uint32_t width, uint32_t height);
    uint32_t width() const { return width_; }
    uint32_t height() const { return height_; }
    /// End the frame's drawing, and the image to composite: premultiplied, or
    /// opaque through its view. Empty while the canvas is blank.
    render::LayerImage frameEnd();
    /// Whether a texture was handed out since the last frameEnd().
    bool frameOpen() const { return current_ != nullptr; }
    const render::LayerImage& front() const { return front_; }
    /// Changes with each new front image.
    uint64_t generation() const { return generation_; }
    /// The canvas as RGBA8 rows, top first, alpha premultiplied: what
    /// toDataURL and drawImage take. Waits for the GPU. False when it is blank.
    bool readPixels(std::vector<uint8_t>& rgba);

private:
    void replaceDrawingBuffer();   // expire the current texture, and drop the images

    render::VulkanContext& context_;
    uint32_t width_, height_;
    std::optional<CanvasConfiguration> configuration_;
    std::shared_ptr<GPUDevice> device_;   // that made the images
    std::shared_ptr<TextureImage> images_[2];
    uint32_t back_ = 0;
    std::shared_ptr<GPUTexture> current_;
    render::LayerImage front_;            // images_[1 - back_]
    uint64_t generation_ = 0;
};

} // namespace bro::webgpu
