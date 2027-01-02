#include "render/filter_chain.h"

#include "gfx/color_space.h"
#include "render/paint_helpers.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace bro::render {

namespace {

using Kind = gfx::Filter::Kind;

// A filter to be filled in further, then shared.
struct Node : std::shared_ptr<gfx::Filter> {
    Node(Kind kind, std::vector<gfx::FilterRef> in) : std::shared_ptr<gfx::Filter>(std::make_shared<gfx::Filter>()) {
        get()->kind = kind;
        get()->in = std::move(in);
    }
};

Node colorMatrix(const float (&m)[20], gfx::FilterRef in) {
    Node n(Kind::ColorMatrix, {std::move(in)});
    n->values.assign(m, m + 20);
    return n;
}

Node shadow(float dx, float dy, float sx, float sy, bromath::Color c, gfx::FilterRef in) {
    Node n(Kind::Shadow, {std::move(in)});
    n->p = {dx, dy, sx, sy};
    n->color = toGfxColor(c);
    return n;
}

// The colour of `n` as one of the space `n` works in.
void colorInSpace(Node& n, bool linear) {
    if (!linear) return;
    gfx::Color& c = n->color;
    c = {gfx::decoded(c.r), gfx::decoded(c.g), gfx::decoded(c.b), c.a};
    n->linear = true;
}

} // namespace

gfx::FilterRef cssFilter(std::span<const CssFilterParams> filters, gfx::FilterRef in) {
    gfx::FilterRef out = std::move(in);
    for (const CssFilterParams& f : filters) {
        const float v = f.a;
        switch (f.kind) {
            case CssFilterParams::Blur: {
                // blur()'s length is the Gaussian's deviation (Filter Effects), and
                // drop-shadow()'s, unlike box-shadow's, which is two of them.
                const float sigma = gfx::sanitizeBlurSigma(v);
                Node n(Kind::Blur, {std::move(out)});
                n->p = {sigma, sigma};
                out = n;
                break;
            }
            case CssFilterParams::Brightness:
                out = colorMatrix({v, 0, 0, 0, 0, 0, v, 0, 0, 0, 0, 0, v, 0, 0, 0, 0, 0, 1, 0}, std::move(out));
                break;
            case CssFilterParams::Contrast: {
                const float t = 0.5f * (1.0f - v);
                out = colorMatrix({v, 0, 0, 0, t, 0, v, 0, 0, t, 0, 0, v, 0, t, 0, 0, 0, 1, 0}, std::move(out));
                break;
            }
            case CssFilterParams::Grayscale: {
                float m[20];
                SaturateMatrix(1.0f - std::clamp(v, 0.0f, 1.0f), m);
                out = colorMatrix(m, std::move(out));
                break;
            }
            case CssFilterParams::Sepia: {
                const float k = 1.0f - std::clamp(v, 0.0f, 1.0f);
                out = colorMatrix({0.393f + 0.607f * k, 0.769f - 0.769f * k, 0.189f - 0.189f * k, 0, 0,
                                   0.349f - 0.349f * k, 0.686f + 0.314f * k, 0.168f - 0.168f * k, 0, 0,
                                   0.272f - 0.272f * k, 0.534f - 0.534f * k, 0.131f + 0.869f * k, 0, 0,
                                   0, 0, 0, 1, 0},
                                  std::move(out));
                break;
            }
            case CssFilterParams::Saturate: {
                float m[20];
                SaturateMatrix(v, m);
                out = colorMatrix(m, std::move(out));
                break;
            }
            case CssFilterParams::HueRotate: {
                float m[20];
                HueRotateMatrix(v, m);
                out = colorMatrix(m, std::move(out));
                break;
            }
            case CssFilterParams::Invert: {
                const float t = std::clamp(v, 0.0f, 1.0f), k = 1.0f - 2.0f * t;
                out = colorMatrix({k, 0, 0, 0, t, 0, k, 0, 0, t, 0, 0, k, 0, t, 0, 0, 0, 1, 0}, std::move(out));
                break;
            }
            case CssFilterParams::Opacity:
                out = colorMatrix({1, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, v, 0}, std::move(out));
                break;
            case CssFilterParams::DropShadow: {
                const float sigma = gfx::sanitizeBlurSigma(f.blur);
                out = shadow(f.dx, f.dy, sigma, sigma, f.shadowColor, std::move(out));
                break;
            }
        }
    }
    return out;
}

