#include "layout/border_sides.h"

#include "layout/css_shape.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <span>
#include <vector>

namespace bro::layout {

namespace {

bool same(const bromath::Color& a, const bromath::Color& b) {
    return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a;
}

struct Srgb { float r, g, b; };

// Every channel by what brings the brightest from `v` to `to`, in whole 255ths.
Srgb brought(const Srgb& c, float v, float to) {
    const auto one = [&](float channel) { return std::min(255.0f, std::floor(channel * to / v * 255.99998f)) / 255.0f; };
    return {one(c.r), one(c.g), one(c.b)};
}
float brightest(const Srgb& c) { return std::max({c.r, c.g, c.b}); }
Srgb lighter(const Srgb& c) {
    const float v = brightest(c);
    if (v <= 0) return {84 / 255.0f, 84 / 255.0f, 84 / 255.0f};
    return brought(c, v, std::min(1.0f, v + 0.33f));
}
Srgb darker(const Srgb& c) {
    const float v = brightest(c);
    return v <= 0 ? c : brought(c, v, std::max(0.0f, v - 0.33f));
}
// The square of how far apart two colours are.
float apart(const Srgb& c, float grey) {
    return (c.r - grey) * (c.r - grey) + (c.g - grey) * (c.g - grey) + (c.b - grey) * (c.b - grey);
}

// A strip along a side, from `from` to `to` px in from the border box.
struct Band { float from = 0, to = 0; bromath::Color color{}; };

struct Bands { std::array<Band, 2> band; int count = 0; };

// The strips a side's style draws: `s` is the device pixels in a CSS one, whole
// ones being what a line is cut into.
Bands bandsOf(const BorderSide& side, int index, float s) {
    const float w = side.width, px = w * s;
    const std::string& st = side.style;
    if (st == "double" && px >= 2.5f) {
        const float line = std::max(1.0f, std::round(px / 3)) / s;
        return {{{{0, line, side.color}, {w - line, w, side.color}}}, 2};
    }
    const bool carved = st == "groove" || st == "ridge";
    if (st == "inset" || st == "outset" || (carved && px >= 1.5f)) {
        const BorderShades shades = borderShades(side.color);
        const bool lit = (index == 0 || index == 3) == (st == "outset" || st == "ridge");  // from the top left
        const bromath::Color& outer = lit ? shades.light : shades.dark;
        if (!carved) return {{{{0, w, outer}, {}}}, 1};
        const float half = std::ceil(px / 2 - 0.01f) / s;
        return {{{{0, half, outer}, {half, w, lit ? shades.dark : shades.light}}}, 2};
    }
    return {{{{0, w, side.color}, {}}}, 1};
}

// The sides that share a strip: those of one style and colour are drawn as one,
// for two edges that meet let what is behind them through.
struct Group {
    std::array<bool, 4> has{};
    std::array<float, 4> from{}, to{};
    bromath::Color color{};
    std::string style;
    int band = 0;
};

std::vector<Group> groupsOf(const BorderSide (&side)[4], float s) {
    std::vector<Group> groups;
    for (int i = 0; i < 4; ++i) {
        if (!(side[i].width > 0)) continue;
        const Bands bands = bandsOf(side[i], i, s);
        for (int b = 0; b < bands.count; ++b) {
            const Band& band = bands.band[b];
            auto g = std::find_if(groups.begin(), groups.end(), [&](const Group& g) {
                return g.band == b && g.style == side[i].style && same(g.color, band.color);
            });
            if (g == groups.end()) {
                groups.push_back({});
                g = groups.end() - 1;
                g->color = band.color;
                g->style = side[i].style;
                g->band = b;
            }
            g->has[i] = true;
            g->from[i] = band.from;
            g->to[i] = band.to;
        }
    }
    return groups;
}

struct Box {
    float x, y, w, h;
    // The corner before side `i` (the top left one, clockwise), `prev` in from
    // the side that ends there and `own` in from side i.
    render::PointF corner(int i, float prev, float own) const {
        switch (i) {
            case 0: return {x + prev, y + own};
            case 1: return {x + w - own, y + prev};
            case 2: return {x + w - prev, y + h - own};
            default: return {x + own, y + h - prev};
        }
    }
};

void paintSquare(render::Renderer& renderer, const Box& box, const BorderSide (&side)[4], const Group& g) {
    // Where the strip's edge meets that of the next side: at its own place there
    // when that is one of the group's, else on the line between the corners.
    const auto at = [&](int corner, const std::array<float, 4>& in) {
        const int prev = (corner + 3) % 4, own = corner;
        float p = in[prev], o = in[own];
        if (!g.has[prev]) p = o * side[prev].width / side[own].width;
        if (!g.has[own]) o = p * side[own].width / side[prev].width;
        return box.corner(corner, p, o);
    };
    const int members = g.has[0] + g.has[1] + g.has[2] + g.has[3];
    std::vector<render::PointF> points;
    const auto run = [&](int first, int count) {
        points.clear();
        for (int k = 0; k <= count; ++k) points.push_back(at((first + k) % 4, g.from));
        for (int k = count; k >= 0; --k) points.push_back(at((first + k) % 4, g.to));
        renderer.drawPolygon(points, g.color, {0, 0, 0, 0}, 0.0f);
    };
    if (members == 4) { run(0, 4); return; }
    for (int i = 0; i < 4; ++i) {
        if (!g.has[i] || g.has[(i + 3) % 4]) continue;
        int count = 1;
        while (g.has[(i + count) % 4]) ++count;
        run(i, count);
    }
}

// The part of the box each side of a rounded border owns, as path data.
//
// How far a side's wedge reaches inward along the two corner split lines, as a
// multiple of the border width: a square box needs exactly 1, the trapezoid from
// the outer corners to the inner ones. A rounded corner needs more: its split
// line stays inside the corner's rx x ry box for `min(rx/w, ry/w)` widths, and
// everything the side owns of that arc lies along it. Never past where the two
// split lines cross, or the quad folds over itself. On a circle the crossing is
// the centre and the wedge the exact quadrant.
std::string wedge(int i, const Box& box, const BorderSide (&side)[4], const render::Radii& radii) {
    const int prev = (i + 3) % 4, next = (i + 1) % 4;
    const bool across = i % 2 == 0;
    const float depth = side[i].width, extent = across ? box.w : box.h;
    const float a = side[prev].width, b = side[next].width;
    // Of the corner's radii: along this side, then into the box.
    const auto reach = [&](int corner, float beside) {
        const float along = across ? radii.x[corner] : radii.y[corner], into = across ? radii.y[corner] : radii.x[corner];
        return beside > 0 ? std::min(along / beside, into / depth) : into / depth;
    };
    float k = std::max({1.0f, reach(i, a), reach(next, b)});
    if (a + b > 0) k = std::min(k, extent / (a + b));
    const render::PointF p[4] = {box.corner(i, 0, 0), box.corner(next, 0, 0), box.corner(next, depth * k, b * k),
                                 box.corner(i, a * k, depth * k)};
    char text[256];
    std::snprintf(text, sizeof text, "M%.3f %.3fL%.3f %.3fL%.3f %.3fL%.3f %.3fZ", p[0].x, p[0].y, p[1].x, p[1].y,
                  p[2].x, p[2].y, p[3].x, p[3].y);
    return text;
}

void paintRounded(render::Renderer& renderer, const htmlayout::css::ComputedStyle& css, const Box& box,
                  const render::Radii& radii, const BorderSide (&side)[4], const Group& g) {
    int first = 0;
    while (!g.has[first]) ++first;
    bool all = true;
    for (int i = 0; i < 4; ++i) all &= g.has[i] || !(side[i].width > 0);
    // The box this far in from each side, its corners rounded by what that
    // leaves of the radii.
    const auto contour = [&](const std::array<float, 4>& in) {
        float d[4];
        for (int i = 0; i < 4; ++i) d[i] = g.has[i] ? in[i] : in[first] * side[i].width / side[first].width;
        const float w = box.w - d[3] - d[1], h = box.h - d[0] - d[2];
        if (w <= 0 || h <= 0) return std::string();
        const float dx[4] = {d[3], d[1], d[1], d[3]}, dy[4] = {d[0], d[0], d[2], d[2]};  // TL, TR, BR, BL
        render::Radii r;
        for (int i = 0; i < 4; ++i) {
            r.x[i] = std::max(0.0f, radii.x[i] - dx[i]);
            r.y[i] = std::max(0.0f, radii.y[i] - dy[i]);
        }
        return cornerShapePath(css, box.x + d[3], box.y + d[0], w, h, r);
    };
    const std::string ring = contour(g.from) + contour(g.to);
    if (ring.empty()) return;
    if (!all) {
        std::string own;
        for (int i = 0; i < 4; ++i) if (g.has[i]) own += wedge(i, box, side, radii);
        renderer.save();
        renderer.clipSvgPath(own, render::PathFillRule::NonZero);
    }
    render::GradientPaint paint, none;
    paint.color = g.color;
    none.kind = render::GradientPaint::Kind::None;
    renderer.drawSvgPath(ring, render::PathFillRule::EvenOdd, paint, {}, none, {}, {}, {});
    if (!all) renderer.restore();
}

}  // namespace

// A third of the way to white or to black, of the brightest channel; a colour
// too dark to be darkened is lightened instead, and its light shade once more.
BorderShades borderShades(const bromath::Color& color) {
    const Srgb c{bromath::clinearToSrgb(color.r), bromath::clinearToSrgb(color.g), bromath::clinearToSrgb(color.b)};
    constexpr float kDark = 0x20 / 255.0f, kLight = 0xEB / 255.0f;
    Srgb light = c, dark = c;
    if (apart(c, 0) <= 3 * kDark * kDark) {
        dark = lighter(c);
        light = lighter(dark);
    } else {
        dark = darker(c);
        if (apart(c, 1) > 3 * (1 - kLight) * (1 - kLight)) light = lighter(c);
    }
    const auto linear = [&](const Srgb& s) {
        return bromath::Color{bromath::csrgbToLinear(s.r), bromath::csrgbToLinear(s.g), bromath::csrgbToLinear(s.b), color.a};
    };
    return {linear(light), linear(dark)};
}

void paintBorderSides(render::Renderer& renderer, const htmlayout::css::ComputedStyle& css,
                      float x, float y, float w, float h, const render::Radii& radii, const BorderSide (&side)[4]) {
    const Box box{x, y, w, h};
    const bool rounded = !radii.isZero();
    for (const Group& g : groupsOf(side, std::max(0.1f, renderer.deviceScale()))) {
        if (rounded) paintRounded(renderer, css, box, radii, side, g);
        else paintSquare(renderer, box, side, g);
    }
}

}  // namespace bro::layout
