#include "webgpu/gpu/capabilities.h"

#include "render/vulkan_context.h"
#include "render/vulkan_descriptor_check.h"

#include <algorithm>
#include <vector>

namespace bro::webgpu {

template <>
std::span<const EnumEntry<FeatureName>> enumEntries<FeatureName>() {
    static constexpr EnumEntry<FeatureName> kEntries[] = {
        {FeatureName::CoreFeaturesAndLimits, "core-features-and-limits"},
        {FeatureName::DepthClipControl, "depth-clip-control"},
        {FeatureName::Depth32FloatStencil8, "depth32float-stencil8"},
        {FeatureName::TextureCompressionBC, "texture-compression-bc"},
        {FeatureName::TextureCompressionBCSliced3D, "texture-compression-bc-sliced-3d"},
        {FeatureName::TextureCompressionETC2, "texture-compression-etc2"},
        {FeatureName::TextureCompressionASTC, "texture-compression-astc"},
        {FeatureName::TimestampQuery, "timestamp-query"},
        {FeatureName::IndirectFirstInstance, "indirect-first-instance"},
        {FeatureName::ShaderF16, "shader-f16"},
        {FeatureName::RG11B10UfloatRenderable, "rg11b10ufloat-renderable"},
        {FeatureName::BGRA8UnormStorage, "bgra8unorm-storage"},
        {FeatureName::Float32Filterable, "float32-filterable"},
        {FeatureName::Float32Blendable, "float32-blendable"},
        {FeatureName::ClipDistances, "clip-distances"},
        {FeatureName::DualSourceBlending, "dual-source-blending"},
        {FeatureName::Subgroups, "subgroups"},
        {FeatureName::TextureFormatsTier1, "texture-formats-tier1"},
    };
    return kEntries;
}

std::span<const LimitInfo> limitInfos() {
    static constexpr LimitInfo kInfos[] = {
#define BRO_WEBGPU_LIMIT_INFO(name, value, cls) {#name, &Limits::name, LimitClass::cls},
        BRO_WEBGPU_LIMITS(BRO_WEBGPU_LIMIT_INFO)
#undef BRO_WEBGPU_LIMIT_INFO
    };
    return kInfos;
}

const LimitInfo* findLimit(std::string_view name) {
    for (const LimitInfo& info : limitInfos())
        if (info.name == name) return &info;
    return nullptr;
}

Limits adapterLimits(const render::VulkanContext& context) {
    const VkPhysicalDeviceLimits& vk = context.deviceProperties().limits;
    auto least = [](uint64_t a, uint64_t b) { return std::min(a, b); };
    Limits l;
    l.maxTextureDimension1D = vk.maxImageDimension1D;
    l.maxTextureDimension2D = std::min({vk.maxImageDimension2D, vk.maxImageDimensionCube, vk.maxFramebufferWidth,
                                        vk.maxFramebufferHeight, vk.maxViewportDimensions[0],
                                        vk.maxViewportDimensions[1]});
    l.maxTextureDimension3D = vk.maxImageDimension3D;
    l.maxTextureArrayLayers = least(vk.maxImageArrayLayers, 2048);
    l.maxBindGroups = least(vk.maxBoundDescriptorSets, kMaxBindGroups);
    l.maxVertexBuffers = least(vk.maxVertexInputBindings, kMaxVertexBuffers);
    l.maxBindGroupsPlusVertexBuffers = kMaxBindGroups + kMaxVertexBuffers;
    l.maxDynamicUniformBuffersPerPipelineLayout = least(vk.maxDescriptorSetUniformBuffersDynamic, 16);
    l.maxDynamicStorageBuffersPerPipelineLayout = least(vk.maxDescriptorSetStorageBuffersDynamic, 16);
    l.maxSampledTexturesPerShaderStage = least(vk.maxPerStageDescriptorSampledImages, 128);
    l.maxSamplersPerShaderStage = least(vk.maxPerStageDescriptorSamplers, 16);
    l.maxStorageBuffersPerShaderStage = least(vk.maxPerStageDescriptorStorageBuffers, 64);
    l.maxStorageTexturesPerShaderStage = least(vk.maxPerStageDescriptorStorageImages, 32);
    l.maxUniformBuffersPerShaderStage = least(vk.maxPerStageDescriptorUniformBuffers, 64);
    l.maxBufferSize = context.maxAllocationSize() & ~uint64_t{3};
    l.maxUniformBufferBindingSize = least(vk.maxUniformBufferRange, 1u << 20) & ~uint64_t{15};
    l.maxStorageBufferBindingSize =
        std::min({uint64_t{vk.maxStorageBufferRange}, uint64_t{render::kStorageLengthRange}, l.maxBufferSize}) &
        ~uint64_t{3};
    l.minUniformBufferOffsetAlignment = std::max<uint64_t>(vk.minUniformBufferOffsetAlignment, 32);
    l.minStorageBufferOffsetAlignment = std::max<uint64_t>(vk.minStorageBufferOffsetAlignment, 32);
    l.maxVertexAttributes = least(vk.maxVertexInputAttributes, 30);
    l.maxVertexBufferArrayStride = std::min({uint64_t{vk.maxVertexInputBindingStride},
                                             uint64_t{vk.maxVertexInputAttributeOffset} + 1, uint64_t{8192}}) &
                                   ~uint64_t{3};
    l.maxInterStageShaderVariables =
        std::clamp<uint64_t>(std::min(vk.maxVertexOutputComponents, vk.maxFragmentInputComponents) / 4 - 1, 15, 28);
    l.maxColorAttachments =
        std::min({uint64_t{vk.maxColorAttachments}, uint64_t{vk.maxFragmentOutputAttachments},
                  uint64_t{kMaxColorAttachments}});
    l.maxColorAttachmentBytesPerSample = 128;
    l.maxComputeWorkgroupStorageSize = vk.maxComputeSharedMemorySize;
    l.maxComputeInvocationsPerWorkgroup = vk.maxComputeWorkGroupInvocations;
    l.maxComputeWorkgroupSizeX = vk.maxComputeWorkGroupSize[0];
    l.maxComputeWorkgroupSizeY = vk.maxComputeWorkGroupSize[1];
    l.maxComputeWorkgroupSizeZ = vk.maxComputeWorkGroupSize[2];
    l.maxComputeWorkgroupsPerDimension =
        std::min({vk.maxComputeWorkGroupCount[0], vk.maxComputeWorkGroupCount[1], vk.maxComputeWorkGroupCount[2]});
    return l;
}

FeatureSet adapterFeatures(const render::VulkanContext& context, const FeatureSet& shaderFeatures) {
    const VkPhysicalDevice physical = context.physicalDevice();
    const VkPhysicalDeviceFeatures& vk = context.features();
    auto has = [&](VkFormat format, VkFormatFeatureFlags wanted) {
        VkFormatProperties props{};
        vkGetPhysicalDeviceFormatProperties(physical, format, &props);
        return (props.optimalTilingFeatures & wanted) == wanted;
    };

    FeatureSet f{FeatureName::CoreFeaturesAndLimits};
    if (vk.depthClamp) f.add(FeatureName::DepthClipControl);
    if (has(VK_FORMAT_D32_SFLOAT_S8_UINT, VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT))
        f.add(FeatureName::Depth32FloatStencil8);
    if (vk.textureCompressionBC) {
        f.add(FeatureName::TextureCompressionBC);
        VkImageFormatProperties props{};
        if (vkGetPhysicalDeviceImageFormatProperties(
                physical, VK_FORMAT_BC7_UNORM_BLOCK, VK_IMAGE_TYPE_3D, VK_IMAGE_TILING_OPTIMAL,
                VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, 0,
                &props) == VK_SUCCESS)
            f.add(FeatureName::TextureCompressionBCSliced3D);
    }
    if (vk.textureCompressionETC2) f.add(FeatureName::TextureCompressionETC2);
    if (vk.textureCompressionASTC_LDR) f.add(FeatureName::TextureCompressionASTC);
    if (vk.drawIndirectFirstInstance) f.add(FeatureName::IndirectFirstInstance);
    if (has(VK_FORMAT_B10G11R11_UFLOAT_PACK32,
            VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT))
        f.add(FeatureName::RG11B10UfloatRenderable);
    if (vk.shaderStorageImageWriteWithoutFormat &&
        has(VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT))
        f.add(FeatureName::BGRA8UnormStorage);
    auto allFloat32 = [&](VkFormatFeatureFlags wanted) {
        return has(VK_FORMAT_R32_SFLOAT, wanted) && has(VK_FORMAT_R32G32_SFLOAT, wanted) &&
               has(VK_FORMAT_R32G32B32A32_SFLOAT, wanted);
    };
    if (allFloat32(VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT)) f.add(FeatureName::Float32Filterable);
    if (allFloat32(VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT)) f.add(FeatureName::Float32Blendable);

    // Every format of tier 1, for all the tier has it do.
    constexpr VkFormatFeatureFlags kTarget = VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT |
                                             VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT |
                                             VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
    constexpr VkFormatFeatureFlags kStorage = VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT;
    const auto all = [&](std::initializer_list<VkFormat> formats, VkFormatFeatureFlags wanted) {
        return std::all_of(formats.begin(), formats.end(), [&](VkFormat format) { return has(format, wanted); });
    };
    if (f.has(FeatureName::RG11B10UfloatRenderable) &&
        all({VK_FORMAT_R16_UNORM, VK_FORMAT_R16_SNORM, VK_FORMAT_R16G16_UNORM, VK_FORMAT_R16G16_SNORM,
             VK_FORMAT_R16G16B16A16_UNORM, VK_FORMAT_R16G16B16A16_SNORM, VK_FORMAT_R8_SNORM, VK_FORMAT_R8G8_SNORM,
             VK_FORMAT_R8G8B8A8_SNORM},
            kTarget | kStorage) &&
        all({VK_FORMAT_R8_UNORM, VK_FORMAT_R8_UINT, VK_FORMAT_R8_SINT, VK_FORMAT_R8G8_UNORM, VK_FORMAT_R8G8_UINT,
             VK_FORMAT_R8G8_SINT, VK_FORMAT_R16_UINT, VK_FORMAT_R16_SINT, VK_FORMAT_R16_SFLOAT, VK_FORMAT_R16G16_UINT,
             VK_FORMAT_R16G16_SINT, VK_FORMAT_R16G16_SFLOAT, VK_FORMAT_A2B10G10R10_UINT_PACK32,
             VK_FORMAT_A2B10G10R10_UNORM_PACK32, VK_FORMAT_B10G11R11_UFLOAT_PACK32},
            kStorage))
        f.add(FeatureName::TextureFormatsTier1);

    // Timestamps are counted in the device's ticks, and turned into
    // nanoseconds by a kernel in 64-bit integers unless a tick is one.
    uint32_t count = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, nullptr);
    std::vector<VkQueueFamilyProperties> families(count);
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, families.data());
    const int graphics = context.queueFamilies().graphicsFamily;
    const float period = context.deviceProperties().limits.timestampPeriod;
    if (graphics >= 0 && static_cast<uint32_t>(graphics) < count &&
        families[static_cast<uint32_t>(graphics)].timestampValidBits > 0 && period > 0.0f && period < 65535.0f &&
        (period == 1.0f || vk.shaderInt64))
        f.add(FeatureName::TimestampQuery);

    if (shaderFeatures.has(FeatureName::ShaderF16) && context.computeFeatures().shaderFloat16 &&
        context.computeFeatures().storageBuffer16Bit && context.computeFeatures().uniformBuffer16Bit)
        f.add(FeatureName::ShaderF16);
    if (shaderFeatures.has(FeatureName::ClipDistances) && vk.shaderClipDistance) f.add(FeatureName::ClipDistances);
    if (shaderFeatures.has(FeatureName::DualSourceBlending) && vk.dualSrcBlend)
        f.add(FeatureName::DualSourceBlending);
    if (shaderFeatures.has(FeatureName::Subgroups)) {
        VkPhysicalDeviceSubgroupProperties subgroup{};
        subgroup.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES;
        VkPhysicalDeviceProperties2 props{};
        props.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
        props.pNext = &subgroup;
        vkGetPhysicalDeviceProperties2(physical, &props);
        constexpr VkSubgroupFeatureFlags kOps =
            VK_SUBGROUP_FEATURE_BASIC_BIT | VK_SUBGROUP_FEATURE_VOTE_BIT | VK_SUBGROUP_FEATURE_ARITHMETIC_BIT |
            VK_SUBGROUP_FEATURE_BALLOT_BIT | VK_SUBGROUP_FEATURE_SHUFFLE_BIT |
            VK_SUBGROUP_FEATURE_SHUFFLE_RELATIVE_BIT | VK_SUBGROUP_FEATURE_QUAD_BIT;
        constexpr VkShaderStageFlags kStages = VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
        if ((subgroup.supportedOperations & kOps) == kOps && (subgroup.supportedStages & kStages) == kStages)
            f.add(FeatureName::Subgroups);
    }
    return f;
}

} // namespace bro::webgpu
