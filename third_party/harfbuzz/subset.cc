// HarfBuzz's subsetter (hb-subset.h), in one source: what its harfbuzz-subset.cc
// has beyond harfbuzz.cc, which shaping.cc compiles already.
#include "bro_hb_std.h"

#include "bro_hb.h"
#include "hb-cplusplus.hh"  // outside the namespace, as in shaping.cc

namespace bro_hb {
#include "graph/gsubgpos-context.cc"
#include "hb-subset-cff-common.cc"
#include "hb-subset-cff1.cc"
#include "hb-subset-cff2.cc"
#include "hb-subset-input.cc"
#include "hb-subset-instancer-iup.cc"
#include "hb-subset-instancer-solver.cc"
#include "hb-subset-plan-layout.cc"
#include "hb-subset-plan-var.cc"
#include "hb-subset-plan.cc"
#include "hb-subset-serialize.cc"
#include "hb-subset-table-cff.cc"
#include "hb-subset-table-color.cc"
#include "hb-subset-table-layout.cc"
#include "hb-subset-table-other.cc"
#include "hb-subset-table-var.cc"
#include "hb-subset.cc"
}  // namespace bro_hb
