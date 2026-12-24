#pragma once

namespace bro::dom { class Element; }
namespace htmlayout::layout { class LayoutNode; }

namespace bro::layout {

/// The element at (x, y), in the coordinates `node` was hit in: the node's own
/// (LayoutNodeAdapter::elementFor), or when that is an <svg>, the shape of it
/// under the point. SVG children have no layout boxes, so they are found by
/// their outlines, the topmost first, as `pointer-events` allows: by default a
/// shape is hit where it is filled or stroked. The <svg> itself where none is.
dom::Element* hitElement(htmlayout::layout::LayoutNode* node, float x, float y);

} // namespace bro::layout