gfx::Blend toGfxBlend(BlendMode mode) {
    switch (mode) {
        case BlendMode::Multiply: return gfx::Blend::Multiply;
        case BlendMode::Screen: return gfx::Blend::Screen;
        case BlendMode::Overlay: return gfx::Blend::Overlay;
        case BlendMode::Darken: return gfx::Blend::Darken;
        case BlendMode::Lighten: return gfx::Blend::Lighten;
        case BlendMode::ColorDodge: return gfx::Blend::ColorDodge;
        case BlendMode::ColorBurn: return gfx::Blend::ColorBurn;
        case BlendMode::HardLight: return gfx::Blend::HardLight;
        case BlendMode::SoftLight: return gfx::Blend::SoftLight;
        case BlendMode::Difference: return gfx::Blend::Difference;
        case BlendMode::Exclusion: return gfx::Blend::Exclusion;
        case BlendMode::Hue: return gfx::Blend::Hue;
        case BlendMode::Saturation: return gfx::Blend::Saturation;
        case BlendMode::Color: return gfx::Blend::Color;
        case BlendMode::Luminosity: return gfx::Blend::Luminosity;
        case BlendMode::PlusLighter: return gfx::Blend::Plus;
        default: return gfx::Blend::SrcOver;
    }
}

void SaturateMatrix(float v, float m[20]) {
    const float r[20] = {
        0.2126f + 0.7874f * v, 0.7152f - 0.7152f * v, 0.0722f - 0.0722f * v, 0, 0,
        0.2126f - 0.2126f * v, 0.7152f + 0.2848f * v, 0.0722f - 0.0722f * v, 0, 0,
        0.2126f - 0.2126f * v, 0.7152f - 0.7152f * v, 0.0722f + 0.9278f * v, 0, 0,
        0, 0, 0, 1, 0
    };
    std::copy(r, r + 20, m);
}

void HueRotateMatrix(float degrees, float m[20]) {
    const float rad = degrees * 3.14159265f / 180.0f;
    const float cosA = std::cos(rad), sinA = std::sin(rad);
    const float r[20] = {
        0.213f + cosA * 0.787f - sinA * 0.213f,
        0.715f - cosA * 0.715f - sinA * 0.715f,
        0.072f - cosA * 0.072f + sinA * 0.928f, 0, 0,
        0.213f - cosA * 0.213f + sinA * 0.143f,
        0.715f + cosA * 0.285f + sinA * 0.140f,
        0.072f - cosA * 0.072f - sinA * 0.283f, 0, 0,
        0.213f - cosA * 0.213f - sinA * 0.787f,
        0.715f - cosA * 0.715f + sinA * 0.715f,
        0.072f + cosA * 0.928f + sinA * 0.072f, 0, 0,
        0, 0, 0, 1, 0
    };
    std::copy(r, r + 20, m);
}

void LuminanceToAlphaMatrix(float m[20]) {
    const float r[20] = {
        0, 0, 0, 0, 0,
        0, 0, 0, 0, 0,
        0, 0, 0, 0, 0,
        0.2125f, 0.7154f, 0.0721f, 0, 0
    };
    std::copy(r, r + 20, m);
}

namespace {

using SvgKind = SvgFilterPrimitive::Kind;

// What a primitive comes to (null: the source graphic), and whether its
// colours are linear.
struct SvgNode {
    gfx::FilterRef filter;
    bool linear = false;
    gfx::Rect sub;
};

// A 256-entry transfer table for one channel from its encoded function:
// type (0 identity, 1 table, 2 discrete, 3 linear, 4 gamma), count, values.
// Returns the number of floats consumed.
size_t transferTable(std::span<const float> d, size_t at, uint8_t out[256], bool& identity) {
    identity = true;
    if (at + 2 > d.size()) { for (int i = 0; i < 256; ++i) out[i] = static_cast<uint8_t>(i); return 0; }
    const int type = static_cast<int>(d[at]);
    const size_t n = static_cast<size_t>(d[at + 1]);
    const size_t used = 2 + n;
    std::span<const float> v = d.subspan(at + 2, std::min(n, d.size() - at - 2));
    for (int i = 0; i < 256; ++i) {
        const float c = i / 255.0f;
        float r = c;
        if (type == 1 && v.size() >= 1) {
            if (v.size() == 1) r = v[0];
            else {
                const float pos = c * static_cast<float>(v.size() - 1);
                const size_t k = std::min(static_cast<size_t>(pos), v.size() - 2);
                r = v[k] + (pos - static_cast<float>(k)) * (v[k + 1] - v[k]);
            }
        } else if (type == 2 && !v.empty()) {
            const size_t k = std::min(static_cast<size_t>(c * static_cast<float>(v.size())), v.size() - 1);
            r = v[k];
        } else if (type == 3 && v.size() >= 2) {
            r = v[0] * c + v[1];
        } else if (type == 4 && v.size() >= 3) {
            r = v[0] * std::pow(c, v[1]) + v[2];
        }
        out[i] = static_cast<uint8_t>(std::lround(std::clamp(r, 0.0f, 1.0f) * 255.0f));
    }
    identity = type == 0 || (type == 1 && v.empty()) || (type == 2 && v.empty());
    return used;
}

// `n` in the space wanted.
gfx::FilterRef inSpace(const SvgNode& n, bool linear) {
    if (n.linear == linear) return n.filter;
    return Node(linear ? Kind::ToLinear : Kind::ToSrgb, {n.filter});
}

gfx::Filter::Light lightOf(const SvgFilterPrimitive& p) {
    using Light = gfx::Filter::Light;
    const float* L = p.light;
    Light out;
    if (p.lightKind == 0) {
        const float az = L[0] * 3.14159265f / 180.0f, el = L[1] * 3.14159265f / 180.0f;
        out.kind = Light::Kind::Distant;
        out.at = {std::cos(az) * std::cos(el), std::sin(az) * std::cos(el), std::sin(el)};
    } else {
        out.kind = p.lightKind == 1 ? Light::Kind::Point : Light::Kind::Spot;
        out.at = {L[0], L[1], L[2]};
        out.target = {L[3], L[4], L[5]};
        out.exponent = L[6];
        out.cone = L[7] != 0 ? std::min(std::fabs(L[7]), 90.0f) : 90.0f;
    }
    return out;
}

// feImage's pixels, two bytes to a float (layout/svg_filter.cpp).
gfx::ImageRef imageOf(std::span<const float> v, int w, int h) {
    if (w <= 0 || h <= 0 || v.size() < size_t(w) * size_t(h) * 2) return nullptr;
    std::vector<uint8_t> rgba(size_t(w) * size_t(h) * 4);
    for (size_t k = 0; k < rgba.size() / 2; ++k) {
        const auto pair = static_cast<uint16_t>(v[k]);
        rgba[k * 2] = uint8_t(pair & 0xFFu);
        rgba[k * 2 + 1] = uint8_t(pair >> 8);
    }
    return gfx::Image::copy(rgba.data(), w, h, size_t(w) * 4, false);
}

} // namespace

