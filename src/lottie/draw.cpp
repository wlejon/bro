// Layers onto a canvas: their places, times, masks, mattes and effects.

#include "lottie/model.h"

#include <algorithm>
#include <cmath>

namespace bro::lottie {

namespace {

using gfx::Blend;
using gfx::Filter;
using gfx::FilterRef;

constexpr Color kWhite{1, 1, 1, 1};
/// Of a blur or a feather, whose size After Effects gives in pixels.
constexpr float kSizeToDeviation = 0.3f;

FilterRef matrixFilter(FilterRef in, std::vector<float> rows) {
    auto f = std::make_shared<Filter>();
    f->kind = Filter::Kind::ColorMatrix;
    f->values = std::move(rows);
    if (in) f->in = {std::move(in)};
    return f;
}

/// What the layer's effects come to, one after another; null for none.
FilterRef effectsAt(const Layer& l, float frame) {
    constexpr float kR = 0.299f, kG = 0.587f, kB = 0.114f;
    FilterRef out;
    for (const Effect& e : l.effects) {
        const auto value = [&](size_t n, float otherwise) { return n < e.values.size() ? e.values[n].one(frame, otherwise) : otherwise; };
        const auto colour = [&](size_t n) { return n < e.values.size() ? e.values[n].color(frame) : Color{}; };
        switch (e.kind) {
            case Effect::Kind::Blur: {
                const float sigma = std::max(0.0f, value(0, 0)) * kSizeToDeviation;
                const int way = static_cast<int>(value(1, 1));
                if (!(sigma > 0)) break;
                auto f = std::make_shared<Filter>();
                f->kind = Filter::Kind::Blur;
                f->p[0] = way == 3 ? 0 : sigma;
                f->p[1] = way == 2 ? 0 : sigma;
                f->tile = value(2, 0) != 0 ? gfx::Tile::Clamp : gfx::Tile::None;
                if (out) f->in = {out};
                out = f;
                break;
            }
            case Effect::Kind::Shadow: {
                auto f = std::make_shared<Filter>();
                f->kind = Filter::Kind::Shadow;
                f->color = colour(0);
                f->color.a = std::clamp(value(1, 127.5f) / 255, 0.0f, 1.0f);
                const float angle = (value(2, 135) - 90) * 0.017453292519943295f, far = value(3, 5);
                f->p[0] = far * std::cos(angle);
                f->p[1] = far * std::sin(angle);
                f->p[2] = f->p[3] = std::max(0.0f, value(4, 0)) / 4;
                f->only = value(5, 0) != 0;
                if (out) f->in = {out};
                out = f;
                break;
            }
            case Effect::Kind::Tint: {
                const Color black = colour(0), white = colour(1);
                const float k = std::clamp(value(2, 100) / 100, 0.0f, 1.0f), rest = 1 - k;
                const auto row = [&](int c, float b, float w) {
                    const float d = (w - b) * k;
                    return std::array<float, 5>{d * kR + (c == 0 ? rest : 0), d * kG + (c == 1 ? rest : 0), d * kB + (c == 2 ? rest : 0), 0, b * k};
                };
                std::vector<float> m;
                for (const auto& r : {row(0, black.r, white.r), row(1, black.g, white.g), row(2, black.b, white.b)}) m.insert(m.end(), r.begin(), r.end());
                m.insert(m.end(), {0, 0, 0, 1, 0});
                out = matrixFilter(std::move(out), std::move(m));
                break;
            }
            case Effect::Kind::Fill: {
                const Color c = colour(2);
                const float a = std::clamp(value(6, 1), 0.0f, 1.0f);
                out = matrixFilter(std::move(out), {0, 0, 0, 0, c.r, 0, 0, 0, 0, c.g, 0, 0, 0, 0, c.b, 0, 0, 0, a, 0});
                break;
            }
            case Effect::Kind::Tritone: {
                const Color high = colour(0), middle = colour(1), low = colour(2);
                out = matrixFilter(std::move(out), {kR, kG, kB, 0, 0, kR, kG, kB, 0, 0, kR, kG, kB, 0, 0, 0, 0, 0, 1, 0});
                auto f = std::make_shared<Filter>();
                f->kind = Filter::Kind::Table;
                f->table.resize(1024);
                const auto put = [&](size_t channel, float lo, float mid, float hi) {
                    for (size_t i = 0; i < 256; ++i) {
                        const float t = static_cast<float>(i) / 127.5f;
                        const float v = t < 1 ? lo + (mid - lo) * t : mid + (hi - mid) * (t - 1);
                        f->table[channel * 256 + i] = static_cast<uint8_t>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255));
                    }
                };
                put(0, low.r, middle.r, high.r);
                put(1, low.g, middle.g, high.g);
                put(2, low.b, middle.b, high.b);
                for (size_t i = 0; i < 256; ++i) f->table[768 + i] = static_cast<uint8_t>(i);
                f->in = {out};
                out = f;
                break;
            }
        }
    }
    return out;
}

