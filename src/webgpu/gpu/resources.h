#pragma once

// GPUBuffer, GPUTexture, GPUTextureView, GPUSampler and GPUQuerySet.

#include "webgpu/gpu/device.h"
#include "webgpu/gpu/state.h"

#include <vulkan/vulkan.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace bro::webgpu {

/// GPUBuffer. A MAP_READ or MAP_WRITE buffer is host memory the GPU reaches,
/// so mapping it copies nothing; a buffer mapped at creation without either
/// is written through a staging buffer, copied by unmap().
///
/// The memory getMappedRange() answers stays readable until the end of the
/// frame unmap() or destroy() is called in, but is the GPU's from then on: a
/// binding detaches the ArrayBuffers it made of it before calling either.
class GPUBuffer final : public GPUObject {
public:
    GPUBuffer(std::shared_ptr<GPUDevice> device, const BufferDescriptor& descriptor);
    ~GPUBuffer() override;

    uint64_t size() const { return size_; }
    uint32_t usage() const { return usage_; }
    BufferMapState mapState() const { return mapState_; }

    /// The promise's end: Resolved, OperationError (with a device error), or
    /// AbortError (unmapped, destroyed or lost while it waited).
    using MapCallback = std::function<void(PromiseStatus, const std::string&)>;
    void mapAsync(uint32_t mode, uint64_t offset, std::optional<uint64_t> size, MapCallback done);

    struct MappedRange {
        void* data = nullptr;   // null: the call throws an OperationError
        uint64_t size = 0;
    };
    MappedRange getMappedRange(uint64_t offset, std::optional<uint64_t> size, std::string* thrown = nullptr);
    void unmap();
    void destroy();
    bool destroyed() const { return destroyed_; }

    void releaseNative() override;

    // --- For the module's own classes ---
    bool mappedAtCreation();   // maps it; false without memory
    VkBuffer vk() const { return buffer_; }
    uint64_t allocatedSize() const { return allocated_; }
    AccessState& state() { return state_; }
    /// The buffer reads zero until written: true until something has cleared or wholly written it.
    bool needsClear() const { return needsClear_; }
    void setCleared() { needsClear_ = false; }

private:
    void finishMap(uint64_t serial, bool ok);
    void endPendingMap(PromiseStatus status, const std::string& message);
    void releaseStaging();

    uint64_t size_ = 0;
    uint64_t allocated_ = 0;
    uint32_t usage_ = 0;
    VkBuffer buffer_ = VK_NULL_HANDLE;
    uint64_t allocId_ = 0;
    void* host_ = nullptr;          // a mappable buffer's memory
    bool needsClear_ = true;
    bool destroyed_ = false;
    AccessState state_;

    BufferMapState mapState_ = BufferMapState::Unmapped;
    uint32_t mapMode_ = 0;
    uint64_t mapOffset_ = 0, mapSize_ = 0;
    uint64_t mapSerial_ = 0;
    MapCallback pendingMap_;
    std::vector<std::pair<uint64_t, uint64_t>> ranges_;   // handed out: begin, end

    // mappedAtCreation without host memory of its own.
    VkBuffer staging_ = VK_NULL_HANDLE;
    uint64_t stagingAlloc_ = 0;
    void* stagingHost_ = nullptr;
    std::unique_ptr<uint8_t[]> shadow_;   // an invalid buffer's, written and dropped
};

/// A texture's VkImage, its subresources' states, and the views made of it.
/// Apart from GPUTexture because a canvas hands the same image out again.
class TextureImage {
public:
    /// Null without memory for it.
    static std::shared_ptr<TextureImage> create(GPUDevice& device, const TextureDescriptor& descriptor,
                                                VkImageUsageFlags extraUsage = 0);
    ~TextureImage();
    TextureImage(const TextureImage&) = delete;
    TextureImage& operator=(const TextureImage&) = delete;

    struct ViewKey {
        VkFormat format = VK_FORMAT_UNDEFINED;
        VkImageViewType type = VK_IMAGE_VIEW_TYPE_2D;
        VkImageAspectFlags aspects = VK_IMAGE_ASPECT_COLOR_BIT;
        SubresourceRange range;   // of a 3D image's 2D view, its slices
        VkImageUsageFlags usage = 0;
        bool opaque = false;      // alpha reads one
    };
    VkImageView view(const ViewKey& key);

    VkImage vk() const { return image_; }
    VkFormat format() const { return format_; }
    VkImageAspectFlags aspects() const { return aspects_; }
    uint32_t mips() const { return mips_; }
    /// Array layers (a 3D texture has one).
    uint32_t layers() const { return layers_; }
    uint32_t index(uint32_t mip, uint32_t layer) const { return layer * mips_ + mip; }
    SubresourceState& state(uint32_t subresource) { return states_[subresource]; }
    /// Whether the subresource has contents; without, it reads zero and is
    /// cleared before a use that could tell.
    bool initialized(uint32_t subresource) const { return initialized_[subresource] != 0; }
    void setInitialized(uint32_t subresource, bool on) { initialized_[subresource] = on ? 1 : 0; }

private:
    explicit TextureImage(GPUDevice& device) : device_(device) {}

