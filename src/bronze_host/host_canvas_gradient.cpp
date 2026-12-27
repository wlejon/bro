#include "bronze_host/host_canvas_gradient.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_compartment.h"
#include "canvas/canvas2d.h"
#include "canvas/canvas_gradient.h"
#include "util/string_utils.h"

#include <cmath>
#include <memory>

namespace bro::bronze_host {

namespace {

using canvas::CanvasGradientData;

HostClass g_canvasGradientClass;

struct HostCanvasGradient {
    std::shared_ptr<CanvasGradientData> data = std::make_shared<CanvasGradientData>();
};

void hostCanvasGradientDtor(void* p) {
    delete static_cast<HostCanvasGradient*>(p);
}

void decorateCanvasGradientProto(ObjectBuilder& b) {
    b.def("addColorStop", 2, [](Value self, std::span<const Value> a) {
        const auto g = hostCanvasGradientOf(self);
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
            if (canvas::parseCSSColorUnclipped(color, exact)) g->addStop(static_cast<float>(offset), exact);
            return ev::undefined();
        }
        if (!current && !canvas::parseCSSColor(color, r, gc, b_col, a_col)) return ev::undefined();
        g->addStop(static_cast<float>(offset), gfx::Color::rgba8(r, gc, b_col, a_col));
        return ev::undefined();
    });
}

}  // namespace

void installCanvasGradientClass() {
    if (!firstInRealm(&g_canvasGradientClass)) return;
    g_canvasGradientClass.install("CanvasGradient", 0, nullptr, decorateCanvasGradientProto);
}

std::shared_ptr<CanvasGradientData> hostCanvasGradientOf(Value v) {
    auto* held = static_cast<HostCanvasGradient*>(g_canvasGradientClass.unwrap(v));
    return held ? held->data : nullptr;
}

Value makeLinearGradientValue(float x0, float y0, float x1, float y1) {
    installCanvasGradientClass();
    auto* held = new HostCanvasGradient();
    CanvasGradientData* g = held->data.get();
    g->kind = CanvasGradientData::kLinear;
    g->p[0] = x0; g->p[1] = y0;
    g->p[2] = x1; g->p[3] = y1;
    return g_canvasGradientClass.make(held, hostCanvasGradientDtor);
}

Value makeRadialGradientValue(float x0, float y0, float r0, float x1, float y1, float r1) {
    installCanvasGradientClass();
    auto* held = new HostCanvasGradient();
    CanvasGradientData* g = held->data.get();
    g->kind = CanvasGradientData::kRadial;
    g->p[0] = x0; g->p[1] = y0; g->p[2] = r0;
    g->p[3] = x1; g->p[4] = y1; g->p[5] = r1;
    return g_canvasGradientClass.make(held, hostCanvasGradientDtor);
}

Value makeConicGradientValue(float startAngle, float x, float y) {
    installCanvasGradientClass();
    auto* held = new HostCanvasGradient();
    CanvasGradientData* g = held->data.get();
    g->kind = CanvasGradientData::kConic;
    g->p[0] = startAngle; g->p[1] = x; g->p[2] = y;
    return g_canvasGradientClass.make(held, hostCanvasGradientDtor);
}

}  // namespace bro::bronze_host
