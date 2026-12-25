#include "bronze_host/host_canvas_gradient.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_compartment.h"
#include "canvas/canvas2d.h"
#include "util/string_utils.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <utility>

namespace bro::bronze_host {

namespace {

HostClass g_canvasGradientClass;

void hostCanvasGradientDtor(void* p) {
    delete static_cast<HostCanvasGradient*>(p);
}

void decorateCanvasGradientProto(ObjectBuilder& b) {
    b.def("addColorStop", 2, [](Value self, std::span<const Value> a) {
        auto* g = hostCanvasGradientOf(self);
        if (!g || a.size() < 2) return ev::undefined();
        double offset = ev::toDouble(a[0]);
        if (!std::isfinite(offset)) return ev::undefined();
        offset = offset < 0.0 ? 0.0 : (offset > 1.0 ? 1.0 : offset);
        std::string color = ev::toUtf8(a[1]);
        uint8_t r = 0, gc = 0, b_col = 0, a_col = 255;
        // A gradient belongs to no element, so its currentcolor is opaque
        // black (HTML, addColorStop).
        const bool current = util::toLower(util::trim(color)) == "currentcolor";
        if (gfx::Color exact; g->unclipped && !current) {
            if (canvas::parseCSSColorUnclipped(color, exact)) g->stops.push_back({static_cast<float>(offset), exact});
            return ev::undefined();
        }
        if (!current && !canvas::parseCSSColor(color, r, gc, b_col, a_col)) return ev::undefined();
        g->stops.push_back({static_cast<float>(offset), gfx::Color::rgba8(r, gc, b_col, a_col)});
        return ev::undefined();
    });
}

}  // namespace

gfx::ShaderRef HostCanvasGradient::buildShader(bool plain) const {
    if (stops.empty()) return nullptr;
    // By offset, those at one offset in the order they were added.
    std::vector<gfx::GradientStop> sorted = stops;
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

void installCanvasGradientClass() {
    if (!firstInRealm(&g_canvasGradientClass)) return;
    g_canvasGradientClass.install("CanvasGradient", 0, nullptr, decorateCanvasGradientProto);
}

HostCanvasGradient* hostCanvasGradientOf(Value v) {
    return static_cast<HostCanvasGradient*>(g_canvasGradientClass.unwrap(v));
}

Value makeLinearGradientValue(float x0, float y0, float x1, float y1) {
    installCanvasGradientClass();
    auto* g = new HostCanvasGradient();
    g->kind = HostCanvasGradient::kLinear;
    g->p[0] = x0; g->p[1] = y0;
    g->p[2] = x1; g->p[3] = y1;
    return g_canvasGradientClass.make(g, hostCanvasGradientDtor);
}

Value makeRadialGradientValue(float x0, float y0, float r0, float x1, float y1, float r1) {
    installCanvasGradientClass();
    auto* g = new HostCanvasGradient();
    g->kind = HostCanvasGradient::kRadial;
    g->p[0] = x0; g->p[1] = y0; g->p[2] = r0;
    g->p[3] = x1; g->p[4] = y1; g->p[5] = r1;
    return g_canvasGradientClass.make(g, hostCanvasGradientDtor);
}

Value makeConicGradientValue(float startAngle, float x, float y) {
    installCanvasGradientClass();
    auto* g = new HostCanvasGradient();
    g->kind = HostCanvasGradient::kConic;
    g->p[0] = startAngle; g->p[1] = x; g->p[2] = y;
    return g_canvasGradientClass.make(g, hostCanvasGradientDtor);
}

}  // namespace bro::bronze_host
