#pragma once

// Internal to the SVG paint traversal (svg_paint.cpp, svg_paint_server.cpp,
// svg_filter.cpp): the state one paint of an <svg> subtree carries, and the
// entry points the pieces call into each other through.

#include "layout/svg_paint.h"
#include "render/renderer.h"

#include "gfx/path.h"

#include <cmath>
#include <string>
#include <vector>

namespace bro::dom { class Element; }

namespace bro::layout {

struct SvgPaintCtx {
    render::Renderer* r = nullptr;
    const dom::Element* root = nullptr;       // id scope for url(#id) / href
    const SvgImageResolver* images = nullptr; // <image> href → pixels
    int depth = 0;                            // reference nesting (use, pattern, mask, marker)
    int visited = 0;                          // elements reached through references, not the tree's own
    float vpW = 0, vpH = 0;                   // the nearest viewport, user units (percentages)
    static constexpr int kMaxDepth = 12;
    static constexpr int kMaxVisits = 1 << 18;   // uses of uses can multiply without end
    std::vector<const dom::Element*> activeUse;  // active <use> elements on recursion stack
    gfx::Matrix ctm;                          // current user space to the outermost <svg>'s px

    // Whose fill and stroke context-fill and context-stroke are: the shape a
    // marker is on, or the <use>; and its user space.
    const dom::Element* contextEl = nullptr;
    gfx::Matrix contextCtm;

    // What a percentage neither along nor across is of.
    float diag() const { return std::sqrt((vpW * vpW + vpH * vpH) * 0.5f); }
};

// Paint one element (and its subtree) in the current user space.
void svgPaintNode(SvgPaintCtx& ctx, const dom::Element* el);

// Bounds of an element's geometry in its own user space (its own transform
// excluded): what objectBoundingBox units resolve against.
gfx::Rect svgObjectBounds(SvgPaintCtx& ctx, const dom::Element* el);

// What painting it can reach, in the same space: its strokes and markers too,
// and what hangs out of its letters' cells (svg_bbox.cpp).
gfx::Rect svgPaintedBounds(const SvgPaintCtx& ctx, const dom::Element* el);

// ---- paint servers (svg_paint_server.cpp) ----------------------------------

// A resolved fill or stroke.
struct SvgPaint {
    enum class Kind { None, Solid, Gradient, Pattern } kind = Kind::None;
    render::GradientPaint paint;            // Solid / Gradient, opacity folded in
    std::vector<render::ColorStop> stops;   // Gradient
    const dom::Element* pattern = nullptr;  // Pattern
    float opacity = 1.0f;                   // Pattern: fill-/stroke-opacity
};

// Resolve a fill/stroke value against `bbox` (objectBoundingBox units).
SvgPaint resolveSvgPaint(const SvgPaintCtx& ctx, const std::string& value, float opacity,
                         const gfx::Rect& bbox, const bromath::Color& currentColor);

// Fill the area `area` (user space) with a <pattern>: tiles of the pattern's
// content, clipped to the area. `bbox` is the painted element's bounds.
void paintPatternArea(SvgPaintCtx& ctx, const dom::Element* pattern, const gfx::Path& area,
                      const gfx::Rect& bbox, float opacity);

// Paint `path` with a resolved fill and stroke (any mix of solid, gradient and
// pattern), the way a shape or glyph outline is painted. `d`, when given, is
// `path` as path data, recorded as is (re-serializing a parsed path turns its
// arcs into many quads, which cost far more to draw). With `d`, `path` may
// be left empty when neither paint is a pattern.
void paintSvgGeometry(SvgPaintCtx& ctx, const gfx::Path& path, render::PathFillRule rule,
                      const SvgPaint& fill, const SvgPaint& stroke,
                      const render::StrokeStyle& ss, const std::vector<float>& dash,
                      const gfx::Rect& bbox, const std::string* d = nullptr);

gfx::Stroke gfxStroke(const render::StrokeStyle& ss, const std::vector<float>& dash);

// ---- markers (svg_marker.cpp) ----------------------------------------------

// A marker vertex: position plus incoming/outgoing unit tangents. One end of an
// open path has only one of them; the ends of a closed contour have each
// other's. Markers sit at every path command endpoint.
struct MarkerPt {
    gfx::Point p{0, 0};
    gfx::Point in{0, 0};
    gfx::Point out{0, 0};
};
std::vector<MarkerPt> markerVertices(const std::string& d);
// An `orient` angle in degrees: a number, or one with deg, grad, rad or turn.
float parseAngleDeg(const std::string& s);
// The degrees `auto` turns a marker at `m`.
float autoAngleDeg(const MarkerPt& m);
// The stroke width of `el` in its own user space, which `space` takes to the
// screen: what markerUnits="strokeWidth" is of. A stroke that does not scale is
// as wide on the screen as it says.
float userStrokeWidth(const dom::Element* el, float diag, const gfx::Matrix& space);

// ---- filters (svg_filter.cpp) ----------------------------------------------

// Open a layer on ctx.r for every step of `filter`, on something whose bounds
// are `box`, the last one outermost; answers how many restore()s close them.
// `painted` is what drawing it covers: nothing past that goes into a function.
int pushFilterLayers(const SvgPaintCtx& ctx, const std::string& filter, const gfx::Rect& box, const gfx::Rect& painted,
                     const bromath::Color& currentColor, const CssLengthContext& lengths);

} // namespace bro::layout
