#pragma once

// The lengths a 2D context's `font` and `filter` are relative to: those of the
// canvas element, the root element and the viewport.

#include <string>

namespace bro::dom { class Element; }

namespace bro::bronze_host {

struct CanvasLengths {
    float fontSize = 10.0f, lineHeight = 12.0f;           // the canvas element's
    float rootFontSize = 16.0f, rootLineHeight = 19.2f;
    float viewportW = 0.0f, viewportH = 0.0f;
};
/// `el` is null for an OffscreenCanvas, which has the defaults. The caller owes
/// the flush (Engine::flushLayoutForRead) when styles may have changed.
CanvasLengths canvasLengthsOf(dom::Element* el);

/// `font`, its size in px where it was relative (em, rem, lh, vw, %, ...), as
/// `ctx.font` is to read back; without a line height then, which a canvas has
/// no use for. Any other font comes back as it is, and touches no style.
std::string canvasFontInPx(const std::string& font, dom::Element* el);

}  // namespace bro::bronze_host
