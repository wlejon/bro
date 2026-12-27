#pragma once

#include "bronze_host/host_class.h"
#include "canvas/canvas_gradient.h"

#include <memory>

namespace bro::bronze_host {

// Null for any other value.
std::shared_ptr<canvas::CanvasGradientData> hostCanvasGradientOf(Value v);
Value makeLinearGradientValue(float x0, float y0, float x1, float y1);
Value makeRadialGradientValue(float x0, float y0, float r0, float x1, float y1, float r1);
Value makeConicGradientValue(float startAngle, float x, float y);
void installCanvasGradientClass();

}  // namespace bro::bronze_host
