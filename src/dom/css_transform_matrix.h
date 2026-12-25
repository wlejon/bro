#pragma once
// What transform lists of different functions have in common: the matrix each
// comes to, taken apart, blended and put together again (CSS Transforms 1 and
// 2, "Decomposing a matrix"), and the turn between two rotations.

#include <string>

namespace bro::dom {

/// A rotation by `degrees` about a unit axis.
struct AxisAngle {
    double axis[3] = {0, 0, 1};
    double degrees = 0;
};

/// Between two rotations: about one axis the angle blends, and otherwise the
/// shortest turn between the orientations is taken (or carried on past them,
/// for t outside 0 to 1). A turn that comes to nothing is about the z axis.
AxisAngle mixRotations(const AxisAngle& a, const AxisAngle& b, double t);

/// Between two function lists by way of their matrices. The result is a
/// matrix() or a matrix3d(), after translations when percentages of the box
/// take part. False when a matrix is singular, or cannot be taken apart.
bool mixTransformMatrices(const std::string& from, const std::string& to, double t, std::string& out);

}  // namespace bro::dom
