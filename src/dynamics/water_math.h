// Sines and such that are the same on every machine, which the library's are not.
#pragma once

#include <cmath>

namespace bro::dynamics::water {

inline double sineOf(double a) {
    constexpr double pi = 3.141592653589793;
    a -= 2 * pi * std::round(a / (2 * pi));
    if (a > pi / 2) a = pi - a;
    else if (a < -pi / 2) a = -pi - a;
    double s = 0;
    for (int i = 9; i > 0; i--) s = 1 - s * a * a / ((2.0 * i) * (2.0 * i + 1));
    return a * s;
}
inline double cosineOf(double a) { return sineOf(a + 1.5707963267948966); }
inline double fadeOf(double a) {   // e^-a, a >= 0
    if (a > 40) return 0;
    double e = 1;
    a /= 64;
    for (int i = 8; i > 0; i--) e = 1 - e * a / i;
    for (int i = 0; i < 6; i++) e *= e;
    return e;
}

}  // namespace bro::dynamics::water
