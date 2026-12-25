#include "gfx/path.h"

#include "util/from_chars.h"

#include <charconv>
#include <numbers>

namespace bro::gfx {

namespace {
constexpr float kPi = std::numbers::pi_v<float>;
}

void Path::open() {
    if (verbs_.empty() || verbs_.back() == Verb::Close) moveTo(start_);
}

Path& Path::moveTo(Point p) {
    // A move that nothing was drawn from is replaced.
    if (!verbs_.empty() && verbs_.back() == Verb::Move) {
        points_.back() = p;
    } else {
        verbs_.push_back(Verb::Move);
        points_.push_back(p);
    }
    start_ = p;
    return *this;
}

Path& Path::lineTo(Point p) {
    open();
    verbs_.push_back(Verb::Line);
    points_.push_back(p);
    return *this;
}

Path& Path::quadTo(Point c, Point p) {
    open();
    verbs_.push_back(Verb::Quad);
    points_.insert(points_.end(), {c, p});
    return *this;
}

Path& Path::cubicTo(Point c1, Point c2, Point p) {
    open();
    verbs_.push_back(Verb::Cubic);
    points_.insert(points_.end(), {c1, c2, p});
    return *this;
}

Path& Path::close() {
    if (!verbs_.empty() && verbs_.back() != Verb::Close) verbs_.push_back(Verb::Close);
    return *this;
}

Path& Path::addRect(const Rect& r) {
    moveTo(r.left, r.top);
    lineTo(r.right, r.top);
    lineTo(r.right, r.bottom);
    lineTo(r.left, r.bottom);
    return close();
}

Path& Path::addRRect(const RRect& r) {
    if (r.isRect()) return addRect(r.rect);
    const Rect& b = r.rect;
    const auto& q = r.radii;
    auto corner = [&](Point center, Point radius, float start) {
        if (radius.x <= 0 || radius.y <= 0) {
            lineTo(center);
        } else {
            arc({center.x - radius.x, center.y - radius.y, center.x + radius.x, center.y + radius.y}, start, kPi / 2);
        }
    };
    moveTo(b.left, b.bottom - q[3].y);
    corner({b.left + q[0].x, b.top + q[0].y}, q[0], kPi);
    corner({b.right - q[1].x, b.top + q[1].y}, q[1], 1.5f * kPi);
    corner({b.right - q[2].x, b.bottom - q[2].y}, q[2], 0);
    corner({b.left + q[3].x, b.bottom - q[3].y}, q[3], 0.5f * kPi);
    return close();
}

Path& Path::addOval(const Rect& r, bool counterClockwise) {
    moveTo(r.right, (r.top + r.bottom) * 0.5f);
    arc(r, 0, counterClockwise ? -2 * kPi : 2 * kPi);
    return close();
}

Path& Path::addPolygon(std::span<const Point> points, bool closed) {
    for (size_t k = 0; k < points.size(); ++k) k ? lineTo(points[k]) : moveTo(points[k]);
    if (closed && !points.empty()) close();
    return *this;
}

Path& Path::addPath(const Path& p, const Matrix& m, bool extend) {
    size_t at = 0;
    bool first = true;
    const std::vector<Point> own(p.points_);   // `p` may be this path
    const std::vector<Verb> verbs(p.verbs_);
    for (Verb v : verbs) {
        const Point* q = own.data() + at;
        switch (v) {
            case Verb::Move:
                if (extend && first && !verbs_.empty()) {
                    open();
                    if (points_.back() != m.map(q[0])) lineTo(m.map(q[0]));
                } else {
                    moveTo(m.map(q[0]));
                }
                at += 1;
                break;
            case Verb::Line: lineTo(m.map(q[0])); at += 1; break;
            case Verb::Quad: quadTo(m.map(q[0]), m.map(q[1])); at += 2; break;
            case Verb::Cubic: cubicTo(m.map(q[0]), m.map(q[1]), m.map(q[2])); at += 3; break;
            case Verb::Close: close(); break;
        }
        first = false;
    }
    return *this;
}

Path& Path::arc(const Rect& oval, float start, float sweep) {
    const Point c = oval.center();
    const double rx = oval.width() * 0.5, ry = oval.height() * 0.5;
    auto on = [&](double t) { return Point{float(c.x + rx * std::cos(t)), float(c.y + ry * std::sin(t))}; };
    const Point first = on(start);
    if (verbs_.empty()) {
        moveTo(first);
    } else {
        open();
        // Where it all but starts, the last point is taken for the start.
        const Point d = points_.back() - first;
        const float near = 1.0f / 4096 * std::max(1.0f, float(std::max(rx, ry)) / 256);
        if (std::fabs(d.x) > near || std::fabs(d.y) > near) lineTo(first);
    }
    if (!(std::fabs(sweep) > 0) || !std::isfinite(sweep) || !std::isfinite(start)) return *this;
    const int n = std::max(1, static_cast<int>(std::ceil(std::min(std::fabs(sweep), 64 * kPi) / (kPi / 4) - 1e-4f)));
    const double step = double(sweep) / n;
    const double k = 4.0 / 3.0 * std::tan(step / 4);
    for (int j = 0; j < n; ++j) {
        const double t0 = start + step * j, t1 = start + step * (j + 1);
        const double c0 = std::cos(t0), s0 = std::sin(t0), c1 = std::cos(t1), s1 = std::sin(t1);
        cubicTo({float(c.x + rx * (c0 - k * s0)), float(c.y + ry * (s0 + k * c0))},
                {float(c.x + rx * (c1 + k * s1)), float(c.y + ry * (s1 - k * c1))}, on(t1));
    }
    return *this;
}

Path& Path::arcTo(Point p1, Point p2, float radius) {
    if (verbs_.empty()) moveTo(p1);
    open();
    const Point p0 = points_.back();
    Point u = p0 - p1, v = p2 - p1;
    const float lu = u.length(), lv = v.length();
    if (!(radius > 0) || lu == 0 || lv == 0) return lineTo(p1);
    u = u * (1 / lu);
    v = v * (1 / lv);
    const float cosA = dot(u, v), sinA = cross(u, v);
    if (std::fabs(sinA) < 1e-6f) return lineTo(p1);
    // From the corner to where the circle touches: radius / tan(half the angle).
    const float dist = std::fabs(radius * (1 + cosA) / sinA);
    const Point t0 = p1 + u * dist;
    const Point inward = sinA > 0 ? Point{-u.y, u.x} : Point{u.y, -u.x};
    const Point c = t0 + inward * radius;
    const Point t1 = p1 + v * dist;
    const float a0 = std::atan2(t0.y - c.y, t0.x - c.x), a1 = std::atan2(t1.y - c.y, t1.x - c.x);
    float sweep = a1 - a0;
    if (sweep > kPi) sweep -= 2 * kPi;
    if (sweep < -kPi) sweep += 2 * kPi;
    lineTo(t0);
    return arc({c.x - radius, c.y - radius, c.x + radius, c.y + radius}, a0, sweep);
}

Path& Path::svgArcTo(Point radii, float rotation, bool large, bool sweep, Point to) {
    open();
    const Point from = points_.back();
    double rx = std::fabs(radii.x), ry = std::fabs(radii.y);
    if (from == to) return *this;
    if (rx == 0 || ry == 0) return lineTo(to);
    // SVG 1.1, F.6.5: from the two ends to the centre.
    const double phi = rotation * std::numbers::pi / 180, cp = std::cos(phi), sp = std::sin(phi);
    const double dx = (double(from.x) - to.x) / 2, dy = (double(from.y) - to.y) / 2;
    const double x1 = cp * dx + sp * dy, y1 = -sp * dx + cp * dy;
    const double lambda = x1 * x1 / (rx * rx) + y1 * y1 / (ry * ry);
    if (lambda > 1) rx *= std::sqrt(lambda), ry *= std::sqrt(lambda);
    const double den = rx * rx * y1 * y1 + ry * ry * x1 * x1;
    double k = den > 0 ? std::sqrt(std::max(0.0, (rx * rx * ry * ry - den) / den)) : 0;
    if (large == sweep) k = -k;
    const double cxp = k * rx * y1 / ry, cyp = -k * ry * x1 / rx;
    const double cx = cp * cxp - sp * cyp + (double(from.x) + to.x) / 2;
    const double cy = sp * cxp + cp * cyp + (double(from.y) + to.y) / 2;
    const double a0 = std::atan2((y1 - cyp) / ry, (x1 - cxp) / rx);
    double da = std::atan2((-y1 - cyp) / ry, (-x1 - cxp) / rx) - a0;
    if (sweep && da < 0) da += 2 * std::numbers::pi;
    if (!sweep && da > 0) da -= 2 * std::numbers::pi;
    if (!std::isfinite(cx) || !std::isfinite(cy) || !std::isfinite(da)) return lineTo(to);
    const int n = std::max(1, static_cast<int>(std::ceil(std::fabs(da) / (std::numbers::pi / 4) - 1e-6)));
    const double step = da / n, t = 4.0 / 3.0 * std::tan(step / 4);
    auto at = [&](double x, double y) {
        x *= rx;
        y *= ry;
        return Point{float(cx + cp * x - sp * y), float(cy + sp * x + cp * y)};
    };
    for (int j = 0; j < n; ++j) {
        const double t0 = a0 + step * j, t1 = a0 + step * (j + 1);
        const double c0 = std::cos(t0), s0 = std::sin(t0), c1 = std::cos(t1), s1 = std::sin(t1);
        cubicTo(at(c0 - t * s0, s0 + t * c0), at(c1 + t * s1, s1 - t * c1), j + 1 == n ? to : at(c1, s1));
    }
    return *this;
}

Path Path::transformed(const Matrix& m) const {
    Path out;
    out.rule = rule;
    out.verbs_ = verbs_;
    out.points_.reserve(points_.size());
    for (Point p : points_) out.points_.push_back(m.map(p));
    out.start_ = m.map(start_);
    return out;
}

bool Path::finite() const {
    float acc = 0;
    for (Point p : points_) acc *= p.x, acc *= p.y;   // 0, or NaN once any is not finite
    return acc == 0;
}

Rect Path::controlBounds() const {
    if (points_.empty()) return {};
    Rect r{points_[0].x, points_[0].y, points_[0].x, points_[0].y};
    for (Point p : points_) {
        r = {std::min(r.left, p.x), std::min(r.top, p.y), std::max(r.right, p.x), std::max(r.bottom, p.y)};
    }
    return r;
}

Rect Path::bounds() const {
    if (points_.empty()) return {};
    Rect r{INFINITY, INFINITY, -INFINITY, -INFINITY};
    auto add = [&r](Point p) {
        r = {std::min(r.left, p.x), std::min(r.top, p.y), std::max(r.right, p.x), std::max(r.bottom, p.y)};
    };
    size_t at = 0;
    Point last;
    for (size_t j = 0; j < verbs_.size(); ++j) {
        const Point* q = points_.data() + at;
        switch (verbs_[j]) {
            case Verb::Move:
                last = q[0];
                at += 1;
                // One that nothing follows draws nothing.
                if (j + 1 < verbs_.size() || verbs_.size() == 1) add(last);
                break;
            case Verb::Line: add(last = q[0]); at += 1; break;
            case Verb::Quad: {
                for (int axis = 0; axis < 2; ++axis) {
                    const float a = axis ? last.y : last.x, b = axis ? q[0].y : q[0].x, c = axis ? q[1].y : q[1].x;
                    const float den = a - 2 * b + c, t = den != 0 ? (a - b) / den : -1;
                    if (t > 0 && t < 1) add(lerp(lerp(last, q[0], t), lerp(q[0], q[1], t), t));
                }
                add(last = q[1]);
                at += 2;
                break;
            }
            case Verb::Cubic: {
                for (int axis = 0; axis < 2; ++axis) {
                    auto of = [axis](Point p) { return double(axis ? p.y : p.x); };
                    const double p0 = of(last), p1 = of(q[0]), p2 = of(q[1]), p3 = of(q[2]);
                    const double a = -p0 + 3 * p1 - 3 * p2 + p3, b = 2 * (p0 - 2 * p1 + p2), c = p1 - p0;
                    double root[2] = {-1, -1};
                    if (std::fabs(a) < 1e-9) {
                        if (b != 0) root[0] = -c / b;
                    } else if (const double disc = b * b - 4 * a * c; disc >= 0) {
                        root[0] = (-b + std::sqrt(disc)) / (2 * a);
                        root[1] = (-b - std::sqrt(disc)) / (2 * a);
                    }
                    for (double t : root) {
                        if (!(t > 0 && t < 1)) continue;
                        const double s = 1 - t;
                        auto eval = [&](double e0, double e1, double e2, double e3) {
                            return float(s * s * s * e0 + 3 * s * s * t * e1 + 3 * s * t * t * e2 + t * t * t * e3);
                        };
                        add({eval(last.x, q[0].x, q[1].x, q[2].x), eval(last.y, q[0].y, q[1].y, q[2].y)});
                    }
                }
                add(last = q[2]);
                at += 3;
                break;
            }
            case Verb::Close: break;
        }
    }
    return r.right >= r.left ? r : Rect{};
}

bool Path::contains(Point p) const {
    const Rect b = controlBounds();
    if (!(p.x >= b.left && p.x <= b.right && p.y >= b.top && p.y <= b.bottom)) return false;
    const float extent = std::max(b.width(), b.height());
    int winding = 0;
    for (const Polyline& line : flatten(*this, {}, std::max(1e-4f, extent * 1e-5f))) {
        const size_t n = line.points.size();
        for (size_t k = 0; k < n; ++k) {
            const Point u = line.points[k], v = line.points[(k + 1) % n];
            const float side = cross(v - u, p - u);
            // On the edge is inside.
            if (side == 0 && dot(p - u, p - v) <= 0) return true;
            if ((u.y <= p.y) != (v.y <= p.y) && (side > 0) == (v.y > u.y)) winding += v.y > u.y ? 1 : -1;
        }
    }
    return rule == FillRule::EvenOdd ? (winding & 1) != 0 : winding != 0;
}

// ---- SVG path data -----------------------------------------------------------

namespace {

struct SvgReader {
    const char* p;
    const char* end;
    bool ok = true;

