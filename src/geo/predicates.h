#pragma once

// The two questions a triangulation stands on, answered without a rounding error:
// which side of a line a point is on, and whether it is inside a circle. The sign
// is that of the exact value for any finite coordinates between about 1e-70 and
// 1e70 in size (or zero), and zero is returned only for a true zero. Shewchuk's
// method: plain numbers first, and a sum kept in parts when those cannot tell.

#include "geo/features.h"

namespace bro::geo {

/// Above zero when a, b, c turn counterclockwise with y up, below when clockwise,
/// zero when they are on one line. (With y down the two are the other way round.)
double exactOrient(Pt a, Pt b, Pt c);

/// For a, b, c counterclockwise (exactOrient above zero): above zero when d is
/// inside their circle, below when outside, zero when on it. For a, b, c clockwise
/// the sign is the other way round. So with y down and the corners in the order
/// that is clockwise to exactOrient, "inside" is below zero.
double exactInCircle(Pt a, Pt b, Pt c, Pt d);

}  // namespace bro::geo
