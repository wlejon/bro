// The outline of a stroke: down one side of each contour and back up the other,
// with its joins and caps. It works on line segments: a curve's are short enough
// that the stroke's own edge is as true as the curve.

#include "gfx/path.h"

#include <numbers>

namespace bro::gfx {

namespace {

constexpr float kPi = std::numbers::pi_v<float>;

struct Stroker {
    const Stroke& s;
    const float r;
    const float step;   // the largest turn an arc of radius r takes in one line
    Path out;
    std::vector<Point> left, right;

    void arc(std::vector<Point>& side, Point c, Point from, Point to, bool clockwise) {
        float a = std::atan2(cross(from, to), dot(from, to));
        if (clockwise && a < 0) a += 2 * kPi;
        if (!clockwise && a > 0) a -= 2 * kPi;
        const int n = std::max(1, static_cast<int>(std::ceil(std::fabs(a) / step)));
        for (int k = 1; k < n; ++k) {
            const float t = a * k / n, cs = std::cos(t), sn = std::sin(t);
            side.push_back(c + Point{from.x * cs - from.y * sn, from.x * sn + from.y * cs});
        }
        side.push_back(c + to);
    }

    // At `p`, from the segment along `u` to the one along `v` (unit vectors).
    void join(Point p, Point u, Point v, bool corner) {
        const Point n0{u.y * r, -u.x * r}, n1{v.y * r, -v.x * r};   // to the left of the way
        const float turn = cross(u, v), along = dot(u, v);
        if (along > 0 && std::fabs(turn) < 1e-4f) {
            left.push_back(p + n1);
            right.push_back(p - n1);
            return;
        }
        if (!corner && along > 0 && std::fabs(turn) < 2 * step) {
            // Along a curve: one point a side, out where the two edges meet.
            const Point mid = n0 + n1;
            const Point n = mid * (2 * r * r / gfx::dot(mid, mid));
            left.push_back(p + n);
            right.push_back(p - n);
            return;
        }
        // Turning right (clockwise on the screen), the left side is outside.
        const bool leftOut = turn >= 0;
        std::vector<Point>& outer = leftOut ? left : right;
        std::vector<Point>& inner = leftOut ? right : left;
        const Point o0 = leftOut ? n0 : -n0, o1 = leftOut ? n1 : -n1;
        outer.push_back(p + o0);
        const Stroke::Join kind = corner ? s.join : Stroke::Join::Round;
        if (kind == Stroke::Join::Round) {
            arc(outer, p, o0, o1, leftOut);
        } else {
            if (kind == Stroke::Join::Miter) {
                const float sinHalf = std::sqrt(std::max(0.0f, (1 + along) * 0.5f));
                if (sinHalf > 1e-4f && sinHalf * s.miterLimit >= 1) {
                    const Point mid = o0 + o1;
                    outer.push_back(p + mid * (r / (sinHalf * mid.length())));
                }
            }
            outer.push_back(p + o1);
        }
        inner.push_back(p - o0);
        inner.push_back(p);
        inner.push_back(p - o1);
    }

    // At the end `p` of a contour that arrives along `u`: from its left to its
    // right.
    void cap(std::vector<Point>& side, Point p, Point u) {
        const Point n{u.y * r, -u.x * r};
        side.push_back(p + n);
        if (s.cap == Stroke::Cap::Round) {
            arc(side, p, n, u * r, true);
            arc(side, p, u * r, -n, true);
        } else if (s.cap == Stroke::Cap::Square) {
            side.push_back(p + n + u * r);
            side.push_back(p - n + u * r);
        }
        side.push_back(p - n);
    }

    void point(Point p) {
        if (s.cap == Stroke::Cap::Butt) return;
        if (s.cap == Stroke::Cap::Square) {
            out.addRect({p.x - r, p.y - r, p.x + r, p.y + r});
        } else {
            std::vector<Point> ring;
            arc(ring, p, {r, 0}, {-r, 0}, true);
            arc(ring, p, {-r, 0}, {r, 0}, true);
            out.addPolygon(ring, true);
        }
    }

