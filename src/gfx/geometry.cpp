#include "gfx/geometry.h"

namespace bro::gfx {

RRect RRect::make(const Rect& rect, const Point (&in)[4]) {
    RRect out{rect, {}};
    if (rect.empty() || !rect.finite()) return out;
    const double w = rect.width(), h = rect.height();
    double scale = 1.0;
    for (int k = 0; k < 4; ++k) {
        const Point r = in[k];
        // A corner needs both of its radii.
        if (r.x > 0 && r.y > 0 && std::isfinite(r.x) && std::isfinite(r.y)) out.radii[k] = r;
    }
    auto fit = [&scale](double p, double q, double side) {
        if (p + q > side) scale = std::min(scale, side / (p + q));
    };
    fit(out.radii[0].x, out.radii[1].x, w);
    fit(out.radii[1].y, out.radii[2].y, h);
    fit(out.radii[2].x, out.radii[3].x, w);
    fit(out.radii[3].y, out.radii[0].y, h);
    if (scale < 1.0) {
        for (Point& r : out.radii) r = {static_cast<float>(r.x * scale), static_cast<float>(r.y * scale)};
    }
    return out;
}

float Matrix::maxScale() const {
    const float p = a * a + b * b, q = c * c + d * d, r = a * c + b * d;
    return std::sqrt((p + q) * 0.5f + std::sqrt((p - q) * (p - q) * 0.25f + r * r));
}

Matrix Matrix::operator*(const Matrix& m) const {
    if (!perspective() && !m.perspective()) {
        return {a * m.a + c * m.b, b * m.a + d * m.b, a * m.c + c * m.d, b * m.c + d * m.d,
                a * m.e + c * m.f + e, b * m.e + d * m.f + f};
    }
    return {a * m.a + c * m.b + e * m.g, b * m.a + d * m.b + f * m.g,
            a * m.c + c * m.d + e * m.h, b * m.c + d * m.d + f * m.h,
            a * m.e + c * m.f + e * m.i, b * m.e + d * m.f + f * m.i,
            g * m.a + h * m.b + i * m.g, g * m.c + h * m.d + i * m.h, g * m.e + h * m.f + i * m.i};
}

Matrix Matrix::inverse(bool* ok) const {
    const double A = a, B = b, C = c, D = d, E = e, F = f, G = g, H = h, I = i;
    const double det = A * (D * I - F * H) - C * (B * I - F * G) + E * (B * H - D * G);
    const bool good = det != 0 && std::isfinite(det) && std::isfinite(1.0 / det);
    if (ok) *ok = good;
    if (!good) return {};
    const double k = 1.0 / det;
    auto n = [k](double v) { return static_cast<float>(v * k); };
    if (!perspective()) return {n(D), n(-B), n(-C), n(A), n(C * F - D * E), n(B * E - A * F)};
    return {n(D * I - F * H), n(F * G - B * I), n(E * H - C * I), n(A * I - E * G), n(C * F - D * E),
            n(B * E - A * F), n(B * H - D * G), n(C * G - A * H), n(A * D - B * C)};
}

Rect Matrix::map(const Rect& r) const {
    if (isScaleTranslate()) {
        return Rect{a * r.left + e, d * r.top + f, a * r.right + e, d * r.bottom + f}.sorted();
    }
    const Point corner[4] = {{r.left, r.top}, {r.right, r.top}, {r.right, r.bottom}, {r.left, r.bottom}};
    Rect out{INFINITY, INFINITY, -INFINITY, -INFINITY};
    auto add = [&out](Point p) {
        out = {std::min(out.left, p.x), std::min(out.top, p.y), std::max(out.right, p.x), std::max(out.bottom, p.y)};
    };
    if (!perspective()) {
        for (Point p : corner) add(map(p));
        return out;
    }
    // Cut to the half plane before the eye.
    constexpr float kNear = 1.0f / 4096;
    for (int k = 0; k < 4; ++k) {
        const Point p = corner[k], q = corner[(k + 1) & 3];
        const float wp = g * p.x + h * p.y + i, wq = g * q.x + h * q.y + i;
        if (wp >= kNear) add(map(p));
        if ((wp >= kNear) != (wq >= kNear)) add(map(lerp(p, q, (kNear - wp) / (wq - wp))));
    }
    return out.right >= out.left ? out : Rect{};
}

} // namespace bro::gfx
