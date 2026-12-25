#include "gfx/blend.h"

#include <limits>
#include <list>
#include <mutex>
#include <numbers>

namespace bro::gfx {

Px blend(Blend mode, const Px& s, const Px& d, bool wide) {
    return wide ? blendIn<true>(mode, s, d) : blendOf(mode, s, d);
}

// ---- Images made smaller ---------------------------------------------------------

namespace {

struct Chain {
    struct Level {
        int width, height;
        std::vector<uint8_t> px;        // multiplied by alpha
        std::vector<uint16_t> halves;   // or these, of a wide one
    };
    std::vector<Level> levels;   // the first is half the image
};

template <typename Texel> std::vector<Texel>& texelsOf(Chain::Level& l) {
    if constexpr (sizeof(Texel) == 1) return l.px;
    else return l.halves;
}
inline float number(uint8_t v) { return v; }
inline float number(uint16_t v) { return fromHalf(v); }
inline void put(uint8_t& to, float v) { to = uint8_t(v + 0.5f); }
inline void put(uint16_t& to, float v) { to = toHalf(v); }

// The levels below `base`.
template <typename Texel> void shrink(Chain::Level& base, std::vector<Chain::Level>& levels) {
    Chain::Level* from = &base;
    while (from->width > 1 || from->height > 1) {
        Chain::Level to{std::max(1, from->width / 2), std::max(1, from->height / 2), {}, {}};
        std::vector<Texel>& px = texelsOf<Texel>(to);
        const std::vector<Texel>& above = texelsOf<Texel>(*from);
        px.resize(size_t(to.width) * to.height * 4);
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
                        const Texel* q = &above[(size_t(v) * from->width + u) * 4];
                        for (int c = 0; c < 4; ++c) sum[c] += w * number(q[c]);
                        total += w;
                    }
                }
                for (int c = 0; c < 4; ++c) put(px[(size_t(y) * to.width + x) * 4 + c], sum[c] / total);
            }
        }
        levels.push_back(std::move(to));
        from = &levels.back();
    }
}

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
    Chain::Level base{image.width(), image.height(), {}, {}};
    const size_t numbers = size_t(base.width) * base.height * 4;
    if (image.halves()) {
        base.halves.assign(image.halves(), image.halves() + numbers);
        shrink<uint16_t>(base, chain->levels);
    } else {
        base.px.assign(image.pixels(), image.pixels() + numbers);
        if (!image.premultiplied()) {
            for (size_t k = 0; k < base.px.size(); k += 4) {
                for (int c = 0; c < 3; ++c) base.px[k + c] = uint8_t((base.px[k + c] * base.px[k + 3] + 127) / 255);
            }
        }
        shrink<uint8_t>(base, chain->levels);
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

Shading::Shading(const Fill& fill, PixelFormat format) : fill_(fill) {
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
    halves_ = image.halves();
    if (!halves_ && !image.pixels()) {
        flat_ = true;
        color_ = {};
        return;
    }
    if (!halves_) pixels_ = image.pixels();
    change_ = {image.format(), format};
    changed_ = change_.needed();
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
                if (halves_) halves_ = l.halves.data();
                else pixels_ = l.px.data();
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

namespace {

// Which of `n` texels stands at v; -1 where there is none.
int place(Tile tile, int v, int n) {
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
}

Px read(const uint8_t* q, bool premultiplied) {
    constexpr float k = 1 / 255.0f;
    const Px p{q[0] * k, q[1] * k, q[2] * k, q[3] * k};
    return premultiplied ? p : Px{p.r * p.a, p.g * p.a, p.b * p.a, p.a};
}
Px read(const uint16_t* q, bool) { return {fromHalf(q[0]), fromHalf(q[1]), fromHalf(q[2]), fromHalf(q[3])}; }

} // namespace

// The first and last texel an image may be read at one way: what `within` leaves.
std::pair<int, int> Shading::ends(bool down) const {
    const Shader& s = *fill_.shader;
    if (!s.within) return {std::numeric_limits<int>::min(), std::numeric_limits<int>::max()};
    const Rect& w = *s.within;
    const float k = down ? ky_ : kx_;
    const int from = int(std::floor((down ? w.top : w.left) * k));
    return {from, std::max(from, int(std::ceil((down ? w.bottom : w.right) * k)) - 1)};
}

Px Shading::texel(int x, int y) const {
    const Shader& s = *fill_.shader;
    if (s.within) {
        const auto [left, right] = ends(false);
        const auto [top, bottom] = ends(true);
        x = std::clamp(x, left, right);
        y = std::clamp(y, top, bottom);
    }
    x = place(s.tileX, x, width_);
    y = place(s.tileY, y, height_);
    if (x < 0 || y < 0) return {};
    const size_t at = (size_t(y) * width_ + x) * 4;
    return halves_ ? read(halves_ + at, true) : read(pixels_ + at, premultiplied_);
}

const uint8_t* Shading::bytes(int x, int y, int n) const {
    if (flat_ || !pixels_ || changed_ || !premultiplied_ || fill_.color.a != 1 || kx_ != 1 || ky_ != 1) return nullptr;
    const Shader& s = *fill_.shader;
    const Matrix& m = fill_.toShader;
    if (!m.isTranslate() || s.sampling.filter == Sampling::Filter::Cubic) return nullptr;
    if (m.e != std::floor(m.e) || m.f != std::floor(m.f) || !(std::fabs(m.e) < 1e6f && std::fabs(m.f) < 1e6f)) return nullptr;
    const auto [left, right] = ends(false);
    const auto [top, bottom] = ends(true);
    const int u = x + int(m.e), v = y + int(m.f);
    if (u < std::max(left, 0) || u + n - 1 > std::min(right, width_ - 1)) return nullptr;
    if (v < std::max(top, 0) || v > std::min(bottom, height_ - 1)) return nullptr;
    return pixels_ + (size_t(v) * width_ + u) * 4;
}

// An image whose rows lie along the drawing's: which two of its rows, and how
// much of each, is the same for all of them, and most of their columns are inside.
template <typename Texel> void Shading::along(const Texel* pixels, int x, int y, int n, Px* out) const {
    const Shader& s = *fill_.shader;
    const Matrix& m = fill_.toShader;
    const bool nearest = s.sampling.filter == Sampling::Filter::Nearest;
    const float half = nearest ? 0 : 0.5f, alpha = fill_.color.a;
    const float v = m.map(Point{x + 0.5f, y + 0.5f}).y * ky_ - half;
    const auto [left, right] = ends(false);
    const auto [top, bottom] = ends(true);
    auto rowAt = [&, top = top, bottom = bottom](int at) -> const Texel* {
        const int k = place(s.tileY, std::clamp(at, top, bottom), height_);
        return k < 0 ? nullptr : pixels + size_t(k) * width_ * 4;
    };
    const int y0 = int(std::floor(v));
    const float fy = nearest ? 0 : v - y0;
    const Texel* const upper = rowAt(y0);
    const Texel* const lower = fy > 0 ? rowAt(y0 + 1) : nullptr;
    const int first = std::max(left, 0), last = std::min(right, width_ - 1);   // read without a rule
    for (int k = 0; k < n; ++k) {
        const float u = m.map(Point{x + k + 0.5f, y + 0.5f}).x * kx_ - half;
        const int x0 = int(std::floor(u));
        const float fx = nearest ? 0 : u - x0;
        int c0 = x0, c1 = x0 + 1;
        if (c0 < first || c1 > last) {
            c0 = place(s.tileX, std::clamp(c0, left, right), width_);
            c1 = place(s.tileX, std::clamp(c1, left, right), width_);
        }
        auto across = [&](const Texel* row) {
            if (!row) return Px{};
            const Px p = c0 < 0 ? Px{} : read(row + size_t(c0) * 4, premultiplied_);
            return fx > 0 ? mix(p, c1 < 0 ? Px{} : read(row + size_t(c1) * 4, premultiplied_), fx) : p;
        };
        const Px p = fy > 0 ? mix(across(upper), across(lower), fy) : across(upper);
        out[k] = alpha == 1 ? p : p * alpha;
    }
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
    if (halves_) return out;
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
    unconverted(x, y, n, out);
    if (changed_)
        for (int k = 0; k < n; ++k) out[k] = converted(change_, out[k]);
}

void Shading::unconverted(int x, int y, int n, Px* out) const {
    const Matrix& m = fill_.toShader;
    const float alpha = fill_.color.a;
    if ((pixels_ || halves_) && m.b == 0 && !m.perspective() && fill_.shader->sampling.filter != Sampling::Filter::Cubic) {
        const Point p = m.map(Point{x + 0.5f, y + 0.5f}), q = m.map(Point{x + n - 0.5f, y + 0.5f});
        if (std::fabs(p.x) < 1e8f && std::fabs(q.x) < 1e8f && std::fabs(p.y) < 1e8f)
            return halves_ ? along(halves_, x, y, n, out) : along(pixels_, x, y, n, out);
    }
    for (int k = 0; k < n; ++k) {
        const Px p = at(m.map(Point{x + k + 0.5f, y + 0.5f}));
        out[k] = alpha == 1 ? p : p * alpha;
    }
}

} // namespace bro::gfx
