// The values of constant expressions.

#include "webgl/essl/essl_builtins.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>
#include <numbers>

namespace bro::webgl::essl {

namespace {

Scalar F(float v) { Scalar s; s.f = v; return s; }
Scalar I(int32_t v) { Scalar s; s.i = v; return s; }
Scalar U(uint32_t v) { Scalar s; s.u = v; return s; }

float fractional(float x) { return x - std::floor(x); }
float roundEven(float x) {
    const float r = std::round(x);
    return std::fabs(x - std::trunc(x)) == 0.5f ? 2.0f * std::round(x / 2.0f) : r;
}

uint32_t toHalf(float f) {
    const uint32_t x = std::bit_cast<uint32_t>(f), sign = (x >> 16) & 0x8000u;
    const int e = static_cast<int>((x >> 23) & 255) - 112;
    const uint32_t m = x & 0x7FFFFFu;
    if (((x >> 23) & 255) == 255) return sign | 0x7C00u | (m ? 0x200u : 0u);
    if (e >= 31) return sign | 0x7C00u;
    if (e <= 0) {
        if (e < -10) return sign;
        const uint32_t full = m | 0x800000u;
        const int shift = 14 - e;
        const uint32_t half = full >> shift, rest = full & ((1u << shift) - 1), mid = 1u << (shift - 1);
        return sign | (half + (rest > mid || (rest == mid && (half & 1)) ? 1u : 0u));
    }
    const uint32_t half = (static_cast<uint32_t>(e) << 10) | (m >> 13), rest = m & 0x1FFFu;
    return sign | (half + (rest > 0x1000u || (rest == 0x1000u && (half & 1)) ? 1u : 0u));
}
float fromHalf(uint32_t h) {
    const float sign = h & 0x8000u ? -1.0f : 1.0f;
    const int e = static_cast<int>((h >> 10) & 31);
    const float m = static_cast<float>(h & 1023u);
    if (e == 31) return m ? std::numeric_limits<float>::quiet_NaN() : sign * std::numeric_limits<float>::infinity();
    return e ? sign * std::ldexp(1.0f + m / 1024.0f, e - 15) : sign * std::ldexp(m / 1024.0f, -14);
}

float determinant(const Value& m, int n) {
    if (n == 2) return m[0].f * m[3].f - m[2].f * m[1].f;
    float sum = 0.0f;
    for (int c = 0; c < n; ++c) {
        Value minor;
        for (int j = 0; j < n; ++j)
            for (int r = 1; r < n; ++r)
                if (j != c) minor.push_back(m[static_cast<size_t>(j * n + r)]);
        sum += (c & 1 ? -1.0f : 1.0f) * m[static_cast<size_t>(c * n)].f * determinant(minor, n - 1);
    }
    return sum;
}

} // namespace

Scalar convert(Scalar v, Basic from, Basic to) {
    if (from == to) return v;
    switch (to) {
        case Basic::Float: return F(from == Basic::Int ? static_cast<float>(v.i) : static_cast<float>(v.u));
        case Basic::Bool: return U(from == Basic::Float ? v.f != 0.0f : v.u != 0);
        case Basic::Int:
            if (from != Basic::Float) return v;
            return I(static_cast<int32_t>(std::clamp(static_cast<double>(std::isnan(v.f) ? 0.0f : v.f), -2147483648.0, 2147483647.0)));
        case Basic::Uint: {
            if (from != Basic::Float) return v;
            const double d = std::isnan(v.f) ? 0.0 : static_cast<double>(v.f);
            // A negative one is undefined; through int is what GPUs give.
            return d < 0 ? U(static_cast<uint32_t>(static_cast<int32_t>(std::max(d, -2147483648.0)))) : U(static_cast<uint32_t>(std::min(d, 4294967295.0)));
        }
        default: return v;
    }
}

void foldUnary(Op op, const Expr& a, Value& out) {
    for (const Scalar v : a.value) {
        if (op == Op::Not) out.push_back(U(!v.u));
        else if (op == Op::BitNot) out.push_back(U(~v.u));
        else if (op == Op::Neg) out.push_back(a.type.basic == Basic::Float ? F(-v.f) : U(0u - v.u));
        else out.push_back(v);
    }
}

bool foldBinary(Op op, const Type& type, const Expr& a, const Expr& b, Value& out) {
    const Basic basic = a.type.basic;
    if (op == Op::Eq || op == Op::Ne) {
        // By bits but for floats, whose zeros are equal and whose NaNs are not:
        // a struct or an array holding any is left to the GPU.
        if (basic == Basic::Struct && contains(a.type, Basic::Float)) return false;
        bool same = true;
        for (size_t i = 0; i < a.value.size(); ++i) same = same && (basic == Basic::Float ? a.value[i].f == b.value[i].f : a.value[i].u == b.value[i].u);
        out.push_back(U(same == (op == Op::Eq)));
        return true;
    }
    if (op == Op::Mul && (a.type.isMatrix() || b.type.isMatrix()) && !a.type.isScalar() && !b.type.isScalar()) {
        // Linear algebra: a's rows by b's columns, a vector being either.
        const bool rowVector = !a.type.isMatrix();
        const int inner = rowVector ? a.type.rows : a.type.cols, rows = rowVector ? 1 : a.type.rows;
        const int cols = b.type.isMatrix() ? b.type.cols : 1;
        for (int c = 0; c < cols; ++c)
            for (int r = 0; r < rows; ++r) {
                float sum = 0.0f;
                for (int k = 0; k < inner; ++k)
                    sum += a.value[static_cast<size_t>(rowVector ? k : k * a.type.rows + r)].f * b.value[static_cast<size_t>(c * inner + k)].f;
                out.push_back(F(sum));
            }
        return true;
    }
    const size_t n = std::max(a.value.size(), b.value.size());
    for (size_t i = 0; i < n; ++i) {
        const Scalar x = a.value[a.value.size() == 1 ? 0 : i], y = b.value[b.value.size() == 1 ? 0 : i];
        const bool f = basic == Basic::Float, s = basic == Basic::Int;
        switch (op) {
            case Op::Add: out.push_back(f ? F(x.f + y.f) : U(x.u + y.u)); break;
            case Op::Sub: out.push_back(f ? F(x.f - y.f) : U(x.u - y.u)); break;
            case Op::Mul: out.push_back(f ? F(x.f * y.f) : U(x.u * y.u)); break;
            case Op::Div:
            case Op::Mod: {
                if (f) { out.push_back(F(x.f / y.f)); break; }
                const bool div = op == Op::Div;
                if (y.u == 0) out.push_back(U(0));  // undefined; not a crash
                else if (s) out.push_back(y.i == -1 ? U(div ? 0u - x.u : 0u) : I(div ? x.i / y.i : x.i % y.i));
                else out.push_back(U(div ? x.u / y.u : x.u % y.u));
                break;
            }
            case Op::And: out.push_back(U(x.u & y.u)); break;
            case Op::Or: out.push_back(U(x.u | y.u)); break;
            case Op::Xor: out.push_back(U(x.u ^ y.u)); break;
            case Op::Shl: out.push_back(U(x.u << (y.u & 31))); break;
            case Op::Shr: out.push_back(s ? I(x.i >> (y.u & 31)) : U(x.u >> (y.u & 31))); break;
            case Op::LogAnd: out.push_back(U(x.u && y.u)); break;
            case Op::LogOr: out.push_back(U(x.u || y.u)); break;
            case Op::LogXor: out.push_back(U(!x.u != !y.u)); break;
            case Op::Lt: out.push_back(U(f ? x.f < y.f : s ? x.i < y.i : x.u < y.u)); break;
            case Op::Gt: out.push_back(U(f ? x.f > y.f : s ? x.i > y.i : x.u > y.u)); break;
            case Op::Le: out.push_back(U(f ? x.f <= y.f : s ? x.i <= y.i : x.u <= y.u)); break;
            case Op::Ge: out.push_back(U(f ? x.f >= y.f : s ? x.i >= y.i : x.u >= y.u)); break;
            default: return false;
        }
    }
    (void)type;
    return true;
}

void foldConstruct(const Type& type, const std::vector<const Expr*>& args, Value& out) {
    if (type.array || type.basic == Basic::Struct) {
        for (const Expr* a : args) out.insert(out.end(), a->value.begin(), a->value.end());
        return;
    }
    const size_t want = static_cast<size_t>(type.cols) * type.rows;
    if (args.size() == 1 && args[0]->type.isMatrix() && type.isMatrix()) {
        const Type& from = args[0]->type;
        for (int c = 0; c < type.cols; ++c)
            for (int r = 0; r < type.rows; ++r)
                out.push_back(c < from.cols && r < from.rows ? args[0]->value[static_cast<size_t>(c * from.rows + r)] : F(c == r ? 1.0f : 0.0f));
        return;
    }
    if (args.size() == 1 && args[0]->type.isScalar()) {
        const Scalar v = convert(args[0]->value[0], args[0]->type.basic, type.basic);
        for (int c = 0; c < type.cols; ++c)
            for (int r = 0; r < type.rows; ++r) out.push_back(!type.isMatrix() || c == r ? v : F(0.0f));
        return;
    }
    for (const Expr* a : args)
        for (const Scalar v : a->value)
            if (out.size() < want) out.push_back(convert(v, a->type.basic, type.basic));
}

bool foldBuiltin(Fn fn, const Type& type, const std::vector<const Expr*>& args, Value& out) {
    const Value none, &a = args[0]->value, &b = args.size() > 1 ? args[1]->value : none, &c = args.size() > 2 ? args[2]->value : none;
    const Basic basic = args[0]->type.basic;
    const auto at = [](const Value& v, size_t i) { return v[v.size() == 1 ? 0 : i]; };
    const auto dot = [](const Value& x, const Value& y) { float s = 0; for (size_t i = 0; i < x.size(); ++i) s += x[i].f * y[i].f; return s; };
    const size_t n = static_cast<size_t>(type.cols) * type.rows;
    const auto each = [&](auto f) { for (size_t i = 0; i < n; ++i) out.push_back(f(i)); return true; };
    const auto map = [&](auto f) { return each([&](size_t i) { return F(static_cast<float>(f(a[i].f))); }); };
    constexpr float kPi = std::numbers::pi_v<float>;
    const auto test = [&](auto f) {
        return each([&](size_t i) { return U(basic == Basic::Float ? f(a[i].f, b[i].f) : basic == Basic::Int ? f(a[i].i, b[i].i) : f(a[i].u, b[i].u)); });
    };
    const auto below = [&](Scalar x, Scalar y) { return basic == Basic::Float ? x.f < y.f : basic == Basic::Int ? x.i < y.i : x.u < y.u; };
    const auto lesser = [&](Scalar x, Scalar y) { return below(y, x) ? y : x; };
    const auto greater = [&](Scalar x, Scalar y) { return below(x, y) ? y : x; };
    switch (fn) {
        case Fn::Radians: return map([](float x) { return x * (kPi / 180.0f); });
        case Fn::Degrees: return map([](float x) { return x * (180.0f / kPi); });
        case Fn::Sin: return map([](float x) { return std::sin(x); });
        case Fn::Cos: return map([](float x) { return std::cos(x); });
        case Fn::Tan: return map([](float x) { return std::tan(x); });
        case Fn::Asin: return map([](float x) { return std::asin(x); });
        case Fn::Acos: return map([](float x) { return std::acos(x); });
        case Fn::Atan: return map([](float x) { return std::atan(x); });
        case Fn::Sinh: return map([](float x) { return std::sinh(x); });
        case Fn::Cosh: return map([](float x) { return std::cosh(x); });
        case Fn::Tanh: return map([](float x) { return std::tanh(x); });
        case Fn::Asinh: return map([](float x) { return std::asinh(x); });
        case Fn::Acosh: return map([](float x) { return std::acosh(x); });
        case Fn::Atanh: return map([](float x) { return std::atanh(x); });
        case Fn::Exp: return map([](float x) { return std::exp(x); });
        case Fn::Log: return map([](float x) { return std::log(x); });
        case Fn::Exp2: return map([](float x) { return std::exp2(x); });
        case Fn::Log2: return map([](float x) { return std::log2(x); });
        case Fn::Sqrt: return map([](float x) { return std::sqrt(x); });
        case Fn::InverseSqrt: return map([](float x) { return 1.0f / std::sqrt(x); });
        case Fn::Floor: return map([](float x) { return std::floor(x); });
        case Fn::Ceil: return map([](float x) { return std::ceil(x); });
        case Fn::Fract: return map(fractional);
        case Fn::Trunc: return map([](float x) { return std::trunc(x); });
        case Fn::Round: return map([](float x) { return std::round(x); });
        case Fn::RoundEven: return map(roundEven);
        case Fn::Atan2: return each([&](size_t i) { return F(std::atan2(a[i].f, b[i].f)); });
        case Fn::Pow: return each([&](size_t i) { return F(std::pow(a[i].f, b[i].f)); });
        case Fn::Mod: return each([&](size_t i) { const float x = a[i].f, y = at(b, i).f; return F(x - y * std::floor(x / y)); });
        case Fn::Abs: return each([&](size_t i) { return basic == Basic::Float ? F(std::fabs(a[i].f)) : a[i].i < 0 ? U(0u - a[i].u) : a[i]; });
        case Fn::Sign: return each([&](size_t i) { return basic == Basic::Float ? F(static_cast<float>((a[i].f > 0) - (a[i].f < 0))) : I((a[i].i > 0) - (a[i].i < 0)); });
        case Fn::Min: return each([&](size_t i) { return lesser(a[i], at(b, i)); });
        case Fn::Max: return each([&](size_t i) { return greater(a[i], at(b, i)); });
        case Fn::Clamp: return each([&](size_t i) { return lesser(greater(a[i], at(b, i)), at(c, i)); });
        case Fn::Mix: return each([&](size_t i) { const float t = at(c, i).f; return F(a[i].f * (1.0f - t) + b[i].f * t); });
        case Fn::MixBool: return each([&](size_t i) { return c[i].u ? b[i] : a[i]; });
        case Fn::Step: return each([&](size_t i) { return F(b[i].f < at(a, i).f ? 0.0f : 1.0f); });
        case Fn::SmoothStep: return each([&](size_t i) {
            const float t = std::clamp((c[i].f - at(a, i).f) / (at(b, i).f - at(a, i).f), 0.0f, 1.0f);
            return F(t * t * (3.0f - 2.0f * t));
        });
        case Fn::IsNan: return each([&](size_t i) { return U(std::isnan(a[i].f)); });
        case Fn::IsInf: return each([&](size_t i) { return U(std::isinf(a[i].f)); });
        case Fn::FloatBitsToInt: case Fn::FloatBitsToUint: case Fn::IntBitsToFloat: case Fn::UintBitsToFloat: out = a; return true;
        case Fn::PackSnorm2x16:
        case Fn::PackUnorm2x16: {
            uint32_t bits = 0;
            for (size_t i = 0; i < 2; ++i) {
                const bool s = fn == Fn::PackSnorm2x16;
                const float v = std::round(std::clamp(a[i].f, s ? -1.0f : 0.0f, 1.0f) * (s ? 32767.0f : 65535.0f));
                bits |= (static_cast<uint32_t>(static_cast<int32_t>(v)) & 0xFFFFu) << (16 * i);
            }
            out.push_back(U(bits));
            return true;
        }
        case Fn::PackHalf2x16: out.push_back(U(toHalf(a[0].f) | toHalf(a[1].f) << 16)); return true;
        case Fn::UnpackSnorm2x16: return each([&](size_t i) { return F(std::clamp(static_cast<float>(static_cast<int16_t>(a[0].u >> (16 * i))) / 32767.0f, -1.0f, 1.0f)); });
        case Fn::UnpackUnorm2x16: return each([&](size_t i) { return F(static_cast<float>((a[0].u >> (16 * i)) & 0xFFFFu) / 65535.0f); });
        case Fn::UnpackHalf2x16: return each([&](size_t i) { return F(fromHalf((a[0].u >> (16 * i)) & 0xFFFFu)); });
        case Fn::Length: out.push_back(F(std::sqrt(dot(a, a)))); return true;
        case Fn::Distance: {
            float s = 0;
            for (size_t i = 0; i < a.size(); ++i) s += (a[i].f - b[i].f) * (a[i].f - b[i].f);
            out.push_back(F(std::sqrt(s)));
            return true;
        }
        case Fn::Dot: out.push_back(F(dot(a, b))); return true;
        case Fn::Cross:
            for (size_t i = 0; i < 3; ++i) { const size_t j = (i + 1) % 3, k = (i + 2) % 3; out.push_back(F(a[j].f * b[k].f - a[k].f * b[j].f)); }
            return true;
        case Fn::Normalize: { const float l = std::sqrt(dot(a, a)); return map([l](float x) { return x / l; }); }
        case Fn::FaceForward: { const bool keep = dot(c, b) < 0.0f; return map([keep](float x) { return keep ? x : -x; }); }
        case Fn::Reflect: { const float d = 2.0f * dot(b, a); return each([&](size_t i) { return F(a[i].f - d * b[i].f); }); }
        case Fn::Refract: {
            const float eta = c[0].f, d = dot(b, a), k = 1.0f - eta * eta * (1.0f - d * d);
            return each([&](size_t i) { return F(k < 0.0f ? 0.0f : eta * a[i].f - (eta * d + std::sqrt(k)) * b[i].f); });
        }
        case Fn::MatrixCompMult: return each([&](size_t i) { return F(a[i].f * b[i].f); });
        case Fn::OuterProduct: return each([&](size_t i) { return F(a[i % type.rows].f * b[i / type.rows].f); });
        case Fn::Transpose: return each([&](size_t i) { return a[(i % type.rows) * type.cols + i / type.rows]; });
        case Fn::Determinant: out.push_back(F(determinant(a, args[0]->type.cols))); return true;
        case Fn::Inverse: {
            // By cofactors: element (row r, column c) is from what is left without row c and column r.
            const int n = type.cols;
            const float d = determinant(a, n);
            for (int c = 0; c < n; ++c)
                for (int r = 0; r < n; ++r) {
                    Value rest;
                    for (int k = 0; k < n * n; ++k)
                        if (k / n != r && k % n != c) rest.push_back(a[static_cast<size_t>(k)]);
                    const float m = n == 2 ? rest[0].f : determinant(rest, n - 1);
                    out.push_back(F(((r + c) % 2 ? -m : m) / d));
                }
            return true;
        }
        case Fn::LessThan: return test([](auto x, auto y) { return x < y; });
        case Fn::LessThanEqual: return test([](auto x, auto y) { return x <= y; });
        case Fn::GreaterThan: return test([](auto x, auto y) { return x > y; });
        case Fn::GreaterThanEqual: return test([](auto x, auto y) { return x >= y; });
        case Fn::Equal: return test([](auto x, auto y) { return x == y; });
        case Fn::NotEqual: return test([](auto x, auto y) { return x != y; });
        case Fn::Any: { uint32_t r = 0; for (const Scalar s : a) r |= s.u != 0; out.push_back(U(r)); return true; }
        case Fn::All: { uint32_t r = 1; for (const Scalar s : a) r &= s.u != 0; out.push_back(U(r)); return true; }
        case Fn::NotVec: return each([&](size_t i) { return U(!a[i].u); });
        case Fn::DFdx: case Fn::DFdy: case Fn::Fwidth: return each([](size_t) { return F(0.0f); });
        default: return false;  // modf writes, a texture is read
    }
}

} // namespace bro::webgl::essl
