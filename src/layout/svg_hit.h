#pragma once

#include "gfx/geometry.h"

#include <vector>

namespace bro::dom { class Element; }
namespace bro::render { class Renderer; }
namespace htmlayout::layout { struct LayoutNode; }

namespace bro::layout {

/// The element at (x, y), in the coordinates `node` was hit in: the node's own
/// (LayoutNodeAdapter::elementFor), or when that is an <svg>, what of it is
/// under the point. SVG children have no layout boxes, so they are found as they
/// are painted, the topmost first, within their clip paths, as `pointer-events`
/// allows: by default a shape is hit where it is filled or stroked, and text on
/// its characters' cells, which `renderer` measures (without one no text is
/// hit). A <use> is hit where what it shows is. The <svg> itself where nothing
/// is. Of an <img usemap>, the <area> under the point; `scrollY` is what was
/// taken off `y` to hit a fixed box (its place in the document has it).
dom::Element* hitElement(htmlayout::layout::LayoutNode* node, float x, float y, float scrollY = 0.0f,
                         render::Renderer* renderer = nullptr);

/// The graphics elements in `svg` (shapes, text, images, uses) of which some is
/// drawn in `area`, or with `enclosed` whose bounding box is all in it, in
/// document order. `area` is in svg's user space. As `pointer-events` allows.
/// With `within`, only those under it.
std::vector<dom::Element*> svgElementsIn(const dom::Element* svg, const gfx::Rect& area, bool enclosed,
                                         const dom::Element* within, render::Renderer* renderer = nullptr);

/// The same of one element under `svg`; of a container, of every graphics
/// element in it.
bool svgElementIn(const dom::Element* svg, const dom::Element* el, const gfx::Rect& area, bool enclosed,
                  render::Renderer* renderer = nullptr);

} // namespace bro::layout
