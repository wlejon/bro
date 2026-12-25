#pragma once

// Fillets and chamfers of edges of any shape: the ball is rolled along the edge in
// steps close together, and a spline surface is laid through where it was.

#include "cad/blend.h"
#include "cad/tree.h"

namespace bro::cad {

struct RollStep {
    int edge = 0;
    bool forward = true;
};

/// What is cut off (a proud edge) or filled in (a hollow one) along edges that go
/// on smoothly one into the next. Its tolerance says how near the spline comes.
/// Throws where the ball does not fit or an end has no flat face to stop at.
Body rollTool(const Body& b, const Tree& skin, const std::vector<std::vector<uint32_t>>& around, const std::vector<RollStep>& chain, bool closed, const Blend& how);

}  // namespace bro::cad
