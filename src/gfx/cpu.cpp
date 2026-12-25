// The CPU's drawing onto RGBA8.

#include "gfx/cpu_draw.h"

namespace bro::gfx {

void draw(const DisplayList& list, const Pixels& to) {
    if (!to.rgba || to.at.empty()) return;
    settle(list);
    Drawer<InBytes>(list, to).run();
}

} // namespace bro::gfx
