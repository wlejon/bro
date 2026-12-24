// The values of constant expressions: conversions, operators, and taking values
// apart and putting them together. The functions are in wgsl_fold_builtin.cpp.

#include "webgpu/wgsl/wgsl_fold.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>

namespace bro::webgpu::wgsl {

namespace {

Scalar I(int64_t v) { Scalar s; s.i = v; return s; }
Scalar F(double v) { Scalar s; s.f = v; return s; }

int64_t wrap(TypeKind type, uint64_t v) {
    if (type == TypeKind::I32) return static_cast<int32_t>(static_cast<uint32_t>(v));
    if (type == TypeKind::U32) return static_cast<uint32_t>(v);
    return static_cast<int64_t>(v);
}

bool overflow(Why& why) {
    why = "the value overflows abstract-int";
    return false;
}

const char* kindName(TypeKind k) {
    switch (k) {
        case TypeKind::Bool: return "bool";
        case TypeKind::I32: return "i32";
        case TypeKind::U32: return "u32";
        case TypeKind::F32: return "f32";
        case TypeKind::F16: return "f16";
        case TypeKind::AbstractInt: return "abstract-int";
        default: return "abstract-float";
    }
}
bool isFloatKind(TypeKind k) { return k == TypeKind::AbstractFloat || k == TypeKind::F32 || k == TypeKind::F16; }

bool divide(TypeKind type, bool remainder, int64_t a, int64_t b, int64_t& out, Why& why) {
    if (!b) {
        why = remainder ? "the remainder of a division by zero" : "a division by zero";
        return false;
    }
    if (b == -1) {
        const int64_t least = type == TypeKind::I32 ? std::numeric_limits<int32_t>::min() : std::numeric_limits<int64_t>::min();
        if (a == least) {
            why = std::string("the quotient does not fit ") + kindName(type);
            return false;
        }
        out = remainder ? 0 : -a;
        return true;
    }
    out = remainder ? a % b : a / b;
    return true;
}

bool shift(TypeKind type, bool left, int64_t a, int64_t by, int64_t& out, Why& why) {
    const int bits = type == TypeKind::AbstractInt ? 64 : 32;
    if (by < 0 || by >= bits) {
        why = "a shift by " + std::to_string(by) + " bits, of " + std::to_string(bits);
        return false;
    }
    const int n = static_cast<int>(by);
    if (!left) {
        out = type == TypeKind::U32 ? static_cast<int64_t>(static_cast<uint64_t>(a) >> n) : a >> n;
        return true;
    }
    out = wrap(type, static_cast<uint64_t>(a) << n);
    if ((type == TypeKind::U32 ? static_cast<int64_t>(static_cast<uint64_t>(out) >> n) : out >> n) != a) {
        why = "the shift loses bits of the value";
        return false;
    }
    return true;
}

template <class T>
bool compare(Op op, T a, T b) {
    switch (op) {
        case Op::Eq: return a == b;
        case Op::Ne: return a != b;
        case Op::Lt: return a < b;
        case Op::Gt: return a > b;
        case Op::Le: return a <= b;
        default: return a >= b;
    }
}

bool scalarBinary(Op op, TypeKind type, Scalar a, Scalar b, Value& out, Why& why) {
    const bool f = isFloatKind(type);
    if (op >= Op::Eq && op <= Op::Ge) {
        out.push_back(I(f ? compare(op, a.f, b.f) : compare(op, a.i, b.i)));
        return true;
    }
    if (f) {
        const double v = op == Op::Add ? a.f + b.f : op == Op::Sub ? a.f - b.f : op == Op::Mul ? a.f * b.f : op == Op::Div ? a.f / b.f : std::fmod(a.f, b.f);
        return push(out, type, v, why);
    }
    int64_t v = 0;
    bool ok = true;
    switch (op) {
        case Op::Add: ok = addInt(type, a.i, b.i, v, why); break;
        case Op::Sub: ok = subInt(type, a.i, b.i, v, why); break;
        case Op::Mul: ok = mulInt(type, a.i, b.i, v, why); break;
        case Op::Div: ok = divide(type, false, a.i, b.i, v, why); break;
        case Op::Mod: ok = divide(type, true, a.i, b.i, v, why); break;
        case Op::Shl: ok = shift(type, true, a.i, b.i, v, why); break;
        case Op::Shr: ok = shift(type, false, a.i, b.i, v, why); break;
        case Op::And: case Op::LogAnd: v = a.i & b.i; break;
        case Op::Or: case Op::LogOr: v = a.i | b.i; break;
        case Op::Xor: v = a.i ^ b.i; break;
        default: ok = false; break;
    }
    if (ok) out.push_back(I(v));
    return ok;
}

bool foldBinary(const Expr& e, const Value& a, const Value& b, Value& out, Why& why) {
    const Type* ta = e.args[0]->type;
    const Type* tb = e.args[1]->type;
    const TypeKind kind = ta->scalar->kind;
    if (e.op == Op::Mul && (ta->isMatrix() || tb->isMatrix()) && !ta->isScalar() && !tb->isScalar()) {
        // Linear algebra: a's rows by b's columns, a vector being either.
        const bool row = !ta->isMatrix();
        const size_t inner = row ? ta->rows : ta->cols, rows = row ? 1 : ta->rows, cols = tb->isMatrix() ? tb->cols : 1;
        for (size_t c = 0; c < cols; ++c)
            for (size_t r = 0; r < rows; ++r) {
                double sum = 0;
                for (size_t k = 0; k < inner; ++k) sum += a[row ? k : k * rows + r].f * b[c * inner + k].f;
                if (!push(out, kind, sum, why)) return false;
            }
        return true;
    }
    const size_t n = std::max(a.size(), b.size());
    for (size_t i = 0; i < n; ++i)
        if (!scalarBinary(e.op, kind, a[a.size() == 1 ? 0 : i], b[b.size() == 1 ? 0 : i], out, why)) return false;
    return true;
}

bool foldUnary(const Expr& e, const Value& a, Value& out, Why& why) {
    const TypeKind kind = e.type->scalar->kind;
    for (const Scalar v : a) {
        if (e.op == Op::Not) {
            out.push_back(I(!v.i));
        } else if (e.op == Op::BitNot) {
            out.push_back(I(wrap(kind, ~static_cast<uint64_t>(v.i))));
        } else if (isFloatKind(kind)) {
            out.push_back(F(-v.f));
        } else {
            int64_t r = 0;
            if (!subInt(kind, 0, v.i, r, why)) return false;
            out.push_back(I(r));
        }
    }
    return true;
}

bool foldBitcast(const Expr& e, const Value& a, Value& out, Why& why) {
    std::vector<uint32_t> halves;
    const TypeKind from = e.args[0]->type->scalar->kind, to = e.type->scalar->kind;
    for (const Scalar v : a) {
        if (from == TypeKind::F16) {
            halves.push_back(halfBits(v.f));
            continue;
        }
        const uint32_t bits = from == TypeKind::F32 ? std::bit_cast<uint32_t>(static_cast<float>(v.f)) : static_cast<uint32_t>(v.i);
        halves.push_back(bits & 0xFFFF);
        halves.push_back(bits >> 16);
    }
    for (size_t i = 0; i < halves.size(); i += to == TypeKind::F16 ? 1 : 2) {
        if (to == TypeKind::F16) {
            if (!push(out, to, fromHalfBits(halves[i]), why)) return false;
            continue;
        }
        const uint32_t bits = halves[i] | halves[i + 1] << 16;
        if (to == TypeKind::F32) {
            if (!push(out, to, static_cast<double>(std::bit_cast<float>(bits)), why)) return false;
        } else {
            out.push_back(I(wrap(to, bits)));
        }
    }
    return true;
}

bool convertLeaves(const Type* from, const Type* to, const Value& v, size_t& at, Value& out, Why& why) {
    if (from->isArray()) {
        for (uint32_t i = 0; i < from->count; ++i)
            if (!convertLeaves(from->element, to->element, v, at, out, why)) return false;
        return true;
    }
    if (from->isStruct()) {
        for (size_t i = 0; i < from->def->members.size(); ++i)
            if (!convertLeaves(from->def->members[i].type, to->def->members[i].type, v, at, out, why)) return false;
        return true;
    }
    for (uint64_t n = componentCount(from); n; --n) {
        Scalar s;
        if (!convertScalar(v[at++], from->scalar->kind, to->scalar->kind, true, s, why)) return false;
        out.push_back(s);
    }
    return true;
}

} // namespace

double quantize(TypeKind type, double v) {
    if (type == TypeKind::F32) {
        // A cast of what is beyond a float's range is undefined.
        constexpr double kHalfway = 340282356779733661637539395458142568448.0;
        if (std::fabs(v) >= kHalfway) return std::copysign(std::numeric_limits<double>::infinity(), v);
        return static_cast<double>(static_cast<float>(v));
    }
    if (type != TypeKind::F16 || v == 0 || !std::isfinite(v)) return v;
    if (std::fabs(v) >= 65520.0) return std::copysign(std::numeric_limits<double>::infinity(), v);
    const int e = std::max(std::ilogb(v), -14);
    return std::ldexp(std::nearbyint(std::ldexp(v, 10 - e)), e - 10);
}

uint32_t halfBits(double v) {
    v = quantize(TypeKind::F16, v);
    const uint32_t sign = std::signbit(v) ? 0x8000u : 0u;
    const double m = std::fabs(v);
    if (std::isnan(v)) return 0x7E00u;
    if (std::isinf(v)) return sign | 0x7C00u;
    if (m < std::ldexp(1.0, -14)) return sign | static_cast<uint32_t>(std::ldexp(m, 24));
    const int e = std::ilogb(m);
    return sign | static_cast<uint32_t>(e + 15) << 10 | static_cast<uint32_t>(std::ldexp(m, 10 - e) - 1024.0);
}

double fromHalfBits(uint32_t bits) {
    const double sign = bits & 0x8000u ? -1.0 : 1.0;
    const int e = static_cast<int>(bits >> 10 & 31);
    const double m = static_cast<double>(bits & 1023u);
    if (e == 31) return m != 0 ? std::numeric_limits<double>::quiet_NaN() : sign * std::numeric_limits<double>::infinity();
    return e ? sign * std::ldexp(1024.0 + m, e - 25) : sign * std::ldexp(m, -24);
}

bool push(Value& out, TypeKind type, double v, Why& why) {
    v = quantize(type, v);
    if (!std::isfinite(v)) {
        why = std::isnan(v) ? "the value is not a number" : std::string("the value does not fit ") + kindName(type);
        return false;
    }
    out.push_back(F(v));
    return true;
}

bool addInt(TypeKind type, int64_t a, int64_t b, int64_t& out, Why& why) {
    out = wrap(type, static_cast<uint64_t>(a) + static_cast<uint64_t>(b));
    return type != TypeKind::AbstractInt || !(((a ^ out) & (b ^ out)) < 0) || overflow(why);
}
bool subInt(TypeKind type, int64_t a, int64_t b, int64_t& out, Why& why) {
    out = wrap(type, static_cast<uint64_t>(a) - static_cast<uint64_t>(b));
    return type != TypeKind::AbstractInt || !(((a ^ b) & (a ^ out)) < 0) || overflow(why);
}
bool mulInt(TypeKind type, int64_t a, int64_t b, int64_t& out, Why& why) {
    out = wrap(type, static_cast<uint64_t>(a) * static_cast<uint64_t>(b));
    if (type != TypeKind::AbstractInt || !a || !b) return true;
    constexpr int64_t kLeast = std::numeric_limits<int64_t>::min();
    if ((a == -1 && b == kLeast) || (b == -1 && a == kLeast)) return overflow(why);
    if (a == -1 || b == -1) return true;
    return out / b == a || overflow(why);
}

bool convertScalar(Scalar v, TypeKind from, TypeKind to, bool implicit, Scalar& out, Why& why) {
    out = v;
    if (from == to) return true;
    const bool fromFloat = isFloatKind(from);
    if (to == TypeKind::Bool) {
        out.i = fromFloat ? v.f != 0 : v.i != 0;
        return true;
    }
    if (isFloatKind(to)) {
        out.f = quantize(to, fromFloat ? v.f : static_cast<double>(v.i));
        if (std::isfinite(out.f)) return true;
        why = std::string("the value does not fit ") + kindName(to);
        return false;
    }
    const double least = to == TypeKind::U32 ? 0.0 : to == TypeKind::I32 ? -2147483648.0 : -9223372036854775808.0;
    const double most = to == TypeKind::U32 ? 4294967295.0 : to == TypeKind::I32 ? 2147483647.0 : 9223372036854774784.0;
    if (fromFloat) {
        // As far as both types go: the last float below 2^31 or 2^32.
        const double last = from == TypeKind::AbstractFloat ? most : to == TypeKind::U32 ? 4294967040.0 : 2147483520.0;
        out.i = static_cast<int64_t>(std::clamp(std::trunc(v.f), least, last));
        return true;
    }
    if (from == TypeKind::AbstractInt || implicit) {
        const double d = static_cast<double>(v.i);
        if (d < least || d > most) {
            why = "the value " + std::to_string(v.i) + " does not fit " + kindName(to);
            return false;
        }
        return true;
    }
    out.i = wrap(to, static_cast<uint64_t>(v.i));
    return true;
}

bool convertValue(const Type* from, const Type* to, const Value& v, Value& out, Why& why) {
    out.clear();
    out.reserve(v.size());
    size_t at = 0;
    return convertLeaves(from, to, v, at, out, why);
}

bool fold(const Expr& e, const Operands& args, Value& out, Why& why) {
    out.clear();
    const Value& a = *args[0];
    switch (e.kind) {
        case Expr::Kind::Unary: return foldUnary(e, a, out, why);
        case Expr::Kind::Binary: return foldBinary(e, a, *args[1], out, why);
        case Expr::Kind::Builtin: return foldBuiltin(e, args, out, why);
        case Expr::Kind::Bitcast: return foldBitcast(e, a, out, why);
        case Expr::Kind::Splat:
            out.assign(static_cast<size_t>(e.type->width()), a[0]);
            return true;
        case Expr::Kind::Construct:
            for (const Value* v : args) out.insert(out.end(), v->begin(), v->end());
            return true;
        case Expr::Kind::Convert:
            for (const Scalar v : a) {
                Scalar s;
                if (!convertScalar(v, e.args[0]->type->scalar->kind, e.type->scalar->kind, false, s, why)) return false;
                out.push_back(s);
            }
            return true;
        case Expr::Kind::Swizzle:
            for (int i = 0; i < e.type->width(); ++i) out.push_back(a[e.swizzle[i]]);
            return true;
        case Expr::Kind::Member: {
            size_t from = 0;
            for (int i = 0; i < e.member; ++i) from += static_cast<size_t>(componentCount(e.args[0]->type->def->members[static_cast<size_t>(i)].type));
            out.assign(a.begin() + static_cast<std::ptrdiff_t>(from), a.begin() + static_cast<std::ptrdiff_t>(from + componentCount(e.type)));
            return true;
        }
        case Expr::Kind::Index: {
            const size_t each = static_cast<size_t>(componentCount(e.type)), count = a.size() / each;
            const int64_t i = (*args[1])[0].i;
            if (i < 0 || static_cast<uint64_t>(i) >= count) {
                why = "the index " + std::to_string(i) + " is not within the " + std::to_string(count) + " elements";
                return false;
            }
            out.assign(a.begin() + static_cast<std::ptrdiff_t>(static_cast<size_t>(i) * each), a.begin() + static_cast<std::ptrdiff_t>((static_cast<size_t>(i) + 1) * each));
            return true;
        }
        default:
            why = "the expression has no constant value";
            return false;
    }
}

namespace {
void zero(const Type* t, Value& out) {
    if (t->isArray()) {
        for (uint32_t i = 0; i < t->count; ++i) zero(t->element, out);
    } else if (t->isStruct()) {
        for (const StructMember& m : t->def->members) zero(m.type, out);
    } else {
        const bool f = isFloatKind(t->scalar->kind);
        for (uint64_t n = componentCount(t); n; --n) out.push_back(f ? F(0) : I(0));
    }
}
} // namespace

Value zeroValue(const Type* t) {
    Value out;
    out.reserve(static_cast<size_t>(componentCount(t)));
    zero(t, out);
    return out;
}

} // namespace bro::webgpu::wgsl
