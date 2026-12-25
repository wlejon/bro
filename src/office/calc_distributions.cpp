// The functions of probability distributions, and the special functions under them.

#include "office/calc_special.h"

#include "office/calc.h"

#include <algorithm>
#include <limits>
#include <numbers>

namespace bro::office {

// ---- gamma and beta ---------------------------------------------------------------

double logGamma(double x) {  // Lanczos
    if (x < 0.5) return std::log(std::numbers::pi / std::fabs(std::sin(std::numbers::pi * x))) - logGamma(1 - x);
    static constexpr double k[] = {0.99999999999980993,  676.5203681218851,     -1259.1392167224028,
                                   771.32342877765313,   -176.61502916214059,   12.507343278686905,
                                   -0.13857109526572012, 9.9843695780195716e-6, 1.5056327351493116e-7};
    x -= 1;
    double sum = k[0];
    for (int i = 1; i < 9; ++i) sum += k[i] / (x + i);
    const double t = x + 7.5;
    return 0.5 * std::log(2 * std::numbers::pi) + (x + 0.5) * std::log(t) - t + std::log(sum);
}

double gammaP(double a, double x) {
    if (x <= 0) return 0;
    const double front = std::exp(a * std::log(x) - x - logGamma(a));
    if (x < a + 1) {
        double term = 1 / a, sum = term;
        for (int n = 1; n < 10000 && std::fabs(term) > std::fabs(sum) * 1e-17; ++n) sum += term *= x / (a + n);
        return sum * front;
    }
    return 1 - gammaQ(a, x);
}

double gammaQ(double a, double x) {
    if (x <= 0) return 1;
    if (x < a + 1) return 1 - gammaP(a, x);
    const double front = std::exp(a * std::log(x) - x - logGamma(a));
    constexpr double kTiny = 1e-300;
    double b = x + 1 - a, c = 1 / kTiny, d = 1 / b, h = d;
    for (int i = 1; i < 10000; ++i) {
        const double an = -i * (i - a);
        b += 2;
        d = an * d + b;
        if (std::fabs(d) < kTiny) d = kTiny;
        c = b + an / c;
        if (std::fabs(c) < kTiny) c = kTiny;
        d = 1 / d;
        const double step = d * c;
        h *= step;
        if (std::fabs(step - 1) < 1e-16) break;
    }
    return front * h;
}

double betaI(double a, double b, double x) {
    if (x <= 0) return 0;
    if (x >= 1) return 1;
    if (x > (a + 1) / (a + b + 2)) return 1 - betaI(b, a, 1 - x);
    const double front = std::exp(logGamma(a + b) - logGamma(a) - logGamma(b) + a * std::log(x) + b * std::log1p(-x)) / a;
    constexpr double kTiny = 1e-300;
    double c = 1, d = 1 - (a + b) * x / (a + 1);
    if (std::fabs(d) < kTiny) d = kTiny;
    d = 1 / d;
    double h = d;
    for (int m = 1; m < 10000; ++m) {
        double step = 0;
        for (const double an : {m * (b - m) * x / ((a + 2 * m - 1) * (a + 2 * m)),
                                -(a + m) * (a + b + m) * x / ((a + 2 * m) * (a + 2 * m + 1))}) {
            d = 1 + an * d;
            if (std::fabs(d) < kTiny) d = kTiny;
            c = 1 + an / c;
            if (std::fabs(c) < kTiny) c = kTiny;
            d = 1 / d;
            h *= step = d * c;
        }
        if (std::fabs(step - 1) < 1e-16) break;
    }
    return front * h;
}

double normalCdf(double z) { return 0.5 * std::erfc(-z / std::numbers::sqrt2); }

double normalInverse(double p) {
    if (p == 0.5) return 0;
    const bool upper = p > 0.5;  // solved in the lower tail, where erfc is exact
    const double q = upper ? 1 - p : p;
    double z = -std::sqrt(std::max(0.0, -2 * std::log(q)));
    double lo = z - 1, hi = 0;
    for (int i = 0; i < 100; ++i) {
        const double f = normalCdf(z) - q;
        (f < 0 ? lo : hi) = z;
        const double slope = std::exp(-z * z / 2) / std::sqrt(2 * std::numbers::pi);
        double next = slope > 0 ? z - f / slope : z;
        if (!(next > lo && next < hi)) next = (lo + hi) / 2;
        if (std::fabs(next - z) < 1e-15 * std::max(1.0, std::fabs(z))) break;
        z = next;
    }
    return upper ? -z : z;
}

double studentCdf(double t, double df) {
    const double half = 0.5 * betaI(df / 2, 0.5, df / (df + t * t));
    return t > 0 ? 1 - half : half;
}

double studentTail(double t, double df) { return betaI(df / 2, 0.5, df / (df + t * t)); }  // both tails

double fisherTail(double f, double a, double b) { return f <= 0 ? 1 : betaI(b / 2, a / 2, b / (b + a * f)); }

// Where a rising `cdf` is `p`, from `lo`, no further than `most`.
template <typename F>
static double inverse(F cdf, double p, double lo, double most) {
    double hi = std::isfinite(most) ? most : std::max(1.0, lo + 1);
    if (!std::isfinite(most))
        while (cdf(hi) < p && hi < 1e300) hi *= 2;
    for (int i = 0; i < 400 && hi - lo > 1e-15 * std::max(std::fabs(lo), std::fabs(hi)); ++i) {
        const double mid = lo + (hi - lo) / 2;
        if (mid == lo || mid == hi) break;
        (cdf(mid) < p ? lo : hi) = mid;
    }
    return lo + (hi - lo) / 2;
}

double studentInverseTail(double p, double df) {  // the t both tails beyond which are p
    return inverse([&](double t) { return -studentTail(t, df); }, -p, 0, INFINITY);
}

double logChoose(double n, double k) { return logGamma(n + 1) - logGamma(k + 1) - logGamma(n - k + 1); }

namespace {

using Args = std::span<Operand>;
constexpr CellError kNum = CellError::Num;

double density(double z) { return std::exp(-z * z / 2) / std::sqrt(2 * std::numbers::pi); }

double binomial(double k, double n, double p) {
    if (p == 0) return k == 0 ? 1 : 0;
    if (p == 1) return k == n ? 1 : 0;
    return std::exp(logChoose(n, k) + k * std::log(p) + (n - k) * std::log1p(-p));
}
double binomialCdf(double k, double n, double p) { return k >= n ? 1 : k < 0 ? 0 : 1 - betaI(k + 1, n - k, p); }

Operand binomDist(Calc&, Args a) {
    const double k = std::trunc(numArg(a, 0)), n = std::trunc(numArg(a, 1)), p = numArg(a, 2);
    if (k < 0 || k > n || p < 0 || p > 1) return kNum;
    return numArg(a, 3) != 0 ? binomialCdf(k, n, p) : binomial(k, n, p);
}
Operand binomInv(Calc&, Args a) {
    const double n = std::trunc(numArg(a, 0)), p = numArg(a, 1), want = numArg(a, 2);
    if (n < 0 || p <= 0 || p >= 1 || want <= 0 || want >= 1) return kNum;
    double lo = 0, hi = n;
    while (lo < hi) {
        const double mid = std::floor((lo + hi) / 2);
        if (binomialCdf(mid, n, p) < want) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}
Operand negBinom(Calc&, Args a) {
    const double f = std::trunc(numArg(a, 0)), s = std::trunc(numArg(a, 1)), p = numArg(a, 2);
    if (f < 0 || s < 1 || p <= 0 || p >= 1) return kNum;
    if (numArg(a, 3) != 0) return betaI(s, f + 1, p);
    return std::exp(logChoose(f + s - 1, s - 1) + s * std::log(p) + f * std::log1p(-p));
}
Operand poisson(Calc&, Args a) {
    const double k = std::trunc(numArg(a, 0)), m = numArg(a, 1);
    if (k < 0 || m < 0) return kNum;
    if (numArg(a, 2) != 0) return m == 0 ? 1.0 : gammaQ(k + 1, m);
    return m == 0 ? (k == 0 ? 1.0 : 0.0) : std::exp(k * std::log(m) - m - logGamma(k + 1));
}
Operand exponDist(Calc&, Args a) {
    const double x = numArg(a, 0), l = numArg(a, 1);
    if (x < 0 || l <= 0) return kNum;
    return numArg(a, 2) != 0 ? -std::expm1(-l * x) : l * std::exp(-l * x);
}
Operand gammaDist(Calc&, Args a) {
    const double x = numArg(a, 0), k = numArg(a, 1), s = numArg(a, 2);
    if (x < 0 || k <= 0 || s <= 0) return kNum;
    if (numArg(a, 3) != 0) return gammaP(k, x / s);
    if (x == 0) return k < 1 ? Operand(kNum) : Operand(k == 1 ? 1 / s : 0.0);
    return std::exp((k - 1) * std::log(x / s) - x / s - logGamma(k)) / s;
}
Operand gammaInv(Calc&, Args a) {
    const double p = numArg(a, 0), k = numArg(a, 1), s = numArg(a, 2);
    if (p < 0 || p >= 1 || k <= 0 || s <= 0) return kNum;
    return p == 0 ? 0.0 : s * inverse([&](double x) { return gammaP(k, x); }, p, 0, INFINITY);
}
Operand gammaFn(Calc&, Args a) {
    const double x = numArg(a, 0);
    if (x == 0 || (x < 0 && x == std::floor(x)) || x > 171.7) return kNum;
    return std::tgamma(x);
}
Operand gammaLn(Calc&, Args a) { return numArg(a, 0) > 0 ? Operand(logGamma(numArg(a, 0))) : Operand(kNum); }

// The new one has `cumulative` before the bounds; the old one is always so.
template <bool Old>
Operand betaDist(Calc&, Args a) {
    const double al = numArg(a, 1), be = numArg(a, 2);
    const size_t bounds = Old ? 3 : 4;
    const double lo = numArg(a, bounds, 0), hi = numArg(a, bounds + 1, 1), x = numArg(a, 0);
    if (al <= 0 || be <= 0 || x < lo || x > hi || lo == hi) return kNum;
    const double u = (x - lo) / (hi - lo);
    if (Old || numArg(a, 3) != 0) return betaI(al, be, u);
    if ((u == 0 && al < 1) || (u == 1 && be < 1)) return kNum;
    return std::pow(u, al - 1) * std::pow(1 - u, be - 1) * std::exp(logGamma(al + be) - logGamma(al) - logGamma(be)) / (hi - lo);
}
Operand betaInv(Calc&, Args a) {
    const double p = numArg(a, 0), al = numArg(a, 1), be = numArg(a, 2), lo = numArg(a, 3, 0), hi = numArg(a, 4, 1);
    if (p <= 0 || p > 1 || al <= 0 || be <= 0 || lo >= hi) return kNum;
    return lo + (hi - lo) * inverse([&](double x) { return betaI(al, be, x); }, p, 0, 1);
}

Operand chiDist(Calc&, Args a) {
    const double x = numArg(a, 0), n = std::trunc(numArg(a, 1));
    if (x < 0 || n < 1) return kNum;
    if (numArg(a, 2) != 0) return gammaP(n / 2, x / 2);
    if (x == 0) return n < 2 ? Operand(kNum) : Operand(n == 2 ? 0.5 : 0.0);
    return std::exp((n / 2 - 1) * std::log(x / 2) - x / 2 - logGamma(n / 2)) / 2;
}
Operand chiTail(Calc&, Args a) {
    const double x = numArg(a, 0), n = std::trunc(numArg(a, 1));
    return x < 0 || n < 1 ? Operand(kNum) : Operand(gammaQ(n / 2, x / 2));
}
template <bool Tail>
Operand chiInv(Calc&, Args a) {
    const double p = numArg(a, 0), n = std::trunc(numArg(a, 1));
    if (p < 0 || p > 1 || n < 1 || (Tail ? p == 0 : p == 1)) return kNum;
    if (Tail) return 2 * inverse([&](double x) { return -gammaQ(n / 2, x); }, -p, 0, INFINITY);
    return 2 * inverse([&](double x) { return gammaP(n / 2, x); }, p, 0, INFINITY);
}

Operand fDist(Calc&, Args a) {
    const double x = numArg(a, 0), m = std::trunc(numArg(a, 1)), n = std::trunc(numArg(a, 2));
    if (x < 0 || m < 1 || n < 1) return kNum;
    if (numArg(a, 3) != 0) return x == 0 ? 0.0 : betaI(m / 2, n / 2, m * x / (m * x + n));
    if (x == 0) return m < 2 ? Operand(kNum) : Operand(m == 2 ? 1.0 : 0.0);
    return std::exp(logGamma((m + n) / 2) - logGamma(m / 2) - logGamma(n / 2) + m / 2 * std::log(m / n) + (m / 2 - 1) * std::log(x) -
                    (m + n) / 2 * std::log1p(m * x / n));
}
Operand fTail(Calc&, Args a) {
    const double x = numArg(a, 0), m = std::trunc(numArg(a, 1)), n = std::trunc(numArg(a, 2));
    return x < 0 || m < 1 || n < 1 ? Operand(kNum) : Operand(fisherTail(x, m, n));
}
template <bool Tail>
Operand fInv(Calc&, Args a) {
    const double p = numArg(a, 0), m = std::trunc(numArg(a, 1)), n = std::trunc(numArg(a, 2));
    if (p < 0 || p > 1 || m < 1 || n < 1 || (Tail ? p == 0 : p == 1)) return kNum;
    if (Tail) return inverse([&](double x) { return -fisherTail(x, m, n); }, -p, 0, INFINITY);
    return inverse([&](double x) { return betaI(m / 2, n / 2, m * x / (m * x + n)); }, p, 0, INFINITY);
}

Operand tDist(Calc&, Args a) {
    const double t = numArg(a, 0), n = std::trunc(numArg(a, 1));
    if (n < 1) return kNum;
    if (numArg(a, 2) != 0) return studentCdf(t, n);
    return std::exp(logGamma((n + 1) / 2) - logGamma(n / 2) - (n + 1) / 2 * std::log1p(t * t / n)) / std::sqrt(n * std::numbers::pi);
}
Operand tDistOld(Calc&, Args a) {  // (x, degrees, tails)
    const double t = numArg(a, 0), n = std::trunc(numArg(a, 1)), tails = std::trunc(numArg(a, 2));
    if (t < 0 || n < 1 || (tails != 1 && tails != 2)) return kNum;
    return studentTail(t, n) * tails / 2;
}
Operand tInv(Calc&, Args a) {
    const double p = numArg(a, 0), n = std::trunc(numArg(a, 1));
    if (p <= 0 || p >= 1 || n < 1) return kNum;
    if (p == 0.5) return 0.0;
    return p < 0.5 ? -studentInverseTail(2 * p, n) : studentInverseTail(2 * (1 - p), n);
}
Operand tInv2(Calc&, Args a) {
    const double p = numArg(a, 0), n = std::trunc(numArg(a, 1));
    return p <= 0 || p > 1 || n < 1 ? Operand(kNum) : Operand(p == 1 ? 0.0 : studentInverseTail(p, n));
}

Operand weibull(Calc&, Args a) {
    const double x = numArg(a, 0), k = numArg(a, 1), l = numArg(a, 2);
    if (x < 0 || k <= 0 || l <= 0) return kNum;
    const double u = std::pow(x / l, k);
    return numArg(a, 3) != 0 ? -std::expm1(-u) : k / l * std::pow(x / l, k - 1) * std::exp(-u);
}
Operand logNormDist(Calc&, Args a) {
    const double x = numArg(a, 0), s = numArg(a, 2);
    if (x <= 0 || s <= 0) return kNum;
    const double z = (std::log(x) - numArg(a, 1)) / s;
    return a.size() < 4 || numArg(a, 3) != 0 ? normalCdf(z) : density(z) / (x * s);
}
Operand logNormInv(Calc&, Args a) {
    const double p = numArg(a, 0), s = numArg(a, 2);
    return p <= 0 || p >= 1 || s <= 0 ? Operand(kNum) : Operand(std::exp(numArg(a, 1) + s * normalInverse(p)));
}
Operand hypGeom(Calc&, Args a) {  // (found, drawn, marked, all, cumulative)
    const double x = std::trunc(numArg(a, 0)), n = std::trunc(numArg(a, 1)), m = std::trunc(numArg(a, 2)), all = std::trunc(numArg(a, 3));
    if (x < 0 || n <= 0 || n > all || m <= 0 || m > all || x > std::min(n, m) || x < n - all + m) return kNum;
    const auto at = [&](double k) { return std::exp(logChoose(m, k) + logChoose(all - m, n - k) - logChoose(all, n)); };
    if (numArg(a, 4) == 0) return at(x);
    double sum = 0;
    for (double k = std::max(0.0, n - all + m); k <= x; ++k) sum += at(k);
    return std::min(1.0, sum);
}

const FunctionEntry kDistributions[] = {
    {"NORMDIST", {"nnnb", 4, 4, false}, [](Calc&, Args a) -> Operand {
         const double s = numArg(a, 2), z = (numArg(a, 0) - numArg(a, 1)) / s;
         return s <= 0 ? Operand(kNum) : Operand(numArg(a, 3) != 0 ? normalCdf(z) : density(z) / s);
     }},
    {"NORMINV", {"nnn", 3, 3, false}, [](Calc&, Args a) -> Operand {
         const double p = numArg(a, 0), s = numArg(a, 2);
         return p > 0 && p < 1 && s > 0 ? Operand(numArg(a, 1) + s * normalInverse(p)) : Operand(kNum);
     }},
    {"NORMSINV", {"n", 1, 1, false}, [](Calc&, Args a) -> Operand {
         const double p = numArg(a, 0);
         return p > 0 && p < 1 ? Operand(normalInverse(p)) : Operand(kNum);
     }},
    {"PHI", {"n", 1, 1, false}, [](Calc&, Args a) -> Operand { return density(numArg(a, 0)); }},
    {"GAUSS", {"n", 1, 1, false}, [](Calc&, Args a) -> Operand { return std::erf(numArg(a, 0) / std::numbers::sqrt2) / 2; }},
    {"BINOM.DIST", {"nnnb", 4, 4, false}, binomDist},
    {"BINOMDIST", {"nnnb", 4, 4, false}, binomDist},
    {"BINOM.INV", {"nnn", 3, 3, false}, binomInv},
    {"CRITBINOM", {"nnn", 3, 3, false}, binomInv},
    {"BINOM.DIST.RANGE", {"nnnn", 3, 4, false}, [](Calc&, Args a) -> Operand {
         const double n = std::trunc(numArg(a, 0)), p = numArg(a, 1), from = std::trunc(numArg(a, 2)), to = std::trunc(numArg(a, 3, from));
         if (n < 0 || p < 0 || p > 1 || from < 0 || from > n || to < from || to > n) return kNum;
         return from == to ? binomial(from, n, p) : binomialCdf(to, n, p) - binomialCdf(from - 1, n, p);
     }},
    {"NEGBINOM.DIST", {"nnnb", 4, 4, false}, negBinom},
    {"NEGBINOMDIST", {"nnn", 3, 3, false}, negBinom},
    {"POISSON.DIST", {"nnb", 3, 3, false}, poisson},
    {"POISSON", {"nnb", 3, 3, false}, poisson},
    {"EXPON.DIST", {"nnb", 3, 3, false}, exponDist},
    {"EXPONDIST", {"nnb", 3, 3, false}, exponDist},
    {"GAMMA", {"n", 1, 1, false}, gammaFn},
    {"GAMMALN", {"n", 1, 1, false}, gammaLn},
    {"GAMMALN.PRECISE", {"n", 1, 1, false}, gammaLn},
    {"GAMMA.DIST", {"nnnb", 4, 4, false}, gammaDist},
    {"GAMMADIST", {"nnnb", 4, 4, false}, gammaDist},
    {"GAMMA.INV", {"nnn", 3, 3, false}, gammaInv},
    {"GAMMAINV", {"nnn", 3, 3, false}, gammaInv},
    {"BETA.DIST", {"nnnbnn", 4, 6, false}, betaDist<false>},
    {"BETADIST", {"nnnnn", 3, 5, false}, betaDist<true>},
    {"BETA.INV", {"nnnnn", 3, 5, false}, betaInv},
    {"BETAINV", {"nnnnn", 3, 5, false}, betaInv},
    {"CHISQ.DIST", {"nnb", 3, 3, false}, chiDist},
    {"CHISQ.DIST.RT", {"nn", 2, 2, false}, chiTail},
    {"CHIDIST", {"nn", 2, 2, false}, chiTail},
    {"CHISQ.INV", {"nn", 2, 2, false}, chiInv<false>},
    {"CHISQ.INV.RT", {"nn", 2, 2, false}, chiInv<true>},
    {"CHIINV", {"nn", 2, 2, false}, chiInv<true>},
    {"F.DIST", {"nnnb", 4, 4, false}, fDist},
    {"F.DIST.RT", {"nnn", 3, 3, false}, fTail},
    {"FDIST", {"nnn", 3, 3, false}, fTail},
    {"F.INV", {"nnn", 3, 3, false}, fInv<false>},
    {"F.INV.RT", {"nnn", 3, 3, false}, fInv<true>},
    {"FINV", {"nnn", 3, 3, false}, fInv<true>},
    {"T.DIST", {"nnb", 3, 3, false}, tDist},
    {"T.DIST.2T", {"nn", 2, 2, false}, [](Calc&, Args a) -> Operand {
         const double t = numArg(a, 0), n = std::trunc(numArg(a, 1));
         return t < 0 || n < 1 ? Operand(kNum) : Operand(studentTail(t, n));
     }},
    {"T.DIST.RT", {"nn", 2, 2, false}, [](Calc&, Args a) -> Operand {
         const double n = std::trunc(numArg(a, 1));
         return n < 1 ? Operand(kNum) : Operand(studentCdf(-numArg(a, 0), n));
     }},
    {"TDIST", {"nnn", 3, 3, false}, tDistOld},
    {"T.INV", {"nn", 2, 2, false}, tInv},
    {"T.INV.2T", {"nn", 2, 2, false}, tInv2},
    {"TINV", {"nn", 2, 2, false}, tInv2},
    {"WEIBULL.DIST", {"nnnb", 4, 4, false}, weibull},
    {"WEIBULL", {"nnnb", 4, 4, false}, weibull},
    {"LOGNORM.DIST", {"nnnb", 4, 4, false}, logNormDist},
    {"LOGNORMDIST", {"nnn", 3, 3, false}, logNormDist},
    {"LOGNORM.INV", {"nnn", 3, 3, false}, logNormInv},
    {"LOGINV", {"nnn", 3, 3, false}, logNormInv},
    {"HYPGEOM.DIST", {"nnnnb", 5, 5, false}, hypGeom},
    {"HYPGEOMDIST", {"nnnn", 4, 4, false}, hypGeom},
    {"ERF", {"nn", 1, 2, false}, [](Calc&, Args a) -> Operand {
         return given(a, 1) ? std::erf(numArg(a, 1)) - std::erf(numArg(a, 0)) : std::erf(numArg(a, 0));
     }},
    {"ERF.PRECISE", {"n", 1, 1, false}, [](Calc&, Args a) -> Operand { return std::erf(numArg(a, 0)); }},
    {"ERFC", {"n", 1, 1, false}, [](Calc&, Args a) -> Operand { return std::erfc(numArg(a, 0)); }},
    {"ERFC.PRECISE", {"n", 1, 1, false}, [](Calc&, Args a) -> Operand { return std::erfc(numArg(a, 0)); }},
};

}  // namespace

std::span<const FunctionEntry> distributionFunctions() { return kDistributions; }

}  // namespace bro::office