    GPUDevice& device_;
    VkImage image_ = VK_NULL_HANDLE;
    uint64_t allocId_ = 0;
    VkFormat format_ = VK_FORMAT_UNDEFINED;
    VkImageAspectFlags aspects_ = 0;
    uint32_t mips_ = 1, layers_ = 1;
    std::vector<SubresourceState> states_;
    std::vector<uint8_t> initialized_;
    std::vector<std::pair<ViewKey, VkImageView>> views_;
};

class GPUTexture final : public GPUObject {
public:
    GPUTexture(std::shared_ptr<GPUDevice> device, const TextureDescriptor& descriptor);
    /// A canvas's current texture, over an image the canvas keeps.
    GPUTexture(std::shared_ptr<GPUDevice> device, const TextureDescriptor& descriptor,
               std::shared_ptr<TextureImage> image);
    ~GPUTexture() override;

    uint32_t width() const { return desc_.size.width; }
    uint32_t height() const { return desc_.size.height; }
    uint32_t depthOrArrayLayers() const { return desc_.size.depthOrArrayLayers; }
    uint32_t mipLevelCount() const { return desc_.mipLevelCount; }
    uint32_t sampleCount() const { return desc_.sampleCount; }
    TextureDimension dimension() const { return desc_.dimension; }
    TextureFormat format() const { return desc_.format; }
    uint32_t usage() const { return desc_.usage; }

    std::shared_ptr<GPUTextureView> createView(const TextureViewDescriptor& descriptor = {});
    void destroy();
    bool destroyed() const { return destroyed_; }

    void releaseNative() override;

    // --- For the module's own classes ---
    const TextureDescriptor& descriptor() const { return desc_; }
    TextureImage* image() const { return image_.get(); }
    uint32_t arrayLayers() const { return desc_.dimension == TextureDimension::D3 ? 1 : desc_.size.depthOrArrayLayers; }
    /// The size of a mip level, `depthOrArrayLayers` its depth in a 3D texture.
    Extent3D mipSize(uint32_t mip) const;
    /// The same rounded up to whole texel blocks.
    Extent3D physicalMipSize(uint32_t mip) const;
    /// The layout it is sampled in: a storage texture's stays GENERAL, as a
    /// scope may read it both ways.
    VkImageLayout sampledLayout() const;

private:
    TextureDescriptor desc_;
    std::shared_ptr<TextureImage> image_;
    bool destroyed_ = false;
};

class GPUTextureView final : public GPUObject {
public:
    /// `descriptor` resolved: every member has a value.
    GPUTextureView(std::shared_ptr<GPUTexture> texture, TextureViewDescriptor descriptor, bool valid);

    // --- For the module's own classes ---
    GPUTexture& texture() const { return *texture_; }
    const std::shared_ptr<GPUTexture>& texturePtr() const { return texture_; }
    TextureFormat format() const { return desc_.format; }
    TextureViewDimension dimension() const { return desc_.dimension; }
    uint32_t usage() const { return desc_.usage; }
    TextureAspect aspect() const { return desc_.aspect; }
    const SubresourceRange& range() const { return range_; }
    /// The view for a texture or storage texture binding; null once destroyed.
    VkImageView boundView(uint32_t usage);
    /// The view for an attachment (`slice` of a 3D texture).
    VkImageView attachmentView(uint32_t slice);

private:
    std::shared_ptr<GPUTexture> texture_;
    TextureViewDescriptor desc_;
    SubresourceRange range_;
};

class GPUSampler final : public GPUObject {
public:
    GPUSampler(std::shared_ptr<GPUDevice> device, const SamplerDescriptor& descriptor);

    VkSampler vk() const { return sampler_; }
    bool comparison() const { return comparison_; }
    bool filtering() const { return filtering_; }

private:
    VkSampler sampler_ = VK_NULL_HANDLE;   // the context's (VulkanContext::sampler)
    bool comparison_ = false;
    bool filtering_ = false;
};

class GPUQuerySet final : public GPUObject {
public:
    GPUQuerySet(std::shared_ptr<GPUDevice> device, const QuerySetDescriptor& descriptor);
    ~GPUQuerySet() override;

    QueryType type() const { return type_; }
    uint32_t count() const { return count_; }
    void destroy();
    bool destroyed() const { return destroyed_; }

    void releaseNative() override;

    // --- For the module's own classes ---
    VkQueryPool vk() const { return pool_; }
    /// Whether a query has been written, in the commands recorded so far; one never written resolves to zero.
    bool written(uint32_t index) const { return written_[index] != 0; }
    void setWritten(uint32_t index) { written_[index] = 1; }

private:
    QueryType type_;
    uint32_t count_ = 0;
    VkQueryPool pool_ = VK_NULL_HANDLE;
    std::vector<uint8_t> written_;
    bool destroyed_ = false;
};

} // namespace bro::webgpu
