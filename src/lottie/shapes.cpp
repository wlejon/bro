// The shapes of a layer at a time. A group's items are listed with the top one
// first; a paint fills what is listed before it in its group (and in the groups
// among that), and a modifier changes the same.

#include "lottie/model.h"
#include "lottie/modifiers.h"

#include <algorithm>
#include <cmath>

namespace bro::lottie {

namespace {

constexpr size_t kMostOutlines = 50000;

float area(const Curve& c) {
    float sum = 0;
    for (size_t i = 0; i + 1 < c.pts.size(); ++i) sum += gfx::cross(c.pts[i], c.pts[i + 1]);
    return sum;
}

class Walk {
public:
    Walk(float frame, Drawn& out) : frame_(frame), out_(out) {}

    void group(const std::vector<Item>& items, const Matrix& at, float alpha, int depth) {
        const size_t first = out_.outlines.size(), firstPaint = out_.paints.size();
        for (const Item& it : items) {
            if (it.hidden || depth > 64) continue;
            switch (it.kind) {
                case Item::Kind::Group:
                    group(it.items, at * it.transform.at(frame_), alpha * it.transform.alpha(frame_), depth + 1);
                    break;
                case Item::Kind::Rect: shape(it, at, rectCurve(it.a.point(frame_), it.b.point(frame_), it.c.one(frame_))); break;
                case Item::Kind::Ellipse: shape(it, at, ellipseCurve(it.a.point(frame_), it.b.point(frame_))); break;
                case Item::Kind::Star:
                    shape(it, at, starCurve(it.a.point(frame_), it.b.one(frame_), it.c.one(frame_), it.d.one(frame_), it.e.one(frame_),
                                            it.f.one(frame_), it.g.one(frame_)));
                    break;
                case Item::Kind::Polygon:
                    shape(it, at, polygonCurve(it.a.point(frame_), it.b.one(frame_), it.c.one(frame_), it.d.one(frame_), it.e.one(frame_)));
                    break;
                case Item::Kind::Path: shape(it, at, it.path.at(frame_)); break;
                case Item::Kind::Fill: case Item::Kind::Stroke: case Item::Kind::GradientFill: case Item::Kind::GradientStroke: {
                    Painted p{&it, at, alpha, {}};
                    for (size_t i = first; i < out_.outlines.size(); ++i)
                        if (!out_.outlines[i].gone) p.outlines.push_back(static_cast<uint32_t>(i));
                    if (!p.outlines.empty()) out_.paints.push_back(std::move(p));
                    break;
                }
                case Item::Kind::Trim: trim(it, first); break;
                case Item::Kind::Round: each(first, [&, r = it.a.one(frame_)](Curve& c) { roundCorners(c, r); }); break;
                case Item::Kind::Bloat: each(first, [&, k = it.a.one(frame_)](Curve& c) { bloat(c, k); }); break;
                case Item::Kind::Offset:
                    each(first, [&, by = it.a.one(frame_), limit = it.b.one(frame_, 4)](Curve& c) { c = offsetCurve(c, by, it.stroke.join, limit); });
                    break;
                case Item::Kind::ZigZag:
                    each(first, [&, size = it.a.one(frame_), ridges = it.b.one(frame_)](Curve& c) { zigZag(c, size, ridges, it.mode == 2); });
                    break;
                case Item::Kind::Twist: turn(it, at, first); break;
                case Item::Kind::Merge: merge(it.mode, first); break;
                case Item::Kind::Repeater: repeat(it, at, first, firstPaint); break;
            }
        }
    }

private:
    float frame_;
    Drawn& out_;

    void shape(const Item& it, const Matrix& at, Curve c) {
        if (!c.segments() || out_.outlines.size() >= kMostOutlines) return;
        if (it.reversed) reverse(c);
        Outline o;
        o.curves.push_back(std::move(c));
        o.at = at;
        out_.outlines.push_back(std::move(o));
    }

    template <class Fn>
    void each(size_t first, Fn&& fn) {
        for (size_t i = first; i < out_.outlines.size(); ++i)
            if (!out_.outlines[i].gone)
                for (Curve& c : out_.outlines[i].curves) fn(c);
    }

