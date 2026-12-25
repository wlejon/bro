#pragma once

// The descriptor dictionaries, member for member. A default is the
// standard's; a member it lets be left out is an optional, a null pointer or
// an Undefined value. A binding converts a dictionary and nothing else: every
// check the standard asks of the device is made by the call that takes it.

#include "util/yuv_to_rgb.h"
#include "webgpu/gpu/formats.h"
#include "webgpu/gpu/shader_reflection.h"

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace bro::webgpu {

class GPUBuffer;
class GPUExternalTexture;
class GPUTexture;
class GPUTextureView;
class GPUSampler;
class GPUBindGroupLayout;
class GPUPipelineLayout;
class GPUShaderModule;
class GPUQuerySet;

struct Color {
    double r = 0, g = 0, b = 0, a = 0;
};
struct Extent3D {
    uint32_t width = 0, height = 1, depthOrArrayLayers = 1;
};
struct Origin3D {
    uint32_t x = 0, y = 0, z = 0;
};

struct DeviceDescriptor {
    std::string label;
    std::vector<FeatureName> requiredFeatures;
    std::vector<std::pair<std::string, uint64_t>> requiredLimits;
    std::string queueLabel;
};

struct BufferDescriptor {
    std::string label;
    uint64_t size = 0;
    uint32_t usage = 0;
    bool mappedAtCreation = false;
};

struct TextureDescriptor {
    std::string label;
    Extent3D size;
    uint32_t mipLevelCount = 1;
    uint32_t sampleCount = 1;
    TextureDimension dimension = TextureDimension::D2;
    TextureFormat format = TextureFormat::Undefined;
    uint32_t usage = 0;
    std::vector<TextureFormat> viewFormats;
};

struct TextureViewDescriptor {
    std::string label;
    TextureFormat format = TextureFormat::Undefined;
    TextureViewDimension dimension = TextureViewDimension::Undefined;
    uint32_t usage = 0;   // 0: the texture's
    TextureAspect aspect = TextureAspect::All;
    uint32_t baseMipLevel = 0;
    std::optional<uint32_t> mipLevelCount;
    uint32_t baseArrayLayer = 0;
    std::optional<uint32_t> arrayLayerCount;
};

struct SamplerDescriptor {
    std::string label;
    AddressMode addressModeU = AddressMode::ClampToEdge;
    AddressMode addressModeV = AddressMode::ClampToEdge;
    AddressMode addressModeW = AddressMode::ClampToEdge;
    FilterMode magFilter = FilterMode::Nearest;
    FilterMode minFilter = FilterMode::Nearest;
    FilterMode mipmapFilter = FilterMode::Nearest;
    float lodMinClamp = 0.0f;
    float lodMaxClamp = 32.0f;
    CompareFunction compare = CompareFunction::Undefined;
    uint16_t maxAnisotropy = 1;
};

struct BufferBindingLayout {
    BufferBindingType type = BufferBindingType::Uniform;
    bool hasDynamicOffset = false;
    uint64_t minBindingSize = 0;
    bool operator==(const BufferBindingLayout&) const = default;
};
struct SamplerBindingLayout {
    SamplerBindingType type = SamplerBindingType::Filtering;
    bool operator==(const SamplerBindingLayout&) const = default;
};
struct TextureBindingLayout {
    TextureSampleType sampleType = TextureSampleType::Float;
    TextureViewDimension viewDimension = TextureViewDimension::D2;
    bool multisampled = false;
    bool operator==(const TextureBindingLayout&) const = default;
};
struct StorageTextureBindingLayout {
    StorageTextureAccess access = StorageTextureAccess::WriteOnly;
    TextureFormat format = TextureFormat::Undefined;
    TextureViewDimension viewDimension = TextureViewDimension::D2;
    bool operator==(const StorageTextureBindingLayout&) const = default;
};
struct ExternalTextureBindingLayout {
    bool operator==(const ExternalTextureBindingLayout&) const = default;
};
struct BindGroupLayoutEntry {
    uint32_t binding = 0;
    uint32_t visibility = 0;
    /// The one member the dictionary has (monostate: none, or several: an error).
    std::variant<std::monostate, BufferBindingLayout, SamplerBindingLayout, TextureBindingLayout,
                 StorageTextureBindingLayout, ExternalTextureBindingLayout>
        layout;
    bool operator==(const BindGroupLayoutEntry&) const = default;
};
struct BindGroupLayoutDescriptor {
    std::string label;
    std::vector<BindGroupLayoutEntry> entries;
};

struct BufferBinding {
    std::shared_ptr<GPUBuffer> buffer;
    uint64_t offset = 0;
    std::optional<uint64_t> size;
};
struct BindGroupEntry {
    uint32_t binding = 0;
    std::variant<BufferBinding, std::shared_ptr<GPUSampler>, std::shared_ptr<GPUTextureView>,
                 std::shared_ptr<GPUExternalTexture>>
        resource;
};
struct BindGroupDescriptor {
    std::string label;
    std::shared_ptr<GPUBindGroupLayout> layout;
    std::vector<BindGroupEntry> entries;
};

struct PipelineLayoutDescriptor {
    std::string label;
    std::vector<std::shared_ptr<GPUBindGroupLayout>> bindGroupLayouts;   // null: an empty group
};

/// Made by the binding from what the WGSL compiler answered.
struct ShaderModuleDescriptor {
    std::string label;
    std::vector<uint32_t> spirv;
    ShaderReflection reflection;
    std::vector<CompilationMessage> messages;   // any Error among them: the module is invalid
};

struct ProgrammableStage {
    std::shared_ptr<GPUShaderModule> module;
    std::optional<std::string> entryPoint;
    std::vector<std::pair<std::string, double>> constants;
};

struct ComputePipelineDescriptor {
    std::string label;
    std::shared_ptr<GPUPipelineLayout> layout;   // null: "auto"
    ProgrammableStage compute;
};

struct VertexAttribute {
    VertexFormat format = VertexFormat::Float32;
    uint64_t offset = 0;
    uint32_t shaderLocation = 0;
};
struct VertexBufferLayout {
    uint64_t arrayStride = 0;
    VertexStepMode stepMode = VertexStepMode::Vertex;
    std::vector<VertexAttribute> attributes;
};
struct VertexState : ProgrammableStage {
    std::vector<std::optional<VertexBufferLayout>> buffers;   // nullopt: a null slot
};
struct PrimitiveState {
    PrimitiveTopology topology = PrimitiveTopology::TriangleList;
    IndexFormat stripIndexFormat = IndexFormat::Undefined;
    FrontFace frontFace = FrontFace::Ccw;
    CullMode cullMode = CullMode::NoCull;
    bool unclippedDepth = false;
};
struct StencilFaceState {
    CompareFunction compare = CompareFunction::Always;
    StencilOperation failOp = StencilOperation::Keep;
    StencilOperation depthFailOp = StencilOperation::Keep;
    StencilOperation passOp = StencilOperation::Keep;
    bool operator==(const StencilFaceState&) const = default;
};
struct DepthStencilState {
    TextureFormat format = TextureFormat::Undefined;
    std::optional<bool> depthWriteEnabled;
    CompareFunction depthCompare = CompareFunction::Undefined;
    StencilFaceState stencilFront, stencilBack;
    uint32_t stencilReadMask = 0xFFFFFFFF;
    uint32_t stencilWriteMask = 0xFFFFFFFF;
    int32_t depthBias = 0;
    float depthBiasSlopeScale = 0.0f;
    float depthBiasClamp = 0.0f;
};
struct MultisampleState {
    uint32_t count = 1;
    uint32_t mask = 0xFFFFFFFF;
    bool alphaToCoverageEnabled = false;
};
struct BlendComponent {
    BlendOperation operation = BlendOperation::Add;
    BlendFactor srcFactor = BlendFactor::One;
    BlendFactor dstFactor = BlendFactor::Zero;
};
struct BlendState {
    BlendComponent color, alpha;
};
struct ColorTargetState {
    TextureFormat format = TextureFormat::Undefined;
    std::optional<BlendState> blend;
    uint32_t writeMask = ColorWrite::All;
};
struct FragmentState : ProgrammableStage {
    std::vector<std::optional<ColorTargetState>> targets;   // nullopt: a null target
};
struct RenderPipelineDescriptor {
    std::string label;
    std::shared_ptr<GPUPipelineLayout> layout;   // null: "auto"
    VertexState vertex;
    PrimitiveState primitive;
    std::optional<DepthStencilState> depthStencil;
    MultisampleState multisample;
    std::optional<FragmentState> fragment;
};

struct QuerySetDescriptor {
    std::string label;
    QueryType type = QueryType::Occlusion;
    uint32_t count = 0;
};

/// GPURenderPassTimestampWrites and GPUComputePassTimestampWrites.
struct PassTimestampWrites {
    std::shared_ptr<GPUQuerySet> querySet;
    std::optional<uint32_t> beginningOfPassWriteIndex;
    std::optional<uint32_t> endOfPassWriteIndex;
};
struct RenderPassColorAttachment {
    std::shared_ptr<GPUTextureView> view;
    std::optional<uint32_t> depthSlice;
    std::shared_ptr<GPUTextureView> resolveTarget;
    Color clearValue;
    LoadOp loadOp = LoadOp::Undefined;
    StoreOp storeOp = StoreOp::Undefined;
};
struct RenderPassDepthStencilAttachment {
    std::shared_ptr<GPUTextureView> view;
    std::optional<float> depthClearValue;
    LoadOp depthLoadOp = LoadOp::Undefined;
    StoreOp depthStoreOp = StoreOp::Undefined;
    bool depthReadOnly = false;
    uint32_t stencilClearValue = 0;
    LoadOp stencilLoadOp = LoadOp::Undefined;
    StoreOp stencilStoreOp = StoreOp::Undefined;
    bool stencilReadOnly = false;
};
struct RenderPassDescriptor {
    std::string label;
    std::vector<std::optional<RenderPassColorAttachment>> colorAttachments;
    std::optional<RenderPassDepthStencilAttachment> depthStencilAttachment;
    std::shared_ptr<GPUQuerySet> occlusionQuerySet;
    std::optional<PassTimestampWrites> timestampWrites;
    uint64_t maxDrawCount = 50000000;
};
struct ComputePassDescriptor {
    std::string label;
    std::optional<PassTimestampWrites> timestampWrites;
};

struct RenderBundleEncoderDescriptor {
    std::string label;
    std::vector<TextureFormat> colorFormats;   // Undefined: a null entry
    TextureFormat depthStencilFormat = TextureFormat::Undefined;
    uint32_t sampleCount = 1;
    bool depthReadOnly = false;
    bool stencilReadOnly = false;
};

struct TexelCopyBufferLayout {
    uint64_t offset = 0;
    std::optional<uint32_t> bytesPerRow;
    std::optional<uint32_t> rowsPerImage;
};
struct TexelCopyBufferInfo : TexelCopyBufferLayout {
    std::shared_ptr<GPUBuffer> buffer;
};
struct TexelCopyTextureInfo {
    std::shared_ptr<GPUTexture> texture;
    uint32_t mipLevel = 0;
    Origin3D origin;
    TextureAspect aspect = TextureAspect::All;
};

/// GPUCopyExternalImageSourceInfo, its source already read as 8-bit RGBA rows
/// (top row first, `stride` bytes apart).
struct ExternalImageSource {
    const uint8_t* rgba = nullptr;
    uint32_t width = 0, height = 0;
    size_t stride = 0;
    bool premultiplied = false;   // how `rgba` has its alpha
    uint32_t originX = 0, originY = 0;
    bool flipY = false;
};
/// GPUCopyExternalImageDestInfo.
struct ExternalImageDestination : TexelCopyTextureInfo {
    PredefinedColorSpace colorSpace = PredefinedColorSpace::Srgb;
    bool premultipliedAlpha = false;
};

/// A video's picture: RGBA8 with its alpha premultiplied, or eight-bit 4:2:0
/// in planes, the chroma halved and rounded up. Rows are packed, the top one first.
struct ExternalTextureSource {
    uint32_t width = 0, height = 0;
    const uint8_t* rgba = nullptr;
    const uint8_t* y = nullptr;
    const uint8_t* u = nullptr;    // u and v apart,
    const uint8_t* v = nullptr;
    const uint8_t* uv = nullptr;   // or together
    util::YuvColour colour;        // of the planes
    int rotation = 0;              // degrees clockwise it is shown turned
};
struct ExternalTextureDescriptor {
    std::string label;
    ExternalTextureSource source;  // in the colour space it is asked for in
};
/// sRGB's colours in Display P3, in place.
void toDisplayP3(uint8_t* rgba, size_t pixels);

struct CanvasConfiguration;

} // namespace bro::webgpu
