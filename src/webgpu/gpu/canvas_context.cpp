#include "webgpu/gpu/canvas_context.h"

#include "render/vulkan_context.h"
#include "render/vulkan_util.h"
#include "webgpu/gpu/executor.h"
#include "webgpu/gpu/half.h"

#include <algorithm>
#include <cstring>
#include <utility>

namespace bro::webgpu {

namespace {

// Whatever composites it reads it unseen by the image's state: every stage is
// noted, so the next drawing to it waits for them all.
constexpr Access kComposite{VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT, false};
constexpr SubresourceRange kWhole{0, 1, 0, 1};

} // namespace

GPUCanvasContext::GPUCanvasContext(render::VulkanContext& context, uint32_t width, uint32_t height)
    : context_(context), width_(width), height_(height) {}

GPUCanvasContext::~GPUCanvasContext() { replaceDrawingBuffer(); }

void GPUCanvasContext::replaceDrawingBuffer() {
    if (current_) current_->destroy();
    current_.reset();
    for (auto& image : images_) image.reset();
    if (front_) ++generation_;
    front_ = {};
}

bool GPUCanvasContext::configure(const CanvasConfiguration& c, std::string* thrown) {
    std::string why;
    if (!c.device) why = "there is no device";
    else if (c.format != TextureFormat::RGBA8Unorm && c.format != TextureFormat::BGRA8Unorm &&
             c.format != TextureFormat::RGBA16Float)
        why = std::string(nameOf(c.format)) + " is not a canvas's format";
    for (TextureFormat view : c.viewFormats)
        if (why.empty() && !c.device->allows(view)) why = std::string(nameOf(view)) + " needs a feature the device has not";
    if (!why.empty()) {
        if (thrown) *thrown = "configure: " + why;
        return false;
    }
    replaceDrawingBuffer();
    configuration_ = c;
    device_ = c.device;
    // (What else is wrong with the texture is reported when there is one.)
    for (TextureFormat view : c.viewFormats)
        if (withoutSrgb(view) != withoutSrgb(c.format)) {
            c.device->validationError("configure: " + std::string(nameOf(view)) + " is not a view format of " +
                                      std::string(nameOf(c.format)));
            break;
        }
    return true;
}

void GPUCanvasContext::unconfigure() {
    replaceDrawingBuffer();
    configuration_.reset();
    device_.reset();
}

void GPUCanvasContext::resize(uint32_t width, uint32_t height) {
    width_ = width;
    height_ = height;
    replaceDrawingBuffer();
}

std::shared_ptr<GPUTexture> GPUCanvasContext::getCurrentTexture() {
    if (!configuration_) return nullptr;
    if (current_) return current_;
    TextureDescriptor d;
    d.label = "canvas";
    d.size = {width_, height_, 1};
    d.format = configuration_->format;
    d.usage = configuration_->usage;
    d.viewFormats = configuration_->viewFormats;
    std::shared_ptr<TextureImage>& image = images_[back_];
    if (!image && !device_->lost())
        image = TextureImage::create(*device_, d, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
    if (image) image->setInitialized(0, false);
    current_ = std::make_shared<GPUTexture>(device_, d, image);
    return current_;
}

render::LayerImage GPUCanvasContext::frameEnd() {
    if (!current_) return front_;
    const std::shared_ptr<GPUTexture> texture = std::move(current_);
    current_.reset();
    const std::shared_ptr<TextureImage> image = images_[back_];
    const VkCommandBuffer cmd = texture->valid() && texture->image() ? device_->queue()->commands() : VK_NULL_HANDLE;
    if (cmd == VK_NULL_HANDLE) {
        // Destroyed by the script, invalid or on a lost device: nothing was drawn.
        texture->destroy();
        if (!device_->lost()) {
            if (front_) ++generation_;
            front_ = {};
        }
        return front_;
    }
    ResourceRecorder resources(*device_, cmd);
    resources.useTexture(*texture, kWhole, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, kComposite);
    resources.flush();
    device_->queue()->flush();
    texture->destroy();

    TextureImage::ViewKey key;
    key.format = image->format();
    key.usage = VK_IMAGE_USAGE_SAMPLED_BIT;
    key.opaque = configuration_->alphaMode == CanvasAlphaMode::Opaque;
    VkSamplerCreateInfo sampler{};
    sampler.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    sampler.magFilter = sampler.minFilter = VK_FILTER_LINEAR;
    sampler.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    sampler.addressModeU = sampler.addressModeV = sampler.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;

    front_ = {};
    front_.image = image->vk();
    front_.view = image->view(key);
    front_.sampler = context_.sampler(sampler);
    front_.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    front_.format = image->format();
    front_.width = width_;
    front_.height = height_;
    ++generation_;
    back_ = 1 - back_;
    return front_;
}

bool GPUCanvasContext::readPixels(std::vector<uint8_t>& rgba) {
    // What is being drawn, or what was drawn last.
    const bool drawing = current_ && current_->image();
    if (!drawing && !front_) return false;
    const VkCommandBuffer cmd = device_->queue()->commands();
    if (cmd == VK_NULL_HANDLE) return false;
    TextureImage& image = *images_[drawing ? back_ : 1 - back_];
    const bool wide = image.format() == VK_FORMAT_R16G16B16A16_SFLOAT;
    const uint64_t pixels = uint64_t{width_} * height_, bytes = pixels * (wide ? 8 : 4);

    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkDeviceSize offset = 0;
    uint64_t allocation = 0;
    void* mapped = nullptr;
    if (!context_.createBuffer(bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                               VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, buffer,
                               memory, offset, allocation, mapped) ||
        !mapped)
        return false;

    if (drawing) ResourceRecorder(*device_, cmd).initTexture(*current_, kWhole);
    BarrierBatch barriers;
    barriers.image(image, kWhole, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                   {VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT, false});
    barriers.flush(cmd);
    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {width_, height_, 1};
    vkCmdCopyImageToBuffer(cmd, image.vk(), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buffer, 1, &region);
    render::cmdMemoryBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                             VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
    if (!drawing) {
        barriers.image(image, kWhole, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, kComposite);
        barriers.flush(cmd);
    }
    const bool ok = context_.queue().wait(device_->queue()->flush());
    if (ok) {
        const bool opaque = configuration_->alphaMode == CanvasAlphaMode::Opaque;
        const bool bgra = image.format() == VK_FORMAT_B8G8R8A8_UNORM;
        rgba.resize(static_cast<size_t>(pixels * 4));
        const auto* in = static_cast<const uint8_t*>(mapped);
        for (size_t i = 0; i < static_cast<size_t>(pixels); ++i) {
            uint8_t* out = &rgba[i * 4];
            if (wide) {
                uint16_t half[4];
                std::memcpy(half, in + i * 8, 8);
                for (int c = 0; c < 4; ++c) {
                    const float v = fromHalf(half[c]);
                    out[c] = v > 0.0f ? static_cast<uint8_t>(std::min(v, 1.0f) * 255.0f + 0.5f) : uint8_t{0};
                }
            } else {
                std::memcpy(out, in + i * 4, 4);
                if (bgra) std::swap(out[0], out[2]);
            }
            if (opaque) out[3] = 255;
        }
    }
    render::VulkanContext* context = &context_;
    device_->defer([context, buffer, allocation] { context->destroyBuffer(buffer, allocation); });
    return ok;
}

} // namespace bro::webgpu
