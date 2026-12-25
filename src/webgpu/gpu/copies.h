#pragma once

// The standard's rules for copies between buffers and textures, and their
// Vulkan regions: shared by the command encoder and the queue's writes.

#include "webgpu/gpu/commands.h"

#include <cstdint>
#include <string>

namespace bro::webgpu {

/// The texture side: valid, of `usage`, and the box within the mip level.
/// Empty, or what is wrong.
std::string checkTextureCopy(const GPUDevice& device, const TexelCopyTextureInfo& info, const Extent3D& size,
                             uint32_t usage);
/// The same for a copy from or to linear data: one aspect, one sample, a
/// format that may be copied that way.
std::string checkLinearTextureCopy(const GPUDevice& device, const TexelCopyTextureInfo& info, const Extent3D& size,
                                   uint32_t usage, bool toTexture);

struct LinearSize {
    std::string error;          // empty: the rest is set
    uint32_t rowBytes = 0;      // of one row of blocks, without padding
    uint32_t rows = 0;          // of blocks, in one image
    uint64_t bytes = 0;         // from the layout's offset to the last byte
};
/// The linear side: whether `layout` holds `size` of `info`'s texels within
/// `byteSize` bytes.
LinearSize checkLinearLayout(const TexelCopyBufferLayout& layout, uint64_t byteSize, const TexelCopyTextureInfo& info,
                             const Extent3D& size, bool toTexture);

inline TextureCopy textureCopy(const TexelCopyTextureInfo& info) {
    return {info.texture.get(), info.mipLevel, info.origin, selectAspects(info.texture->format(), info.aspect)};
}

inline bool isEmpty(const Extent3D& s) { return s.width == 0 || s.height == 0 || s.depthOrArrayLayers == 0; }

/// The mip level and layers it touches.
SubresourceRange rangeOf(const TextureCopy& copy, const Extent3D& size);
/// Whether it writes every texel of those.
bool coversWhole(const TextureCopy& copy, const Extent3D& size);

VkImageSubresourceLayers vkLayers(const TextureCopy& copy, const Extent3D& size);
VkOffset3D vkOffset(const TextureCopy& copy);
/// The box in texels, no further than the mip level's edge (a compressed copy is in whole blocks).
VkExtent3D vkExtent(const TextureCopy& copy, const Extent3D& size);
/// `bytesPerRow` and `rowsPerImage`: 0 for tight.
VkBufferImageCopy vkRegion(const TextureCopy& copy, const Extent3D& size, uint64_t offset, uint32_t bytesPerRow,
                           uint32_t rowsPerImage, bool toTexture);

} // namespace bro::webgpu