gfx::Layer layerOf(Blend blend, float alpha = 1) {
    gfx::Layer l;
    l.alpha = alpha;
    l.blend = blend;
    return l;
}

/// One mask's coverage, on what is there by `blend`. `feather`: how wide its
/// edge is, across and down.
void drawMask(gfx::Canvas& c, const gfx::Path& path, const Mask& m, float alpha, float grow, Point feather, Blend blend) {
    gfx::Paint p;
    p.color = kWhite;
    const bool soft = feather.x > 0 || feather.y > 0;
    const bool plain = !m.inverted && grow == 0 && !soft && blend != Blend::DstIn;
    if (plain) {
        p.color.a = alpha;
        p.blend = blend;
        c.drawPath(path, p);
        return;
    }
    c.saveLayer(layerOf(blend, alpha));
    if (soft) {
        auto f = std::make_shared<Filter>();
        f->kind = Filter::Kind::Blur;
        f->p[0] = std::max(0.0f, feather.x) * kSizeToDeviation;
        f->p[1] = std::max(0.0f, feather.y) * kSizeToDeviation;
        gfx::Layer l = layerOf(Blend::SrcOver);
        l.filter = std::move(f);
        c.saveLayer(l);
    }
    c.drawPath(path, p);
    if (grow != 0) {
        gfx::Paint edge = p;
        edge.stroke.emplace();
        edge.stroke->width = std::fabs(grow) * 2;
        edge.stroke->join = gfx::Stroke::Join::Round;
        if (grow < 0) edge.blend = Blend::DstOut;
        c.drawPath(path, edge);
    }
    if (soft) c.restore();
    if (m.inverted) {
        c.saveLayer(layerOf(Blend::SrcOut));
        c.drawAll(p);
        c.restore();
    }
    c.restore();
}

class Drawer {
public:
    Drawer(gfx::Canvas& c, const Animation& a) : c_(c), a_(a) {}

    void comp(size_t which, float frame, int depth) {
        if (depth > 32) return;
        const std::vector<Layer>& layers = a_.comps[which].layers;
        for (size_t i = layers.size(); i-- > 0;) {
            const Layer& l = layers[i];
            if (l.matteSource || !shows(l, frame)) continue;
            c_.save();
            matted(layers, l, frame, depth);
            c_.restore();
        }
    }

private:
    gfx::Canvas& c_;
    const Animation& a_;
    int left_ = 20000;   // layers a frame may have: a file can nest them without end

    static bool lasts(const Layer& l, float frame) { return frame >= l.in && frame < l.out; }
    static bool shows(const Layer& l, float frame) { return !l.hidden && lasts(l, frame); }

    static Matrix placeOf(const std::vector<Layer>& layers, const Layer& l, float frame) {
        Matrix m = l.transform.at(frame, l.orient);
        for (int p = l.parentAt; p >= 0; p = layers[static_cast<size_t>(p)].parentAt) {
            const Layer& up = layers[static_cast<size_t>(p)];
            m = up.transform.at(frame, up.orient) * m;
        }
        return m;
    }

    void matted(const std::vector<Layer>& layers, const Layer& l, float frame, int depth) {
        if (l.matte == Layer::Matte::None) {
            place(layers, l, frame, depth, l.blend);
            return;
        }
        const Layer& by = layers[static_cast<size_t>(l.matteAt)];
        const bool inverted = l.matte == Layer::Matte::AlphaInverted || l.matte == Layer::Matte::LumaInverted;
        // A matte that does not show at this time lets nothing through.
        if (!lasts(by, frame) && !inverted) return;
        c_.saveLayer(layerOf(l.blend));
        place(layers, l, frame, depth, Blend::SrcOver);
        if (lasts(by, frame)) {
            gfx::Layer m = layerOf(inverted ? Blend::DstOut : Blend::DstIn);
            m.luminance = l.matte == Layer::Matte::Luma || l.matte == Layer::Matte::LumaInverted;
            c_.saveLayer(m);
            // A matte may have one of its own.
            if (by.matte != Layer::Matte::None && &layers[static_cast<size_t>(by.matteAt)] != &l && depth < 32) matted(layers, by, frame, depth + 1);
            else place(layers, by, frame, depth, Blend::SrcOver);
            c_.restore();
        }
        c_.restore();
    }

    void place(const std::vector<Layer>& layers, const Layer& l, float frame, int depth, Blend blend) {
        if (l.kind == Layer::Kind::Null || --left_ < 0) return;
        const float alpha = l.transform.alpha(frame);
        if (!(alpha > 0)) return;
        const int count = c_.save();
        c_.concat(placeOf(layers, l, frame));
        const FilterRef filter = effectsAt(l, frame);
        // A group of its own where what it is made of would show through itself.
        const bool several = l.kind == Layer::Kind::Comp || l.kind == Layer::Kind::Shapes || l.kind == Layer::Kind::Text;
        const bool grouped = filter || blend != Blend::SrcOver || (alpha < 1 && several && !single(l));
        if (grouped) {
            gfx::Layer g = layerOf(blend, alpha);
            g.filter = filter;
            c_.saveLayer(g);
        }
        const bool masked = beginMasks(l, frame);
        content(l, frame, depth, grouped ? 1 : alpha);
        if (masked) endMasks(l, frame);
        c_.restoreToCount(count);
    }

