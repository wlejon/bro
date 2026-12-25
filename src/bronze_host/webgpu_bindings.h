#pragma once

// What the rest of the host layer uses of the WebGPU binding.

#include "embed/embed.h"

#include <cstdint>
#include <memory>
#include <vector>

namespace bro::dom { class Element; }
namespace bro::webgpu { class GPUCanvasContext; }

namespace bro::bronze_host {

/// Defines navigator.gpu and every GPU* class, on the first touch of any.
void installWebGPUGlobals();

/// A GPUCanvasContext over an engine canvas's.
bronze::Value makeWebGPUCanvasContext(const std::shared_ptr<webgpu::GPUCanvasContext>& context, bronze::Value canvas);

/// A 'webgpu' canvas's picture, as straight RGBA rows (transparent while it is
/// blank). False when `el` is not one, or has no size.
bool readWebGPUCanvas(const dom::Element* el, std::vector<uint8_t>& rgba, int& width, int& height);

/// The globals that are C++ classes, and those js/webgpu.js defines.
inline constexpr const char* kWebGPUClassGlobals[] = {
    "GPUQueue", "GPUBuffer", "GPUTexture", "GPUTextureView", "GPUExternalTexture", "GPUSampler",
    "GPUBindGroupLayout", "GPUPipelineLayout", "GPUBindGroup", "GPUShaderModule", "GPUComputePipeline",
    "GPURenderPipeline", "GPUCommandBuffer", "GPURenderBundle", "GPUQuerySet", "GPURenderPassEncoder",
    "GPURenderBundleEncoder", "GPUComputePassEncoder", "GPUCommandEncoder", "GPUCanvasContext",
};
inline constexpr const char* kWebGPUScriptGlobals[] = {
    "GPU", "GPUAdapter", "GPUAdapterInfo", "GPUDevice", "GPUSupportedFeatures", "GPUSupportedLimits",
    "WGSLLanguageFeatures", "GPUError", "GPUValidationError", "GPUOutOfMemoryError", "GPUInternalError",
    "GPUPipelineError", "GPUUncapturedErrorEvent", "GPUDeviceLostInfo", "GPUCompilationInfo",
    "GPUCompilationMessage", "GPUBufferUsage", "GPUTextureUsage", "GPUShaderStage", "GPUMapMode", "GPUColorWrite",
};

}  // namespace bro::bronze_host
