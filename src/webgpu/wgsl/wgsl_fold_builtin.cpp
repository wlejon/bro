// The built-in functions of constants.

#include "webgpu/wgsl/wgsl_fold.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <numbers>

namespace bro::webgpu::wgsl {

namespace {

Scalar I(int64_t v) { Scalar s; s.i = v; return s; }

double determinant(const std::vector<double>& m, size_t n) {
    if (n == 1) return m[0];
    double sum = 0;
    for (size_t c = 0; c < n; ++c) {
        std::vector<double> minor;
        for (size_t j = 0; j < n; ++j)
            for (size_t r = 1; r < n; ++r)
                if (j != c) minor.push_back(m[j * n + r]);
        sum += (c & 1 ? -1.0 : 1.0) * m[c * n] * determinant(minor, n - 1);
    }
    return sum;
}

double dot(const Value& a, const Value& b) {
    double s = 0;
    for (size_t i = 0; i < a.size(); ++i) s += a[i].f * b[i].f;
    return s;
}

// Four 8-bit or two 16-bit parts of a word.
int64_t part(uint32_t word, size_t i, int bits, bool isSigned) {
    const uint32_t v = word >> (static_cast<uint32_t>(i) * static_cast<uint32_t>(bits)) & ((1u << bits) - 1);
    return isSigned && v >> (bits - 1) ? static_cast<int64_t>(v) - (int64_t{1} << bits) : static_cast<int64_t>(v);
}

int64_t firstLeadingBit(uint32_t u, bool isSigned) {
    if (isSigned && u >> 31) u = ~u;
    return u ? 31 - std::countl_zero(u) : -1;
}

uint32_t reverse(uint32_t v) {
    uint32_t r = 0;
    for (int i = 0; i < 32; ++i) r |= (v >> i & 1u) << (31 - i);
    return r;
}

} // namespace

bool foldBuiltin(const Expr& e, const Operands& args, Value& out, Why& why) {
    static const Value kNone;
    const Value& a = *args[0];
    const Value& b = args.size() > 1 ? *args[1] : kNone;
    const Value& c = args.size() > 2 ? *args[2] : kNone;
    const Value& d = args.size() > 3 ? *args[3] : kNone;
    const TypeKind kind = e.args[0]->type->scalar->kind;
    const bool isFloat = e.args[0]->type->scalar->isFloat();
    const bool isSigned = kind != TypeKind::U32;
    // What there are of the result, but for the structures.
    const size_t n = e.type->isStruct() ? a.size() : static_cast<size_t>(componentCount(e.type));
    const TypeKind to = e.type->isStruct() ? kind : e.type->scalar->kind;
    const auto at = [](const Value& v, size_t i) { return v[v.size() == 1 ? 0 : i]; };

    const auto floats = [&](auto f) {
        for (size_t i = 0; i < n; ++i)
            if (!push(out, to, f(i), why)) return false;
        return true;
    };
    const auto map = [&](auto f) { return floats([&](size_t i) { return f(a[i].f); }); };
    const auto ints = [&](auto f) {
        for (size_t i = 0; i < n; ++i) {
            const int64_t v = static_cast<int64_t>(f(i));
            out.push_back(I(to == TypeKind::I32 ? static_cast<int32_t>(static_cast<uint32_t>(v)) : to == TypeKind::U32 ? static_cast<int64_t>(static_cast<uint32_t>(v)) : v));
        }
        return true;
    };
    const auto bits = [&](auto f) { return ints([&](size_t i) { return f(static_cast<uint32_t>(a[i].i)); }); };
    const auto less = [&](Scalar x, Scalar y) { return isFloat ? x.f < y.f : x.i < y.i; };
    const auto fails = [&](const char* text) { why = text; return false; };
    const auto one = [&](double v) { return push(out, to, v, why); };
    // Where bits are taken from and put, checked.
    const auto field = [&](const Value& offset, const Value& count, uint32_t& from, uint32_t& mask) {
        const int64_t o = offset[0].i, w = count[0].i;
        if (o + w > 32) return fails("the offset and the count are more than 32 together");
        from = static_cast<uint32_t>(o);
        mask = w == 32 ? ~0u : (1u << w) - 1;
        return true;
    };

    switch (e.fn) {
        case Fn::All: out.push_back(I(std::all_of(a.begin(), a.end(), [](Scalar s) { return s.i != 0; }))); return true;
        case Fn::Any: out.push_back(I(std::any_of(a.begin(), a.end(), [](Scalar s) { return s.i != 0; }))); return true;
        case Fn::Select:
            for (size_t i = 0; i < n; ++i) out.push_back(at(c, i).i ? b[i] : a[i]);
            return true;

        case Fn::Abs:
            if (isFloat) return map([](double x) { return std::fabs(x); });
            for (const Scalar v : a) {
                int64_t r = v.i;
                if (r < 0 && !subInt(kind, 0, r, r, why)) return false;
                out.push_back(I(r));
            }
            return true;
        case Fn::Acos: return map([](double x) { return std::acos(x); });
        case Fn::Acosh: return map([](double x) { return std::acosh(x); });
        case Fn::Asin: return map([](double x) { return std::asin(x); });
        case Fn::Asinh: return map([](double x) { return std::asinh(x); });
        case Fn::Atan: return map([](double x) { return std::atan(x); });
        case Fn::Atanh: return map([](double x) { return std::atanh(x); });
        case Fn::Atan2: return floats([&](size_t i) { return std::atan2(a[i].f, b[i].f); });
        case Fn::Ceil: return map([](double x) { return std::ceil(x); });
        case Fn::Clamp:
            for (size_t i = 0; i < n; ++i) {
                if (less(c[i], b[i])) return fails("clamp's low is above its high");
                out.push_back(less(a[i], b[i]) ? b[i] : less(c[i], a[i]) ? c[i] : a[i]);
            }
            return true;
        case Fn::Cos: return map([](double x) { return std::cos(x); });
        case Fn::Cosh: return map([](double x) { return std::cosh(x); });
        case Fn::CountLeadingZeros: return bits([](uint32_t v) { return std::countl_zero(v); });
        case Fn::CountOneBits: return bits([](uint32_t v) { return std::popcount(v); });
        case Fn::CountTrailingZeros: return bits([](uint32_t v) { return std::countr_zero(v); });
        case Fn::Cross: return floats([&](size_t i) { const size_t j = (i + 1) % 3, k = (i + 2) % 3; return a[j].f * b[k].f - a[k].f * b[j].f; });
        case Fn::Degrees: return map([](double x) { return x * (180.0 / std::numbers::pi); });
        case Fn::Determinant: {
            std::vector<double> m;
            for (const Scalar s : a) m.push_back(s.f);
            return one(determinant(m, e.args[0]->type->cols));
        }
        case Fn::Distance: {
            double s = 0;
            for (size_t i = 0; i < a.size(); ++i) s += (a[i].f - b[i].f) * (a[i].f - b[i].f);
            return one(std::sqrt(s));
        }
        case Fn::Dot: {
            if (isFloat) return one(dot(a, b));
            int64_t sum = 0;
            for (size_t i = 0; i < a.size(); ++i) {
                int64_t product = 0;
                if (!mulInt(kind, a[i].i, b[i].i, product, why) || !addInt(kind, sum, product, sum, why)) return false;
            }
            out.push_back(I(sum));
            return true;
        }
        case Fn::Dot4U8Packed:
        case Fn::Dot4I8Packed: {
            const bool s = e.fn == Fn::Dot4I8Packed;
            int64_t sum = 0;
            for (size_t i = 0; i < 4; ++i) sum += part(static_cast<uint32_t>(a[0].i), i, 8, s) * part(static_cast<uint32_t>(b[0].i), i, 8, s);
            out.push_back(I(sum));
            return true;
        }
        case Fn::Exp: return map([](double x) { return std::exp(x); });
        case Fn::Exp2: return map([](double x) { return std::exp2(x); });
        case Fn::ExtractBits: {
            uint32_t from = 0, mask = 0;
            if (!field(b, c, from, mask)) return false;
            return bits([&](uint32_t v) {
                if (!mask) return 0u;
                const uint32_t r = v >> from & mask;
                return isSigned && r & (mask ^ mask >> 1) ? r | ~mask : r;
            });
        }
        case Fn::InsertBits: {
            uint32_t from = 0, mask = 0;
            if (!field(c, d, from, mask)) return false;
            return ints([&](size_t i) {
                if (!mask) return static_cast<uint32_t>(a[i].i);
                return (static_cast<uint32_t>(a[i].i) & ~(mask << from)) | (static_cast<uint32_t>(b[i].i) & mask) << from;
            });
        }
        case Fn::FaceForward: { const bool keep = dot(b, c) < 0; return map([keep](double x) { return keep ? x : -x; }); }
        case Fn::FirstLeadingBit: return bits([&](uint32_t v) { return firstLeadingBit(v, isSigned); });
        case Fn::FirstTrailingBit: return bits([](uint32_t v) { return v ? std::countr_zero(v) : -1; });
        case Fn::Floor: return map([](double x) { return std::floor(x); });
        case Fn::Fma: return floats([&](size_t i) { return std::fma(a[i].f, b[i].f, c[i].f); });
        case Fn::Fract: return map([](double x) { return x - std::floor(x); });
        case Fn::Frexp: {
            Value exponents;
            for (const Scalar s : a) {
                int x = 0;
                if (!one(std::frexp(s.f, &x))) return false;
                exponents.push_back(I(x));
            }
            out.insert(out.end(), exponents.begin(), exponents.end());
            return true;
        }
        case Fn::InverseSqrt: return map([](double x) { return 1.0 / std::sqrt(x); });
        case Fn::Ldexp: {
            const int64_t most = kind == TypeKind::F16 ? 16 : kind == TypeKind::F32 ? 128 : 1024;
            for (const Scalar s : b)
                if (s.i > most) return fails("the exponent is too large for the type");
            return floats([&](size_t i) { return std::ldexp(a[i].f, static_cast<int>(std::max<int64_t>(b[i].i, -5000))); });
        }
        case Fn::Length: return one(std::sqrt(dot(a, a)));
        case Fn::Log: return map([](double x) { return std::log(x); });
        case Fn::Log2: return map([](double x) { return std::log2(x); });
        case Fn::Max: for (size_t i = 0; i < n; ++i) out.push_back(less(a[i], b[i]) ? b[i] : a[i]); return true;
        case Fn::Min: for (size_t i = 0; i < n; ++i) out.push_back(less(b[i], a[i]) ? b[i] : a[i]); return true;
        case Fn::Mix: return floats([&](size_t i) { const double t = at(c, i).f; return a[i].f * (1.0 - t) + b[i].f * t; });
        case Fn::Modf: return map([](double x) { return x - std::trunc(x); }) && map([](double x) { return std::trunc(x); });
        case Fn::Normalize: {
            const double l = std::sqrt(dot(a, a));
            if (l == 0) return fails("a vector of no length cannot be normalized");
            return map([l](double x) { return x / l; });
        }
        case Fn::Pow: return floats([&](size_t i) { return std::pow(a[i].f, b[i].f); });
        case Fn::QuantizeToF16:
            for (const Scalar s : a)
                if (!push(out, TypeKind::F16, s.f, why)) return false;
            return true;
        case Fn::Radians: return map([](double x) { return x * (std::numbers::pi / 180.0); });
        case Fn::Reflect: { const double t = 2.0 * dot(b, a); return floats([&](size_t i) { return a[i].f - t * b[i].f; }); }
        case Fn::Refract: {
            const double eta = c[0].f, t = dot(b, a), k = 1.0 - eta * eta * (1.0 - t * t);
            return floats([&](size_t i) { return k < 0 ? 0.0 : eta * a[i].f - (eta * t + std::sqrt(k)) * b[i].f; });
        }
        case Fn::ReverseBits: return bits(reverse);
        case Fn::Round: return map([](double x) { return std::nearbyint(x); });
        case Fn::Saturate: return map([](double x) { return std::clamp(x, 0.0, 1.0); });
        case Fn::Sign:
            if (isFloat) return map([](double x) { return static_cast<double>((x > 0) - (x < 0)); });
            return ints([&](size_t i) { return (a[i].i > 0) - (a[i].i < 0); });
        case Fn::Sin: return map([](double x) { return std::sin(x); });
        case Fn::Sinh: return map([](double x) { return std::sinh(x); });
        case Fn::SmoothStep:
            for (size_t i = 0; i < n; ++i)
                if (a[i].f == b[i].f) return fails("smoothstep's edges are the same");
            return floats([&](size_t i) { const double t = std::clamp((c[i].f - a[i].f) / (b[i].f - a[i].f), 0.0, 1.0); return t * t * (3.0 - 2.0 * t); });
        case Fn::Sqrt: return map([](double x) { return std::sqrt(x); });
        case Fn::Step: return floats([&](size_t i) { return a[i].f <= b[i].f ? 1.0 : 0.0; });
        case Fn::Tan: return map([](double x) { return std::tan(x); });
        case Fn::Tanh: return map([](double x) { return std::tanh(x); });
        case Fn::Transpose: { const size_t rows = e.type->rows, cols = e.type->cols; for (size_t i = 0; i < n; ++i) out.push_back(a[i % rows * cols + i / rows]); return true; }
        case Fn::Trunc: return map([](double x) { return std::trunc(x); });

        case Fn::Pack4x8Snorm: case Fn::Pack4x8Unorm: case Fn::Pack2x16Snorm: case Fn::Pack2x16Unorm: {
            const bool s = e.fn == Fn::Pack4x8Snorm || e.fn == Fn::Pack2x16Snorm;
            const uint32_t width = a.size() == 4 ? 8 : 16, mask = (1u << width) - 1;
            const double scale = s ? static_cast<double>(mask >> 1) : static_cast<double>(mask);
            uint32_t word = 0;
            for (size_t i = 0; i < a.size(); ++i)
                word |= (static_cast<uint32_t>(static_cast<int32_t>(std::floor(0.5 + scale * std::clamp(a[i].f, s ? -1.0 : 0.0, 1.0)))) & mask) << (width * static_cast<uint32_t>(i));
            out.push_back(I(word));
            return true;
        }
        case Fn::Pack4xI8: case Fn::Pack4xU8: case Fn::Pack4xI8Clamp: case Fn::Pack4xU8Clamp: {
            uint32_t word = 0;
            for (size_t i = 0; i < 4; ++i) {
                int64_t v = a[i].i;
                if (e.fn == Fn::Pack4xI8Clamp) v = std::clamp<int64_t>(v, -128, 127);
                if (e.fn == Fn::Pack4xU8Clamp) v = std::min<int64_t>(v, 255);
                word |= (static_cast<uint32_t>(v) & 255u) << (8 * i);
            }
            out.push_back(I(word));
            return true;
        }
        case Fn::Pack2x16Float: {
            uint32_t word = 0;
            for (size_t i = 0; i < 2; ++i) {
                if (!std::isfinite(quantize(TypeKind::F16, a[i].f))) return fails("the value does not fit f16");
                word |= halfBits(a[i].f) << (16 * i);
            }
            out.push_back(I(word));
            return true;
        }
        case Fn::Unpack4x8Snorm: case Fn::Unpack2x16Snorm: {
            const int width = n == 4 ? 8 : 16;
            const double scale = n == 4 ? 127.0 : 32767.0;
            return floats([&](size_t i) { return std::max(static_cast<double>(part(static_cast<uint32_t>(a[0].i), i, width, true)) / scale, -1.0); });
        }
        case Fn::Unpack4x8Unorm: case Fn::Unpack2x16Unorm: {
            const int width = n == 4 ? 8 : 16;
            const double scale = n == 4 ? 255.0 : 65535.0;
            return floats([&](size_t i) { return static_cast<double>(part(static_cast<uint32_t>(a[0].i), i, width, false)) / scale; });
        }
        case Fn::Unpack4xI8: return ints([&](size_t i) { return part(static_cast<uint32_t>(a[0].i), i, 8, true); });
        case Fn::Unpack4xU8: return ints([&](size_t i) { return part(static_cast<uint32_t>(a[0].i), i, 8, false); });
        case Fn::Unpack2x16Float: return floats([&](size_t i) { return fromHalfBits(static_cast<uint32_t>(part(static_cast<uint32_t>(a[0].i), i, 16, false))); });
        default: break;
    }
    why = "the function has no constant value";
    return false;
}

} // namespace bro::webgpu::wgsl
