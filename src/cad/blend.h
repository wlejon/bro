#pragma once

// Fillets and chamfers, and faces moved, tilted and offset.

#include "cad/build.h"

namespace bro::cad {

struct Blend {
    bool round = true;
    double r = 1;           // the radius
    double d0 = 1, d1 = 1;  // a chamfer's widths on the left and right face
    bool onward = true;     // along edges that go on smoothly from those given
};

/// Exact fillets (cylinders, tori, spheres) and chamfers (planes, cones) of
/// straight edges between planes and cylinders along them, and of round edges
/// between faces turned about one axis; for any other edge a spline laid through
/// the places of a rolling ball (blend_roll.h). Three edges of one radius that meet
/// at a corner of planes get a ball there. Throws for other corners of three, where
/// the ball does not fit, and for a radius that runs off a face.
Body blend(const Body& b, const std::vector<int>& edges, const Blend& how);

/// Faces of `b` put on other surfaces, all else following: as many faces, edges
/// and corners as before. Throws where that is not possible.
Body resurface(const Body& b, const std::vector<SurfacePtr>& on, const std::string& what);
/// Every face moved out by `by` (one for each face).
Body offsetFaces(const Body& b, const std::vector<double>& by, const std::string& what);
/// Hollowed to walls of `thick` (one for each face; the faces `open` are removed),
/// inward, or outward from the shape.
Body shell(const Body& b, const std::vector<double>& thick, const std::vector<int>& open, bool outward);
/// Faces tilted by an angle about where they cross a plane, narrowing along its
/// normal.
Body draft(const Body& b, const std::vector<int>& faces, V3 o, V3 pull, double angle);

}  // namespace bro::cad
