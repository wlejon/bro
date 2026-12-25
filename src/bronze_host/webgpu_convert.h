#pragma once

// WebIDL's conversions for WebGPU's dictionaries: defaults, required members,
// [EnforceRange] integers, enumerations and sequences. What is wrong is a
// TypeError that names the member: "createRenderPipeline:
// fragment.targets[0].format: "rgb8" is not a GPUTextureFormat".

#include "bronze_host/host_builder.h"

#include "webgpu/gpu/descriptors.h"
#include "webgpu/gpu/device.h"

#include <cmath>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace bro::bronze_host {

/// Where a value is: a call, and the members and elements down from it. It
/// lives on the stack, and is written out only for an error.
struct GpuPath {
    const char* name = nullptr;       // null: an element
    const GpuPath* parent = nullptr;  // null: the call
    uint32_t index = 0;
    std::string text() const;
};

[[noreturn]] void gpuTypeError(const GpuPath& at, const std::string& what);
[[noreturn]] void gpuRangeError(const char* call, const char* argument, double value);
/// Throws the DOMException `name`.
[[noreturn]] void gpuDomError(const char* name, const std::string& message);

/// [EnforceRange] of an argument that is a number already (a missing one is NaN).
inline uint32_t gpuU32(double v, const char* call, const char* argument) {
    const double t = std::trunc(v);
    if (!(t >= 0.0 && t <= 4294967295.0)) gpuRangeError(call, argument, v);
    return static_cast<uint32_t>(t);
}
inline uint64_t gpuU64(double v, const char* call, const char* argument) {
    const double t = std::trunc(v);
    if (!(t >= 0.0 && t <= 9007199254740991.0)) gpuRangeError(call, argument, v);
    return static_cast<uint64_t>(t);
}
inline int32_t gpuI32(double v, const char* call, const char* argument) {
    const double t = std::trunc(v);
    if (!(t >= -2147483648.0 && t <= 2147483647.0)) gpuRangeError(call, argument, v);
    return static_cast<int32_t>(t);
}
inline float gpuF32(double v, const char* call, const char* argument) {
    if (!std::isfinite(v) || std::fabs(v) > 3.4028235677973366e38) gpuRangeError(call, argument, v);
    return static_cast<float>(v);
}
inline std::optional<uint64_t> gpuU64(const std::optional<double>& v, const char* call, const char* argument) {
    if (!v) return std::nullopt;
    return gpuU64(*v, call, argument);
}

/// ToNumber, of an object too.
double gpuNumber(Value v, const GpuPath& at);
/// ToNumber, then an integer from `least` to `most`; else a TypeError.
double gpuInteger(Value v, const GpuPath& at, double least, double most);

/// What an enumeration is called in a message.
template <class E>
inline constexpr const char* kGpuEnumName = "value";
#define BRO_GPU_ENUM_NAME(E, name) \
    template <>                    \
    inline constexpr const char* kGpuEnumName<webgpu::E> = name;
