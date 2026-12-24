#include "gfx/cpu.h"

#include "gfx/canvas.h"
#include "gfx/filter_run.h"

#include <cstring>

namespace bro::gfx {

namespace {

uint8_t div255(unsigned v) { return uint8_t((v + 128 + ((v + 128) >> 8)) >> 8); }

Px load(const uint8_t* p) {
    constexpr float k = 1 / 255.0f;
    return {p[0] * k, p[1] * k, p[2] * k, p[3] * k};
}
void store(uint8_t* p, const Px& c) {
    auto v = [](float f) { return uint8_t(std::clamp(f, 0.0f, 1.0f) * 255 + 0.5f); };
    p[0] = v(c.r), p[1] = v(c.g), p[2] = v(c.b), p[3] = v(c.a);
}

class Drawer {
public:
    Drawer(const DisplayList& list, const Pixels& to) : list_(list) {
        targets_.push_back({to, {}});
        clips_.resize(list.clips.size());
    }

    void run() {
        for (const Op& op : list_.ops) {
            switch (op.shape) {
                case Op::Shape::BeginLayer: begin(op); break;
                case Op::Shape::EndLayer: end(op); break;
                case Op::Shape::Glyphs: glyphs(op); break;
                default: fill(op, coverage(op)); break;
            }
        }
    }

private:
    struct Target {
        Pixels px;
        std::vector<uint8_t> own;
    };
    const Pixels& to() const { return targets_.back().px; }

    static Coverage pixels(const IRect& r) { return Coverage::rect(Rect::of(r), r); }

    // What the rounded part of a clip leaves, or null when it has none.
    const Coverage* clip(uint32_t k) {
        const Clip& c = list_.clips[k];
        if (!c.rounded) return nullptr;
        if (!clips_[k]) {
            Path p;
            p.addRRect(c.rrect);
            Coverage v = Coverage::fill(p, {}, c.bounds);
            clips_[k] = std::make_unique<Coverage>(c.outside ? v.inverse(c.bounds) : std::move(v));
        }
        return clips_[k].get();
    }

    Coverage coverage(const Op& op) {
        switch (op.shape) {
            case Op::Shape::RRect: case Op::Shape::Ring: {
                Path p;
                p.addRRect(op.outer);
                if (op.shape == Op::Shape::Ring) {
                    p.rule = FillRule::EvenOdd;
                    p.addRRect(op.inner);
                }
                return Coverage::fill(p, {}, op.bounds);
            }
            case Op::Shape::Mask: return (op.path ? op.path->coverage() : *op.coverage).intersect(op.bounds);
            case Op::Shape::Soft: return softCoverage(op.outer, op.blur, op.toShape, op.inverse, op.bounds);
            default: return pixels(op.bounds);
        }
    }

    void fill(const Op& op, Coverage&& c) {
        if (const Coverage* k = clip(op.clip)) c = c.intersect(*k);
        c = c.intersect(to().at);
        if (c.empty()) return;
        const Shading shade(list_.fills[op.fill]);
        line_.resize(size_t(c.bounds().width()));
        for (int y = c.bounds().top; y < c.bounds().bottom; ++y) {
            for (const Coverage::Run& r : c.row(y)) {
                const uint8_t* a = r.at == Coverage::kSolid ? nullptr : c.alpha().data() + r.at;
                span(to().pixel(r.x, y), int(r.len), a, op.blend, shade, r.x, y);
            }
        }
    }

    void span(uint8_t* d, int n, const uint8_t* cover, Blend mode, const Shading& shade, int x, int y) {
        if (shade.flat() && mode == Blend::SrcOver) {
            uint8_t s[4];
            const Px flat = shade.color();
            store(s, flat);
            if (!cover && s[3] == 255) {
                for (int k = 0; k < n; ++k) std::memcpy(d + 4 * k, s, 4);
                return;
            }
            for (int k = 0; k < n; ++k, d += 4) {
                const unsigned c = cover ? cover[k] : 255u;
                const unsigned left = 255u - div255(s[3] * c);
                for (int j = 0; j < 4; ++j) d[j] = uint8_t(std::min(255u, unsigned(div255(s[j] * c)) + div255(d[j] * left)));
            }
            return;
        }
        shade.row(x, y, n, line_.data());
        for (int k = 0; k < n; ++k, d += 4) put(d, line_[size_t(k)], cover ? cover[k] / 255.0f : 1.0f, mode);
    }

    static void put(uint8_t* d, const Px& s, float cover, Blend mode) {
        const Px under = load(d);
        const Px mixed = blend(mode, s, under);
        store(d, cover >= 1 ? mixed : mix(under, mixed, cover));
    }

