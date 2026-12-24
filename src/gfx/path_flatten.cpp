// Curves to line segments, and what is read off those: lengths, and which way
// round nested contours go.

#include "gfx/path.h"

namespace bro::gfx {

namespace {

constexpr int kMaxSegments = 512;

struct H { float x, y, w; };   // before the division by w

struct Flattener {
    const Matrix& m;
    const bool perspective;
    const float tolerance, radius;
    std::vector<Polyline> out;
    Polyline line;
    std::vector<H> eye;   // the contour before the division, for a perspective

    void begin(Point p) {
        finish(false);
        put(p, true);
    }
    void put(Point p, bool corner) {
        if (perspective) {
            eye.push_back({m.a * p.x + m.c * p.y + m.e, m.b * p.x + m.d * p.y + m.f, m.g * p.x + m.h * p.y + m.i});
        } else {
            line.points.push_back(p);
        }
        line.corner.push_back(corner);
    }
    void finish(bool closed) {
        if (perspective) cutToEye();
        // A contour of one point is kept only where it was closed or drawn
        // to: a round cap makes a dot of it.
        if (!line.points.empty() && (line.points.size() > 1 || closed)) {
            line.closed = closed;
            out.push_back(std::move(line));
        }
        line = {};
    }
    void cutToEye() {
        constexpr float kNear = 1.0f / 4096;
        std::vector<uint8_t> corner = std::move(line.corner);
        line = {};
        for (size_t k = 0; k < eye.size(); ++k) {
            const H p = eye[k], q = eye[(k + 1) % eye.size()];
            if (p.w >= kNear) {
                line.points.push_back({p.x / p.w, p.y / p.w});
                line.corner.push_back(corner[k]);
            }
            if ((p.w >= kNear) != (q.w >= kNear)) {
                const float t = (kNear - p.w) / (q.w - p.w);
                line.points.push_back({(p.x + (q.x - p.x) * t) / kNear, (p.y + (q.y - p.y) * t) / kNear});
                line.corner.push_back(1);
            }
        }
        eye.clear();
    }