BRO_GPU_ENUM_NAME(TextureDimension, "GPUTextureDimension")
BRO_GPU_ENUM_NAME(TextureViewDimension, "GPUTextureViewDimension")
BRO_GPU_ENUM_NAME(TextureAspect, "GPUTextureAspect")
BRO_GPU_ENUM_NAME(AddressMode, "GPUAddressMode")
BRO_GPU_ENUM_NAME(FilterMode, "GPUFilterMode")
BRO_GPU_ENUM_NAME(CompareFunction, "GPUCompareFunction")
BRO_GPU_ENUM_NAME(BufferBindingType, "GPUBufferBindingType")
BRO_GPU_ENUM_NAME(SamplerBindingType, "GPUSamplerBindingType")
BRO_GPU_ENUM_NAME(TextureSampleType, "GPUTextureSampleType")
BRO_GPU_ENUM_NAME(StorageTextureAccess, "GPUStorageTextureAccess")
BRO_GPU_ENUM_NAME(PrimitiveTopology, "GPUPrimitiveTopology")
BRO_GPU_ENUM_NAME(IndexFormat, "GPUIndexFormat")
BRO_GPU_ENUM_NAME(FrontFace, "GPUFrontFace")
BRO_GPU_ENUM_NAME(CullMode, "GPUCullMode")
BRO_GPU_ENUM_NAME(BlendFactor, "GPUBlendFactor")
BRO_GPU_ENUM_NAME(BlendOperation, "GPUBlendOperation")
BRO_GPU_ENUM_NAME(StencilOperation, "GPUStencilOperation")
BRO_GPU_ENUM_NAME(VertexStepMode, "GPUVertexStepMode")
BRO_GPU_ENUM_NAME(VertexFormat, "GPUVertexFormat")
BRO_GPU_ENUM_NAME(LoadOp, "GPULoadOp")
BRO_GPU_ENUM_NAME(StoreOp, "GPUStoreOp")
BRO_GPU_ENUM_NAME(QueryType, "GPUQueryType")
BRO_GPU_ENUM_NAME(ErrorFilter, "GPUErrorFilter")
BRO_GPU_ENUM_NAME(CanvasAlphaMode, "GPUCanvasAlphaMode")
BRO_GPU_ENUM_NAME(PredefinedColorSpace, "PredefinedColorSpace")
BRO_GPU_ENUM_NAME(FeatureName, "GPUFeatureName")
#undef BRO_GPU_ENUM_NAME

[[noreturn]] void gpuNotEnum(const GpuPath& at, const std::string& text, const char* type);

template <class E>
E gpuEnum(Value v, const GpuPath& at) {
    const std::string text = ev::isObject(v) || ev::isSymbol(v) ? std::string("[object]") : ev::toUtf8(v);
    const std::optional<E> e = webgpu::parseEnum<E>(text);
    if (!e) gpuNotEnum(at, text, kGpuEnumName<E>);
    return *e;
}
webgpu::TextureFormat gpuFormat(Value v, const GpuPath& at);

/// A dictionary being read. Null and undefined are one with no members.
class GpuDict {
public:
    GpuDict(Value v, const GpuPath& at);

    const GpuPath& at() const { return at_; }
    GpuPath path(const char* name) const { return {name, &at_, 0}; }
    /// The member, undefined when it is not there.
    Value get(const char* name) const { return there_ ? ev::getProperty(v_, name) : ev::undefined(); }
    /// The member, or a TypeError.
    Value need(const char* name) const;

    std::string label() const { return string("label"); }
    std::string string(const char* name) const;
    bool boolean(const char* name, bool otherwise = false) const {
        const Value v = get(name);
        return ev::isUndefined(v) ? otherwise : ev::toBool(v);
    }
    uint32_t u32(const char* name, uint32_t otherwise) const { return optU32(name).value_or(otherwise); }
    uint64_t u64(const char* name, uint64_t otherwise) const { return optU64(name).value_or(otherwise); }
    uint32_t needU32(const char* name) const { return static_cast<uint32_t>(gpuInteger(need(name), path(name), 0, 4294967295.0)); }
    uint64_t needU64(const char* name) const { return static_cast<uint64_t>(gpuInteger(need(name), path(name), 0, 9007199254740991.0)); }
    std::optional<uint32_t> optU32(const char* name) const {
        const Value v = get(name);
        if (ev::isUndefined(v)) return std::nullopt;
        return static_cast<uint32_t>(gpuInteger(v, path(name), 0, 4294967295.0));
    }
    std::optional<uint64_t> optU64(const char* name) const {
        const Value v = get(name);
        if (ev::isUndefined(v)) return std::nullopt;
        return static_cast<uint64_t>(gpuInteger(v, path(name), 0, 9007199254740991.0));
    }
    int32_t i32(const char* name, int32_t otherwise) const {
        const Value v = get(name);
        return ev::isUndefined(v) ? otherwise : static_cast<int32_t>(gpuInteger(v, path(name), -2147483648.0, 2147483647.0));
    }
    std::optional<float> optF32(const char* name) const;
    float f32(const char* name, float otherwise) const { return optF32(name).value_or(otherwise); }

