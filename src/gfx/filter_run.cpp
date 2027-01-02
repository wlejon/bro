#include "gfx/filter_run.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>

namespace bro::gfx {

// ---- Noise (SVG 1.1, 15.24) -----------------------------------------------------

Noise::Noise(float seedIn) {
    constexpr long kM = 2147483647, kA = 16807, kQ = 127773, kR = 2836;
    long seed = long(seedIn);
    if (seed <= 0) seed = -(seed % (kM - 1)) + 1;
    if (seed > kM - 1) seed = kM - 1;
    auto random = [&seed] {
        long r = kA * (seed % kQ) - kR * (seed / kQ);
        if (r <= 0) r += kM;
        return seed = r;
    };
    for (int k = 0; k < 4; ++k) {
        for (int i = 0; i < kSize; ++i) {
            lattice_[i] = i;
            for (int j = 0; j < 2; ++j) gradient_[k][i][j] = float((random() % (kSize + kSize)) - kSize) / kSize;
            const float s = std::hypot(gradient_[k][i][0], gradient_[k][i][1]);
            if (s > 0) gradient_[k][i][0] /= s, gradient_[k][i][1] /= s;
        }
    }
    for (int i = kSize - 1; i > 0; --i) std::swap(lattice_[i], lattice_[random() % kSize]);
    for (int i = 0; i < kSize + 2; ++i) {
        lattice_[kSize + i] = lattice_[i];
        for (auto& g : gradient_) g[kSize + i][0] = g[i][0], g[kSize + i][1] = g[i][1];
    }
}

float Noise::noise2(int channel, Point v, bool stitch, int width, int height, int wrapX, int wrapY) const {
    constexpr float kN = 4096;
    const float tx = v.x + kN, ty = v.y + kN;
    int bx0 = int(tx), bx1 = bx0 + 1, by0 = int(ty), by1 = by0 + 1;
    const float rx0 = tx - std::floor(tx), rx1 = rx0 - 1, ry0 = ty - std::floor(ty), ry1 = ry0 - 1;
    if (stitch) {
        if (bx0 >= wrapX) bx0 -= width;
        if (bx1 >= wrapX) bx1 -= width;
        if (by0 >= wrapY) by0 -= height;
        if (by1 >= wrapY) by1 -= height;
    }
    bx0 &= 255, bx1 &= 255, by0 &= 255, by1 &= 255;
    const int i = lattice_[bx0], j = lattice_[bx1];
    const auto& g = gradient_[channel];
    auto curve = [](float t) { return t * t * (3 - 2 * t); };
    auto lin = [](float t, float a, float b) { return a + t * (b - a); };
    auto dotAt = [&g](int k, float x, float y) { return x * g[k][0] + y * g[k][1]; };
    const float sx = curve(rx0), sy = curve(ry0);
    const float a = lin(sx, dotAt(lattice_[i + by0], rx0, ry0), dotAt(lattice_[j + by0], rx1, ry0));
    const float b = lin(sx, dotAt(lattice_[i + by1], rx0, ry1), dotAt(lattice_[j + by1], rx1, ry1));
    return lin(sy, a, b);
}

float stitched(float f, float size) {
    if (!(f > 0) || !(size > 0)) return f;
    const float lo = std::floor(size * f) / size, hi = std::ceil(size * f) / size;
    return lo > 0 && f / lo < hi / f ? lo : hi;
}

float Noise::at(int channel, Point p, Point f, int octaves, bool fractal, Point repeat) const {
    const bool stitch = repeat.x > 0 && repeat.y > 0;
    int width = 0, height = 0, wrapX = 0, wrapY = 0;
    if (stitch) {
        f = {stitched(f.x, repeat.x), stitched(f.y, repeat.y)};
        width = int(repeat.x * f.x + 0.5f), height = int(repeat.y * f.y + 0.5f);
        wrapX = width + 4096, wrapY = height + 4096;
    }
    Point v{p.x * f.x, p.y * f.y};
    float sum = 0, ratio = 1;
    for (int k = 0; k < octaves; ++k) {
        const float n = noise2(channel, v, stitch, width, height, wrapX, wrapY);
        sum += (fractal ? n : std::fabs(n)) / ratio;
        v = v * 2;
        ratio *= 2;
        if (stitch) width *= 2, wrapX = 2 * wrapX - 4096, height *= 2, wrapY = 2 * wrapY - 4096;
    }
    return std::clamp(fractal ? (sum + 1) * 0.5f : sum, 0.0f, 1.0f);
}

// ---- The nodes -------------------------------------------------------------------

namespace {

struct Runner {
    const Picture& source;
    const Matrix& space;
    const IRect all;
    const PixelFormat format;
    const float most = format.wide ? std::numeric_limits<float>::max() : 1.0f;   // of a colour
    const float least = format.wide ? -most : 0.0f;
    const float sx = std::hypot(space.a, space.b), sy = std::hypot(space.c, space.d);
    std::map<const Filter*, std::shared_ptr<const Picture>> done;   // a node may be read more than once

