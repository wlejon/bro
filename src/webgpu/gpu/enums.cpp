#include "webgpu/gpu/enums.h"

namespace bro::webgpu {

#define BRO_WEBGPU_ENUM(E, ...)                                     \
    template <>                                                     \
    std::span<const EnumEntry<E>> enumEntries<E>() {                \
        using enum E;                                               \
        static constexpr EnumEntry<E> kEntries[] = {__VA_ARGS__};   \
        return kEntries;                                            \
    }

BRO_WEBGPU_ENUM(BufferMapState, {Unmapped, "unmapped"}, {Pending, "pending"}, {Mapped, "mapped"})
BRO_WEBGPU_ENUM(TextureDimension, {D1, "1d"}, {D2, "2d"}, {D3, "3d"})
BRO_WEBGPU_ENUM(TextureViewDimension, {D1, "1d"}, {D2, "2d"}, {D2Array, "2d-array"}, {Cube, "cube"},
                {CubeArray, "cube-array"}, {D3, "3d"})
BRO_WEBGPU_ENUM(TextureAspect, {All, "all"}, {StencilOnly, "stencil-only"}, {DepthOnly, "depth-only"})
BRO_WEBGPU_ENUM(AddressMode, {ClampToEdge, "clamp-to-edge"}, {Repeat, "repeat"}, {MirrorRepeat, "mirror-repeat"})
BRO_WEBGPU_ENUM(FilterMode, {Nearest, "nearest"}, {Linear, "linear"})
BRO_WEBGPU_ENUM(CompareFunction, {Never, "never"}, {Less, "less"}, {Equal, "equal"}, {LessEqual, "less-equal"},
                {Greater, "greater"}, {NotEqual, "not-equal"}, {GreaterEqual, "greater-equal"}, {Always, "always"})
BRO_WEBGPU_ENUM(BufferBindingType, {Uniform, "uniform"}, {Storage, "storage"}, {ReadOnlyStorage, "read-only-storage"})
BRO_WEBGPU_ENUM(SamplerBindingType, {Filtering, "filtering"}, {NonFiltering, "non-filtering"},
                {Comparison, "comparison"})
BRO_WEBGPU_ENUM(TextureSampleType, {Float, "float"}, {UnfilterableFloat, "unfilterable-float"}, {Depth, "depth"},
                {Sint, "sint"}, {Uint, "uint"})
BRO_WEBGPU_ENUM(StorageTextureAccess, {WriteOnly, "write-only"}, {ReadOnly, "read-only"}, {ReadWrite, "read-write"})
BRO_WEBGPU_ENUM(PrimitiveTopology, {PointList, "point-list"}, {LineList, "line-list"}, {LineStrip, "line-strip"},
                {TriangleList, "triangle-list"}, {TriangleStrip, "triangle-strip"})
BRO_WEBGPU_ENUM(IndexFormat, {Uint16, "uint16"}, {Uint32, "uint32"})
BRO_WEBGPU_ENUM(FrontFace, {Ccw, "ccw"}, {Cw, "cw"})
BRO_WEBGPU_ENUM(CullMode, {NoCull, "none"}, {Front, "front"}, {Back, "back"})
BRO_WEBGPU_ENUM(BlendFactor, {Zero, "zero"}, {One, "one"}, {Src, "src"}, {OneMinusSrc, "one-minus-src"},
                {SrcAlpha, "src-alpha"}, {OneMinusSrcAlpha, "one-minus-src-alpha"}, {Dst, "dst"},
                {OneMinusDst, "one-minus-dst"}, {DstAlpha, "dst-alpha"}, {OneMinusDstAlpha, "one-minus-dst-alpha"},
                {SrcAlphaSaturated, "src-alpha-saturated"}, {Constant, "constant"},
                {OneMinusConstant, "one-minus-constant"}, {Src1, "src1"}, {OneMinusSrc1, "one-minus-src1"},
                {Src1Alpha, "src1-alpha"}, {OneMinusSrc1Alpha, "one-minus-src1-alpha"})
BRO_WEBGPU_ENUM(BlendOperation, {Add, "add"}, {Subtract, "subtract"}, {ReverseSubtract, "reverse-subtract"},
                {Min, "min"}, {Max, "max"})
BRO_WEBGPU_ENUM(StencilOperation, {Keep, "keep"}, {Zero, "zero"}, {Replace, "replace"}, {Invert, "invert"},
                {IncrementClamp, "increment-clamp"}, {DecrementClamp, "decrement-clamp"},
                {IncrementWrap, "increment-wrap"}, {DecrementWrap, "decrement-wrap"})
BRO_WEBGPU_ENUM(VertexStepMode, {Vertex, "vertex"}, {Instance, "instance"})
BRO_WEBGPU_ENUM(VertexFormat, {Uint8, "uint8"}, {Uint8x2, "uint8x2"}, {Uint8x4, "uint8x4"}, {Sint8, "sint8"},
                {Sint8x2, "sint8x2"}, {Sint8x4, "sint8x4"}, {Unorm8, "unorm8"}, {Unorm8x2, "unorm8x2"},
                {Unorm8x4, "unorm8x4"}, {Snorm8, "snorm8"}, {Snorm8x2, "snorm8x2"}, {Snorm8x4, "snorm8x4"},
                {Uint16, "uint16"}, {Uint16x2, "uint16x2"}, {Uint16x4, "uint16x4"}, {Sint16, "sint16"},
                {Sint16x2, "sint16x2"}, {Sint16x4, "sint16x4"}, {Unorm16, "unorm16"}, {Unorm16x2, "unorm16x2"},
                {Unorm16x4, "unorm16x4"}, {Snorm16, "snorm16"}, {Snorm16x2, "snorm16x2"}, {Snorm16x4, "snorm16x4"},
                {Float16, "float16"}, {Float16x2, "float16x2"}, {Float16x4, "float16x4"}, {Float32, "float32"},
                {Float32x2, "float32x2"}, {Float32x3, "float32x3"}, {Float32x4, "float32x4"}, {Uint32, "uint32"},
                {Uint32x2, "uint32x2"}, {Uint32x3, "uint32x3"}, {Uint32x4, "uint32x4"}, {Sint32, "sint32"},
                {Sint32x2, "sint32x2"}, {Sint32x3, "sint32x3"}, {Sint32x4, "sint32x4"},
                {Unorm10_10_10_2, "unorm10-10-10-2"}, {Unorm8x4Bgra, "unorm8x4-bgra"})
BRO_WEBGPU_ENUM(LoadOp, {Load, "load"}, {Clear, "clear"})
BRO_WEBGPU_ENUM(StoreOp, {Store, "store"}, {Discard, "discard"})
BRO_WEBGPU_ENUM(QueryType, {Occlusion, "occlusion"}, {Timestamp, "timestamp"})
BRO_WEBGPU_ENUM(ErrorFilter, {Validation, "validation"}, {OutOfMemory, "out-of-memory"}, {Internal, "internal"})
BRO_WEBGPU_ENUM(DeviceLostReason, {Unknown, "unknown"}, {Destroyed, "destroyed"})
BRO_WEBGPU_ENUM(CanvasAlphaMode, {Opaque, "opaque"}, {Premultiplied, "premultiplied"})
BRO_WEBGPU_ENUM(PredefinedColorSpace, {Srgb, "srgb"}, {DisplayP3, "display-p3"})
BRO_WEBGPU_ENUM(CompilationMessageType, {Error, "error"}, {Warning, "warning"}, {Info, "info"})

#undef BRO_WEBGPU_ENUM

} // namespace bro::webgpu
