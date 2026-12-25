// Types as they lie in each kind of memory, constants, and overrides as
// specialization constants.

#include "webgpu/spirv/spirv_generator.h"
#include "webgpu/wgsl/wgsl_fold.h"

#include <algorithm>
#include <cstring>

namespace bro::webgpu::spirv {

// --- types -----------------------------------------------------------------------

namespace {

spv::ImageFormat imageFormat(TexelFormat f) {
    switch (f) {
        case TexelFormat::R8Unorm: return spv::ImageFormatR8;
        case TexelFormat::R8Snorm: return spv::ImageFormatR8Snorm;
        case TexelFormat::R8Uint: return spv::ImageFormatR8ui;
        case TexelFormat::R8Sint: return spv::ImageFormatR8i;
        case TexelFormat::R16Unorm: return spv::ImageFormatR16;
        case TexelFormat::R16Snorm: return spv::ImageFormatR16Snorm;
        case TexelFormat::R16Uint: return spv::ImageFormatR16ui;
        case TexelFormat::R16Sint: return spv::ImageFormatR16i;
        case TexelFormat::R16Float: return spv::ImageFormatR16f;
        case TexelFormat::Rg8Unorm: return spv::ImageFormatRg8;
        case TexelFormat::Rg8Snorm: return spv::ImageFormatRg8Snorm;
        case TexelFormat::Rg8Uint: return spv::ImageFormatRg8ui;
        case TexelFormat::Rg8Sint: return spv::ImageFormatRg8i;
        case TexelFormat::R32Uint: return spv::ImageFormatR32ui;
        case TexelFormat::R32Sint: return spv::ImageFormatR32i;
        case TexelFormat::R32Float: return spv::ImageFormatR32f;
        case TexelFormat::Rg16Unorm: return spv::ImageFormatRg16;
        case TexelFormat::Rg16Snorm: return spv::ImageFormatRg16Snorm;
        case TexelFormat::Rg16Uint: return spv::ImageFormatRg16ui;
        case TexelFormat::Rg16Sint: return spv::ImageFormatRg16i;
        case TexelFormat::Rg16Float: return spv::ImageFormatRg16f;
        case TexelFormat::Rgba8Unorm: return spv::ImageFormatRgba8;
        case TexelFormat::Rgba8Snorm: return spv::ImageFormatRgba8Snorm;
        case TexelFormat::Rgba8Uint: return spv::ImageFormatRgba8ui;
        case TexelFormat::Rgba8Sint: return spv::ImageFormatRgba8i;
        case TexelFormat::Rgb10a2Uint: return spv::ImageFormatRgb10a2ui;
        case TexelFormat::Rgb10a2Unorm: return spv::ImageFormatRgb10A2;
        case TexelFormat::Rg11b10Ufloat: return spv::ImageFormatR11fG11fB10f;
        case TexelFormat::Rg32Uint: return spv::ImageFormatRg32ui;
        case TexelFormat::Rg32Sint: return spv::ImageFormatRg32i;
        case TexelFormat::Rg32Float: return spv::ImageFormatRg32f;
        case TexelFormat::Rgba16Unorm: return spv::ImageFormatRgba16;
        case TexelFormat::Rgba16Snorm: return spv::ImageFormatRgba16Snorm;
        case TexelFormat::Rgba16Uint: return spv::ImageFormatRgba16ui;
        case TexelFormat::Rgba16Sint: return spv::ImageFormatRgba16i;
        case TexelFormat::Rgba16Float: return spv::ImageFormatRgba16f;
        case TexelFormat::Rgba32Uint: return spv::ImageFormatRgba32ui;
        case TexelFormat::Rgba32Sint: return spv::ImageFormatRgba32i;
        case TexelFormat::Rgba32Float: return spv::ImageFormatRgba32f;
        // SPIR-V has no name for it: it is read and written without one.
        case TexelFormat::Bgra8Unorm:
        case TexelFormat::None: break;
    }
    return spv::ImageFormatUnknown;
}

// Those every device has are of 32 bits a component, or four components of
// anything but rgba16unorm and rgba16snorm.
bool isExtended(TexelFormat f) {
    switch (f) {
        case TexelFormat::R32Uint:
        case TexelFormat::R32Sint:
        case TexelFormat::R32Float:
        case TexelFormat::Rgba8Unorm:
        case TexelFormat::Rgba8Snorm:
        case TexelFormat::Rgba8Uint:
        case TexelFormat::Rgba8Sint:
        case TexelFormat::Rgba16Uint:
        case TexelFormat::Rgba16Sint:
        case TexelFormat::Rgba16Float:
        case TexelFormat::Rgba32Uint:
        case TexelFormat::Rgba32Sint:
        case TexelFormat::Rgba32Float:
        case TexelFormat::Bgra8Unorm:
        case TexelFormat::None: return false;
        default: return true;
    }
}

bool isZero(const Value& v, size_t at, size_t n) {
    const Scalar zero{};
    for (size_t i = at; i < at + n; ++i)
        if (std::memcmp(&v[i], &zero, sizeof zero) != 0) return false;
    return true;
}

} // namespace

bool Generator::holdsLoose(const Type* t, Form form) {
    if (form != Form::Uniform) return false;
    if (t->isMatrix()) return isLoose(t, form);
    if (t->isArray()) return holdsLoose(t->element, form);
    if (t->isStruct())
        for (const StructMember& m : t->def->members)
            if (holdsLoose(m.type, form)) return true;
    return false;
}

uint32_t Generator::memberIndex(const StructDef& def, int member, Form form) {
    uint32_t at = 0;
    for (int i = 0; i < member; ++i) {
        const Type* t = def.members[static_cast<size_t>(i)].type;
        at += isLoose(t, form) ? t->cols : 1u;
    }
    return at;
}

Id Generator::type(const Type* t, Form form) {
    if (form != Form::Plain && t->scalar && t->scalar->kind == TypeKind::F16)
        m_.add_capability(form == Form::Storage ? spv::CapabilityStorageBuffer16BitAccess
                                                : spv::CapabilityUniformAndStorageBuffer16BitAccess);
    if (!t->isStruct() && !t->isArray()) form = Form::Plain;
    const auto key = std::make_pair(t, form);
    if (const auto it = types_.find(key); it != types_.end()) return it->second;

    Id id = 0;
    switch (t->kind) {
        case TypeKind::Void: id = m_.t_void(); break;
        case TypeKind::Bool: id = m_.t_bool(); break;
        case TypeKind::AbstractInt:
        case TypeKind::I32: id = m_.t_int(32, 1); break;
        case TypeKind::U32: id = m_.t_int(32); break;
        case TypeKind::AbstractFloat:
        case TypeKind::F32: id = m_.t_float(32); break;
        case TypeKind::F16: id = m_.t_float(16); break;
        case TypeKind::Vector: id = m_.t_vector(type(t->element), t->rows); break;
        case TypeKind::Matrix: id = m_.t_matrix(type(t->element), t->cols); break;
        case TypeKind::Atomic: id = type(t->element); break;
        case TypeKind::Struct: id = structType(*t->def, form, false); break;
        case TypeKind::Array: {
            Id element = 0;
            if (isLoose(t->element, form)) {
                element = m_.t_struct(std::vector<Id>(t->element->cols, type(t->element->element, form)));
                layMember(element, 0, t->element, 0, form);
            } else {
                element = type(t->element, form);
            }
            if (t->isRuntimeArray()) {
                id = m_.t_runtime_array(element);
            } else {
                const Id n = lengthId(t);
                id = m_.new_id();
                m_.register_type(id, brass::spirv::TypeInfo{spv::OpTypeArray, t->count, element});
                m_.globals.push_back(Inst(spv::OpTypeArray, 0, id).id(element).id(n));
            }
            if (form != Form::Plain) m_.decorate(id, spv::DecorationArrayStride, {t->stride});
            break;
        }
        case TypeKind::Sampler:
        case TypeKind::SamplerComparison: id = m_.t_sampler(); break;
        case TypeKind::Texture: id = imageType(t); break;
        case TypeKind::Pointer:
        case TypeKind::Reference: break;  // never a value: places are
    }
    types_[key] = id;
    return id;
}

// How member `member` lies; a loose matrix is as many members as it has columns.
void Generator::layMember(Id structure, uint32_t member, const Type* t, uint32_t offset, Form form) {
    if (isLoose(t, form)) {
        for (uint32_t c = 0; c < t->cols; ++c) m_.member_decorate(structure, member + c, spv::DecorationOffset, {offset + c * t->stride});
        return;
    }
    m_.member_decorate(structure, member, spv::DecorationOffset, {offset});
    const Type* m = t;
    while (m->isArray()) m = m->element;
    if (!m->isMatrix()) return;
    m_.member_decorate(structure, member, spv::DecorationColMajor);
    m_.member_decorate(structure, member, spv::DecorationMatrixStride, {m->stride});
}

Id Generator::structType(const StructDef& def, Form form, bool block) {
    std::vector<Id> members;
    for (const StructMember& m : def.members) {
        if (isLoose(m.type, form)) members.insert(members.end(), m.type->cols, type(m.type->element, form));
        else members.push_back(type(m.type, form));
    }
    const Id id = m_.t_struct(members);
    m_.set_name(id, def.name);
    if (form == Form::Plain) return id;
    for (size_t i = 0; i < def.members.size(); ++i)
        layMember(id, memberIndex(def, static_cast<int>(i), form), def.members[i].type, def.members[i].offset, form);
    if (block) m_.decorate(id, spv::DecorationBlock);
    return id;
}

/// What a buffer's variable is: a structure that nothing else is.
Id Generator::blockType(const Type* t, Form form) {
    const auto key = std::make_pair(t, form);
    if (const auto it = blocks_.find(key); it != blocks_.end()) return it->second;
    Id id = 0;
    if (t->isStruct()) {
        id = structType(*t->def, form, true);
    } else {
        id = isLoose(t, form) ? m_.t_struct(std::vector<Id>(t->cols, type(t->element, form))) : m_.t_struct({type(t, form)});
        layMember(id, 0, t, 0, form);
        m_.decorate(id, spv::DecorationBlock);
    }
    blocks_[key] = id;
    return id;
}

Id Generator::imageType(const Type* t) {
    spv::Dim dim = spv::Dim2D;
    const bool stored = t->texture == TextureKind::Storage;
    switch (t->dim) {
        case TextureDim::D1:
            dim = spv::Dim1D;
            m_.add_capability(stored ? spv::CapabilityImage1D : spv::CapabilitySampled1D);
            break;
        case TextureDim::D2:
        case TextureDim::D2Array: break;
        case TextureDim::D3: dim = spv::Dim3D; break;
        case TextureDim::CubeArray: m_.add_capability(spv::CapabilitySampledCubeArray); [[fallthrough]];
        case TextureDim::Cube: dim = spv::DimCube; break;
    }
    if (stored) {
        if (isExtended(t->format)) m_.add_capability(spv::CapabilityStorageImageExtendedFormats);
        if (t->format == TexelFormat::Bgra8Unorm) {
            if (t->access != Access::Read) m_.add_capability(spv::CapabilityStorageImageWriteWithoutFormat);
            if (t->access != Access::Write) m_.add_capability(spv::CapabilityStorageImageReadWithoutFormat);
        }
    }
    const bool many = t->texture == TextureKind::Multisampled || t->texture == TextureKind::DepthMultisampled;
    return m_.t_image(type(t->texture == TextureKind::External ? w_.types.f32() : t->element), dim, t->isDepthTexture(), t->isArrayedTexture(),
                      many, stored ? 2 : 1, stored ? imageFormat(t->format) : spv::ImageFormatUnknown);
}

// --- constants -------------------------------------------------------------------

Id Generator::constant(const Type* t, const Value& v, size_t& at) {
    if (t->isScalar()) {
        const Scalar s = v[at++];
        if (t->kind == TypeKind::Bool) return boolean(s.i != 0);
        if (t->kind == TypeKind::U32) return u32(static_cast<uint32_t>(s.i));
        if (t->isInteger()) return m_.c_sint(32, s.i);
        return number(t, s.f);
    }
    const size_t n = static_cast<size_t>(componentCount(t));
    if (isZero(v, at, n)) {
        at += n;
        return zero(t);
    }
    std::vector<Id> parts;
    if (t->isStruct()) {
        for (const StructMember& m : t->def->members) parts.push_back(constant(m.type, v, at));
    } else {
        const uint32_t many = t->isArray() ? t->count : t->isMatrix() ? t->cols : t->rows;
        for (uint32_t i = 0; i < many; ++i) parts.push_back(constant(t->element, v, at));
    }
    return m_.c_composite(type(t), parts);
}

Id Generator::number(const Type* t, double v) {
    if (t->isVector()) return m_.c_composite(type(t), std::vector<Id>(t->rows, number(t->element, v)));
    switch (t->kind) {
        case TypeKind::Bool: return boolean(v != 0);
        case TypeKind::U32: return u32(static_cast<uint32_t>(v));
        case TypeKind::I32: return m_.c_sint(32, static_cast<int64_t>(v));
        case TypeKind::F16: {
            const uint32_t half = halfBits(v);
            Id& id = halves_[half];
            if (!id) {
                const Id f16 = type(t);
                id = m_.new_id();
                m_.globals.push_back(Inst(spv::OpConstant, f16, id).lit(half));
            }
            return id;
        }
        default: return m_.c_f32(static_cast<float>(v));
    }
}

// --- overrides -------------------------------------------------------------------

Id Generator::specialize(const Expr& e) {
    const bool was = std::exchange(special_, true);
    Id id = 0;
    try {
        id = expr(e);
    } catch (const NotSpecial&) {
    }
    special_ = was;
    return id;
}

/// An override that is worked out from others has a default that no constant
/// can be given together with an id. It is two constants with one SpecId and
/// different defaults: where they are the same, the pipeline gave the value.
const Generator::OverrideIds& Generator::override(const Var& v) {
    const auto [it, made] = overrides_.try_emplace(&v);
    OverrideIds& ids = it->second;
    if (!made) return ids;
    const uint32_t specId = static_cast<uint32_t>(std::find(w_.overrides.begin(), w_.overrides.end(), &v) - w_.overrides.begin());
    const Id t = type(v.type);
    const auto make = [&](Scalar s) {
        spv::Op op = spv::OpSpecConstant;
        if (v.type->kind == TypeKind::Bool) op = s.i ? spv::OpSpecConstantTrue : spv::OpSpecConstantFalse;
        Inst inst(op, t, m_.new_id());
        if (v.type->kind == TypeKind::F16) {
            inst.lit(halfBits(s.f));
        } else if (v.type->isFloat()) {
            const float f = static_cast<float>(s.f);
            uint32_t word = 0;
            std::memcpy(&word, &f, sizeof word);
            inst.lit(word);
        } else if (v.type->isInteger()) {
            inst.lit(static_cast<uint32_t>(s.i));
        }
        const Id id = inst.result;
        m_.globals.push_back(std::move(inst));
        m_.decorate(id, spv::DecorationSpecId, {specId});
        return id;
    };
    // One without a default may size something: 1 does for any use.
    Scalar none, some;
    if (v.type->isFloat()) none.f = 0, some.f = 1;
    else some.i = 1;
    ids.value = make(v.init ? v.init->isConst() ? v.init->value[0] : none : some);
    m_.set_name(ids.value, v.name);
    if (!v.init || v.init->isConst()) return ids;

    ids.other = make(some);
    if (v.type->isFloat()) return ids;
    if (const Id init = specialize(*v.init)) {
        const bool was = std::exchange(special_, true);
        ids.spec = emit(spv::OpSelect, t, {compare(Op::Eq, v.type, ids.value, ids.other), ids.value, init});
        special_ = was;
    }
    return ids;
}

Id Generator::overrideValue(const Var& v) {
    if (options_.overrides)
        if (const auto it = options_.overrides->find(&v); it != options_.overrides->end()) return constant(v.type, it->second);
    const OverrideIds& ids = override(v);
    if (!ids.other) return ids.value;
    if (ids.spec) return ids.spec;
    if (special_) throw NotSpecial{};
    const Id init = expr(*v.init);
    return emit(spv::OpSelect, type(v.type), {compare(Op::Eq, v.type, ids.value, ids.other), ids.value, init});
}

Id Generator::lengthId(const Type* array) {
    if (!array->countExpr) return u32(array->count);
    Id& id = lengths_[array];
    if (id) return id;
    if (options_.overrides)
        if (const uint32_t n = elementCount(array, *options_.overrides)) return id = u32(n);
    id = specialize(*array->countExpr);
    if (!id) throw CompileError{array->countExpr->span, "the size of an array cannot be worked out from overrides in floating point"};
    const bool was = std::exchange(special_, true);
    id = bits(id, array->countExpr->type);
    special_ = was;
    return id;
}

} // namespace bro::webgpu::spirv
