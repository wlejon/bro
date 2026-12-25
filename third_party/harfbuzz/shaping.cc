// HarfBuzz itself, in one source and in bro's namespace (bro_hb.h).
#include "bro_hb_std.h"

#include "bro_hb.h"
// It adds to namespace std, so it cannot be inside another; what it makes are
// templates over bro_hb's types.
#include "hb-cplusplus.hh"

namespace bro_hb {
#include "harfbuzz.cc"
}  // namespace bro_hb
