// Shapes with soft edges: a rounded rectangle blurred, worked out in closed form
// one way and summed the other, and any coverage blurred.

#include "gfx/canvas.h"
#include "gfx/shade.h"

namespace bro::gfx {

namespace {

// The ends of the rounded rectangle's row at y.
void ends(const RRect& r, float y, float& left, float& right) {
    const Rect& b = r.rect;
    left = b.left;
    right = b.right;
    auto inset = [y](Point q, float cy, bool above) {
        if (q.x <= 0 || q.y <= 0 || (above ? y >= cy : y <= cy)) return 0.0f;
        const float d = (y - cy) / q.y;
        return q.x * (1 - std::sqrt(std::max(0.0f, 1 - d * d)));
    };
    left += std::max(inset(r.radii[0], b.top + r.radii[0].y, true), inset(r.radii[3], b.bottom - r.radii[3].y, false));
    right -= std::max(inset(r.radii[1], b.top + r.radii[1].y, true), inset(r.radii[2], b.bottom - r.radii[2].y, false));
}

} // namespace

Coverage softCoverage(const RRect& r, float blur, const Matrix& toShape, bool inverse, const IRect& bounds) {
    if (bounds.empty()) return {};
    const float k = 1 / blur;
    const Rect& b = r.rect;
    const float straightTop = b.top + std::max(r.radii[0].y, r.radii[1].y);
    const float straightBottom = b.bottom - std::max(r.radii[2].y, r.radii[3].y);
    const size_t w = size_t(bounds.width());
    std::vector<uint8_t> px(w * size_t(bounds.height()));
    for (int y = bounds.top; y < bounds.bottom; ++y) {
        uint8_t* out = &px[size_t(y - bounds.top) * w];
        for (int x = bounds.left; x < bounds.right; ++x) {
            const Point p = toShape.map(Point{x + 0.5f, y + 0.5f});
            float v = 0;
            if (p.y - 3 * blur >= straightTop && p.y + 3 * blur <= straightBottom) {
                v = gaussian((b.right - p.x) * k) - gaussian((b.left - p.x) * k);
            } else {
                constexpr int kSteps = 24;
                const float top = std::max(b.top, p.y - 3 * blur), bottom = std::min(b.bottom, p.y + 3 * blur);
                if (bottom > top) {
                    const float step = (bottom - top) / kSteps;
                    float below = gaussian((top - p.y) * k);
                    for (int s = 0; s < kSteps; ++s) {
                        const float y1 = top + step * (s + 1), next = gaussian((y1 - p.y) * k);
                        float left, right;
                        ends(r, y1 - step * 0.5f, left, right);
                        if (right > left) v += (next - below) * (gaussian((right - p.x) * k) - gaussian((left - p.x) * k));
                        below = next;
                    }
                }
            }
            if (inverse) v = 1 - v;
            out[x - bounds.left] = uint8_t(std::clamp(v, 0.0f, 1.0f) * 255 + 0.5f);
        }
    }
    return Coverage::mask(px.data(), w, bounds, bounds);
}

Coverage blurred(const Coverage& c, float sx, float sy, const IRect& clip) {
    if (c.empty()) return {};
    const int rx = int(std::ceil(3 * sx)), ry = int(std::ceil(3 * sy));
    const IRect in = c.bounds();
    const IRect out = IRect{in.left - rx, in.top - ry, in.right + rx, in.bottom + ry}.intersect(clip);
    if (out.empty()) return {};
    auto kernel = [](float s, int r) {
        std::vector<float> w(size_t(2 * r + 1));
        float total = 0;
        for (int k = -r; k <= r; ++k) total += w[size_t(k + r)] = r ? std::exp(-0.5f * k * k / (s * s)) : 1;
        for (float& v : w) v /= total;
        return w;
    };
    const std::vector<float> kx = kernel(sx, rx), ky = kernel(sy, ry);
    const size_t iw = size_t(in.width()), ow = size_t(out.width());
    std::vector<uint8_t> src(iw * size_t(in.height()));
    c.writeTo(src.data(), iw, in);
    // Across, then down.
    std::vector<float> mid(ow * size_t(in.height()));
    for (int y = 0; y < in.height(); ++y) {
        const uint8_t* s = &src[size_t(y) * iw];
        float* d = &mid[size_t(y) * ow];
        for (int x = 0; x < in.width(); ++x) {
            if (s[x] == 0) continue;
            const int at = in.left + x;
            for (int k = std::max(-rx, out.left - at); k <= std::min(rx, out.right - 1 - at); ++k) {
                d[at + k - out.left] += s[x] * kx[size_t(k + rx)];
            }
        }
    }
    std::vector<uint8_t> px(ow * size_t(out.height()));
    std::vector<float> line(ow);
    for (int y = out.top; y < out.bottom; ++y) {
        std::fill(line.begin(), line.end(), 0.5f);
        for (int v = std::max(in.top, y - ry); v <= std::min(in.bottom - 1, y + ry); ++v) {
            const float w = ky[size_t(v - y + ry)];
            const float* s = &mid[size_t(v - in.top) * ow];
            for (size_t x = 0; x < ow; ++x) line[x] += s[x] * w;
        }
        for (size_t x = 0; x < ow; ++x) px[size_t(y - out.top) * ow + x] = uint8_t(std::min(line[x], 255.0f));
    }
    return Coverage::mask(px.data(), ow, out, out);
}

} // namespace bro::gfx
