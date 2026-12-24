// The built-in functions of WGSL but for the textures', by signature.

#include "webgpu/wgsl/wgsl_builtins.h"

#include <algorithm>
#include <cstring>

namespace bro::webgpu::wgsl {

namespace {

constexpr uint32_t bit(TypeKind k) { return 1u << static_cast<uint32_t>(k); }
constexpr uint32_t kFloat = bit(TypeKind::AbstractFloat) | bit(TypeKind::F32) | bit(TypeKind::F16);
constexpr uint32_t kInt = bit(TypeKind::I32) | bit(TypeKind::U32);
constexpr uint32_t kSigned = kFloat | bit(TypeKind::AbstractInt) | bit(TypeKind::I32);
constexpr uint32_t kNumber = kSigned | bit(TypeKind::U32);
constexpr uint32_t kConcrete = kInt | bit(TypeKind::F32) | bit(TypeKind::F16);
constexpr uint32_t kAny = kNumber | bit(TypeKind::Bool);

// A signature is the result, ':' and the parameters, a letter each. S is one
// scalar type of the set, and all sizes in a signature are one size:
//   S         S itself;  T  an S or a vector of it;  V  a vector of it;  3  a vec3 of it
//   F I       f32 or i32, as T is of S;  C  a vector of bool
//   b u i f   a scalar;  x y p q  a vec2f, vec4f, vec4i, vec4u
//   M m W     a matrix of S, a square one, M's transpose
//   d e       what modf and frexp give for T;  v  nothing
struct Signature {
    const char* name;
    Fn fn;
    const char* is;
    uint32_t of = kFloat;
};

constexpr Signature kSignatures[] = {
    {"all", Fn::All, "b:b"}, {"all", Fn::All, "b:C"}, {"any", Fn::Any, "b:b"}, {"any", Fn::Any, "b:C"},
    {"select", Fn::Select, "T:TTb", kAny}, {"select", Fn::Select, "V:VVC", kAny},
    {"abs", Fn::Abs, "T:T", kNumber}, {"acos", Fn::Acos, "T:T"}, {"acosh", Fn::Acosh, "T:T"}, {"asin", Fn::Asin, "T:T"},
    {"asinh", Fn::Asinh, "T:T"}, {"atan", Fn::Atan, "T:T"}, {"atanh", Fn::Atanh, "T:T"}, {"atan2", Fn::Atan2, "T:TT"},
    {"ceil", Fn::Ceil, "T:T"}, {"clamp", Fn::Clamp, "T:TTT", kNumber}, {"cos", Fn::Cos, "T:T"}, {"cosh", Fn::Cosh, "T:T"},
    {"countLeadingZeros", Fn::CountLeadingZeros, "T:T", kInt}, {"countOneBits", Fn::CountOneBits, "T:T", kInt},
    {"countTrailingZeros", Fn::CountTrailingZeros, "T:T", kInt}, {"cross", Fn::Cross, "3:33"}, {"degrees", Fn::Degrees, "T:T"},
    {"determinant", Fn::Determinant, "S:m"}, {"distance", Fn::Distance, "S:TT"}, {"dot", Fn::Dot, "S:VV", kNumber},
    {"dot4U8Packed", Fn::Dot4U8Packed, "u:uu"}, {"dot4I8Packed", Fn::Dot4I8Packed, "i:uu"}, {"exp", Fn::Exp, "T:T"}, {"exp2", Fn::Exp2, "T:T"},
    {"extractBits", Fn::ExtractBits, "T:Tuu", kInt}, {"faceForward", Fn::FaceForward, "V:VVV"},
    {"firstLeadingBit", Fn::FirstLeadingBit, "T:T", kInt}, {"firstTrailingBit", Fn::FirstTrailingBit, "T:T", kInt},
    {"floor", Fn::Floor, "T:T"}, {"fma", Fn::Fma, "T:TTT"}, {"fract", Fn::Fract, "T:T"}, {"frexp", Fn::Frexp, "e:T"},
    {"insertBits", Fn::InsertBits, "T:TTuu", kInt}, {"inverseSqrt", Fn::InverseSqrt, "T:T"}, {"ldexp", Fn::Ldexp, "T:TI"},
    {"length", Fn::Length, "S:T"}, {"log", Fn::Log, "T:T"}, {"log2", Fn::Log2, "T:T"}, {"max", Fn::Max, "T:TT", kNumber}, {"min", Fn::Min, "T:TT", kNumber},
    {"mix", Fn::Mix, "T:TTT"}, {"mix", Fn::Mix, "V:VVS"}, {"modf", Fn::Modf, "d:T"}, {"normalize", Fn::Normalize, "V:V"}, {"pow", Fn::Pow, "T:TT"},
    {"quantizeToF16", Fn::QuantizeToF16, "F:F"}, {"radians", Fn::Radians, "T:T"}, {"reflect", Fn::Reflect, "V:VV"}, {"refract", Fn::Refract, "V:VVS"},
    {"reverseBits", Fn::ReverseBits, "T:T", kInt}, {"round", Fn::Round, "T:T"}, {"saturate", Fn::Saturate, "T:T"}, {"sign", Fn::Sign, "T:T", kSigned},
    {"sin", Fn::Sin, "T:T"}, {"sinh", Fn::Sinh, "T:T"}, {"smoothstep", Fn::SmoothStep, "T:TTT"}, {"sqrt", Fn::Sqrt, "T:T"}, {"step", Fn::Step, "T:TT"},
    {"tan", Fn::Tan, "T:T"}, {"tanh", Fn::Tanh, "T:T"}, {"transpose", Fn::Transpose, "W:M"}, {"trunc", Fn::Trunc, "T:T"},
    {"pack4x8snorm", Fn::Pack4x8Snorm, "u:y"}, {"pack4x8unorm", Fn::Pack4x8Unorm, "u:y"}, {"pack4xI8", Fn::Pack4xI8, "u:p"}, {"pack4xU8", Fn::Pack4xU8, "u:q"},
    {"pack4xI8Clamp", Fn::Pack4xI8Clamp, "u:p"}, {"pack4xU8Clamp", Fn::Pack4xU8Clamp, "u:q"},
    {"pack2x16snorm", Fn::Pack2x16Snorm, "u:x"}, {"pack2x16unorm", Fn::Pack2x16Unorm, "u:x"}, {"pack2x16float", Fn::Pack2x16Float, "u:x"},
    {"unpack4x8snorm", Fn::Unpack4x8Snorm, "y:u"}, {"unpack4x8unorm", Fn::Unpack4x8Unorm, "y:u"}, {"unpack4xI8", Fn::Unpack4xI8, "p:u"}, {"unpack4xU8", Fn::Unpack4xU8, "q:u"},
    {"unpack2x16snorm", Fn::Unpack2x16Snorm, "x:u"}, {"unpack2x16unorm", Fn::Unpack2x16Unorm, "x:u"}, {"unpack2x16float", Fn::Unpack2x16Float, "x:u"},
    {"dpdx", Fn::Dpdx, "F:F"}, {"dpdxCoarse", Fn::DpdxCoarse, "F:F"}, {"dpdxFine", Fn::DpdxFine, "F:F"},
    {"dpdy", Fn::Dpdy, "F:F"}, {"dpdyCoarse", Fn::DpdyCoarse, "F:F"}, {"dpdyFine", Fn::DpdyFine, "F:F"},
    {"fwidth", Fn::Fwidth, "F:F"}, {"fwidthCoarse", Fn::FwidthCoarse, "F:F"}, {"fwidthFine", Fn::FwidthFine, "F:F"},
    {"storageBarrier", Fn::StorageBarrier, "v:"}, {"textureBarrier", Fn::TextureBarrier, "v:"}, {"workgroupBarrier", Fn::WorkgroupBarrier, "v:"},
    {"subgroupAdd", Fn::SubgroupAdd, "T:T", kConcrete}, {"subgroupExclusiveAdd", Fn::SubgroupExclusiveAdd, "T:T", kConcrete},
    {"subgroupInclusiveAdd", Fn::SubgroupInclusiveAdd, "T:T", kConcrete}, {"subgroupMul", Fn::SubgroupMul, "T:T", kConcrete},
    {"subgroupExclusiveMul", Fn::SubgroupExclusiveMul, "T:T", kConcrete}, {"subgroupInclusiveMul", Fn::SubgroupInclusiveMul, "T:T", kConcrete},
    {"subgroupAll", Fn::SubgroupAll, "b:b"}, {"subgroupAny", Fn::SubgroupAny, "b:b"},
    {"subgroupAnd", Fn::SubgroupAnd, "T:T", kInt}, {"subgroupOr", Fn::SubgroupOr, "T:T", kInt}, {"subgroupXor", Fn::SubgroupXor, "T:T", kInt},
    {"subgroupMax", Fn::SubgroupMax, "T:T", kConcrete}, {"subgroupMin", Fn::SubgroupMin, "T:T", kConcrete},
    {"subgroupBallot", Fn::SubgroupBallot, "q:b"}, {"subgroupBroadcast", Fn::SubgroupBroadcast, "T:Tu", kConcrete},
    {"subgroupBroadcastFirst", Fn::SubgroupBroadcastFirst, "T:T", kConcrete}, {"subgroupElect", Fn::SubgroupElect, "b:"},
    {"subgroupShuffle", Fn::SubgroupShuffle, "T:Tu", kConcrete}, {"subgroupShuffleDown", Fn::SubgroupShuffleDown, "T:Tu", kConcrete},
    {"subgroupShuffleUp", Fn::SubgroupShuffleUp, "T:Tu", kConcrete}, {"subgroupShuffleXor", Fn::SubgroupShuffleXor, "T:Tu", kConcrete},
    {"quadBroadcast", Fn::QuadBroadcast, "T:Tu", kConcrete}, {"quadSwapDiagonal", Fn::QuadSwapDiagonal, "T:T", kConcrete},
    {"quadSwapX", Fn::QuadSwapX, "T:T", kConcrete}, {"quadSwapY", Fn::QuadSwapY, "T:T", kConcrete},
};

// Those of memory and of textures, which take more than a signature says.
struct Special { const char* name; Fn fn; };
constexpr Special kSpecial[] = {
    {"arrayLength", Fn::ArrayLength}, {"workgroupUniformLoad", Fn::WorkgroupUniformLoad},
    {"atomicLoad", Fn::AtomicLoad}, {"atomicStore", Fn::AtomicStore}, {"atomicAdd", Fn::AtomicAdd}, {"atomicSub", Fn::AtomicSub},
    {"atomicMax", Fn::AtomicMax}, {"atomicMin", Fn::AtomicMin}, {"atomicAnd", Fn::AtomicAnd}, {"atomicOr", Fn::AtomicOr}, {"atomicXor", Fn::AtomicXor},
    {"atomicExchange", Fn::AtomicExchange}, {"atomicCompareExchangeWeak", Fn::AtomicCompareExchangeWeak},
    {"textureDimensions", Fn::TextureDimensions}, {"textureNumLayers", Fn::TextureNumLayers}, {"textureNumLevels", Fn::TextureNumLevels},
    {"textureNumSamples", Fn::TextureNumSamples}, {"textureLoad", Fn::TextureLoad}, {"textureStore", Fn::TextureStore},
    {"textureGather", Fn::TextureGather}, {"textureGatherCompare", Fn::TextureGatherCompare}, {"textureSample", Fn::TextureSample},
    {"textureSampleBias", Fn::TextureSampleBias}, {"textureSampleCompare", Fn::TextureSampleCompare},
    {"textureSampleCompareLevel", Fn::TextureSampleCompareLevel}, {"textureSampleGrad", Fn::TextureSampleGrad},
    {"textureSampleLevel", Fn::TextureSampleLevel}, {"textureSampleBaseClampToEdge", Fn::TextureSampleBaseClampToEdge},
};
const Special* special(std::string_view name) {
    for (const Special& s : kSpecial)
        if (name == s.name) return &s;
    return nullptr;
}

int scalarRank(TypeKind from, TypeKind to) {
    if (from == to) return 0;
    if (from == TypeKind::AbstractFloat) return to == TypeKind::F32 ? 1 : to == TypeKind::F16 ? 2 : -1;
    if (from != TypeKind::AbstractInt) return -1;
    switch (to) {
        case TypeKind::I32: return 3;
        case TypeKind::U32: return 4;
        case TypeKind::AbstractFloat: return 5;
        case TypeKind::F32: return 6;
        case TypeKind::F16: return 7;
        default: return -1;
    }
}

// One signature against the arguments: how far they are from it, or -1.
int match(TypeTable& types, const Signature& s, const std::vector<const Expr*>& args, bool runtime, BuiltinMatch& out) {
    const char* const params = s.is + 2;
    if (std::strlen(params) != args.size()) return -1;
    int width = 0, cols = 0, rows = 0;
    std::vector<TypeKind> scalars;
    // Shapes first; they do not depend on what S is.
    for (size_t i = 0; i < args.size(); ++i) {
        const Type* t = args[i]->type;
        const char c = params[i];
        if (std::strchr("STV3Mm", c) && t->scalar) scalars.push_back(t->scalar->kind);
        if (c == 'M' || c == 'm') {
            if (!t->isMatrix() || (c == 'm' && t->cols != t->rows)) return -1;
            cols = t->cols;
            rows = t->rows;
        } else if (c == 'S') {
            if (!t->isScalar()) return -1;
        } else if (std::strchr("TV3FIC", c)) {
            if (!t->isVector() && !(t->isScalar() && std::strchr("TFI", c))) return -1;
            if ((c == '3' && t->width() != 3) || (width && width != t->width())) return -1;
            width = t->width();
        }
    }
    const Type* of = nullptr;
    int best = -1;
    if (!scalars.empty()) {
        for (uint32_t k = static_cast<uint32_t>(TypeKind::Bool); k <= static_cast<uint32_t>(TypeKind::F16); ++k) {
            const Type* candidate = types.basic(static_cast<TypeKind>(k));
            if (!(s.of >> k & 1) || (runtime && candidate->isAbstract())) continue;
            int sum = 0;
            for (const TypeKind from : scalars) {
                const int r = scalarRank(from, candidate->kind);
                sum = r < 0 || sum < 0 ? -1 : sum + r;
            }
            if (sum >= 0 && (best < 0 || sum < best)) { best = sum; of = candidate; }
        }
        if (!of) return -1;
    }
    const auto type = [&](char c) -> const Type* {
        switch (c) {
            case 'S': return of;
            case 'T': case 'V': return types.vec(of, width);
            case '3': return types.vec(of, 3);
            case 'F': return types.vec(types.f32(), width);
            case 'I': return types.vec(types.i32(), width);
            case 'C': return types.vec(types.boolean(), width);
            case 'b': return types.boolean();
            case 'u': return types.u32();
            case 'i': return types.i32();
            case 'f': return types.f32();
            case 'x': return types.vec(types.f32(), 2);
            case 'y': return types.vec(types.f32(), 4);
            case 'p': return types.vec(types.i32(), 4);
            case 'q': return types.vec(types.u32(), 4);
            case 'M': case 'm': return types.mat(of, cols, rows);
            case 'W': return types.mat(of, rows, cols);
            case 'd': return types.modfResult(types.vec(of, width));
            case 'e': return types.frexpResult(types.vec(of, width));
            default: return types.basic(TypeKind::Void);
        }
    };
    int total = 0;
    out.params.clear();
    for (size_t i = 0; i < args.size(); ++i) {
        out.params.push_back(type(params[i]));
        const int r = conversionRank(args[i]->type, out.params.back());
        if (r < 0) return -1;
        total += r;
    }
    out.fn = s.fn;
    out.result = type(s.is[0]);
    return total;
}

std::optional<BuiltinMatch> matchMemory(TypeTable& types, Fn fn, const std::vector<const Expr*>& args) {
    if (args.empty() || !args[0]->type->isPointer()) return std::nullopt;
    const Type* p = args[0]->type;
    const Type* in = p->element;
    BuiltinMatch out;
    out.fn = fn;
    out.params = {p};
    if (fn == Fn::ArrayLength) {
        if (args.size() != 1 || !in->isRuntimeArray()) return std::nullopt;
        out.result = types.u32();
        return out;
    }
    if (fn == Fn::WorkgroupUniformLoad) {
        if (args.size() != 1 || p->space != AddressSpace::Workgroup) return std::nullopt;
        out.result = in->kind == TypeKind::Atomic ? in->element : in;
        if (!out.result->constructible) return std::nullopt;
        return out;
    }
    if (in->kind != TypeKind::Atomic || p->access != Access::ReadWrite) return std::nullopt;
    const Type* t = in->element;
    const size_t values = fn == Fn::AtomicLoad ? 0 : fn == Fn::AtomicCompareExchangeWeak ? 2 : 1;
    if (args.size() != 1 + values) return std::nullopt;
    for (size_t i = 1; i < args.size(); ++i) {
        if (conversionRank(args[i]->type, t) < 0) return std::nullopt;
        out.params.push_back(t);
    }
    out.result = fn == Fn::AtomicStore ? types.basic(TypeKind::Void) : fn == Fn::AtomicCompareExchangeWeak ? types.exchangeResult(t) : t;
    return out;
}

} // namespace

int conversionRank(const Type* from, const Type* to) {
    if (from == to) return 0;
    if (!from->isAbstract()) return -1;
    if (from->isArray()) return to->isArray() && from->count == to->count && !to->countExpr ? conversionRank(from->element, to->element) : -1;
    if (from->isStruct()) {
        // A result of modf or frexp, to the same of a concrete type.
        if (!to->isStruct() || to->def->members.size() != from->def->members.size() || to->def->name.substr(0, 7) != from->def->name.substr(0, 7)) return -1;
        int most = 0;
        for (size_t i = 0; i < from->def->members.size(); ++i) {
            const int r = conversionRank(from->def->members[i].type, to->def->members[i].type);
            if (r < 0) return -1;
            most = std::max(most, r);
        }
        return most;
    }
    const bool sameShape = from->isScalar() ? to->isScalar() : from->kind == to->kind && from->cols == to->cols && from->rows == to->rows;
    return sameShape ? scalarRank(from->scalar->kind, to->scalar->kind) : -1;
}

const Type* commonScalar(const Type* a, const Type* b) {
    if (a == b) return a;
    if (!a || !b) return nullptr;
    if (scalarRank(a->kind, b->kind) >= 0) return b;
    if (scalarRank(b->kind, a->kind) >= 0) return a;
    return nullptr;
}

bool isBuiltinFunction(std::string_view name) {
    if (special(name)) return true;
    return std::any_of(std::begin(kSignatures), std::end(kSignatures), [&](const Signature& s) { return name == s.name; });
}

std::optional<BuiltinMatch> matchBuiltin(TypeTable& types, std::string_view name, const std::vector<const Expr*>& args, bool runtime) {
    if (const Special* s = special(name)) return s->fn >= Fn::TextureDimensions ? matchTexture(types, s->fn, args) : matchMemory(types, s->fn, args);
    std::optional<BuiltinMatch> found;
    int best = -1;
    for (const Signature& s : kSignatures) {
        if (name != s.name) continue;
        BuiltinMatch m;
        const int rank = match(types, s, args, runtime, m);
        if (rank < 0 || (best >= 0 && best <= rank)) continue;
        best = rank;
        found = std::move(m);
    }
    return found;
}

bool mustUse(Fn fn) {
    return !(fn >= Fn::AtomicLoad && fn <= Fn::WorkgroupBarrier) && fn != Fn::TextureStore;
}

unsigned stagesOf(Fn fn) {
    if (fn >= Fn::Dpdx && fn <= Fn::FwidthFine) return 2;
    if (fn == Fn::TextureSample || fn == Fn::TextureSampleBias || fn == Fn::TextureSampleCompare) return 2;
    if (fn == Fn::WorkgroupUniformLoad || (fn >= Fn::StorageBarrier && fn <= Fn::WorkgroupBarrier)) return 4;
    if (fn >= Fn::SubgroupAdd) return 6;
    return 7;
}

} // namespace bro::webgpu::wgsl
