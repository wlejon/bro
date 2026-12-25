#pragma once

// WGSL to what GPUDevice::createShaderModule takes: a ShaderModuleDescriptor's
// spirv, reflection and messages are a CompiledShader's.

#include "webgpu/gpu/shader_reflection.h"
#include "webgpu/wgsl/wgsl_ast.h"

#include <cstdint>
#include <string_view>
#include <vector>

namespace bro::webgpu::spirv {

struct CompiledShader {
    std::vector<uint32_t> spirv;  // empty if one of the messages is an error
    ShaderReflection reflection;
    std::vector<CompilationMessage> messages;
};

/// Read, check and translate a module. `boundRuntimeArrays`: see GenerateOptions.
CompiledShader compileShader(std::string_view source, const wgsl::Options& options, bool boundRuntimeArrays = true);

/// What a pipeline has to know of a module. Throws wgsl::CompileError for a
/// storage format WebGPU has no name for.
ShaderReflection reflect(const wgsl::Module& module);

} // namespace bro::webgpu::spirv
