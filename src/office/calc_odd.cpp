// Bonds whose first or last period is longer or shorter than the others.

#include "office/calc_days.h"

namespace bro::office {

namespace {

using Args = std::span<Operand>;
constexpr CellError kNum = CellError::Num;

bool frequent(double f) { return f == 1 || f == 2 || f == 4; }

/// From one day to another in periods of the bond, which are counted in `step`
/// months from `anchor`, before it and after it.
double periods(const Dates& k, double anchor, double from, double to, double freq, int basis) {
    const int step = 12 / static_cast<int>(freq);
    const bool end = k.monthEnd(anchor);
    const Day a = k.of(anchor), b = k.of(from);
    int i = ((b.y - a.y) * 12 + b.m - a.m) / step;
    while (k.months(anchor, i * step, end) > from) --i;
    while (k.months(anchor, (i + 1) * step, end) <= from) ++i;
    double sum = 0;
    for (;; ++i) {
        const double lo = k.months(anchor, i * step, end), hi = k.months(anchor, (i + 1) * step, end);
        if (lo >= to) return sum;
        const double start = std::max(lo, from), stop = std::min(hi, to);
        sum += start == lo && stop == hi ? 1 : k.between(start, stop, basis) / Dates::period(lo, hi, freq, basis);
    }
}

/// The least yield above -100% a period at which `price` is not more than `want`.
template <typename F>
double yieldFor(double want, double freq, F&& price) {
    double lo = -0.99 * freq, hi = 1;
    while (price(hi) > want && hi < 1e6) hi *= 2;
    for (int i = 0; i < 200 && hi - lo > 1e-15; ++i) {
        const double mid = (lo + hi) / 2;
        (price(mid) > want ? lo : hi) = mid;
    }
    return (lo + hi) / 2;
}

template <bool Yield>
Operand oddFirst(Calc& calc, Args a) {  // (settlement, maturity, issue, first coupon, rate, yield or price, redemption, frequency, basis)
    int basis;
    const double settle = std::floor(numArg(a, 0)), mature = std::floor(numArg(a, 1)), issue = std::floor(numArg(a, 2)), first = std::floor(numArg(a, 3));
    const double rate = numArg(a, 4), x = numArg(a, 5), redeem = numArg(a, 6), freq = std::trunc(numArg(a, 7));
    if (!basisOf(a, 8, basis) || !frequent(freq) || issue < 1 || !(issue < settle && settle < first && first < mature)) return kNum;
    if (rate < 0 || redeem <= 0 || (Yield ? x <= 0 : x < 0)) return kNum;
    const Dates k{calc.book.date1904};
    const Day f = k.of(first), m = k.of(mature);
    const int step = 12 / static_cast<int>(freq), later = ((m.y - f.y) * 12 + m.m - f.m + step - 1) / step;
    const double pay = 100 * rate / freq, coupon = periods(k, first, issue, first, freq, basis), owed = periods(k, first, issue, settle, freq, basis), wait = periods(k, first, settle, first, freq, basis);
    const auto price = [&](double y) {
        const double g = 1 + y / freq;
        double sum = redeem / std::pow(g, later + wait) + pay * coupon / std::pow(g, wait);
        for (int i = 1; i <= later; ++i) sum += pay / std::pow(g, i + wait);
        return sum - pay * owed;
    };
    return Yield ? yieldFor(x, freq, price) : price(x);
}

template <bool Yield>
Operand oddLast(Calc& calc, Args a) {  // (settlement, maturity, last coupon, rate, yield or price, redemption, frequency, basis)
    int basis;
    const double settle = std::floor(numArg(a, 0)), mature = std::floor(numArg(a, 1)), last = std::floor(numArg(a, 2));
    const double rate = numArg(a, 3), x = numArg(a, 4), redeem = numArg(a, 5), freq = std::trunc(numArg(a, 6));
    if (!basisOf(a, 7, basis) || !frequent(freq) || last < 1 || !(last < settle && settle < mature)) return kNum;
    if (rate < 0 || redeem <= 0 || (Yield ? x <= 0 : x < 0)) return kNum;
    const Dates k{calc.book.date1904};
    const double pay = 100 * rate / freq, end = redeem + pay * periods(k, last, last, mature, freq, basis), owed = pay * periods(k, last, last, settle, freq, basis), wait = periods(k, last, settle, mature, freq, basis) / freq;
    return Yield ? (end / (x + owed) - 1) / wait : end / (1 + wait * x) - owed;
}

const FunctionEntry kOdd[] = {
    {"ODDFPRICE", {"nnnnnnnnn", 8, 9, false}, oddFirst<false>},
    {"ODDFYIELD", {"nnnnnnnnn", 8, 9, false}, oddFirst<true>},
    {"ODDLPRICE", {"nnnnnnnn", 7, 8, false}, oddLast<false>},
    {"ODDLYIELD", {"nnnnnnnn", 7, 8, false}, oddLast<true>},
};

}  // namespace

std::span<const FunctionEntry> oddBondFunctions() { return kOdd; }

}  // namespace bro::office