    void glyphs(const Op& op) {
        for (uint32_t k = op.first; k < op.first + op.count; ++k) {
            const DisplayList::Glyph& g = list_.glyphs[k];
            const IRect b{g.mask->bounds.left + g.x, g.mask->bounds.top + g.y, g.mask->bounds.right + g.x,
                          g.mask->bounds.bottom + g.y};
            const size_t w = size_t(b.width());
            if (!g.mask->color) {
                fill(op, Coverage::mask(g.mask->pixels.data(), w, b, op.bounds));
                continue;
            }
            Coverage c = pixels(b.intersect(op.bounds).intersect(to().at));
            if (const Coverage* cut = clip(op.clip)) c = c.intersect(*cut);
            const float alpha = list_.fills[op.fill].color.a;
            eachPixel(c, [&](int x, int y, float cover) {
                put(to().pixel(x, y), load(&g.mask->pixels[(size_t(y - b.top) * w + size_t(x - b.left)) * 4]) * alpha, cover,
                    op.blend);
            });
        }
    }

    template <typename Fn> static void eachPixel(const Coverage& c, Fn&& fn) {
        if (c.empty()) return;
        for (int y = c.bounds().top; y < c.bounds().bottom; ++y) {
            for (const Coverage::Run& r : c.row(y)) {
                for (int k = 0; k < int(r.len); ++k) {
                    fn(r.x + k, y, r.at == Coverage::kSolid ? 1.0f : c.alpha()[r.at + size_t(k)] / 255.0f);
                }
            }
        }
    }

    static Picture pictureOf(const Pixels& px, const IRect& r) {
        Picture out(r.intersect(px.at));
        for (int y = out.at.top; y < out.at.bottom; ++y)
            for (int x = out.at.left; x < out.at.right; ++x) out.row(y)[x - out.at.left] = load(px.pixel(x, y));
        return out;
    }

    void begin(const Op& op) {
        Target t;
        t.own.resize(size_t(op.bounds.width()) * size_t(op.bounds.height()) * 4);
        t.px = {t.own.data(), size_t(op.bounds.width()) * 4, op.bounds};
        if (op.filter && !op.bounds.empty()) {
            // All it can see of what lies under the layer.
            const Matrix back = op.space.inverse();
            const IRect seen = op.space.map(op.filter->needs(back.map(Rect::of(op.bounds)), 1 / std::max(op.space.meanScale(), 1e-3f)))
                                   .roundOut();
            const Picture made = runFilter(*op.filter, pictureOf(to(), seen), op.space, op.bounds);
            for (int y = op.bounds.top; y < op.bounds.bottom; ++y)
                for (int x = op.bounds.left; x < op.bounds.right; ++x) store(t.px.pixel(x, y), made.get(x, y));
        }
        targets_.push_back(std::move(t));
    }

    void end(const Op& op) {
        const Target layer = std::move(targets_.back());
        targets_.pop_back();
        Coverage c = op.coverage ? op.coverage->intersect(op.bounds) : pixels(op.bounds);
        if (const Coverage* k = clip(op.clip)) c = c.intersect(*k);
        c = c.intersect(to().at);
        if (c.empty()) return;
        Picture made = pictureOf(layer.px, layer.px.at);
        const Matrix back = op.place.inverse();
        if (op.filter) made = runFilter(*op.filter, made, op.space, back.map(Rect::of(op.bounds)).roundOut());
        const bool straight = op.place.isIdentity();
        eachPixel(c, [&](int x, int y, float cover) {
            Px s;
            if (straight) {
                s = made.get(x, y);
            } else {
                const Point p = back.map(Point{x + 0.5f, y + 0.5f}) - Point{0.5f, 0.5f};
                const int u = int(std::floor(p.x)), v = int(std::floor(p.y));
                s = mix(mix(made.get(u, v), made.get(u + 1, v), p.x - u), mix(made.get(u, v + 1), made.get(u + 1, v + 1), p.x - u),
                        p.y - v);
            }
            s = s * op.alpha;
            if (op.luminance) s = {0, 0, 0, 0.2126f * s.r + 0.7152f * s.g + 0.0722f * s.b};
            put(to().pixel(x, y), s, cover, op.blend);
        });
    }

    const DisplayList& list_;
    std::vector<Target> targets_;
    std::vector<std::unique_ptr<Coverage>> clips_;
    std::vector<Px> line_;
};

} // namespace

void draw(const DisplayList& list, const Pixels& to) {
    if (!to.rgba || to.at.empty()) return;
    settle(list);
    Drawer(list, to).run();
}

} // namespace bro::gfx
