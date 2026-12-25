#pragma once

#include "bronze_host/host_class.h"
#include "gfx/paint.h"
#include <vector>
#include <utility>
#include <cstdint>

namespace bro::bronze_host {

struct HostCanvasGradient {
    enum Kind : uint8_t { kLinear = 0, kRadial = 1, kConic = 2 };
    Kind kind = kLinear;
    float p[6] = {};   // the arguments, in the order script gives them
    std::vector<gfx::GradientStop> stops;   // in the order added

    gfx::ShaderRef buildShader() const;
};

HostCanvasGradient* hostCanvasGradientOf(Value v);
Value makeLinearGradientValue(float x0, float y0, float x1, float y1);
Value makeRadialGradientValue(float x0, float y0, float r0, float x1, float y1, float r1);
Value makeConicGradientValue(float startAngle, float x, float y);
void installCanvasGradientClass();

}  // namespace bro::bronze_host
