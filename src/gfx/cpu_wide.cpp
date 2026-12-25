// The CPU's drawing onto half floats.

#include "gfx/cpu_draw.h"

namespace bro::gfx {

void draw(const DisplayList& list, const HalfPixels& to) {
    if (!to.rgba || to.at.empty()) return;
    settle(list);
    Drawer<InHalves>(list, to).run();
}

} // namespace bro::gfx
