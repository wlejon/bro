#pragma once

// Shapes and places as a content stream writes them.

#include "gfx/path.h"

#include <string>

namespace bro::pdf::write {

/// The six numbers of `m` (which is affine), each followed by a space.
void putMatrix(std::string& out, const gfx::Matrix& m);
/// The construction of `p` mapped by `m`: m, l, c, h, and re for a rectangle
/// that stays one. False when there is nothing to it.
bool putPath(std::string& out, const gfx::Path& p, const gfx::Matrix& m, int decimals = 3);

} // namespace bro::pdf::write