    std::shared_ptr<const Picture> input(const Filter& f, size_t k) {
        if (k >= f.in.size() || !f.in[k]) return {std::shared_ptr<void>(), &source};
        auto& slot = done[f.in[k].get()];
        if (!slot) {
            auto made = std::make_shared<const Picture>(run(*f.in[k]));
            done[f.in[k].get()] = made;
            return made;
        }
        return slot;
    }

    template <typename Fn> static void each(Picture& p, Fn&& fn) {
        eachRow(p.at, 2, [&](int y) {
            Px* row = p.row(y);
            for (int x = p.at.left; x < p.at.right; ++x) fn(x, y, row[x - p.at.left]);
        });
    }
    // The colours without their alpha, changed, and with it again.
    template <typename Fn> void eachStraight(Picture& p, Fn&& fn) const {
        each(p, [this, &fn](int, int, Px& c) {
            float v[4] = {0, 0, 0, c.a};
            if (c.a > 0) v[0] = c.r / c.a, v[1] = c.g / c.a, v[2] = c.b / c.a;
            fn(v);
            for (int k = 0; k < 3; ++k) v[k] = std::clamp(v[k], least, most);
            v[3] = std::clamp(v[3], 0.0f, 1.0f);
            c = {v[0] * v[3], v[1] * v[3], v[2] * v[3], v[3]};
        });
    }
    // On a picture that covers `all`: for what changes nothing at all too.
    Picture everywhere(const Picture& in) const {
        Picture out(all.join(in.at));
        each(out, [&in](int x, int y, Px& c) { c = in.get(x, y); });
        return out;
    }

