#include "webgpu/gpu/formats.h"

#include <iterator>

namespace bro::webgpu {

namespace {

constexpr uint16_t kR = FormatCap::Renderable, kB = FormatCap::Blendable, kM = FormatCap::Multisample,
                   kV = FormatCap::Resolve, kSW = FormatCap::StorageWrite, kSR = FormatCap::StorageRead,
                   kSRW = FormatCap::StorageReadWrite;
constexpr uint16_t kDraw = kR | kB | kM | kV;      // drawn to, blended, multisampled and resolved
constexpr uint16_t kStore = kSW | kSR;
constexpr uint8_t kFlt = SampleTypeBit::Float | SampleTypeBit::UnfilterableFloat;
constexpr uint8_t kUnf = SampleTypeBit::UnfilterableFloat;
constexpr uint8_t kDep = SampleTypeBit::Depth | SampleTypeBit::UnfilterableFloat;
constexpr uint8_t kSint = SampleTypeBit::Sint, kUint = SampleTypeBit::Uint;
constexpr uint8_t kC = FormatAspect::Color, kD = FormatAspect::Depth, kS = FormatAspect::Stencil;
constexpr auto kNo = std::nullopt;

constexpr FormatInfo color(std::string_view name, VkFormat vk, uint8_t bytes, uint8_t samples, uint8_t channels,
                           uint8_t cost, uint8_t align, uint16_t caps) {
    return {name, vk, bytes, 1, 1, kC, samples, channels, cost, align, caps, kNo};
}
constexpr FormatInfo tier1(std::string_view name, VkFormat vk, uint8_t bytes, uint8_t channels) {
    return {name,     vk,    bytes, 1, 1, kC, kFlt, channels, bytes, 2, kR | kB | kM | kStore,
            FeatureName::TextureFormatsTier1};
}
constexpr FormatInfo block(std::string_view name, VkFormat vk, uint8_t bytes, uint8_t w, uint8_t h, uint8_t channels,
                           FeatureName feature) {
    return {name, vk, bytes, w, h, kC, kFlt, channels, 0, 0, 0, feature};
}
constexpr FormatInfo bc(std::string_view name, VkFormat vk, uint8_t bytes, uint8_t channels) {
    return block(name, vk, bytes, 4, 4, channels, FeatureName::TextureCompressionBC);
}
constexpr FormatInfo etc(std::string_view name, VkFormat vk, uint8_t bytes, uint8_t channels) {
    return block(name, vk, bytes, 4, 4, channels, FeatureName::TextureCompressionETC2);
}
constexpr FormatInfo astc(std::string_view name, VkFormat vk, uint8_t w, uint8_t h) {
    return block(name, vk, 16, w, h, 4, FeatureName::TextureCompressionASTC);
}

// In TextureFormat's order.
constexpr FormatInfo kFormats[] = {
    {},
    color("r8unorm", VK_FORMAT_R8_UNORM, 1, kFlt, 1, 1, 1, kDraw),
    color("r8snorm", VK_FORMAT_R8_SNORM, 1, kFlt, 1, 1, 1, 0),
    color("r8uint", VK_FORMAT_R8_UINT, 1, kUint, 1, 1, 1, kR | kM),
    color("r8sint", VK_FORMAT_R8_SINT, 1, kSint, 1, 1, 1, kR | kM),
    color("r16uint", VK_FORMAT_R16_UINT, 2, kUint, 1, 2, 2, kR | kM),
    color("r16sint", VK_FORMAT_R16_SINT, 2, kSint, 1, 2, 2, kR | kM),
    color("r16float", VK_FORMAT_R16_SFLOAT, 2, kFlt, 1, 2, 2, kDraw),
    color("rg8unorm", VK_FORMAT_R8G8_UNORM, 2, kFlt, 2, 2, 1, kDraw),
    color("rg8snorm", VK_FORMAT_R8G8_SNORM, 2, kFlt, 2, 2, 1, 0),
    color("rg8uint", VK_FORMAT_R8G8_UINT, 2, kUint, 2, 2, 1, kR | kM),
    color("rg8sint", VK_FORMAT_R8G8_SINT, 2, kSint, 2, 2, 1, kR | kM),
    color("r32uint", VK_FORMAT_R32_UINT, 4, kUint, 1, 4, 4, kR | kStore | kSRW),
    color("r32sint", VK_FORMAT_R32_SINT, 4, kSint, 1, 4, 4, kR | kStore | kSRW),
    color("r32float", VK_FORMAT_R32_SFLOAT, 4, kUnf, 1, 4, 4, kR | kM | kStore | kSRW),
    color("rg16uint", VK_FORMAT_R16G16_UINT, 4, kUint, 2, 4, 2, kR | kM),
    color("rg16sint", VK_FORMAT_R16G16_SINT, 4, kSint, 2, 4, 2, kR | kM),
    color("rg16float", VK_FORMAT_R16G16_SFLOAT, 4, kFlt, 2, 4, 2, kDraw),
    color("rgba8unorm", VK_FORMAT_R8G8B8A8_UNORM, 4, kFlt, 4, 8, 1, kDraw | kStore),
    color("rgba8unorm-srgb", VK_FORMAT_R8G8B8A8_SRGB, 4, kFlt, 4, 8, 1, kDraw),
    color("rgba8snorm", VK_FORMAT_R8G8B8A8_SNORM, 4, kFlt, 4, 8, 1, kStore),
    color("rgba8uint", VK_FORMAT_R8G8B8A8_UINT, 4, kUint, 4, 4, 1, kR | kM | kStore),
    color("rgba8sint", VK_FORMAT_R8G8B8A8_SINT, 4, kSint, 4, 4, 1, kR | kM | kStore),
    color("bgra8unorm", VK_FORMAT_B8G8R8A8_UNORM, 4, kFlt, 4, 8, 1, kDraw),
    color("bgra8unorm-srgb", VK_FORMAT_B8G8R8A8_SRGB, 4, kFlt, 4, 8, 1, kDraw),
    color("rgb9e5ufloat", VK_FORMAT_E5B9G9R9_UFLOAT_PACK32, 4, kFlt, 3, 0, 0, 0),
    color("rgb10a2uint", VK_FORMAT_A2B10G10R10_UINT_PACK32, 4, kUint, 4, 8, 4, kR | kM),
    color("rgb10a2unorm", VK_FORMAT_A2B10G10R10_UNORM_PACK32, 4, kFlt, 4, 8, 4, kDraw),
    color("rg11b10ufloat", VK_FORMAT_B10G11R11_UFLOAT_PACK32, 4, kFlt, 3, 8, 4, 0),
    color("rg32uint", VK_FORMAT_R32G32_UINT, 8, kUint, 2, 8, 4, kR | kStore),
    color("rg32sint", VK_FORMAT_R32G32_SINT, 8, kSint, 2, 8, 4, kR | kStore),
    color("rg32float", VK_FORMAT_R32G32_SFLOAT, 8, kUnf, 2, 8, 4, kR | kStore),
    color("rgba16uint", VK_FORMAT_R16G16B16A16_UINT, 8, kUint, 4, 8, 2, kR | kM | kStore),
    color("rgba16sint", VK_FORMAT_R16G16B16A16_SINT, 8, kSint, 4, 8, 2, kR | kM | kStore),
    color("rgba16float", VK_FORMAT_R16G16B16A16_SFLOAT, 8, kFlt, 4, 8, 2, kDraw | kStore),
    color("rgba32uint", VK_FORMAT_R32G32B32A32_UINT, 16, kUint, 4, 16, 4, kR | kStore),
    color("rgba32sint", VK_FORMAT_R32G32B32A32_SINT, 16, kSint, 4, 16, 4, kR | kStore),
    color("rgba32float", VK_FORMAT_R32G32B32A32_SFLOAT, 16, kUnf, 4, 16, 4, kR | kStore),
    tier1("r16unorm", VK_FORMAT_R16_UNORM, 2, 1),
    tier1("r16snorm", VK_FORMAT_R16_SNORM, 2, 1),
    tier1("rg16unorm", VK_FORMAT_R16G16_UNORM, 4, 2),
    tier1("rg16snorm", VK_FORMAT_R16G16_SNORM, 4, 2),
    tier1("rgba16unorm", VK_FORMAT_R16G16B16A16_UNORM, 8, 4),
    tier1("rgba16snorm", VK_FORMAT_R16G16B16A16_SNORM, 8, 4),

    {"stencil8", VK_FORMAT_S8_UINT, 0, 1, 1, kS, kUint, 1, 0, 0, kR | kM, kNo},
    {"depth16unorm", VK_FORMAT_D16_UNORM, 0, 1, 1, kD, kDep, 1, 0, 0, kR | kM, kNo},
    {"depth24plus", VK_FORMAT_D32_SFLOAT, 0, 1, 1, kD, kDep, 1, 0, 0, kR | kM, kNo},
    {"depth24plus-stencil8", VK_FORMAT_D32_SFLOAT_S8_UINT, 0, 1, 1, kD | kS, kDep, 1, 0, 0, kR | kM, kNo},
    {"depth32float", VK_FORMAT_D32_SFLOAT, 0, 1, 1, kD, kDep, 1, 0, 0, kR | kM, kNo},
    {"depth32float-stencil8", VK_FORMAT_D32_SFLOAT_S8_UINT, 0, 1, 1, kD | kS, kDep, 1, 0, 0, kR | kM,
     FeatureName::Depth32FloatStencil8},

    bc("bc1-rgba-unorm", VK_FORMAT_BC1_RGBA_UNORM_BLOCK, 8, 4),
    bc("bc1-rgba-unorm-srgb", VK_FORMAT_BC1_RGBA_SRGB_BLOCK, 8, 4),
    bc("bc2-rgba-unorm", VK_FORMAT_BC2_UNORM_BLOCK, 16, 4),
    bc("bc2-rgba-unorm-srgb", VK_FORMAT_BC2_SRGB_BLOCK, 16, 4),
    bc("bc3-rgba-unorm", VK_FORMAT_BC3_UNORM_BLOCK, 16, 4),
    bc("bc3-rgba-unorm-srgb", VK_FORMAT_BC3_SRGB_BLOCK, 16, 4),
    bc("bc4-r-unorm", VK_FORMAT_BC4_UNORM_BLOCK, 8, 1),
    bc("bc4-r-snorm", VK_FORMAT_BC4_SNORM_BLOCK, 8, 1),
    bc("bc5-rg-unorm", VK_FORMAT_BC5_UNORM_BLOCK, 16, 2),
    bc("bc5-rg-snorm", VK_FORMAT_BC5_SNORM_BLOCK, 16, 2),
    bc("bc6h-rgb-ufloat", VK_FORMAT_BC6H_UFLOAT_BLOCK, 16, 3),
    bc("bc6h-rgb-float", VK_FORMAT_BC6H_SFLOAT_BLOCK, 16, 3),
    bc("bc7-rgba-unorm", VK_FORMAT_BC7_UNORM_BLOCK, 16, 4),
    bc("bc7-rgba-unorm-srgb", VK_FORMAT_BC7_SRGB_BLOCK, 16, 4),

    etc("etc2-rgb8unorm", VK_FORMAT_ETC2_R8G8B8_UNORM_BLOCK, 8, 3),
    etc("etc2-rgb8unorm-srgb", VK_FORMAT_ETC2_R8G8B8_SRGB_BLOCK, 8, 3),
    etc("etc2-rgb8a1unorm", VK_FORMAT_ETC2_R8G8B8A1_UNORM_BLOCK, 8, 4),
    etc("etc2-rgb8a1unorm-srgb", VK_FORMAT_ETC2_R8G8B8A1_SRGB_BLOCK, 8, 4),
    etc("etc2-rgba8unorm", VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK, 16, 4),
    etc("etc2-rgba8unorm-srgb", VK_FORMAT_ETC2_R8G8B8A8_SRGB_BLOCK, 16, 4),
    etc("eac-r11unorm", VK_FORMAT_EAC_R11_UNORM_BLOCK, 8, 1),
    etc("eac-r11snorm", VK_FORMAT_EAC_R11_SNORM_BLOCK, 8, 1),
    etc("eac-rg11unorm", VK_FORMAT_EAC_R11G11_UNORM_BLOCK, 16, 2),
    etc("eac-rg11snorm", VK_FORMAT_EAC_R11G11_SNORM_BLOCK, 16, 2),

    astc("astc-4x4-unorm", VK_FORMAT_ASTC_4x4_UNORM_BLOCK, 4, 4),
    astc("astc-4x4-unorm-srgb", VK_FORMAT_ASTC_4x4_SRGB_BLOCK, 4, 4),
    astc("astc-5x4-unorm", VK_FORMAT_ASTC_5x4_UNORM_BLOCK, 5, 4),
    astc("astc-5x4-unorm-srgb", VK_FORMAT_ASTC_5x4_SRGB_BLOCK, 5, 4),
    astc("astc-5x5-unorm", VK_FORMAT_ASTC_5x5_UNORM_BLOCK, 5, 5),
    astc("astc-5x5-unorm-srgb", VK_FORMAT_ASTC_5x5_SRGB_BLOCK, 5, 5),
    astc("astc-6x5-unorm", VK_FORMAT_ASTC_6x5_UNORM_BLOCK, 6, 5),
    astc("astc-6x5-unorm-srgb", VK_FORMAT_ASTC_6x5_SRGB_BLOCK, 6, 5),
    astc("astc-6x6-unorm", VK_FORMAT_ASTC_6x6_UNORM_BLOCK, 6, 6),
    astc("astc-6x6-unorm-srgb", VK_FORMAT_ASTC_6x6_SRGB_BLOCK, 6, 6),
    astc("astc-8x5-unorm", VK_FORMAT_ASTC_8x5_UNORM_BLOCK, 8, 5),
    astc("astc-8x5-unorm-srgb", VK_FORMAT_ASTC_8x5_SRGB_BLOCK, 8, 5),
    astc("astc-8x6-unorm", VK_FORMAT_ASTC_8x6_UNORM_BLOCK, 8, 6),
    astc("astc-8x6-unorm-srgb", VK_FORMAT_ASTC_8x6_SRGB_BLOCK, 8, 6),
    astc("astc-8x8-unorm", VK_FORMAT_ASTC_8x8_UNORM_BLOCK, 8, 8),
    astc("astc-8x8-unorm-srgb", VK_FORMAT_ASTC_8x8_SRGB_BLOCK, 8, 8),
    astc("astc-10x5-unorm", VK_FORMAT_ASTC_10x5_UNORM_BLOCK, 10, 5),
    astc("astc-10x5-unorm-srgb", VK_FORMAT_ASTC_10x5_SRGB_BLOCK, 10, 5),
    astc("astc-10x6-unorm", VK_FORMAT_ASTC_10x6_UNORM_BLOCK, 10, 6),
    astc("astc-10x6-unorm-srgb", VK_FORMAT_ASTC_10x6_SRGB_BLOCK, 10, 6),
    astc("astc-10x8-unorm", VK_FORMAT_ASTC_10x8_UNORM_BLOCK, 10, 8),
    astc("astc-10x8-unorm-srgb", VK_FORMAT_ASTC_10x8_SRGB_BLOCK, 10, 8),
    astc("astc-10x10-unorm", VK_FORMAT_ASTC_10x10_UNORM_BLOCK, 10, 10),
    astc("astc-10x10-unorm-srgb", VK_FORMAT_ASTC_10x10_SRGB_BLOCK, 10, 10),
    astc("astc-12x10-unorm", VK_FORMAT_ASTC_12x10_UNORM_BLOCK, 12, 10),
    astc("astc-12x10-unorm-srgb", VK_FORMAT_ASTC_12x10_SRGB_BLOCK, 12, 10),
    astc("astc-12x12-unorm", VK_FORMAT_ASTC_12x12_UNORM_BLOCK, 12, 12),
    astc("astc-12x12-unorm-srgb", VK_FORMAT_ASTC_12x12_SRGB_BLOCK, 12, 12),
};
static_assert(std::size(kFormats) == static_cast<size_t>(TextureFormat::Count));

// In VertexFormat's order.
constexpr ScalarType kF32 = ScalarType::Float32, kI32 = ScalarType::Sint32, kU32 = ScalarType::Uint32;
constexpr VertexFormatInfo kVertexFormats[] = {
    {VK_FORMAT_R8_UINT, 1, 1, kU32}, {VK_FORMAT_R8G8_UINT, 2, 2, kU32}, {VK_FORMAT_R8G8B8A8_UINT, 4, 4, kU32},
    {VK_FORMAT_R8_SINT, 1, 1, kI32}, {VK_FORMAT_R8G8_SINT, 2, 2, kI32}, {VK_FORMAT_R8G8B8A8_SINT, 4, 4, kI32},
    {VK_FORMAT_R8_UNORM, 1, 1, kF32}, {VK_FORMAT_R8G8_UNORM, 2, 2, kF32}, {VK_FORMAT_R8G8B8A8_UNORM, 4, 4, kF32},
    {VK_FORMAT_R8_SNORM, 1, 1, kF32}, {VK_FORMAT_R8G8_SNORM, 2, 2, kF32}, {VK_FORMAT_R8G8B8A8_SNORM, 4, 4, kF32},
    {VK_FORMAT_R16_UINT, 2, 1, kU32}, {VK_FORMAT_R16G16_UINT, 4, 2, kU32}, {VK_FORMAT_R16G16B16A16_UINT, 8, 4, kU32},
    {VK_FORMAT_R16_SINT, 2, 1, kI32}, {VK_FORMAT_R16G16_SINT, 4, 2, kI32}, {VK_FORMAT_R16G16B16A16_SINT, 8, 4, kI32},
    {VK_FORMAT_R16_UNORM, 2, 1, kF32}, {VK_FORMAT_R16G16_UNORM, 4, 2, kF32},
    {VK_FORMAT_R16G16B16A16_UNORM, 8, 4, kF32},
    {VK_FORMAT_R16_SNORM, 2, 1, kF32}, {VK_FORMAT_R16G16_SNORM, 4, 2, kF32},
    {VK_FORMAT_R16G16B16A16_SNORM, 8, 4, kF32},
    {VK_FORMAT_R16_SFLOAT, 2, 1, kF32}, {VK_FORMAT_R16G16_SFLOAT, 4, 2, kF32},
    {VK_FORMAT_R16G16B16A16_SFLOAT, 8, 4, kF32},
    {VK_FORMAT_R32_SFLOAT, 4, 1, kF32}, {VK_FORMAT_R32G32_SFLOAT, 8, 2, kF32},
    {VK_FORMAT_R32G32B32_SFLOAT, 12, 3, kF32}, {VK_FORMAT_R32G32B32A32_SFLOAT, 16, 4, kF32},
    {VK_FORMAT_R32_UINT, 4, 1, kU32}, {VK_FORMAT_R32G32_UINT, 8, 2, kU32},
    {VK_FORMAT_R32G32B32_UINT, 12, 3, kU32}, {VK_FORMAT_R32G32B32A32_UINT, 16, 4, kU32},
    {VK_FORMAT_R32_SINT, 4, 1, kI32}, {VK_FORMAT_R32G32_SINT, 8, 2, kI32},
    {VK_FORMAT_R32G32B32_SINT, 12, 3, kI32}, {VK_FORMAT_R32G32B32A32_SINT, 16, 4, kI32},
    {VK_FORMAT_A2B10G10R10_UNORM_PACK32, 4, 4, kF32}, {VK_FORMAT_B8G8R8A8_UNORM, 4, 4, kF32},
};
static_assert(std::size(kVertexFormats) == static_cast<size_t>(VertexFormat::Unorm8x4Bgra) + 1);

} // namespace

const FormatInfo& formatInfo(TextureFormat format) {
    const size_t i = static_cast<size_t>(format);
    return kFormats[i < std::size(kFormats) ? i : 0];
}

std::string_view nameOf(TextureFormat format) {
    return format == TextureFormat::Undefined ? std::string_view("undefined") : formatInfo(format).name;
}

std::optional<TextureFormat> parseTextureFormat(std::string_view name) {
    for (size_t i = 1; i < std::size(kFormats); ++i)
        if (kFormats[i].name == name) return static_cast<TextureFormat>(i);
    return std::nullopt;
}

uint16_t formatCaps(TextureFormat format, const FeatureSet& features) {
    uint16_t caps = formatInfo(format).caps;
    switch (format) {
    case TextureFormat::RG11B10Ufloat:
        if (features.has(FeatureName::RG11B10UfloatRenderable)) caps |= kDraw;
        break;
    case TextureFormat::BGRA8Unorm:
        if (features.has(FeatureName::BGRA8UnormStorage)) caps |= kSW;
        break;
    case TextureFormat::R32Float:
    case TextureFormat::RG32Float:
    case TextureFormat::RGBA32Float:
        if (features.has(FeatureName::Float32Blendable)) caps |= kB;
        break;
    default: break;
    }
    if (!features.has(FeatureName::TextureFormatsTier1)) return caps;
    switch (format) {
    case TextureFormat::R8Snorm:
    case TextureFormat::RG8Snorm: caps |= kStore; [[fallthrough]];
    case TextureFormat::RGBA8Snorm: caps |= kDraw; break;
    case TextureFormat::R8Unorm:
    case TextureFormat::R8Uint:
    case TextureFormat::R8Sint:
    case TextureFormat::RG8Unorm:
    case TextureFormat::RG8Uint:
    case TextureFormat::RG8Sint:
    case TextureFormat::R16Uint:
    case TextureFormat::R16Sint:
    case TextureFormat::R16Float:
    case TextureFormat::RG16Uint:
    case TextureFormat::RG16Sint:
    case TextureFormat::RG16Float:
    case TextureFormat::RGB10A2Uint:
    case TextureFormat::RGB10A2Unorm:
    case TextureFormat::RG11B10Ufloat: caps |= kStore; break;
    default: break;
    }
    return caps;
}

uint8_t formatSampleTypes(TextureFormat format, const FeatureSet& features) {
    uint8_t types = formatInfo(format).sampleTypes;
    if (features.has(FeatureName::Float32Filterable) &&
        (format == TextureFormat::R32Float || format == TextureFormat::RG32Float ||
         format == TextureFormat::RGBA32Float))
        types |= SampleTypeBit::Float;
    return types;
}

TextureFormat withoutSrgb(TextureFormat format) {
    // Each "-srgb" format follows its plain one in the table.
    const std::string_view name = formatInfo(format).name;
    constexpr std::string_view kSuffix = "-srgb";
    if (name.size() > kSuffix.size() && name.substr(name.size() - kSuffix.size()) == kSuffix)
        return static_cast<TextureFormat>(static_cast<uint8_t>(format) - 1);
    return format;
}

uint8_t selectAspects(TextureFormat format, TextureAspect aspect) {
    const uint8_t has = formatInfo(format).aspects;
    switch (aspect) {
    case TextureAspect::DepthOnly: return has & kD;
    case TextureAspect::StencilOnly: return has & kS;
    case TextureAspect::All: break;
    }
    return has;
}

TextureFormat aspectFormat(TextureFormat format, TextureAspect aspect) {
    if (aspect == TextureAspect::All) return format;
    if (selectAspects(format, aspect) == 0) return TextureFormat::Undefined;
    if (aspect == TextureAspect::StencilOnly) return TextureFormat::Stencil8;
    if (format == TextureFormat::Depth24PlusStencil8) return TextureFormat::Depth24Plus;
    if (format == TextureFormat::Depth32FloatStencil8) return TextureFormat::Depth32Float;
    return format;
}

uint32_t copyBlockBytes(TextureFormat format, uint8_t aspect, bool toTexture) {
    if (aspect == kC) return formatInfo(format).blockBytes;
    if (aspect == kS) return 1;
    if (aspect != kD) return 0;
    switch (format) {
    case TextureFormat::Depth16Unorm: return 2;
    case TextureFormat::Depth32Float:
    case TextureFormat::Depth32FloatStencil8: return toTexture ? 0 : 4;
    default: return 0;
    }
}

VkImageAspectFlags vkAspects(uint8_t aspects) {
    VkImageAspectFlags out = 0;
    if (aspects & kC) out |= VK_IMAGE_ASPECT_COLOR_BIT;
    if (aspects & kD) out |= VK_IMAGE_ASPECT_DEPTH_BIT;
    if (aspects & kS) out |= VK_IMAGE_ASPECT_STENCIL_BIT;
    return out;
}

VkFormat vkImageFormat(VkPhysicalDevice physical, TextureFormat format) {
    auto drawable = [&](VkFormat f) {
        VkFormatProperties props{};
        vkGetPhysicalDeviceFormatProperties(physical, f, &props);
        return (props.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) != 0;
    };
    if (format == TextureFormat::Stencil8 && !drawable(VK_FORMAT_S8_UINT))
        return drawable(VK_FORMAT_D24_UNORM_S8_UINT) ? VK_FORMAT_D24_UNORM_S8_UINT : VK_FORMAT_D32_SFLOAT_S8_UINT;
    if (format == TextureFormat::Depth24PlusStencil8 && !drawable(VK_FORMAT_D32_SFLOAT_S8_UINT))
        return VK_FORMAT_D24_UNORM_S8_UINT;
    return formatInfo(format).vk;
}

const VertexFormatInfo& vertexFormatInfo(VertexFormat format) {
    return kVertexFormats[static_cast<size_t>(format)];
}

} // namespace bro::webgpu
