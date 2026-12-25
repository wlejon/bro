// The functions of single values: arithmetic, rounding, trigonometry, chance, and
// the ones that ask what a value is.

#include "office/calc.h"

#include <algorithm>
#include <numbers>
#include <random>

namespace bro::office {

namespace {

using Args = std::span<Operand>;

double roundTo(double v, double places, int how) {  // -1 down, 0 nearest, 1 up
    const double p = std::clamp(std::trunc(places), -300.0, 300.0);
    const double unit = std::pow(10.0, std::fabs(p));
    const double x = p >= 0 ? std::fabs(v) * unit : std::fabs(v) / unit;
    if (!std::isfinite(x) || x >= 9e15) return v;
    // 1.005*100 is 100.49999999999999: what a person sees decides, not the last bit.
    const double slack = x * 4e-16 + 1e-300;
    double r = how == 0 ? std::floor(x + 0.5 + slack) : how < 0 ? std::floor(x + slack) : std::ceil(x - slack);
    r = p >= 0 ? r / unit : r * unit;
    return v < 0 ? -r : r;
}

std::mt19937_64& dice() {
    thread_local std::mt19937_64 engine{std::random_device{}()};
    return engine;
}

double toEven(double v, bool odd) {
    double m = std::ceil(std::fabs(v));
    if ((std::fmod(m, 2) != 0) != odd) m += 1;
    return v < 0 ? -m : m;
}

Operand ceilFloor(double v, double unit, bool up) {
    if (unit == 0) return 0.0;
    const double q = v / unit;
    const double whole = std::round(q);
    if (std::fabs(q - whole) < 1e-12 * std::max(1.0, std::fabs(q))) return whole * unit;
    return (up ? std::ceil(q) : std::floor(q)) * unit;
}

double combinations(double n, double k) {
    double v = 1;
    for (double i = 1; i <= k && std::isfinite(v); ++i) v = v * (n - k + i) / i;
    return std::round(v);
}

// NaN and infinity become #NUM! on their way out (Scalar::number).
double x(Args a) { return numArg(a, 0); }
const Scalar& v(Args a) { return a[0].one; }
Operand yes(bool b) { return Scalar::boolean(b); }

const FunctionEntry kScalar[] = {
    {"ABS", {"n", 1, 1, false}, [](Calc&, Args a) -> Operand { return std::fabs(x(a)); }},
    {"INT", {"n", 1, 1, false}, [](Calc&, Args a) -> Operand { return std::floor(x(a)); }},
    {"SIGN", {"n", 1, 1, false}, [](Calc&, Args a) -> Operand { return x(a) > 0 ? 1.0 : x(a) < 0 ? -1.0 : 0.0; }},
    {"SQRT", {"n", 1, 1, false}, [](Calc&, Args a) -> Operand { return std::sqrt(x(a)); }},
    {"EXP", {"n", 1, 1, false}, [](Calc&, Args a) -> Operand { return std::exp(x(a)); }},
    {"LN", {"n", 1, 1, false}, [](Calc&, Args a) -> Operand { return std::log(x(a)); }},
    {"LOG10", {"n", 1, 1, false}, [](Calc&, Args a) -> Operand { return std::log10(x(a)); }},
    {"SIN", {"n", 1, 1, false}, [](Calc&, Args a) -> Operand { return std::sin(x(a)); }},
    {"COS", {"n", 1, 1, false}, [](Calc&, Args a) -> Operand { return std::cos(x(a)); }},
    {"TAN", {"n", 1, 1, false}, [](Calc&, Args a) -> Operand { return std::tan(x(a)); }},
    {"ASIN", {"n", 1, 1, false}, [](Calc&, Args a) -> Operand { return std::asin(x(a)); }},
    {"ACOS", {"n", 1, 1, false}, [](Calc&, Args a) -> Operand { return std::acos(x(a)); }},
    {"ATAN", {"n", 1, 1, false}, [](Calc&, Args a) -> Operand { return std::atan(x(a)); }},
    {"SINH", {"n", 1, 1, false}, [](Calc&, Args a) -> Operand { return std::sinh(x(a)); }},
    {"COSH", {"n", 1, 1, false}, [](Calc&, Args a) -> Operand { return std::cosh(x(a)); }},
    {"TANH", {"n", 1, 1, false}, [](Calc&, Args a) -> Operand { return std::tanh(x(a)); }},
    {"RADIANS", {"n", 1, 1, false}, [](Calc&, Args a) -> Operand { return x(a) * std::numbers::pi / 180; }},
    {"DEGREES", {"n", 1, 1, false}, [](Calc&, Args a) -> Operand { return x(a) * 180 / std::numbers::pi; }},
    {"EVEN", {"n", 1, 1, false}, [](Calc&, Args a) -> Operand { return toEven(x(a), false); }},
    {"ODD", {"n", 1, 1, false}, [](Calc&, Args a) -> Operand { return toEven(x(a), true); }},
    {"FACT", {"n", 1, 1, false}, [](Calc&, Args a) -> Operand {
         if (x(a) < 0) return CellError::Num;
         return std::round(std::tgamma(std::floor(x(a)) + 1));
     }},
    {"ATAN2", {"nn", 2, 2, false}, [](Calc&, Args a) -> Operand {  // (x, y), unlike everywhere else
         if (x(a) == 0 && numArg(a, 1) == 0) return CellError::Div0;
         return std::atan2(numArg(a, 1), x(a));
     }},
    {"PI", {"", 0, 0, false}, [](Calc&, Args) -> Operand { return std::numbers::pi; }},
    {"LOG", {"nn", 1, 2, false}, [](Calc&, Args a) -> Operand {
         const double base = numArg(a, 1, 10);
         if (x(a) <= 0 || base <= 0) return CellError::Num;
         if (base == 1) return CellError::Div0;
         return base == 10 ? std::log10(x(a)) : std::log(x(a)) / std::log(base);
     }},
    {"POWER", {"nn", 2, 2, false}, [](Calc&, Args a) -> Operand {
         if (x(a) == 0 && numArg(a, 1) <= 0) return numArg(a, 1) == 0 ? CellError::Num : CellError::Div0;
         return std::pow(x(a), numArg(a, 1));
     }},
    {"MOD", {"nn", 2, 2, false}, [](Calc&, Args a) -> Operand {
         const double d = numArg(a, 1);
         if (d == 0) return CellError::Div0;
         const double r = std::fmod(x(a), d);
         return r != 0 && (r < 0) != (d < 0) ? r + d : r;
     }},
    {"QUOTIENT", {"nn", 2, 2, false}, [](Calc&, Args a) -> Operand {
         if (numArg(a, 1) == 0) return CellError::Div0;
         return std::trunc(x(a) / numArg(a, 1));
     }},
    {"ROUND", {"nn", 1, 2, false}, [](Calc&, Args a) -> Operand { return roundTo(x(a), numArg(a, 1), 0); }},
    {"ROUNDUP", {"nn", 1, 2, false}, [](Calc&, Args a) -> Operand { return roundTo(x(a), numArg(a, 1), 1); }},
    {"ROUNDDOWN", {"nn", 1, 2, false}, [](Calc&, Args a) -> Operand { return roundTo(x(a), numArg(a, 1), -1); }},
    {"TRUNC", {"nn", 1, 2, false}, [](Calc&, Args a) -> Operand { return roundTo(x(a), numArg(a, 1), -1); }},
    {"MROUND", {"nn", 2, 2, false}, [](Calc&, Args a) -> Operand {
         const double unit = numArg(a, 1);
         if (unit == 0) return 0.0;
         if (x(a) * unit < 0) return CellError::Num;
         return roundTo(x(a) / unit, 0, 0) * unit;
     }},
    {"CEILING", {"nn", 1, 2, false}, [](Calc&, Args a) -> Operand {
         const double unit = numArg(a, 1, 1);
         if (x(a) > 0 && unit < 0) return CellError::Num;
         return ceilFloor(x(a), unit, true);
     }},
    {"FLOOR", {"nn", 1, 2, false}, [](Calc&, Args a) -> Operand {
         const double unit = numArg(a, 1, 1);
         if (x(a) > 0 && unit < 0) return CellError::Num;
         if (unit == 0 && x(a) != 0) return CellError::Div0;
         return ceilFloor(x(a), unit, false);
     }},
    {"CEILING.MATH", {"nnn", 1, 3, false}, [](Calc&, Args a) -> Operand {
         return ceilFloor(x(a), std::fabs(numArg(a, 1, 1)), x(a) >= 0 || numArg(a, 2) == 0);
     }},
    {"FLOOR.MATH", {"nnn", 1, 3, false}, [](Calc&, Args a) -> Operand {
         return ceilFloor(x(a), std::fabs(numArg(a, 1, 1)), x(a) < 0 && numArg(a, 2) != 0);
     }},
    {"COMBIN", {"nn", 2, 2, false}, [](Calc&, Args a) -> Operand {
         const double n = std::trunc(x(a)), k = std::trunc(numArg(a, 1));
         if (n < 0 || k < 0 || k > n) return CellError::Num;
         return combinations(n, std::min(k, n - k));
     }},
    {"PERMUT", {"nn", 2, 2, false}, [](Calc&, Args a) -> Operand {
         const double n = std::trunc(x(a)), k = std::trunc(numArg(a, 1));
         if (n < 0 || k < 0 || k > n) return CellError::Num;
         double out = 1;
         for (double i = 0; i < k && std::isfinite(out); ++i) out *= n - i;
         return out;
     }},
    {"RAND", {"", 0, 0, false}, [](Calc&, Args) -> Operand { return std::uniform_real_distribution<double>(0, 1)(dice()); }},
    {"RANDBETWEEN", {"nn", 2, 2, false}, [](Calc&, Args a) -> Operand {
         const double lo = std::ceil(x(a)), hi = std::floor(numArg(a, 1));
         if (hi < lo || std::fabs(lo) > 9e15 || std::fabs(hi) > 9e15) return CellError::Num;
         std::uniform_int_distribution<int64_t> between(static_cast<int64_t>(lo), static_cast<int64_t>(hi));
         return static_cast<double>(between(dice()));
     }},

    {"NOT", {"b", 1, 1, false}, [](Calc&, Args a) -> Operand { return yes(x(a) == 0); }},
    {"TRUE", {"", 0, 0, false}, [](Calc&, Args) -> Operand { return yes(true); }},
    {"FALSE", {"", 0, 0, false}, [](Calc&, Args) -> Operand { return yes(false); }},

    {"ISBLANK", {"e", 1, 1, false}, [](Calc&, Args a) -> Operand { return yes(v(a).kind == CellKind::Empty); }},
    {"ISNUMBER", {"e", 1, 1, false}, [](Calc&, Args a) -> Operand { return yes(v(a).kind == CellKind::Number); }},
    {"ISTEXT", {"e", 1, 1, false}, [](Calc&, Args a) -> Operand { return yes(v(a).kind == CellKind::String); }},
    {"ISNONTEXT", {"e", 1, 1, false}, [](Calc&, Args a) -> Operand { return yes(v(a).kind != CellKind::String); }},
    {"ISLOGICAL", {"e", 1, 1, false}, [](Calc&, Args a) -> Operand { return yes(v(a).kind == CellKind::Bool); }},
    {"ISERROR", {"e", 1, 1, false}, [](Calc&, Args a) -> Operand { return yes(v(a).isError()); }},
    {"ISERR", {"e", 1, 1, false}, [](Calc&, Args a) -> Operand { return yes(v(a).isError() && v(a).why() != CellError::NA); }},
    {"ISNA", {"e", 1, 1, false}, [](Calc&, Args a) -> Operand { return yes(v(a).isError() && v(a).why() == CellError::NA); }},
    {"ISEVEN", {"n", 1, 1, false}, [](Calc&, Args a) -> Operand { return yes(std::fmod(std::trunc(x(a)), 2) == 0); }},
    {"ISODD", {"n", 1, 1, false}, [](Calc&, Args a) -> Operand { return yes(std::fmod(std::trunc(x(a)), 2) != 0); }},
    {"ISREF", {"r", 1, 1, false}, [](Calc&, Args a) -> Operand { return yes(a[0].kind == Operand::Kind::Refs); }},
    {"NA", {"", 0, 0, false}, [](Calc&, Args) -> Operand { return CellError::NA; }},
    {"N", {"e", 1, 1, false}, [](Calc&, Args a) -> Operand {
         if (v(a).isError()) return a[0];
         return v(a).kind == CellKind::Number || v(a).kind == CellKind::Bool ? v(a).num : 0.0;
     }},
    {"ERROR.TYPE", {"e", 1, 1, false}, [](Calc&, Args a) -> Operand {
         if (!v(a).isError()) return CellError::NA;
         return v(a).num + 1;
     }},
    {"TYPE", {"r", 1, 1, false}, [](Calc& c, Args a) -> Operand {
         if (a[0].kind == Operand::Kind::Many) return 64.0;
         switch (c.single(a[0]).kind) {
             case CellKind::String: return 2.0;
             case CellKind::Bool: return 4.0;
             case CellKind::Error: return 16.0;
             default: return 1.0;
         }
     }},
};

}  // namespace

std::span<const FunctionEntry> scalarFunctions() { return kScalar; }

}  // namespace bro::office
