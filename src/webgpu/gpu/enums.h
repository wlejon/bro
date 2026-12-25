#pragma once

// WebGPU's enumerations and flags, with their WebIDL strings. A binding turns
// a string into a value with parseEnum<E>() (nullopt: the TypeError WebIDL
// asks for) and back with nameOf(). An "Undefined" value is a member the
// descriptor left out; it has no string.

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace bro::webgpu {

namespace BufferUsage {
inline constexpr uint32_t MapRead = 0x1, MapWrite = 0x2, CopySrc = 0x4, CopyDst = 0x8, Index = 0x10, Vertex = 0x20,
                          Uniform = 0x40, Storage = 0x80, Indirect = 0x100, QueryResolve = 0x200, All = 0x3ff;
}
namespace TextureUsage {
inline constexpr uint32_t CopySrc = 0x1, CopyDst = 0x2, TextureBinding = 0x4, StorageBinding = 0x8,
                          RenderAttachment = 0x10, All = 0x1f;
}
namespace ShaderStage {
inline constexpr uint32_t Vertex = 0x1, Fragment = 0x2, Compute = 0x4, All = 0x7;
}
namespace ColorWrite {
inline constexpr uint32_t Red = 0x1, Green = 0x2, Blue = 0x4, Alpha = 0x8, All = 0xf;
}
namespace MapMode {
inline constexpr uint32_t Read = 0x1, Write = 0x2;
}

enum class BufferMapState : uint8_t { Unmapped, Pending, Mapped };
enum class TextureDimension : uint8_t { D1, D2, D3 };
enum class TextureViewDimension : uint8_t { Undefined, D1, D2, D2Array, Cube, CubeArray, D3 };
enum class TextureAspect : uint8_t { All, StencilOnly, DepthOnly };
enum class AddressMode : uint8_t { ClampToEdge, Repeat, MirrorRepeat };
/// GPUFilterMode and GPUMipmapFilterMode.
enum class FilterMode : uint8_t { Nearest, Linear };
enum class CompareFunction : uint8_t {
    Undefined, Never, Less, Equal, LessEqual, Greater, NotEqual, GreaterEqual, Always
};
enum class BufferBindingType : uint8_t { Uniform, Storage, ReadOnlyStorage };
enum class SamplerBindingType : uint8_t { Filtering, NonFiltering, Comparison };
enum class TextureSampleType : uint8_t { Float, UnfilterableFloat, Depth, Sint, Uint };
enum class StorageTextureAccess : uint8_t { WriteOnly, ReadOnly, ReadWrite };
enum class PrimitiveTopology : uint8_t { PointList, LineList, LineStrip, TriangleList, TriangleStrip };
enum class IndexFormat : uint8_t { Undefined, Uint16, Uint32 };
enum class FrontFace : uint8_t { Ccw, Cw };
enum class CullMode : uint8_t { NoCull, Front, Back };
enum class BlendFactor : uint8_t {
    Zero, One, Src, OneMinusSrc, SrcAlpha, OneMinusSrcAlpha, Dst, OneMinusDst, DstAlpha, OneMinusDstAlpha,
    SrcAlphaSaturated, Constant, OneMinusConstant, Src1, OneMinusSrc1, Src1Alpha, OneMinusSrc1Alpha
};
enum class BlendOperation : uint8_t { Add, Subtract, ReverseSubtract, Min, Max };
enum class StencilOperation : uint8_t {
    Keep, Zero, Replace, Invert, IncrementClamp, DecrementClamp, IncrementWrap, DecrementWrap
};
enum class VertexStepMode : uint8_t { Vertex, Instance };
enum class VertexFormat : uint8_t {
    Uint8, Uint8x2, Uint8x4, Sint8, Sint8x2, Sint8x4, Unorm8, Unorm8x2, Unorm8x4, Snorm8, Snorm8x2, Snorm8x4,
    Uint16, Uint16x2, Uint16x4, Sint16, Sint16x2, Sint16x4, Unorm16, Unorm16x2, Unorm16x4,
    Snorm16, Snorm16x2, Snorm16x4, Float16, Float16x2, Float16x4, Float32, Float32x2, Float32x3, Float32x4,
    Uint32, Uint32x2, Uint32x3, Uint32x4, Sint32, Sint32x2, Sint32x3, Sint32x4, Unorm10_10_10_2, Unorm8x4Bgra
};
enum class LoadOp : uint8_t { Undefined, Load, Clear };
enum class StoreOp : uint8_t { Undefined, Store, Discard };
enum class QueryType : uint8_t { Occlusion, Timestamp };
/// GPUErrorFilter; an error's own kind is the same three.
enum class ErrorFilter : uint8_t { Validation, OutOfMemory, Internal };
enum class DeviceLostReason : uint8_t { Unknown, Destroyed };
enum class CanvasAlphaMode : uint8_t { Opaque, Premultiplied };
enum class PredefinedColorSpace : uint8_t { Srgb, DisplayP3 };
enum class CompilationMessageType : uint8_t { Error, Warning, Info };

template <class E>
struct EnumEntry {
    E value;
    std::string_view name;
};

/// Every value of E that has a WebIDL string.
template <class E>
std::span<const EnumEntry<E>> enumEntries();

template <class E>
std::string_view nameOf(E value) {
    for (const EnumEntry<E>& e : enumEntries<E>())
        if (e.value == value) return e.name;
    return "undefined";
}

template <class E>
std::optional<E> parseEnum(std::string_view name) {
    for (const EnumEntry<E>& e : enumEntries<E>())
        if (e.name == name) return e.value;
    return std::nullopt;
}

template <> std::span<const EnumEntry<BufferMapState>> enumEntries<BufferMapState>();
template <> std::span<const EnumEntry<TextureDimension>> enumEntries<TextureDimension>();
template <> std::span<const EnumEntry<TextureViewDimension>> enumEntries<TextureViewDimension>();
template <> std::span<const EnumEntry<TextureAspect>> enumEntries<TextureAspect>();
template <> std::span<const EnumEntry<AddressMode>> enumEntries<AddressMode>();
template <> std::span<const EnumEntry<FilterMode>> enumEntries<FilterMode>();
template <> std::span<const EnumEntry<CompareFunction>> enumEntries<CompareFunction>();
template <> std::span<const EnumEntry<BufferBindingType>> enumEntries<BufferBindingType>();
template <> std::span<const EnumEntry<SamplerBindingType>> enumEntries<SamplerBindingType>();
template <> std::span<const EnumEntry<TextureSampleType>> enumEntries<TextureSampleType>();
template <> std::span<const EnumEntry<StorageTextureAccess>> enumEntries<StorageTextureAccess>();
template <> std::span<const EnumEntry<PrimitiveTopology>> enumEntries<PrimitiveTopology>();
template <> std::span<const EnumEntry<IndexFormat>> enumEntries<IndexFormat>();
template <> std::span<const EnumEntry<FrontFace>> enumEntries<FrontFace>();
template <> std::span<const EnumEntry<CullMode>> enumEntries<CullMode>();
template <> std::span<const EnumEntry<BlendFactor>> enumEntries<BlendFactor>();
template <> std::span<const EnumEntry<BlendOperation>> enumEntries<BlendOperation>();
template <> std::span<const EnumEntry<StencilOperation>> enumEntries<StencilOperation>();
template <> std::span<const EnumEntry<VertexStepMode>> enumEntries<VertexStepMode>();
template <> std::span<const EnumEntry<VertexFormat>> enumEntries<VertexFormat>();
template <> std::span<const EnumEntry<LoadOp>> enumEntries<LoadOp>();
template <> std::span<const EnumEntry<StoreOp>> enumEntries<StoreOp>();
template <> std::span<const EnumEntry<QueryType>> enumEntries<QueryType>();
template <> std::span<const EnumEntry<ErrorFilter>> enumEntries<ErrorFilter>();
template <> std::span<const EnumEntry<DeviceLostReason>> enumEntries<DeviceLostReason>();
template <> std::span<const EnumEntry<CanvasAlphaMode>> enumEntries<CanvasAlphaMode>();
template <> std::span<const EnumEntry<PredefinedColorSpace>> enumEntries<PredefinedColorSpace>();
template <> std::span<const EnumEntry<CompilationMessageType>> enumEntries<CompilationMessageType>();

/// The type a shader sees a value as: a vertex input, an inter-stage
/// variable, a colour output, an override.
enum class ScalarType : uint8_t { Float32, Float16, Sint32, Uint32, Bool };

} // namespace bro::webgpu
