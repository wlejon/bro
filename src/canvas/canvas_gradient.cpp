#include "canvas/canvas_gradient.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <utility>

namespace bro::canvas {

void CanvasGradientData::addStop(float at, const gfx::Color& color) {
    stops_.push_back({at, color});
    made_[0] = made_[1] = {};
}

const gfx::ShaderRef& CanvasGradientData::shader(bool plain) const {
    Made& made = made_[plain];
    if (!made.known) made = {true, build(plain)};
    return made.shader;
}

gfx::ShaderRef CanvasGradientData::build(bool plain) const {
    if (stops_.empty()) return nullptr;
    if (kind == kLinear && p[0] == p[2] && p[1] == p[3]) return nullptr;
    if (kind == kRadial && p[0] == p[3] && p[1] == p[4] && p[2] == p[5]) return nullptr;
    // By offset, those at one offset in the order they were added.
    std::vector<gfx::GradientStop> sorted = stops_;
    if (unclipped && plain)
        for (gfx::GradientStop& s : sorted)
            for (float* c : {&s.color.r, &s.color.g, &s.color.b})
                *c = std::round(std::clamp(*c, 0.0f, 1.0f) * 255.0f) / 255.0f;
    std::stable_sort(sorted.begin(), sorted.end(), [](const auto& a, const auto& b) { return a.at < b.at; });
    // Colours mix before alpha is multiplied in, as canvas gradients do.
    std::shared_ptr<const gfx::Shader> made;
    if (kind == kLinear) {
        made = gfx::Shader::linear({p[0], p[1]}, {p[2], p[3]}, std::move(sorted));
    } else if (kind == kRadial) {
        made = gfx::Shader::radial({p[0], p[1]}, p[2], {p[3], p[4]}, p[5], std::move(sorted));
    } else {
        // Both turn clockwise from the right; the start angle turns the whole.
        const gfx::Matrix turned = gfx::Matrix::translate(p[1], p[2]) * gfx::Matrix::rotate(p[0]) *
                                   gfx::Matrix::translate(-p[1], -p[2]);
        made = gfx::Shader::sweep({p[1], p[2]}, 0, 1, std::move(sorted), gfx::Tile::Clamp, turned);
    }
    if (!made) return nullptr;
    auto straight = std::make_shared<gfx::Shader>(*made);
    straight->straightMix = true;
    return straight;
}

} // namespace bro::canvas
