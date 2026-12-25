// WGSL's types: made once each, laid out as memory has them, and spelt.

#include "webgpu/wgsl/wgsl_ast.h"

#include <algorithm>
#include <iterator>
#include <limits>

namespace bro::webgpu::wgsl {

namespace {

struct FormatInfo {
    const char* name;
    TypeKind component;
};
// By TexelFormat.
constexpr FormatInfo kFormats[] = {
    {"none", TypeKind::F32},
    {"r8unorm", TypeKind::F32}, {"r8snorm", TypeKind::F32}, {"r8uint", TypeKind::U32}, {"r8sint", TypeKind::I32},
    {"r16unorm", TypeKind::F32}, {"r16snorm", TypeKind::F32}, {"r16uint", TypeKind::U32}, {"r16sint", TypeKind::I32}, {"r16float", TypeKind::F32},
    {"rg8unorm", TypeKind::F32}, {"rg8snorm", TypeKind::F32}, {"rg8uint", TypeKind::U32}, {"rg8sint", TypeKind::I32},
    {"r32uint", TypeKind::U32}, {"r32sint", TypeKind::I32}, {"r32float", TypeKind::F32},
    {"rg16unorm", TypeKind::F32}, {"rg16snorm", TypeKind::F32}, {"rg16uint", TypeKind::U32}, {"rg16sint", TypeKind::I32}, {"rg16float", TypeKind::F32},
    {"rgba8unorm", TypeKind::F32}, {"rgba8snorm", TypeKind::F32}, {"rgba8uint", TypeKind::U32}, {"rgba8sint", TypeKind::I32}, {"bgra8unorm", TypeKind::F32},
    {"rgb10a2uint", TypeKind::U32}, {"rgb10a2unorm", TypeKind::F32}, {"rg11b10ufloat", TypeKind::F32},
    {"rg32uint", TypeKind::U32}, {"rg32sint", TypeKind::I32}, {"rg32float", TypeKind::F32},
    {"rgba16unorm", TypeKind::F32}, {"rgba16snorm", TypeKind::F32}, {"rgba16uint", TypeKind::U32}, {"rgba16sint", TypeKind::I32}, {"rgba16float", TypeKind::F32},
    {"rgba32uint", TypeKind::U32}, {"rgba32sint", TypeKind::I32}, {"rgba32float", TypeKind::F32},
};
static_assert(std::size(kFormats) == static_cast<size_t>(TexelFormat::Rgba32Float) + 1);

// By BuiltinValue.
constexpr const char* kBuiltinValues[] = {
    "none", "vertex_index", "instance_index", "clip_distances", "position", "front_facing", "frag_depth", "primitive_index",
    "sample_index", "sample_mask", "local_invocation_id", "local_invocation_index", "global_invocation_id", "workgroup_id",
    "num_workgroups", "subgroup_invocation_id", "subgroup_size", "subgroup_id", "num_subgroups",
};
static_assert(std::size(kBuiltinValues) == static_cast<size_t>(BuiltinValue::NumSubgroups) + 1);

uint32_t clampSize(uint64_t n) {
    return static_cast<uint32_t>(std::min<uint64_t>(n, std::numeric_limits<uint32_t>::max()));
}

const char* dimName(TextureDim d) {
    switch (d) {
        case TextureDim::D1: return "1d";
        case TextureDim::D2: return "2d";
        case TextureDim::D2Array: return "2d_array";
        case TextureDim::D3: return "3d";
        case TextureDim::Cube: return "cube";
        case TextureDim::CubeArray: return "cube_array";
    }
    return "";
}

} // namespace

int StructDef::find(std::string_view member) const {
    for (size_t i = 0; i < members.size(); ++i)
        if (members[i].name == member) return static_cast<int>(i);
    return -1;
}

TypeTable::TypeTable() {
    for (size_t k = 0; k < std::size(basic_); ++k) {
        const TypeKind kind = static_cast<TypeKind>(k);
        const bool scalar = kind >= TypeKind::Bool && kind <= TypeKind::F16;
        if (kind != TypeKind::Void && !scalar && kind != TypeKind::Sampler && kind != TypeKind::SamplerComparison) continue;
        Type& t = types_.emplace_back();
        t.kind = kind;
        basic_[k] = &t;
        if (!scalar) continue;
        t.scalar = &t;
        t.constructible = t.fixedFootprint = true;
        t.abstract_ = kind == TypeKind::AbstractInt || kind == TypeKind::AbstractFloat;
        t.hostShareable = kind != TypeKind::Bool && !t.abstract_;
        t.align = t.size = kind == TypeKind::F16 ? 2 : 4;
    }
}

Type* TypeTable::intern(const Key& key, bool& made) {
    Type*& slot = index_[key];
    made = !slot;
    if (made) {
        slot = &types_.emplace_back();
        slot->kind = std::get<0>(key);
    }
    return slot;
}

const Type* TypeTable::vec(const Type* scalar, int width) {
    if (width == 1) return scalar;
    bool made;
    Type* t = intern({TypeKind::Vector, static_cast<uint32_t>(width), scalar, 0, nullptr, 0}, made);
    if (!made) return t;
    t->rows = static_cast<uint8_t>(width);
    t->element = t->scalar = scalar;
    t->align = scalar->size * (width == 2 ? 2 : 4);
    t->size = scalar->size * static_cast<uint32_t>(width);
    t->constructible = t->fixedFootprint = true;
    t->hostShareable = scalar->hostShareable;
    t->abstract_ = scalar->abstract_;
    return t;
}

const Type* TypeTable::mat(const Type* scalar, int cols, int rows) {
    const Type* column = vec(scalar, rows);
    bool made;
    Type* t = intern({TypeKind::Matrix, static_cast<uint32_t>(cols), column, 0, nullptr, 0}, made);
    if (!made) return t;
    t->cols = static_cast<uint8_t>(cols);
    t->rows = static_cast<uint8_t>(rows);
    t->element = column;
    t->scalar = scalar;
    t->align = column->align;
    t->stride = roundUp(column->align, column->size);
    t->size = t->stride * static_cast<uint32_t>(cols);
    t->constructible = t->fixedFootprint = true;
    t->hostShareable = scalar->hostShareable;
    t->abstract_ = scalar->abstract_;
    return t;
}

const Type* TypeTable::array(const Type* element, uint32_t count) {
    bool made;
    Type* t = intern({TypeKind::Array, 0, element, count, nullptr, 0}, made);
    if (!made) return t;
    t->element = element;
    t->count = count;
    t->align = element->align;
    t->stride = roundUp(element->align, element->size);
    t->size = clampSize(static_cast<uint64_t>(t->stride) * std::max(count, 1u));
    t->constructible = count && element->constructible;
    t->fixedFootprint = count && element->fixedFootprint;
    t->hostShareable = element->hostShareable;
    t->abstract_ = element->abstract_;
    t->hasAtomic = element->hasAtomic;
    return t;
}

const Type* TypeTable::runtimeArray(const Type* element) { return array(element, 0); }

const Type* TypeTable::overrideArray(const Type* element, const Expr* count) {
    const void* key = count->kind == Expr::Kind::Var ? static_cast<const void*>(count->var) : static_cast<const void*>(count);
    bool made;
    Type* t = intern({TypeKind::Array, 1, element, 0, key, 0}, made);
    if (!made) return t;
    t->element = element;
    t->countExpr = count;
    t->align = element->align;
    t->stride = t->size = roundUp(element->align, element->size);
    t->fixedFootprint = element->fixedFootprint;
    t->hasAtomic = element->hasAtomic;
    return t;
}

const Type* TypeTable::atomic(const Type* element) {
    bool made;
    Type* t = intern({TypeKind::Atomic, 0, element, 0, nullptr, 0}, made);
    if (!made) return t;
    t->element = element;
    t->align = t->size = 4;
    t->hostShareable = t->fixedFootprint = t->hasAtomic = true;
    return t;
}

const Type* TypeTable::memory(TypeKind kind, AddressSpace space, const Type* store, Access access) {
    bool made;
    Type* t = intern({kind, static_cast<uint32_t>(space), store, static_cast<uint32_t>(access), nullptr, 0}, made);
    if (!made) return t;
    t->element = store;
    t->space = space;
    t->access = access;
    return t;
}
const Type* TypeTable::pointer(AddressSpace space, const Type* store, Access access) { return memory(TypeKind::Pointer, space, store, access); }
const Type* TypeTable::reference(AddressSpace space, const Type* store, Access access) { return memory(TypeKind::Reference, space, store, access); }

const Type* TypeTable::texture(TextureKind kind, TextureDim dim, const Type* component) {
    bool made;
    Type* t = intern({TypeKind::Texture, static_cast<uint32_t>(kind), component, static_cast<uint32_t>(dim), nullptr, 0}, made);
    if (!made) return t;
    t->texture = kind;
    t->dim = dim;
    t->element = component;
    return t;
}

const Type* TypeTable::storageTexture(TextureDim dim, TexelFormat format, Access access) {
    const Type* component = basic(texelComponent(format));
    bool made;
    Type* t = intern({TypeKind::Texture, static_cast<uint32_t>(TextureKind::Storage), component, static_cast<uint32_t>(dim), nullptr,
                      1 + static_cast<uint32_t>(format) * 4 + static_cast<uint32_t>(access)}, made);
    if (!made) return t;
    t->texture = TextureKind::Storage;
    t->dim = dim;
    t->format = format;
    t->access = access;
    t->element = component;
    return t;
}

const Type* TypeTable::structure(const StructDef* def) {
    bool made;
    Type* t = intern({TypeKind::Struct, 0, def, 0, nullptr, 0}, made);
    if (!made) return t;
    t->def = def;
    t->align = def->align;
    t->size = def->size;
    t->constructible = t->hostShareable = t->fixedFootprint = true;
    for (const StructMember& m : def->members) {
        t->constructible = t->constructible && m.type->constructible;
        t->hostShareable = t->hostShareable && m.type->hostShareable;
        t->fixedFootprint = t->fixedFootprint && m.type->fixedFootprint;
        t->abstract_ = t->abstract_ || m.type->abstract_;
        t->hasAtomic = t->hasAtomic || m.type->hasAtomic;
    }
    return t;
}

const Type* TypeTable::result(const char* what, const Type* t, std::vector<StructMember> members) {
    std::string name = std::string("__") + what + "_result_";
    if (t->isVector()) name += "vec" + std::to_string(t->width()) + "_";
    name += t->isAbstract() ? "abstract" : typeName(t->scalar);
    const Type*& slot = resultTypes_[name];
    if (slot) return slot;
    StructDef& def = results_.emplace_back();
    def.name = std::move(name);
    def.members = std::move(members);
    layOut(def);
    return slot = structure(&def);
}

namespace {
StructMember member(const char* name, const Type* type) {
    StructMember m;
    m.name = name;
    m.type = type;
    return m;
}
} // namespace

const Type* TypeTable::modfResult(const Type* t) {
    const Type* made = result("modf", t, {member("fract", t), member("whole", t)});
    if (t->isAbstract()) concreteResults_[made] = modfResult(concrete(t));
    return made;
}
const Type* TypeTable::frexpResult(const Type* t) {
    const Type* exponent = vec(t->isAbstract() ? basic(TypeKind::AbstractInt) : i32(), t->width());
    const Type* made = result("frexp", t, {member("fract", t), member("exp", exponent)});
    if (t->isAbstract()) concreteResults_[made] = frexpResult(concrete(t));
    return made;
}
const Type* TypeTable::exchangeResult(const Type* t) {
    return result("atomic_compare_exchange", t, {member("old_value", t), member("exchanged", boolean())});
}

const Type* TypeTable::withScalar(const Type* t, const Type* scalar) {
    if (t->isVector()) return vec(scalar, t->width());
    if (t->isMatrix()) return mat(scalar, t->cols, t->rows);
    return scalar;
}

const Type* TypeTable::concrete(const Type* t) {
    if (!t->isAbstract()) return t;
    switch (t->kind) {
        case TypeKind::AbstractInt: return i32();
        case TypeKind::AbstractFloat: return f32();
        case TypeKind::Vector:
        case TypeKind::Matrix: return withScalar(t, concrete(t->scalar));
        case TypeKind::Array: return array(concrete(t->element), t->count);
        case TypeKind::Struct: return concreteResults_.at(t);
        default: return t;
    }
}

void TypeTable::layOut(StructDef& def) {
    uint64_t at = 0;
    def.align = 1;
    for (StructMember& m : def.members) {
        if (!m.align) m.align = std::max(m.type->align, 1u);
        if (!m.size) m.size = m.type->size;
        at = (at + m.align - 1) / m.align * m.align;
        m.offset = clampSize(at);
        at += m.size;
        def.align = std::max(def.align, m.align);
    }
    def.size = clampSize((at + def.align - 1) / def.align * def.align);
}

std::string typeName(const Type* t) {
    if (!t) return "nothing";
    switch (t->kind) {
        case TypeKind::Void: return "void";
        case TypeKind::Bool: return "bool";
        case TypeKind::AbstractInt: return "abstract-int";
        case TypeKind::AbstractFloat: return "abstract-float";
        case TypeKind::I32: return "i32";
        case TypeKind::U32: return "u32";
        case TypeKind::F32: return "f32";
        case TypeKind::F16: return "f16";
        case TypeKind::Vector: return "vec" + std::to_string(t->rows) + "<" + typeName(t->scalar) + ">";
        case TypeKind::Matrix: return "mat" + std::to_string(t->cols) + "x" + std::to_string(t->rows) + "<" + typeName(t->scalar) + ">";
        case TypeKind::Array: {
            std::string s = "array<" + typeName(t->element);
            if (t->count) s += ", " + std::to_string(t->count);
            else if (t->countExpr) s += ", " + (t->countExpr->kind == Expr::Kind::Var ? t->countExpr->var->name : std::string("override-expression"));
            return s + ">";
        }
        case TypeKind::Struct: return t->def->name;
        case TypeKind::Atomic: return "atomic<" + typeName(t->element) + ">";
        case TypeKind::Pointer:
        case TypeKind::Reference:
            return std::string(t->kind == TypeKind::Pointer ? "ptr<" : "ref<") + spelling(t->space) + ", " + typeName(t->element) + ", " + spelling(t->access) + ">";
        case TypeKind::Sampler: return "sampler";
        case TypeKind::SamplerComparison: return "sampler_comparison";
        case TypeKind::Texture: {
            const std::string dim = dimName(t->dim);
            switch (t->texture) {
                case TextureKind::Sampled: return "texture_" + dim + "<" + typeName(t->element) + ">";
                case TextureKind::Multisampled: return "texture_multisampled_" + dim + "<" + typeName(t->element) + ">";
                case TextureKind::Depth: return "texture_depth_" + dim;
                case TextureKind::DepthMultisampled: return "texture_depth_multisampled_" + dim;
                case TextureKind::Storage: return "texture_storage_" + dim + "<" + spelling(t->format) + ", " + spelling(t->access) + ">";
                case TextureKind::External: return "texture_external";
            }
        }
    }
    return "";
}

uint64_t componentCount(const Type* t) {
    switch (t->kind) {
        case TypeKind::Vector: return t->rows;
        case TypeKind::Matrix: return static_cast<uint64_t>(t->cols) * t->rows;
        case TypeKind::Array: {
            const uint64_t each = componentCount(t->element);
            constexpr uint64_t kMost = uint64_t{1} << 62;
            return each && t->count > kMost / each ? kMost : each * t->count;
        }
        case TypeKind::Struct: {
            uint64_t n = 0;
            for (const StructMember& m : t->def->members) n += componentCount(m.type);
            return n;
        }
        default: return t->isScalar() ? 1 : 0;
    }
}

const char* spelling(AddressSpace space) {
    switch (space) {
        case AddressSpace::None: return "none";
        case AddressSpace::Function: return "function";
        case AddressSpace::Private: return "private";
        case AddressSpace::Workgroup: return "workgroup";
        case AddressSpace::Uniform: return "uniform";
        case AddressSpace::Storage: return "storage";
        case AddressSpace::Handle: return "handle";
    }
    return "";
}
const char* spelling(Access access) { return access == Access::Read ? "read" : access == Access::Write ? "write" : "read_write"; }
const char* spelling(TexelFormat format) { return kFormats[static_cast<size_t>(format)].name; }
const char* spelling(BuiltinValue value) { return kBuiltinValues[static_cast<size_t>(value)]; }

TexelFormat texelFormat(std::string_view name) {
    for (size_t i = 1; i < std::size(kFormats); ++i)
        if (name == kFormats[i].name) return static_cast<TexelFormat>(i);
    return TexelFormat::None;
}
TypeKind texelComponent(TexelFormat format) { return kFormats[static_cast<size_t>(format)].component; }

BuiltinValue builtinValue(std::string_view name) {
    for (size_t i = 1; i < std::size(kBuiltinValues); ++i)
        if (name == kBuiltinValues[i]) return static_cast<BuiltinValue>(i);
    return BuiltinValue::None;
}

} // namespace bro::webgpu::wgsl
