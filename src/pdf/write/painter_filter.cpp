// Filters that leave vectors as they are: those that only change colours, which
// the paints are given in, and a shadow, which is a picture under what casts it.

#include "pdf/write/painter.h"

#include "gfx/filter.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace bro::pdf::write {

namespace {

// Whether a matrix works on the colour alone, and by how much it thins the rest.
bool ofColour(const std::vector<float>& m, float& alpha) {
    if (m.size() < 20) return false;
    if (m[3] != 0 || m[8] != 0 || m[13] != 0) return false;
    if (m[15] != 0 || m[16] != 0 || m[17] != 0 || m[19] != 0 || m[18] < 0 || m[18] > 1) return false;
    alpha *= m[18];
    return true;
}

// The matrices of a filter, the first to be applied first, and the shadow last
// of all where it ends in one.
bool takeApart(const gfx::Filter* f, Recolour& colours, float& alpha, const gfx::Filter*& shadow) {
    std::vector<const gfx::Filter*> chain;
    for (; f; f = f->in.empty() ? nullptr : f->in[0].get()) {
        if (f->crop || f->in.size() > 1) return false;
        chain.push_back(f);
    }
    for (size_t k = chain.size(); k-- > 0;) {
        const gfx::Filter& one = *chain[k];
        if (one.kind == gfx::Filter::Kind::ColorMatrix) {
            if (!ofColour(one.values, alpha)) return false;
            std::array<float, 20> step{};
            std::copy_n(one.values.begin(), 20, step.begin());
            step[18] = 1;
            colours.steps.push_back(step);
        } else if (one.kind == gfx::Filter::Kind::Shadow && !one.only && k == 0 && alpha == 1) {
            shadow = &one;
        } else {
            return false;
        }
    }
    return true;
}

} // namespace

gfx::Color Recolour::of(gfx::Color c) const {
    for (const std::array<float, 20>& m : steps) {
        const gfx::Color was = c;
        const auto row = [&](size_t k) {
            return std::clamp(m[k] * was.r + m[k + 1] * was.g + m[k + 2] * was.b + m[k + 4], 0.0f, 1.0f);
        };
        c.r = row(0);
        c.g = row(5);
        c.b = row(10);
    }
    return c;
}

bool Painter::keepsVectors(gfx::Layer& layer, const gfx::Rect& bounds) {
    if (filtersAsPictures_ || layer.blend != gfx::Blend::SrcOver || layer.luminance) return false;
    Recolour colours;
    float alpha = 1;
    const gfx::Filter* shadow = nullptr;
    if (!takeApart(layer.filter.get(), colours, alpha, shadow)) return false;
    if (shadow) {
        // What is drawn with the shadow goes over it at once.
        if (shadow_ || layer.alpha < 1) return false;
        const float sigma = std::max(shadow->p[2], shadow->p[3]);
        shadow_ = makeRaster(bounds, sigma > 0 ? blurScale(sigma) : pool_.dpi / 96);
        if (shadow_) {
            shadow_->level = stack_.size();
            shadow_->decoration = true;
            shadow_->canvas->setMatrix(shadow_->base * now_.matrix);
            const auto cast = std::make_shared<gfx::Filter>(*shadow);
            cast->in.clear();
            cast->only = true;
            if (now_.recolour) cast->color = now_.recolour->of(cast->color);
            gfx::Layer inner;
            inner.filter = cast;
            inner.bounds = layer.bounds;
            shadow_->canvas->saveLayer(inner);
        }
    }
    if (!colours.steps.empty()) {
        if (now_.recolour) colours.steps.insert(colours.steps.end(), now_.recolour->steps.begin(), now_.recolour->steps.end());
        now_.recolour = std::make_shared<const Recolour>(std::move(colours));
    }
    layer.alpha *= alpha;
    layer.filter = nullptr;
    return true;
}

gfx::Paint Painter::inked(const gfx::Paint& paint) {
    if (!now_.recolour) return paint;
    // A blend sees the colours as they were.
    if (paint.blend != gfx::Blend::SrcOver) wantedPictures_ = true;
    gfx::Paint out = paint;
    out.color = now_.recolour->of(paint.color);
    if (!paint.shader) return out;
    auto shader = std::make_shared<gfx::Shader>(*paint.shader);
    if (shader->kind == gfx::Shader::Kind::Image) {
        shader->image = inkedImage(shader->image);
    } else {
        // In steps, since a colour that reaches an end stays there.
        std::vector<gfx::GradientStop> stops;
        for (size_t k = 0; k < shader->stops.size(); ++k) {
            const gfx::GradientStop& to = shader->stops[k];
            if (k > 0 && to.at > shader->stops[k - 1].at) {
                const gfx::GradientStop& from = shader->stops[k - 1];
                constexpr int kSteps = 6;
                for (int j = 1; j < kSteps && from.color.a == to.color.a; ++j) {
                    const float t = float(j) / kSteps;
                    const auto mix = [t](float a, float b) { return a + (b - a) * t; };
                    const gfx::Color c{mix(from.color.r, to.color.r), mix(from.color.g, to.color.g),
                                       mix(from.color.b, to.color.b), to.color.a};
                    stops.push_back({mix(from.at, to.at), now_.recolour->of(c)});
                }
            }
            stops.push_back({to.at, now_.recolour->of(to.color)});
        }
        shader->stops = std::move(stops);
    }
    out.shader = std::move(shader);
    return out;
}

gfx::ImageRef Painter::inkedImage(const gfx::ImageRef& image) {
    if (!now_.recolour || !image) return image;
    const auto& steps = now_.recolour->steps;
    std::string how(steps.size() * sizeof(steps[0]), '\0');
    std::memcpy(how.data(), steps.data(), how.size());
    const auto [it, fresh] = pool_.recoloured.try_emplace(std::pair<uint64_t, std::string>(image->id(), how));
    if (!fresh) return it->second;
    const gfx::ImageRef from = pool_.images.readable(image);
    if (!from || !from->pixels()) return it->second = image;
    const size_t count = size_t(from->width()) * size_t(from->height());
    std::vector<uint8_t> px(count * 4);
    if (from->premultiplied()) gfx::unpremultiply(from->pixels(), px.data(), count);
    else std::copy(from->pixels(), from->pixels() + px.size(), px.data());
    for (size_t k = 0; k < count; ++k) {
        uint8_t* p = &px[k * 4];
        const gfx::Color c = now_.recolour->of(gfx::Color::rgba8(p[0], p[1], p[2]));
        p[0] = uint8_t(c.r * 255 + 0.5f);
        p[1] = uint8_t(c.g * 255 + 0.5f);
        p[2] = uint8_t(c.b * 255 + 0.5f);
    }
    return it->second = gfx::Image::copy(px.data(), from->width(), from->height(), size_t(from->width()) * 4, false);
}

} // namespace bro::pdf::write
