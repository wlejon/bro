// The built-in functions of GLSL ES: which there are and what they take.

#include "webgl/essl/essl_builtins.h"

#include <cstring>
#include <unordered_map>

namespace bro::webgl::essl {

namespace {

// A signature is the result, ':' and the parameters, a letter each:
//   F I U B  a scalar or a vector, all of one size
//   V J K C  a vector, all of one size, of float, int, uint, bool
//   f i u b  a scalar;  2 3 4  a vec2, vec3, vec4
//   M        a matrix, all of one size;  S  a square one
// '*' after a parameter says the function writes it.
struct Signature {
    const char* name;
    Fn fn;
    const char* is;
    enum : uint8_t { Both, Es300 } since = Both;
    bool fragment = false;
};

constexpr auto E3 = Signature::Es300;
const Signature kSignatures[] = {
    {"radians", Fn::Radians, "F:F"}, {"degrees", Fn::Degrees, "F:F"},
    {"sin", Fn::Sin, "F:F"}, {"cos", Fn::Cos, "F:F"}, {"tan", Fn::Tan, "F:F"},
    {"asin", Fn::Asin, "F:F"}, {"acos", Fn::Acos, "F:F"}, {"atan", Fn::Atan2, "F:FF"}, {"atan", Fn::Atan, "F:F"},
    {"sinh", Fn::Sinh, "F:F", E3}, {"cosh", Fn::Cosh, "F:F", E3}, {"tanh", Fn::Tanh, "F:F", E3},
    {"asinh", Fn::Asinh, "F:F", E3}, {"acosh", Fn::Acosh, "F:F", E3}, {"atanh", Fn::Atanh, "F:F", E3},
    {"pow", Fn::Pow, "F:FF"}, {"exp", Fn::Exp, "F:F"}, {"log", Fn::Log, "F:F"}, {"exp2", Fn::Exp2, "F:F"},
    {"log2", Fn::Log2, "F:F"}, {"sqrt", Fn::Sqrt, "F:F"}, {"inversesqrt", Fn::InverseSqrt, "F:F"},
    {"abs", Fn::Abs, "F:F"}, {"abs", Fn::Abs, "I:I", E3}, {"sign", Fn::Sign, "F:F"}, {"sign", Fn::Sign, "I:I", E3},
    {"floor", Fn::Floor, "F:F"}, {"ceil", Fn::Ceil, "F:F"}, {"fract", Fn::Fract, "F:F"},
    {"trunc", Fn::Trunc, "F:F", E3}, {"round", Fn::Round, "F:F", E3}, {"roundEven", Fn::RoundEven, "F:F", E3},
    {"mod", Fn::Mod, "F:FF"}, {"mod", Fn::Mod, "F:Ff"}, {"modf", Fn::Modf, "F:FF*", E3},
    {"min", Fn::Min, "F:FF"}, {"min", Fn::Min, "F:Ff"}, {"min", Fn::Min, "I:II", E3}, {"min", Fn::Min, "I:Ii", E3},
    {"min", Fn::Min, "U:UU", E3}, {"min", Fn::Min, "U:Uu", E3},
    {"max", Fn::Max, "F:FF"}, {"max", Fn::Max, "F:Ff"}, {"max", Fn::Max, "I:II", E3}, {"max", Fn::Max, "I:Ii", E3},
    {"max", Fn::Max, "U:UU", E3}, {"max", Fn::Max, "U:Uu", E3},
    {"clamp", Fn::Clamp, "F:FFF"}, {"clamp", Fn::Clamp, "F:Fff"}, {"clamp", Fn::Clamp, "I:III", E3},
    {"clamp", Fn::Clamp, "I:Iii", E3}, {"clamp", Fn::Clamp, "U:UUU", E3}, {"clamp", Fn::Clamp, "U:Uuu", E3},
    {"mix", Fn::Mix, "F:FFF"}, {"mix", Fn::Mix, "F:FFf"}, {"mix", Fn::MixBool, "F:FFB", E3},
    {"step", Fn::Step, "F:FF"}, {"step", Fn::Step, "F:fF"},
    {"smoothstep", Fn::SmoothStep, "F:FFF"}, {"smoothstep", Fn::SmoothStep, "F:ffF"},
    {"isnan", Fn::IsNan, "B:F", E3}, {"isinf", Fn::IsInf, "B:F", E3},
    {"floatBitsToInt", Fn::FloatBitsToInt, "I:F", E3}, {"floatBitsToUint", Fn::FloatBitsToUint, "U:F", E3},
    {"intBitsToFloat", Fn::IntBitsToFloat, "F:I", E3}, {"uintBitsToFloat", Fn::UintBitsToFloat, "F:U", E3},
    {"packSnorm2x16", Fn::PackSnorm2x16, "u:2", E3}, {"unpackSnorm2x16", Fn::UnpackSnorm2x16, "2:u", E3},
    {"packUnorm2x16", Fn::PackUnorm2x16, "u:2", E3}, {"unpackUnorm2x16", Fn::UnpackUnorm2x16, "2:u", E3},
    {"packHalf2x16", Fn::PackHalf2x16, "u:2", E3}, {"unpackHalf2x16", Fn::UnpackHalf2x16, "2:u", E3},
    {"length", Fn::Length, "f:F"}, {"distance", Fn::Distance, "f:FF"}, {"dot", Fn::Dot, "f:FF"},
    {"cross", Fn::Cross, "3:33"}, {"normalize", Fn::Normalize, "F:F"}, {"faceforward", Fn::FaceForward, "F:FFF"},
    {"reflect", Fn::Reflect, "F:FF"}, {"refract", Fn::Refract, "F:FFf"},
    {"matrixCompMult", Fn::MatrixCompMult, "M:MM"}, {"determinant", Fn::Determinant, "f:S", E3}, {"inverse", Fn::Inverse, "S:S", E3},
    {"lessThan", Fn::LessThan, "C:VV"}, {"lessThan", Fn::LessThan, "C:JJ"}, {"lessThan", Fn::LessThan, "C:KK", E3},
    {"lessThanEqual", Fn::LessThanEqual, "C:VV"}, {"lessThanEqual", Fn::LessThanEqual, "C:JJ"}, {"lessThanEqual", Fn::LessThanEqual, "C:KK", E3},
    {"greaterThan", Fn::GreaterThan, "C:VV"}, {"greaterThan", Fn::GreaterThan, "C:JJ"}, {"greaterThan", Fn::GreaterThan, "C:KK", E3},
    {"greaterThanEqual", Fn::GreaterThanEqual, "C:VV"}, {"greaterThanEqual", Fn::GreaterThanEqual, "C:JJ"}, {"greaterThanEqual", Fn::GreaterThanEqual, "C:KK", E3},
    {"equal", Fn::Equal, "C:VV"}, {"equal", Fn::Equal, "C:JJ"}, {"equal", Fn::Equal, "C:CC"}, {"equal", Fn::Equal, "C:KK", E3},
    {"notEqual", Fn::NotEqual, "C:VV"}, {"notEqual", Fn::NotEqual, "C:JJ"}, {"notEqual", Fn::NotEqual, "C:CC"}, {"notEqual", Fn::NotEqual, "C:KK", E3},
    {"any", Fn::Any, "b:C"}, {"all", Fn::All, "b:C"}, {"not", Fn::NotVec, "C:C"},
    {"dFdx", Fn::DFdx, "F:F", Signature::Both, true}, {"dFdy", Fn::DFdy, "F:F", Signature::Both, true}, {"fwidth", Fn::Fwidth, "F:F", Signature::Both, true},
};

// The types that take their size from the arguments, by the first that has one.
struct Sizes {
    int n = 0;     // of F I U B V J K C
    int cols = 0;  // of M S
    int rows = 0;
};

bool takes(char c, const Type& t, Sizes& s) {
    const Basic b = std::strchr("FVf234MS", c) ? Basic::Float : std::strchr("IJi", c) ? Basic::Int : std::strchr("UKu", c) ? Basic::Uint : Basic::Bool;
    if (t.array || t.basic != b) return false;
    if (c == 'M' || c == 'S') {
        if (!t.isMatrix() || (c == 'S' && t.cols != t.rows) || (s.cols && (s.cols != t.cols || s.rows != t.rows))) return false;
        s.cols = t.cols;
        s.rows = t.rows;
        return true;
    }
    if (t.isMatrix()) return false;
    if (std::strchr("fiub", c)) return t.rows == 1;
    if (c >= '2' && c <= '4') return t.rows == c - '0';
    if (std::strchr("VJKC", c) && t.rows == 1) return false;
    if (s.n && s.n != t.rows) return false;
    s.n = t.rows;
    return true;
}

Type gives(char c, const Sizes& s) {
    switch (c) {
        case 'f': return vec(Basic::Float, 1);
        case 'i': return vec(Basic::Int, 1);
        case 'u': return vec(Basic::Uint, 1);
        case 'b': return vec(Basic::Bool, 1);
        case '2': case '3': case '4': return vec(Basic::Float, c - '0');
        case 'F': case 'V': return vec(Basic::Float, s.n);
        case 'I': case 'J': return vec(Basic::Int, s.n);
        case 'U': case 'K': return vec(Basic::Uint, s.n);
        case 'B': case 'C': return vec(Basic::Bool, s.n);
        default: return mat(s.cols, s.rows);
    }
}

bool eat(std::string_view& s, std::string_view what) {
    if (s.substr(0, what.size()) != what) return false;
    s.remove_prefix(what.size());
    return true;
}

// The texture functions, by what their names are made of. ES 1.00 names the
// sampler (texture2DProjLodEXT), ES 3.00 the way of reading (textureProjLodOffset).
struct TextureName {
    TextureCall how;
    bool fetch = false;
    bool size = false;
    int dim = 0;  // ES 1.00: 2, or 6 for a cube
};
bool textureName(std::string_view s, Dialect dialect, TextureName& out) {
    if (dialect == Dialect::Es100) {
        if (eat(s, "texture2D")) out.dim = 2;
        else if (eat(s, "textureCube")) out.dim = 6;
        else return false;
        if (out.dim == 2) out.how.proj = eat(s, "Proj");
        if (eat(s, "Lod")) out.how.lod = true;
        else if (eat(s, "GradEXT")) { out.how.grad = true; return s.empty(); }
        else return s.empty();
        return s.empty() || s == "EXT";
    }
    if (eat(s, "texelFetch")) {
        out.fetch = true;
        out.how.offset = eat(s, "Offset");
        return s.empty();
    }
    if (!eat(s, "texture")) return false;
    if (eat(s, "Size")) { out.size = true; return s.empty(); }
    out.how.proj = eat(s, "Proj");
    if (eat(s, "Lod")) out.how.lod = true;
    else if (eat(s, "Grad")) out.how.grad = true;
    out.how.offset = eat(s, "Offset");
    return s.empty();
}

int coordinates(Dim d) { return d == Dim::D2 ? 2 : 3; }

std::optional<BuiltinCall> findTexture(const TextureName& name, const std::vector<const Expr*>& args, Stage stage) {
    if (args.empty() || !args[0]->type.isSampler()) return std::nullopt;
    const Type& s = args[0]->type;
    if (name.dim && (s.dim == Dim::Cube) != (name.dim == 6)) return std::nullopt;
    const auto is = [&](size_t i, Basic b, int n) { return i < args.size() && args[i]->type == vec(b, n); };
    BuiltinCall out{Fn::Texture, vec(s.sampled, s.shadow ? 1 : 4), -1, name.how};
    const int dims = coordinates(s.dim), offsets = s.dim == Dim::D3 ? 3 : 2;
    if (name.size) {
        if (args.size() != 2 || !is(1, Basic::Int, 1)) return std::nullopt;
        return BuiltinCall{Fn::TextureSize, vec(Basic::Int, s.dim == Dim::Cube ? 2 : dims), -1, {}};
    }
    if (name.fetch) {
        if (s.shadow || s.dim == Dim::Cube || !is(1, Basic::Int, dims) || !is(2, Basic::Int, 1)) return std::nullopt;
        if (name.how.offset ? args.size() != 4 || !is(3, Basic::Int, offsets) : args.size() != 3) return std::nullopt;
        out.fn = Fn::TexelFetch;
        return out;
    }
    if (name.how.offset && s.dim == Dim::Cube) return std::nullopt;
    if (name.how.proj) {
        if (s.dim == Dim::Cube || s.dim == Dim::D2Array) return std::nullopt;
        if (!is(1, Basic::Float, 4) && !(s.dim == Dim::D2 && !s.shadow && is(1, Basic::Float, 3))) return std::nullopt;
    } else if (!is(1, Basic::Float, dims + (s.shadow ? 1 : 0))) {
        return std::nullopt;
    }
    size_t at = 2;
    if (name.how.lod) {
        if (s.shadow && s.dim != Dim::D2) return std::nullopt;
        if (!is(at++, Basic::Float, 1)) return std::nullopt;
    }
    if (name.how.grad) {
        const int n = s.dim == Dim::D2Array ? 2 : dims;
        if (!is(at, Basic::Float, n) || !is(at + 1, Basic::Float, n)) return std::nullopt;
        at += 2;
    }
    if (name.how.offset && !is(at++, Basic::Int, offsets)) return std::nullopt;
    if (at + 1 == args.size() && !name.how.lod && !name.how.grad && stage == Stage::Fragment && is(at, Basic::Float, 1) &&
        !(s.shadow && s.dim == Dim::D2Array)) {
        out.texture.bias = true;
        ++at;
    }
    if (at != args.size()) return std::nullopt;
    return out;
}

const std::unordered_multimap<std::string_view, const Signature*>& table() {
    static const auto t = [] {
        std::unordered_multimap<std::string_view, const Signature*> m;
        for (const Signature& s : kSignatures) m.emplace(s.name, &s);
        return m;
    }();
    return t;
}

} // namespace

bool isBuiltin(std::string_view name, Dialect dialect) {
    TextureName t;
    if (textureName(name, dialect, t)) return true;
    if (dialect == Dialect::Es300 && (name == "outerProduct" || name == "transpose")) return true;
    const auto [from, to] = table().equal_range(name);
    for (auto it = from; it != to; ++it)
        if (it->second->since == Signature::Both || dialect == Dialect::Es300) return true;
    return false;
}

std::optional<BuiltinCall> findBuiltin(std::string_view name, const std::vector<const Expr*>& args, Dialect dialect, Stage stage) {
    if (TextureName t; textureName(name, dialect, t)) return findTexture(t, args, stage);
    if (dialect == Dialect::Es300 && name == "transpose") {
        if (args.size() != 1 || !args[0]->type.isMatrix()) return std::nullopt;
        return BuiltinCall{Fn::Transpose, mat(args[0]->type.rows, args[0]->type.cols), -1, {}};
    }
    if (dialect == Dialect::Es300 && name == "outerProduct") {
        for (const Expr* a : args)
            if (!a->type.isVector() || a->type.basic != Basic::Float) return std::nullopt;
        if (args.size() != 2) return std::nullopt;
        return BuiltinCall{Fn::OuterProduct, mat(args[1]->type.rows, args[0]->type.rows), -1, {}};
    }
    const auto [from, to] = table().equal_range(name);
    for (auto it = from; it != to; ++it) {
        const Signature& s = *it->second;
        if ((s.since == Signature::Es300 && dialect != Dialect::Es300) || (s.fragment && stage != Stage::Fragment)) continue;
        Sizes sizes;
        size_t k = 0;
        int out = -1;
        bool ok = true;
        for (const char* p = s.is + 2; *p && ok; ++p) {
            if (*p == '*') { out = static_cast<int>(k) - 1; continue; }
            ok = k < args.size() && takes(*p, args[k]->type, sizes);
            ++k;
        }
        if (ok && k == args.size()) return BuiltinCall{s.fn, gives(s.is[0], sizes), out, {}};
    }
    return std::nullopt;
}

} // namespace bro::webgl::essl
