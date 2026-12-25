// HarfBuzz's API as bro has it: all of it in a namespace. A program that embeds
// bro may link a HarfBuzz of its own (libass and FreeType bring one), and two of
// them under the same names are not one program: the linker refuses it, or takes
// some functions of the one and some of the other.
#pragma once

// What its headers include belongs outside the namespace.
#include <cstddef>
#include <cstdint>
#include <inttypes.h>
#include <stdint.h>

namespace bro_hb {}
using namespace bro_hb;

// C linkage would leave its functions their global names.
#define HB_BEGIN_DECLS
#define HB_END_DECLS

namespace bro_hb {
#include "hb.h"
#include "hb-aat.h"
#include "hb-ot.h"
#include "hb-subset.h"
}  // namespace bro_hb
