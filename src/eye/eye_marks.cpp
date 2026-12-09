#include "eye/eye_marks.h"

#include "eye/eye_color.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace bro::eye {
namespace {

struct PxRect { int x0, y0, x1, y1; };  // half-open, frame px
struct Pt { double x, y; };
using Quad = std::array<Pt, 4>;

// The mark's four corners in CSS px, rotated about its origin. Positive
// angles turn counter-clockwise on screen (y grows downward).
Quad corners(const EyeMark& m) {
    const EyeRect& r = m.rect;
    Quad q{ Pt{ r.x, r.y }, Pt{ r.x + r.w, r.y }, Pt{ r.x + r.w, r.y + r.h }, Pt{ r.x, r.y + r.h } };
    if (m.angleDeg == 0.0) return q;
    const double a = -m.angleDeg * 3.14159265358979323846 / 180.0, c = std::cos(a), s = std::sin(a);
    for (Pt& p : q) {
        const double dx = p.x - m.originX, dy = p.y - m.originY;
        p = Pt{ m.originX + dx * c - dy * s, m.originY + dx * s + dy * c };
    }
    return q;
}

EyeRect bounds(const Quad& q) {
    double x0 = q[0].x, y0 = q[0].y, x1 = x0, y1 = y0;
    for (const Pt& p : q) { x0 = std::min(x0, p.x); y0 = std::min(y0, p.y); x1 = std::max(x1, p.x); y1 = std::max(y1, p.y); }
    return EyeRect{ x0, y0, x1 - x0, y1 - y0 };
}

bool inside(const Quad& q, double x, double y) {
    bool pos = false, neg = false;
    for (int i = 0; i < 4; ++i) {
        const Pt& a = q[i]; const Pt& b = q[(i + 1) % 4];
        const double cr = (b.x - a.x) * (y - a.y) - (b.y - a.y) * (x - a.x);
        if (cr > 0) pos = true; else if (cr < 0) neg = true;
    }
    return !(pos && neg);
}

PxRect toPx(const EyeRect& r, double s, int w, int h, bool& clipped) {
    const double fx0 = std::floor(r.x * s), fy0 = std::floor(r.y * s);
    const double fx1 = std::ceil((r.x + r.w) * s), fy1 = std::ceil((r.y + r.h) * s);
    PxRect p{ static_cast<int>(std::max(0.0, fx0)), static_cast<int>(std::max(0.0, fy0)),
              static_cast<int>(std::min<double>(w, fx1)), static_cast<int>(std::min<double>(h, fy1)) };
    clipped = fx0 < 0 || fy0 < 0 || fx1 > w || fy1 > h;
    return p;
}

color::Oklab px(const EyeImageView& img, int x, int y) {
    const uint8_t* p = img.rgba + static_cast<size_t>(y) * img.effectiveStride() + static_cast<size_t>(x) * 4;
    return color::srgbToOklab(p[0], p[1], p[2]);
}

// The surround: the median-ish colour of a ring just outside the rect (the
// mean of the ring's most common half by lightness, so an edge of another
// mark doesn't dominate).
color::Oklab surround(const EyeImageView& img, const PxRect& r, int ring) {
    std::vector<color::Oklab> s;
    auto take = [&](int x, int y) {
        if (x >= 0 && y >= 0 && x < img.width && y < img.height) s.push_back(px(img, x, y));
    };
    for (int x = r.x0 - ring; x < r.x1 + ring; ++x) {
        for (int k = 1; k <= ring; ++k) { take(x, r.y0 - k); take(x, r.y1 - 1 + k); }
    }
    for (int y = r.y0; y < r.y1; ++y) {
        for (int k = 1; k <= ring; ++k) { take(r.x0 - k, y); take(r.x1 - 1 + k, y); }
    }
    if (s.empty()) return {};
    std::sort(s.begin(), s.end(), [](const color::Oklab& a, const color::Oklab& b) { return a.L < b.L; });
    const size_t q = s.size() / 4, e = std::max(q + 1, s.size() - s.size() / 4);
    color::Oklab m;
    for (size_t i = q; i < e && i < s.size(); ++i) { m.L += s[i].L; m.a += s[i].a; m.b += s[i].b; }
    const double n = static_cast<double>(std::min(e, s.size()) - q);
    m.L /= n; m.a /= n; m.b /= n;
    return m;
}

// The share of the smaller mark's area the other covers, sampled on a grid
// over the smaller one (exact enough for judging labels, and rotation-proof).
double overlapFraction(const EyeMark& ma, const EyeMark& mb) {
    const Quad a = corners(ma), b = corners(mb);
    const EyeRect ba = bounds(a), bb = bounds(b);
    if (ba.x > bb.x + bb.w || bb.x > ba.x + ba.w || ba.y > bb.y + bb.h || bb.y > ba.y + ba.h) return 0.0;
    const bool aSmaller = ma.rect.w * ma.rect.h <= mb.rect.w * mb.rect.h;
    const EyeMark& sm = aSmaller ? ma : mb;
    const Quad& big = aSmaller ? b : a;
    const Quad small = corners(sm);
    const int nu = 16, nv = 6;
    int in = 0;
    for (int i = 0; i < nu; ++i) {
        for (int j = 0; j < nv; ++j) {
            const double u = (i + 0.5) / nu, v = (j + 0.5) / nv;
            // bilinear point inside the small quad
            const double x = (1 - v) * ((1 - u) * small[0].x + u * small[1].x) + v * ((1 - u) * small[3].x + u * small[2].x);
            const double y = (1 - v) * ((1 - u) * small[0].y + u * small[1].y) + v * ((1 - u) * small[3].y + u * small[2].y);
            if (inside(big, x, y)) ++in;
        }
    }
    return static_cast<double>(in) / (nu * nv);
}

}  // namespace