    /// Twisted together, about a point of the group: what is furthest from it
    /// stays where it is.
    void turn(const Item& it, const Matrix& at, size_t first) {
        bool ok = false;
        const Matrix back = at.inverse(&ok);
        if (!ok) return;
        const Point centre = it.b.point(frame_);
        float reach = 0;
        for (size_t i = first; i < out_.outlines.size(); ++i) {
            Outline& o = out_.outlines[i];
            if (o.gone) continue;
            const Matrix m = back * o.at;
            o.at = at;
            for (Curve& c : o.curves) {
                for (Point& p : c.pts) p = m.map(p);
                for (size_t k = 0; k < c.pts.size(); k += 3) reach = std::max(reach, (c.pts[k] - centre).length());
            }
        }
        each(first, [&, degrees = it.a.one(frame_)](Curve& c) { twist(c, degrees, centre, reach); });
    }

    void trim(const Item& it, size_t first) {
        float s = std::clamp(it.a.one(frame_) / 100, 0.0f, 1.0f), e = std::clamp(it.b.one(frame_, 100) / 100, 0.0f, 1.0f);
        if (s > e) std::swap(s, e);
        const float width = e - s;
        if (width >= 1) return;
        if (width <= 0) {
            each(first, [](Curve& c) { c = {}; });
            return;
        }
        s += it.c.one(frame_) / 360;
        s -= std::floor(s);
        e = s + width;

        float total = 0;
        size_t count = 0;
        each(first, [&](Curve& c) { ++count; if (it.mode == 2) total += lengthOf(c); });
        if (it.mode != 2 || count == 1) {
            for (size_t i = first; i < out_.outlines.size(); ++i) {
                Outline& o = out_.outlines[i];
                if (o.gone) continue;
                std::vector<Curve> parts;
                for (const Curve& c : o.curves) {
                    const float l = lengthOf(c);
                    if (c.closed) {
                        keep(parts, cut(c, s * l, e * l));
                    } else {
                        keep(parts, cut(c, s * l, std::min(e, 1.0f) * l));
                        if (e > 1) keep(parts, cut(c, 0, (e - 1) * l));
                    }
                }
                o.curves = std::move(parts);
            }
            return;
        }
        // Every path as one after another.
        float at = 0;
        for (size_t i = first; i < out_.outlines.size(); ++i) {
            Outline& o = out_.outlines[i];
            if (o.gone) continue;
            std::vector<Curve> parts;
            for (Curve& c : o.curves) {
                const float l = lengthOf(c);
                const auto piece = [&](float from, float to) {
                    from = std::max(from * total - at, 0.0f);
                    to = std::min(to * total - at, l);
                    if (from <= 0 && to >= l) parts.push_back(c);
                    else keep(parts, cut(c, from, to));
                };
                piece(s, std::min(e, 1.0f));
                if (e > 1) piece(0, e - 1);
                at += l;
            }
            o.curves = std::move(parts);
        }
    }
    static void keep(std::vector<Curve>& to, Curve&& c) {
        if (c.segments()) to.push_back(std::move(c));
    }

    void merge(int mode, size_t first) {
        std::vector<size_t> which;
        for (size_t i = first; i < out_.outlines.size(); ++i)
            if (!out_.outlines[i].gone) which.push_back(i);
        if (which.size() < 2) return;
        Outline one;
        const auto placed = [&](const Outline& o, bool oneWay) {
            for (Curve c : o.curves) {
                for (Point& p : c.pts) p = o.at.map(p);
                // Turned the same way they are joined where they overlap.
                if (oneWay && area(c) < 0) reverse(c);
                one.curves.push_back(std::move(c));
            }
        };
        const auto path = [&](const Outline& o) {
            gfx::Path p;
            for (const Curve& c : o.curves) append(p, c, o.at);
            return p;
        };
        if (mode == 3 || mode == 4) {
            // The bottom one is what is cut, by all that lie on it.
            placed(out_.outlines[which.back()], false);
            one.clips = out_.outlines[which.back()].clips;
            for (size_t k = 0; k + 1 < which.size(); ++k) one.clips.push_back({path(out_.outlines[which[k]]), mode == 3});
        } else {
            for (const size_t i : which) placed(out_.outlines[i], mode == 2);
            one.evenOdd = mode == 5;
        }
        for (const size_t i : which) out_.outlines[i].gone = true;
        out_.outlines.push_back(std::move(one));
    }

