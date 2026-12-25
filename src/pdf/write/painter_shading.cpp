// Gradients and repeated pictures.

#include "pdf/write/content.h"
#include "pdf/write/painter.h"
#include "pdf/write/stops.h"

#include <algorithm>
#include <cmath>

namespace bro::pdf::write {

std::vector<gfx::GradientStop> ordered(const std::vector<gfx::GradientStop>& from) {
    std::vector<gfx::GradientStop> out;
    float last = 0;
    for (gfx::GradientStop s : from) {
        s.at = last = std::clamp(std::isfinite(s.at) ? s.at : last, last, 1.0f);
        out.push_back(s);
    }
    if (out.empty()) return out;
    if (out.front().at > 0) out.insert(out.begin(), gfx::GradientStop{0, gfx::Color(out.front().color)});
    if (out.back().at < 1) out.push_back(gfx::GradientStop{1, gfx::Color(out.back().color)});
    return out;
}

std::vector<gfx::GradientStop> stepped(const std::vector<gfx::GradientStop>& from) {
    std::vector<gfx::GradientStop> out;
    for (size_t k = 0; k < from.size(); ++k) {
        if (k > 0) {
            const gfx::GradientStop &a = from[k - 1], &b = from[k];
            const bool colours = a.color.r != b.color.r || a.color.g != b.color.g || a.color.b != b.color.b;
            if (colours && a.color.a != b.color.a && b.at > a.at) {
                // A stop with nothing of its colour takes its neighbour's.
                constexpr int kSteps = 12;
                for (int j = 0; j <= kSteps; ++j) {
                    float t = float(j) / kSteps;
                    const float wa = a.color.a * (1 - t), wb = b.color.a * t, w = wa + wb;
                    gfx::Color c;
                    if (w > 0) c = {(a.color.r * wa + b.color.r * wb) / w, (a.color.g * wa + b.color.g * wb) / w,
                                    (a.color.b * wa + b.color.b * wb) / w, w};
                    else c = (j == 0 ? b.color : a.color).withAlpha(0);
                    out.push_back({a.at + (b.at - a.at) * t, c});
                }
                continue;
            }
        }
        out.push_back(from[k]);
    }
    return out;
}

std::vector<gfx::GradientStop> repeated(const std::vector<gfx::GradientStop>& one, int first, int last, bool mirror) {
    std::vector<gfx::GradientStop> out;
    for (int n = first; n < last; ++n) {
        const bool back = mirror && (n % 2 != 0);
        for (size_t k = 0; k < one.size(); ++k) {
            const gfx::GradientStop& s = back ? one[one.size() - 1 - k] : one[k];
            out.push_back({float(n) + (back ? 1 - s.at : s.at), s.color});
        }
    }
    return out;
}

namespace {

// The colour (or, `alpha`, the coverage) along the stops, as functions of one
// value from the first's place to the last's.
std::string functionOf(const std::vector<gfx::GradientStop>& stops, bool alpha) {
    const auto value = [&](const gfx::Color& c) {
        std::string s = "[";
        if (alpha) putNums(s, {c.a}, 4);
        else putNums(s, {c.r, c.g, c.b}, 4);
        return s + "]";
    };
    std::string parts, bounds, encode;
    int count = 0;
    for (size_t k = 1; k < stops.size(); ++k) {
        if (!(stops[k].at > stops[k - 1].at)) continue;
        if (count++) bounds += num(stops[k - 1].at, 6) + " ";
        parts += "<< /FunctionType 2 /Domain [0 1] /N 1 /C0 " + value(stops[k - 1].color) + " /C1 " + value(stops[k].color) +
                 " >> ";
        encode += "0 1 ";
    }
    if (count == 0) return {};
    return "<< /FunctionType 3 /Domain [" + num(stops.front().at, 6) + " " + num(stops.back().at, 6) + "] /Functions [ " +
           parts + "] /Bounds [ " + bounds + "] /Encode [ " + encode + "] >>";
}

} // namespace

bool Painter::gradient(const gfx::Shader& shader, const gfx::Rect& user, float alpha, gfx::Blend blend) {
    using Kind = gfx::Shader::Kind;
    if (shader.kind == Kind::Sweep) return conic(shader, user, alpha, blend);
    if (shader.kind != Kind::Linear && shader.kind != Kind::Radial) return false;
    std::vector<gfx::GradientStop> stops = ordered(shader.stops);
    if (stops.empty()) return true;
    if (!shader.straightMix) stops = stepped(stops);

    const gfx::Point along = shader.p1 - shader.p0;
    const float grow = shader.r1 - shader.r0;
    const bool linear = shader.kind == Kind::Linear;
    if (linear ? along.length() < 1e-6f : along.length() < 1e-6f && std::fabs(grow) < 1e-6f) {
        // No room between its ends: what lies beyond them is all there is.
        if (shader.tile == gfx::Tile::None) return true;
        const gfx::Color c = stops.back().color;
        gfx::Path all;
        all.addRect(now_.clip.outset(2, 2));
        useState(alpha * c.a, blend);
        useFill(c);
        if (putPath(out(), all, {})) out() += "f\n";
        return true;
    }

    if (shader.tile == gfx::Tile::Repeat || shader.tile == gfx::Tile::Mirror) {
        bool ok = false;
        const gfx::Matrix back = shader.local.inverse(&ok);
        if (!ok) return true;
        const gfx::Point corners[4] = {back.map(gfx::Point{user.left, user.top}), back.map(gfx::Point{user.right, user.top}),
                                       back.map(gfx::Point{user.right, user.bottom}),
                                       back.map(gfx::Point{user.left, user.bottom})};
        float low = 0, high = 1;
        if (linear) {
            const float d = gfx::dot(along, along);
            low = 1e30f, high = -1e30f;
            for (const gfx::Point& c : corners) {
                const float t = gfx::dot(c - shader.p0, along) / d;
                low = std::min(low, t);
                high = std::max(high, t);
            }
        } else {
            if (along.length() > 1e-4f || grow <= 0) return false;   // circles that are not about one point
            float far = 0;
            for (const gfx::Point& c : corners) far = std::max(far, (c - shader.p0).length());
            low = -shader.r0 / grow;
            high = (far - shader.r0) / grow;
        }
        if (!(high - low < kMostPeriods)) return false;
        const int first = int(std::floor(low)), last = std::max(first + 1, int(std::ceil(high)));
        stops = repeated(stops, first, last, shader.tile == gfx::Tile::Mirror);
        if (!linear && stops.front().at * grow + shader.r0 < 0) {
            // No circle is smaller than none: start where the radius is 0.
            const float zero = -shader.r0 / grow;
            std::vector<gfx::GradientStop> cut;
            for (size_t k = 0; k < stops.size(); ++k) {
                if (stops[k].at < zero) continue;
                if (cut.empty() && k > 0 && stops[k].at > zero) {
                    const gfx::GradientStop &a = stops[k - 1], &b = stops[k];
                    const float t = b.at > a.at ? (zero - a.at) / (b.at - a.at) : 0;
                    const auto mix = [t](float x, float y) { return x + (y - x) * t; };
                    cut.push_back({zero, {mix(a.color.r, b.color.r), mix(a.color.g, b.color.g), mix(a.color.b, b.color.b),
                                          mix(a.color.a, b.color.a)}});
                }
                cut.push_back(stops[k]);
            }
            stops = std::move(cut);
        }
    }

    const float t0 = stops.front().at, t1 = stops.back().at;
    std::string where = linear ? "/ShadingType 2 /Coords [" : "/ShadingType 3 /Coords [";
    const auto end = [&](float t) {
        const gfx::Point p = shader.p0 + along * t;
        putNums(where, {p.x, p.y}, 4);
        if (!linear) putNums(where, {std::max(0.0f, shader.r0 + grow * t)}, 4);
    };
    end(t0);
    end(t1);
    where += "] /Domain [" + num(t0, 6) + " " + num(t1, 6) + "] /Extend " +
             (shader.tile == gfx::Tile::None ? "[false false]" : "[true true]");
    const std::string colour = functionOf(stops, false);
    if (colour.empty()) return true;

    std::string place;
    putMatrix(place, now_.matrix * shader.local);
    bool even = true;
    for (const gfx::GradientStop& s : stops) even = even && s.color.a == stops.front().color.a;
    const int coverage =
        even ? 0 : pool_.once("<< /ColorSpace /DeviceGray " + where + " /Function " + functionOf(stops, true) + " >>");
    const int shading = pool_.once("<< /ColorSpace /DeviceRGB " + where + " /Function " + colour + " >>");
    useShading(shading, coverage, place, even ? alpha * stops.front().color.a : alpha, blend);
    return true;
}

void Painter::useShading(int shading, int coverage, const std::string& place, float alpha, gfx::Blend blend) {
    if (coverage == 0) {
        useState(alpha, blend);
    } else {
        Stream mask;
        mask.shadings.insert(coverage);
        mask.out = place + "cm\n/S" + std::to_string(coverage) + " sh\n";
        const int group = form(mask, "/DeviceGray");
        const int seen = pool_.once("<< /Type /ExtGState /SMask << /Type /Mask /S /Luminosity /G " + Doc::ref(group) + " >> >>");
        useState(alpha, blend);
        stream().states.insert(seen);
        out() += "/G" + std::to_string(seen) + " gs\n";   // (undone by the Q around the clip)
    }
    stream().shadings.insert(shading);
    out() += "q\n" + place + "cm\n/S" + std::to_string(shading) + " sh\nQ\n";
}

bool Painter::tiles(const gfx::Shader& shader, const gfx::Rect& user, float alpha, gfx::Blend blend) {
    if (shader.kind != gfx::Shader::Kind::Image || shader.within) return false;
    if (!shader.image) return true;
    bool ok = false;
    const gfx::Matrix back = shader.local.inverse(&ok);
    const float w = float(shader.image->width()), h = float(shader.image->height());
    if (!ok || w <= 0 || h <= 0) return true;
    const gfx::Rect seen = back.map(user);
    if (!seen.finite()) return false;
    const auto range = [](gfx::Tile tile, float from, float to, float size, int& first, int& last) {
        const bool again = tile == gfx::Tile::Repeat || tile == gfx::Tile::Mirror;
        const float a = again ? std::floor(from / size) : 0, b = again ? std::ceil(to / size) : 1;
        if (!(b - a < 4096)) return false;
        first = int(a);
        last = int(b);
        return true;
    };
    int x0 = 0, x1 = 0, y0 = 0, y1 = 0;
    if (!range(shader.tileX, seen.left, seen.right, w, x0, x1) || !range(shader.tileY, seen.top, seen.bottom, h, y0, y1) ||
        int64_t(x1 - x0) * int64_t(y1 - y0) > 4096)
        return false;
    // An edge carried on is no picture of its own.
    if ((shader.tileX == gfx::Tile::Clamp && (seen.left < -0.5f || seen.right > w + 0.5f)) ||
        (shader.tileY == gfx::Tile::Clamp && (seen.top < -0.5f || seen.bottom > h + 0.5f)))
        return false;
    const Images::Placed placed = pool_.images.of(shader.image, shader.sampling.filter != gfx::Sampling::Filter::Nearest);
    if (placed.object == 0) return true;
    useState(alpha, blend);
    const gfx::Matrix unit = gfx::Matrix::scale(w, h) * placed.picture * gfx::Matrix{1, 0, 0, -1, 0, 1};
    for (int y = y0; y < y1; ++y) {
        for (int x = x0; x < x1; ++x) {
            gfx::Matrix m = gfx::Matrix::translate(float(x) * w, float(y) * h);
            if (shader.tileX == gfx::Tile::Mirror && x % 2 != 0) m = m * gfx::Matrix{-1, 0, 0, 1, w, 0};
            if (shader.tileY == gfx::Tile::Mirror && y % 2 != 0) m = m * gfx::Matrix{1, 0, 0, -1, 0, h};
            placeImage(placed.object, now_.matrix * shader.local * m * unit);
        }
    }
    return true;
}

void Painter::shade(const gfx::Shader& shader, const gfx::Rect& user, float alpha, gfx::Blend blend) {
    if (gradient(shader, user, alpha, blend) || tiles(shader, user, alpha, blend)) return;
    // The shape cuts it out; the picture is of the box around that.
    auto own = std::make_shared<gfx::Shader>(shader);
    if (own->image && !(own->image = pool_.images.readable(own->image))) return;
    gfx::Paint paint;
    paint.color.a = alpha;
    paint.blend = blend;
    paint.shader = std::move(own);
    picture(now_.matrix.map(user), pool_.dpi / 96, paint, [&](gfx::Canvas& c, const gfx::Paint& p) { c.drawRect(user, p); });
}

} // namespace bro::pdf::write
