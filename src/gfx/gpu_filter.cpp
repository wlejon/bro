// A filter as passes of the GPU's (shaders/filter.bk). What each node makes is
// what filter_run.cpp makes on the CPU.

#include "gfx/gpu_frame.h"

#include "gfx/filter_run.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <map>

namespace bro::gfx {

class GpuFilters {
public:
    GpuFilters(GpuCompiler& on, GpuFrame& frame, const GpuPicture& source, const Matrix& space, const IRect& all)
        : on_(on), frame_(frame), source_(source), space_(space), all_(all) {}

    GpuPicture run(const Filter& f) {
        GpuPicture out = made(f);
        if (!f.crop) return out;
        out.at = out.at.intersect(space_.map(*f.crop).roundOut());
        if (out.at.empty()) out = {};
        return out;
    }

    // Everything made on the way that `kept` is not.
    void giveBack(const Texture* kept) {
        for (TextureRef& t : made_)
            if (t.get() != kept) frame_.give(std::move(t));
    }

private:
    // filter.bk's steps.
    enum class Step : uint32_t { Blur, Matrix, Table, ToLinear, ToSrgb, Arithmetic, Grow, Noise, Repeat, Displace, Light, Convolve };

    const GpuPicture& input(const Filter& f, size_t k) {
        if (k >= f.in.size() || !f.in[k]) return source_;
        const Filter* key = f.in[k].get();
        auto it = done_.find(key);
        if (it == done_.end()) {
            GpuPicture p = run(*key);
            it = done_.emplace(key, std::move(p)).first;
        }
        return it->second;
    }

    // `write` puts the step's own numbers.
    template <typename Fn>
    GpuPicture step(Step what, const IRect& at, const GpuPicture& a, const GpuPicture& b, Fn&& write, bool halves = false) {
        if (at.empty()) return {};
        const bool wide = on_.list_.format.wide;
        const TextureRef to =
            frame_.borrow(wide || halves ? VK_FORMAT_R16G16B16A16_SFLOAT : VK_FORMAT_R8G8B8A8_UNORM, at.width(), at.height());
        if (!to) return {};
        made_.push_back(to);
        GpuQuad q;
        q.hi = uint32_t(at.width()) | uint32_t(at.height()) << 16;
        q.paint = on_.here();
        on_.word(uint32_t(what) | (wide ? 256u : 0u));
        for (const GpuPicture* p : {&a, &b}) {
            on_.word(p->cornerX), on_.word(p->cornerY);
            on_.word(p->at.left), on_.word(p->at.top), on_.word(p->at.right), on_.word(p->at.bottom);
        }
        write();
        GpuPass pass;
        pass.to = to;
        pass.width = at.width();
        pass.height = at.height();
        pass.origin = {float(at.left), float(at.top)};
        pass.clear = true;
        pass.draws.push_back({GpuStage::Filter, GpuMix::Replace, a.texture.get(), b.texture.get(),
                              uint32_t(frame_.quads.size()), 1});
        frame_.quads.push_back(q);
        frame_.passes.push_back(std::move(pass));
        return {to, at.left, at.top, at};
    }

    // What `draw` draws onto a layer of its own.
    template <typename Fn> GpuPicture drawn(const IRect& at, Fn&& draw) {
        on_.open(at);
        draw();
        GpuPicture out = on_.close();
        if (out.texture) made_.push_back(out.texture);
        return out;
    }

    GpuPicture blur(const GpuPicture& in, float dx, float dy, Tile tile) {
        dx = sanitizeBlurSigma(dx);
        dy = sanitizeBlurSigma(dy);
        const int rx = int(std::ceil(3 * dx)), ry = int(std::ceil(3 * dy));
        if ((rx <= 0 && ry <= 0) || !in.texture) return in;
        auto clampI = [](int64_t v) { return int(std::clamp<int64_t>(v, INT32_MIN / 4, INT32_MAX / 4)); };
        const IRect to = tile == Tile::None
            ? IRect{clampI(int64_t(in.at.left) - rx), clampI(int64_t(in.at.top) - ry),
                    clampI(int64_t(in.at.right) + rx), clampI(int64_t(in.at.bottom) + ry)}
            : all_;
        auto one = [&](const GpuPicture& p, const IRect& at, float s, int r, bool down) {
            return step(Step::Blur, at, p, {}, [&] {
                on_.word(down ? 1 : 0), on_.word(r), on_.word(int(tile));
                float total = 1;
                for (int k = 1; k <= r; ++k) total += 2 * std::exp(-0.5f * k * k / (s * s));
                for (int k = 0; k <= r; ++k) on_.word((k ? std::exp(-0.5f * k * k / (s * s)) : 1) / total);
            }, /*halves=*/!down);   // between the two ways, more than 8 bits
        };
        const GpuPicture mid = one(in, {to.left, in.at.top, to.right, in.at.bottom}, dx, rx, false);
        return one(mid, to, dy, ry, true);
    }

