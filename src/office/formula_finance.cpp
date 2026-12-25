// The functions of loans, savings and cash flows.

#include "office/calc.h"

#include <algorithm>

namespace bro::office {

namespace {

using Args = std::span<Operand>;

// pv*(1+r)^n + pmt*(1+r*due)*((1+r)^n-1)/r + fv = 0 ties all of these together.
double payment(double rate, double n, double pv, double fv, bool due) {
    if (rate == 0) return -(pv + fv) / n;
    const double g = std::pow(1 + rate, n);
    return -(pv * g + fv) * rate / ((1 + (due ? rate : 0)) * (g - 1));
}

double future(double rate, double n, double pmt, double pv, bool due) {
    if (rate == 0) return -(pv + pmt * n);
    const double g = std::pow(1 + rate, n);
    return -(pv * g + pmt * (1 + (due ? rate : 0)) * (g - 1) / rate);
}

double interest(double rate, double period, double n, double pv, double fv, bool due) {
    const double pmt = payment(rate, n, pv, fv, due);
    if (due && period == 1) return 0;
    const double owed = future(rate, period - 1, pmt, pv, due);
    return due ? owed * rate / (1 + rate) : owed * rate;
}

// Where f crosses zero: Newton from the guess, then halving between signs.
template <typename F>
Operand solve(F f, double guess) {
    double r = guess;
    for (int i = 0; i < 60; ++i) {
        const double y = f(r), h = std::max(1e-7, std::fabs(r) * 1e-7);
        const double slope = (f(r + h) - y) / h;
        if (!std::isfinite(y) || !std::isfinite(slope) || slope == 0) break;
        const double next = r - y / slope;
        if (next <= -1) break;
        if (std::fabs(next - r) < 1e-12 * std::max(1.0, std::fabs(next))) return next;
        r = next;
    }
    static constexpr double kEdges[] = {-0.999999, -0.9, -0.5, -0.2, -0.05, 0.0, 0.05, 0.2, 0.5, 1, 3, 10, 100, 1000};
    for (size_t i = 0; i + 1 < std::size(kEdges); ++i) {
        double lo = kEdges[i], hi = kEdges[i + 1], ylo = f(lo);
        const double yhi = f(hi);
        if (!std::isfinite(ylo) || !std::isfinite(yhi) || (ylo < 0) == (yhi < 0)) continue;
        for (int k = 0; k < 200; ++k) {
            const double mid = (lo + hi) / 2, y = f(mid);
            if ((y < 0) == (ylo < 0)) {
                lo = mid;
                ylo = y;
            } else {
                hi = mid;
            }
        }
        return (lo + hi) / 2;
    }
    return CellError::Num;
}

Scalar flows(Calc& calc, Args args, std::vector<double>& out) {
    Scalar bad;
    for (const Operand& a : args)
        calc.each(a, [&](const Item& i) {
            if (i.kind == CellKind::Error) bad = scalarOf(i);
            else if (i.kind == CellKind::Number) out.push_back(i.num);
            return !bad.isError();
        });
    return bad;
}

double presentValue(const std::vector<double>& v, double rate) {
    double sum = 0, g = 1;
    for (const double x : v) {
        sum += x / g;
        g *= 1 + rate;
    }
    return sum;
}

double datedValue(const std::vector<double>& v, const std::vector<double>& days, double rate) {
    double sum = 0;
    for (size_t i = 0; i < v.size(); ++i) sum += v[i] / std::pow(1 + rate, (days[i] - days[0]) / 365);
    return sum;
}

bool bothSigns(const std::vector<double>& v) {
    return std::any_of(v.begin(), v.end(), [](double x) { return x > 0; }) &&
           std::any_of(v.begin(), v.end(), [](double x) { return x < 0; });
}

const FunctionEntry kFinance[] = {
    {"PMT", {"nnnnn", 3, 5, false}, [](Calc&, Args a) -> Operand {
         if (numArg(a, 1) == 0) return CellError::Num;
         return payment(numArg(a, 0), numArg(a, 1), numArg(a, 2), numArg(a, 3), numArg(a, 4) != 0);
     }},
    {"FV", {"nnnnn", 3, 5, false}, [](Calc&, Args a) -> Operand {
         return future(numArg(a, 0), numArg(a, 1), numArg(a, 2), numArg(a, 3), numArg(a, 4) != 0);
     }},
    {"PV", {"nnnnn", 3, 5, false}, [](Calc&, Args a) -> Operand {
         const double rate = numArg(a, 0), n = numArg(a, 1), pmt = numArg(a, 2), fv = numArg(a, 3);
         if (rate == 0) return -(fv + pmt * n);
         const double g = std::pow(1 + rate, n);
         return -(fv + pmt * (1 + (numArg(a, 4) != 0 ? rate : 0)) * (g - 1) / rate) / g;
     }},
    {"NPER", {"nnnnn", 3, 5, false}, [](Calc&, Args a) -> Operand {
         const double rate = numArg(a, 0), pmt = numArg(a, 1), pv = numArg(a, 2), fv = numArg(a, 3);
         if (rate == 0) {
             if (pmt == 0) return CellError::Num;
             return -(pv + fv) / pmt;
         }
         const double k = pmt * (1 + (numArg(a, 4) != 0 ? rate : 0)) / rate;
         return std::log((k - fv) / (k + pv)) / std::log(1 + rate);
     }},
    {"RATE", {"nnnnnn", 3, 6, false}, [](Calc&, Args a) -> Operand {
         const double n = numArg(a, 0), pmt = numArg(a, 1), pv = numArg(a, 2), fv = numArg(a, 3);
         const bool due = numArg(a, 4) != 0;
         return solve([&](double r) { return future(std::fabs(r) < 1e-12 ? 0 : r, n, pmt, pv, due) - fv; }, numArg(a, 5, 0.1));
     }},
    {"IPMT", {"nnnnnn", 4, 6, false}, [](Calc&, Args a) -> Operand {
         const double period = numArg(a, 1), n = numArg(a, 2);
         if (period < 1 || period > n) return CellError::Num;
         return interest(numArg(a, 0), period, n, numArg(a, 3), numArg(a, 4), numArg(a, 5) != 0);
     }},
    {"PPMT", {"nnnnnn", 4, 6, false}, [](Calc&, Args a) -> Operand {
         const double rate = numArg(a, 0), period = numArg(a, 1), n = numArg(a, 2), pv = numArg(a, 3), fv = numArg(a, 4);
         const bool due = numArg(a, 5) != 0;
         if (period < 1 || period > n) return CellError::Num;
         return payment(rate, n, pv, fv, due) - interest(rate, period, n, pv, fv, due);
     }},
    {"NPV", {"nr", 2, 255, false}, [](Calc& c, Args a) -> Operand {
         std::vector<double> v;
         if (const Scalar bad = flows(c, a.subspan(1), v); bad.isError()) return bad;
         if (numArg(a, 0) == -1) return CellError::Div0;
         return presentValue(v, numArg(a, 0)) / (1 + numArg(a, 0));
     }},
    {"IRR", {"rn", 1, 2, false}, [](Calc& c, Args a) -> Operand {
         std::vector<double> v;
         if (const Scalar bad = flows(c, a.first(1), v); bad.isError()) return bad;
         if (!bothSigns(v)) return CellError::Num;
         return solve([&](double r) { return presentValue(v, r); }, numArg(a, 1, 0.1));
     }},
    {"XNPV", {"nrr", 3, 3, false}, [](Calc& c, Args a) -> Operand {
         std::vector<double> v, days;
         if (const Scalar bad = flows(c, a.subspan(1, 1), v); bad.isError()) return bad;
         if (const Scalar bad = flows(c, a.subspan(2, 1), days); bad.isError()) return bad;
         if (v.empty() || v.size() != days.size() || numArg(a, 0) <= -1) return CellError::Num;
         return datedValue(v, days, numArg(a, 0));
     }},
    {"XIRR", {"rrn", 2, 3, false}, [](Calc& c, Args a) -> Operand {
         std::vector<double> v, days;
         if (const Scalar bad = flows(c, a.first(1), v); bad.isError()) return bad;
         if (const Scalar bad = flows(c, a.subspan(1, 1), days); bad.isError()) return bad;
         if (v.size() != days.size() || !bothSigns(v)) return CellError::Num;
         return solve([&](double r) { return datedValue(v, days, r); }, numArg(a, 2, 0.1));
     }},
    {"SLN", {"nnn", 3, 3, false}, [](Calc&, Args a) -> Operand {
         if (numArg(a, 2) == 0) return CellError::Div0;
         return (numArg(a, 0) - numArg(a, 1)) / numArg(a, 2);
     }},
    {"EFFECT", {"nn", 2, 2, false}, [](Calc&, Args a) -> Operand {
         const double n = std::trunc(numArg(a, 1));
         if (numArg(a, 0) <= 0 || n < 1) return CellError::Num;
         return std::pow(1 + numArg(a, 0) / n, n) - 1;
     }},
    {"NOMINAL", {"nn", 2, 2, false}, [](Calc&, Args a) -> Operand {
         const double n = std::trunc(numArg(a, 1));
         if (numArg(a, 0) <= 0 || n < 1) return CellError::Num;
         return n * (std::pow(1 + numArg(a, 0), 1 / n) - 1);
     }},
};

}  // namespace

std::span<const FunctionEntry> financeFunctions() { return kFinance; }

}  // namespace bro::office
