#pragma once

// What GPUDevice::createShaderModule takes from whatever compiled the shader:
// SPIR-V words, and this description of them. It is all this module knows of
// a shader; it never reads the words.
//
// What the SPIR-V must be:
//   - One module holding every entry point, SPIR-V 1.3 to 1.6 for Vulkan 1.3,
//     each OpEntryPoint named ShaderEntryPoint::name.
//   - @group(g) @binding(b) is DescriptorSet g, Binding b. Textures and
//     samplers are separate (OpTypeImage and OpTypeSampler variables), a
//     uniform buffer is a Block in Uniform, a storage buffer a Block in
//     StorageBuffer.
//   - @location(n) is Location n; @blend_src(i) is Index i.
//   - gl_Position as WebGPU has it: y up, z in 0..1. Nothing is flipped in
//     the shader: the viewport is.
//   - A vertex shader used with point-list writes PointSize 1.0.
//   - vertex_index and instance_index are VertexIndex and InstanceIndex.
//   - An override is a specialization constant with SpecId
//     ShaderOverride::specId (32 bits; 16 for f16; OpSpecConstantTrue/False
//     for bool). A workgroup size that depends on one is given by the
//     WorkgroupSize built-in constant, not LocalSizeId.
//   - Out-of-bounds buffer accesses may be left to the device
//     (robustBufferAccess is on); texture loads are the compiler's to clamp.
//
// The capabilities it may use are those the device's features stand for:
// Shader, ImageQuery, Sampled1D, Image1D, SampledCubeArray,
// StorageImageExtendedFormats, SampleRateShading, DerivativeControl,
// DemoteToHelperInvocation, and Float16 with 16-bit storage (shader-f16),
// ClipDistance (clip-distances), GroupNonUniform* (subgroups).

#include "webgpu/gpu/enums.h"
#include "webgpu/gpu/formats.h"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace bro::webgpu {

/// One @group @binding variable.
struct ShaderResource {
    /// ExternalTexture: one entry for its three bindings (spirv_generate.h), at the first.
    enum class Kind : uint8_t { Buffer, Sampler, Texture, StorageTexture, ExternalTexture };

    std::string name;
    uint32_t group = 0;
    uint32_t binding = 0;
    Kind kind = Kind::Buffer;

    // Buffer: var<uniform>, var<storage, read_write> or var<storage, read>,
    // and the least bytes it takes (a runtime-sized array counts one element).
    BufferBindingType bufferType = BufferBindingType::Uniform;
    uint64_t minBindingSize = 0;

    // Sampler: sampler_comparison.
    bool comparison = false;

    // Texture: Float for any f32 texture (what filters it is told by
    // ShaderEntryPoint::sampledPairs), Depth for texture_depth_*.
    TextureSampleType sampleType = TextureSampleType::Float;
    bool multisampled = false;

    // Texture and StorageTexture.
    TextureViewDimension viewDimension = TextureViewDimension::D2;

    // StorageTexture.
    StorageTextureAccess access = StorageTextureAccess::WriteOnly;
    TextureFormat storageFormat = TextureFormat::Undefined;
};

/// `override name = ...;` or `@id(n) override ...`.
struct ShaderOverride {
    std::string key;         // what GPUProgrammableStage.constants calls it: the @id in decimal, else the name
    uint32_t specId = 0;
    ScalarType type = ScalarType::Float32;
    bool hasDefault = false; // without one, a pipeline must give it a value
};

/// A user-defined input or output of an entry point.
struct ShaderVariable {
    enum class Interpolation : uint8_t { Perspective, Linear, Flat };
    enum class Sampling : uint8_t { Center, Centroid, Sample, First, Either };

    uint32_t location = 0;
    ScalarType type = ScalarType::Float32;
    uint32_t components = 4;
    uint32_t blendSrc = 0;   // a fragment output's @blend_src
    Interpolation interpolation = Interpolation::Perspective;
    Sampling sampling = Sampling::Center;
};

struct ShaderEntryPoint {
    std::string name;
    uint32_t stage = ShaderStage::Compute;   // one ShaderStage bit

    /// What it (and what it calls) uses, as indices into ShaderReflection's lists.
    std::vector<uint32_t> resources;
    std::vector<uint32_t> overrides;
    /// The textures it samples with a sampler (textureSample*, textureGather*).
    struct SampledPair {
        uint32_t texture = 0;
        uint32_t sampler = 0;
    };
    std::vector<SampledPair> sampledPairs;

    std::vector<ShaderVariable> inputs;    // a vertex shader's attributes, a fragment shader's inter-stage inputs
    std::vector<ShaderVariable> outputs;   // inter-stage outputs, or colour outputs
    bool writesFragDepth = false;
    bool writesSampleMask = false;
    bool usesSampleIndex = false;          // sample_index, or an input interpolated at each sample
    uint32_t clipDistances = 0;            // the clip_distances array's size

    /// Compute: @workgroup_size as the module's own constants give it, and for
    /// each dimension that is an override, its index in ShaderReflection::
    /// overrides (-1: a constant).
    std::array<uint32_t, 3> workgroupSize{1, 1, 1};
    std::array<int32_t, 3> workgroupSizeOverride{-1, -1, -1};
    uint64_t workgroupStorageBytes = 0;    // var<workgroup>, all it uses
};

struct ShaderReflection {
    std::vector<ShaderResource> resources;
    std::vector<ShaderOverride> overrides;
    std::vector<ShaderEntryPoint> entryPoints;
};

/// GPUCompilationMessage.
struct CompilationMessage {
    CompilationMessageType type = CompilationMessageType::Error;
    std::string message;
    uint64_t lineNum = 0, linePos = 0, offset = 0, length = 0;
};

} // namespace bro::webgpu