    static GpuPicture moved(GpuPicture p, Point d) {
        const int x = int(std::lround(d.x)), y = int(std::lround(d.y));
        p.cornerX += x, p.cornerY += y;
        p.at = {p.at.left + x, p.at.top + y, p.at.right + x, p.at.bottom + y};
        return p;
    }

    GpuPicture matrix(const GpuPicture& in, const float* m, bool everywhere) {
        return step(Step::Matrix, everywhere ? all_.join(in.at) : in.at, in, {}, [&] {
            for (int k = 0; k < 20; ++k) on_.word(m[k]);
        });
    }

    GpuPicture grow(const GpuPicture& in, float rx, float ry, bool dilate) {
        const int x = int(std::lround(rx)), y = int(std::lround(ry));
        if (!in.texture) return in;
        const IRect to = dilate ? IRect{in.at.left - x, in.at.top - y, in.at.right + x, in.at.bottom + y} : in.at;
        auto one = [&](const GpuPicture& p, const IRect& at, int r, bool down) {
            return step(Step::Grow, at, p, {}, [&] { on_.word(down ? 1 : 0), on_.word(r), on_.word(dilate ? 1 : 0); });
        };
        return one(one(in, {to.left, in.at.top, to.right, in.at.bottom}, x, false), to, y, true);
    }

    GpuPicture noise(const Filter& f) {
        const auto& p = f.p;
        const Noise noise(p[3]);
        const IRect at = f.crop ? space_.map(*f.crop).roundOut().intersect(all_) : all_;
        return step(Step::Noise, at, {}, {}, [&] {
            on_.words(space_.inverse());
            Point freq{p[0], p[1]};
            int w = 0, h = 0;
            if (p[4] > 0 && p[5] > 0) {
                freq = {stitched(freq.x, p[4]), stitched(freq.y, p[5])};
                w = int(p[4] * freq.x + 0.5f), h = int(p[5] * freq.y + 0.5f);
            }
            on_.word(freq.x), on_.word(freq.y);
            on_.word(int(p[2])), on_.word(f.only ? 1 : 0);
            on_.word(w), on_.word(h);
            for (int k = 0; k < Noise::kEntries; ++k) on_.word(noise.lattice()[k]);
            for (int k = 0; k < 4 * Noise::kEntries * 2; ++k) on_.word(noise.gradients()[k]);
        });
    }

    GpuPicture light(const Filter& f, const GpuPicture& in) {
        const float scale = std::sqrt(sx_ * sy_);
        auto place = [&](const std::array<float, 3>& v) {
            const Point p = space_.map(Point{v[0], v[1]});
            return std::array<float, 3>{p.x, p.y, v[2] * scale};
        };
        auto unit = [](std::array<float, 3> v) {
            const float n = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
            return n > 0 ? std::array<float, 3>{v[0] / n, v[1] / n, v[2] / n} : v;
        };
        const auto at = f.light.kind == Filter::Light::Kind::Distant ? unit(f.light.at) : place(f.light.at);
        const auto target = place(f.light.target);
        const auto axis = unit({target[0] - at[0], target[1] - at[1], target[2] - at[2]});
        return step(Step::Light, all_.join(in.at), in, {}, [&] {
            on_.word(int(f.light.kind)), on_.word(f.kind == Filter::Kind::Diffuse ? 1 : 0);
            on_.word(f.p[0] * scale), on_.word(f.p[1]), on_.word(f.p[2]);
            for (float v : at) on_.word(v);
            for (float v : axis) on_.word(v);
            on_.word(std::cos(f.light.cone * 0.017453292f)), on_.word(f.light.exponent);
            on_.word(f.color.r), on_.word(f.color.g), on_.word(f.color.b);
        });
    }

