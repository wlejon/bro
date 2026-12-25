#pragma once

// Gradient stops made ready for PDF's functions and meshes.

#include "gfx/paint.h"

#include <vector>

namespace bro::pdf::write {

/// More turns than this of a gradient that repeats are drawn as a picture.
inline constexpr float kMostPeriods = 400;

/// In order and within 0..1, as they are drawn: a stop before the last one
/// before it is moved up to it.
std::vector<gfx::GradientStop> ordered(const std::vector<gfx::GradientStop>& from);

/// PDF mixes colour and coverage apart; CSS mixes colour by how much of it is
/// there. Between stops that differ in both, the second is followed in steps.
std::vector<gfx::GradientStop> stepped(const std::vector<gfx::GradientStop>& from);

/// The stops over the turns from `first` to `last` of a gradient that repeats.
std::vector<gfx::GradientStop> repeated(const std::vector<gfx::GradientStop>& one, int first, int last, bool mirror);

} // namespace bro::pdf::write
