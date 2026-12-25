#pragma once

// What Lottie's modifiers do to one contour: offset paths, zig zag and twist.
// (Rounded corners, pucker and bloat, and trimming are curve.cpp's.)

#include "lottie/model.h"

namespace bro::lottie {

/// Moved sideways by `amount`: a contour that runs clockwise on the screen
/// grows, one that runs the other way (a hole) shrinks. Nothing is left of one
/// that shrinks to less than nothing. A mitre longer than `miterLimit` times
/// the amount is cut off.
Curve offsetCurve(const Curve& c, float amount, gfx::Stroke::Join join, float miterLimit);

/// `ridges` turns in each segment, `size` to either side of it.
void zigZag(Curve& c, float size, float ridges, bool smooth);

/// Turned about `centre`: by `degrees` there, and less with the distance until
/// at `reach` it stays where it is.
void twist(Curve& c, float degrees, Point centre, float reach);

}  // namespace bro::lottie
