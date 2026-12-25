#pragma once

// The texture and vertex format tables: what each WebGPU format is in Vulkan
// and what the standard lets it be used for.

#include "webgpu/gpu/capabilities.h"
#include "webgpu/gpu/enums.h"

#include <vulkan/vulkan.h>

#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

namespace bro::webgpu {

enum class TextureFormat : uint8_t {
    Undefined,
    R8Unorm, R8Snorm, R8Uint, R8Sint,
    R16Uint, R16Sint, R16Float, RG8Unorm, RG8Snorm, RG8Uint, RG8Sint,
    R32Uint, R32Sint, R32Float, RG16Uint, RG16Sint, RG16Float,
    RGBA8Unorm, RGBA8UnormSrgb, RGBA8Snorm, RGBA8Uint, RGBA8Sint, BGRA8Unorm, BGRA8UnormSrgb,
    RGB9E5Ufloat, RGB10A2Uint, RGB10A2Unorm, RG11B10Ufloat,
    RG32Uint, RG32Sint, RG32Float, RGBA16Uint, RGBA16Sint, RGBA16Float,
    RGBA32Uint, RGBA32Sint, RGBA32Float,
    R16Unorm, R16Snorm, RG16Unorm, RG16Snorm, RGBA16Unorm, RGBA16Snorm,
    Stencil8, Depth16Unorm, Depth24Plus, Depth24PlusStencil8, Depth32Float, Depth32FloatStencil8,
    BC1RGBAUnorm, BC1RGBAUnormSrgb, BC2RGBAUnorm, BC2RGBAUnormSrgb, BC3RGBAUnorm, BC3RGBAUnormSrgb,
    BC4RUnorm, BC4RSnorm, BC5RGUnorm, BC5RGSnorm, BC6HRGBUfloat, BC6HRGBFloat, BC7RGBAUnorm, BC7RGBAUnormSrgb,
    ETC2RGB8Unorm, ETC2RGB8UnormSrgb, ETC2RGB8A1Unorm, ETC2RGB8A1UnormSrgb, ETC2RGBA8Unorm, ETC2RGBA8UnormSrgb,
    EACR11Unorm, EACR11Snorm, EACRG11Unorm, EACRG11Snorm,
    ASTC4x4Unorm, ASTC4x4UnormSrgb, ASTC5x4Unorm, ASTC5x4UnormSrgb, ASTC5x5Unorm, ASTC5x5UnormSrgb,
    ASTC6x5Unorm, ASTC6x5UnormSrgb, ASTC6x6Unorm, ASTC6x6UnormSrgb, ASTC8x5Unorm, ASTC8x5UnormSrgb,
    ASTC8x6Unorm, ASTC8x6UnormSrgb, ASTC8x8Unorm, ASTC8x8UnormSrgb, ASTC10x5Unorm, ASTC10x5UnormSrgb,
    ASTC10x6Unorm, ASTC10x6UnormSrgb, ASTC10x8Unorm, ASTC10x8UnormSrgb, ASTC10x10Unorm, ASTC10x10UnormSrgb,
    ASTC12x10Unorm, ASTC12x10UnormSrgb, ASTC12x12Unorm, ASTC12x12UnormSrgb,
    Count
};

std::string_view nameOf(TextureFormat format);
std::optional<TextureFormat> parseTextureFormat(std::string_view name);

namespace FormatCap {
inline constexpr uint16_t Renderable = 0x1, Blendable = 0x2, Multisample = 0x4, Resolve = 0x8, StorageWrite = 0x10,
                          StorageRead = 0x20, StorageReadWrite = 0x40;
}
namespace SampleTypeBit {
inline constexpr uint8_t Float = 0x1, UnfilterableFloat = 0x2, Depth = 0x4, Sint = 0x8, Uint = 0x10;
}
namespace FormatAspect {
inline constexpr uint8_t Color = 0x1, Depth = 0x2, Stencil = 0x4;
}

struct FormatInfo {
    std::string_view name;
    VkFormat vk = VK_FORMAT_UNDEFINED;
    uint8_t blockBytes = 0;      // of a colour format's texel block; 0 for depth and stencil (aspectBytes)
    uint8_t blockWidth = 1, blockHeight = 1;
    uint8_t aspects = FormatAspect::Color;
    uint8_t sampleTypes = 0;     // SampleTypeBit, of the colour or depth aspect
    uint8_t channels = 0;
    uint8_t targetCost = 0;      // bytes a sample, for maxColorAttachmentBytesPerSample
    uint8_t targetAlignment = 0;
    uint16_t caps = 0;           // FormatCap
    std::optional<FeatureName> feature;   // the feature it needs

    bool compressed() const { return blockWidth > 1; }
    bool isColor() const { return aspects == FormatAspect::Color; }
    bool hasDepth() const { return (aspects & FormatAspect::Depth) != 0; }
    bool hasStencil() const { return (aspects & FormatAspect::Stencil) != 0; }
};

const FormatInfo& formatInfo(TextureFormat format);

/// The format's capabilities (FormatCap) and sample types on a device with
/// `features`: the table's, plus what the features add.
uint16_t formatCaps(TextureFormat format, const FeatureSet& features);
uint8_t formatSampleTypes(TextureFormat format, const FeatureSet& features);

/// `format` without its "-srgb".
TextureFormat withoutSrgb(TextureFormat format);
inline bool isSrgb(TextureFormat format) { return withoutSrgb(format) != format; }

/// The one aspect `aspect` picks of `format`, as FormatAspect bits (All: all it has).
uint8_t selectAspects(TextureFormat format, TextureAspect aspect);
/// The format a view of that aspect has ("depth24plus" of
/// "depth24plus-stencil8"); Undefined when the format has no such aspect.
TextureFormat aspectFormat(TextureFormat format, TextureAspect aspect);
/// The bytes a texel block takes in a buffer copied to (`toTexture`) or from
/// one aspect of a texture; 0 where the standard forbids that copy.
uint32_t copyBlockBytes(TextureFormat format, uint8_t aspect, bool toTexture);
VkImageAspectFlags vkAspects(uint8_t aspects);

/// The VkFormat of an image of `format` on `physical`: the table's, but for
/// stencil8 and depth24plus-stencil8, which are the first of Vulkan's formats
/// the device draws to.
VkFormat vkImageFormat(VkPhysicalDevice physical, TextureFormat format);

struct VertexFormatInfo {
    VkFormat vk;
    uint8_t bytes;
    uint8_t components;
    ScalarType type;
};
const VertexFormatInfo& vertexFormatInfo(VertexFormat format);

} // namespace bro::webgpu
