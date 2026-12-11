#pragma once

#include <include/core/SkPathBuilder.h>

namespace bro::canvas {

/// "Ensure there is a subpath" (HTML, Building paths): a path with nothing in
/// it begins where the first segment put to it says, not at the origin.
inline SkPathBuilder& openedAt(SkPathBuilder& path, float x, float y) {
    if (path.isEmpty()) path.moveTo(x, y);
    return path;
}

} // namespace bro::canvas
