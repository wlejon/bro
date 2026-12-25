// Offset paths, zig zag and twist.

#include "lottie/modifiers.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <vector>

namespace bro::lottie {

namespace {

constexpr float kPi = 3.14159265358979f;

struct Piece {
    Point p[4];
    bool gone = false;
};

bool straight(const Point* p) { return p[1] == p[0] && p[2] == p[3]; }
Piece lineOf(Point a, Point b) { return {{a, a, b, b}}; }

Point on(const Point* p, float t) {
    const float u = 1 - t;
    return p[0] * (u * u * u) + p[1] * (3 * u * u * t) + p[2] * (3 * u * t * t) + p[3] * (t * t * t);
}
Point slope(const Point* p, float t) {
    if (straight(p)) return p[3] - p[0];
    const float u = 1 - t;
    return (p[1] - p[0]) * (3 * u * u) + (p[2] - p[1]) * (6 * u * t) + (p[3] - p[2]) * (3 * t * t);
}
Point unit(Point v) {
    const float l = v.length();
    return l > 0 ? v * (1 / l) : Point{};
}
/// To the left of a way: up from one that goes right.
Point beside(Point way) { return {way.y, -way.x}; }

Point wayOut(const Point* p) {
    for (int i = 1; i < 4; ++i)
        if ((p[i] - p[0]).length() > 1e-4f) return unit(p[i] - p[0]);
    return {};
}
Point wayIn(const Point* p) {
    for (int i = 2; i >= 0; --i)
        if ((p[3] - p[i]).length() > 1e-4f) return unit(p[3] - p[i]);
    return {};
}

Piece between(const Point* p, float a, float b) {
    if (straight(p)) return lineOf(gfx::lerp(p[0], p[3], a), gfx::lerp(p[0], p[3], b));
    const auto blossom = [&](float r, float s, float t) {
        const Point q0 = gfx::lerp(p[0], p[1], r), q1 = gfx::lerp(p[1], p[2], r), q2 = gfx::lerp(p[2], p[3], r);
        return gfx::lerp(gfx::lerp(q0, q1, s), gfx::lerp(q1, q2, s), t);
    };
    return {{blossom(a, a, a), blossom(a, a, b), blossom(a, b, b), blossom(b, b, b)}};
}

// ---- offset paths ------------------------------------------------------------

/// A piece beside `p`, its controls as much longer as it is.
Piece shifted(const Point* p, float amount) {
    const Point a = p[0] + beside(wayOut(p)) * amount, b = p[3] + beside(wayIn(p)) * amount;
    if (straight(p)) return lineOf(a, b);
    const Point chord = p[3] - p[0];
    const float was = gfx::dot(chord, chord);
    const float k = was > 1e-8f ? gfx::dot(b - a, chord) / was : 1;
    return {{a, a + (p[1] - p[0]) * k, b + (p[2] - p[3]) * k, b}};
}

/// Where two pieces cross: how far along each.
bool crossing(const Point* p, const Point* q, float& t, float& u) {
    const int n = straight(p) ? 1 : 12, m = straight(q) ? 1 : 12;
    for (int i = n; i-- > 0;) {
        const Point a = on(p, static_cast<float>(i) / static_cast<float>(n));
        const Point ab = on(p, static_cast<float>(i + 1) / static_cast<float>(n)) - a;
        for (int j = 0; j < m; ++j) {
            const Point c = on(q, static_cast<float>(j) / static_cast<float>(m));
            const Point cd = on(q, static_cast<float>(j + 1) / static_cast<float>(m)) - c;
            const float den = gfx::cross(ab, cd);
            if (std::fabs(den) < 1e-9f) continue;
            const float s = gfx::cross(c - a, cd) / den, r = gfx::cross(c - a, ab) / den;
            if (s < 0 || s > 1 || r < 0 || r > 1) continue;
            // (a straight piece is not even along its own parameter)
            const auto place = [](const Point* at, int k, int of, float part) {
                if (!straight(at)) return (static_cast<float>(k) + part) / static_cast<float>(of);
                return part;
            };
            t = place(p, i, n, s);
            u = place(q, j, m, r);
            if (n == 1 && m == 1) return true;
            for (int round = 0; round < 3; ++round) {
                const Point at = straight(p) ? gfx::lerp(p[0], p[3], t) : on(p, t);
                const Point to = straight(q) ? gfx::lerp(q[0], q[3], u) : on(q, u);
                const Point vp = slope(p, t), vq = slope(q, u), gap = to - at;
                const float d = gfx::cross(vp, vq);
                if (std::fabs(d) < 1e-9f) break;
                t = std::clamp(t + gfx::cross(gap, vq) / d, 0.0f, 1.0f);
                u = std::clamp(u + gfx::cross(gap, vp) / d, 0.0f, 1.0f);
            }
            return true;
        }
    }
    return false;
}

/// The corner at `v` from `from` to `to`, on the side that opens.
void addJoin(std::vector<Piece>& out, Point v, Point from, Point to, float amount, gfx::Stroke::Join join, float limit) {
    const Point a = unit(from - v), b = unit(to - v);
    const float turn = std::atan2(gfx::cross(a, b), gfx::dot(a, b));
    if (join == gfx::Stroke::Join::Round) {
        const float r = std::fabs(amount);
        const int n = std::max(1, static_cast<int>(std::ceil(std::fabs(turn) / (kPi / 2) - 1e-3f)));
        const float step = turn / static_cast<float>(n), reach = 4.0f / 3 * std::tan(step / 4) * r;
        const float start = std::atan2(a.y, a.x);
        Point at = from;
        for (int i = 1; i <= n; ++i) {
            const float w0 = start + step * static_cast<float>(i - 1), w1 = start + step * static_cast<float>(i);
            const Point end = i == n ? to : v + Point{std::cos(w1), std::sin(w1)} * r;
            out.push_back({{at, at + Point{-std::sin(w0), std::cos(w0)} * reach, end - Point{-std::sin(w1), std::cos(w1)} * reach, end}});
            at = end;
        }
        return;
    }
    const float half = std::cos(turn / 2);
    if (join == gfx::Stroke::Join::Miter && half > 1e-3f && 1 / half <= limit) {
        const Point tip = v + unit(a + b) * (std::fabs(amount) / half);
        out.push_back(lineOf(from, tip));
        out.push_back(lineOf(tip, to));
        return;
    }
    out.push_back(lineOf(from, to));
}

float distanceTo(Point p, Point a, Point b) {
    const Point ab = b - a;
    const float l = gfx::dot(ab, ab);
    const float t = l > 0 ? std::clamp(gfx::dot(p - a, ab) / l, 0.0f, 1.0f) : 0;
    return (p - (a + ab * t)).length();
}

/// Takes out what came closer to the contour than it was moved: the loops at
/// corners that close, and a shape that shrank past nothing.
void dropLoops(std::vector<Piece>& pieces, const Curve& c, float amount) {
    std::vector<Point> line{c.pts[0]};
    for (size_t i = 0; i < c.segments(); ++i) {
        const Point* s = &c.pts[i * 3];
        const int n = straight(s) ? 1 : 12;
        for (int k = 1; k <= n; ++k) line.push_back(on(s, static_cast<float>(k) / static_cast<float>(n)));
    }
    if (pieces.size() * line.size() > 400000) return;
    const float least = std::fabs(amount) * 0.97f - 0.01f;
    for (Piece& p : pieces) {
        const Point middle = on(p.p, 0.5f);
        for (size_t i = 0; i + 1 < line.size() && !p.gone; ++i) p.gone = distanceTo(middle, line[i], line[i + 1]) < least;
    }
}

}  // namespace

Curve offsetCurve(const Curve& c, float amount, gfx::Stroke::Join join, float miterLimit) {
    if (!c.segments() || std::fabs(amount) < 1e-4f) return c;

    // Each segment in pieces that a single curve can lie beside.
    struct Side {
        std::vector<Piece> pieces;
        Point leaves, arrives, end;   // the segment's own ways, and its last point
        std::vector<Piece> join;
    };
    std::vector<Side> sides;
    for (size_t i = 0; i < c.segments(); ++i) {
        const Point* s = &c.pts[i * 3];
        const Point leaves = wayOut(s), arrives = wayIn(s);
        if (leaves == Point{}) continue;   // no length
        Side side{{}, leaves, arrives, s[3], {}};
        const int n = straight(s) ? 1 : 4;
        for (int k = 0; k < n; ++k) {
            const Piece part = between(s, static_cast<float>(k) / static_cast<float>(n), static_cast<float>(k + 1) / static_cast<float>(n));
            if ((part.p[3] - part.p[0]).length() > 1e-5f) side.pieces.push_back(shifted(part.p, amount));
        }
        if (!side.pieces.empty()) sides.push_back(std::move(side));
    }
    if (sides.empty()) return {};

    for (size_t i = 0; i < sides.size(); ++i) {
        if (i + 1 == sides.size() && !c.closed) break;
        Side &a = sides[i], &b = sides[(i + 1) % sides.size()];
        const Point from = a.pieces.back().p[3], to = b.pieces.front().p[0];
        if ((to - from).length() < 1e-3f) continue;
        const float turn = gfx::cross(a.arrives, b.leaves);
        if (turn * amount > 0 || (std::fabs(turn) < 1e-6f && gfx::dot(a.arrives, b.leaves) < 0)) {
            addJoin(a.join, a.end, from, to, amount, join, miterLimit);
            continue;
        }
        // The corner closes: each side up to where they cross.
        bool met = false;
        if (&a != &b) {
            for (size_t p = a.pieces.size(); p-- > 0 && !met;) {
                for (size_t q = 0; q < b.pieces.size() && !met; ++q) {
                    if (a.pieces[p].gone || b.pieces[q].gone) continue;
                    float t = 1, u = 0;
                    if (!crossing(a.pieces[p].p, b.pieces[q].p, t, u)) continue;
                    met = true;
                    Piece last = between(a.pieces[p].p, 0, t), first = between(b.pieces[q].p, u, 1);
                    const Point at = gfx::lerp(last.p[3], first.p[0], 0.5f);
                    if (straight(last.p)) last.p[2] = at;
                    if (straight(first.p)) first.p[1] = at;
                    last.p[3] = first.p[0] = at;
                    a.pieces[p] = last;
                    b.pieces[q] = first;
                    for (size_t k = p + 1; k < a.pieces.size(); ++k) a.pieces[k].gone = true;
                    for (size_t k = 0; k < q; ++k) b.pieces[k].gone = true;
                }
            }
        }
        if (!met) a.join.push_back(lineOf(from, to));
    }

    std::vector<Piece> all;
    for (const Side& s : sides) {
        for (const Piece& p : s.pieces)
            if (!p.gone) all.push_back(p);
        all.insert(all.end(), s.join.begin(), s.join.end());
    }
    dropLoops(all, c, amount);

    Curve out;
    out.closed = c.closed;
    const auto add = [&out](const Piece& p) { out.pts.insert(out.pts.end(), {p.p[1], p.p[2], p.p[3]}); };
    for (const Piece& p : all) {
        if (p.gone) continue;
        if (out.pts.empty()) out.pts.push_back(p.p[0]);
        else if ((p.p[0] - out.pts.back()).length() > 1e-3f) add(lineOf(out.pts.back(), p.p[0]));
        add(p);
    }
    if (out.closed && !out.pts.empty() && !(out.pts.back() == out.pts.front())) add(lineOf(out.pts.back(), out.pts.front()));
    return out;
}

void zigZag(Curve& c, float size, float ridges, bool smooth) {
    const size_t n = c.segments();
    if (!n || size == 0) return;
    const int turns = std::clamp(static_cast<int>(std::lround(ridges)), 0, 1000);
    const float parts = static_cast<float>(turns + 1);

    // Vertices, each off to one side of the contour, with the reach of its
    // controls along it on either hand.
    struct Vertex {
        Point at, along;
        float before, after;
    };
    std::vector<Vertex> made;
    float side = -1;
    const auto put = [&](Point at, Point way, float before, float after) {
        made.push_back({at + beside(way) * (side * size), way, smooth ? before : 0, smooth ? after : 0});
        side = -side;
    };
    const auto chord = [&](size_t i) { return (c.pts[i * 3 + 3] - c.pts[i * 3]).length() / (parts * 2); };
    for (size_t i = 0; i <= n; ++i) {
        const bool first = i == 0, last = i == n;
        if (last && c.closed) break;   // back at the first
        const size_t in = first ? n - 1 : i - 1;
        const bool hasIn = !first || c.closed, hasOut = !last;
        const Point arrives = hasIn ? wayIn(&c.pts[in * 3]) : Point{}, leaves = hasOut ? wayOut(&c.pts[i * 3]) : Point{};
        Point way = unit(arrives + leaves);
        if (way == Point{}) way = hasOut ? leaves : arrives;
        put(c.pts[i * 3], way, hasIn ? chord(in) : 0, hasOut ? chord(i) : 0);
        if (!hasOut) break;
        const Point* s = &c.pts[i * 3];
        for (int k = 1; k <= turns; ++k) {
            const float t = static_cast<float>(k) / parts;
            const Point at = straight(s) ? gfx::lerp(s[0], s[3], t) : on(s, t);
            Point there = unit(slope(s, t));
            if (there == Point{}) there = wayOut(s);
            put(at, there, chord(i), chord(i));
        }
    }
    Curve out;
    out.closed = c.closed;
    out.pts.push_back(made[0].at);
    const size_t count = made.size();
    for (size_t i = 1; i < count + (c.closed ? 1 : 0); ++i) {
        const Vertex &a = made[i - 1], &b = made[i % count];
        out.pts.insert(out.pts.end(), {a.at + a.along * a.after, b.at - b.along * b.before, b.at});
    }
    c = std::move(out);
}

void twist(Curve& c, float degrees, Point centre, float reach) {
    const size_t n = c.segments();
    if (!n || degrees == 0 || !(reach > 0)) return;
    const auto turned = [&](Point p) {
        const Point d = p - centre;
        const float angle = degrees * kPi / 180 * std::max(0.0f, 1 - d.length() / reach);
        const float s = std::sin(angle), k = std::cos(angle);
        return centre + Point{d.x * k - d.y * s, d.x * s + d.y * k};
    };
    // Short enough for the turn to be about the same along each.
    const int parts = std::clamp(static_cast<int>(std::ceil(std::fabs(degrees) / 20)), 2, 24);
    Curve out;
    out.closed = c.closed;
    out.pts.push_back(turned(c.pts[0]));
    for (size_t i = 0; i < n; ++i) {
        // Controls a third of the way along, so that a straight side can bend.
        const Point* s = &c.pts[i * 3];
        const Point side[4] = {s[0], straight(s) ? gfx::lerp(s[0], s[3], 1.0f / 3) : s[1],
                               straight(s) ? gfx::lerp(s[0], s[3], 2.0f / 3) : s[2], s[3]};
        for (int k = 0; k < parts; ++k) {
            const Piece p = between(side, static_cast<float>(k) / static_cast<float>(parts), static_cast<float>(k + 1) / static_cast<float>(parts));
            // The curve through where its thirds go.
            const Point a = turned(p.p[0]), b = turned(on(p.p, 1.0f / 3)), e = turned(on(p.p, 2.0f / 3)), z = turned(p.p[3]);
            const Point c1 = (a * -5.0f + b * 18.0f - e * 9.0f + z * 2.0f) * (1.0f / 6);
            const Point c2 = (a * 2.0f - b * 9.0f + e * 18.0f - z * 5.0f) * (1.0f / 6);
            out.pts.insert(out.pts.end(), {c1, c2, z});
        }
    }
    if (out.closed) out.pts.back() = out.pts.front();
    c = std::move(out);
}

}  // namespace bro::lottie
