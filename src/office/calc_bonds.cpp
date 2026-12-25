// Depreciation, bonds and bills: the finance beyond formula_finance.cpp.

#include "office/calc.h"

#include <algorithm>

namespace bro::office {

namespace {

using Args = std::span<Operand>;
constexpr CellError kNum = CellError::Num, kDiv = CellError::Div0;

// ---- days between dates ----------------------------------------------------------

struct Day {
    int y = 1900, m = 1, d = 1;
};
struct Dates {
    bool y1904;
    Day of(double serial) const {
        DateParts p;
        serialToDate(std::floor(serial), y1904, p);
        return {p.year, p.month, p.day};
    }
    double at(int y, int m, int d) const { return dateToSerial(y, m, d, y1904); }
    static bool leap(int y) { return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0; }
    static int length(int y, int m) {
        static constexpr int kDays[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
        return kDays[m - 1] + (m == 2 && leap(y) ? 1 : 0);
    }
    // `serial` moved by months, at the month's end when `end`.
    double months(double serial, int by, bool end) const {
        const Day d = of(serial);
        const int all = d.y * 12 + d.m - 1 + by, y = all / 12, m = all % 12 + 1;
        return at(y, m, end ? length(y, m) : std::min(d.d, length(y, m)));
    }
    bool monthEnd(double serial) const {
        const Day d = of(serial);
        return d.d == length(d.y, d.m);
    }
    // By basis: 0 US 30/360, 1 actual, 2 actual/360, 3 actual/365, 4 European 30/360.
    double between(double from, double to, int basis) const {
        if (basis != 0 && basis != 4) return to - from;
        Day a = of(from), b = of(to);
        if (basis == 4) {
            a.d = std::min(a.d, 30);
            b.d = std::min(b.d, 30);
        } else {
            const bool feb = a.m == 2 && monthEnd(from);
            if (feb && b.m == 2 && monthEnd(to)) b.d = 30;
            if (feb) a.d = 30;
            if (b.d == 31 && a.d >= 30) b.d = 30;
            if (a.d == 31) a.d = 30;
        }
        return (b.y - a.y) * 360.0 + (b.m - a.m) * 30.0 + (b.d - a.d);
    }
    double yearLength(double from, double to, int basis) const {
        if (basis == 0 || basis == 2 || basis == 4) return 360;
        if (basis == 3) return 365;
        const Day a = of(from), b = of(to);
        const bool within = b.y == a.y || (b.y == a.y + 1 && (b.m < a.m || (b.m == a.m && b.d <= a.d)));
        if (within) {
            if (a.y == b.y) return leap(a.y) ? 366 : 365;
            const bool has = (leap(a.y) && from <= at(a.y, 2, 29)) || (leap(b.y) && to >= at(b.y, 2, 29));
            return has ? 366 : 365;
        }
        double days = 0;
        for (int y = a.y; y <= b.y; ++y) days += leap(y) ? 366 : 365;
        return days / (b.y - a.y + 1);
    }
    double years(double from, double to, int basis) const { return between(from, to, basis) / yearLength(from, to, basis); }
};

bool basisOf(Args a, size_t i, int& basis) {
    const double b = std::trunc(numArg(a, i));
    basis = static_cast<int>(b);
    return b >= 0 && b <= 4;
}

// ---- coupons -------------------------------------------------------------------

struct Coupons {
    double before = 0, after = 0;  // the coupon dates around the settlement
    double count = 0;              // to be paid after it
    double length = 0;             // of the period, in days
    double run = 0, left = 0;      // days of it past, and to come
};

bool couponsOf(const Dates& k, double settle, double mature, double freq, int basis, Coupons& c) {
    settle = std::floor(settle);
    mature = std::floor(mature);
    if (settle >= mature || settle < 1 || (freq != 1 && freq != 2 && freq != 4)) return false;
    const int step = 12 / static_cast<int>(freq);
    const bool end = k.monthEnd(mature);
    const Day a = k.of(settle), b = k.of(mature);
    int n = std::max(0, ((b.y - a.y) * 12 + b.m - a.m) / step - 1);
    while (k.months(mature, -(n + 1) * step, end) > settle) ++n;
    c.count = n + 1;
    c.after = k.months(mature, -n * step, end);
    c.before = k.months(mature, -(n + 1) * step, end);
    c.length = basis == 1 ? c.after - c.before : basis == 3 ? 365 / freq : 360 / freq;
    c.run = k.between(c.before, settle, basis);
    c.left = basis == 0 || basis == 4 ? c.length - c.run : c.after - settle;
    return true;
}

enum class Coup { Past, Period, ToNext, Next, Count, Last };
template <Coup What>
Operand coupon(Calc& calc, Args a) {  // (settlement, maturity, frequency, basis)
    int basis;
    Coupons c;
    if (!basisOf(a, 3, basis) || !couponsOf({calc.book.date1904}, numArg(a, 0), numArg(a, 1), std::trunc(numArg(a, 2)), basis, c)) return kNum;
    switch (What) {
        case Coup::Past: return c.run;
        case Coup::Period: return c.length;
        case Coup::ToNext: return c.left;
        case Coup::Next: return c.after;
        case Coup::Count: return c.count;
        case Coup::Last: return c.before;
    }
    return kNum;
}

double priceOf(const Coupons& c, double rate, double yield, double redeem, double freq) {
    const double pay = 100 * rate / freq, part = c.left / c.length, owed = pay * c.run / c.length;
    if (c.count == 1) return (redeem + pay) / (1 + part * yield / freq) - owed;
    const double g = 1 + yield / freq;
    double sum = redeem / std::pow(g, c.count - 1 + part);
    for (double k = 0; k < c.count; ++k) sum += pay / std::pow(g, k + part);
    return sum - owed;
}

Operand price(Calc& calc, Args a) {  // (settlement, maturity, rate, yield, redemption, frequency, basis)
    int basis;
    Coupons c;
    const double freq = std::trunc(numArg(a, 5));
    if (!basisOf(a, 6, basis) || numArg(a, 2) < 0 || numArg(a, 3) < 0 || numArg(a, 4) <= 0) return kNum;
    if (!couponsOf({calc.book.date1904}, numArg(a, 0), numArg(a, 1), freq, basis, c)) return kNum;
    return priceOf(c, numArg(a, 2), numArg(a, 3), numArg(a, 4), freq);
}
Operand yield(Calc& calc, Args a) {  // (settlement, maturity, rate, price, redemption, frequency, basis)
    int basis;
    Coupons c;
    const double freq = std::trunc(numArg(a, 5)), want = numArg(a, 3);
    if (!basisOf(a, 6, basis) || numArg(a, 2) < 0 || want <= 0 || numArg(a, 4) <= 0) return kNum;
    if (!couponsOf({calc.book.date1904}, numArg(a, 0), numArg(a, 1), freq, basis, c)) return kNum;
    double lo = -0.99 * freq, hi = 1;
    while (priceOf(c, numArg(a, 2), hi, numArg(a, 4), freq) > want && hi < 1e6) hi *= 2;
    for (int i = 0; i < 200 && hi - lo > 1e-15; ++i) {
        const double mid = (lo + hi) / 2;
        (priceOf(c, numArg(a, 2), mid, numArg(a, 4), freq) > want ? lo : hi) = mid;
    }
    return (lo + hi) / 2;
}

template <bool Modified>
Operand duration(Calc& calc, Args a) {  // (settlement, maturity, rate, yield, frequency, basis)
    int basis;
    Coupons c;
    const double rate = numArg(a, 2), y = numArg(a, 3), freq = std::trunc(numArg(a, 4));
    if (!basisOf(a, 5, basis) || rate < 0 || y < 0 || !couponsOf({calc.book.date1904}, numArg(a, 0), numArg(a, 1), freq, basis, c)) return kNum;
    const double g = 1 + y / freq, part = c.left / c.length;
    double sum = 0, weighed = 0;
    for (double k = 0; k < c.count; ++k) {
        const double t = k + part, pv = (100 * rate / freq + (k + 1 == c.count ? 100 : 0)) / std::pow(g, t);
        sum += pv;
        weighed += t * pv;
    }
    const double d = weighed / sum / freq;
    return Modified ? d / g : d;
}

// ---- bills and discounts -----------------------------------------------------------

// Those of (settlement, maturity, x, y, basis) that need only the time between.
enum class Bill { Disc, IntRate, Received, PriceDisc, YieldDisc };
template <Bill What>
Operand bill(Calc& calc, Args a) {
    int basis;
    const double from = std::floor(numArg(a, 0)), to = std::floor(numArg(a, 1)), x = numArg(a, 2), y = numArg(a, 3);
    if (!basisOf(a, 4, basis) || from >= to || x <= 0 || y <= 0) return kNum;
    const double t = Dates{calc.book.date1904}.years(from, to, basis);
    switch (What) {
        case Bill::Disc: return (y - x) / y / t;               // (price, redemption)
        case Bill::IntRate: return (y - x) / x / t;            // (invested, redemption)
        case Bill::Received: return x / (1 - y * t);           // (invested, discount)
        case Bill::PriceDisc: return y - x * y * t;            // (discount, redemption)
        case Bill::YieldDisc: return (y - x) / x / t;          // (price, redemption)
    }
    return kNum;
}

template <bool Yield>
Operand atMaturity(Calc& calc, Args a) {  // (settlement, maturity, issue, rate, yield or price, basis)
    int basis;
    const double s = std::floor(numArg(a, 0)), m = std::floor(numArg(a, 1)), i = std::floor(numArg(a, 2)), rate = numArg(a, 3), x = numArg(a, 4);
    if (!basisOf(a, 5, basis) || s >= m || i > s || rate < 0 || x < 0) return kNum;
    const Dates k{calc.book.date1904};
    const double year = k.yearLength(i, m, basis), im = k.between(i, m, basis) / year, is = k.between(i, s, basis) / year, sm = k.between(s, m, basis) / year;
    if (Yield) return ((1 + im * rate) / (x / 100 + is * rate) - 1) / sm;
    return (100 + im * rate * 100) / (1 + sm * x) - is * rate * 100;
}

enum class TBill { Equivalent, Price, Yield };
template <TBill What>
Operand tBill(Calc& calc, Args a) {
    const double from = std::floor(numArg(a, 0)), to = std::floor(numArg(a, 1)), x = numArg(a, 2), n = to - from;
    const Dates k{calc.book.date1904};
    if (x <= 0 || n <= 0 || to > k.months(from, 12, false)) return kNum;
    if (What == TBill::Price) return 100 * (1 - x * n / 360);
    if (What == TBill::Yield) return (100 - x) / x * 360 / n;
    if (n <= 182) return 365 * x / (360 - x * n);
    const double p = 1 - x * n / 360, t = n / (n > 365 ? 366.0 : 365.0);
    return (-2 * t + 2 * std::sqrt(t * t - (2 * t - 1) * (1 - 1 / p))) / (2 * t - 1);
}

Operand accrued(Calc& calc, Args a) {  // (issue, first interest, settlement, rate, par, frequency, basis, from issue)
    int basis;
    const double issue = std::floor(numArg(a, 0)), first = std::floor(numArg(a, 1)), settle = std::floor(numArg(a, 2));
    const double rate = numArg(a, 3), par = numArg(a, 4, 1000), freq = std::trunc(numArg(a, 5));
    if (!basisOf(a, 6, basis) || rate <= 0 || par <= 0 || issue >= settle || (freq != 1 && freq != 2 && freq != 4)) return kNum;
    const Dates k{calc.book.date1904};
    const bool end = k.monthEnd(first);
    const int step = 12 / static_cast<int>(freq);
    // Whole and part periods, back from the settlement to where it starts.
    const double from = given(a, 7) && numArg(a, 7) == 0 && settle > first ? first : issue;
    int n = 0;
    while (k.months(first, n * step, end) < settle) ++n;
    while (k.months(first, (n - 1) * step, end) >= settle) --n;
    double periods = 0;
    for (double upper = settle; upper > from;) {
        const double lo = k.months(first, --n * step, end), hi = k.months(first, (n + 1) * step, end), start = std::max(lo, from);
        const double length = basis == 1 ? hi - lo : basis == 3 ? 365 / freq : 360 / freq;
        periods += start == lo && upper == hi ? 1 : k.between(start, upper, basis) / length;
        upper = start;
    }
    return par * rate / freq * periods;
}

// ---- depreciation --------------------------------------------------------------

Operand fixedBalance(Calc&, Args a) {  // DB(cost, salvage, life, period, months)
    const double cost = numArg(a, 0), salvage = numArg(a, 1), life = std::trunc(numArg(a, 2)), period = std::trunc(numArg(a, 3)), months = std::trunc(numArg(a, 4, 12));
    if (cost < 0 || salvage < 0 || life <= 0 || period < 1 || months < 1 || months > 12 || period > life + (months < 12 ? 1 : 0)) return kNum;
    if (cost == 0) return 0.0;
    const double rate = std::round((1 - std::pow(salvage / cost, 1 / life)) * 1000) / 1000;
    double gone = cost * rate * months / 12, now = gone;
    for (double p = 2; p <= period; ++p) {
        now = (cost - gone) * rate * (p > life ? (12 - months) / 12 : 1);
        gone += now;
    }
    return now;
}

double doubleBalance(double cost, double salvage, double life, double period, double factor) {
    const double rate = std::min(1.0, factor / life);
    const double before = rate >= 1 ? (period <= 1 ? cost : 0) : cost * std::pow(1 - rate, period - 1);
    const double after = std::max(salvage, before * (1 - rate));
    return std::max(0.0, before - after);
}

Operand variable(Calc&, Args a) {  // VDB(cost, salvage, life, from, to, factor, never straight)
    const double cost = numArg(a, 0), salvage = numArg(a, 1), life = numArg(a, 2), from = numArg(a, 3), to = numArg(a, 4), factor = numArg(a, 5, 2);
    if (cost < 0 || salvage < 0 || life <= 0 || from < 0 || to < from || to > life || factor <= 0) return kNum;
    const bool never = numArg(a, 6) != 0;
    double value = cost, sum = 0;
    bool straight = false;
    double even = 0;
    for (double p = 0; p < to; ++p) {  // the part of each period from p to p+1 that counts
        double d = std::min(value * std::min(1.0, factor / life), std::max(0.0, value - salvage));
        if (!never) {
            if (!straight && life - p > 0) even = std::max(0.0, value - salvage) / (life - p);
            if (straight || even > d) {
                straight = true;
                d = std::min(even, std::max(0.0, value - salvage));
            }
        }
        const double part = std::min(p + 1, to) - std::max(p, from);
        if (part > 0) sum += d * part;
        value -= d;
    }
    return sum;
}

template <bool Degressive>
Operand frenchDepreciation(Calc& calc, Args a) {  // (cost, bought, first period, salvage, period, rate, basis)
    int basis;
    const double cost = numArg(a, 0), bought = std::floor(numArg(a, 1)), first = std::floor(numArg(a, 2)), salvage = numArg(a, 3);
    const double period = std::trunc(numArg(a, 4)), rate = numArg(a, 5);
    if (!basisOf(a, 6, basis) || basis == 2 || cost <= 0 || bought > first || salvage < 0 || salvage > cost || period < 0 || rate <= 0) return kNum;
    const double part = Dates{calc.book.date1904}.years(bought, first, basis);
    if (!Degressive) {
        const double whole = cost * rate, start = part * rate * cost, all = cost - salvage;
        if (period == 0) return std::min(start == 0 ? whole : start, all);
        const double before = start == 0 ? whole * period : start + whole * (period - 1);
        return std::clamp(all - before, 0.0, whole);
    }
    const double life = 1 / rate, factor = life < 3 ? 1 : life < 5 ? 1.5 : life <= 6 ? 2 : 2.5, r = rate * factor;
    double value = cost, now = std::round(part * r * cost);
    value -= now;
    double left = value - salvage;
    for (double p = 0; p < period; ++p) {
        now = std::round(r * value);
        left -= now;
        if (left < 0) return period - p <= 2 ? std::round(value * 0.5) : 0.0;
        value -= now;
    }
    return now;
}

// ---- loans ---------------------------------------------------------------------

template <bool Principal>
Operand cumulative(Calc& calc, Args a) {  // (rate, periods, present value, first, last, due)
    const double rate = numArg(a, 0), n = numArg(a, 1), pv = numArg(a, 2), from = std::ceil(numArg(a, 3)), to = std::floor(numArg(a, 4)), due = numArg(a, 5);
    if (rate <= 0 || n <= 0 || pv <= 0 || from < 1 || to < from || to > n || (due != 0 && due != 1)) return kNum;
    double sum = 0;
    const FunctionEntry* f = findFunction(Principal ? "PPMT" : "IPMT");
    for (double p = from; p <= to; ++p) {
        std::vector<Operand> args{Operand(rate), Operand(p), Operand(n), Operand(pv), Operand(0.0), Operand(due)};
        const Operand v = f->body(calc, args);
        if (v.isError()) return v;
        sum += v.one.num;
    }
    return sum;
}

Operand modifiedReturn(Calc& calc, Args a) {  // MIRR(values, finance rate, reinvest rate)
    std::vector<double> v;
    if (const Scalar bad = numbersOf(calc, a.first(1), v); bad.isError()) return bad;
    const double pay = numArg(a, 1), earn = numArg(a, 2), n = static_cast<double>(v.size());
    double in = 0, out = 0;
    for (size_t i = 0; i < v.size(); ++i) {
        if (v[i] > 0) in += v[i] * std::pow(1 + earn, n - 1 - static_cast<double>(i));
        else out += v[i] / std::pow(1 + pay, static_cast<double>(i));
    }
    if (in == 0 || out == 0 || n < 2) return kDiv;
    return std::pow(-in / out, 1 / (n - 1)) - 1;
}

const FunctionEntry kBonds[] = {
    {"COUPDAYBS", {"nnnn", 3, 4, false}, coupon<Coup::Past>},
    {"COUPDAYS", {"nnnn", 3, 4, false}, coupon<Coup::Period>},
    {"COUPDAYSNC", {"nnnn", 3, 4, false}, coupon<Coup::ToNext>},
    {"COUPNCD", {"nnnn", 3, 4, false}, coupon<Coup::Next>},
    {"COUPNUM", {"nnnn", 3, 4, false}, coupon<Coup::Count>},
    {"COUPPCD", {"nnnn", 3, 4, false}, coupon<Coup::Last>},
    {"PRICE", {"nnnnnnn", 6, 7, false}, price},
    {"YIELD", {"nnnnnnn", 6, 7, false}, yield},
    {"DURATION", {"nnnnnn", 5, 6, false}, duration<false>},
    {"MDURATION", {"nnnnnn", 5, 6, false}, duration<true>},
    {"DISC", {"nnnnn", 4, 5, false}, bill<Bill::Disc>},
    {"INTRATE", {"nnnnn", 4, 5, false}, bill<Bill::IntRate>},
    {"RECEIVED", {"nnnnn", 4, 5, false}, bill<Bill::Received>},
    {"PRICEDISC", {"nnnnn", 4, 5, false}, bill<Bill::PriceDisc>},
    {"YIELDDISC", {"nnnnn", 4, 5, false}, bill<Bill::YieldDisc>},
    {"PRICEMAT", {"nnnnnn", 5, 6, false}, atMaturity<false>},
    {"YIELDMAT", {"nnnnnn", 5, 6, false}, atMaturity<true>},
    {"TBILLEQ", {"nnn", 3, 3, false}, tBill<TBill::Equivalent>},
    {"TBILLPRICE", {"nnn", 3, 3, false}, tBill<TBill::Price>},
    {"TBILLYIELD", {"nnn", 3, 3, false}, tBill<TBill::Yield>},
    {"ACCRINT", {"nnnnnnnb", 6, 8, false}, accrued},
    {"ACCRINTM", {"nnnnn", 3, 5, false}, [](Calc& c, Args a) -> Operand {
         int basis;
         const double from = std::floor(numArg(a, 0)), to = std::floor(numArg(a, 1)), rate = numArg(a, 2), par = numArg(a, 3, 1000);
         if (!basisOf(a, 4, basis) || rate <= 0 || par <= 0 || from >= to) return kNum;
         return par * rate * Dates{c.book.date1904}.years(from, to, basis);
     }},
    {"DB", {"nnnnn", 4, 5, false}, fixedBalance},
    {"DDB", {"nnnnn", 4, 5, false}, [](Calc&, Args a) -> Operand {
         const double life = numArg(a, 2), period = numArg(a, 3), factor = numArg(a, 4, 2);
         if (numArg(a, 0) < 0 || numArg(a, 1) < 0 || life <= 0 || period <= 0 || period > life || factor <= 0) return kNum;
         return doubleBalance(numArg(a, 0), numArg(a, 1), life, period, factor);
     }},
    {"VDB", {"nnnnnnb", 5, 7, false}, variable},
    {"SYD", {"nnnn", 4, 4, false}, [](Calc&, Args a) -> Operand {
         const double life = numArg(a, 2), period = numArg(a, 3);
         if (life <= 0 || period < 1 || period > life) return kNum;
         return (numArg(a, 0) - numArg(a, 1)) * (life - period + 1) * 2 / (life * (life + 1));
     }},
    {"AMORLINC", {"nnnnnnn", 6, 7, false}, frenchDepreciation<false>},
    {"AMORDEGRC", {"nnnnnnn", 6, 7, false}, frenchDepreciation<true>},
    {"CUMIPMT", {"nnnnnn", 6, 6, false}, cumulative<false>},
    {"CUMPRINC", {"nnnnnn", 6, 6, false}, cumulative<true>},
    {"MIRR", {"rnn", 3, 3, false}, modifiedReturn},
    {"ISPMT", {"nnnn", 4, 4, false}, [](Calc&, Args a) -> Operand {
         return numArg(a, 2) == 0 ? Operand(kDiv) : Operand(numArg(a, 3) * numArg(a, 0) * (numArg(a, 1) / numArg(a, 2) - 1));
     }},
    {"PDURATION", {"nnn", 3, 3, false}, [](Calc&, Args a) -> Operand {
         if (numArg(a, 0) <= 0 || numArg(a, 1) <= 0 || numArg(a, 2) <= 0) return kNum;
         return std::log(numArg(a, 2) / numArg(a, 1)) / std::log1p(numArg(a, 0));
     }},
    {"RRI", {"nnn", 3, 3, false}, [](Calc&, Args a) -> Operand {
         return numArg(a, 0) <= 0 || numArg(a, 1) == 0 ? Operand(kNum) : Operand(std::pow(numArg(a, 2) / numArg(a, 1), 1 / numArg(a, 0)) - 1);
     }},
    {"FVSCHEDULE", {"nr", 2, 2, false}, [](Calc& c, Args a) -> Operand {
         std::vector<double> v;
         if (const Scalar bad = numbersOf(c, a.subspan(1), v); bad.isError()) return bad;
         double sum = numArg(a, 0);
         for (const double r : v) sum *= 1 + r;
         return sum;
     }},
    {"DOLLARDE", {"nn", 2, 2, false}, [](Calc&, Args a) -> Operand {
         const double x = numArg(a, 0), f = std::trunc(numArg(a, 1));
         if (f < 0) return kNum;
         if (f < 1) return kDiv;
         const double whole = std::trunc(x);
         return whole + (x - whole) * std::pow(10, std::ceil(std::log10(f))) / f;
     }},
    {"DOLLARFR", {"nn", 2, 2, false}, [](Calc&, Args a) -> Operand {
         const double x = numArg(a, 0), f = std::trunc(numArg(a, 1));
         if (f < 0) return kNum;
         if (f < 1) return kDiv;
         const double whole = std::trunc(x);
         return whole + (x - whole) * f / std::pow(10, std::ceil(std::log10(f)));
     }},
};

}  // namespace

std::span<const FunctionEntry> bondFunctions() { return kBonds; }

}  // namespace bro::office
