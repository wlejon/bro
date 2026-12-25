#include "webgpu/spirv/shader_compiler.h"

#include "webgpu/spirv/spirv_generate.h"
#include "webgpu/wgsl/wgsl_syntax.h"
#include "webgpu/wgsl/wgsl_uniformity.h"

#include <algorithm>
#include <memory>
#include <unordered_map>

namespace bro::webgpu::spirv {

namespace {

ScalarType scalarType(const wgsl::Type* t) {
    switch (t->scalar->kind) {
        case wgsl::TypeKind::Bool: return ScalarType::Bool;
        case wgsl::TypeKind::I32: return ScalarType::Sint32;
        case wgsl::TypeKind::U32: return ScalarType::Uint32;
        case wgsl::TypeKind::F16: return ScalarType::Float16;
        default: return ScalarType::Float32;
    }
}

TextureViewDimension viewDimension(wgsl::TextureDim d) {
    switch (d) {
        case wgsl::TextureDim::D1: return TextureViewDimension::D1;
        case wgsl::TextureDim::D2: return TextureViewDimension::D2;
        case wgsl::TextureDim::D2Array: return TextureViewDimension::D2Array;
        case wgsl::TextureDim::D3: return TextureViewDimension::D3;
        case wgsl::TextureDim::Cube: return TextureViewDimension::Cube;
        case wgsl::TextureDim::CubeArray: return TextureViewDimension::CubeArray;
    }
    return TextureViewDimension::D2;
}

TextureFormat textureFormat(wgsl::TexelFormat f) {
    switch (f) {
        case wgsl::TexelFormat::R8Unorm: return TextureFormat::R8Unorm;
        case wgsl::TexelFormat::R8Snorm: return TextureFormat::R8Snorm;
        case wgsl::TexelFormat::R8Uint: return TextureFormat::R8Uint;
        case wgsl::TexelFormat::R8Sint: return TextureFormat::R8Sint;
        case wgsl::TexelFormat::R16Uint: return TextureFormat::R16Uint;
        case wgsl::TexelFormat::R16Sint: return TextureFormat::R16Sint;
        case wgsl::TexelFormat::R16Float: return TextureFormat::R16Float;
        case wgsl::TexelFormat::Rg8Unorm: return TextureFormat::RG8Unorm;
        case wgsl::TexelFormat::Rg8Snorm: return TextureFormat::RG8Snorm;
        case wgsl::TexelFormat::Rg8Uint: return TextureFormat::RG8Uint;
        case wgsl::TexelFormat::Rg8Sint: return TextureFormat::RG8Sint;
        case wgsl::TexelFormat::R32Uint: return TextureFormat::R32Uint;
        case wgsl::TexelFormat::R32Sint: return TextureFormat::R32Sint;
        case wgsl::TexelFormat::R32Float: return TextureFormat::R32Float;
        case wgsl::TexelFormat::Rg16Uint: return TextureFormat::RG16Uint;
        case wgsl::TexelFormat::Rg16Sint: return TextureFormat::RG16Sint;
        case wgsl::TexelFormat::Rg16Float: return TextureFormat::RG16Float;
        case wgsl::TexelFormat::Rgba8Unorm: return TextureFormat::RGBA8Unorm;
        case wgsl::TexelFormat::Rgba8Snorm: return TextureFormat::RGBA8Snorm;
        case wgsl::TexelFormat::Rgba8Uint: return TextureFormat::RGBA8Uint;
        case wgsl::TexelFormat::Rgba8Sint: return TextureFormat::RGBA8Sint;
        case wgsl::TexelFormat::Bgra8Unorm: return TextureFormat::BGRA8Unorm;
        case wgsl::TexelFormat::Rgb10a2Uint: return TextureFormat::RGB10A2Uint;
        case wgsl::TexelFormat::Rgb10a2Unorm: return TextureFormat::RGB10A2Unorm;
        case wgsl::TexelFormat::Rg11b10Ufloat: return TextureFormat::RG11B10Ufloat;
        case wgsl::TexelFormat::Rg32Uint: return TextureFormat::RG32Uint;
        case wgsl::TexelFormat::Rg32Sint: return TextureFormat::RG32Sint;
        case wgsl::TexelFormat::Rg32Float: return TextureFormat::RG32Float;
        case wgsl::TexelFormat::Rgba16Uint: return TextureFormat::RGBA16Uint;
        case wgsl::TexelFormat::Rgba16Sint: return TextureFormat::RGBA16Sint;
        case wgsl::TexelFormat::Rgba16Float: return TextureFormat::RGBA16Float;
        case wgsl::TexelFormat::Rgba32Uint: return TextureFormat::RGBA32Uint;
        case wgsl::TexelFormat::Rgba32Sint: return TextureFormat::RGBA32Sint;
        case wgsl::TexelFormat::Rgba32Float: return TextureFormat::RGBA32Float;
        // WebGPU's own list has no 16-bit normalized formats.
        case wgsl::TexelFormat::R16Unorm:
        case wgsl::TexelFormat::R16Snorm:
        case wgsl::TexelFormat::Rg16Unorm:
        case wgsl::TexelFormat::Rg16Snorm:
        case wgsl::TexelFormat::Rgba16Unorm:
        case wgsl::TexelFormat::Rgba16Snorm:
        case wgsl::TexelFormat::None: break;
    }
    return TextureFormat::Undefined;
}

ShaderResource resourceOf(const wgsl::Var& v) {
    ShaderResource r;
    const wgsl::Type* t = v.type;
    r.name = v.name;
    r.group = static_cast<uint32_t>(v.group);
    r.binding = static_cast<uint32_t>(v.binding);
    if (t->isSampler()) {
        r.kind = ShaderResource::Kind::Sampler;
        r.comparison = t->kind == wgsl::TypeKind::SamplerComparison;
        return r;
    }
    if (!t->isTexture()) {
        r.bufferType = v.space == wgsl::AddressSpace::Uniform  ? BufferBindingType::Uniform
                       : v.access == wgsl::Access::Read ? BufferBindingType::ReadOnlyStorage
                                                        : BufferBindingType::Storage;
        r.minBindingSize = t->size;
        return r;
    }
    if (t->texture == wgsl::TextureKind::External) {
        r.kind = ShaderResource::Kind::ExternalTexture;
        return r;
    }
    r.viewDimension = viewDimension(t->dim);
    if (t->texture == wgsl::TextureKind::Storage) {
        r.kind = ShaderResource::Kind::StorageTexture;
        r.access = t->access == wgsl::Access::Read    ? StorageTextureAccess::ReadOnly
                   : t->access == wgsl::Access::Write ? StorageTextureAccess::WriteOnly
                                                      : StorageTextureAccess::ReadWrite;
        r.storageFormat = textureFormat(t->format);
        if (r.storageFormat == TextureFormat::Undefined)
            throw wgsl::CompileError{v.span, "a storage texture cannot be of the format " + std::string(wgsl::spelling(t->format)) + " here"};
        return r;
    }
    r.kind = ShaderResource::Kind::Texture;
    r.multisampled = t->texture == wgsl::TextureKind::Multisampled || t->texture == wgsl::TextureKind::DepthMultisampled;
    if (t->isDepthTexture()) r.sampleType = TextureSampleType::Depth;
    else if (t->element->kind == wgsl::TypeKind::I32) r.sampleType = TextureSampleType::Sint;
    else if (t->element->kind == wgsl::TypeKind::U32) r.sampleType = TextureSampleType::Uint;
    return r;
}

std::vector<ShaderVariable> variablesOf(const std::vector<wgsl::IoSlot>& slots) {
    std::vector<ShaderVariable> out;
    for (const wgsl::IoSlot& s : slots) {
        if (s.io.location < 0) continue;
        ShaderVariable v;
        v.location = static_cast<uint32_t>(s.io.location);
        v.type = scalarType(s.type);
        v.components = static_cast<uint32_t>(s.type->width());
        v.blendSrc = s.io.blendSrc > 0 ? 1 : 0;
        switch (s.io.interpolation) {
            case wgsl::Interpolation::Perspective: v.interpolation = ShaderVariable::Interpolation::Perspective; break;
            case wgsl::Interpolation::Linear: v.interpolation = ShaderVariable::Interpolation::Linear; break;
            case wgsl::Interpolation::Flat: v.interpolation = ShaderVariable::Interpolation::Flat; break;
        }
        switch (s.io.sampling) {
            case wgsl::Sampling::Center: v.sampling = ShaderVariable::Sampling::Center; break;
            case wgsl::Sampling::Centroid: v.sampling = ShaderVariable::Sampling::Centroid; break;
            case wgsl::Sampling::Sample: v.sampling = ShaderVariable::Sampling::Sample; break;
            case wgsl::Sampling::First: v.sampling = ShaderVariable::Sampling::First; break;
            case wgsl::Sampling::Either: v.sampling = ShaderVariable::Sampling::Either; break;
        }
        out.push_back(v);
    }
    return out;
}

// An external texture's other bindings have to be free.
void checkExternals(const wgsl::EntryPoint& e) {
    for (const wgsl::Var* x : e.resources) {
        if (!x->type->isTexture() || x->type->texture != wgsl::TextureKind::External) continue;
        if (static_cast<uint32_t>(x->binding) > kMaxExternalBinding)
            throw wgsl::CompileError{x->span, "a texture_external can be at a @binding of at most " + std::to_string(kMaxExternalBinding) + " here"};
        const ExternalBindings more = externalBindings(static_cast<uint32_t>(x->binding));
        for (const wgsl::Var* v : e.resources) {
            const uint32_t at = static_cast<uint32_t>(v->binding);
            if (v->group == x->group && (at == more.plane1 || at == more.params))
                throw wgsl::CompileError{v->span, "@binding(" + std::to_string(at) + ") is kept for the texture_external '" + x->name + "' in its group"};
        }
    }
}

} // namespace

ShaderReflection reflect(const wgsl::Module& module) {
    ShaderReflection out;
    std::unordered_map<const wgsl::Var*, uint32_t> indexOf;
    for (const wgsl::Var* v : module.globals) {
        if (!v->isResource()) continue;
        indexOf[v] = static_cast<uint32_t>(out.resources.size());
        out.resources.push_back(resourceOf(*v));
    }
    for (const wgsl::Var* v : module.overrides) {
        ShaderOverride o;
        o.key = v->id >= 0 ? std::to_string(v->id) : v->name;
        o.specId = static_cast<uint32_t>(out.overrides.size());
        o.type = scalarType(v->type);
        o.hasDefault = v->init != nullptr;
        indexOf[v] = o.specId;
        out.overrides.push_back(std::move(o));
    }

    // What the overrides are where a pipeline gives none. One may be made of a later one.
    wgsl::OverrideValues values;
    std::string why;
    for (bool more = true; more;) {
        more = false;
        for (const wgsl::Var* v : module.overrides) {
            if (!v->init || values.count(v)) continue;
            if (auto value = wgsl::evaluate(*v->init, values, why)) {
                values[v] = std::move(*value);
                more = true;
            }
        }
    }

    for (const wgsl::EntryPoint& e : module.entryPoints) {
        ShaderEntryPoint p;
        p.name = e.name;
        p.stage = e.stage == wgsl::ShaderStage::Vertex ? ShaderStage::Vertex : e.stage == wgsl::ShaderStage::Fragment ? ShaderStage::Fragment : ShaderStage::Compute;
        for (const wgsl::Var* v : e.resources) p.resources.push_back(indexOf.at(v));
        for (const wgsl::Var* v : e.overrides) p.overrides.push_back(indexOf.at(v));
        for (const wgsl::SampledPair& s : e.sampled) p.sampledPairs.push_back({indexOf.at(s.texture), indexOf.at(s.sampler)});
        p.inputs = variablesOf(e.inputs);
        p.outputs = variablesOf(e.outputs);
        p.writesFragDepth = e.output(wgsl::BuiltinValue::FragDepth) != nullptr;
        p.writesSampleMask = e.output(wgsl::BuiltinValue::SampleMask) != nullptr;
        p.usesSampleIndex = e.input(wgsl::BuiltinValue::SampleIndex) != nullptr;
        if (e.stage == wgsl::ShaderStage::Fragment)
            for (const wgsl::IoSlot& s : e.inputs) p.usesSampleIndex = p.usesSampleIndex || s.io.sampling == wgsl::Sampling::Sample;
        if (const wgsl::IoSlot* clip = e.output(wgsl::BuiltinValue::ClipDistances)) p.clipDistances = clip->type->count;
        if (e.stage == wgsl::ShaderStage::Compute) {
            p.workgroupSize = wgsl::workgroupSize(e, values);
            for (size_t i = 0; i < 3; ++i) {
                p.workgroupSize[i] = std::max(p.workgroupSize[i], 1u);
                const wgsl::Expr& size = *e.func->workgroupSize[i];
                if (size.kind == wgsl::Expr::Kind::Var) p.workgroupSizeOverride[i] = static_cast<int32_t>(indexOf.at(size.var));
            }
        }
        for (const wgsl::Var* v : e.workgroupVars) p.workgroupStorageBytes += (wgsl::sizeOf(v->type, values) + 15) / 16 * 16;
        out.entryPoints.push_back(std::move(p));
    }
    return out;
}

CompiledShader compileShader(std::string_view source, const wgsl::Options& options, bool boundRuntimeArrays) {
    CompiledShader out;
    std::vector<wgsl::Message> messages;
    const std::unique_ptr<wgsl::Module> module = wgsl::compile(source, options, messages);
    if (module && wgsl::checkUniformity(*module, messages)) {
        try {
            for (const wgsl::EntryPoint& e : module->entryPoints) checkExternals(e);
            out.reflection = reflect(*module);
            GenerateOptions how;
            how.boundRuntimeArrays = boundRuntimeArrays;
            out.spirv = generate(*module, how);
        } catch (const wgsl::CompileError& e) {
            messages.push_back(module->locate(e.span, wgsl::Severity::Error, e.text));
            out.reflection = {};
        }
    }
    for (wgsl::Message& m : messages) {
        if (m.severity == wgsl::Severity::Off) continue;
        CompilationMessage c;
        c.type = m.severity == wgsl::Severity::Error ? CompilationMessageType::Error : m.severity == wgsl::Severity::Warning ? CompilationMessageType::Warning : CompilationMessageType::Info;
        c.message = std::move(m.text);
        c.lineNum = m.line;
        c.linePos = m.column;
        c.offset = m.offset;
        c.length = m.length;
        out.messages.push_back(std::move(c));
    }
    return out;
}

} // namespace bro::webgpu::spirv
