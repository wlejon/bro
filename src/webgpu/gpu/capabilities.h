#pragma once

// Limits and features: what an adapter supports, and what a device was given.

#include "webgpu/gpu/enums.h"

#include <cstdint>
#include <initializer_list>
#include <span>
#include <string_view>

namespace bro::render { class VulkanContext; }

namespace bro::webgpu {

enum class FeatureName : uint8_t {
    CoreFeaturesAndLimits, DepthClipControl, Depth32FloatStencil8, TextureCompressionBC, TextureCompressionBCSliced3D,
    TextureCompressionETC2, TextureCompressionASTC, TimestampQuery, IndirectFirstInstance, ShaderF16,
    RG11B10UfloatRenderable, BGRA8UnormStorage, Float32Filterable, Float32Blendable, ClipDistances,
    DualSourceBlending, Subgroups, TextureFormatsTier1
};
template <> std::span<const EnumEntry<FeatureName>> enumEntries<FeatureName>();

class FeatureSet {
public:
    constexpr FeatureSet() = default;
    constexpr FeatureSet(std::initializer_list<FeatureName> names) {
        for (FeatureName f : names) add(f);
    }
    constexpr void add(FeatureName f) { bits_ |= bit(f); }
    constexpr void remove(FeatureName f) { bits_ &= ~bit(f); }
    constexpr bool has(FeatureName f) const { return (bits_ & bit(f)) != 0; }

private:
    static constexpr uint32_t bit(FeatureName f) { return 1u << static_cast<uint32_t>(f); }
    uint32_t bits_ = 0;
};

// name, the value every adapter has, how a better one compares.
#define BRO_WEBGPU_LIMITS(X)                                       \
    X(maxTextureDimension1D, 8192, Maximum)                        \
    X(maxTextureDimension2D, 8192, Maximum)                        \
    X(maxTextureDimension3D, 2048, Maximum)                        \
    X(maxTextureArrayLayers, 256, Maximum)                         \
    X(maxBindGroups, 4, Maximum)                                   \
    X(maxBindGroupsPlusVertexBuffers, 24, Maximum)                 \
    X(maxBindingsPerBindGroup, 1000, Maximum)                      \
    X(maxDynamicUniformBuffersPerPipelineLayout, 8, Maximum)       \
    X(maxDynamicStorageBuffersPerPipelineLayout, 4, Maximum)       \
    X(maxSampledTexturesPerShaderStage, 16, Maximum)               \
    X(maxSamplersPerShaderStage, 16, Maximum)                      \
    X(maxStorageBuffersPerShaderStage, 8, Maximum)                 \
    X(maxStorageTexturesPerShaderStage, 4, Maximum)                \
    X(maxUniformBuffersPerShaderStage, 12, Maximum)                \
    X(maxUniformBufferBindingSize, 65536, Maximum)                 \
    X(maxStorageBufferBindingSize, 134217728, Maximum)             \
    X(minUniformBufferOffsetAlignment, 256, Alignment)             \
    X(minStorageBufferOffsetAlignment, 256, Alignment)             \
    X(maxVertexBuffers, 8, Maximum)                                \
    X(maxBufferSize, 268435456, Maximum)                           \
    X(maxVertexAttributes, 16, Maximum)                            \
    X(maxVertexBufferArrayStride, 2048, Maximum)                   \
    X(maxInterStageShaderVariables, 16, Maximum)                   \
    X(maxColorAttachments, 8, Maximum)                             \
    X(maxColorAttachmentBytesPerSample, 32, Maximum)               \
    X(maxComputeWorkgroupStorageSize, 16384, Maximum)              \
    X(maxComputeInvocationsPerWorkgroup, 256, Maximum)             \
    X(maxComputeWorkgroupSizeX, 256, Maximum)                      \
    X(maxComputeWorkgroupSizeY, 256, Maximum)                      \
    X(maxComputeWorkgroupSizeZ, 64, Maximum)                       \
    X(maxComputeWorkgroupsPerDimension, 65535, Maximum)

/// GPUSupportedLimits. Default-constructed: the defaults of the standard.
struct Limits {
#define BRO_WEBGPU_LIMIT_FIELD(name, value, cls) uint64_t name = value;
    BRO_WEBGPU_LIMITS(BRO_WEBGPU_LIMIT_FIELD)
#undef BRO_WEBGPU_LIMIT_FIELD
};

enum class LimitClass : uint8_t { Maximum, Alignment };
struct LimitInfo {
    std::string_view name;
    uint64_t Limits::* member;
    LimitClass cls;
};
/// Every limit, in the standard's order: what a binding makes its getters of.
std::span<const LimitInfo> limitInfos();
const LimitInfo* findLimit(std::string_view name);

// What the implementation's fixed-size state holds, whatever the device says.
inline constexpr uint32_t kMaxBindGroups = 8;
inline constexpr uint32_t kMaxVertexBuffers = 16;
inline constexpr uint32_t kMaxColorAttachments = 8;

/// The Vulkan device's limits as WebGPU's.
Limits adapterLimits(const render::VulkanContext& context);
/// The features the Vulkan device has enabled. A feature that is WGSL's as
/// much as the device's (shader-f16, clip-distances, dual-source-blending,
/// subgroups) is among them only if `shaderFeatures`, what the shader front
/// end compiles, has it too.
FeatureSet adapterFeatures(const render::VulkanContext& context, const FeatureSet& shaderFeatures);

} // namespace bro::webgpu
