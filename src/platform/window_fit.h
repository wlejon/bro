#pragma once
// Where a window goes when it opens at a kept place (WindowConfig::onScreenOnly):
// the whole window, its frame included, inside the work area its title bar is
// on. A size kept from a larger display shrinks to the area, and a window
// hanging off an edge slides back on. Pure, in the display's window units.

#include <algorithm>

namespace bro::platform {

struct WorkArea { int x = 0, y = 0, w = 0, h = 0; };
// The frame around the client area: title bar on top, borders elsewhere.
struct FrameBorders { int top = 0, left = 0, bottom = 0, right = 0; };
// A client area: its position and size.
struct ClientRect { int x = 0, y = 0, w = 0, h = 0; };

inline ClientRect fitOnWorkArea(const WorkArea& area, const FrameBorders& b, ClientRect r)
{
    r.w = std::max(1, std::min(r.w, area.w - b.left - b.right));
    r.h = std::max(1, std::min(r.h, area.h - b.top - b.bottom));
    const int minX = area.x + b.left, maxX = std::max(minX, area.x + area.w - b.right - r.w);
    const int minY = area.y + b.top, maxY = std::max(minY, area.y + area.h - b.bottom - r.h);
    r.x = std::clamp(r.x, minX, maxX);
    r.y = std::clamp(r.y, minY, maxY);
    return r;
}

} // namespace bro::platform