    Picture blur(const Picture& in, float dx, float dy, Tile tile) const {
        dx = sanitizeBlurSigma(dx);
        dy = sanitizeBlurSigma(dy);
        const int rx = int(std::ceil(3 * dx)), ry = int(std::ceil(3 * dy));
        if (rx <= 0 && ry <= 0) return in;
        if (in.px.empty()) return {};
        auto clampI = [](int64_t v) { return int(std::clamp<int64_t>(v, INT32_MIN / 4, INT32_MAX / 4)); };
        const IRect to = tile == Tile::None
            ? IRect{clampI(int64_t(in.at.left) - rx), clampI(int64_t(in.at.top) - ry),
                    clampI(int64_t(in.at.right) + rx), clampI(int64_t(in.at.bottom) + ry)}
            : all;
        auto kernel = [](float s, int r) {
            std::vector<float> w(size_t(2) * size_t(r) + 1u);
            float total = 0;
            for (int k = -r; k <= r; ++k)
                total += w[size_t(k + r)] = (r == 0 || k == 0) ? 1.0f : std::exp(-0.5f * k * k / (s * s));
            for (float& v : w) v /= total;
            return w;
        };
        auto place = [tile](int v, int lo, int hi) {
            if (v >= lo && v < hi) return v;
            if (tile == Tile::None) return INT32_MIN;
            if (tile == Tile::Clamp) return std::clamp(v, lo, hi - 1);
            const int n = hi - lo, m = tile == Tile::Repeat ? n : 2 * n;
            const int u = (((v - lo) % m) + m) % m;
            return lo + (u < n ? u : 2 * n - 1 - u);
        };
        const std::vector<float> kx = kernel(dx, rx), ky = kernel(dy, ry);
        Picture mid(IRect{to.left, in.at.top, to.right, in.at.bottom}), out(to);
        // Each pass adds whole rows, a weight at a time: along, the row itself
        // moved by a pixel each time; down, the rows above and below.
        const auto add = [](Px* o, const Px* from, float w, int n) {
            for (int x = 0; x < n; ++x) o[x] = o[x] + from[x] * w;
        };
        const int n = to.width();
        eachRow(mid.at, 2 * rx + 1, [&](int y) {
            const Px* row = in.row(y);
            std::vector<Px> wide(size_t(n) + 2u * size_t(rx));
            for (int x = 0; x < n + 2 * rx; ++x) {
                if (const int u = place(to.left - rx + x, in.at.left, in.at.right); u != INT32_MIN) wide[size_t(x)] = row[u - in.at.left];
            }
            for (int k = 0; k <= 2 * rx; ++k) add(mid.row(y), wide.data() + k, kx[size_t(k)], n);
        });
        eachRow(to, 2 * ry + 1, [&](int y) {
            for (int k = -ry; k <= ry; ++k) {
                if (const int v = place(y + k, in.at.top, in.at.bottom); v != INT32_MIN) add(out.row(y), mid.row(v), ky[size_t(k + ry)], n);
            }
        });
        return out;
    }

    static Picture moved(Picture p, float dx, float dy) {
        const int x = int(std::lround(dx)), y = int(std::lround(dy));
        p.at = {p.at.left + x, p.at.top + y, p.at.right + x, p.at.bottom + y};
        return p;
    }

    Picture grow(const Picture& in, float rx, float ry, bool dilate) const {
        const int x0 = int(std::lround(rx)), y0 = int(std::lround(ry));
        if (in.px.empty()) return {};
        auto pick = [dilate](const Px& a, const Px& b) {
            return dilate ? Px{std::max(a.r, b.r), std::max(a.g, b.g), std::max(a.b, b.b), std::max(a.a, b.a)}
                          : Px{std::min(a.r, b.r), std::min(a.g, b.g), std::min(a.b, b.b), std::min(a.a, b.a)};
        };
        const IRect to = dilate ? IRect{in.at.left - x0, in.at.top - y0, in.at.right + x0, in.at.bottom + y0} : in.at;
        Picture mid(IRect{to.left, in.at.top, to.right, in.at.bottom}), out(to);
        each(mid, [&](int x, int y, Px& c) {
            c = in.get(x - x0, y);
            for (int k = -x0 + 1; k <= x0; ++k) c = pick(c, in.get(x + k, y));
        });
        each(out, [&](int x, int y, Px& c) {
            c = mid.get(x, y - y0);
            for (int k = -y0 + 1; k <= y0; ++k) c = pick(c, mid.get(x, y + k));
        });
        return out;
    }

