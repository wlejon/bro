#pragma once

// WebGPU on bro's Vulkan device: every interface of the standard, one C++
// class each. device.h says how a binding wraps them; in short:
//
//     auto adapter = GPUAdapter::request(context, shaderFeatures);   // null: requestAdapter() gives null
//     auto [device, failure, message] = adapter->requestDevice(descriptor);
//     ...
//     device->tick();      // every turn of the event loop, on each device alive (hold it weakly)
//     canvas.frameEnd();   // once a frame, after the scripts and before compositing: the image to draw
//     device->destroy();   // on each device alive, before the VulkanContext goes; its canvases go first
//
//   - Dictionaries are descriptors.h's structs, enumerations enums.h's and
//     formats.h's (parseEnum, parseTextureFormat, nameOf), limits and features
//     capabilities.h's (limitInfos, enumEntries<FeatureName>).
//   - The TypeErrors that are the conversion's are the binding's to throw: a
//     string that names nothing, a missing member, and a format of a feature
//     the device was not given (GPUDevice::allows).
//   - A shader module is SPIR-V and its description (shader_reflection.h),
//     with the compiler's messages; an error among them makes it invalid.
//   - A mapped range's memory is the buffer's own: detach the ArrayBuffers made
//     of it before unmap() or destroy(), of the buffer or of its device.

#include "webgpu/gpu/bindings.h"
#include "webgpu/gpu/canvas_context.h"
#include "webgpu/gpu/capabilities.h"
#include "webgpu/gpu/commands.h"
#include "webgpu/gpu/descriptors.h"
#include "webgpu/gpu/device.h"
#include "webgpu/gpu/encoders.h"
#include "webgpu/gpu/enums.h"
#include "webgpu/gpu/external_texture.h"
#include "webgpu/gpu/formats.h"
#include "webgpu/gpu/pipelines.h"
#include "webgpu/gpu/resources.h"
#include "webgpu/gpu/shader_reflection.h"
