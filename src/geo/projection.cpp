#include "geo/projection.h"

#include "geo/crs.h"

#include <algorithm>

namespace bro::geo {

namespace {

using Kind = Projection::Kind;

constexpr double kHalf = kPi / 2;
constexpr double kMercatorEdge = 85.0511287798066 * kRad;  // where its world is a square

struct Named {
    const char* name;
    Kind kind;
    double horizon;
};
constexpr Named kNamed[] = {
    {"plane", Kind::Plane, 0},
    {"mercator", Kind::Mercator, 0},
    {"transverseMercator", Kind::TransverseMercator, 80},
    {"utm", Kind::TransverseMercator, 80},
    {"equirectangular", Kind::Equirectangular, 0},
    {"albers", Kind::Albers, 0},
    {"lambertConformal", Kind::LambertConformal, 0},
    {"equalEarth", Kind::EqualEarth, 0},
    {"naturalEarth", Kind::NaturalEarth, 0},
    {"robinson", Kind::Robinson, 0},
    {"orthographic", Kind::Orthographic, 90},
    {"azimuthalEqualArea", Kind::AzimuthalEqualArea, 179.999},
    {"azimuthalEquidistant", Kind::AzimuthalEquidistant, 179.999},
    {"stereographic", Kind::Stereographic, 142},
    {"gnomonic", Kind::Gnomonic, 60},
};

double tany(double p) { return std::tan((kHalf + p) / 2); }
double asin1(double v) { return std::asin(std::clamp(v, -1.0, 1.0)); }
double sign(double v) { return v > 0 ? 1 : v < 0 ? -1 : 0; }

// Robinson's table, every five degrees: a parallel's length and its height.
constexpr double kLong[19] = {1, 0.9986, 0.9954, 0.99, 0.9822, 0.973, 0.96, 0.9427, 0.9216, 0.8962,
                              0.8679, 0.835, 0.7986, 0.7597, 0.7186, 0.6732, 0.6213, 0.5722, 0.5322};
constexpr double kHigh[19] = {0, 0.062, 0.124, 0.186, 0.248, 0.31, 0.372, 0.434, 0.4958, 0.5571,
                              0.6176, 0.6769, 0.7346, 0.7903, 0.8435, 0.8936, 0.9394, 0.9761, 1};
/// A cubic through the table; `odd` mirrors it below the equator with its sign.
double table(const double* t, bool odd, double p) {
    const double x = std::min(std::fabs(p) * kDeg / 5, 18.0);
    const int i = std::min(static_cast<int>(x), 17);
    const double u = x - i;
    const double a = i ? t[i - 1] : odd ? -t[1] : t[1], b = t[i], c = t[i + 1], d = i < 17 ? t[i + 2] : 2 * t[18] - t[17];
    const double v = b + 0.5 * u * (c - a + u * (2 * a - 5 * b + 4 * c - d + u * (3 * (b - c) + d - a)));
    return odd && p < 0 ? -v : v;
}

double naturalHeight(double p) {
    const double p2 = p * p, p4 = p2 * p2;
    return p * (1.007226 + p2 * (0.015085 + p4 * (-0.044475 + 0.028874 * p2 - 0.005916 * p4)));
}
double naturalLength(double p) {
    const double p2 = p * p, p4 = p2 * p2;
    return 0.8707 - 0.131979 * p2 + p4 * (-0.013791 + p4 * (0.003971 * p2 - 0.001529 * p4));
}
/// The latitude whose height is `y`, of one that rises with it.
template <class F>
double solve(F&& height, double y) {
    double a = -kHalf, b = kHalf;
    for (int i = 0; i < 52; ++i) {
        const double m = (a + b) / 2;
        (height(m) < y ? a : b) = m;
    }
    return (a + b) / 2;
}

}  // namespace

bool Projection::kindOf(std::string_view name, Kind& out) {
    for (const Named& n : kNamed)
        if (name == n.name) {
            out = n.kind;
            return true;
        }
    return false;
}

std::string Projection::names() {
    std::string s;
    for (const Named& n : kNamed) (s += s.empty() ? "'" : ", '").append(n.name) += '\'';
    return s;
}

void Projection::ready() {
    if (horizon <= 0)
        for (const Named& n : kNamed)
            if (n.kind == kind) horizon = n.horizon;
    cosHorizon_ = std::cos(horizon * kRad);
    cp_ = std::cos(rotate[1] * kRad), sp_ = std::sin(rotate[1] * kRad);
    cg_ = std::cos(rotate[2] * kRad), sg_ = std::sin(rotate[2] * kRad);
    double p0 = parallels[0] * kRad, p1 = parallels[1] * kRad;
    if (kind == Kind::Albers) {
        n_ = (std::sin(p0) + std::sin(p1)) / 2;
        if (std::fabs(n_) < 1e-6) n_ = 1e-6;
        c_ = 1 + std::sin(p0) * (2 * n_ - std::sin(p0));
        r0_ = std::sqrt(std::max(c_, 0.0)) / n_;
    } else if (kind == Kind::LambertConformal) {
        p0 = std::clamp(p0, -1.5, 1.5), p1 = std::clamp(p1, -1.5, 1.5);
        n_ = std::fabs(p0 - p1) < 1e-9 ? std::sin(p0) : std::log(std::cos(p0) / std::cos(p1)) / std::log(tany(p1) / tany(p0));
        if (std::fabs(n_) < 1e-6) n_ = 1e-6;
        c_ = std::cos(p0) * std::pow(tany(p0), n_) / n_;
    }
    off_ = {};
    if (kind != Kind::Plane) off_ = raw(centre.x * kRad, centre.y * kRad);
    else off_ = centre;
}

Pt Projection::raw(double l, double p) const {
    switch (kind) {
        case Kind::Plane: return {l, p};
        case Kind::Mercator:
            p = std::clamp(p, -kMercatorEdge, kMercatorEdge);
            return {l, std::log(tany(p))};
        case Kind::TransverseMercator: return {std::atanh(std::clamp(std::cos(p) * std::sin(l), -0.9999999, 0.9999999)), std::atan2(std::sin(p), std::cos(p) * std::cos(l))};
        case Kind::Equirectangular: return {l, p};
        case Kind::Albers: {
            const double r = std::sqrt(std::max(c_ - 2 * n_ * std::sin(p), 0.0)) / n_;
            return {r * std::sin(l * n_), r0_ - r * std::cos(l * n_)};
        }
        case Kind::LambertConformal: {
            // The far pole is infinitely far: up to ten degrees from it.
            p = n_ > 0 ? std::clamp(p, -80 * kRad, kHalf) : std::clamp(p, -kHalf, 80 * kRad);
            const double r = kHalf - std::fabs(p) < 1e-9 ? 0 : c_ / std::pow(tany(p), n_);
            return {r * std::sin(n_ * l), c_ - r * std::cos(n_ * l)};
        }
        case Kind::EqualEarth: return equalEarth(l, p);
        case Kind::NaturalEarth: return {l * naturalLength(p), naturalHeight(p)};
        case Kind::Robinson: return {0.8487 * l * table(kLong, false, p), 1.3523 * table(kHigh, true, p)};
        default: break;
    }
    const double cc = std::cos(l) * std::cos(p);
    double k = 1;
    if (kind == Kind::AzimuthalEqualArea) k = std::sqrt(2 / std::max(1 + cc, 1e-12));
    else if (kind == Kind::Stereographic) k = 1 / std::max(1 + cc, 1e-9);
    else if (kind == Kind::Gnomonic) k = 1 / std::max(cc, 1e-9);
    else if (kind == Kind::AzimuthalEquidistant) {
        const double c = std::acos(std::clamp(cc, -1.0, 1.0));
        k = c < 1e-9 ? 1 : c / std::max(std::sin(c), 1e-12);
    }
    return {k * std::cos(p) * std::sin(l), k * std::sin(p)};
}

bool Projection::rawBack(Pt q, double& l, double& p) const {
    constexpr double kSlack = 1e-9;
    switch (kind) {
        case Kind::Mercator:
            l = q.x, p = 2 * std::atan(std::exp(q.y)) - kHalf;
            break;
        case Kind::TransverseMercator:
            l = std::atan2(std::sinh(q.x), std::cos(q.y)), p = asin1(std::sin(q.y) / std::cosh(q.x));
            return std::fabs(q.y) <= kPi;
        case Kind::Equirectangular: l = q.x, p = q.y; break;
        case Kind::Albers:
        case Kind::LambertConformal: {
            const double top = kind == Kind::Albers ? r0_ : c_, y = top - q.y;
            l = std::atan2(q.x, std::fabs(y)) * (y < 0 ? -1 : 1);
            if (y * n_ < 0) l -= kPi * (q.x < 0 ? -1 : 1) * sign(y);
            l /= n_;
            if (kind == Kind::Albers) {
                const double s = (c_ - (q.x * q.x + y * y) * n_ * n_) / (2 * n_);
                if (std::fabs(s) > 1 + kSlack) return false;
                p = asin1(s);
            } else {
                const double r = sign(n_) * std::hypot(q.x, y);
                p = r == 0 ? sign(n_) * kHalf : 2 * std::atan(std::pow(c_ / r, 1 / n_)) - kHalf;
            }
            break;
        }
        case Kind::EqualEarth:
            if (std::fabs(q.y) > equalEarth(0, kHalf).y + kSlack) return false;
            equalEarthBack(q.x, q.y, l, p);
            break;
        case Kind::NaturalEarth:
            if (std::fabs(q.y) > naturalHeight(kHalf) + kSlack) return false;
            p = solve(naturalHeight, q.y);
            l = q.x / naturalLength(p);
            break;
        case Kind::Robinson:
            if (std::fabs(q.y) > 1.3523 + kSlack) return false;
            p = solve([](double v) { return 1.3523 * table(kHigh, true, v); }, q.y);
            l = q.x / (0.8487 * table(kLong, false, p));
            break;
        default: {
            const double z = std::hypot(q.x, q.y);
            double c = z;
            if (kind == Kind::Orthographic) {
                if (z > 1 + kSlack) return false;
                c = asin1(z);
            } else if (kind == Kind::AzimuthalEqualArea) {
                if (z > 2 + kSlack) return false;
                c = 2 * asin1(z / 2);
            } else if (kind == Kind::Stereographic) c = 2 * std::atan(z);
            else if (kind == Kind::Gnomonic) c = std::atan(z);
            if (c > kPi + kSlack) return false;
            l = z == 0 ? 0 : std::atan2(q.x * std::sin(c), z * std::cos(c));
            p = z == 0 ? 0 : asin1(q.y * std::sin(c) / z);
        }
    }
    return std::fabs(l) <= kPi + 1e-6 && std::fabs(p) <= kHalf + 1e-6;
}

Pt Projection::turn(Pt q) const {
    double l = q.x * kRad + rotate[0] * kRad;
    const double p = std::clamp(q.y, -90.0, 90.0) * kRad;
    if (std::fabs(l) > kPi + 1e-12) l -= std::round(l / (2 * kPi)) * 2 * kPi;  // 180 and -180 stay as they are
    l = std::clamp(l, -kPi, kPi);
    if (sp_ == 0 && cp_ == 1 && sg_ == 0 && cg_ == 1) return {l, p};
    const double x = std::cos(l) * std::cos(p), y = std::sin(l) * std::cos(p), z = std::sin(p), k = z * cp_ + x * sp_;
    return {std::atan2(y * cg_ - k * sg_, x * cp_ - z * sp_), asin1(k * cg_ + y * sg_)};
}

Pt Projection::turnBack(Pt t) const {
    const double x = std::cos(t.x) * std::cos(t.y), y = std::sin(t.x) * std::cos(t.y), z = std::sin(t.y), k = z * cg_ - y * sg_;
    const double l = std::atan2(y * cg_ + z * sg_, x * cp_ + k * sp_) - rotate[0] * kRad;
    return {std::remainder(l, 2 * kPi) * kDeg, asin1(k * cp_ - x * sp_) * kDeg};
}

Pt Projection::screen(double l, double p) const {
    const Pt q = raw(l, p);
    return {at.x + scale * (q.x - off_.x), at.y - scale * (q.y - off_.y)};
}

Pt Projection::forward(Pt q) const {
    if (kind == Kind::Plane) return screen(q.x, q.y);
    const Pt t = turn(q);
    return sees(t) ? screen(t.x, t.y) : Pt{kNaN, kNaN};
}

Pt Projection::back(Pt q) const {
    const Pt r{(q.x - at.x) / scale + off_.x, (at.y - q.y) / scale + off_.y};
    if (kind == Kind::Plane) return r;
    Pt t;
    return rawBack(r, t.x, t.y) ? turnBack(t) : Pt{kNaN, kNaN};
}

}  // namespace bro::geo