EyeMarksResult checkMarks(const EyeImageView& img, const std::vector<EyeMark>& marks, const EyeMarksOptions& o) {
    EyeMarksResult out;
    out.marks = static_cast<int>(marks.size());
    if (!img.valid()) { out.ok = false; return out; }
    const int ring = std::max(1, static_cast<int>(std::lround(o.ringPx)));
    out.results.reserve(marks.size());

    for (const EyeMark& m : marks) {
        EyeMarkResult r;
        r.id = m.id;
        r.kind = m.kind;
        const Quad q = corners(m);
        const PxRect p = toPx(bounds(q), o.scale, img.width, img.height, r.clipped);
        const bool rotated = m.angleDeg != 0.0;
        double rectArea = 0;
        for (int y = p.y0; y < p.y1; ++y)
            for (int x = p.x0; x < p.x1; ++x)
                if (!rotated || inside(q, (x + 0.5) / o.scale, (y + 0.5) / o.scale)) rectArea += 1;
        if (rectArea <= 0) { out.results.push_back(std::move(r)); continue; }

        const color::Oklab bg = surround(img, p, ring);
        // Labels: the ink is whatever differs from the surround. Marks with a
        // declared colour: the pixels of that colour.
        const color::Oklab want = m.hasColor ? color::srgbToOklab(m.r, m.g, m.b) : color::Oklab{};
        double hits = 0, sumL = 0, sumA = 0, sumB = 0;
        int hx0 = img.width, hy0 = img.height, hx1 = -1, hy1 = -1;
        for (int y = p.y0; y < p.y1; ++y) {
            for (int x = p.x0; x < p.x1; ++x) {
                if (rotated && !inside(q, (x + 0.5) / o.scale, (y + 0.5) / o.scale)) continue;
                const color::Oklab c = px(img, x, y);
                const bool hit = (m.hasColor && m.kind != "label")
                    ? color::oklabDeltaE(c, want) * 100.0 <= o.colorTolerance
                    : color::oklabDeltaE(c, bg) * 100.0 >= o.minDeltaE;
                if (hit) {
                    hits += 1; sumL += c.L; sumA += c.a; sumB += c.b;
                    hx0 = std::min(hx0, x); hy0 = std::min(hy0, y); hx1 = std::max(hx1, x); hy1 = std::max(hy1, y);
                }
            }
        }
        r.areaPx = hits;
        r.coverage = hits / rectArea;
        r.present = hits >= o.minAreaPx;
        if (hits > 0) {
            const color::Oklab mean{ sumL / hits, sumA / hits, sumB / hits };
            r.deltaE = color::oklabDeltaE(mean, bg) * 100.0;
        }
        if (hx1 >= hx0) r.extentPx = std::min(hx1 - hx0 + 1, hy1 - hy0 + 1);
        r.visible = r.present && r.deltaE >= o.minDeltaE && r.extentPx >= o.minExtentPx;
        if (!r.present) ++out.missing;
        else if (!r.visible) ++out.invisible;
        out.results.push_back(std::move(r));
    }

    for (size_t i = 0; i < marks.size(); ++i) {
        if (marks[i].kind != "label") continue;
        for (size_t j = i + 1; j < marks.size(); ++j) {
            if (marks[j].kind != "label") continue;
            if (overlapFraction(marks[i], marks[j]) < o.minLabelOverlap) continue;
            out.results[i].overlaps.push_back(marks[j].id);
            out.results[j].overlaps.push_back(marks[i].id);
            ++out.labelClashes;
        }
    }
    out.ok = out.missing == 0 && out.invisible == 0 && out.labelClashes == 0;
    return out;
}

}  // namespace bro::eye
