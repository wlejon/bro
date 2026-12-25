#pragma once

// Days and years between dates by the five ways bonds count them, for the
// functions of bonds (calc_bonds.cpp, calc_odd.cpp).

#include "office/calc.h"

#include <algorithm>

namespace bro::office {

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
        constexpr int kDays[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
        return kDays[m - 1] + (m == 2 && leap(y) ? 1 : 0);
    }
    /// `serial` moved by months, at the month's end when `end`.
    double months(double serial, int by, bool end) const {
        const Day d = of(serial);
        const int all = d.y * 12 + d.m - 1 + by, y = all / 12, m = all % 12 + 1;
        return at(y, m, end ? length(y, m) : std::min(d.d, length(y, m)));
    }
    bool monthEnd(double serial) const {
        const Day d = of(serial);
        return d.d == length(d.y, d.m);
    }
    /// By basis: 0 US 30/360, 1 actual, 2 actual/360, 3 actual/365, 4 European 30/360.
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
    /// The days of a coupon's period from `lo` to `hi`.
    static double period(double lo, double hi, double freq, int basis) { return basis == 1 ? hi - lo : basis == 3 ? 365 / freq : 360 / freq; }
};

/// The argument that says how days are counted; false for none of the five.
inline bool basisOf(std::span<Operand> a, size_t i, int& basis) {
    const double b = std::trunc(numArg(a, i));
    if (!(b >= 0 && b <= 4)) return false;
    basis = static_cast<int>(b);
    return true;
}

}  // namespace bro::office