    Picture convolve(const Filter& f, const Picture& in) const {
        const Convolution v(f, space);
        if (!v.valid) return in;
        Picture out(f.tile == Tile::None ? v.reach(in.at) : all);
        each(out, [&](int x, int y, Px& c) {
            const Px own = in.get(x, y);
            float sum[4] = {0, 0, 0, 0};
            for (int j = 0; j < v.high; ++j) {
                for (int i = 0; i < v.wide; ++i) {
                    const float k = f.values[size_t((v.high - 1 - j) * v.wide + v.wide - 1 - i)];
                    const Px q = in.get(v.place(x + (i - v.atX) * v.stepX, v.edge.left, v.edge.right),
                                        v.place(y + (j - v.atY) * v.stepY, v.edge.top, v.edge.bottom));
                    const float a = f.only ? (q.a > 0 ? 1 / q.a : 0) : 1;
                    sum[0] += q.r * a * k, sum[1] += q.g * a * k, sum[2] += q.b * a * k, sum[3] += q.a * k;
                }
            }
            for (float& s : sum) s = s * f.p[4] + f.p[5] * own.a;
            for (int k = 0; k < 3; ++k) sum[k] = std::clamp(sum[k], least, most);
            sum[3] = std::clamp(sum[3], 0.0f, 1.0f);
            if (f.only) c = {sum[0] * own.a, sum[1] * own.a, sum[2] * own.a, own.a};
            else if (format.wide) c = {sum[0], sum[1], sum[2], sum[3]};
            else c = {std::min(sum[0], sum[3]), std::min(sum[1], sum[3]), std::min(sum[2], sum[3]), sum[3]};
        });
        return out;
    }

    Picture light(const Filter& f, const Picture& in) const {
        Picture out(all.join(in.at));
        const float scale = std::sqrt(sx * sy);
        auto place = [&](const std::array<float, 3>& v) {
            const Point p = space.map(Point{v[0], v[1]});
            return std::array<float, 3>{p.x, p.y, v[2] * scale};
        };
        const auto unit = [](std::array<float, 3> v) {
            const float n = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
            return n > 0 ? std::array<float, 3>{v[0] / n, v[1] / n, v[2] / n} : v;
        };
        const auto at = f.light.kind == Filter::Light::Kind::Distant ? unit(f.light.at) : place(f.light.at);
        const auto target = place(f.light.target);
        const auto axis = unit({target[0] - at[0], target[1] - at[1], target[2] - at[2]});
        const float cone = std::cos(f.light.cone * 0.017453292f);
        const float height = f.p[0] * scale;
        each(out, [&](int x, int y, Px& c) {
            float a[3][3];
            for (int j = 0; j < 3; ++j)
                for (int i = 0; i < 3; ++i) a[j][i] = in.get(x + i - 1, y + j - 1).a;
            const float nx = -height * 0.25f * (a[0][2] - a[0][0] + 2 * (a[1][2] - a[1][0]) + a[2][2] - a[2][0]);
            const float ny = -height * 0.25f * (a[2][0] - a[0][0] + 2 * (a[2][1] - a[0][1]) + a[2][2] - a[0][2]);
            const auto n = unit({nx, ny, 1});
            auto l = at;
            float k = 1;
            if (f.light.kind != Filter::Light::Kind::Distant) {
                l = unit({at[0] - (x + 0.5f), at[1] - (y + 0.5f), at[2] - height * a[1][1]});
            }
            if (f.light.kind == Filter::Light::Kind::Spot) {
                const float d = -(l[0] * axis[0] + l[1] * axis[1] + l[2] * axis[2]);
                k = d < cone || d <= 0 ? 0 : std::pow(d, f.light.exponent);
                // The rim of the cone, softened as it is drawn elsewhere.
                if (d >= cone && d < cone + 0.016f) k *= (d - cone) / 0.016f;
            }
            const auto lit = [&](float v) { return std::clamp(v, least, most); };
            if (f.kind == Filter::Kind::Diffuse) {
                k *= f.p[1] * std::max(0.0f, n[0] * l[0] + n[1] * l[1] + n[2] * l[2]);
                c = {lit(k * f.color.r), lit(k * f.color.g), lit(k * f.color.b), 1};
            } else {
                const auto h = unit({l[0], l[1], l[2] + 1});
                k *= f.p[1] * std::pow(std::max(0.0f, n[0] * h[0] + n[1] * h[1] + n[2] * h[2]), f.p[2]);
                c = {lit(k * f.color.r), lit(k * f.color.g), lit(k * f.color.b), 0};
                c.a = std::clamp(std::max({c.r, c.g, c.b}), 0.0f, 1.0f);
            }
        });
        return out;
    }

