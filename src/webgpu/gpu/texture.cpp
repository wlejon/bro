#include "webgpu/gpu/resources.h"

#include "render/vulkan_context.h"
#include "render/vulkan_util.h"

#include <algorithm>
#include <bit>

namespace bro::webgpu {

namespace {

std::string checkTexture(const GPUDevice& device, const TextureDescriptor& d) {
    const Limits& l = device.limits();
    const FormatInfo& f = formatInfo(d.format);
    const uint16_t caps = formatCaps(d.format, device.features());
    const Extent3D& s = d.size;
    if (d.format == TextureFormat::Undefined) return "it has no format";
    if (!device.allows(d.format))
        return std::string(f.name) + " needs the feature " + std::string(nameOf(*f.feature));
    if (d.usage == 0 || (d.usage & ~TextureUsage::All) != 0) return "the usage is not a combination of GPUTextureUsage";
    if (s.width == 0 || s.height == 0 || s.depthOrArrayLayers == 0) return "its size is empty";
    if (d.sampleCount != 1 && d.sampleCount != 4) return "the sample count is neither 1 nor 4";
    uint32_t longest = std::max(s.width, s.height);
    switch (d.dimension) {
    case TextureDimension::D1:
        if (s.width > l.maxTextureDimension1D) return "it is wider than maxTextureDimension1D";
        if (s.height != 1 || s.depthOrArrayLayers != 1) return "a 1d texture has one row";
        if (d.sampleCount != 1) return "a 1d texture has one sample";
        if (f.compressed() || !f.isColor()) return "a 1d texture cannot be " + std::string(f.name);
        longest = 1;
        break;
    case TextureDimension::D2:
        if (longest > l.maxTextureDimension2D) return "it is larger than maxTextureDimension2D";
        if (s.depthOrArrayLayers > l.maxTextureArrayLayers) return "it has more layers than maxTextureArrayLayers";
        break;
    case TextureDimension::D3:
        longest = std::max(longest, s.depthOrArrayLayers);
        if (longest > l.maxTextureDimension3D) return "it is larger than maxTextureDimension3D";
        if (d.sampleCount != 1) return "a 3d texture has one sample";
        if (!f.isColor()) return "a 3d texture cannot be " + std::string(f.name);
        if (f.compressed() && !(f.feature == FeatureName::TextureCompressionBC &&
                                device.has(FeatureName::TextureCompressionBCSliced3D)))
            return "a 3d texture cannot be " + std::string(f.name);
        break;
    }
    if (s.width % f.blockWidth != 0 || s.height % f.blockHeight != 0) return "its size is not whole texel blocks";
    if (d.mipLevelCount == 0 || d.mipLevelCount > static_cast<uint32_t>(std::bit_width(longest)))
        return "a texture of its size cannot have " + std::to_string(d.mipLevelCount) + " mip levels";
    if (d.sampleCount > 1) {
        if (d.mipLevelCount != 1 || s.depthOrArrayLayers != 1) return "a multisampled texture has one level and layer";
        if (!(d.usage & TextureUsage::RenderAttachment)) return "a multisampled texture is a RENDER_ATTACHMENT";
        if (d.usage & TextureUsage::StorageBinding) return "a multisampled texture cannot be a STORAGE_BINDING";
        if (!(caps & FormatCap::Multisample)) return std::string(f.name) + " cannot be multisampled";
    }
    if ((d.usage & TextureUsage::RenderAttachment) &&
        (!(caps & FormatCap::Renderable) || d.dimension == TextureDimension::D1))
        return "it cannot be a RENDER_ATTACHMENT";
    if ((d.usage & TextureUsage::StorageBinding) &&
        !(caps & (FormatCap::StorageWrite | FormatCap::StorageRead | FormatCap::StorageReadWrite)))
        return std::string(f.name) + " cannot be a STORAGE_BINDING";
    for (TextureFormat view : d.viewFormats) {
        if (!device.allows(view) || withoutSrgb(view) != withoutSrgb(d.format))
            return std::string(nameOf(view)) + " is not a view format of " + std::string(f.name);
    }
    return {};
}

VkImageViewType viewType(TextureViewDimension dimension) {
    switch (dimension) {
    case TextureViewDimension::D1: return VK_IMAGE_VIEW_TYPE_1D;
    case TextureViewDimension::D2Array: return VK_IMAGE_VIEW_TYPE_2D_ARRAY;
    case TextureViewDimension::Cube: return VK_IMAGE_VIEW_TYPE_CUBE;
    case TextureViewDimension::CubeArray: return VK_IMAGE_VIEW_TYPE_CUBE_ARRAY;
    case TextureViewDimension::D3: return VK_IMAGE_VIEW_TYPE_3D;
    default: return VK_IMAGE_VIEW_TYPE_2D;
    }
}

bool sameKey(const TextureImage::ViewKey& a, const TextureImage::ViewKey& b) {
    return a.format == b.format && a.type == b.type && a.aspects == b.aspects && a.usage == b.usage &&
           a.opaque == b.opaque && a.range.baseMip == b.range.baseMip && a.range.mips == b.range.mips &&
           a.range.baseLayer == b.range.baseLayer && a.range.layers == b.range.layers;
}

} // namespace

// ---------------------------------------------------------------- TextureImage

std::shared_ptr<TextureImage> TextureImage::create(GPUDevice& device, const TextureDescriptor& d,
                                                   VkImageUsageFlags extraUsage) {
    render::VulkanContext& context = device.context();
    const FormatInfo& f = formatInfo(d.format);
    const bool d3 = d.dimension == TextureDimension::D3;

    VkImageCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    info.imageType = d.dimension == TextureDimension::D1 ? VK_IMAGE_TYPE_1D : d3 ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
    info.format = vkImageFormat(context.physicalDevice(), d.format);
    info.extent = {d.size.width, d.size.height, d3 ? d.size.depthOrArrayLayers : 1u};
    info.mipLevels = d.mipLevelCount;
    info.arrayLayers = d3 ? 1u : d.size.depthOrArrayLayers;
    info.samples = d.sampleCount == 4 ? VK_SAMPLE_COUNT_4_BIT : VK_SAMPLE_COUNT_1_BIT;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    // Always a copy's destination: a subresource is cleared before its first read.
    info.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | extraUsage;
    if (d.usage & TextureUsage::CopySrc) info.usage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    if (d.usage & TextureUsage::TextureBinding) info.usage |= VK_IMAGE_USAGE_SAMPLED_BIT;
    if (d.usage & TextureUsage::StorageBinding) info.usage |= VK_IMAGE_USAGE_STORAGE_BIT;
    if (d.usage & TextureUsage::RenderAttachment)
        info.usage |= f.isColor() ? VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT : VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    if (std::any_of(d.viewFormats.begin(), d.viewFormats.end(), [&](TextureFormat v) { return v != d.format; }))
        info.flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
    if (d.dimension == TextureDimension::D2 && d.sampleCount == 1 && d.size.width == d.size.height &&
        d.size.depthOrArrayLayers >= 6)
        info.flags |= VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
    if (d3 && (d.usage & TextureUsage::RenderAttachment) && context.imageView2DOn3D())
        info.flags |= VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT;

    VkImageFormatProperties props{};
    if (vkGetPhysicalDeviceImageFormatProperties(context.physicalDevice(), info.format, info.imageType, info.tiling,
                                                 info.usage, info.flags, &props) != VK_SUCCESS ||
        !(props.sampleCounts & info.samples) || info.arrayLayers > props.maxArrayLayers || info.extent.width == 0 ||
        info.extent.height == 0 || info.extent.width > props.maxExtent.width ||
        info.extent.height > props.maxExtent.height || info.extent.depth > props.maxExtent.depth ||
        info.mipLevels > props.maxMipLevels)
        return nullptr;

    std::shared_ptr<TextureImage> out(new TextureImage(device));
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkDeviceSize offset = 0;
    if (!context.createImage(info, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, out->image_, memory, offset, out->allocId_)) {
        out->image_ = VK_NULL_HANDLE;
        return nullptr;
    }
    out->format_ = info.format;
    out->aspects_ = render::imageAspectFor(info.format);
    out->mips_ = info.mipLevels;
    out->layers_ = info.arrayLayers;
    const size_t subresources = size_t{info.mipLevels} * info.arrayLayers;
    out->states_.resize(subresources);
    out->initialized_.assign(subresources, 0);
    return out;
}

TextureImage::~TextureImage() {
    if (image_ == VK_NULL_HANDLE) return;
    render::VulkanContext* context = &device_.context();
    std::vector<VkImageView> views;
    for (const auto& [key, view] : views_) views.push_back(view);
    device_.defer([context, image = image_, alloc = allocId_, views = std::move(views)] {
        for (VkImageView view : views) vkDestroyImageView(context->device(), view, nullptr);
        context->destroyImage(image, alloc);
    });
}

VkImageView TextureImage::view(const ViewKey& key) {
    for (const auto& [k, view] : views_)
        if (sameKey(k, key)) return view;
    VkImageViewUsageCreateInfo usage{};
    usage.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO;
    usage.usage = key.usage;
    VkImageViewCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    info.pNext = &usage;
    info.image = image_;
    info.viewType = key.type;
    info.format = key.format;
    if (key.opaque) info.components.a = VK_COMPONENT_SWIZZLE_ONE;
    info.subresourceRange = {key.aspects, key.range.baseMip, key.range.mips, key.range.baseLayer, key.range.layers};
    VkImageView view = VK_NULL_HANDLE;
    if (vkCreateImageView(device_.vk(), &info, nullptr, &view) != VK_SUCCESS) {
        device_.error(ErrorFilter::OutOfMemory, "a texture view could not be made");
        return VK_NULL_HANDLE;
    }
    views_.emplace_back(key, view);
    return view;
}

// ------------------------------------------------------------------ GPUTexture

GPUTexture::GPUTexture(std::shared_ptr<GPUDevice> dev, const TextureDescriptor& d)
    : GPUObject(std::move(dev), "Texture", d.label), desc_(d) {
    if (device().lost()) return;
    if (std::string why = checkTexture(device(), d); !why.empty()) {
        device().validationError("createTexture: " + describe() + ": " + why);
        return;
    }
    image_ = TextureImage::create(device(), d);
    if (!image_) {
        device().error(ErrorFilter::OutOfMemory, "createTexture: the device could not make " + describe());
        return;
    }
    setValid(true);
}

GPUTexture::GPUTexture(std::shared_ptr<GPUDevice> dev, const TextureDescriptor& d, std::shared_ptr<TextureImage> image)
    : GPUObject(std::move(dev), "Texture", d.label), desc_(d), image_(std::move(image)) {
    if (device().lost()) {
        image_.reset();
        return;
    }
    if (std::string why = checkTexture(device(), d); !why.empty()) {
        device().validationError("getCurrentTexture: " + why);
        image_.reset();
        return;
    }
    if (!image_) {
        device().error(ErrorFilter::OutOfMemory, "getCurrentTexture: the device could not make " + describe());
        return;
    }
    setValid(true);
}

GPUTexture::~GPUTexture() { releaseNative(); }

void GPUTexture::releaseNative() { image_.reset(); }

void GPUTexture::destroy() {
    destroyed_ = true;
    releaseNative();
}

Extent3D GPUTexture::mipSize(uint32_t mip) const {
    Extent3D s = desc_.size;
    s.width = std::max(1u, s.width >> mip);
    s.height = std::max(1u, s.height >> mip);
    if (desc_.dimension == TextureDimension::D3) s.depthOrArrayLayers = std::max(1u, s.depthOrArrayLayers >> mip);
    return s;
}

Extent3D GPUTexture::physicalMipSize(uint32_t mip) const {
    const FormatInfo& f = formatInfo(desc_.format);
    Extent3D s = mipSize(mip);
    s.width = (s.width + f.blockWidth - 1) / f.blockWidth * f.blockWidth;
    s.height = (s.height + f.blockHeight - 1) / f.blockHeight * f.blockHeight;
    return s;
}

VkImageLayout GPUTexture::sampledLayout() const {
    if (desc_.usage & TextureUsage::StorageBinding) return VK_IMAGE_LAYOUT_GENERAL;
    return formatInfo(desc_.format).isColor() ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
                                              : VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
}

std::shared_ptr<GPUTextureView> GPUTexture::createView(const TextureViewDescriptor& descriptor) {
    TextureViewDescriptor v = descriptor;
    auto self = std::static_pointer_cast<GPUTexture>(shared_from_this());
    const uint32_t layers = arrayLayers();
    if (v.usage == 0) v.usage = desc_.usage;
    if (v.format == TextureFormat::Undefined) {
        v.format = aspectFormat(desc_.format, v.aspect);
        if (v.format == TextureFormat::Undefined) v.format = desc_.format;
    }
    if (v.dimension == TextureViewDimension::Undefined)
        v.dimension = desc_.dimension == TextureDimension::D1   ? TextureViewDimension::D1
                      : desc_.dimension == TextureDimension::D3 ? TextureViewDimension::D3
                      : layers == 1                             ? TextureViewDimension::D2
                                                                : TextureViewDimension::D2Array;
    if (!v.mipLevelCount) v.mipLevelCount = v.baseMipLevel < desc_.mipLevelCount ? desc_.mipLevelCount - v.baseMipLevel : 0;
    if (!v.arrayLayerCount) {
        switch (v.dimension) {
        case TextureViewDimension::Cube: v.arrayLayerCount = 6; break;
        case TextureViewDimension::D2Array:
        case TextureViewDimension::CubeArray:
            v.arrayLayerCount = v.baseArrayLayer < layers ? layers - v.baseArrayLayer : 0;
            break;
        default: v.arrayLayerCount = 1; break;
        }
    }

    const auto check = [&]() -> std::string {
        const uint32_t mips = *v.mipLevelCount, count = *v.arrayLayerCount;
        const uint16_t caps = formatCaps(v.format, device().features());
        const uint8_t aspects = selectAspects(desc_.format, v.aspect);
        if (!valid()) return "the texture is invalid";
        if (aspects == 0)
            return std::string(nameOf(desc_.format)) + " has no " + std::string(nameOf(v.aspect)) + " aspect";
        if (v.aspect == TextureAspect::All) {
            if (v.format != desc_.format &&
                std::find(desc_.viewFormats.begin(), desc_.viewFormats.end(), v.format) == desc_.viewFormats.end())
                return std::string(nameOf(v.format)) + " is neither the texture's format nor one of its viewFormats";
        } else if (v.format != aspectFormat(desc_.format, v.aspect)) {
            return std::string(nameOf(v.format)) + " is not the format of the " + std::string(nameOf(v.aspect)) +
                   " aspect";
        }
        if (v.usage & ~desc_.usage) return "its usage is not within the texture's";
        if ((v.usage & TextureUsage::RenderAttachment) && !(caps & FormatCap::Renderable))
            return std::string(nameOf(v.format)) + " cannot be a RENDER_ATTACHMENT";
        if ((v.usage & TextureUsage::StorageBinding) &&
            !(caps & (FormatCap::StorageWrite | FormatCap::StorageRead | FormatCap::StorageReadWrite)))
            return std::string(nameOf(v.format)) + " cannot be a STORAGE_BINDING";
        if (mips == 0 || v.baseMipLevel >= desc_.mipLevelCount || mips > desc_.mipLevelCount - v.baseMipLevel)
            return "its mip levels are not the texture's";
        if (count == 0 || v.baseArrayLayer >= layers || count > layers - v.baseArrayLayer)
            return "its array layers are not the texture's";
        if (desc_.sampleCount > 1 && v.dimension != TextureViewDimension::D2)
            return "a view of a multisampled texture is 2d";
        const std::string dimension(nameOf(v.dimension));
        const bool square = desc_.size.width == desc_.size.height;
        bool fits = false;
        switch (v.dimension) {
        case TextureViewDimension::D1: fits = desc_.dimension == TextureDimension::D1 && count == 1; break;
        case TextureViewDimension::D2: fits = desc_.dimension == TextureDimension::D2 && count == 1; break;
        case TextureViewDimension::D2Array: fits = desc_.dimension == TextureDimension::D2; break;
        case TextureViewDimension::Cube:
            fits = desc_.dimension == TextureDimension::D2 && count == 6 && square;
            break;
        case TextureViewDimension::CubeArray:
            fits = desc_.dimension == TextureDimension::D2 && count % 6 == 0 && square;
            break;
        case TextureViewDimension::D3: fits = desc_.dimension == TextureDimension::D3 && count == 1; break;
        case TextureViewDimension::Undefined: break;
        }
        if (!fits) return "a " + dimension + " view of " + std::to_string(count) + " layers does not fit the texture";
        return {};
    };
    const std::string why = device().lost() ? std::string() : check();
    if (!why.empty()) device().validationError("createView of " + describe() + ": " + why);
    return std::make_shared<GPUTextureView>(self, std::move(v), why.empty() && valid() && !device().lost());
}

// -------------------------------------------------------------- GPUTextureView

GPUTextureView::GPUTextureView(std::shared_ptr<GPUTexture> texture, TextureViewDescriptor d, bool isValid)
    : GPUObject(texture->device().shared_from_this(), "TextureView", d.label), texture_(std::move(texture)),
      desc_(std::move(d)) {
    range_ = {desc_.baseMipLevel, desc_.mipLevelCount.value_or(1), desc_.baseArrayLayer,
              desc_.arrayLayerCount.value_or(1)};
    setValid(isValid);
}

VkImageView GPUTextureView::boundView(uint32_t usage) {
    TextureImage* image = texture_->image();
    if (!image) return VK_NULL_HANDLE;
    const uint8_t aspects = selectAspects(texture_->format(), desc_.aspect);
    TextureImage::ViewKey key;
    key.format = aspects == FormatAspect::Color ? formatInfo(desc_.format).vk : image->format();
    key.type = viewType(desc_.dimension);
    key.aspects = vkAspects(aspects);
    key.range = range_;
    key.usage = usage == TextureUsage::StorageBinding ? VK_IMAGE_USAGE_STORAGE_BIT : VK_IMAGE_USAGE_SAMPLED_BIT;
    return image->view(key);
}

VkImageView GPUTextureView::attachmentView(uint32_t slice) {
    TextureImage* image = texture_->image();
    if (!image) return VK_NULL_HANDLE;
    const bool color = formatInfo(texture_->format()).isColor();
    TextureImage::ViewKey key;
    key.format = color ? formatInfo(desc_.format).vk : image->format();
    key.aspects = image->aspects();
    key.range = range_;
    if (texture_->dimension() == TextureDimension::D3) key.range.baseLayer = slice;
    key.usage = color ? VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT : VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    return image->view(key);
}

// ------------------------------------------------------------------ GPUSampler

GPUSampler::GPUSampler(std::shared_ptr<GPUDevice> dev, const SamplerDescriptor& d)
    : GPUObject(std::move(dev), "Sampler", d.label) {
    comparison_ = d.compare != CompareFunction::Undefined;
    filtering_ = d.magFilter == FilterMode::Linear || d.minFilter == FilterMode::Linear ||
                 d.mipmapFilter == FilterMode::Linear;
    if (device().lost()) return;
    const char* why = nullptr;
    if (!(d.lodMinClamp >= 0.0f)) why = "lodMinClamp is negative";
    else if (!(d.lodMaxClamp >= d.lodMinClamp)) why = "lodMaxClamp is less than lodMinClamp";
    else if (d.maxAnisotropy < 1) why = "maxAnisotropy is less than 1";
    else if (d.maxAnisotropy > 1 && (d.magFilter != FilterMode::Linear || d.minFilter != FilterMode::Linear ||
                                     d.mipmapFilter != FilterMode::Linear))
        why = "anisotropy needs every filter linear";
    if (why) {
        device().validationError("createSampler: " + describe() + ": " + why);
        return;
    }
    const auto address = [](AddressMode mode) {
        return mode == AddressMode::Repeat         ? VK_SAMPLER_ADDRESS_MODE_REPEAT
               : mode == AddressMode::MirrorRepeat ? VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT
                                                   : VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    };
    const auto filter = [](FilterMode mode) { return mode == FilterMode::Linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST; };
    render::VulkanContext& context = device().context();
    VkSamplerCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    info.magFilter = filter(d.magFilter);
    info.minFilter = filter(d.minFilter);
    info.mipmapMode =
        d.mipmapFilter == FilterMode::Linear ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
    info.addressModeU = address(d.addressModeU);
    info.addressModeV = address(d.addressModeV);
    info.addressModeW = address(d.addressModeW);
    info.anisotropyEnable = d.maxAnisotropy > 1 && context.features().samplerAnisotropy ? VK_TRUE : VK_FALSE;
    info.maxAnisotropy = static_cast<float>(d.maxAnisotropy);
    info.compareEnable = comparison_ ? VK_TRUE : VK_FALSE;
    // CompareFunction's order is VkCompareOp's, after Undefined.
    if (comparison_) info.compareOp = static_cast<VkCompareOp>(static_cast<int>(d.compare) - 1);
    info.minLod = d.lodMinClamp;
    info.maxLod = d.lodMaxClamp;
    if (!comparison_ || context.comparisonSamplers()) sampler_ = context.sampler(info);
    if (sampler_ == VK_NULL_HANDLE) {
        device().error(ErrorFilter::Internal, "createSampler: the device could not make " + describe());
        return;
    }
    setValid(true);
}

// ----------------------------------------------------------------- GPUQuerySet

GPUQuerySet::GPUQuerySet(std::shared_ptr<GPUDevice> dev, const QuerySetDescriptor& d)
    : GPUObject(std::move(dev), "QuerySet", d.label), type_(d.type), count_(d.count) {
    if (device().lost()) return;
    constexpr uint32_t kMaxQueries = 4096;
    if (count_ > kMaxQueries) {
        device().validationError("createQuerySet: " + describe() + ": more than " + std::to_string(kMaxQueries) +
                                 " queries");
        return;
    }
    if (type_ == QueryType::Timestamp && !device().has(FeatureName::TimestampQuery)) {
        device().validationError("createQuerySet: " + describe() + ": timestamps need the feature timestamp-query");
        return;
    }
    VkQueryPoolCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
    info.queryType = type_ == QueryType::Occlusion ? VK_QUERY_TYPE_OCCLUSION : VK_QUERY_TYPE_TIMESTAMP;
    info.queryCount = std::max(1u, count_);
    if (vkCreateQueryPool(device().vk(), &info, nullptr, &pool_) != VK_SUCCESS) {
        pool_ = VK_NULL_HANDLE;
        device().error(ErrorFilter::OutOfMemory, "createQuerySet: the device could not make " + describe());
        return;
    }
    written_.assign(count_, 0);
    setValid(true);
}

GPUQuerySet::~GPUQuerySet() { releaseNative(); }

void GPUQuerySet::releaseNative() {
    if (pool_ == VK_NULL_HANDLE) return;
    const VkDevice vk = device().vk();
    device().defer([vk, pool = pool_] { vkDestroyQueryPool(vk, pool, nullptr); });
    pool_ = VK_NULL_HANDLE;
}

void GPUQuerySet::destroy() {
    destroyed_ = true;
    releaseNative();
}

} // namespace bro::webgpu