    // How many pieces leave a curve whose second difference is `d` (in its own
    // units over n^2) and which turns by `turn` within the tolerance.
    int pieces(float d, float turn) const {
        float n = std::sqrt(d / tolerance);
        if (radius > 0) {
            // The stroke's edge strays r (1 - cos(step / 2)) from its curve.
            const float step = 2 * std::acos(std::max(0.0f, 1 - tolerance / radius));
            n = std::max(n, turn / std::max(step, 1e-3f));
        }
        return std::isfinite(n) ? std::clamp(static_cast<int>(std::ceil(n)), 1, kMaxSegments) : 1;
    }
    // The points between a curve's ends. For a stroke, one just inside each end
    // too: its joins and caps go by the direction the curve has there.
    template <typename At> void along(int n, At&& at) {
        const bool ends = radius > 0 && n > 1;
        if (ends) put(at(0.02f / n), false);
        for (int k = 1; k < n; ++k) put(at(float(k) / n), false);
        if (ends) put(at(1 - 0.02f / n), false);
    }
    static float angle(Point u, Point v) {
        return (u == Point{} || v == Point{}) ? 0 : std::fabs(std::atan2(cross(u, v), dot(u, v)));
    }
};

} // namespace

std::vector<Polyline> flatten(const Path& path, const Matrix& m, float tolerance, float strokeRadius) {
    Flattener f{m, m.perspective(), tolerance, strokeRadius, {}, {}, {}};
    if (!path.finite()) return {};
    size_t at = 0;
    Point last, start;
    auto map = [&](Point p) { return f.perspective ? p : m.map(p); };
    // Under a perspective curves are cut in the path's own units.
    const float unit = f.perspective ? std::max(1.0f, std::max(m.maxScale(), 1.0f) / std::max(std::fabs(m.i), 1e-3f)) : 1.0f;
    for (Path::Verb v : path.verbs()) {
        const Point* q = path.points().data() + at;
        switch (v) {
            case Path::Verb::Move:
                f.begin(start = last = map(q[0]));
                at += 1;
                break;
            case Path::Verb::Line:
                f.put(last = map(q[0]), true);
                at += 1;
                break;
            case Path::Verb::Quad: {
                const Point a = last, b = map(q[0]), c = map(q[1]);
                const Point dd = a - b * 2 + c;
                const int n = f.pieces(dd.length() * 0.25f * unit, Flattener::angle(b - a, c - b));
                f.along(n, [&](float t) { return lerp(lerp(a, b, t), lerp(b, c, t), t); });
                f.put(last = c, true);
                at += 2;
                break;
            }
            case Path::Verb::Cubic: {
                const Point a = last, b = map(q[0]), c = map(q[1]), d = map(q[2]);
                const float dd = std::max((a - b * 2 + c).length(), (b - c * 2 + d).length());
                const int n = f.pieces(dd * 0.75f * unit, Flattener::angle(b - a, c - b) + Flattener::angle(c - b, d - c));
                f.along(n, [&](float t) {
                    const float s = 1 - t;
                    return a * (s * s * s) + b * (3 * s * s * t) + c * (3 * s * t * t) + d * (t * t * t);
                });
                f.put(last = d, true);
                at += 3;
                break;
            }
            case Path::Verb::Close:
                f.finish(true);
                last = start;
                break;
        }
    }
    f.finish(false);
    return std::move(f.out);
}

PathMeasure::PathMeasure(const Path& p, float tolerance, bool allContours) {
    std::vector<Polyline> lines = flatten(p, {}, tolerance);
    if (lines.empty()) return;
    float length = 0;
    for (Polyline& line : lines) {
        if (line.points.empty()) continue;
        if (line.closed) line.points.push_back(line.points[0]);
        for (size_t k = 0; k < line.points.size(); ++k) {
            if (k) length += (line.points[k] - line.points[k - 1]).length();
            points_.push_back(line.points[k]);
            lengths_.push_back(length);  // the step to a next contour has none
        }
        if (!allContours) break;
    }
}

bool PathMeasure::at(float distance, Point& pos, Point& tangent) const {
    if (points_.size() < 2 || !(length() > 0)) return false;
    distance = std::clamp(distance, 0.0f, length());
    size_t k = std::upper_bound(lengths_.begin(), lengths_.end(), distance) - lengths_.begin();
    k = std::clamp<size_t>(k, 1, points_.size() - 1);
    while (k > 1 && lengths_[k] == lengths_[k - 1]) --k;
    const Point d = points_[k] - points_[k - 1];
    const float len = lengths_[k] - lengths_[k - 1];
    if (!(len > 0)) return false;
    tangent = d * (1 / len);
    pos = points_[k - 1] + tangent * (distance - lengths_[k - 1]);
    return true;
}

Path simplified(const Path& p) {
    if (p.rule == FillRule::NonZero) return p;
    const Rect b = p.controlBounds();
    const std::vector<Polyline> lines = flatten(p, {}, std::max(1e-5f, std::max(b.width(), b.height()) * 1e-5f));
    std::vector<Path> contours;
    for (const Polyline& l : lines) {
        Path c;
        c.addPolygon(l.points, true);
        contours.push_back(std::move(c));
    }
    Path out;
    for (size_t k = 0; k < lines.size(); ++k) {
        const std::vector<Point>& q = lines[k].points;
        float area = 0;
        for (size_t j = 0; j < q.size(); ++j) area += cross(q[j], q[(j + 1) % q.size()]);
        int depth = 0;
        for (size_t j = 0; j < lines.size(); ++j) depth += j != k && contours[j].contains(q[0]);
        if ((area > 0) == ((depth & 1) == 0)) {
            out.addPolygon(q, true);
        } else {
            out.addPolygon(std::vector<Point>(q.rbegin(), q.rend()), true);
        }
    }
    return out;
}

} // namespace bro::gfx