    static bool isSpace(char c) { return c > 0 && c <= ' '; }
    void skipSpace() { while (p < end && isSpace(*p)) ++p; }
    void skipSeparators() { while (p < end && (isSpace(*p) || *p == ',')) ++p; }
    float number() {
        skipSeparators();
        const char* digits = p < end && (*p == '+' || *p == '-') ? p + 1 : p;
        // (from_chars knows "inf", "nan" and "5.", which are no numbers here)
        if (digits >= end || !((*digits >= '0' && *digits <= '9') || *digits == '.')) {
            ok = false;
            return 0;
        }
        if (*p == '+') ++p;
        double v = 0;
        const auto r = util::from_chars(p, end, v);
        if (r.ptr == p || r.ec == std::errc::invalid_argument || r.ptr[-1] == '.') {
            ok = false;
            return 0;
        }
        p = r.ptr;
        return static_cast<float>(v);
    }
    bool flag() {
        skipSeparators();
        if (p >= end || (*p != '0' && *p != '1')) {
            ok = false;
            return false;
        }
        return *p++ == '1';
    }
    Point point(bool relative, Point from) {
        const float x = number(), y = number();
        return relative ? Point{x + from.x, y + from.y} : Point{x, y};
    }
};

} // namespace

std::optional<Path> parseSvgPath(std::string_view d) {
    Path out;
    if (!readSvgPath(d, out) && out.empty()) return std::nullopt;
    return out;
}

std::optional<Path> wholeSvgPath(std::string_view d) {
    Path out;
    if (!readSvgPath(d, out)) return std::nullopt;
    return out;
}

bool readSvgPath(std::string_view d, Path& out, std::vector<SvgCommand>* commands) {
    SvgReader in{d.data(), d.data() + d.size()};
    Point first, at, control;
    char op = 0, previous = 0;
    bool relative = false;
    for (;;) {
        in.skipSeparators();
        if (in.p >= in.end || *in.p == 0) break;
        const char ch = *in.p;
        if ((ch >= '0' && ch <= '9') || ch == '-' || ch == '+' || ch == '.') {
            if (op == 0 || op == 'Z') return false;
        } else {
            op = ch;
            relative = op >= 'a' && op <= 'z';
            if (relative) op = static_cast<char>(op - 'a' + 'A');
            if (previous == 0 && op != 'M') return false;
            ++in.p;
        }
        const char now = op;
        switch (op) {
            case 'M':
                at = in.point(relative, at);
                if (in.ok) out.moveTo(at);
                first = at;
                op = 'L';
                break;
            case 'L':
                at = in.point(relative, at);
                if (in.ok) out.lineTo(at);
                break;
            case 'H':
                at.x = in.number() + (relative ? at.x : 0);
                if (in.ok) out.lineTo(at);
                break;
            case 'V':
                at.y = in.number() + (relative ? at.y : 0);
                if (in.ok) out.lineTo(at);
                break;
            case 'C':
            case 'S': {
                Point c1 = previous == 'C' || previous == 'S' ? at + (at - control) : at;
                if (op == 'C') c1 = in.point(relative, at);
                const Point c2 = in.point(relative, at), p = in.point(relative, at);
                if (in.ok) out.cubicTo(c1, c2, p);
                control = c2;
                at = p;
                break;
            }
            case 'Q':
            case 'T': {
                Point c = previous == 'Q' || previous == 'T' ? at + (at - control) : at;
                if (op == 'Q') c = in.point(relative, at);
                const Point p = in.point(relative, at);
                if (in.ok) out.quadTo(c, p);
                control = c;
                at = p;
                break;
            }
            case 'A': {
                const Point radii = in.point(false, {});
                const float angle = in.number();
                const bool large = in.flag(), sweep = in.flag();
                const Point p = in.point(relative, at);
                if (in.ok) out.svgArcTo(radii, angle, large, sweep, p);
                at = p;
                break;
            }
            case 'Z':
                out.close();
                at = first;
                break;
            default: return false;
        }
        if (!in.ok) return false;
        if (commands) commands->push_back({now, at, out.verbs().size()});
        previous = now;
    }
    return true;
}

std::string toSvgPath(const Path& p) {
    std::string out;
    auto put = [&out](char op, std::span<const Point> q) {
        out += op;
        bool space = false;
        for (Point v : q) {
            for (float f : {v.x, v.y}) {
                if (space) out += ' ';
                space = true;
                char buf[32];
                out.append(buf, std::to_chars(buf, buf + sizeof buf, std::isfinite(f) ? f : 0.0f).ptr);
            }
        }
    };
    size_t at = 0;
    for (Path::Verb v : p.verbs()) {
        switch (v) {
            case Path::Verb::Move: put('M', p.points().subspan(at, 1)); at += 1; break;
            case Path::Verb::Line: put('L', p.points().subspan(at, 1)); at += 1; break;
            case Path::Verb::Quad: put('Q', p.points().subspan(at, 2)); at += 2; break;
            case Path::Verb::Cubic: put('C', p.points().subspan(at, 3)); at += 3; break;
            case Path::Verb::Close: out += 'Z'; break;
        }
    }
    return out;
}

} // namespace bro::gfx
