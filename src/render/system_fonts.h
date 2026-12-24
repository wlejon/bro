#pragma once

#include <cstdint>

namespace bro::render {

// The system's fonts (gfx/font.h) are one for the process, and the first use of
// them is not cheap and not bounded: DirectWrite's collection and its fallback
// map talk to the font cache service and stat font files, which on some machines
// stalls for most of a second. The engine starts that on a thread when it is
// made (prewarmSystemFonts), long before the first layout, so that the stall
// overlaps the window's creation and the page's compile.
void prewarmSystemFonts();
void waitForSystemFonts();

// Logs one lookup of a system font that took long enough to cost a frame (a
// family match, a per-character fallback), with what it looked up: a stall
// in the font system is otherwise invisible inside the layout that paid it.
void noteFontLookup(const char* what, const char* name, int32_t codepoint, double ms);

} // namespace bro::render
