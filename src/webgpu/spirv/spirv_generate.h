#pragma once

// SPIR-V 1.6 for Vulkan 1.3 from a checked WGSL module, as
// webgpu/gpu/shader_reflection.h asks for it. compileShader()
// (shader_compiler.h) is the way from source; this is its middle part.

#include "webgpu/wgsl/wgsl_ast.h"

#include <cstdint>
#include <vector>

namespace bro::webgpu::spirv {

struct GenerateOptions {
    /// The overrides' values, from wgsl::resolveOverrides: they become plain
    /// constants. Null: each is a specialization constant, whose SpecId is its
    /// place in Module::overrides, and one module does for every pipeline.
    const wgsl::OverrideValues* overrides = nullptr;
    /// Keep an index into a runtime-sized array below its length. Only a device
    /// with robustBufferAccess2 does so itself.
    bool boundRuntimeArrays = true;
};

/// Every entry point of the module in one SPIR-V module. Throws
/// wgsl::CompileError for the few things a specialization constant cannot say:
/// a size worked out from an override in floating point.
std::vector<uint32_t> generate(wgsl::Module& module, const GenerateOptions& options = {});

// --- texture_external ----------------------------------------------------------
//
// One at @binding(b) is three bindings of its group: the first plane at b, and
// the second and an ExternalTextureParams, a uniform buffer, at
// externalBindings(b).

struct ExternalBindings {
    uint32_t plane1 = 0;
    uint32_t params = 0;
};
/// They are taken from 999 down, below WebGPU's maxBindingsPerBindGroup.
inline constexpr uint32_t kMaxExternalBinding = 332;
constexpr ExternalBindings externalBindings(uint32_t binding) { return {998u - 2u * binding, 999u - 2u * binding}; }

/// What the shader reads of an external texture beside its planes.
struct ExternalTextureParams {
    float toRgb[3][4] = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}};  // rows; r is row 0 times (y, u, v, 1)
    float coords[2][4] = {{1, 0, 0, 0}, {0, 1, 0, 0}};  // rows; (u, v, 1, 0) of the visible picture to u and v of the planes
    uint32_t size[2] = {1, 1};  // of the visible picture: what textureDimensions gives
    uint32_t planes = 1;        // 1: the first plane is the colour as it is; 2: it is y, and the second u and v
    uint32_t unused = 0;
};
static_assert(sizeof(ExternalTextureParams) == 96);

} // namespace bro::webgpu::spirv