    Picture run(const Filter& f) {
        Picture out = made(f);
        // Kept in 8 bits, as on the GPU.
        if (!format.wide) each(out, [](int, int, Px& c) {
            auto v = [](float k) { return std::floor(std::clamp(k, 0.0f, 1.0f) * 255 + 0.5f) / 255; };
            c = {v(c.r), v(c.g), v(c.b), v(c.a)};
        });
        if (!f.crop) return out;
        const IRect cut = space.map(*f.crop).roundOut();
        if (cut.contains(out.at)) return out;
        Picture less(out.at.intersect(cut));
        each(less, [&out](int x, int y, Px& c) { c = out.get(x, y); });
        return less;
    }

    Picture made(const Filter& f) {
        using K = Filter::Kind;
        const std::shared_ptr<const Picture> in = input(f, 0);
        const auto& p = f.p;
        switch (f.kind) {
            case K::Blur: return blur(*in, std::fabs(p[0]) * sx, std::fabs(p[1]) * sy, f.tile);
            case K::Offset: {
                const Point d = space.mapVector({p[0], p[1]});
                return moved(*in, d.x, d.y);
            }
            case K::ColorMatrix: {
                if (f.values.size() < 20) return *in;
                const float* m = f.values.data();
                Picture out = m[19] != 0 ? everywhere(*in) : *in;
                eachStraight(out, [m](float* v) {
                    const float s[4] = {v[0], v[1], v[2], v[3]};
                    for (int k = 0; k < 4; ++k) {
                        const float* r = m + 5 * k;
                        v[k] = r[0] * s[0] + r[1] * s[1] + r[2] * s[2] + r[3] * s[3] + r[4];
                    }
                });
                return out;
            }
            case K::Table: {
                if (f.table.size() < 1024) return *in;
                Picture out = f.table[768] != 0 ? everywhere(*in) : *in;
                eachStraight(out, [&f](float* v) {
                    for (int k = 0; k < 4; ++k) v[k] = f.table[size_t(k * 256) + size_t(std::clamp(v[k], 0.0f, 1.0f) * 255 + 0.5f)] / 255.0f;
                });
                return out;
            }
            case K::ToLinear: case K::ToSrgb: {
                Picture out = *in;
                const bool linear = f.kind == K::ToLinear;
                eachStraight(out, [linear](float* v) {
                    for (int k = 0; k < 3; ++k) v[k] = linear ? decoded(v[k]) : encoded(v[k]);
                });
                return out;
            }
            case K::Flood: {
                Picture out(all);
                std::fill(out.px.begin(), out.px.end(), premultiplied(f.color));
                return out;
            }
            case K::Paint: {
                Picture out(all);
                if (!f.shader) return out;
                const Fill fill{{0, 0, 0, 1}, f.shader, (space * f.shader->local).inverse()};
                const Shading s(fill, format);
                eachRow(out.at, 4, [&](int y) { s.row(out.at.left, y, out.at.width(), out.row(y)); });
                return out;
            }
            case K::Merge: {
                IRect at;
                std::vector<std::shared_ptr<const Picture>> parts;
                for (size_t k = 0; k < f.in.size(); ++k) at = at.join((parts.emplace_back(input(f, k)))->at);
                Picture out(at);
                each(out, [&](int x, int y, Px& c) {
                    for (const auto& q : parts) c = blend(gfx::Blend::SrcOver, q->get(x, y), c);
                });
                return out;
            }
            case K::Blend: {
                const auto top = input(f, 1);
                Picture out(in->at.join(top->at));
                each(out, [&](int x, int y, Px& c) { c = blend(f.blend, top->get(x, y), in->get(x, y), format.wide); });
                return out;
            }
            case K::Arithmetic: {
                const auto top = input(f, 1);
                Picture out(p[3] != 0 ? all.join(in->at).join(top->at) : in->at.join(top->at));
                each(out, [&](int x, int y, Px& c) {
                    const Px s = top->get(x, y), d = in->get(x, y);
                    if (format.wide) {
                        auto sum = [&p](float u, float v) { return p[0] * u * v + p[1] * u + p[2] * v + p[3]; };
                        c = {sum(s.r, d.r), sum(s.g, d.g), sum(s.b, d.b), std::clamp(sum(s.a, d.a), 0.0f, 1.0f)};
                        return;
                    }
                    auto k = [&p](float u, float v) { return std::clamp(p[0] * u * v + p[1] * u + p[2] * v + p[3], 0.0f, 1.0f); };
                    const float a = k(s.a, d.a);
                    c = {std::min(k(s.r, d.r), a), std::min(k(s.g, d.g), a), std::min(k(s.b, d.b), a), a};
                });
                return out;
            }
            case K::Shadow: {
                Picture shade = *in;
                const Px tint = premultiplied(f.color);
                each(shade, [&tint](int, int, Px& c) { c = tint * c.a; });
                const Point d = space.mapVector({p[0], p[1]});
                shade = moved(blur(shade, p[2] * sx, p[3] * sy, Tile::None), d.x, d.y);
                if (f.only) return shade;
                Picture out(shade.at.join(in->at));
                each(out, [&](int x, int y, Px& c) { c = blend(gfx::Blend::SrcOver, in->get(x, y), shade.get(x, y)); });
                return out;
            }
            case K::Erode: case K::Dilate: return grow(*in, p[0] * sx, p[1] * sy, f.kind == K::Dilate);
            case K::Turbulence: {
                const Noise noise(p[3]);
                const Matrix back = space.inverse();
                Picture out(f.crop ? space.map(*f.crop).roundOut().intersect(all) : all);
                each(out, [&](int x, int y, Px& c) {
                    const Point q = back.map(Point{x + 0.5f, y + 0.5f}) + Point{0.5f, 0.5f};   // as browsers have it
                    float v[4];
                    for (int k = 0; k < 4; ++k) v[k] = noise.at(k, q, {p[0], p[1]}, int(p[2]), f.only, {p[4], p[5]});
                    c = {v[0] * v[3], v[1] * v[3], v[2] * v[3], v[3]};
                });
                return out;
            }
            case K::Repeat: {
                const IRect t = space.map(f.from).round();
                Picture out(all);
                if (t.empty()) return out;
                auto wrap = [](int v, int lo, int n) { return lo + (((v - lo) % n) + n) % n; };
                each(out, [&](int x, int y, Px& c) { c = in->get(wrap(x, t.left, t.width()), wrap(y, t.top, t.height())); });
                return out;
            }
            case K::Displace: {
                const auto map = input(f, 1);
                Picture out(all.intersect(in->at.outset(int(std::ceil(std::fabs(p[0]) * 0.5f * std::max(sx, sy))) + 1)));
                each(out, [&](int x, int y, Px& c) {
                    const Px m = map->get(x, y);
                    const float v[4] = {m.a > 0 ? m.r / m.a : 0, m.a > 0 ? m.g / m.a : 0, m.a > 0 ? m.b / m.a : 0, m.a};
                    const Point d = space.mapVector({p[0] * (v[int(p[1]) & 3] - 0.5f), p[0] * (v[int(p[2]) & 3] - 0.5f)});
                    c = in->get(int(std::floor(x + 0.5f + d.x)), int(std::floor(y + 0.5f + d.y)));
                });
                return out;
            }
            case K::Diffuse: case K::Specular: return light(f, *in);
            case K::Convolve: return convolve(f, *in);
            case K::Crop: return *in;
        }
        return *in;
    }
};

} // namespace

Picture runFilter(const Filter& f, const Picture& source, const Matrix& space, const IRect& all, PixelFormat format) {
    return Runner{source, space, all, format}.run(f);
}

} // namespace bro::gfx