    void contour(const Polyline& line) {
        // Without the segments of no length.
        std::vector<Point> q;
        std::vector<uint8_t> corner;
        for (size_t k = 0; k < line.points.size(); ++k) {
            if (!q.empty() && (line.points[k] - q.back()).length() <= r * 1e-5f) {
                corner.back() |= line.corner[k];
                continue;
            }
            q.push_back(line.points[k]);
            corner.push_back(line.corner[k]);
        }
        if (line.closed && q.size() > 1 && (q.front() - q.back()).length() <= r * 1e-5f) {
            corner.front() |= corner.back();
            q.pop_back();
            corner.pop_back();
        }
        if (q.size() < 2) {
            if (!q.empty()) point(q[0]);
            return;
        }
        const size_t n = q.size();
        auto way = [&](size_t k) {
            const Point d = q[(k + 1) % n] - q[k];
            return d * (1 / d.length());
        };
        left.clear();
        right.clear();
        if (line.closed) {
            for (size_t k = 0; k < n; ++k) join(q[k], way((k + n - 1) % n), way(k), corner[k]);
            out.addPolygon(left, true);
            std::reverse(right.begin(), right.end());
            out.addPolygon(right, true);
            return;
        }
        const Point first = way(0), last = way(n - 2);
        left.push_back(q[0] + Point{first.y * r, -first.x * r});
        right.push_back(q[0] - Point{first.y * r, -first.x * r});
        for (size_t k = 1; k + 1 < n; ++k) join(q[k], way(k - 1), way(k), corner[k]);
        cap(left, q[n - 1], last);
        left.insert(left.end(), right.rbegin(), right.rend());
        cap(left, q[0], -first);
        out.addPolygon(left, true);
    }
};

// `line` cut into its dashes.
void dashed(const Polyline& line, const std::vector<float>& dash, float offset, std::vector<Polyline>& out) {
    double total = 0;
    for (float d : dash) total += d;
    std::vector<Point> q = line.points;
    std::vector<uint8_t> corner = line.corner;
    if (line.closed) {
        q.push_back(q[0]);
        corner.push_back(corner[0]);
    }
    double length = 0;
    for (size_t k = 1; k < q.size(); ++k) length += (q[k] - q[k - 1]).length();
    // One that would not end, or that no one could see, is drawn solid.
    if (!(total > 0) || !std::isfinite(length) || length / total * dash.size() > 1e6) {
        out.push_back(line);
        return;
    }
    double phase = std::fmod(offset, total);
    if (phase < 0) phase += total;
    size_t part = 0;
    while (phase >= dash[part]) {
        phase -= dash[part];
        part = (part + 1) % dash.size();
        if (phase == 0 && dash[part] > 0) break;
    }
    double left = dash[part] - phase;
    
    const bool startsOn = (part & 1) == 0;
    const size_t first = out.size();
    Polyline cur;
    if (startsOn) cur.points.push_back(q[0]), cur.corner.push_back(corner[0]);
    for (size_t k = 1; k < q.size(); ++k) {
        const Point a = q[k - 1], b = q[k];
        const double len = (b - a).length();
        double at = 0;
        while (len - at > left) {
            at += left;
            const Point p = lerp(a, b, float(at / len));
            if ((part & 1) == 0) {
                // A dash of no length still has a direction, for its caps.
                cur.points.push_back(dash[part] > 0 ? p : p + (b - a) * float(total * 1e-3 / len));
                cur.corner.push_back(1);
                out.push_back(std::move(cur));
                cur = {};
            } else {
                cur.points.push_back(p);
                cur.corner.push_back(1);
            }
            part = (part + 1) % dash.size();
            left = dash[part];
        }
        left -= len - at;
        if ((part & 1) == 0) cur.points.push_back(b), cur.corner.push_back(corner[k]);
    }
    // Round a closed contour the last dash runs on into the first.
    if (line.closed && startsOn && !cur.points.empty() && out.size() > first) {
        Polyline& head = out[first];
        cur.points.insert(cur.points.end(), head.points.begin() + 1, head.points.end());
        cur.corner.insert(cur.corner.end(), head.corner.begin() + 1, head.corner.end());
        head = std::move(cur);
        return;
    }
    // One that the end leaves no room for would only point nowhere.
    if (cur.points.size() >= 2 && (cur.points.back() - cur.points.front()).length() > total * 1e-4) {
        out.push_back(std::move(cur));
    }
}

} // namespace

Path strokeOutline(const Path& p, const Stroke& s, float scale) {
    const float r = s.width * 0.5f;
    if (!(r > 0) || !std::isfinite(r)) return {};
    const float tolerance = 0.01f / std::max(scale, 1e-6f);
    std::vector<Polyline> lines = flatten(p, {}, tolerance, r);
    if (s.dash.size() >= 2) {
        std::vector<Polyline> cut;
        for (const Polyline& l : lines) dashed(l, s.dash, s.dashOffset, cut);
        lines = std::move(cut);
    }
    Stroker k{s, r, std::clamp(2 * std::acos(std::max(0.0f, 1 - tolerance / r)), 0.01f, kPi / 4), {}, {}, {}};
    for (const Polyline& l : lines) k.contour(l);
    return std::move(k.out);
}

} // namespace bro::gfx
