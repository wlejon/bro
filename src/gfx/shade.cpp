#include "gfx/shade.h"

#include <list>
#include <mutex>
#include <numbers>

namespace bro::gfx {

// ---- Blends (CSS Compositing 1) ------------------------------------------------

namespace {

float lum(const float* c) { return 0.3f * c[0] + 0.59f * c[1] + 0.11f * c[2]; }
float sat(const float* c) { return std::max({c[0], c[1], c[2]}) - std::min({c[0], c[1], c[2]}); }

void setSat(const float* c, float s, float* out) {
    const float lo = std::min({c[0], c[1], c[2]}), hi = std::max({c[0], c[1], c[2]});
    for (int k = 0; k < 3; ++k) out[k] = hi > lo ? (c[k] - lo) * s / (hi - lo) : 0;
}

// Of colours multiplied by `a`, brought back within it.
void setLum(const float* c, float l, float a, float* out) {
    const float d = l - lum(c);
    for (int k = 0; k < 3; ++k) out[k] = c[k] + d;
    const float lo = std::min({out[0], out[1], out[2]}), hi = std::max({out[0], out[1], out[2]});
    for (int k = 0; k < 3; ++k) {
        if (lo < 0 && l != lo) out[k] = l + (out[k] - l) * l / (l - lo);
        if (hi > a && hi != l) out[k] = l + (out[k] - l) * (a - l) / (hi - l);
        out[k] = std::max(out[k], 0.0f);
    }
}

float softLight(float s, float d, float sa, float da) {
    const float rest = s * (1 - da) + d * (1 - sa);
    if (!(da > 0)) return rest;
    const float b = d / da, k = 2 * s - sa;   // the backdrop's own colour; how far the source is from middle grey
    const float to = 4 * b <= 1 ? ((16 * b - 12) * b + 4) * b : std::sqrt(b);
    return rest + d * sa + da * k * (k <= 0 ? b * (1 - b) : to - b);
}

float separable(Blend mode, float s, float d, float sa, float da) {
    switch (mode) {
        case Blend::Screen: return s + d - s * d;
        case Blend::Multiply: return s * (1 - da) + d * (1 - sa) + s * d;
        case Blend::Overlay:
            return s * (1 - da) + d * (1 - sa) + (2 * d <= da ? 2 * s * d : sa * da - 2 * (da - d) * (sa - s));
        case Blend::HardLight:
            return s * (1 - da) + d * (1 - sa) + (2 * s <= sa ? 2 * s * d : sa * da - 2 * (da - d) * (sa - s));
        case Blend::Darken: return s + d - std::max(s * da, d * sa);
        case Blend::Lighten: return s + d - std::min(s * da, d * sa);
        case Blend::Difference: return s + d - 2 * std::min(s * da, d * sa);
        case Blend::Exclusion: return s + d - 2 * s * d;
        case Blend::ColorDodge: {
            if (d == 0) return s * (1 - da);
            const float k = sa - s;
            if (k <= 0) return s + d * (1 - sa);
            return sa * std::min(da, d * sa / k) + s * (1 - da) + d * (1 - sa);
        }
        case Blend::ColorBurn:
            if (d >= da) return s * (1 - da) + d;
            if (s <= 0) return d * (1 - sa);
            return sa * std::max(0.0f, da - (da - d) * sa / s) + s * (1 - da) + d * (1 - sa);
        case Blend::SoftLight: return softLight(s, d, sa, da);
        default: return s;
    }
}

} // namespace

Px blend(Blend mode, const Px& s, const Px& d) {
    switch (mode) {
        case Blend::Clear: return {};
        case Blend::Src: return s;
        case Blend::Dst: return d;
        case Blend::SrcOver: return s + d * (1 - s.a);
        case Blend::DstOver: return d + s * (1 - d.a);
        case Blend::SrcIn: return s * d.a;
        case Blend::DstIn: return d * s.a;
        case Blend::SrcOut: return s * (1 - d.a);
        case Blend::DstOut: return d * (1 - s.a);
        case Blend::SrcATop: return s * d.a + d * (1 - s.a);
        case Blend::DstATop: return d * s.a + s * (1 - d.a);
        case Blend::Xor: return s * (1 - d.a) + d * (1 - s.a);
        case Blend::Plus: {
            const Px p = s + d;
            return {std::min(p.r, 1.0f), std::min(p.g, 1.0f), std::min(p.b, 1.0f), std::min(p.a, 1.0f)};
        }
        case Blend::Hue: case Blend::Saturation: case Blend::Color: case Blend::Luminosity: {
            const float S[3] = {s.r, s.g, s.b}, D[3] = {d.r, d.g, d.b};
            const float both = s.a * d.a;
            const float sd[3] = {s.r * d.a, s.g * d.a, s.b * d.a}, ds[3] = {d.r * s.a, d.g * s.a, d.b * s.a};
            float t[3], o[3];
            if (mode == Blend::Hue) {
                setSat(sd, sat(ds), t);
                setLum(t, lum(ds), both, o);
            } else if (mode == Blend::Saturation) {
                setSat(ds, sat(sd), t);
                setLum(t, lum(ds), both, o);
            } else if (mode == Blend::Color) {
                setLum(sd, lum(ds), both, o);
            } else {
                setLum(ds, lum(sd), both, o);
            }
            for (int k = 0; k < 3; ++k) o[k] += S[k] * (1 - d.a) + D[k] * (1 - s.a);
            return {o[0], o[1], o[2], s.a + d.a - both};
        }
        default:
            return {separable(mode, s.r, d.r, s.a, d.a), separable(mode, s.g, d.g, s.a, d.a),
                    separable(mode, s.b, d.b, s.a, d.a), s.a + d.a - s.a * d.a};
    }
}

// ---- Images made smaller ---------------------------------------------------------

namespace {

struct Chain {
    struct Level {
        int width, height;
        std::vector<uint8_t> px;   // multiplied by alpha
    };
    std::vector<Level> levels;   // the first is half the image
};

std::shared_ptr<const Chain> chainOf(const Image& image) {
    static std::mutex mutex;
    static std::list<std::pair<uint64_t, std::shared_ptr<const Chain>>> recent;
    std::lock_guard<std::mutex> lock(mutex);
    for (auto it = recent.begin(); it != recent.end(); ++it) {
        if (it->first != image.id()) continue;
        recent.splice(recent.begin(), recent, it);
        return recent.front().second;
    }
    auto chain = std::make_shared<Chain>();
    Chain::Level base{image.width(), image.height(), {}};
    base.px.assign(image.pixels(), image.pixels() + size_t(base.width) * base.height * 4);
    if (!image.premultiplied()) {
        for (size_t k = 0; k < base.px.size(); k += 4) {
            for (int c = 0; c < 3; ++c) base.px[k + c] = uint8_t((base.px[k + c] * base.px[k + 3] + 127) / 255);
        }
    }
    const Chain::Level* from = &base;
    while (from->width > 1 || from->height > 1) {
        Chain::Level to{std::max(1, from->width / 2), std::max(1, from->height / 2), {}};
        to.px.resize(size_t(to.width) * to.height * 4);
        // Each texel is the mean of what it covers, which is not a whole number
        // of texels where the size was odd.
        const float sx = float(from->width) / to.width, sy = float(from->height) / to.height;
        for (int y = 0; y < to.height; ++y) {
            const float y0 = y * sy, y1 = (y + 1) * sy;
            for (int x = 0; x < to.width; ++x) {
                const float x0 = x * sx, x1 = (x + 1) * sx;
                float sum[4] = {}, total = 0;
                for (int v = int(y0); v < std::min(from->height, int(std::ceil(y1))); ++v) {
                    const float wy = std::min(y1, float(v + 1)) - std::max(y0, float(v));
                    for (int u = int(x0); u < std::min(from->width, int(std::ceil(x1))); ++u) {
                        const float w = wy * (std::min(x1, float(u + 1)) - std::max(x0, float(u)));
                        const uint8_t* q = &from->px[(size_t(v) * from->width + u) * 4];
                        for (int c = 0; c < 4; ++c) sum[c] += w * q[c];
                        total += w;
                    }
                }
                for (int c = 0; c < 4; ++c) to.px[(size_t(y) * to.width + x) * 4 + c] = uint8_t(sum[c] / total + 0.5f);
            }
        }
        chain->levels.push_back(std::move(to));
        from = &chain->levels.back();
    }
    recent.emplace_front(image.id(), chain);
    if (recent.size() > 16) recent.pop_back();
    return chain;
}

} // namespace

// ---- Shaders ---------------------------------------------------------------------

float tiled(Tile tile, float t) {
    switch (tile) {
        case Tile::None: return t < 0 || t > 1 ? -1 : t;
        case Tile::Clamp: return std::clamp(t, 0.0f, 1.0f);
        case Tile::Repeat: return t - std::floor(t);
        case Tile::Mirror: {
            const float u = t - 2 * std::floor(t * 0.5f);
            return u > 1 ? 2 - u : u;
        }
    }
    return t;
}

Shading::Shading(const Fill& fill) : fill_(fill) {
    color_ = premultiplied(fill.color);
    const Shader* s = fill.shader.get();
    if (!s) return;
    flat_ = false;
    if (s->kind != Shader::Kind::Image) {
        for (const GradientStop& stop : s->stops) {
            const Color& c = stop.color;
            stops_.push_back(s->straightMix ? Px{c.r, c.g, c.b, c.a} : premultiplied(c));
        }
        return;
    }
    const Image& image = *s->image;
    if (!image.pixels()) {
        flat_ = true;
        color_ = {};
        return;
    }
    pixels_ = image.pixels();
    width_ = image.width();
    height_ = image.height();
    premultiplied_ = image.premultiplied();
    if (s->sampling.mipmaps && !fill.toShader.perspective()) {
        const Matrix& m = fill.toShader;
        const float step = std::max(std::hypot(m.a, m.b), std::hypot(m.c, m.d));
        const int level = step > 1 ? int(std::lround(std::log2(step) - 0.5f)) : 0;
        if (level > 0) {
            auto chain = chainOf(image);
            if (!chain->levels.empty()) {
                const Chain::Level& l = chain->levels[std::min(size_t(level) - 1, chain->levels.size() - 1)];
                pixels_ = l.px.data();
                kx_ = float(l.width) / width_;
                ky_ = float(l.height) / height_;
                width_ = l.width;
                height_ = l.height;
                premultiplied_ = true;
                hold_ = std::move(chain);
            }
        }
    }
}

Px Shading::texel(int x, int y) const {
    const Shader& s = *fill_.shader;
    auto place = [](Tile tile, int v, int n) {
        switch (tile) {
            case Tile::None: return v < 0 || v >= n ? -1 : v;
            case Tile::Clamp: return std::clamp(v, 0, n - 1);
            case Tile::Repeat: return ((v % n) + n) % n;
            case Tile::Mirror: {
                const int u = ((v % (2 * n)) + 2 * n) % (2 * n);
                return u < n ? u : 2 * n - 1 - u;
            }
        }
        return v;
    };
    if (s.within) {
        const Rect& w = *s.within;
        x = std::clamp(x, int(std::floor(w.left * kx_)), std::max(int(std::floor(w.left * kx_)), int(std::ceil(w.right * kx_)) - 1));
        y = std::clamp(y, int(std::floor(w.top * ky_)), std::max(int(std::floor(w.top * ky_)), int(std::ceil(w.bottom * ky_)) - 1));
    }
    x = place(s.tileX, x, width_);
    y = place(s.tileY, y, height_);
    if (x < 0 || y < 0) return {};
    const uint8_t* q = pixels_ + (size_t(y) * width_ + x) * 4;
    constexpr float k = 1 / 255.0f;
    const Px p{q[0] * k, q[1] * k, q[2] * k, q[3] * k};
    return premultiplied_ ? p : Px{p.r * p.a, p.g * p.a, p.b * p.a, p.a};
}

Px Shading::sample(Point p) const {
    const Shader& s = *fill_.shader;
    p = {p.x * kx_, p.y * ky_};
    if (!(std::fabs(p.x) < 1e8f && std::fabs(p.y) < 1e8f)) return {};
    if (s.sampling.filter == Sampling::Filter::Nearest) return texel(int(std::floor(p.x)), int(std::floor(p.y)));
    const float u = p.x - 0.5f, v = p.y - 0.5f;
    const int x = int(std::floor(u)), y = int(std::floor(v));
    const float fx = u - x, fy = v - y;
    if (s.sampling.filter == Sampling::Filter::Linear) {
        return mix(mix(texel(x, y), texel(x + 1, y), fx), mix(texel(x, y + 1), texel(x + 1, y + 1), fx), fy);
    }
    auto weights = [](float t, float* w) {
        w[0] = (1 + t * (-9 + t * (15 - 7 * t))) / 18;
        w[1] = (16 + t * t * (-36 + 21 * t)) / 18;
        w[2] = (1 + t * (9 + t * (27 - 21 * t))) / 18;
        w[3] = t * t * (-6 + 7 * t) / 18;
    };
    float wx[4], wy[4];
    weights(fx, wx);
    weights(fy, wy);
    Px out;
    for (int j = 0; j < 4; ++j)
        for (int i = 0; i < 4; ++i) out = out + texel(x - 1 + i, y - 1 + j) * (wx[i] * wy[j]);
    out.a = std::clamp(out.a, 0.0f, 1.0f);
    return {std::clamp(out.r, 0.0f, out.a), std::clamp(out.g, 0.0f, out.a), std::clamp(out.b, 0.0f, out.a), out.a};
}

Px Shading::gradient(float t) const {
    const Shader& s = *fill_.shader;
    t = tiled(s.tile, t);
    if (t < 0) return {};
    const auto& g = s.stops;
    size_t k = 0;
    while (k < g.size() && g[k].at <= t) ++k;
    Px c;
    if (k == 0) {
        c = stops_.front();
    } else if (k == g.size()) {
        c = stops_.back();
    } else {
        c = mix(stops_[k - 1], stops_[k], (t - g[k - 1].at) / (g[k].at - g[k - 1].at));
    }
    return s.straightMix ? Px{c.r * c.a, c.g * c.a, c.b * c.a, c.a} : c;
}

Px Shading::at(Point p) const {
    const Shader& s = *fill_.shader;
    switch (s.kind) {
        case Shader::Kind::Image: return sample(p);
        case Shader::Kind::Linear: {
            const Point d = s.p1 - s.p0;
            const float len = dot(d, d);
            return len > 0 ? gradient(dot(p - s.p0, d) / len) : (s.tile == Tile::Clamp ? stops_.back() : Px{});
        }
        case Shader::Kind::Radial: {
            const Point cd = s.p1 - s.p0, pd = p - s.p0;
            const float dr = s.r1 - s.r0;
            if (cd == Point{}) return dr != 0 ? gradient((pd.length() - s.r0) / dr) : Px{};
            const float a = dot(cd, cd) - dr * dr, b = dot(pd, cd) + s.r0 * dr, c = dot(pd, pd) - s.r0 * s.r0;
            if (std::fabs(a) < 1e-6f * dot(cd, cd)) {
                const float t = b != 0 ? c / (2 * b) : -1;
                return b != 0 && s.r0 + t * dr >= 0 ? gradient(t) : Px{};
            }
            const float disc = b * b - a * c;
            if (disc < 0) return {};
            const float root = std::sqrt(disc), t0 = (b + root) / a, t1 = (b - root) / a;
            const float hi = std::max(t0, t1), lo = std::min(t0, t1);
            if (s.r0 + hi * dr >= 0) return gradient(hi);
            if (s.r0 + lo * dr >= 0) return gradient(lo);
            return {};
        }
        case Shader::Kind::Sweep: {
            float t = std::atan2(p.y - s.p0.y, p.x - s.p0.x) * (0.5f / std::numbers::pi_v<float>);
            if (t < 0) t += 1;
            return s.t1 != s.t0 ? gradient((t - s.t0) / (s.t1 - s.t0)) : Px{};
        }
    }
    return {};
}

void Shading::row(int x, int y, int n, Px* out) const {
    if (flat_) {
        std::fill(out, out + n, color_);
        return;
    }
    const Matrix& m = fill_.toShader;
    const float alpha = fill_.color.a;
    for (int k = 0; k < n; ++k) {
        const Px p = at(m.map(Point{x + k + 0.5f, y + 0.5f}));
        out[k] = alpha == 1 ? p : p * alpha;
    }
}

} // namespace bro::gfx
