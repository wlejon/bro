#include "gfx/filter.h"

namespace bro::gfx {

Rect Filter::reach(const Rect& r) const {
    auto input = [&](size_t k) { return k < in.size() && in[k] ? in[k]->reach(r) : r; };
    Rect out = input(0);
    switch (kind) {
        case Kind::Blur: out = out.outset(3 * sanitizeBlurSigma(p[0]), 3 * sanitizeBlurSigma(p[1])); break;
        case Kind::Offset: out = out.offset(p[0], p[1]); break;
        case Kind::Shadow: {
            const Rect shadow = out.offset(p[0], p[1]).outset(3 * sanitizeBlurSigma(p[2]), 3 * sanitizeBlurSigma(p[3]));
            out = only ? shadow : out.join(shadow);
            break;
        }
        case Kind::Dilate: out = out.outset(p[0], p[1]); break;
        case Kind::Displace: out = out.outset(std::fabs(p[0]) * 0.5f, std::fabs(p[0]) * 0.5f); break;
        case Kind::Convolve: out = out.outset(1.5f * p[0], 1.5f * p[1]); break;   // the steps rounded to pixels
        case Kind::Merge: case Kind::Blend: case Kind::Arithmetic:
            for (size_t k = 1; k < in.size(); ++k) out = out.join(input(k));
            break;
        default: break;
    }
    // What fills all it is given shows wherever it is cut to.
    const bool fills = kind == Kind::Flood || kind == Kind::Paint || kind == Kind::Turbulence || kind == Kind::Repeat ||
                       kind == Kind::Diffuse || kind == Kind::Specular ||
                       (kind == Kind::ColorMatrix && values.size() >= 20 && values[19] != 0) ||
                       (kind == Kind::Table && table.size() >= 1024 && table[768] != 0) ||
                       (kind == Kind::Arithmetic && p[3] != 0) ||
                       ((kind == Kind::Blur || kind == Kind::Convolve) && tile != Tile::None);
    if (fills) out = {-1e6f, -1e6f, 1e6f, 1e6f};
    return crop ? out.intersect(*crop) : out;
}

Rect Filter::needs(Rect r, float pixel) const {
    if (crop) r = r.intersect(crop->outset(pixel, pixel));
    if (r.empty()) return {};
    auto input = [&](size_t k, const Rect& part) { return k < in.size() && in[k] ? in[k]->needs(part, pixel) : part; };
    switch (kind) {
        case Kind::Blur: return input(0, r.outset(3 * sanitizeBlurSigma(p[0]) + pixel, 3 * sanitizeBlurSigma(p[1]) + pixel));
        case Kind::Offset: return input(0, r.offset(-p[0], -p[1]).outset(pixel, pixel));
        case Kind::Shadow: {
            const Rect shade = r.offset(-p[0], -p[1]).outset(3 * sanitizeBlurSigma(p[2]) + pixel, 3 * sanitizeBlurSigma(p[3]) + pixel);
            return input(0, only ? shade : r.join(shade));
        }
        case Kind::Erode: case Kind::Dilate: return input(0, r.outset(p[0] + pixel, p[1] + pixel));
        case Kind::Diffuse: case Kind::Specular: return input(0, r.outset(pixel, pixel));
        case Kind::Displace: {
            const float d = std::fabs(p[0]) * 0.5f + pixel;
            return input(0, r.outset(d, d)).join(input(1, r));
        }
        case Kind::Convolve: {
            // Its steps are whole pixels, and one at least.
            const float d = std::max(1.5f, pixel);
            return input(0, tile == Tile::None ? r.outset(p[0] * d + pixel, p[1] * d + pixel) : from.outset(pixel, pixel));
        }
        case Kind::Repeat: return input(0, from.outset(pixel, pixel));
        case Kind::Flood: case Kind::Paint: case Kind::Turbulence: return {};
        default: {
            Rect out = input(0, r);
            for (size_t k = 1; k < in.size(); ++k) out = out.join(input(k, r));
            return out;
        }
    }
}

} // namespace bro::gfx