    template <class E>
    E enumeration(const char* name, E otherwise) const {
        const Value v = get(name);
        return ev::isUndefined(v) ? otherwise : gpuEnum<E>(v, path(name));
    }
    template <class E>
    E needEnum(const char* name) const {
        return gpuEnum<E>(need(name), path(name));
    }
    webgpu::TextureFormat format(const char* name) const {
        const Value v = get(name);
        return ev::isUndefined(v) ? webgpu::TextureFormat::Undefined : gpuFormat(v, path(name));
    }
    webgpu::TextureFormat needFormat(const char* name) const { return gpuFormat(need(name), path(name)); }

private:
    Value v_;
    const GpuPath& at_;
    bool there_;
};

/// A sequence<T>: an array, a typed array or anything else that is iterable.
class GpuList {
public:
    GpuList(Value v, const GpuPath& at);
    uint32_t size() const { return size_; }
    Value operator[](uint32_t i) const { return ev::getElement(v_, i); }
    GpuPath path(uint32_t i) const { return {nullptr, &at_, i}; }

private:
    Value v_;
    const GpuPath& at_;
    uint32_t size_ = 0;
};

/// Object.keys, of a record<DOMString, T>.
std::vector<std::string> gpuKeys(Value record, const GpuPath& at);

webgpu::Extent3D gpuExtent(Value v, const GpuPath& at);
webgpu::Origin3D gpuOrigin(Value v, const GpuPath& at);
webgpu::Color gpuColor(Value v, const GpuPath& at);

/// A format of a feature the device was not given is a TypeError.
void gpuAllow(const webgpu::GPUDevice& device, webgpu::TextureFormat format, const GpuPath& at);

// The dictionaries (webgpu_descriptors.cpp).
webgpu::BufferDescriptor gpuBufferDescriptor(Value v, const GpuPath& at);
webgpu::TextureDescriptor gpuTextureDescriptor(Value v, const GpuPath& at, const webgpu::GPUDevice& device);
webgpu::TextureViewDescriptor gpuTextureViewDescriptor(Value v, const GpuPath& at, const webgpu::GPUDevice& device);
webgpu::SamplerDescriptor gpuSamplerDescriptor(Value v, const GpuPath& at);
webgpu::BindGroupLayoutDescriptor gpuBindGroupLayoutDescriptor(Value v, const GpuPath& at,
                                                               const webgpu::GPUDevice& device);
webgpu::PipelineLayoutDescriptor gpuPipelineLayoutDescriptor(Value v, const GpuPath& at);
webgpu::BindGroupDescriptor gpuBindGroupDescriptor(Value v, const GpuPath& at);
webgpu::ComputePipelineDescriptor gpuComputePipelineDescriptor(Value v, const GpuPath& at);
webgpu::RenderPipelineDescriptor gpuRenderPipelineDescriptor(Value v, const GpuPath& at,
                                                             const webgpu::GPUDevice& device);
webgpu::QuerySetDescriptor gpuQuerySetDescriptor(Value v, const GpuPath& at);
webgpu::RenderBundleEncoderDescriptor gpuRenderBundleEncoderDescriptor(Value v, const GpuPath& at,
                                                                       const webgpu::GPUDevice& device);
webgpu::RenderPassDescriptor gpuRenderPassDescriptor(Value v, const GpuPath& at);
webgpu::ComputePassDescriptor gpuComputePassDescriptor(Value v, const GpuPath& at);
webgpu::TexelCopyBufferLayout gpuTexelCopyBufferLayout(Value v, const GpuPath& at);
webgpu::TexelCopyBufferInfo gpuTexelCopyBufferInfo(Value v, const GpuPath& at);
webgpu::TexelCopyTextureInfo gpuTexelCopyTextureInfo(Value v, const GpuPath& at);

}  // namespace bro::bronze_host
