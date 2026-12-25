#pragma once

#include "canvas/canvas_scene.h"
#include "pdf/write/painter.h"

namespace bro::pdf::write {

/// Draws a 2D canvas again, from what was asked of it, over `dst`. False, with
/// nothing drawn, for one that did what only pixels can hold (parts erased,
/// putImageData).
bool drawCanvas(Painter& p, const canvas::CanvasScene::Drawing& drawing, const gfx::Rect& dst);

} // namespace bro::pdf::write