gfx::FilterRef svgFilter(std::span<const SvgFilterPrimitive> prims, std::span<const float> data,
                         const gfx::Rect& region, gfx::FilterRef source) {
    // SourceAlpha has no colour, so it is in every space.
    const gfx::FilterRef sourceAlpha = colorMatrix({0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0}, source);
    std::vector<SvgNode> nodes;
    nodes.reserve(prims.size());
    auto input = [&](int16_t idx, bool linear) -> gfx::FilterRef {
        if (idx == SvgFilterPrimitive::kSourceAlpha) return sourceAlpha;
        if (idx >= 0 && size_t(idx) < nodes.size()) return inSpace(nodes[size_t(idx)], linear);
        return inSpace(SvgNode{.filter = source}, linear);
    };
    auto dataOf = [&](const SvgFilterPrimitive& p) -> std::span<const float> {
        if (p.dataOffset >= data.size()) return {};
        return data.subspan(p.dataOffset, std::min<size_t>(p.dataLen, data.size() - p.dataOffset));
    };

    for (const SvgFilterPrimitive& p : prims) {
        const bool linear = p.linearRGB;
        const gfx::Rect sub = gfx::Rect::xywh(p.x, p.y, p.w, p.h);
        auto of = [&](Kind kind) { return Node(kind, {input(p.in, linear)}); };
        auto onto = [&](Kind kind) { return Node(kind, {input(p.in2, linear), input(p.in, linear)}); };
        SvgNode out;
        out.linear = linear;
        out.sub = sub;
        Node n = of(Kind::Offset);   // by nothing: the input as it is
        const std::span<const float> values = dataOf(p);
        switch (p.kind) {
            case SvgKind::GaussianBlur: {
                const float sx = gfx::sanitizeBlurSigma(p.p[0]);
                const float sy = gfx::sanitizeBlurSigma(p.p[1]);
                if (sx > 0 || sy > 0) {
                    n = of(Kind::Blur);
                    n->p = {sx, sy};
                }
                break;
            }
            case SvgKind::Offset: n->p = {p.p[0], p.p[1]}; break;
            case SvgKind::ColorMatrix:
                if (values.size() >= 20) {
                    n = of(Kind::ColorMatrix);
                    n->values.assign(values.begin(), values.begin() + 20);
                }
                break;
            case SvgKind::Blend:
                n = onto(Kind::Blend);
                n->blend = toGfxBlend(static_cast<BlendMode>(p.mode));
                break;
            case SvgKind::Composite:
                if (p.mode == SvgFilterPrimitive::Arithmetic) {
                    n = onto(Kind::Arithmetic);
                    n->p = {p.p[0], p.p[1], p.p[2], p.p[3]};
                    break;
                }
                n = onto(Kind::Blend);
                n->blend = p.mode == SvgFilterPrimitive::In     ? gfx::Blend::SrcIn
                           : p.mode == SvgFilterPrimitive::Out  ? gfx::Blend::SrcOut
                           : p.mode == SvgFilterPrimitive::Atop ? gfx::Blend::SrcATop
                           : p.mode == SvgFilterPrimitive::Xor  ? gfx::Blend::Xor
                                                                : gfx::Blend::SrcOver;
                break;
            case SvgKind::Flood:
                // The colour is given in sRGB, and is so.
                n = Node(Kind::Flood, {});
                n->color = toGfxColor(p.color);
                out.linear = false;
                break;
            case SvgKind::Merge: {
                std::vector<gfx::FilterRef> in;
                for (float idx : values) in.push_back(input(static_cast<int16_t>(idx), linear));
                if (in.empty()) {
                    n = Node(Kind::Flood, {});
                    n->color = {0, 0, 0, 0};
                } else {
                    n = Node(Kind::Merge, std::move(in));
                }
                break;
            }
            case SvgKind::DropShadow:
                n = shadow(p.p[0], p.p[1], gfx::sanitizeBlurSigma(p.p[2]), gfx::sanitizeBlurSigma(p.p[3]), p.color, input(p.in, linear));
                colorInSpace(n, linear);
                break;
            case SvgKind::ComponentTransfer: {
                std::vector<uint8_t> table(4 * 256);
                bool none = true;
                size_t at = 0;
                for (int c = 0; c < 4; ++c) {
                    bool identity = true;
                    at += transferTable(values, at, table.data() + c * 256, identity);
                    none = none && identity;
                }
                if (none) break;
                n = of(Kind::Table);
                n->table = std::move(table);
                break;
            }
            case SvgKind::Morphology:
                n = of(p.mode == 1 ? Kind::Dilate : Kind::Erode);
                n->p = {p.p[0], p.p[1]};
                break;
            case SvgKind::Turbulence:
                // Its numbers are colours of the primitive's own space.
                n = Node(Kind::Turbulence, {});
                n->p = {p.p[0], p.p[1], float(std::clamp(int(p.p[2]), 1, 8)), p.p[3]};
                if (p.p[4] != 0) n->p[4] = std::floor(sub.width()), n->p[5] = std::floor(sub.height());
                n->only = p.mode == 1;
                break;
            case SvgKind::Tile:
                n = of(Kind::Repeat);
                n->from = p.in >= 0 && size_t(p.in) < nodes.size() ? nodes[size_t(p.in)].sub : region;
                break;
            case SvgKind::DisplacementMap:
                n = Node(Kind::Displace, {input(p.in, linear), input(p.in2, linear)});
                n->p = {p.p[0], float(p.mode & 3), float(p.mode >> 4 & 3)};
                break;
            case SvgKind::DiffuseLighting:
            case SvgKind::SpecularLighting:
                n = of(p.kind == SvgKind::SpecularLighting ? Kind::Specular : Kind::Diffuse);
                n->p = {p.p[0], p.p[1], p.p[2]};
                n->color = toGfxColor(p.color);
                colorInSpace(n, linear);
                n->light = lightOf(p);
                break;
            case SvgKind::Image: {
                const int w = int(p.p[4]), h = int(p.p[5]);
                out.linear = false;
                if (gfx::ImageRef image = imageOf(values, w, h)) {
                    n = Node(Kind::Paint, {});
                    n->shader = gfx::Shader::picture(std::move(image), gfx::Tile::Clamp, gfx::Tile::Clamp, {},
                                                     gfx::Matrix::translate(p.p[0], p.p[1]) *
                                                         gfx::Matrix::scale(p.p[2] / float(w), p.p[3] / float(h)));
                    n->crop = sub.intersect(gfx::Rect::xywh(p.p[0], p.p[1], p.p[2], p.p[3]));
                } else {
                    n = Node(Kind::Flood, {});
                    n->color = {0, 0, 0, 0};
                }
                break;
            }
            case SvgKind::ConvolveMatrix:
                n = of(Kind::Convolve);
                std::copy(p.p, p.p + 6, n->p.begin());
                n->values.assign(values.begin(), values.end());
                n->tile = (p.mode & 3) == 0 ? gfx::Tile::Clamp : (p.mode & 3) == 1 ? gfx::Tile::Repeat : gfx::Tile::None;
                n->only = (p.mode & 4) != 0;
                n->from = p.in >= 0 && size_t(p.in) < nodes.size() ? nodes[size_t(p.in)].sub : region;
                break;
            case SvgKind::Passthrough: break;
        }
        if (!n->crop) n->crop = sub;
        out.filter = n;
        nodes.push_back(std::move(out));
    }
    // A filter with no primitives draws nothing (Filter Effects).
    if (nodes.empty()) {
        Node none(Kind::Flood, {});
        none->color = {0, 0, 0, 0};
        return none;
    }
    Node out(Kind::Crop, {inSpace(nodes.back(), false)});
    out->crop = region;
    return out;
}

} // namespace bro::render
