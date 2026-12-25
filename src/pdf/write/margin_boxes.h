#pragma once

#include "pdf/write/paginate.h"
#include "pdf/write/painter.h"

#include <functional>
#include <string>

namespace bro::render { class Renderer; }

namespace bro::pdf::write {

/// Draws a running element with its top left at a place on the sheet.
using DrawElement = std::function<void(const dom::Element*, float x, float y)>;

/// What the @page rules put in the margins of `sheet`: running heads and feet,
/// page numbers (CSS Paged Media 3's sixteen margin boxes). `pages` is what
/// counter(pages) says, `family` the font where none is given.
void drawMarginBoxes(Painter& p, render::Renderer& shaper, const Sheet& sheet, int pages, const std::string& family,
                     const DrawElement& drawElement = {});

} // namespace bro::pdf::write