    void repeat(const Item& it, const Matrix& at, size_t first, size_t firstPaint) {
        const float wanted = std::clamp(it.a.one(frame_, 1), 0.0f, 10000.0f);
        const int copies = static_cast<int>(std::ceil(wanted));
        const std::vector<Outline> outlines(out_.outlines.begin() + static_cast<ptrdiff_t>(first), out_.outlines.end());
        const std::vector<Painted> paints(out_.paints.begin() + static_cast<ptrdiff_t>(firstPaint), out_.paints.end());
        out_.outlines.resize(first);
        out_.paints.resize(firstPaint);
        bool ok = false;
        const Matrix back = at.inverse(&ok);
        if (!ok) return;
        const Transform& t = it.transform;
        const Point move = t.position.point(frame_), anchor = t.anchor.point(frame_), grow = t.scale.point(frame_, {100, 100});
        const float turn = t.rotation.one(frame_), offset = it.b.one(frame_);
        const float from = it.c.one(frame_, 100) / 100, to = it.d.one(frame_, 100) / 100;
        const auto power = [](float base, float n) { return base >= 0 ? std::pow(base, n) : std::pow(-base, n) * (std::fmod(std::round(n), 2.0f) != 0 ? -1.0f : 1.0f); };
        for (int i = 0; i < copies; ++i) {
            // Top first: the last copy, unless they go below.
            const int k = it.mode == 2 ? i : copies - 1 - i;
            if (out_.outlines.size() + outlines.size() > kMostOutlines) break;
            const float n = static_cast<float>(k) + offset;
            const Matrix one = Matrix::translate(move.x * n + anchor.x, move.y * n + anchor.y) *
                               Matrix::rotate(turn * n * 0.017453292519943295f) *
                               Matrix::scale(power(grow.x / 100, n), power(grow.y / 100, n)) * Matrix::translate(-anchor.x, -anchor.y);
            const Matrix m = at * one * back;
            const auto base = static_cast<uint32_t>(out_.outlines.size());
            for (Outline o : outlines) {
                o.at = m * o.at;
                for (Outline::Clip& c : o.clips) c.path = c.path.transformed(m);
                out_.outlines.push_back(std::move(o));
            }
            const float alpha = copies > 1 ? from + (to - from) * static_cast<float>(k) / static_cast<float>(copies - 1) : from;
            for (Painted p : paints) {
                p.at = m * p.at;
                p.alpha *= std::clamp(alpha, 0.0f, 1.0f);
                for (uint32_t& o : p.outlines) o = o - static_cast<uint32_t>(first) + base;
                out_.paints.push_back(std::move(p));
            }
        }
    }
};

/// The gradient's stops: its colours, with its alphas where those change.
std::vector<gfx::GradientStop> stopsOf(const Item& it, float frame) {
    std::vector<float> v(static_cast<size_t>(std::max(0, it.stops.dims)));
    it.stops.at(frame, v.data(), it.stops.dims);
    const size_t n = static_cast<size_t>(it.colours), rest = n * 4;
    const size_t alphas = v.size() > rest ? (v.size() - rest) / 2 : 0;
    const auto alphaAt = [&](float at) {
        if (!alphas) return 1.0f;
        const float* a = &v[rest];
        if (at <= a[0]) return a[1];
        for (size_t i = 1; i < alphas; ++i) {
            const float *p = a + (i - 1) * 2, *q = a + i * 2;
            if (at <= q[0]) return q[0] > p[0] ? p[1] + (q[1] - p[1]) * (at - p[0]) / (q[0] - p[0]) : q[1];
        }
        return a[(alphas - 1) * 2 + 1];
    };
    const auto colourAt = [&](float at) {
        const auto of = [&](size_t i) { return Color{v[i * 4 + 1], v[i * 4 + 2], v[i * 4 + 3], 1}; };
        if (at <= v[0]) return of(0);
        for (size_t i = 1; i < n; ++i) {
            const float a = v[(i - 1) * 4], b = v[i * 4];
            if (at > b) continue;
            const float k = b > a ? (at - a) / (b - a) : 1;
            const Color p = of(i - 1), q = of(i);
            return Color{p.r + (q.r - p.r) * k, p.g + (q.g - p.g) * k, p.b + (q.b - p.b) * k, 1};
        }
        return of(n - 1);
    };
    std::vector<gfx::GradientStop> out;
    if (!n) return out;
    for (size_t i = 0; i < n; ++i) out.push_back({v[i * 4], {v[i * 4 + 1], v[i * 4 + 2], v[i * 4 + 3], alphaAt(v[i * 4])}});
    for (size_t i = 0; i < alphas; ++i) {
        const float at = v[rest + i * 2];
        if (std::any_of(out.begin(), out.end(), [&](const gfx::GradientStop& s) { return s.at == at; })) continue;
        Color c = colourAt(at);
        c.a = v[rest + i * 2 + 1];
        out.push_back({at, c});
    }
    std::stable_sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.at < b.at; });
    for (gfx::GradientStop& s : out) {
        s.at = std::clamp(s.at, 0.0f, 1.0f);
        for (float* f : {&s.color.r, &s.color.g, &s.color.b, &s.color.a}) *f = std::clamp(*f, 0.0f, 1.0f);
    }
    return out;
}

