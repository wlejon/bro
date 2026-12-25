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
    // Made by the context of a canvas that is not 8 bits of sRGB: its colours
    // are as they were written, also those outside of that.
    bool unclipped = false;

    /// `plain`: for a canvas that is.
    gfx::ShaderRef buildShader(bool plain) const;
};

HostCanvasGradient* hostCanvasGradientOf(Value v);
Value makeLinearGradientValue(float x0, float y0, float x1, float y1);
Value makeRadialGradientValue(float x0, float y0, float r0, float x1, float y1, float r1);
Value makeConicGradientValue(float startAngle, float x, float y);
void installCanvasGradientClass();

}  // namespace bro::bronze_host
