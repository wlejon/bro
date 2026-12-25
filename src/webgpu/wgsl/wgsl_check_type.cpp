// Names, and the types they stand for.

#include "webgpu/wgsl/wgsl_builtins.h"
#include "webgpu/wgsl/wgsl_checker.h"

#include <algorithm>
#include <limits>

namespace bro::webgpu::wgsl {

namespace {

std::string quoted(std::string_view s) { return "'" + std::string(s) + "'"; }

struct TextureName {
    const char* name;
    TextureKind kind;
    TextureDim dim;
};
constexpr TextureName kTextures[] = {
    {"texture_1d", TextureKind::Sampled, TextureDim::D1}, {"texture_2d", TextureKind::Sampled, TextureDim::D2},
    {"texture_2d_array", TextureKind::Sampled, TextureDim::D2Array}, {"texture_3d", TextureKind::Sampled, TextureDim::D3},
    {"texture_cube", TextureKind::Sampled, TextureDim::Cube}, {"texture_cube_array", TextureKind::Sampled, TextureDim::CubeArray},
    {"texture_multisampled_2d", TextureKind::Multisampled, TextureDim::D2},
    {"texture_depth_2d", TextureKind::Depth, TextureDim::D2}, {"texture_depth_2d_array", TextureKind::Depth, TextureDim::D2Array},
    {"texture_depth_cube", TextureKind::Depth, TextureDim::Cube}, {"texture_depth_cube_array", TextureKind::Depth, TextureDim::CubeArray},
    {"texture_depth_multisampled_2d", TextureKind::DepthMultisampled, TextureDim::D2},
    {"texture_storage_1d", TextureKind::Storage, TextureDim::D1}, {"texture_storage_2d", TextureKind::Storage, TextureDim::D2},
    {"texture_storage_2d_array", TextureKind::Storage, TextureDim::D2Array}, {"texture_storage_3d", TextureKind::Storage, TextureDim::D3},
    {"texture_external", TextureKind::External, TextureDim::D2},
};

} // namespace

bool vectorName(std::string_view name, int& width, char& suffix) {
    if (name.size() < 4 || name.size() > 5 || name.substr(0, 3) != "vec" || name[3] < '2' || name[3] > '4') return false;
    suffix = name.size() == 5 ? name[4] : '\0';
    if (suffix && suffix != 'f' && suffix != 'h' && suffix != 'i' && suffix != 'u') return false;
    width = name[3] - '0';
    return true;
}

bool matrixName(std::string_view name, int& cols, int& rows, char& suffix) {
    if (name.size() < 6 || name.size() > 7 || name.substr(0, 3) != "mat" || name[4] != 'x') return false;
    if (name[3] < '2' || name[3] > '4' || name[5] < '2' || name[5] > '4') return false;
    suffix = name.size() == 7 ? name[6] : '\0';
    if (suffix && suffix != 'f' && suffix != 'h') return false;
    cols = name[3] - '0';
    rows = name[5] - '0';
    return true;
}

// --- names -------------------------------------------------------------------

const Checker::Local* Checker::local(std::string_view name) const {
    if (!fn_) return nullptr;
    for (auto s = fn_->scopes.rbegin(); s != fn_->scopes.rend(); ++s)
        if (const auto it = s->find(name); it != s->end()) return &it->second;
    return nullptr;
}

Decl* Checker::global(std::string_view name) const {
    const auto it = decls_.find(name);
    return it == decls_.end() ? nullptr : it->second;
}

void Checker::declareLocal(std::string_view name, Span span, Local what) {
    if (!fn_->scopes.back().emplace(name, what).second) fail(span, quoted(name) + " is declared twice in one scope");
}

Var& Checker::makeVar(std::string_view name, Var::Kind kind, const Type* t, Span span) {
    Var& v = out_.vars.emplace_back();
    v.name = std::string(name);
    v.kind = kind;
    v.type = t;
    v.span = span;
    if (fn_) v.order = fn_->order++;
    return v;
}

void Checker::uses(const Var* v, Span span) {
    if (!fn_) return;
    std::vector<const Var*>& all = fn_->func->globals;
    if (std::find(all.begin(), all.end(), v) == all.end()) all.push_back(v);
    if (v->space == AddressSpace::Workgroup) limit(kCompute, "the workgroup variable " + quoted(v->name), span);
}

void Checker::limit(unsigned stages, const std::string& what, Span span) {
    if (!fn_ || (fn_->stages & stages) == fn_->stages) return;
    fn_->stages &= stages;
    fn_->limitedBy = what;
    fn_->limitedAt = span;
}

// --- types -------------------------------------------------------------------

const Type* Checker::type(const Syn* s) {
    if (s->kind != Syn::Kind::Name) fail(s->span, "a type is expected");
    if (local(s->text)) fail(s->span, quoted(s->text) + " is a value, not a type");
    if (Decl* d = global(s->text)) {
        resolve(*d, s->span);
        if (!d->resolved) fail(s->span, quoted(s->text) + " is not a type");
        if (s->templated) fail(s->span, quoted(s->text) + " takes no template list");
        return d->resolved;
    }
    const Type* t = predeclared(s);
    if (!t) fail(s->span, isBuiltinFunction(s->text) ? quoted(s->text) + " is a function, not a type" : "there is no type " + quoted(s->text));
    return t;
}

const Type* Checker::predeclared(const Syn* s) {
    const std::string_view n = s->text;
    const auto plain = [&](const Type* t) {
        if (s->templated) fail(s->span, quoted(n) + " takes no template list");
        return t;
    };
    if (n == "bool") return plain(types_.boolean());
    if (n == "i32") return plain(types_.i32());
    if (n == "u32") return plain(types_.u32());
    if (n == "f32") return plain(types_.f32());
    if (n == "f16") {
        needF16(s->span);
        return plain(types_.basic(TypeKind::F16));
    }
    if (n == "sampler") return plain(types_.basic(TypeKind::Sampler));
    if (n == "sampler_comparison") return plain(types_.basic(TypeKind::SamplerComparison));
    if (n == "array") return arrayType(s);
    if (n == "ptr") return pointerType(s);
    if (n == "atomic") {
        const Type* t = scalarArgument(s, 0);
        argumentCount(s, 1, 1);
        if (t->kind != TypeKind::I32 && t->kind != TypeKind::U32) fail(s->span, "an atomic is of i32 or u32, not " + typeName(t));
        return types_.atomic(t);
    }
    int cols = 0, rows = 0;
    char suffix = '\0';
    const bool vector = vectorName(n, rows, suffix);
    if (vector || matrixName(n, cols, rows, suffix)) {
        const Type* scalar = nullptr;
        if (suffix) {
            if (suffix == 'h') needF16(s->span);
            scalar = plain(types_.basic(suffix == 'f' ? TypeKind::F32 : suffix == 'h' ? TypeKind::F16 : suffix == 'i' ? TypeKind::I32 : TypeKind::U32));
        } else {
            scalar = scalarArgument(s, 0);
            argumentCount(s, 1, 1);
        }
        if (vector) return types_.vec(scalar, rows);
        if (!scalar->isFloat()) fail(s->span, "a matrix is of f32 or f16, not " + typeName(scalar));
        return types_.mat(scalar, cols, rows);
    }
    return n.substr(0, 8) == "texture_" ? textureType(s) : nullptr;
}

const Type* Checker::textureType(const Syn* s) {
    const TextureName* t = nullptr;
    for (const TextureName& k : kTextures)
        if (s->text == k.name) t = &k;
    if (!t) return nullptr;
    switch (t->kind) {
        case TextureKind::Sampled:
        case TextureKind::Multisampled: {
            const Type* component = scalarArgument(s, 0);
            argumentCount(s, 1, 1);
            if (component->kind != TypeKind::F32 && component->kind != TypeKind::I32 && component->kind != TypeKind::U32)
                fail(s->span, "a texture is of f32, i32 or u32, not " + typeName(component));
            return types_.texture(t->kind, t->dim, component);
        }
        case TextureKind::Storage: {
            argumentCount(s, 2, 2);
            const std::string_view format = enumerant(s->args[0], "a texel format"), access = enumerant(s->args[1], "an access mode");
            const TexelFormat f = texelFormat(format);
            if (f == TexelFormat::None) fail(s->args[0]->span, quoted(format) + " is not a texel format of storage textures");
            if (access != "read" && access != "write" && access != "read_write") fail(s->args[1]->span, quoted(access) + " is not an access mode");
            return types_.storageTexture(t->dim, f, access == "read" ? Access::Read : access == "write" ? Access::Write : Access::ReadWrite);
        }
        default:
            if (s->templated) fail(s->span, quoted(s->text) + " takes no template list");
            return types_.texture(t->kind, t->dim, types_.f32());
    }
}

const Type* Checker::arrayType(const Syn* s) {
    argumentCount(s, 1, 2);
    const Type* element = type(s->args[0]);
    const bool plain = element->constructible || element->hasAtomic;
    if (!plain || !element->fixedFootprint || (element->isArray() && element->countExpr)) fail(s->args[0]->span, "an array cannot have elements of type " + typeName(element));
    const Type* made = nullptr;
    if (s->args.size() == 1) {
        made = types_.runtimeArray(element);
    } else {
        const Span at = s->args[1]->span;
        const Expr* n = concrete(value(s->args[1]));
        if (!n->type->isInteger()) fail(at, "an array's element count is an i32 or a u32, not " + typeName(n->type));
        if (n->stage == Stage::Runtime) fail(at, "an array's element count has to be known before the shader runs");
        if (n->stage == Stage::Override) {
            made = types_.overrideArray(element, n);
        } else {
            const int64_t count = n->value[0].i;
            if (count < 1) fail(at, "an array has at least one element, not " + std::to_string(count));
            made = types_.array(element, static_cast<uint32_t>(count));
        }
    }
    if (made->size == std::numeric_limits<uint32_t>::max()) fail(s->span, "the array is too large");
    return made;
}

const Type* Checker::pointerType(const Syn* s) {
    argumentCount(s, 2, 3);
    const std::string_view name = enumerant(s->args[0], "an address space");
    AddressSpace space = AddressSpace::None;
    for (const AddressSpace a : {AddressSpace::Function, AddressSpace::Private, AddressSpace::Workgroup, AddressSpace::Uniform, AddressSpace::Storage})
        if (name == spelling(a)) space = a;
    if (space == AddressSpace::None) fail(s->args[0]->span, quoted(name) + " is not an address space a pointer can have");
    const Type* store = type(s->args[1]);
    if (!store->constructible && !store->hasAtomic && !store->isArray() && !store->isStruct()) fail(s->args[1]->span, "a pointer cannot be to a " + typeName(store));
    Access access = space == AddressSpace::Uniform || space == AddressSpace::Storage ? Access::Read : Access::ReadWrite;
    if (s->args.size() == 3) {
        if (space != AddressSpace::Storage) fail(s->args[2]->span, "only a pointer to storage has an access mode written");
        const std::string_view mode = enumerant(s->args[2], "an access mode");
        if (mode == "read_write") access = Access::ReadWrite;
        else if (mode != "read") fail(s->args[2]->span, "storage is read or read_write, not " + quoted(mode));
    }
    return types_.pointer(space, store, access);
}

const Type* Checker::scalarArgument(const Syn* s, size_t i) {
    if (i >= s->args.size()) fail(s->span, quoted(s->text) + " needs a type in its template list");
    const Type* t = type(s->args[i]);
    if (!t->isScalar()) fail(s->args[i]->span, "a scalar type is expected, not " + typeName(t));
    return t;
}

std::string_view Checker::enumerant(const Syn* s, const char* what) const {
    if (s->kind != Syn::Kind::Name || s->templated) fail(s->span, std::string(what) + " is expected");
    if (local(s->text) || global(s->text)) fail(s->span, quoted(s->text) + " is a name of the module's here, where " + what + " is expected");
    return s->text;
}

void Checker::argumentCount(const Syn* s, size_t least, size_t most) const {
    const size_t n = s->args.size();
    if (n >= least && n <= most) return;
    fail(s->span, quoted(s->text) + " takes " + std::to_string(least) + (most > least ? " or " + std::to_string(most) : std::string()) + " template arguments, not " + std::to_string(n));
}

void Checker::needF16(Span span) const {
    if (!f16_) fail(span, "f16 needs 'enable f16;'");
}

} // namespace bro::webgpu::wgsl
