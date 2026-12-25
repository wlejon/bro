#pragma once

// The filling of a printed layer: a pattern within an outline, its ends joined along
// the outline so that the nozzle seldom lifts.

#include "cad/slice.h"
#include "geo/overlay.h"

namespace bro::cad {

/// The beads that fill `share` of `where`, each `width` wide, in the layer at height z.
/// Every pattern but Concentric, which is rings of the outline itself.
std::vector<std::vector<V2>> infill(const geo::Rings& where, Pattern pattern, double share, double width, int layer, double z);

}  // namespace bro::cad