    GpuPicture made(const Filter& f) {
        using K = Filter::Kind;
        const GpuPicture in = input(f, 0);
        const auto& p = f.p;
        switch (f.kind) {
            case K::Blur: return blur(in, std::fabs(p[0]) * sx_, std::fabs(p[1]) * sy_, f.tile);
            case K::Offset: return moved(in, space_.mapVector({p[0], p[1]}));
            case K::ColorMatrix: return f.values.size() < 20 ? in : matrix(in, f.values.data(), f.values[19] != 0);
            case K::Table:
                if (f.table.size() < 1024) return in;
                return step(Step::Table, f.table[768] != 0 ? all_.join(in.at) : in.at, in, {},
                            [&] { on_.bytes(f.table.data(), 1024); });
            case K::ToLinear: return step(Step::ToLinear, in.at, in, {}, [] {});
            case K::ToSrgb: return step(Step::ToSrgb, in.at, in, {}, [] {});
            case K::Flood: case K::Paint:
                return drawn(all_, [&] {
                    const bool flat = f.kind == K::Flood;
                    if (!flat && !f.shader) return;
                    const Fill fill = flat ? Fill{f.color, nullptr, {}} : Fill{{0, 0, 0, 1}, f.shader, (space_ * f.shader->local).inverse()};
                    const GpuCompiler::Source s = on_.sourceOf(fill);
                    GpuQuad q;
                    q.paint = s.paint;
                    std::copy(s.color, s.color + 4, q.color);
                    if (GpuCompiler::setRect(q, on_.target(), all_)) on_.push(q, {}, s.texture);
                });
            case K::Merge: {
                IRect at;
                for (size_t k = 0; k < f.in.size(); ++k) at = at.join(input(f, k).at);
                return drawn(at, [&] {
                    for (size_t k = 0; k < f.in.size(); ++k) on_.put(input(f, k), gfx::Blend::SrcOver, at);
                });
            }
            case K::Blend: {
                const GpuPicture top = input(f, 1);
                const IRect at = in.at.join(top.at);
                return drawn(at, [&] {
                    on_.put(in, gfx::Blend::SrcOver, at);
                    on_.put(top, f.blend, at);
                });
            }
            case K::Arithmetic: {
                const GpuPicture top = input(f, 1);
                const IRect at = p[3] != 0 ? all_.join(in.at).join(top.at) : in.at.join(top.at);
                return step(Step::Arithmetic, at, in, top, [&] {
                    for (int k = 0; k < 4; ++k) on_.word(p[size_t(k)]);
                });
            }
            case K::Shadow: {
                const Color& c = f.color;
                const float tint[20] = {0, 0, 0, 0, c.r, 0, 0, 0, 0, c.g, 0, 0, 0, 0, c.b, 0, 0, 0, c.a, 0};
                const GpuPicture shade =
                    moved(blur(matrix(in, tint, false), p[2] * sx_, p[3] * sy_, Tile::None), space_.mapVector({p[0], p[1]}));
                if (f.only) return shade;
                const IRect at = shade.at.join(in.at);
                return drawn(at, [&] {
                    on_.put(shade, gfx::Blend::SrcOver, at);
                    on_.put(in, gfx::Blend::SrcOver, at);
                });
            }
            case K::Erode: case K::Dilate: return grow(in, p[0] * sx_, p[1] * sy_, f.kind == K::Dilate);
            case K::Turbulence: return noise(f);
            case K::Repeat: {
                const IRect t = space_.map(f.from).round();
                if (t.empty() || !in.texture) return {};
                return step(Step::Repeat, all_, in, {}, [&] {
                    on_.word(t.left), on_.word(t.top), on_.word(t.width()), on_.word(t.height());
                });
            }
            case K::Displace: {
                const GpuPicture map = input(f, 1);
                const int reach = int(std::ceil(std::fabs(p[0]) * 0.5f * std::max(sx_, sy_))) + 1;
                return step(Step::Displace, all_.intersect(in.at.outset(reach)), in, map, [&] {
                    for (float v : {space_.a, space_.b, space_.c, space_.d}) on_.word(v * p[0]);
                    on_.word(int(p[1]) & 3), on_.word(int(p[2]) & 3);
                });
            }
            case K::Diffuse: case K::Specular: return light(f, in);
            case K::Convolve: {
                const Convolution v(f, space_);
                if (!v.valid) return in;
                return step(Step::Convolve, f.tile == Tile::None ? v.reach(in.at) : all_, in, {}, [&] {
                    for (int n : {v.wide, v.high, v.atX, v.atY, v.stepX, v.stepY, int(v.tile), v.edge.left, v.edge.top,
                                  v.edge.right, v.edge.bottom, f.only ? 1 : 0})
                        on_.word(n);
                    on_.word(p[4]), on_.word(p[5]);
                    for (size_t k = size_t(v.wide) * size_t(v.high); k-- > 0;) on_.word(f.values[k]);
                });
            }
            case K::Crop: return in;
        }
        return in;
    }

    GpuCompiler& on_;
    GpuFrame& frame_;
    const GpuPicture source_;
    const Matrix& space_;
    const IRect all_;
    const float sx_ = std::hypot(space_.a, space_.b), sy_ = std::hypot(space_.c, space_.d);
    std::map<const Filter*, GpuPicture> done_;
    std::vector<TextureRef> made_;
};

GpuPicture runFilter(GpuCompiler& on, GpuFrame& frame, const Filter& f, const GpuPicture& source, const Matrix& space,
                     const IRect& all) {
    GpuFilters filters(on, frame, source, space, all);
    GpuPicture out = filters.run(f);
    filters.giveBack(out.texture.get());
    return out;
}

} // namespace bro::gfx
