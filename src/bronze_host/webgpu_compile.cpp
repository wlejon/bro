// GPUShaderModuleDescriptor.code to what the core takes: the one place the
// binding meets the WGSL compiler.

#include "bronze_host/webgpu_internal.h"

#include "webgpu/spirv/shader_compiler.h"

namespace bro::bronze_host {

webgpu::ShaderModuleDescriptor gpuCompileShader(const std::string& code, const webgpu::GPUDevice& device) {
    using webgpu::FeatureName;
    webgpu::wgsl::Options options;
    options.f16 = device.has(FeatureName::ShaderF16);
    options.clipDistances = device.has(FeatureName::ClipDistances);
    options.dualSourceBlending = device.has(FeatureName::DualSourceBlending);
    options.subgroups = device.has(FeatureName::Subgroups);

    webgpu::spirv::CompiledShader made = webgpu::spirv::compileShader(code, options);
    webgpu::ShaderModuleDescriptor d;
    d.spirv = std::move(made.spirv);
    d.reflection = std::move(made.reflection);
    d.messages = std::move(made.messages);
    return d;
}

webgpu::FeatureSet gpuShaderFeatures() {
    using webgpu::FeatureName;
    return {FeatureName::ShaderF16, FeatureName::ClipDistances, FeatureName::DualSourceBlending,
            FeatureName::Subgroups};
}

std::span<const std::string_view> gpuLanguageFeatures() {
    static constexpr std::string_view kFeatures[] = {
        "readonly_and_readwrite_storage_textures", "packed_4x8_integer_dot_product", "unrestricted_pointer_parameters",
        "pointer_composite_access", "texture_and_sampler_let", "subgroup_id",
    };
    return kFeatures;
}

}  // namespace bro::bronze_host
