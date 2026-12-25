#pragma once

// Part of a face as a font file of its own.

#include "gfx/font.h"

#include <span>
#include <string>

namespace bro::pdf::write {

/// The font program that holds `glyphs`, each under its index in the list (the
/// first is glyph 0), a variable face where it stands on its axes. With `cff`
/// the bare CFF table, its glyphs numbered as they are listed whatever CIDs
/// they had. Empty when it cannot be made.
std::string subsetFont(const gfx::Face& face, std::span<const uint16_t> glyphs, bool cff);

} // namespace bro::pdf::write