    /// Whether the layer is one shape with one paint.
    static bool single(const Layer& l) { return l.kind == Layer::Kind::Shapes && l.still && l.still->paints.size() <= 1; }

    static float maskAlpha(const Mask& m, float frame) { return std::clamp(m.opacity.one(frame, 100) / 100, 0.0f, 1.0f); }

    /// Masks that are plain shapes clip; others are laid over the layer once it
    /// is drawn, which is when this answers true.
    bool beginMasks(const Layer& l, float frame) {
        size_t used = 0;
        bool plain = true;
        const Mask* one = nullptr;
        for (const Mask& m : l.masks) {
            if (m.mode == Mask::Mode::None) continue;
            ++used;
            one = &m;
            const Point feather = m.feather.point(frame);
            plain = plain && m.expansion.one(frame) == 0 && maskAlpha(m, frame) >= 1 && !(feather.x > 0 || feather.y > 0);
        }
        if (!used) return false;
        if (used == 1 && plain && one->mode != Mask::Mode::Difference) {
            gfx::Path p;
            append(p, one->path.at(frame), {});
            c_.clipPath(p, (one->mode == Mask::Mode::Subtract) != one->inverted);
            return false;
        }
        c_.saveLayer(1.0f);
        return true;
    }

    void endMasks(const Layer& l, float frame) {
        c_.saveLayer(layerOf(Blend::DstIn));
        bool first = true;
        for (const Mask& m : l.masks) {
            if (m.mode == Mask::Mode::None) continue;
            gfx::Path p;
            append(p, m.path.at(frame), {});
            Blend how = Blend::SrcOver;
            switch (m.mode) {
                case Mask::Mode::Subtract: how = Blend::DstOut; break;
                case Mask::Mode::Intersect: case Mask::Mode::Darken: how = Blend::DstIn; break;
                case Mask::Mode::Difference: how = Blend::Xor; break;
                default: break;
            }
            if (first && how != Blend::SrcOver && how != Blend::Xor) {
                gfx::Paint all;
                all.color = kWhite;
                c_.drawAll(all);
            }
            first = false;
            drawMask(c_, p, m, maskAlpha(m, frame), m.expansion.one(frame), m.feather.point(frame), how);
        }
        c_.restore();
    }

    void content(const Layer& l, float frame, int depth, float alpha) {
        gfx::Paint p;
        switch (l.kind) {
            case Layer::Kind::Null: break;
            case Layer::Kind::Solid:
                p.color = l.color;
                p.color.a = alpha;
                c_.drawRect({0, 0, l.width, l.height}, p);
                break;
            case Layer::Kind::Image: {
                if (l.ref < 0) break;
                const Picture& pic = a_.images[static_cast<size_t>(l.ref)];
                if (!pic.image) break;
                const float w = static_cast<float>(pic.image->width()), h = static_cast<float>(pic.image->height());
                p.color.a = alpha;
                c_.drawImage(pic.image, {0, 0, w, h}, {0, 0, pic.width > 0 ? pic.width : w, pic.height > 0 ? pic.height : h},
                             {gfx::Sampling::Filter::Linear, true}, p);
                break;
            }
            case Layer::Kind::Shapes:
                if (l.still) drawShapes(c_, *l.still, frame, alpha);
                else drawShapes(c_, shapesAt(l.items, frame), frame, alpha);
                break;
            case Layer::Kind::Text: drawText(c_, a_, l, frame, alpha); break;
            case Layer::Kind::Comp: {
                if (l.ref < 0) break;
                float inside = (frame - l.start) / l.stretch;
                if (l.remap.present()) {
                    inside = l.remap.one(frame) * a_.rate;
                    // Its last frame is held rather than the one after it.
                    float last = 0;
                    for (const Layer& k : a_.comps[static_cast<size_t>(l.ref)].layers) last = std::max(last, k.out);
                    if (inside >= last) inside = last - 0.001f;
                }
                if (l.width > 0 && l.height > 0) c_.clipRect({0, 0, l.width, l.height});
                comp(static_cast<size_t>(l.ref), inside, depth + 1);
                break;
            }
        }
    }
};

}  // namespace

void settle(Animation& a) {
    for (Comp& comp : a.comps)
        for (Layer& l : comp.layers) {
            l.still = nullptr;
            if (l.kind == Layer::Kind::Shapes && !moves(l.items)) l.still = std::make_shared<const Drawn>(shapesAt(l.items, 0));
        }
}

void draw(gfx::Canvas& c, const Animation& a, float frame) {
    if (a.comps.empty()) return;
    c.save();
    c.clipRect({0, 0, a.width, a.height});
    Drawer(c, a).comp(0, frame, 0);
    c.restore();
}

}  // namespace bro::lottie
