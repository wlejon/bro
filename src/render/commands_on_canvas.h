#pragma once

#include "render/renderer.h"

namespace bro::gfx { class Canvas; }

namespace bro::render {

class CommandBuffer;

/// Draws a recording on a canvas that is being drawn on already, under the
/// transform and clip it has, and leaves it with those. `faces` are the page's
/// the recording's text is set in. On any thread: it shares nothing.
void drawCommands(gfx::Canvas& canvas, const CommandBuffer& commands, const FontFaces& faces);

} // namespace bro::render
