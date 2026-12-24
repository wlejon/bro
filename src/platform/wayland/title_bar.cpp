#include "platform/wayland/title_bar.h"

#include <algorithm>
#include <cmath>

namespace bro::platform::wl {

namespace {

constexpr double kButtonSpacing = 36.0;  // center to center
constexpr double kButtonRadius = 12.0;
constexpr double kFirstButton = 22.0;    // the close button's center from the right edge
constexpr double kCornerRadius = 10.0;
constexpr double kGlyph = 4.5;           // half a button's drawing

// The center of `part`'s button; negative when the bar has none.
double buttonCenter(const TitleBarLook& look, TitlePart part) {
    double x = look.width - kFirstButton;
    if (part == TitlePart::Close) return x;
    x -= kButtonSpacing;
    if (part == TitlePart::Maximize) return look.canMaximize ? x : -1.0;
    if (look.canMaximize) x -= kButtonSpacing;
    return part == TitlePart::Minimize && look.canMinimize ? x : -1.0;
}

constexpr TitlePart kButtons[] = {TitlePart::Close, TitlePart::Maximize, TitlePart::Minimize};

double buttonsLeft(const TitleBarLook& look) {
    double left = look.width;
    for (const TitlePart part : kButtons)
        if (const double c = buttonCenter(look, part); c >= 0.0) left = std::min(left, c - kButtonSpacing / 2);
    return left;
}

double segmentDistance(double x, double y, double x0, double y0, double x1, double y1) {
    const double dx = x1 - x0, dy = y1 - y0;
    const double t = std::clamp(((x - x0) * dx + (y - y0) * dy) / std::max(1e-9, dx * dx + dy * dy), 0.0, 1.0);
    return std::hypot(x - (x0 + t * dx), y - (y0 + t * dy));
}

// The distance to the outline of a square of half-size `r` around (cx, cy).
double squareDistance(double x, double y, double cx, double cy, double r) {
    const double dx = std::abs(x - cx) - r, dy = std::abs(y - cy) - r;
    const double outside = std::hypot(std::max(dx, 0.0), std::max(dy, 0.0));
    return std::abs(outside + std::min(std::max(dx, dy), 0.0));
}

// The distance from (x, y), relative to the button's center, to its drawing.
double glyphDistance(TitlePart part, bool maximized, double x, double y) {
    switch (part) {
        case TitlePart::Close:
            return std::min(segmentDistance(x, y, -kGlyph, -kGlyph, kGlyph, kGlyph),
                            segmentDistance(x, y, -kGlyph, kGlyph, kGlyph, -kGlyph));
        case TitlePart::Minimize: return segmentDistance(x, y, -kGlyph, kGlyph - 0.5, kGlyph, kGlyph - 0.5);
        case TitlePart::Maximize:
            if (!maximized) return squareDistance(x, y, 0.0, 0.0, kGlyph);
            // Two windows, one behind the other.
            return std::min({squareDistance(x, y, -1.5, 1.5, kGlyph - 1.5),
                             segmentDistance(x, y, -1.0, -kGlyph, kGlyph, -kGlyph),
                             segmentDistance(x, y, kGlyph, -kGlyph, kGlyph, 1.0)});
        default: return 1e9;
    }
}

struct Rgb {
    double r, g, b;
};

Rgb mix(const Rgb& a, const Rgb& b, double t) {
    return {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t};
}

}  // namespace

TitlePart titlePartAt(const TitleBarLook& look, double x, double y) {
    if (x < 0.0 || y < 0.0 || x >= look.width || y >= kTitleBarHeight) return TitlePart::None;
    // The whole height, and the corner beyond the close button: a pointer
    // thrown at the screen's corner closes a maximized window.
    for (const TitlePart part : kButtons) {
        const double c = buttonCenter(look, part);
        if (c < 0.0) continue;
        const double right = part == TitlePart::Close ? look.width : c + kButtonSpacing / 2;
        if (x >= c - kButtonSpacing / 2 && x < right) return part;
    }
    return TitlePart::Caption;
}

browl::ResizeEdge resizeEdgeAt(int width, int height, double x, double y) {
    using E = browl::ResizeEdge;
    constexpr double m = kResizeMargin, corner = 2.0 * kResizeMargin;
    const double w = width + 2 * m, h = height + 2 * m;
    if (x < 0.0 || y < 0.0 || x >= w || y >= h) return E::None;
    if (x >= m && x < w - m && y >= m && y < h - m) return E::None;
    // Near a corner both edges are meant.
    const bool left = x < corner, right = !left && x >= w - corner;
    const bool top = y < corner, bottom = !top && y >= h - corner;
    uint32_t edges = 0;
    if (top) edges |= static_cast<uint32_t>(E::Top);
    if (bottom) edges |= static_cast<uint32_t>(E::Bottom);
    if (left) edges |= static_cast<uint32_t>(E::Left);
    if (right) edges |= static_cast<uint32_t>(E::Right);
    return static_cast<E>(edges);
}

float titleFontPx(const TitleBarLook& look) { return 13.5f * look.scale; }

// The title is centered on the bar, so what the buttons take on the right is
// left free on the left as well.
int titleTextRoom(const TitleBarLook& look) {
    const double side = look.width - buttonsLeft(look) + 6.0;
    return std::max(0, static_cast<int>((look.width - 2.0 * side) * look.scale));
}

void paintTitleBar(const TitleBarLook& look, const TitleText& title, uint32_t* pixels, int w, int h) {
    const Rgb back = look.dark ? Rgb{0.17, 0.17, 0.18} : Rgb{0.93, 0.93, 0.94};
    const Rgb ink = look.dark ? Rgb{1.0, 1.0, 1.0} : Rgb{0.12, 0.12, 0.13};
    const double inkStrength = look.focused ? 0.9 : 0.5;
    const double s = look.scale;
    const int titleX = (w - title.width) / 2, titleY = (h - title.height) / 2;

    for (int py = 0; py < h; ++py) {
        const double y = (py + 0.5) / s;
        for (int px = 0; px < w; ++px) {
            const double x = (px + 0.5) / s;
            // Distances are in logical px; an edge is one device pixel wide.
            auto cover = [&](double distance) { return std::clamp(0.5 - distance * s, 0.0, 1.0); };

            double amount = 0.0;
            for (const TitlePart part : kButtons) {
                const double c = buttonCenter(look, part);
                if (c < 0.0 || std::abs(x - c) > kButtonSpacing / 2) continue;
                const double bx = x - c, by = y - kTitleBarHeight / 2.0;
                const double glow = look.pressed == part ? 0.24 : look.hover == part ? 0.12 : 0.0;
                amount = glow * cover(std::hypot(bx, by) - kButtonRadius);
                amount = std::max(amount, inkStrength * cover(glyphDistance(part, look.maximized, bx, by) - 0.65));
            }
            const int tx = px - titleX, ty = py - titleY;
            if (tx >= 0 && ty >= 0 && tx < title.width && ty < title.height)
                amount = std::max(amount, inkStrength * title.coverage[static_cast<size_t>(ty) * title.width + tx] / 255.0);
            if (py == h - 1) amount = std::max(amount, 0.12);  // the line the page starts under

            double alpha = 1.0;
            if (!look.square && y < kCornerRadius) {
                const double fromSide = std::min(x, look.width - x);
                if (fromSide < kCornerRadius)
                    alpha = cover(std::hypot(kCornerRadius - fromSide, kCornerRadius - y) - kCornerRadius);
            }
            const Rgb c = mix(back, ink, amount);
            auto byte = [&](double v) { return static_cast<uint32_t>(std::lround(v * alpha * 255.0)); };
            pixels[static_cast<size_t>(py) * w + px] = (byte(1.0) << 24) | (byte(c.r) << 16) | (byte(c.g) << 8) | byte(c.b);
        }
    }
}

}  // namespace bro::platform::wl
