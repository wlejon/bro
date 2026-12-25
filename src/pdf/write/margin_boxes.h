#pragma once

#include "pdf/write/paginate.h"
#include "pdf/write/painter.h"

#include <functional>
#include <map>
#include <string>
#include <vector>

namespace bro::dom { struct PagedContent; }
namespace bro::render { class Renderer; }

namespace bro::pdf::write {

/// Draws a running element with its top left at a place on the sheet.
using DrawElement = std::function<void(const dom::Element*, float x, float y)>;

/// How wide what is in each running element is with no line broken, px.
using RunningWidths = std::map<const dom::Element*, float>;

/// What the @page rules put in the margins of `sheet`: running heads and feet,
/// page numbers (CSS Paged Media 3's sixteen margin boxes). `pages` is what
/// counter(pages) says, `family` the font where none is given.
void drawMarginBoxes(Painter& p, render::Renderer& shaper, const Sheet& sheet, int pages, const std::string& family,
                     const RunningWidths& widths, const DrawElement& drawElement);

/// Makes each running element as wide as the box it stands in (`paged.insets`),
/// noting in `widths` how wide those not seen before are. True when that changed
/// something, for which the document is to be laid out again.
bool fitRunning(render::Renderer& shaper, const std::vector<Sheet>& sheets, const std::string& family, RunningWidths& widths,
                dom::PagedContent& paged);

} // namespace bro::pdf::write
