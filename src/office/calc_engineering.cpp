// The engineering functions: number bases, bits, units, complex numbers, Bessel.

#include "office/calc.h"
#include "office/calc_special.h"
#include "util/from_chars.h"

#include <algorithm>
#include <charconv>
#include <complex>
#include <numbers>

namespace bro::office {

namespace {

using Args = std::span<Operand>;
using Complex = std::complex<double>;
constexpr CellError kNum = CellError::Num, kValue = CellError::Value;

// ---- bases ---------------------------------------------------------------------

// Ten digits of base 2, 8 or 16, the first bit of which is a sign.
bool fromBase(const Scalar& s, int base, double& out) {
    const std::string t = toText(s);
    if (t.size() > 10) return false;
    int64_t v = 0;
    if (!t.empty()) {
        const auto r = std::from_chars(t.data(), t.data() + t.size(), v, base);
        if (r.ec != std::errc{} || r.ptr != t.data() + t.size() || v < 0) return false;
    }
    const int64_t all = base == 2 ? 1 << 10 : base == 8 ? int64_t{1} << 30 : int64_t{1} << 40;
    out = static_cast<double>(v >= all / 2 ? v - all : v);
    return true;
}

Operand toBase(double value, int base, Args a, size_t digitsAt) {
    const double v = std::trunc(value);
    const int64_t all = base == 2 ? 1 << 10 : base == 8 ? int64_t{1} << 30 : int64_t{1} << 40;
    if (v < static_cast<double>(-all / 2) || v >= static_cast<double>(all / 2)) return kNum;
    const auto n = static_cast<int64_t>(v);
    char buf[48];
    const auto r = std::to_chars(buf, buf + sizeof buf, n < 0 ? n + all : n, base);
    std::string s(buf, r.ptr);
    for (char& c : s)
        if (c >= 'a') c = static_cast<char>(c - 32);
    if (given(a, digitsAt) && n >= 0) {
        const double want = std::trunc(numArg(a, digitsAt));
        if (want < static_cast<double>(s.size()) || want > 10) return kNum;
        s.insert(0, static_cast<size_t>(want) - s.size(), '0');
    }
    return Scalar::text(std::move(s));
}

template <int From, int To>
Operand rebase(Calc&, Args a) {
    double v = 0;
    if (From == 10) v = numArg(a, 0);
    else if (!fromBase(a[0].one, From, v)) return kNum;
    if (To == 10) return v;
    return toBase(v, To, a, 1);
}

// ---- bits ----------------------------------------------------------------------

constexpr double kBits = 281474976710656.0;  // 2^48

template <char Op>
Operand bits(Calc&, Args a) {
    const double x = numArg(a, 0), y = numArg(a, 1);
    if (x < 0 || y < 0 || x >= kBits || y >= kBits || x != std::floor(x) || y != std::floor(y)) return kNum;
    const auto p = static_cast<uint64_t>(x), q = static_cast<uint64_t>(y);
    return static_cast<double>(Op == '&' ? p & q : Op == '|' ? p | q : p ^ q);
}
template <int Sign>
Operand shift(Calc&, Args a) {
    const double x = numArg(a, 0), by = std::trunc(numArg(a, 1)) * Sign;
    if (x < 0 || x >= kBits || x != std::floor(x) || std::fabs(by) > 53) return kNum;
    const double v = std::floor(std::ldexp(x, static_cast<int>(by)));
    return v >= kBits ? Operand(kNum) : Operand(v);
}

// ---- units ---------------------------------------------------------------------

struct Unit {
    const char* name;
    char kind;
    double size;   // in the kind's own unit
    bool prefix;   // metric
};
constexpr double kInch = 0.0254, kPound = 453.59237, kGallon = 3.785411784e-3;
const Unit kUnits[] = {
    {"g", 'm', 1, true}, {"sg", 'm', 14593.902937206, false}, {"lbm", 'm', kPound, false}, {"u", 'm', 1.66053906660e-24, true},
    {"ozm", 'm', kPound / 16, false}, {"grain", 'm', kPound / 7000, false}, {"cwt", 'm', kPound * 100, false}, {"shweight", 'm', kPound * 100, false},
    {"uk_cwt", 'm', kPound * 112, false}, {"lcwt", 'm', kPound * 112, false}, {"stone", 'm', kPound * 14, false}, {"ton", 'm', kPound * 2000, false},
    {"uk_ton", 'm', kPound * 2240, false}, {"LTON", 'm', kPound * 2240, false}, {"brton", 'm', kPound * 2240, false},
    {"m", 'l', 1, true}, {"mi", 'l', kInch * 63360, false}, {"Nmi", 'l', 1852, false}, {"in", 'l', kInch, false}, {"ft", 'l', kInch * 12, false},
    {"yd", 'l', kInch * 36, false}, {"ang", 'l', 1e-10, true}, {"ell", 'l', kInch * 45, false}, {"ly", 'l', 9460730472580800.0, true},
    {"parsec", 'l', 3.0856775814913673e16, true}, {"pc", 'l', 3.0856775814913673e16, true}, {"Picapt", 'l', kInch / 72, false}, {"Pica", 'l', kInch / 72, false},
    {"pica", 'l', kInch / 6, false}, {"survey_mi", 'l', 6336000.0 / 3937, false},
    {"yr", 't', 31557600, false}, {"day", 't', 86400, false}, {"d", 't', 86400, false}, {"hr", 't', 3600, false}, {"mn", 't', 60, false}, {"min", 't', 60, false},
    {"sec", 't', 1, true}, {"s", 't', 1, true},
    {"Pa", 'p', 1, true}, {"p", 'p', 1, true}, {"atm", 'p', 101325, true}, {"at", 'p', 101325, true}, {"mmHg", 'p', 133.322, true}, {"psi", 'p', 6894.757293168362, false}, {"Torr", 'p', 101325.0 / 760, false},
    {"N", 'f', 1, true}, {"dyn", 'f', 1e-5, true}, {"dy", 'f', 1e-5, true}, {"lbf", 'f', 4.4482216152605, false}, {"pond", 'f', 9.80665e-3, true},
    {"J", 'e', 1, true}, {"e", 'e', 1e-7, true}, {"c", 'e', 4.184, true}, {"cal", 'e', 4.1868, true}, {"eV", 'e', 1.602176634e-19, true}, {"ev", 'e', 1.602176634e-19, true},
    {"HPh", 'e', 2684519.537696173, false}, {"hh", 'e', 2684519.537696173, false}, {"Wh", 'e', 3600, true}, {"wh", 'e', 3600, true}, {"flb", 'e', 1.3558179483314, false},
    {"BTU", 'e', 1055.05585262, false}, {"btu", 'e', 1055.05585262, false},
    {"HP", 'w', 745.69987158227, false}, {"h", 'w', 745.69987158227, false}, {"PS", 'w', 735.49875, false}, {"W", 'w', 1, true}, {"w", 'w', 1, true},
    {"T", 'b', 1, true}, {"ga", 'b', 1e-4, true},
    {"l", 'v', 1e-3, true}, {"L", 'v', 1e-3, true}, {"lt", 'v', 1e-3, true}, {"tsp", 'v', kGallon / 768, false}, {"tspm", 'v', 5e-6, false}, {"tbs", 'v', kGallon / 256, false},
    {"oz", 'v', kGallon / 128, false}, {"cup", 'v', kGallon / 16, false}, {"pt", 'v', kGallon / 8, false}, {"us_pt", 'v', kGallon / 8, false}, {"uk_pt", 'v', 5.6826125e-4, false},
    {"qt", 'v', kGallon / 4, false}, {"uk_qt", 'v', 1.1365225e-3, false}, {"gal", 'v', kGallon, false}, {"uk_gal", 'v', 4.54609e-3, false},
    {"ang3", 'v', 1e-30, false}, {"ang^3", 'v', 1e-30, false}, {"barrel", 'v', kGallon * 42, false}, {"bushel", 'v', 0.03523907016688, false},
    {"ft3", 'v', 0.028316846592, false}, {"ft^3", 'v', 0.028316846592, false}, {"in3", 'v', 1.6387064e-5, false}, {"in^3", 'v', 1.6387064e-5, false},
    {"m3", 'v', 1, false}, {"m^3", 'v', 1, false}, {"mi3", 'v', 4168181825.440579584, false}, {"mi^3", 'v', 4168181825.440579584, false},
    {"yd3", 'v', 0.764554857984, false}, {"yd^3", 'v', 0.764554857984, false}, {"Nmi3", 'v', 6352182208.0, false}, {"Nmi^3", 'v', 6352182208.0, false},
    {"GRT", 'v', 2.8316846592, false}, {"regton", 'v', 2.8316846592, false}, {"MTON", 'v', 1.13267386368, false},
    {"uk_acre", 'a', 4046.8564224, false}, {"us_acre", 'a', 4046.872609874252, false}, {"ar", 'a', 100, true}, {"ha", 'a', 10000, false},
    {"ft2", 'a', 0.09290304, false}, {"ft^2", 'a', 0.09290304, false}, {"in2", 'a', 6.4516e-4, false}, {"in^2", 'a', 6.4516e-4, false}, {"m2", 'a', 1, false}, {"m^2", 'a', 1, false},
    {"mi2", 'a', 2589988.110336, false}, {"mi^2", 'a', 2589988.110336, false}, {"yd2", 'a', 0.83612736, false}, {"yd^2", 'a', 0.83612736, false}, {"Morgen", 'a', 2500, false}, {"Nmi2", 'a', 3429904, false}, {"Nmi^2", 'a', 3429904, false},
    {"bit", 'i', 1, true}, {"byte", 'i', 8, true},
    {"m/s", 's', 1, true}, {"m/sec", 's', 1, true}, {"m/h", 's', 1.0 / 3600, true}, {"m/hr", 's', 1.0 / 3600, true}, {"mph", 's', 0.44704, false}, {"kn", 's', 1852.0 / 3600, false}, {"admkn", 's', 0.514773333333333, false},
};

const Unit* unitNamed(std::string_view name) {
    for (const Unit& u : kUnits)
        if (name == u.name) return &u;
    return nullptr;
}

bool unitOf(const std::string& name, char& kind, double& size) {
    if (const Unit* u = unitNamed(name)) {
        kind = u->kind;
        size = u->size;
        return true;
    }
    static constexpr struct {
        std::string_view text;
        double size;
    } kPrefixes[] = {{"da", 1e1}, {"Y", 1e24}, {"Z", 1e21}, {"E", 1e18}, {"P", 1e15}, {"T", 1e12}, {"G", 1e9}, {"M", 1e6}, {"k", 1e3}, {"h", 1e2},
                     {"e", 1e1}, {"d", 1e-1}, {"c", 1e-2}, {"m", 1e-3}, {"u", 1e-6}, {"n", 1e-9}, {"p", 1e-12}, {"f", 1e-15}, {"a", 1e-18}, {"z", 1e-21}, {"y", 1e-24}};
    static constexpr struct {
        std::string_view text;
        double size;
    } kBinary[] = {{"ki", 1024.0}, {"Mi", 1048576.0}, {"Gi", 1073741824.0}, {"Ti", 1099511627776.0}, {"Pi", 1125899906842624.0}, {"Ei", 1152921504606846976.0}};
    const std::string_view s = name;
    for (const auto& p : kBinary)
        if (s.starts_with(p.text))
            if (const Unit* u = unitNamed(s.substr(p.text.size())); u && u->kind == 'i') {
                kind = 'i';
                size = u->size * p.size;
                return true;
            }
    for (const auto& p : kPrefixes)
        if (s.starts_with(p.text))
            if (const Unit* u = unitNamed(s.substr(p.text.size())); u && u->prefix) {
                kind = u->kind;
                size = u->size * p.size;
                return true;
            }
    // km2 and dm^3: the prefix is of the length.
    int power = 0;
    std::string_view length = s;
    for (const int n : {2, 3}) {
        const std::string plain = std::to_string(n), hat = "^" + plain;
        if (s.ends_with(hat)) length = s.substr(0, s.size() - 2), power = n;
        else if (s.ends_with(plain)) length = s.substr(0, s.size() - 1), power = n;
        if (power) break;
    }
    if (!power || !length.ends_with("m")) return false;
    for (const auto& p : kPrefixes)
        if (length.substr(0, length.size() - 1) == p.text) {
            kind = power == 2 ? 'a' : 'v';
            size = std::pow(p.size, power);
            return true;
        }
    return false;
}

Operand convert(Calc&, Args a) {
    const double v = numArg(a, 0);
    const std::string from = textArg(a, 1), to = textArg(a, 2);
    const auto heat = [](const std::string& u) { return u == "C" || u == "cel" ? 1 : u == "F" || u == "fah" ? 2 : u == "K" || u == "kel" ? 3 : u == "Rank" ? 4 : u == "Reau" ? 5 : 0; };
    if (const int p = heat(from), q = heat(to); p || q) {
        if (!p || !q) return CellError::NA;
        if (p == q) return v;
        const double k = p == 1 ? v + 273.15 : p == 2 ? (v + 459.67) * 5 / 9 : p == 3 ? v : p == 4 ? v * 5 / 9 : v * 1.25 + 273.15;
        return q == 1 ? k - 273.15 : q == 2 ? k * 9 / 5 - 459.67 : q == 3 ? k : q == 4 ? k * 9 / 5 : (k - 273.15) * 0.8;
    }
    char p = 0, q = 0;
    double x = 0, y = 0;
    if (!unitOf(from, p, x) || !unitOf(to, q, y) || p != q) return CellError::NA;
    return v * x / y;
}

// ---- complex numbers -------------------------------------------------------------

// "3+4i", "i", "-2.5j", 7.
bool readComplex(const Scalar& s, Complex& out, char& unit) {
    if (s.kind == CellKind::Number || s.kind == CellKind::Empty) {
        out = s.num;
        return true;
    }
    if (s.kind != CellKind::String) return false;
    const std::string_view t = s.str;
    double part[2] = {0, 0};
    bool had[2] = {false, false};
    size_t p = 0;
    if (t.empty()) return false;
    while (p < t.size()) {
        double sign = 1;
        if (t[p] == '+' || t[p] == '-') sign = t[p++] == '-' ? -1 : 1;
        else if (p > 0) return false;
        double v = 1;
        const auto r = util::from_chars(t.data() + p, t.data() + t.size(), v);
        const bool number = r.ec == std::errc{};
        if (number) p = static_cast<size_t>(r.ptr - t.data());
        const bool imaginary = p < t.size() && (t[p] == 'i' || t[p] == 'j');
        if (!number && !imaginary) return false;
        if (imaginary) unit = t[p++];
        if (had[imaginary]) return false;
        had[imaginary] = true;
        part[imaginary] = sign * v;
    }
    out = Complex(part[0], part[1]);
    return true;
}

Operand complexText(Complex v, char unit) {
    if (!std::isfinite(v.real()) || !std::isfinite(v.imag())) return kNum;
    const auto number = [](double d) { return toText(Scalar::number(d)); };
    if (v.imag() == 0) return Scalar::text(number(v.real()));
    std::string s = v.real() == 0 ? std::string() : number(v.real());
    if (v.imag() > 0 && !s.empty()) s += '+';
    if (v.imag() == -1) s += '-';
    else if (v.imag() != 1) s += number(v.imag());
    return Scalar::text(s + unit);
}

template <Complex (*F)(Complex)>
Operand complexOf(Calc&, Args a) {
    Complex z;
    char unit = 'i';
    if (!readComplex(a[0].one, z, unit)) return kNum;
    return complexText(F(z), unit);
}
template <double (*F)(Complex)>
Operand realOf(Calc&, Args a) {
    Complex z;
    char unit = 'i';
    if (!readComplex(a[0].one, z, unit)) return kNum;
    return F(z);
}
template <bool Product>
Operand complexFold(Calc& calc, Args a) {
    Complex all = Product ? 1 : 0;
    char unit = 'i';
    Operand bad;
    for (const Operand& o : a)
        calc.each(o, [&](const Item& i) {
            Complex z;
            if (i.kind == CellKind::Error) bad = scalarOf(i);
            else if (!readComplex(scalarOf(i), z, unit)) bad = kNum;
            else if (Product) all *= z;
            else all += z;
            return !bad.isError();
        });
    return bad.isError() ? bad : complexText(all, unit);
}

Complex cSec(Complex z) { return 1.0 / std::cos(z); }
Complex cCsc(Complex z) { return 1.0 / std::sin(z); }
Complex cCot(Complex z) { return std::cos(z) / std::sin(z); }
Complex cSech(Complex z) { return 1.0 / std::cosh(z); }
Complex cCsch(Complex z) { return 1.0 / std::sinh(z); }
Complex cSin(Complex z) { return std::sin(z); }
Complex cCos(Complex z) { return std::cos(z); }
Complex cTan(Complex z) { return std::tan(z); }
Complex cSinh(Complex z) { return std::sinh(z); }
Complex cCosh(Complex z) { return std::cosh(z); }
Complex cExp(Complex z) { return std::exp(z); }
Complex cSqrt(Complex z) { return std::sqrt(z); }
Complex cConj(Complex z) { return std::conj(z); }
Complex cLn(Complex z) { return z == Complex(0) ? Complex(NAN) : std::log(z); }
Complex cLog2(Complex z) { return cLn(z) / std::numbers::ln2; }
Complex cLog10(Complex z) { return cLn(z) / std::numbers::ln10; }
double cReal(Complex z) { return z.real(); }
double cImag(Complex z) { return z.imag(); }
double cAbs(Complex z) { return std::abs(z); }

// ---- Bessel --------------------------------------------------------------------

// By their integrals, whose integrands are smooth and periodic, or fall off fast.
double besselJ(double x, int n) {
    const int steps = 200 + static_cast<int>(std::fabs(x)) * 4 + n * 4;
    double sum = 0;
    for (int i = 0; i < steps; ++i) {
        const double t = std::numbers::pi * (i + 0.5) / steps;
        sum += std::cos(n * t - x * std::sin(t));
    }
    return sum / steps;
}
double besselI(double x, int n) {
    const int steps = 200 + static_cast<int>(std::fabs(x)) * 4 + n * 4;
    double sum = 0;
    for (int i = 0; i < steps; ++i) {
        const double t = std::numbers::pi * (i + 0.5) / steps;
        sum += std::exp(x * std::cos(t)) * std::cos(n * t);
    }
    return sum / steps;
}
double besselK(double x, int n) {  // of e^(-x cosh t) cosh nt, over t from 0
    double sum = std::exp(-x) / 2;
    constexpr double h = 0.02;
    for (int i = 1; i < 5000; ++i) {
        const double t = i * h, up = n * t - x * std::cosh(t);
        const double term = (std::exp(up) + std::exp(-n * t - x * std::cosh(t))) / 2;
        sum += term;
        if (up < -745 || (up < 0 && term < sum * 1e-18)) break;
    }
    return sum * h;
}
double besselY(double x, int n) {
    // Orders 0 and 1 from their series or asymptotic form, the others upwards from those.
    const auto low = [&](int k) {
        if (x > 25) {  // Hankel's expansion
            const double mu = 4.0 * k * k, chi = x - (k / 2.0 + 0.25) * std::numbers::pi;
            double p = 0, q = 0, term = 1;
            for (int i = 0; i < 40; ++i) {
                const int phase = i % 4;
                (i % 2 ? q : p) += phase < 2 ? term : -term;
                const double next = term * (mu - (2.0 * i + 1) * (2.0 * i + 1)) / ((i + 1) * 8 * x);
                if (std::fabs(next) >= std::fabs(term) || std::fabs(next) < 1e-17) break;
                term = next;
            }
            return std::sqrt(2 / (std::numbers::pi * x)) * (p * std::sin(chi) + q * std::cos(chi));
        }
        const double z = x * x / 4;
        double sum = 0, term = k ? x / 2 : 1, harmonic = 0;
        for (int i = 0; i < 200; ++i) {
            if (i) {
                term *= -z / (static_cast<double>(i) * (i + k));
                harmonic += 1.0 / i;
            }
            const double digamma = 2 * harmonic - 2 * std::numbers::egamma + (k ? 1.0 / (i + 1) : 0);
            sum += term * digamma;
            if (i > 2 * z && std::fabs(term) < 1e-18) break;
        }
        return (2 * std::log(x / 2) * besselJ(x, k) - sum - (k ? 2 / x : 0)) / std::numbers::pi;
    };
    double a = low(0);
    if (n == 0) return a;
    double b = low(1);
    for (int k = 1; k < n; ++k) {
        const double next = 2 * k / x * b - a;
        a = b;
        b = next;
    }
    return b;
}
template <double (*F)(double, int), bool Positive>
Operand bessel(Calc&, Args a) {
    const double x = numArg(a, 0), n = std::trunc(numArg(a, 1));
    if (n < 0 || n > 10000 || (Positive && x <= 0) || std::fabs(x) > 1e6) return kNum;
    return F(x, static_cast<int>(n));
}

const FunctionEntry kEngineering[] = {
    {"BIN2DEC", {"s", 1, 1, false}, rebase<2, 10>},
    {"BIN2OCT", {"sn", 1, 2, false}, rebase<2, 8>},
    {"BIN2HEX", {"sn", 1, 2, false}, rebase<2, 16>},
    {"OCT2DEC", {"s", 1, 1, false}, rebase<8, 10>},
    {"OCT2BIN", {"sn", 1, 2, false}, rebase<8, 2>},
    {"OCT2HEX", {"sn", 1, 2, false}, rebase<8, 16>},
    {"HEX2DEC", {"s", 1, 1, false}, rebase<16, 10>},
    {"HEX2BIN", {"sn", 1, 2, false}, rebase<16, 2>},
    {"HEX2OCT", {"sn", 1, 2, false}, rebase<16, 8>},
    {"DEC2BIN", {"nn", 1, 2, false}, rebase<10, 2>},
    {"DEC2OCT", {"nn", 1, 2, false}, rebase<10, 8>},
    {"DEC2HEX", {"nn", 1, 2, false}, rebase<10, 16>},
    {"BITAND", {"nn", 2, 2, false}, bits<'&'>},
    {"BITOR", {"nn", 2, 2, false}, bits<'|'>},
    {"BITXOR", {"nn", 2, 2, false}, bits<'^'>},
    {"BITLSHIFT", {"nn", 2, 2, false}, shift<1>},
    {"BITRSHIFT", {"nn", 2, 2, false}, shift<-1>},
    {"DELTA", {"nn", 1, 2, false}, [](Calc&, Args a) -> Operand { return numArg(a, 0) == numArg(a, 1) ? 1.0 : 0.0; }},
    {"GESTEP", {"nn", 1, 2, false}, [](Calc&, Args a) -> Operand { return numArg(a, 0) >= numArg(a, 1) ? 1.0 : 0.0; }},
    {"CONVERT", {"ntt", 3, 3, false}, convert},
    {"COMPLEX", {"nnt", 2, 3, false}, [](Calc&, Args a) -> Operand {
         const std::string unit = textArg(a, 2, "i");
         if (unit != "i" && unit != "j") return kValue;
         return complexText(Complex(numArg(a, 0), numArg(a, 1)), unit[0]);
     }},
    {"IMREAL", {"s", 1, 1, false}, realOf<cReal>},
    {"IMAGINARY", {"s", 1, 1, false}, realOf<cImag>},
    {"IMABS", {"s", 1, 1, false}, realOf<cAbs>},
    {"IMARGUMENT", {"s", 1, 1, false}, [](Calc&, Args a) -> Operand {
         Complex z;
         char unit = 'i';
         if (!readComplex(a[0].one, z, unit)) return kNum;
         return z == Complex(0) ? Operand(CellError::Div0) : Operand(std::arg(z));
     }},
    {"IMCONJUGATE", {"s", 1, 1, false}, complexOf<cConj>},
    {"IMSUM", {"r", 1, 255, false}, complexFold<false>},
    {"IMPRODUCT", {"r", 1, 255, false}, complexFold<true>},
    {"IMSUB", {"ss", 2, 2, false}, [](Calc&, Args a) -> Operand {
         Complex x, y;
         char unit = 'i';
         if (!readComplex(a[0].one, x, unit) || !readComplex(a[1].one, y, unit)) return kNum;
         return complexText(x - y, unit);
     }},
    {"IMDIV", {"ss", 2, 2, false}, [](Calc&, Args a) -> Operand {
         Complex x, y;
         char unit = 'i';
         if (!readComplex(a[0].one, x, unit) || !readComplex(a[1].one, y, unit) || y == Complex(0)) return kNum;
         return complexText(x / y, unit);
     }},
    {"IMPOWER", {"sn", 2, 2, false}, [](Calc&, Args a) -> Operand {
         Complex z;
         char unit = 'i';
         if (!readComplex(a[0].one, z, unit)) return kNum;
         const double p = numArg(a, 1);
         if (z == Complex(0)) return p > 0 ? complexText(0, unit) : Operand(kNum);
         return complexText(std::polar(std::pow(std::abs(z), p), std::arg(z) * p), unit);
     }},
    {"IMSQRT", {"s", 1, 1, false}, complexOf<cSqrt>},
    {"IMEXP", {"s", 1, 1, false}, complexOf<cExp>},
    {"IMLN", {"s", 1, 1, false}, complexOf<cLn>},
    {"IMLOG10", {"s", 1, 1, false}, complexOf<cLog10>},
    {"IMLOG2", {"s", 1, 1, false}, complexOf<cLog2>},
    {"IMSIN", {"s", 1, 1, false}, complexOf<cSin>},
    {"IMCOS", {"s", 1, 1, false}, complexOf<cCos>},
    {"IMTAN", {"s", 1, 1, false}, complexOf<cTan>},
    {"IMSINH", {"s", 1, 1, false}, complexOf<cSinh>},
    {"IMCOSH", {"s", 1, 1, false}, complexOf<cCosh>},
    {"IMSEC", {"s", 1, 1, false}, complexOf<cSec>},
    {"IMCSC", {"s", 1, 1, false}, complexOf<cCsc>},
    {"IMCOT", {"s", 1, 1, false}, complexOf<cCot>},
    {"IMSECH", {"s", 1, 1, false}, complexOf<cSech>},
    {"IMCSCH", {"s", 1, 1, false}, complexOf<cCsch>},
    {"BESSELJ", {"nn", 2, 2, false}, bessel<besselJ, false>},
    {"BESSELI", {"nn", 2, 2, false}, bessel<besselI, false>},
    {"BESSELK", {"nn", 2, 2, false}, bessel<besselK, true>},
    {"BESSELY", {"nn", 2, 2, false}, bessel<besselY, true>},
};

}  // namespace

std::span<const FunctionEntry> engineeringFunctions() { return kEngineering; }

}  // namespace bro::office
