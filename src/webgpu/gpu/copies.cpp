#include "webgpu/gpu/copies.h"

#include <algorithm>

namespace bro::webgpu {

std::string checkTextureCopy(const GPUDevice& device, const TexelCopyTextureInfo& info, const Extent3D& size,
                             uint32_t usage) {
    std::string why;
    if (!device.usable(info.texture.get(), "the texture", why)) return why;
    const GPUTexture& t = *info.texture;
    const FormatInfo& f = formatInfo(t.format());
    if (!(t.usage() & usage))
        return t.describe() + " was made without " + (usage == TextureUsage::CopySrc ? "COPY_SRC" : "COPY_DST");
    if (info.mipLevel >= t.mipLevelCount()) return t.describe() + " has no mip level " + std::to_string(info.mipLevel);
    if (selectAspects(t.format(), info.aspect) == 0)
        return t.describe() + " has no " + std::string(nameOf(info.aspect)) + " aspect";
    if (info.origin.x % f.blockWidth != 0 || info.origin.y % f.blockHeight != 0)
        return "the origin is not at a texel block's corner";
    if (size.width % f.blockWidth != 0 || size.height % f.blockHeight != 0) return "the size is not whole texel blocks";
    const Extent3D mip = t.physicalMipSize(info.mipLevel);
    const auto past = [](uint32_t origin, uint32_t extent, uint32_t limit) {
        return uint64_t{origin} + extent > limit;
    };
    if (past(info.origin.x, size.width, mip.width) || past(info.origin.y, size.height, mip.height) ||
        past(info.origin.z, size.depthOrArrayLayers, mip.depthOrArrayLayers))
        return "the copy runs past the mip level's edge";
    if ((!f.isColor() || t.sampleCount() > 1) &&
        (info.origin.x != 0 || info.origin.y != 0 || size.width != mip.width || size.height != mip.height))
        return "a depth, stencil or multisampled texture is copied whole";
    return {};
}

std::string checkLinearTextureCopy(const GPUDevice& device, const TexelCopyTextureInfo& info, const Extent3D& size,
                                   uint32_t usage, bool toTexture) {
    if (std::string why = checkTextureCopy(device, info, size, usage); !why.empty()) return why;
    const GPUTexture& t = *info.texture;
    if (t.sampleCount() > 1) return "a multisampled texture is not copied from or to linear data";
    if (copyBlockBytes(t.format(), selectAspects(t.format(), info.aspect), toTexture) == 0)
        return "aspect \"" + std::string(nameOf(info.aspect)) + "\" of " + std::string(nameOf(t.format())) +
               " is not copied " + (toTexture ? "from" : "to") + " linear data";
    return {};
}

LinearSize checkLinearLayout(const TexelCopyBufferLayout& layout, uint64_t byteSize, const TexelCopyTextureInfo& info,
                             const Extent3D& size, bool toTexture) {
    LinearSize out;
    const TextureFormat format = info.texture->format();
    const FormatInfo& f = formatInfo(format);
    const uint64_t rowBytes =
        uint64_t{size.width / f.blockWidth} * copyBlockBytes(format, selectAspects(format, info.aspect), toTexture);
    const uint32_t rows = size.height / f.blockHeight;
    if (!layout.bytesPerRow && (rows > 1 || size.depthOrArrayLayers > 1)) {
        out.error = "bytesPerRow is needed for more than one row";
        return out;
    }
    if (!layout.rowsPerImage && size.depthOrArrayLayers > 1) {
        out.error = "rowsPerImage is needed for more than one layer";
        return out;
    }
    if (layout.bytesPerRow && *layout.bytesPerRow < rowBytes) {
        out.error = "bytesPerRow is less than a row's " + std::to_string(rowBytes) + " bytes";
        return out;
    }
    if (layout.rowsPerImage && *layout.rowsPerImage < rows) {
        out.error = "rowsPerImage is less than the copy's " + std::to_string(rows);
        return out;
    }
    const uint64_t perRow = layout.bytesPerRow.value_or(0), perImage = perRow * layout.rowsPerImage.value_or(0);
    uint64_t bytes = 0;
    if (size.depthOrArrayLayers > 0) {
        // (Both factors are 32 bits, the product of three may not fit.)
        const uint64_t layers = size.depthOrArrayLayers - 1;
        if (perImage != 0 && layers > UINT64_MAX / 2 / perImage) {
            out.error = "the copy is too large";
            return out;
        }
        bytes = perImage * layers;
        if (rows > 0) bytes += perRow * (rows - 1) + rowBytes;
    }
    if (layout.offset > byteSize || bytes > byteSize - layout.offset) {
        out.error = "the copy's " + std::to_string(bytes) + " bytes at " + std::to_string(layout.offset) +
                    " run past the data's " + std::to_string(byteSize);
        return out;
    }
    out.rowBytes = static_cast<uint32_t>(rowBytes);
    out.rows = rows;
    out.bytes = bytes;
    return out;
}

SubresourceRange rangeOf(const TextureCopy& c, const Extent3D& size) {
    if (c.texture->dimension() == TextureDimension::D3) return {c.mip, 1, 0, 1};
    return {c.mip, 1, c.origin.z, size.depthOrArrayLayers};
}

bool coversWhole(const TextureCopy& c, const Extent3D& size) {
    const Extent3D mip = c.texture->physicalMipSize(c.mip);
    return c.aspects == formatInfo(c.texture->format()).aspects && c.origin.x == 0 && c.origin.y == 0 &&
           size.width == mip.width && size.height == mip.height &&
           (c.texture->dimension() != TextureDimension::D3 ||
            (c.origin.z == 0 && size.depthOrArrayLayers == mip.depthOrArrayLayers));
}

VkImageSubresourceLayers vkLayers(const TextureCopy& c, const Extent3D& size) {
    const SubresourceRange r = rangeOf(c, size);
    return {vkAspects(c.aspects), r.baseMip, r.baseLayer, r.layers};
}

VkOffset3D vkOffset(const TextureCopy& c) {
    const bool d3 = c.texture->dimension() == TextureDimension::D3;
    return {static_cast<int32_t>(c.origin.x), static_cast<int32_t>(c.origin.y),
            d3 ? static_cast<int32_t>(c.origin.z) : 0};
}

VkExtent3D vkExtent(const TextureCopy& c, const Extent3D& size) {
    const Extent3D mip = c.texture->mipSize(c.mip);
    return {std::min(size.width, mip.width - c.origin.x), std::min(size.height, mip.height - c.origin.y),
            c.texture->dimension() == TextureDimension::D3 ? size.depthOrArrayLayers : 1u};
}

VkBufferImageCopy vkRegion(const TextureCopy& c, const Extent3D& size, uint64_t offset, uint32_t bytesPerRow,
                           uint32_t rowsPerImage, bool toTexture) {
    const FormatInfo& f = formatInfo(c.texture->format());
    VkBufferImageCopy r{};
    r.bufferOffset = offset;
    r.bufferRowLength = bytesPerRow / copyBlockBytes(c.texture->format(), c.aspects, toTexture) * f.blockWidth;
    r.bufferImageHeight = rowsPerImage * f.blockHeight;
    r.imageSubresource = vkLayers(c, size);
    r.imageOffset = vkOffset(c);
    r.imageExtent = vkExtent(c, size);
    return r;
}

} // namespace bro::webgpu