gfx::ShaderRef gradientOf(const Item& it, float frame) {
    std::vector<gfx::GradientStop> stops = stopsOf(it, frame);
    if (stops.empty()) return nullptr;
    auto s = std::make_shared<gfx::Shader>();
    s->stops = std::move(stops);
    s->straightMix = true;
    const Point a = it.d.point(frame), b = it.e.point(frame);
    s->p0 = a;
    s->p1 = b;
    if (it.radial) {
        s->kind = gfx::Shader::Kind::Radial;
        s->p1 = a;
        s->r1 = (b - a).length();
        const float focus = std::clamp(it.f.one(frame) / 100, -0.99f, 0.99f);
        if (focus != 0) {
            const float angle = std::atan2(b.y - a.y, b.x - a.x) + it.g.one(frame) * 0.017453292519943295f;
            s->p0 = a + Point{std::cos(angle), std::sin(angle)} * (s->r1 * focus);
        }
    }
    return s;
}

}  // namespace

Drawn shapesAt(const std::vector<Item>& items, float frame) {
    Drawn d;
    Walk(frame, d).group(items, {}, 1, 0);
    return d;
}

bool moves(const std::vector<Item>& items) {
    for (const Item& it : items) {
        if (it.paints()) continue;   // read as they are drawn
        for (const Track* t : {&it.a, &it.b, &it.c, &it.d, &it.e, &it.f, &it.g})
            if (t->moves()) return true;
        if (it.path.moves() || it.transform.moves() || moves(it.items)) return true;
    }
    return false;
}

void drawShapes(gfx::Canvas& canvas, const Drawn& d, float frame, float alpha) {
    for (size_t i = d.paints.size(); i-- > 0;) {
        const Painted& p = d.paints[i];
        const Item& it = *p.paint;
        gfx::Paint paint;
        const float shown = std::clamp(it.b.one(frame, 100) / 100, 0.0f, 1.0f) * p.alpha * alpha;
        if (!(shown > 0)) continue;
        if (it.kind == Item::Kind::Fill || it.kind == Item::Kind::Stroke) {
            paint.color = it.a.color(frame);
        } else {
            paint.shader = gradientOf(it, frame);
            if (!paint.shader) continue;
        }
        paint.color.a = shown;
        paint.blend = it.blend;
        if (it.kind == Item::Kind::Stroke || it.kind == Item::Kind::GradientStroke) {
            gfx::Stroke s = it.stroke;
            s.width = it.c.one(frame, 1);
            if (!(s.width > 0)) continue;
            float all = 0;
            for (const Track& t : it.dashes) s.dash.push_back(std::max(0.0f, t.one(frame))), all += s.dash.back();
            if (!(all > 0)) s.dash.clear();
            s.dashOffset = it.dashOffset.one(frame);
            paint.stroke = std::move(s);
        }
        bool ok = false;
        const Matrix back = p.at.inverse(&ok);
        if (!ok) continue;

        gfx::Path path;
        path.rule = it.rule;
        const auto put = [&](gfx::Path& to, const Outline& o) {
            const Matrix m = o.at == p.at ? Matrix{} : back * o.at;
            if (!o.evenOdd) {
                for (const Curve& c : o.curves) append(to, c, m);
                return;
            }
            gfx::Path crossed;
            crossed.rule = gfx::FillRule::EvenOdd;
            for (const Curve& c : o.curves) append(crossed, c, m);
            to.addPath(gfx::simplified(crossed));
        };
        canvas.save();
        for (const uint32_t n : p.outlines) {
            const Outline& o = d.outlines[n];
            if (o.clips.empty()) {
                put(path, o);
                continue;
            }
            // What was cut by others is drawn by itself.
            gfx::Path alone;
            alone.rule = it.rule;
            put(alone, o);
            canvas.save();
            for (const Outline::Clip& c : o.clips) canvas.clipPath(c.path, c.outside);
            canvas.concat(p.at);
            canvas.drawPath(alone, paint);
            canvas.restore();
        }
        canvas.concat(p.at);
        if (!path.empty()) canvas.drawPath(path, paint);
        canvas.restore();
    }
}

}  // namespace bro::lottie
